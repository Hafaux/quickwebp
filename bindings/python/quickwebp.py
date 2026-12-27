"""WebP for packed RGBA8. Reuse one Codec per calling thread."""

import ctypes as C
from contextlib import contextmanager
from pathlib import Path
from sys import implementation, platform, version_info
from threading import current_thread
from typing import NamedTuple
from weakref import finalize

__version__ = "0.7.0"
DEFAULT_EFFORT = 1
DEFAULT_MAX_PIXELS = 32_000_000
DEFAULT_MAX_INPUT_BYTES = 256 << 20
DEFAULT_MAX_WORKSPACE_BYTES = 512 << 20
DEFAULT_CACHE_LIMIT = 64 << 20


_ROOT = Path(__file__).resolve().parent


def _library_path():
    # The package stores native libraries next to the Python module.
    bundled = _ROOT / "_quickwebp"
    if platform == "darwin":
        return bundled / "libquickwebp.dylib"
    if platform == "linux":
        return _select_x86(
            bundled,
            "libquickwebp.so",
            "_qw_cpu.so",
            "glibc-hwcaps/x86-64-v3",
            "glibc-hwcaps/x86-64-v2",
        )
    if platform != "win32":
        raise OSError("QuickWebP supports macOS, Linux and Windows x64")
    if C.sizeof(C.c_void_p) != 8:
        raise OSError("QuickWebP needs 64-bit x86 Python on Windows")
    return bundled / "quickwebp.dll"


def _select_x86(root, name, probe, avx2, ssse3):
    # Check the instruction set available to this process, including OS
    # vector state. Other builds have no probe and use the baseline.
    if (root / probe).is_file():
        detect = C.CDLL(str(root / probe)).qw_cpu_level
        detect.argtypes = []
        detect.restype = C.c_int
        level = detect()
        for folder, required in ((avx2, 2), (ssse3, 1)):
            path = root / folder / name
            if level >= required and path.is_file():
                return path
    return root / name


_library = _library_path()
_lib = C.CDLL(str(_library))
_ptr, _int, _size = C.c_void_p, C.c_int, C.c_size_t
DEFAULT_MAX_FRAMES = 10_000
DEFAULT_MAX_TOTAL_PIXELS = 256_000_000


class Animation(NamedTuple):
    width: int
    height: int
    loop_count: int
    bgcolor: int
    frames: list[tuple[bytes, int]]


class _AnimInfo(C.Structure):
    _fields_ = [
        ("width", _int),
        ("height", _int),
        ("loop_count", _int),
        ("bgcolor", C.c_uint32),
        ("frame_count", _size),
        ("duration_ms", C.c_uint64),
        ("animated", _int),
    ]


_encode_args = [_ptr, _int, _ptr, _int, _int, _size, _ptr, _int]
for _symbol, _result, _args in [
    ("qw_animation_open", _int, [_ptr, _size, _ptr, C.POINTER(_ptr)]),
    ("qw_animation_free", None, [_ptr]),
    ("qw_animation_info", C.POINTER(_AnimInfo), [_ptr]),
    ("qw_animation_set_threads", _int, [_ptr, _int]),
    ("qw_animation_next", _int, [_ptr, C.POINTER(_ptr), C.POINTER(C.c_uint64)]),
    (
        "qw_anim_encoder_new",
        _int,
        [_int, _int, _int, C.c_uint32, _ptr, C.POINTER(_ptr)],
    ),
    ("qw_anim_encoder_free", None, [_ptr]),
    ("qw_anim_encoder_set_threads", _int, [_ptr, _int]),
    ("qw_anim_encoder_set_key_interval", _int, [_ptr, _size]),
    ("qw_anim_encoder_add", _int, [_ptr, _ptr, _size, _int, _ptr]),
    ("qw_anim_encoder_assemble", _int, [_ptr, C.POINTER(_ptr), C.POINTER(_size)]),
    ("qw_create", _ptr, [_int]),
    ("qw_destroy", None, [_ptr]),
    ("qw_free", None, [_ptr]),
    ("qw_get_info", _int, [_ptr, _size, C.POINTER(_int), C.POINTER(_int)]),
    ("qw_set_limits", _int, [_ptr, _size, _size, _size]),
    ("qw_decode_status", _int, [_ptr, _ptr, _size, _int, _int, _ptr]),
    ("qw_encode_status", _int, [*_encode_args, C.POINTER(_ptr), C.POINTER(_size)]),
    ("qw_encode_into", _int, [*_encode_args, _ptr, _size, C.POINTER(_size)]),
    ("qw_session_encoder", _ptr, [_ptr]),
    ("qw_status_str", C.c_char_p, [_int]),
]:
    _fn = getattr(_lib, _symbol)
    _fn.restype = _result
    _fn.argtypes = _args

