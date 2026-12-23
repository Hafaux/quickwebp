"""Straight RGBA8 surfaces, ordered drawing and WebP sprite sheets.

Each drawing operation is synchronous. Supply exclusive access to a mutable
target and leave sources unchanged until the call returns. Keep one Batch per
calling thread. Separate batches may share read-only source buffers.
"""

import ctypes as C
import importlib.util
import json
import math
import struct
import sys
import sysconfig
import threading
from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
from typing import NamedTuple
from weakref import finalize

try:
    import quickwebp as _webp
except (ImportError, OSError):
    _webp = None

_ROOT = Path(__file__).resolve().parent
if (
    _ROOT.parts[-2:] == ("bindings", "python")
    and (_ROOT.parents[1] / "src/sources.txt").is_file()
):
    _ROOT = _ROOT.parents[1]  # Native development builds live in the checkout's .cache.
_bundled = _ROOT / "_quickwebp"
if sys.platform == "win32":
    _folder = (
        _webp._library.parent if _webp else (_bundled if _bundled.is_dir() else _ROOT)
    )
    _path = _folder / "quicksprites.dll"
elif sys.platform == "linux":
    _folder = (
        _webp._library.parent
        if _webp
        else (_bundled if _bundled.is_dir() else _ROOT / ".cache")
    )
    _path = _folder / "libquicksprites.so"
elif (_bundled / "libquicksprites.dylib").is_file():
    _path = _bundled / "libquicksprites.dylib"
else:
    _path = _ROOT / ".cache/quicksprites.dylib"

_lib = C.CDLL(str(_path))
_ptr, _int, _size = C.c_void_p, C.c_int, C.c_size_t
_transparent = (0, 0, 0, 0)
_local = threading.local()


class _View(C.Structure):
    _fields_ = [
        ("data", _ptr),
        ("length", _size),
        ("stride", _size),
        ("width", _int),
        ("height", _int),
    ]


class _Command(C.Structure):
    _fields_ = (
        [("src", _View)]
        + [
            (k, _int)
            for k in "x y sx sy sw sh width height flags opacity extrude".split()
        ]
        + [("angle", C.c_double)]
    )


# Full-frame draws can reuse the immutable descriptor copied at import time.
# Both formats below are the native ABI of the structs in quicksprites.h.
_full = struct.Struct("@32sii24siiid")
_crop = struct.Struct("@6i")
if C.sizeof(_Command) != _full.size or C.sizeof(_View) != 32:
    raise ImportError("QuickSprites needs the 64-bit native ABI")


def _collector():
    if sys.implementation.name != "cpython" or sysconfig.get_config_var(
        "Py_GIL_DISABLED"
    ):
        return None
    path = (
        (_bundled if _bundled.is_dir() else _ROOT) / "_qs_collect.pyd"
        if sys.platform == "win32"
        else _path.with_name("_qs_collect.abi3.so")
    )
    if not path.is_file() and _path.parent.parent.name == "glibc-hwcaps":
        path = _path.parents[2] / "_qs_collect.abi3.so"
    if not path.is_file():
        return None
    spec = importlib.util.spec_from_file_location("_qs_collect", path)
    if spec is None:
        return None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.collect


_collect = _collector()


class _Rect(C.Structure):
    _fields_ = [(k, _int) for k in ("x", "y", "w", "h")]


class _Item(C.Structure):
    _fields_ = [(k, _int) for k in ("width", "height", "x", "y", "rotated")]


class _API(C.Structure):
    _fields_ = [
        (k, _ptr)
        for k in ("get_info", "create", "destroy", "set_threads", "set_limit", "decode")
    ]


def _signature(lib, name, result, *args):
    fn = getattr(lib, name)
    fn.restype, fn.argtypes = result, args
    return fn


_ip = C.POINTER(_int)
_create = _signature(_lib, "qs_create", _ptr, _int, C.POINTER(_API))
_destroy = _signature(_lib, "qs_destroy", None, _ptr)
_compile = _signature(
    _lib,
    "qs_compile",
    _int,
    _ptr,
    _int,
    _int,
    _ptr,
    _size,
    C.POINTER(_ptr),
)
_free = _signature(_lib, "qs_free", None, _ptr)
_cache_samples = _signature(_lib, "qs_cache_samples", _size, _ptr, _size)
_render = _signature(
    _lib, "qs_render", _int, _ptr, _ptr, C.POINTER(_View), _int, C.c_uint32
)
_blit = _signature(_lib, "qs_blit", _int, _ptr, C.POINTER(_Command), C.POINTER(_View))
_extent = _signature(_lib, "qs_extent", _int, _int, _int, C.c_double, _ip, _ip)
_fill = _signature(_lib, "qs_fill", _int, C.POINTER(_View), C.c_uint32)
_bounds = _signature(
    _lib, "qs_bounds", _int, C.POINTER(_View), C.c_uint, C.POINTER(_Rect)
)
_pack = _signature(
    _lib,
    "qs_pack",
    _int,
    C.POINTER(_Item),
    _size,
    _int,
    _int,
    _int,
    _int,
    _int,
    _ip,
    _ip,
)
_pack_fast = _signature(_lib, "qs_pack_fast", _int, *_pack.argtypes)
_make_atlas = _signature(
    _lib,
    "qs_compile_atlas",
    _int,
    _ptr,
    _ptr,
    _ptr,
    _size,
    _ptr,
    _ip,
    _ip,
    C.POINTER(_ptr),
)
_api = None
if _webp:
    _codec = _webp._lib
    _api = _API(
        *(
            C.cast(getattr(_codec, name), _ptr).value
            for name in (
                "wll_get_info",
                "qw_sprite_decoder"
                if hasattr(_codec, "qw_sprite_decoder")
                else "wll_decoder_new",
                "wll_decoder_free",
                "wll_decoder_set_threads",
                "wll_decoder_set_cache_limit",
                "wll_decoder_decode",
            )
        )
    )
    _encoder_new = _signature(_codec, "wll_encoder_new", _ptr)
    _encoder_free = _signature(_codec, "wll_encoder_free", None, _ptr)
    _set_threads = _signature(_codec, "wll_encoder_set_threads", _int, _ptr, _int)
    _set_level = _signature(_codec, "wll_encoder_set_level", _int, _ptr, _int)
    _set_limit = _signature(_codec, "wll_encoder_set_cache_limit", _int, _ptr, _size)
    _encode = _signature(
        _codec,
        "wll_encoder_encode",
        _int,
        _ptr,
        _ptr,
        _int,
        _int,
        _size,
        C.POINTER(_ptr),
        C.POINTER(_size),
    )
    _encode_lossy = _signature(
        _codec,
        "wll_encoder_encode_lossy",
        _int,
        *_encode.argtypes[:5],
        _int,
        *_encode.argtypes[5:],
    )
    _encode_lossy_compact = _signature(
        _codec, "wll_encoder_encode_lossy_compact", _int, *_encode_lossy.argtypes
    )
    _release = _signature(_codec, "wll_free", None, _ptr)


def _require_codec():
    if _webp is None:
        raise RuntimeError("Build or install QuickWebP for WebP I/O")


def _check(status):
    if status == 0:
        return
    if status == 2:
        raise MemoryError("Could not allocate the sprite workspace")
    if status == 6:
        _require_codec()
    raise ValueError(
        {
            1: "Invalid dimensions, command or border",
            3: "Invalid WebP",
            4: "Source and target overlap. Make a separate copy of the source.",
            5: "The packer could not fit these sprites on one sheet",
            7: "Image exceeds WebP decoder resource limits",
        }.get(status, "Sprite operation failed")
    )


def _integer(k, name, low, high):
    if type(k) is not int:
        raise TypeError(f"{name} must be an integer")
    if not low <= k <= high:
        raise ValueError(f"{name} must be between {low} and {high}")
    return k


def _side(k):
    return _integer(k, "Dimension", 1, 16384)


def _color(rgba):
    if not isinstance(rgba, (tuple, list, bytes)) or len(rgba) != 4:
        raise ValueError("Expected (red, green, blue, alpha)")
    return int.from_bytes(bytes(rgba), "little")


def _rectangle(w, h, rect):
    if rect is None:
        return 0, 0, w, h
    x, y, a, b = rect
    _side(a)
    _side(b)
    _integer(x, "Left", 0, w - a)
    _integer(y, "Top", 0, h - b)
    return x, y, a, b


class _Context:
    def __init__(self, threads):
        self.ptr = _create(threads, _api)
        if not self.ptr:
            raise MemoryError("Could not allocate the renderer")
        finalize(self, _destroy, self.ptr)


def _context(threads):
    _integer(threads, "threads", 0, 16)
    if getattr(_local, "workers", None) != threads:
        _local.context = _Context(threads)
        _local.workers = threads
    return _local.context


def _bound_renderer():
    # macOS and Windows may reuse an earlier library with the same name.
    # A pointer to a private draw plan is only meaningful in its own build.
    module = getattr(_collect, "__self__", None)
    address = getattr(module, "renderer_address", None)
    if address is not None and address() == C.cast(_render, _ptr).value:
        return module.bind
    return None


def release_workspace():
    """Drop the current thread's cached decoder, encoder and scratch buffers."""
    _local.__dict__.clear()


def _webp_size(data, limit):
    _require_codec()
    if type(data) is not bytes:
        raise TypeError("Pass WebP bytes")
    if type(limit) is not int:
        raise TypeError("max_pixels must be an integer")
    if len(data) > _webp.DEFAULT_MAX_INPUT_BYTES:
        raise ValueError("Image exceeds max_input_bytes")
    w, h = _int(), _int()
    if _codec.wll_get_info(data, len(data), C.byref(w), C.byref(h)):
        raise ValueError("Expected a still WebP")
    if w.value * h.value > limit:
        raise ValueError("Image exceeds max_pixels")
    return w.value, h.value


class _Source:
    __slots__ = ("_view", "_storage", "_stamp")

    def _bind(self, address, length, stride, w, h):
        self._view = _View(address, length, stride, w, h)
        self._stamp = (
            bytes(self._view),
            _crop.pack(0, 0, w, h, w, h),
            0 if stride else 16,
            self._storage,
        )

    @property
    def width(self):
        return self._view.width

    @property
    def height(self):
        return self._view.height

    @property
    def size(self):
        return self.width, self.height

    def transformed(
        self,
        *,
        rotate=0,
        flip_x=False,
        flip_y=False,
        crop=None,
        size=None,
        filter="nearest",
        opacity=255,
        threads=0,
    ):
        """Crop, flip, scale and rotate clockwise about the center. Return a new surface."""
        op = _command(
            self, 0, 0, rotate, flip_x, flip_y, crop, size, filter, "copy", opacity, 0
        )
        w, h = _int(), _int()
        _check(_extent(op.width, op.height, op.angle, C.byref(w), C.byref(h)))
        out = Surface(w.value, h.value)
        _check(_blit(_context(threads).ptr, op, out._view))
        return out