# Older libraries do not have it.
_check = getattr(_lib, "qw_check_status", None)
if _check:
    _check.restype, _check.argtypes = _int, [_ptr, _ptr, _size]


class WebPError(ValueError):
    """Codec failure with the native qw_status in code."""

    def __init__(self, code, message=None):
        self.code = code
        super().__init__(message or _lib.qw_status_str(code).decode("ascii"))


def _raise_for(status):
    if status == 2:
        raise MemoryError(_lib.qw_status_str(status).decode("ascii"))
    if status:
        raise WebPError(status)


def _limit(name, value, minimum=1):
    if type(value) is not int:
        raise TypeError(f"{name} must be an integer")
    if not minimum <= value <= _size(-1).value:
        raise ValueError(f"{name} must be between {minimum} and {_size(-1).value}")
    return value


# A read-only memoryview can point into the middle of a larger allocation.
# Py_buffer is part of CPython's stable ABI from 3.11. Older interpreters
# copy only this case. bytes and writable buffers have direct ctypes paths.
if implementation.name == "cpython" and version_info >= (3, 11):

    class _PyBuffer(C.Structure):
        _fields_ = [
            ("buf", _ptr),
            ("obj", _ptr),
            ("len", C.c_ssize_t),
            ("itemsize", C.c_ssize_t),
            ("readonly", _int),
            ("ndim", _int),
            ("format", _ptr),
            ("shape", _ptr),
            ("strides", _ptr),
            ("suboffsets", _ptr),
            ("internal", _ptr),
        ]

    _get_buffer = C.pythonapi["PyObject_GetBuffer"]
    _get_buffer.argtypes = (C.py_object, C.POINTER(_PyBuffer), _int)
    _get_buffer.restype = _int
    _release_buffer = C.pythonapi["PyBuffer_Release"]
    _release_buffer.argtypes = (C.POINTER(_PyBuffer),)
    _release_buffer.restype = None
else:
    _get_buffer = None


def _validate_view(view):
    if view.itemsize != 1 or not view.c_contiguous:
        raise TypeError("Expected a C-contiguous buffer of single-byte elements")


@contextmanager
def _read_buffer(value, max_length):
    # The caller owns a buffer export until the GIL-free native call ends.
    with memoryview(value) as view:
        _validate_view(view)
        n = view.nbytes
        if n > max_length:
            raise WebPError(5, "Buffer exceeds the input size limit")
        if not n:
            yield b"", 0
        elif not view.readonly:
            # The enclosing memoryview already pins the exporter. Keep no
            # extra ctypes export alive in the traceback of a failed call.
            yield C.addressof(C.c_uint8.from_buffer(view)), n
        elif _get_buffer is not None:
            buf = _PyBuffer()
            _get_buffer(view, C.byref(buf), 0)
            try:
                yield buf.buf, n
            finally:
                _release_buffer(C.byref(buf))
        else:
            yield view.tobytes(), n


def _encode_settings(lossless, quality, effort, width, height):
    if type(lossless) is not bool:
        raise TypeError("lossless must be a bool")
    if type(quality) is not int:
        raise TypeError("quality must be an integer")
    if not 0 <= quality <= 100:
        raise ValueError("quality must be between 0 and 100")
    if type(effort) is not int:
        raise TypeError("effort must be an integer")
    if not 0 <= effort <= (2 if lossless else 1):
        raise ValueError("effort must be 0 or 1, or 2 for lossless encoding")
    if lossless:
        return effort
    if width > 16383 or height > 16383:
        raise ValueError("Lossy WebP dimensions cannot exceed 16383")
    return 256 * (1 + effort) + quality