class WebP(_Source):
    """A pinned immutable WebP. Header inspection does not decode any pixels."""

    __slots__ = ()

    def __init__(self, data, *, max_pixels=32_000_000):
        w, h = _webp_size(data, max_pixels)
        self._storage = data
        self._bind(C.cast(data, _ptr).value, len(data), 0, w, h)

    def decode(self, *, threads=0):
        return self.transformed(threads=threads)


def _source(src):
    if type(src) is bytes:
        return WebP(src)
    if not isinstance(src, (Surface, WebP)):
        raise TypeError("Expected a Surface, WebP or still WebP bytes")
    return src


def _command(
    src, x, y, rotate, flip_x, flip_y, crop, size, filter, blend, opacity, extrude
):
    _integer(x, "x", -(2**31), 2**31 - 1)
    _integer(y, "y", -(2**31), 2**31 - 1)
    _integer(opacity, "opacity", 0, 255)
    _integer(extrude, "extrude", 0, 16384)
    if type(flip_x) is not bool or type(flip_y) is not bool:
        raise TypeError("flip_x and flip_y must be bool")
    if type(rotate) not in (int, float) or not math.isfinite(rotate):
        raise ValueError("Use finite clockwise degrees")
    if filter not in ("nearest", "bilinear") or blend not in ("copy", "over"):
        raise ValueError("Use nearest or bilinear filtering and copy or over blending")
    sx, sy, sw, sh = _rectangle(src.width, src.height, crop)
    if size is None:
        w, h = sw, sh
    else:
        w, h = size
        _side(w)
        _side(h)
    flags = (
        (blend == "over")
        | (flip_x << 1)
        | (flip_y << 2)
        | ((filter == "bilinear") << 3)
        | (isinstance(src, WebP) << 4)
    )
    return _Command(
        src._view, x, y, sx, sy, sw, sh, w, h, flags, opacity, extrude, rotate
    )