class OutputTooSmall(BufferError):
    """The destination was left untouched. The file needs `required` bytes."""

    def __init__(self, required):
        self.required = required
        super().__init__(f"Output buffer needs {required} bytes")


def _encode_surface(
    encoder, level, src, width, height, stride, alpha_lut, alpha_levels, output=None
):
    if alpha_lut is not None or alpha_levels is not None:
        if level < 256:
            raise ValueError("Alpha mapping requires lossy encoding")
        if alpha_lut is not None:
            if alpha_levels is not None:
                raise ValueError("Specify only one of alpha_lut and alpha_levels")
            with memoryview(alpha_lut) as view:
                _validate_view(view)
                if view.nbytes != 256:
                    raise ValueError("alpha_lut must contain exactly 256 bytes")
                alpha_lut = view.tobytes()
        elif type(alpha_levels) is not int:
            raise TypeError("alpha_levels must be an integer")
        elif not 2 <= alpha_levels <= 256:
            raise ValueError("alpha_levels must be between 2 and 256")
    args = (encoder, level, src, width, height, stride, alpha_lut, alpha_levels or 0)
    n = _size()
    if output is None:
        out = _ptr()
        status = _lib.qw_encode_status(*args, C.byref(out), C.byref(n))
    else:
        with memoryview(output) as dst:
            _validate_view(dst)
            if dst.readonly:
                raise TypeError("Expected a writable output buffer")
            capacity = dst.nbytes
            start = C.addressof(C.c_uint8.from_buffer(dst)) if capacity else 0
            if isinstance(src, int) and src < start + capacity:
                if start < src + stride * (height - 1) + width * 4:
                    raise ValueError("Input and output buffers overlap")
            status = _lib.qw_encode_into(*args, start, capacity, C.byref(n))
        if not status:
            return n.value
        if status == 8:
            raise OutputTooSmall(n.value)
    _raise_for(status)
    try:
        return C.string_at(out, n.value)
    finally:
        _lib.qw_free(out)