class Surface(_Source):
    """A straight RGBA8 image. Without a buffer it starts transparent black.

    Wrap bytes (read-only), a bytearray, or a writable contiguous buffer without
    copying. A stride in bytes can include end-of-row padding.
    """

    __slots__ = ("_pin", "_readonly")

    def __init__(self, width, height, buffer=None, *, stride=None):
        w, h = _side(width), _side(height)
        step = (
            4 * w
            if stride is None
            else _integer(stride, "stride", 4 * w, sys.maxsize // 16384)
        )
        need = (h - 1) * step + 4 * w
        # A 64-byte row start keeps wide tile stores within one cache line.
        # Never move, pad or change the address of a caller's buffer.
        align = 63 if buffer is None and need >= 1024 and step % 64 == 0 else 0
        if buffer is None:
            buffer = bytearray(need + align)
        if type(buffer) is bytes:
            if len(buffer) < need:
                raise ValueError("RGBA buffer is too small")
            self._storage = buffer
            self._readonly = True
            self._pin = None
            address = C.cast(buffer, _ptr).value
        else:
            mv = memoryview(buffer)
            if mv.readonly or not mv.c_contiguous:
                raise TypeError("Use bytes or a writable contiguous buffer")
            mv = mv.cast("B")
            if len(mv) < need:
                raise ValueError("RGBA buffer is too small")
            self._readonly = False
            self._pin = C.c_uint8.from_buffer(mv)
            address = C.addressof(self._pin)
            offset = -address & align
            self._storage = mv[offset : offset + need]
            address += offset
        self._bind(address, need, step, w, h)

    @property
    def stride(self):
        return self._view.stride

    @property
    def pixels(self):
        """A flat, borrowed memoryview, including padding between rows."""
        return memoryview(self._storage)[: self._view.length]

    def _target(self):
        if self._readonly:
            raise TypeError("Cannot write to a read-only surface")
        return self._view

    def rgba(self):
        """Return packed RGBA bytes, never including stride padding."""
        row = 4 * self.width
        if self.stride == row:
            return bytes(self.pixels)
        buf = self.pixels
        return b"".join(
            buf[i : i + row] for i in range(0, self._view.length, self.stride)
        )

    def copy(self):
        return self.transformed()

    def view(self, rect):
        """Borrow a rectangle without copying. A writable view edits the parent."""
        x, y, w, h = _rectangle(self.width, self.height, rect)
        stride = self.stride
        offset = y * stride + 4 * x
        need = (h - 1) * stride + 4 * w
        child = Surface.__new__(Surface)
        child._pin = self._pin
        child._readonly = self._readonly
        child._storage = self.pixels[offset : offset + need]
        child._bind(self._view.data + offset, need, stride, w, h)
        return child

    def clear(self, color=_transparent):
        _check(_fill(self._target(), _color(color)))
        return self

    def bounds(self, threshold=0):
        """Bounding (x, y, width, height) of alpha above threshold, or None."""
        rect = _Rect()
        _check(
            _bounds(self._view, _integer(threshold, "threshold", 0, 255), C.byref(rect))
        )
        return (rect.x, rect.y, rect.w, rect.h) if rect.w else None

    def blit(
        self,
        source,
        x=0,
        y=0,
        *,
        rotate=0,
        flip_x=False,
        flip_y=False,
        crop=None,
        size=None,
        filter="nearest",
        blend="copy",
        opacity=255,
        extrude=0,
        threads=0,
    ):
        """Place one source and clip to the target. Use blend='over' for layering."""
        src = _source(source)
        op = _command(
            src,
            x,
            y,
            rotate,
            flip_x,
            flip_y,
            crop,
            size,
            filter,
            blend,
            opacity,
            extrude,
        )
        _check(_blit(_context(threads).ptr, op, self._target()))
        return self

    @classmethod
    def from_webp(cls, data, *, max_pixels=32_000_000, threads=0):
        return WebP(data, max_pixels=max_pixels).decode(threads=threads)

    def to_webp(
        self, *, mode="fast", quality=None, threads=0, alpha_lut=None, alpha_levels=None
    ):
        """Encode the strided surface directly. Lossy color uses quality 0..100."""
        return self._to_webp(None, mode, quality, threads, alpha_lut, alpha_levels)

    def to_webp_into(
        self,
        output,
        *,
        mode="fast",
        quality=None,
        threads=0,
        alpha_lut=None,
        alpha_levels=None,
    ):
        """Encode into a writable byte buffer and return the WebP file size.

        A short buffer raises quickwebp.OutputTooSmall and stays untouched.
        The destination must be separate from the surface's pixels.
        """
        if output is None:
            raise TypeError("Expected a writable output buffer")
        return self._to_webp(output, mode, quality, threads, alpha_lut, alpha_levels)

    def _to_webp(self, output, mode, quality, threads, alpha_lut, alpha_levels):
        _require_codec()
        _integer(threads, "threads", 0, 16)
        level = _webp._encode_mode(mode, quality, self.width, self.height)
        if not hasattr(_local, "encoder"):
            ptr = _encoder_new()
            if not ptr:
                raise MemoryError("Could not allocate the WebP encoder")

            class _Owner:
                pass

            owner = _Owner()
            owner.ptr = ptr
            finalize(owner, _encoder_free, ptr)
            _local.encoder = owner
            _check(_set_limit(ptr, 32 << 20))
        enc = _local.encoder.ptr
        _check(_set_threads(enc, threads))
        if _webp._encode_status is not None:
            return _webp._encode_surface(
                enc,
                level,
                self._view.data,
                self.width,
                self.height,
                self.stride,
                alpha_lut,
                alpha_levels,
                output,
            )
        if output is not None:
            raise RuntimeError("Rebuild the native library to encode into a buffer")
        if alpha_lut is not None or alpha_levels is not None:
            raise RuntimeError("Rebuild the native library to configure alpha")
        result, n = _ptr(), _size()
        args = (enc, self._view.data, self.width, self.height, self.stride)
        if level >= 256:
            encode = _encode_lossy_compact if level >= 512 else _encode_lossy
            status = encode(*args, level & 255, C.byref(result), C.byref(n))
            if status == 5:
                raise ValueError("Image exceeds a VP8 partition size limit")
            _check(status)
        else:
            _check(_set_level(enc, 2 if level else 0))
            _check(_encode(*args, C.byref(result), C.byref(n)))
        try:
            return C.string_at(result, n.value)
        finally:
            _release(result)


class Batch:
    """Reusable ordered draw list. Commands pin their sources until discarded.

    Compile once. Edits to the original source pixels appear on the next render.
    Drawing into any of the source buffers is rejected.
    """

    def __init__(self, width, height, *, threads=0):
        self._width, self._height = _side(width), _side(height)
        self._threads = _integer(threads, "threads", 0, 16)
        self._owner = threading.current_thread()
        self._sources = []
        self._ops = []
        self._plan = None
        self._sample_bytes = 0

    @property
    def size(self):
        return self._width, self._height

    def _check_owner(self):
        if threading.current_thread() is not self._owner:
            raise RuntimeError("Use a separate Batch per thread")

    def _invalidate(self):
        self._plan = None
        self._sample_bytes = 0

    def reset(self):
        """Discard commands. Existing bound draws keep their own references."""
        self._check_owner()
        self._invalidate()
        self._ops.clear()
        self._sources.clear()
        return self

    def blit(
        self,
        source,
        x=0,
        y=0,
        *,
        rotate=0,
        flip_x=False,
        flip_y=False,
        crop=None,
        size=None,
        filter="nearest",
        blend="copy",
        opacity=255,
        extrude=0,
    ):
        self._check_owner()
        src = _source(source)
        op = _command(
            src,
            x,
            y,
            rotate,
            flip_x,
            flip_y,
            crop,
            size,
            filter,
            blend,
            opacity,
            extrude,
        )
        return self._append(src, op)

    def _append(self, src, op):
        self._invalidate()
        # Keep the original backing object alive even if the Python wrapper
        # is reinitialized before a compiled list is drawn again.
        self._sources.append(src._stamp)
        self._ops.append(bytes(op))
        return self

    def extend(self, draws, *, filter="nearest", blend="copy", opacity=255, extrude=0):
        """Append (source, x, y[, clockwise_degrees]) tuples with common settings.

        Accept a list or any iterable. Validation failure during collection
        leaves earlier commands and any compiled plan intact.
        """
        self._check_owner()
        if blend not in ("copy", "over"):
            raise ValueError("Use copy or over blending")
        if filter not in ("nearest", "bilinear"):
            raise ValueError("Use nearest or bilinear filtering")
        _integer(opacity, "opacity", 0, 255)
        _integer(extrude, "extrude", 0, 16384)
        flags = int(blend == "over") | ((filter == "bilinear") << 3)
        if _collect is not None:
            pins, data = _collect(
                tuple(draws),
                Surface,
                WebP,
                (Surface, WebP),
                "_stamp",
                flags,
                opacity,
                extrude,
            )
            if pins:
                self._invalidate()
                self._sources.append(pins)
                self._ops.append(data)
            return self
        encode = _full.pack
        pins = []
        commands = []
        for item in draws:
            if len(item) == 3:
                src, x, y = item
                angle = 0
            else:
                src, x, y, angle = item
            if type(x) is not int or type(y) is not int:
                raise TypeError("Coordinates must be integers")
            if type(angle) not in (int, float) or not math.isfinite(angle):
                raise ValueError("Use finite clockwise degrees")
            if type(src) is bytes:
                view = bytes(_View(C.cast(src, _ptr).value, len(src), 0, 0, 0))
                rect, kind, owner = bytes(24), 16, src
            else:
                view, rect, kind, owner = _source(src)._stamp
            try:
                op = encode(view, x, y, rect, kind | flags, opacity, extrude, angle)
            except struct.error as exc:
                raise ValueError("Coordinates must fit in signed 32 bits") from exc
            pins.append(owner)
            commands.append(op)
        if commands:
            self._invalidate()
            self._sources.extend(pins)
            self._ops.append(b"".join(commands))
        return self

    @property
    def sample_bytes(self):
        """Bytes retained for cached transform geometry, excluding source pixels."""
        return self._sample_bytes

    def compile(self, *, sample_limit=16 << 20):
        """Prepare repeated draws. An explicit compile can cache sampling
        lookups within sample_limit bytes. Use zero to skip precomputation.
        """
        self._check_owner()
        _integer(sample_limit, "sample_limit", 0, sys.maxsize)
        if self._plan is None:
            ops = b"".join(self._ops)
            p = _ptr()
            _check(
                _compile(
                    _context(self._threads).ptr,
                    *self.size,
                    ops,
                    len(ops) // _full.size,
                    C.byref(p),
                )
            )
            # A bound draw can outlive the command list that created it.
            # The last owner of the handle releases the plan.
            try:
                finalize(p, _free, p.value)
            except BaseException:
                _free(p)
                raise
            self._plan = p
        if sample_limit and not self._sample_bytes:
            self._sample_bytes = _cache_samples(self._plan, sample_limit)
        return self

    def bind(self, target, *, clear=None):
        """Freeze this command list and return a callable that draws it.

        Each call reads the current source pixels and returns the same
        target. Keep the callable on its original thread. Resetting the
        batch does not change a bound drawing or release its buffers.
        A new batch uses compile()'s default cache budget. Call compile
        first to choose a different budget, including zero.
        """
        if self._plan is None:
            self.compile()
        else:
            self._check_owner()
        if not isinstance(target, Surface) or target.size != self.size:
            raise ValueError("Use a Surface with the batch dimensions")
        color = 0 if clear is None else _color(clear)
        initialize = int(clear is not None)
        view = target._target()
        ctx = _context(self._threads)
        pins = (ctx, self._plan, target, target._stamp, tuple(self._sources))
        bind = _bound_renderer()
        if bind is not None:
            return bind(pins, initialize, color, _check)

        owner = self._owner

        def repaint():
            if threading.current_thread() is not owner:
                raise RuntimeError("Use a bound draw on its original thread")
            if target._stamp is not pins[3]:
                raise RuntimeError("The bound target was reinitialized")
            _check(_render(ctx.ptr, pins[1], view, initialize, color))
            return target

        return repaint

    def render(self, target=None, *, clear=None):
        """Draw in order. A new target starts empty. Reused targets retain uncovered pixels."""
        if self._plan is None:
            self.compile(sample_limit=0)
        else:
            self._check_owner()
        fresh = target is None
        if target is None:
            target = Surface(*self.size)
        if not isinstance(target, Surface) or target.size != self.size:
            raise ValueError("Use a Surface with the batch dimensions")
        color = 0 if clear is None else _color(clear)
        _check(
            _render(
                _context(self._threads).ptr,
                self._plan,
                target._target(),
                2 if fresh and not color else int(clear is not None),
                color,
            )
        )
        return target


def compose(
    width, height, draws, *, filter="nearest", blend="copy", opacity=255, threads=0
):
    """Render (source, x, y[, clockwise_degrees]) tuples onto a new sheet."""
    return (
        Batch(width, height, threads=threads)
        .extend(draws, filter=filter, blend=blend, opacity=opacity)
        .render()
    )


class Frame(NamedTuple):
    x: int
    y: int
    width: int
    height: int
    rotated: bool
    original_size: tuple[int, int]
    source_rect: tuple[int, int, int, int]

    @property
    def rect(self):
        return self.x, self.y, self.width, self.height


@dataclass(slots=True)
class Atlas:
    image: Surface
    frames: Mapping[str, Frame]

    @classmethod
    def from_metadata(cls, image, metadata):
        """Pair a sheet or still WebP with a metadata dictionary or JSON."""
        if isinstance(metadata, (str, bytes, bytearray)):
            metadata = json.loads(metadata)
            if not isinstance(metadata, dict):
                raise ValueError("Expected an object containing a sprite map")
        image = _source(image)
        if image.size != (metadata["width"], metadata["height"]):
            raise ValueError("The sheet dimensions do not match the frame metadata")
        frames = {}
        for name, record in metadata["frames"].items():
            if type(name) is not str or type(record["rotated"]) is not bool:
                raise TypeError("Expected a string name and a boolean rotation")
            turn = record["rotated"]
            x, y, w, h = _rectangle(*image.size, record["rect"])
            ow, oh = record["original_size"]
            _side(ow)
            _side(oh)
            rect = tuple(record["source_rect"])
            if rect == (0, 0, 0, 0):
                if (w, h) != (1, 1):
                    raise ValueError("An empty frame must use a 1 by 1 placeholder")
            else:
                _, _, sw, sh = _rectangle(ow, oh, rect)
                if (w, h) != ((sh, sw) if turn else (sw, sh)):
                    raise ValueError("Inconsistent source and sheet rectangles")
            frames[name] = Frame(x, y, w, h, turn, (ow, oh), rect)
        if isinstance(image, WebP):
            image = image.decode()
        records = b"".join(
            _frame.pack(*f.rect, f.rotated, *f.original_size, *f.source_rect)
            for f in frames.values()
        )
        return cls(image, _Frames(tuple(frames), records))

    def draw(
        self,
        target,
        name,
        x=0,
        y=0,
        *,
        rotate=0,
        flip_x=False,
        flip_y=False,
        size=None,
        filter="nearest",
        blend="over",
        opacity=255,
    ):
        """Transform a named frame directly from the sheet into a Surface or Batch.

        Use the top left of the transformed, untrimmed frame for placement.
        Size is measured before the clockwise rotation.
        """
        if not isinstance(target, (Surface, Batch)):
            raise TypeError("Draw into a Surface or a Batch")
        if type(name) is not str:
            raise TypeError("Use a string frame name")
        _integer(x, "x", -(2**31), 2**31 - 1)
        _integer(y, "y", -(2**31), 2**31 - 1)
        if type(rotate) not in (int, float) or not math.isfinite(rotate):
            raise ValueError("Use finite clockwise degrees")
        if type(flip_x) is not bool or type(flip_y) is not bool:
            raise TypeError("flip_x and flip_y must be bool")
        if filter not in ("nearest", "bilinear"):
            raise ValueError("Use nearest or bilinear filtering")
        if size is not None:
            tw, th = size
            size = (_side(tw), _side(th))
        _integer(opacity, "opacity", 0, 255)
        if blend not in ("copy", "over"):
            raise ValueError("Use copy or over blending")
        frame = self.frames[name]
        sx, sy, w, h = frame.source_rect
        if w and h:
            ow, oh = frame.original_size
            angle = float(rotate) % 360.0
            if angle == 360.0:
                angle = 0.0
            if angle % 90 or (size is not None and size != frame.original_size):
                if not frame.rotated and (w, h) == frame.original_size:
                    return target.blit(
                        self.image,
                        x,
                        y,
                        crop=frame.rect,
                        rotate=angle,
                        flip_x=flip_x,
                        flip_y=flip_y,
                        size=size,
                        filter=filter,
                        blend=blend,
                        opacity=opacity,
                    )
                # The native sampler treats the margins outside this subview
                # as transparent. It never reads adjacent art or gutter pixels.
                src = self.image.view(frame.rect)
                op = _command(
                    src,
                    x,
                    y,
                    angle,
                    flip_x,
                    flip_y,
                    None,
                    size or frame.original_size,
                    filter,
                    blend,
                    opacity,
                    0,
                )
                op.sx, op.sy, op.sw, op.sh = sx, sy, ow, oh
                op.flags |= 32 | (int(frame.rotated) << 6)
                if isinstance(target, Batch):
                    target._check_owner()
                    return target._append(src, op)
                _check(_blit(_context(0).ptr, op, target._target()))
                return target
            turn = int(angle) // 90
            if flip_x:
                sx = ow - sx - w
            if flip_y:
                sy = oh - sy - h
            if turn:
                right, bottom = ow - sx - w, oh - sy - h
                sx, sy = ((bottom, sx), (right, bottom), (sy, right))[turn - 1]
            if frame.rotated:
                flip_x, flip_y = flip_y, flip_x
            target.blit(
                self.image,
                x + sx,
                y + sy,
                crop=frame.rect,
                rotate=90 * (turn - frame.rotated),
                flip_x=flip_x,
                flip_y=flip_y,
                blend=blend,
                opacity=opacity,
            )
        return target

    def draw_many(self, target, draws, *, filter="nearest", blend="over", opacity=255):
        """Draw (name, x, y[, clockwise_degrees]) placements in order.

        Accept a Surface for immediate drawing or a Batch for reuse. Each
        angle may be fractional. Blank trimmed entries are skipped.
        """
        if not isinstance(target, (Surface, Batch)):
            raise TypeError("Draw into a Surface or a Batch")
        if blend not in ("copy", "over"):
            raise ValueError("Use copy or over blending")
        if filter not in ("nearest", "bilinear"):
            raise ValueError("Use nearest or bilinear filtering")
        _integer(opacity, "opacity", 0, 255)
        immediate = isinstance(target, Surface)
        batch = Batch(*target.size) if immediate else target
        batch._check_owner()
        rows = tuple(draws)
        collect = getattr(getattr(_collect, "__self__", None), "frames", None)
        if collect is not None and type(self.frames) is _Frames:
            pin = self.image._stamp
            ops = collect(
                rows,
                *self.frames._table(),
                pin[0],
                int(blend == "over") | ((filter == "bilinear") << 3),
                opacity,
            )
            if ops:
                batch._invalidate()
                batch._sources.append(pin)
                batch._ops.append(ops)
        else:
            # Collect separately so a malformed row does not partially append.
            pending = Batch(*target.size)
            for row in rows:
                row = tuple(row)
                if len(row) not in (3, 4):
                    raise ValueError("Expected (name, x, y[, clockwise_degrees])")
                name, x, y = row[:3]
                self.draw(
                    pending,
                    name,
                    x,
                    y,
                    rotate=row[3] if len(row) == 4 else 0,
                    filter=filter,
                    blend=blend,
                    opacity=opacity,
                )
            if pending._ops:
                batch._invalidate()
                batch._sources.extend(pending._sources)
                batch._ops.extend(pending._ops)
        return batch.render(target) if immediate else target

    def extract(self, name):
        """Undo packing rotation and restore any trimmed transparent border."""
        out = Surface(*self.frames[name].original_size)
        return self.draw(out, name, blend="copy")

    def export(
        self, *, mode="fast", quality=None, threads=0, alpha_lut=None, alpha_levels=None
    ):
        """Return (WebP bytes, JSON bytes). Lossless by default."""
        webp = self.image.to_webp(
            mode=mode,
            quality=quality,
            threads=threads,
            alpha_lut=alpha_lut,
            alpha_levels=alpha_levels,
        )
        return webp, self.metadata_json()

    def metadata_json(self):
        """Write compact JSON bytes with the same keys and order as metadata()."""
        writer = getattr(getattr(_collect, "__self__", None), "write_json", None)
        if writer is not None and type(self.frames) is _Frames:
            # Delegate all Unicode handling and escaping to Python's JSON encoder.
            keys = tuple(map(json.encoder.encode_basestring_ascii, self.frames._names))
            return writer(keys, bytes(self.frames._data), *self.image.size)
        return json.dumps(self.metadata(), separators=(",", ":")).encode("ascii")

    def metadata(self):
        """Return JSON-compatible top-left rectangles and source dimensions."""
        if type(self.frames) is _Frames:
            return self.frames.metadata(self.image)
        return dict(
            width=self.image.width,
            height=self.image.height,
            frames={
                key: dict(
                    rect=list(f.rect),
                    rotated=f.rotated,
                    original_size=list(f.original_size),
                    source_rect=list(f.source_rect),
                )
                for key, f in self.frames.items()
            },
        )


_frame = struct.Struct("@11i")


class _Frames(Mapping):
    """The native layout already contains every rectangle. Create Python
    records only when the caller accesses them."""

    __slots__ = ("_names", "_data", "_cache", "_indices")

    def __init__(self, names, data):
        self._names = names
        self._data = data
        self._cache = {}
        self._indices = None

    def __len__(self):
        return len(self._names)

    def __iter__(self):
        return iter(self._names)

    def _index(self):
        if self._indices is None:
            self._indices = dict(zip(self._names, range(len(self._names))))
        return self._indices

    def _table(self):
        if type(self._data) is not bytes:
            self._data = bytes(self._data)
        return self._index(), self._data

    def __getitem__(self, key):
        value = self._cache.get(key)
        if value is None:
            index = self._index()[key]
            x, y, w, h, turn, ow, oh, sx, sy, sw, sh = _frame.unpack_from(
                self._data, _frame.size * index
            )
            value = Frame(x, y, w, h, bool(turn), (ow, oh), (sx, sy, sw, sh))
            self._cache[key] = value
        return value

    def metadata(self, image):
        # A writer can walk the packed records without materializing Frame
        # objects or building a second index of names.
        return dict(
            width=image.width,
            height=image.height,
            frames={
                name: dict(
                    rect=[x, y, w, h],
                    rotated=bool(turn),
                    original_size=[ow, oh],
                    source_rect=[sx, sy, sw, sh],
                )
                for name, (x, y, w, h, turn, ow, oh, sx, sy, sw, sh) in zip(
                    self._names, _frame.iter_unpack(self._data), strict=True
                )
            },
        )


class Layout:
    """An automatic layout that can be rendered repeatedly without repacking."""

    __slots__ = ("_batch", "_frames", "_extrude")

    def __init__(self, batch, frames, extrude=0):
        self._batch = batch
        self._frames = frames
        self._extrude = extrude

    @property
    def size(self):
        return self._batch.size

    @property
    def frames(self):
        return self._frames

    def render(self, target=None):
        """Draw all frames, clearing gutters and unused pixels in reused targets."""
        return Atlas(
            self._batch.render(target, clear=None if target is None else _transparent),
            self._frames,
        )

    def bind(self, target):
        """Return a callable that repaints the layout into a fixed sheet."""
        paint = self._batch.bind(target, clear=_transparent)
        frames = self._frames

        def repaint():
            return Atlas(paint(), frames)

        return repaint

    def patch(self, atlas, changes):
        """Replace only the named frames and their borders on an existing atlas.

        Accept a mapping of names to original-size sources. A change affects
        this atlas only. Render still uses the layout's original sources.
        """
        self._batch._check_owner()
        if not isinstance(atlas, Atlas) or atlas.frames is not self._frames:
            raise ValueError("Use an atlas rendered by this layout")
        target = atlas.image
        if not isinstance(target, Surface) or target.size != self.size:
            raise ValueError("Use a Surface with the layout dimensions")
        if not isinstance(changes, Mapping):
            raise TypeError("Pass a mapping of names to replacement images")
        draws = []
        for name, value in changes.items():
            frame = self._frames[name]
            src = _source(value)
            if src.size != frame.original_size:
                raise ValueError(f"{name!r} has a different original size")
            x, y, w, h = frame.source_rect
            if (w, h) != src.size:
                if isinstance(src, WebP):
                    src = src.decode(threads=self._batch._threads)
                bounds = src.bounds()
                if bounds:
                    u, v, a, b = bounds
                    if u < x or v < y or u + a > x + w or v + b > y + h:
                        raise ValueError(f"{name!r} grew beyond its trimmed rectangle")
                if not w:
                    continue
                src = src.view(frame.source_rect)
            draws.append((src, frame.x, frame.y, 90 if frame.rotated else 0))
        if len(draws) == 1:
            src, x, y, angle = draws[0]
            target.blit(
                src,
                x,
                y,
                rotate=angle,
                extrude=self._extrude,
                threads=self._batch._threads,
            )
        elif draws:
            batch = Batch(*self.size, threads=self._batch._threads)
            batch.extend(draws, extrude=self._extrude).render(target)
        return atlas


def _views(values):
    if _collect is not None:
        return _collect(
            values, Surface, WebP, (Surface, WebP), "_stamp", 0, 255, 0, True
        )
    owners = []
    views = []
    for src in values:
        if type(src) is bytes:
            owners.append(src)
            views.append(bytes(_View(C.cast(src, _ptr).value, len(src), 0, 0, 0)))
        else:
            stamp = _source(src)._stamp
            owners.append(stamp)
            views.append(stamp[0])
    return owners, b"".join(views)


def arrange(
    sprites,
    *,
    max_size=(4096, 4096),
    allow_rotate=True,
    padding=1,
    extrude=1,
    trim=False,
    power_of_two=False,
    strategy="fast",
    threads=0,
):
    """Plan a reusable sheet. Trim bounds and positions are fixed at creation."""
    w, h = max_size
    _side(w)
    _side(h)
    for key, value in (
        ("allow_rotate", allow_rotate),
        ("trim", trim),
        ("power_of_two", power_of_two),
    ):
        if type(value) is not bool:
            raise TypeError(f"{key} must be a bool")
    pad = _integer(padding, "padding", 0, 16384)
    bleed = _integer(extrude, "extrude", 0, 16384)
    if strategy not in ("fast", "tight"):
        raise ValueError("Use fast or tight packing")
    _integer(threads, "threads", 0, 16)
    if not sprites:
        raise ValueError("Pass at least one sprite")
    if not isinstance(sprites, Mapping):
        raise TypeError("Pass a mapping of names to sprites")
    # Snapshot names and values together even if indexing a custom mapping
    # can change the original. Each view also pins its underlying storage.
    if type(sprites) is not dict:
        sprites = dict(sprites)
    names = tuple(sprites)
    values = tuple(sprites.values())
    if len(names) != len(values):
        raise RuntimeError("The input mapping changed during layout")
    if any(type(name) is not str for name in names):
        raise TypeError("Sprite names must be strings")
    if trim:
        values = tuple(
            _source(s).decode(threads=threads) if isinstance(s, (WebP, bytes)) else s
            for s in values
        )
    pins, views = _views(values)
    data = (_int * (len(names) * 11))()
    options = (_int * 8)(
        w, h, allow_rotate, pad, bleed, power_of_two, trim, strategy == "tight"
    )
    width, height, p = _int(), _int(), _ptr()
    _check(
        _make_atlas(
            _context(threads).ptr,
            options,
            views,
            len(names),
            data,
            C.byref(width),
            C.byref(height),
            C.byref(p),
        )
    )
    try:
        batch = Batch(width.value, height.value, threads=threads)
        batch._sources.append(pins)
        batch._plan = p
        finalize(p, _free, p.value)
    except BaseException:
        _free(p)
        raise
    return Layout(batch, _Frames(names, data), bleed)


def pack(
    sprites,
    *,
    max_size=(4096, 4096),
    allow_rotate=True,
    padding=1,
    extrude=1,
    trim=False,
    power_of_two=False,
    strategy="fast",
    threads=0,
):
    """Arrange a mapping of names to surfaces, WebPs or bytes into one atlas.

    Rotated frames turn clockwise by 90 degrees. Padding is blank space outside
    the duplicated edge pixels on each side. Trimming explicitly discards hidden
    colors outside the visible bounds. With trim=False all four channels survive.
    """
    return arrange(
        sprites,
        max_size=max_size,
        allow_rotate=allow_rotate,
        padding=padding,
        extrude=extrude,
        trim=trim,
        power_of_two=power_of_two,
        strategy=strategy,
        threads=threads,
    ).render()