class Codec:
    """One reusable encoder/decoder per caller. Use threads=1 to disable parallel work.

    The default, threads=0, selects up to 16 tasks according to image size.
    """

    def __init__(
        self,
        *,
        threads: int = 0,
        max_input_bytes=DEFAULT_MAX_INPUT_BYTES,
        max_workspace_bytes=DEFAULT_MAX_WORKSPACE_BYTES,
        cache_limit=DEFAULT_CACHE_LIMIT,
    ):
        if type(threads) is not int:
            raise TypeError("threads must be an integer")
        if not 0 <= threads <= 16:
            raise ValueError("threads must be between 0 and 16")
        self._max_input = _limit("max_input_bytes", max_input_bytes)
        self._threads = threads
        self._workspace = _limit("max_workspace_bytes", max_workspace_bytes)
        _limit("cache_limit", cache_limit, 0)
        self._owner = current_thread()
        self._ctx = _lib.qw_create(threads)
        if not self._ctx:
            raise MemoryError("Could not allocate WebP workspace")
        self._release = finalize(self, _lib.qw_destroy, self._ctx)
        self._encoder = _lib.qw_session_encoder(self._ctx)
        if _lib.qw_set_limits(
            self._ctx, max_input_bytes, max_workspace_bytes, cache_limit
        ):
            self._release()
            raise ValueError("Invalid resource limits")

    def _check(self):
        if self._owner is not current_thread():
            raise RuntimeError("Use a separate Codec per thread")
        if not self._release.alive:
            raise RuntimeError("Closed codec")

    def close(self):
        if self._release.alive:
            self._check()
            self._release()

    def __enter__(self):
        self._check()
        return self

    def __exit__(self, *_):
        self.close()

    def encode(
        self,
        rgba,
        width: int | None = None,
        height: int | None = None,
        *,
        lossless: bool = False,
        quality: int = 75,
        effort: int = DEFAULT_EFFORT,
        alpha_lut=None,
        alpha_levels=None,
    ) -> bytes:
        """Encode a contiguous buffer of packed, unpremultiplied RGBA bytes.

        Omit both dimensions for a contiguous H×W×4 uint8 array.
        Keep the source unchanged until this call returns.

        Quality controls lossy color from 0 to 100. Set lossless=True to
        preserve every RGBA byte. Effort defaults to 1. Use 0 or 1, plus 2 for lossless.
        Map lossy alpha for this call with a 256-byte alpha_lut or with
        alpha_levels from 2 to 256. Both options apply even at quality 100.
        """
        if width is None and height is None:
            with memoryview(rgba) as view:
                if view.ndim != 3 or view.shape[2] != 4 or view.format != "B":
                    raise ValueError(
                        "Expected an H×W×4 uint8 RGBA array or explicit dimensions"
                    )
                if not view.c_contiguous:
                    raise ValueError("Make a C-contiguous copy of the RGBA array first")
                height, width, _ = view.shape
        elif width is None or height is None:
            raise TypeError("Provide both width and height or omit both")
        return self._encode_pixels(
            rgba,
            width,
            height,
            lossless,
            quality,
            effort,
            alpha_lut,
            alpha_levels,
            None,
        )

    def encode_into(
        self,
        rgba,
        width: int,
        height: int,
        output,
        *,
        lossless: bool = False,
        quality: int = 75,
        effort: int = DEFAULT_EFFORT,
        alpha_lut=None,
        alpha_levels=None,
    ) -> int:
        """Write one WebP directly into a contiguous writable byte buffer.

        Return the number of bytes written. The input and output must not
        overlap. A short buffer raises OutputTooSmall with the required size
        and leaves the buffer untouched. Options are the same as encode().
        """
        if output is None:
            raise TypeError("Expected a writable output buffer")
        return self._encode_pixels(
            rgba,
            width,
            height,
            lossless,
            quality,
            effort,
            alpha_lut,
            alpha_levels,
            output,
        )

    def _encode_pixels(
        self,
        rgba,
        width,
        height,
        lossless,
        quality,
        effort,
        alpha_lut,
        alpha_levels,
        output,
    ):
        self._check()
        if type(width) is not int or type(height) is not int:
            raise TypeError("Expected integer dimensions")
        if not (1 <= width <= 16384 and 1 <= height <= 16384):
            raise ValueError("Invalid RGBA dimensions")
        level = _encode_settings(lossless, quality, effort, width, height)
        needed = width * height * 4
        if type(rgba) is bytes:
            return self._encode(
                rgba, len(rgba), width, height, level, alpha_lut, alpha_levels, output
            )
        with _read_buffer(rgba, needed) as (src, size):
            return self._encode(
                src, size, width, height, level, alpha_lut, alpha_levels, output
            )

    def _encode(self, src, size, width, height, level, alpha_lut, alpha_levels, output):
        if size != width * height * 4:
            raise ValueError("Invalid RGBA byte count")
        return _encode_surface(
            self._encoder,
            level,
            src,
            width,
            height,
            width * 4,
            alpha_lut,
            alpha_levels,
            output,
        )

    def _dimensions(self, data, size, max_pixels):
        if type(max_pixels) is not int:
            raise TypeError("max_pixels must be an integer")
        if size > self._max_input:
            raise WebPError(5, "Image exceeds max_input_bytes")
        w, h = _int(), _int()
        _raise_for(_lib.qw_get_info(data, size, C.byref(w), C.byref(h)))
        width, height = w.value, h.value
        if width * height > max_pixels:
            raise WebPError(5, "Image exceeds max_pixels")
        return width, height

    def _decode(self, data, size, max_pixels, pixels):
        width, height = self._dimensions(data, size, max_pixels)
        needed = width * height * 4
        allocate = pixels is None
        if allocate:
            # A few damaged bytes can claim a large image.
            if _check:
                _raise_for(_check(self._ctx, data, size))
            pixels = bytearray(needed)
        with memoryview(pixels) as dst:
            _validate_view(dst)
            if dst.readonly:
                raise TypeError("Expected a writable output buffer")
            if dst.nbytes < needed:
                raise ValueError("Output buffer is too small")
            out = C.addressof(C.c_uint8.from_buffer(dst))
            if isinstance(data, int) and data < out + needed and out < data + size:
                raise ValueError("Input and output buffers overlap")
            _raise_for(_lib.qw_decode_status(self._ctx, data, size, width, height, out))
        if allocate:
            return width, height, pixels
        return width, height

    def decode(
        self, data, *, max_pixels=DEFAULT_MAX_PIXELS
    ) -> tuple[int, int, bytearray]:
        """Return (width, height, packed RGBA) after checking the pixel limit."""
        self._check()
        if type(data) is bytes:
            return self._decode(data, len(data), max_pixels, None)
        with _read_buffer(data, self._max_input) as (src, size):
            return self._decode(src, size, max_pixels, None)

    def decode_into(
        self, data, pixels, *, max_pixels=DEFAULT_MAX_PIXELS
    ) -> tuple[int, int]:
        """Write packed RGBA into a writable, contiguous single-byte buffer.

        Keep inputs unchanged and outputs exclusive until the call returns.
        Input and output must not overlap. On failure discard any output.
        """
        self._check()
        if pixels is None:
            raise TypeError("Expected a writable output buffer")
        if type(data) is bytes:
            return self._decode(data, len(data), max_pixels, pixels)
        with _read_buffer(data, self._max_input) as (src, size):
            return self._decode(src, size, max_pixels, pixels)

    def _animation_limits(self, max_pixels, max_frames, max_total_pixels):
        return (_size * 5)(
            _limit("max_pixels", max_pixels),
            self._max_input,
            self._workspace,
            _limit("max_frames", max_frames),
            _limit("max_total_pixels", max_total_pixels),
        )

    def encode_animation(
        self,
        frames,
        width: int,
        height: int,
        *,
        lossless=False,
        quality=75,
        effort=DEFAULT_EFFORT,
        loop_count=0,
        bgcolor=0,
        key_interval=64,
        max_pixels=DEFAULT_MAX_PIXELS,
        max_frames=DEFAULT_MAX_FRAMES,
        max_total_pixels=DEFAULT_MAX_TOTAL_PIXELS,
    ) -> bytes:
        """Encode an iterable of (packed RGBA, duration_ms) pairs. Zero loops means forever."""
        self._check()
        if _limit("width", width) > 16384 or _limit("height", height) > 16384:
            raise ValueError("Invalid RGBA dimensions")
        if (
            _limit("loop_count", loop_count, 0) > 65535
            or _limit("bgcolor", bgcolor, 0) > 0xFFFFFFFF
        ):
            raise ValueError("Invalid loop count or background color")
        _encode_settings(lossless, quality, effort, width, height)
        settings = (_int * 3)(lossless, quality, effort)
        limits = self._animation_limits(max_pixels, max_frames, max_total_pixels)
        enc, out, n = _ptr(), _ptr(), _size()
        _raise_for(
            _lib.qw_anim_encoder_new(
                width, height, loop_count, bgcolor, limits, C.byref(enc)
            )
        )
        try:
            _raise_for(_lib.qw_anim_encoder_set_threads(enc, self._threads))
            _raise_for(
                _lib.qw_anim_encoder_set_key_interval(
                    enc, _limit("key_interval", key_interval, 0)
                )
            )
            needed = 4 * width * height
            for rgba, duration in frames:
                if _limit("duration_ms", duration, 0) > 0xFFFFFF:
                    raise ValueError("Frame duration exceeds 24 bits")
                with _read_buffer(rgba, needed) as (src, size):
                    if size != needed:
                        raise ValueError("Invalid RGBA byte count")
                    _raise_for(
                        _lib.qw_anim_encoder_add(
                            enc, src, 4 * width, duration, settings
                        )
                    )
            _raise_for(_lib.qw_anim_encoder_assemble(enc, C.byref(out), C.byref(n)))
            return C.string_at(out, n.value)
        finally:
            _lib.qw_free(out)
            _lib.qw_anim_encoder_free(enc)

    def decode_animation(
        self,
        data,
        *,
        max_pixels=DEFAULT_MAX_PIXELS,
        max_frames=DEFAULT_MAX_FRAMES,
        max_total_pixels=DEFAULT_MAX_TOTAL_PIXELS,
    ) -> Animation:
        """Return full RGBA canvases and durations in milliseconds, in display order."""
        self._check()
        limits = self._animation_limits(max_pixels, max_frames, max_total_pixels)
        dec, rgba, end = _ptr(), _ptr(), C.c_uint64()
        with _read_buffer(data, self._max_input) as (src, size):
            _raise_for(_lib.qw_animation_open(src, size, limits, C.byref(dec)))
            try:
                _raise_for(_lib.qw_animation_set_threads(dec, self._threads))
                info = _lib.qw_animation_info(dec).contents
                frames = []
                for _ in range(info.frame_count):
                    start = end.value
                    _raise_for(_lib.qw_animation_next(dec, C.byref(rgba), C.byref(end)))
                    pixels = C.string_at(rgba, 4 * info.width * info.height)
                    frames.append((pixels, end.value - start))
                return Animation(
                    info.width, info.height, info.loop_count, info.bgcolor, frames
                )
            finally:
                _lib.qw_animation_free(dec)


def encode(
    rgba,
    width: int | None = None,
    height: int | None = None,
    *,
    lossless: bool = False,
    quality: int = 75,
    effort: int = DEFAULT_EFFORT,
    alpha_lut=None,
    alpha_levels=None,
) -> bytes:
    """Encode packed RGBA or an H×W×4 uint8 array with Codec.encode options."""
    with Codec(cache_limit=0) as codec:
        return codec.encode(
            rgba,
            width,
            height,
            lossless=lossless,
            quality=quality,
            effort=effort,
            alpha_lut=alpha_lut,
            alpha_levels=alpha_levels,
        )


def decode(data, *, max_pixels=DEFAULT_MAX_PIXELS) -> tuple[int, int, bytearray]:
    """Return width, height and packed RGBA bytes for a still WebP."""
    with Codec(cache_limit=0) as codec:
        return codec.decode(data, max_pixels=max_pixels)


def encode_animation(
    frames,
    width: int,
    height: int,
    *,
    lossless=False,
    quality=75,
    effort=DEFAULT_EFFORT,
    loop_count=0,
    bgcolor=0,
    key_interval=64,
    max_pixels=DEFAULT_MAX_PIXELS,
    max_frames=DEFAULT_MAX_FRAMES,
    max_total_pixels=DEFAULT_MAX_TOTAL_PIXELS,
) -> bytes:
    """Encode (RGBA, duration_ms) pairs with Codec.encode_animation options."""
    with Codec(cache_limit=0) as codec:
        return codec.encode_animation(
            frames,
            width,
            height,
            lossless=lossless,
            quality=quality,
            effort=effort,
            loop_count=loop_count,
            bgcolor=bgcolor,
            key_interval=key_interval,
            max_pixels=max_pixels,
            max_frames=max_frames,
            max_total_pixels=max_total_pixels,
        )


def decode_animation(
    data,
    *,
    max_pixels=DEFAULT_MAX_PIXELS,
    max_frames=DEFAULT_MAX_FRAMES,
    max_total_pixels=DEFAULT_MAX_TOTAL_PIXELS,
) -> Animation:
    """Return full canvases and timings with Codec.decode_animation limits."""
    with Codec(cache_limit=0) as codec:
        return codec.decode_animation(
            data,
            max_pixels=max_pixels,
            max_frames=max_frames,
            max_total_pixels=max_total_pixels,
        )
