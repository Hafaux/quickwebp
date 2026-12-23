"""Still WebP for packed RGBA8. Reuse one Codec per calling thread."""

import ctypes as C
from contextlib import contextmanager
from pathlib import Path
from sys import implementation, platform, version_info
from threading import current_thread
from weakref import finalize

__version__ = "0.5.0"
DEFAULT_MAX_PIXELS = 32_000_000
DEFAULT_MAX_INPUT_BYTES = 256 << 20
DEFAULT_MAX_WORKSPACE_BYTES = 512 << 20
DEFAULT_CACHE_LIMIT = 256 << 20


_ROOT = Path(__file__).resolve().parent
if (
    _ROOT.parts[-2:] == ("bindings", "python")
    and (_ROOT.parents[1] / "src/sources.txt").is_file()
):
    _ROOT = _ROOT.parents[1]  # Native development builds live in the checkout's .cache.


def _library_path():
    root = _ROOT
    # Wheels install private native libraries next to both Python modules.
    # A source checkout and the older standalone ZIPs use .cache on Unix.
    bundled = root / "_quickwebp"
    if platform == "darwin":
        library = bundled / "libquickwebp.dylib"
        return library if library.is_file() else root / ".cache/tuned.dylib"
    if platform == "linux":
        name = "libquickwebp.so"
        if not (bundled / name).is_file():
            bundled = root / ".cache"
        return _select_x86(
            bundled,
            name,
            "_qw_cpu.so",
            "glibc-hwcaps/x86-64-v3",
            "glibc-hwcaps/x86-64-v2",
        )
    if platform != "win32":
        raise OSError("QuickWebP supports macOS, Linux and Windows x64")
    if C.sizeof(C.c_void_p) != 8:
        raise OSError("QuickWebP needs 64-bit x86 Python on Windows")
    if (bundled / "quickwebp.dll").is_file():
        root = bundled
    return _select_x86(root, "quickwebp.dll", "_qw_cpu.dll", "avx2", "ssse3")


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
for _symbol, _result, _args in [
    ("create", _ptr, [_int]),
    ("destroy", None, [_ptr]),
    ("encode_image", _size, [_ptr, _int, _ptr, _int, _int, C.POINTER(_ptr)]),
    ("release_image", None, [_int, _ptr]),
    ("wll_get_info", _int, [_ptr, _size, C.POINTER(_int), C.POINTER(_int)]),
    ("decode_image", _int, [_ptr, _int, _ptr, _size, _int, _int, _ptr]),
]:
    if not _symbol.startswith("wll_") and hasattr(_lib, "qw_create"):
        _fn = getattr(_lib, "qw_" + _symbol)
        setattr(_lib, _symbol, _fn)
    else:
        _fn = getattr(_lib, _symbol)
    _fn.restype = _result
    _fn.argtypes = _args


_set_limits = getattr(_lib, "qw_set_limits", None)
_decode_status = getattr(_lib, "qw_decode_status", None)
if _set_limits is None or _decode_status is None:
    if (
        _library.parent.name == "_quickwebp"
        or _library.parent.parent.name == "glibc-hwcaps"
    ):
        raise ImportError("QuickWebP needs matching Python and native libraries")
    import warnings

    warnings.warn(
        "Legacy WebP library loaded without native workspace limits. Rebuild the library.",
        RuntimeWarning,
        stacklevel=2,
    )
if _set_limits is not None:
    _set_limits.restype = _int
    _set_limits.argtypes = [_ptr, _size, _size, _size]
if _decode_status is not None:
    _decode_status.restype = _int
    _decode_status.argtypes = [_ptr, _ptr, _size, _int, _int, _ptr]


_encode_status = getattr(_lib, "qw_encode_status", None)
_encode_into = getattr(_lib, "qw_encode_into", None)
if _encode_status is not None:
    _encode_status.restype = _int
    _encode_args = [_ptr, _int, _ptr, _int, _int, _size, _ptr, _int]
    _encode_status.argtypes = [*_encode_args, C.POINTER(_ptr), C.POINTER(_size)]
    if _encode_into is not None:
        _encode_into.restype = _int
        _encode_into.argtypes = [*_encode_args, _ptr, _size, C.POINTER(_size)]
    _lib.qw_session_encoder.restype = _ptr
    _lib.qw_session_encoder.argtypes = [_ptr]
    _lib.wll_status_str.restype = C.c_char_p
    _lib.wll_status_str.argtypes = [_int]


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
            raise ValueError("Buffer exceeds the input size limit")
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


def _encode_mode(mode, quality, width, height):
    """Translate the public modes to the in-memory bridge and validate shared limits."""
    if mode in ("lossy", "lossy-compact"):
        if width > 16383 or height > 16383:
            raise ValueError("Lossy WebP dimensions cannot exceed 16383")
        if quality is None:
            quality = 75
        if type(quality) is not int:
            raise TypeError("quality must be an integer")
        if not 0 <= quality <= 100:
            raise ValueError("quality must be between 0 and 100")
        return (512 if mode == "lossy-compact" else 256) + quality
    if mode not in ("fast", "compact"):
        raise ValueError("mode must be 'fast', 'compact', 'lossy' or 'lossy-compact'")
    if quality is not None:
        raise ValueError("quality requires mode='lossy' or mode='lossy-compact'")
    return int(mode == "compact")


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
            raise ValueError("Alpha mapping requires a lossy mode")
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
        status = _encode_status(*args, C.byref(out), C.byref(n))
    else:
        if _encode_into is None:
            raise RuntimeError("Rebuild the native library to encode into a buffer")
        with memoryview(output) as dst:
            _validate_view(dst)
            if dst.readonly:
                raise TypeError("Expected a writable output buffer")
            capacity = dst.nbytes
            start = C.addressof(C.c_uint8.from_buffer(dst)) if capacity else 0
            if isinstance(src, int) and src < start + capacity:
                if start < src + stride * (height - 1) + width * 4:
                    raise ValueError("Input and output buffers overlap")
            status = _encode_into(*args, start, capacity, C.byref(n))
        if not status:
            return n.value
        if status == 8:
            raise OutputTooSmall(n.value)
    if status:
        reason = _lib.wll_status_str(status).decode("ascii")
        if status == 2:
            raise MemoryError(reason)
        raise ValueError(reason)
    try:
        return C.string_at(out, n.value)
    finally:
        _lib.release_image(level, out)


class Codec:
    """One reusable encoder/decoder per caller. Use threads=1 to disable parallel work.

    The default, threads=0, selects up to 16 tasks according to image size.
    The legacy pipeline flag maps False to one worker and True to two.
    """

    def __init__(
        self,
        *,
        threads=None,
        pipeline=None,
        max_input_bytes=DEFAULT_MAX_INPUT_BYTES,
        max_workspace_bytes=DEFAULT_MAX_WORKSPACE_BYTES,
        cache_limit=DEFAULT_CACHE_LIMIT,
    ):
        if pipeline is not None:
            if type(pipeline) is not bool:
                raise TypeError("pipeline must be a bool")
            if threads is not None:
                raise ValueError("Specify only one of threads and pipeline")
            threads = 2 if pipeline else 1
        if threads is None:
            threads = 0
        if type(threads) is not int:
            raise TypeError("threads must be an integer")
        if not 0 <= threads <= 16:
            raise ValueError("threads must be between 0 and 16")
        self._max_input = _limit("max_input_bytes", max_input_bytes)
        _limit("max_workspace_bytes", max_workspace_bytes)
        _limit("cache_limit", cache_limit, 0)
        if _set_limits is None and (
            max_workspace_bytes != DEFAULT_MAX_WORKSPACE_BYTES
            or cache_limit != DEFAULT_CACHE_LIMIT
        ):
            raise RuntimeError(
                "Rebuild the native library to configure resource limits"
            )
        self._owner = current_thread()
        self._ctx = _lib.create(threads)
        if not self._ctx:
            raise MemoryError("Could not allocate WebP workspace")
        self._release = finalize(self, _lib.destroy, self._ctx)
        if _encode_status is not None:
            self._encoder = _lib.qw_session_encoder(self._ctx)
        if _set_limits is not None and _set_limits(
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
        width: int,
        height: int,
        *,
        mode: str = "fast",
        quality=None,
        alpha_lut=None,
        alpha_levels=None,
    ) -> bytes:
        """Encode a contiguous buffer of packed, unpremultiplied RGBA bytes.

        Keep the source unchanged until this call returns.

        Fast and compact preserve all bytes. Lossy and lossy-compact take
        integer quality 0..100 (default 75), preserve alpha by default and can change RGB
        even at quality 100. Lossy-compact spends slightly more time on
        prediction and rate-distortion quantization for smaller files.
        Map lossy alpha for this call with a 256-byte alpha_lut or with
        alpha_levels from 2 to 256. Both options apply even at quality 100.
        """
        return self._encode_pixels(
            rgba, width, height, mode, quality, alpha_lut, alpha_levels, None
        )

    def encode_into(
        self,
        rgba,
        width: int,
        height: int,
        output,
        *,
        mode: str = "fast",
        quality=None,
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
            rgba, width, height, mode, quality, alpha_lut, alpha_levels, output
        )

    def _encode_pixels(
        self, rgba, width, height, mode, quality, alpha_lut, alpha_levels, output
    ):
        self._check()
        if type(width) is not int or type(height) is not int:
            raise TypeError("Expected integer dimensions")
        if not (1 <= width <= 16384 and 1 <= height <= 16384):
            raise ValueError("Invalid RGBA dimensions")
        level = _encode_mode(mode, quality, width, height)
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
        if _encode_status is not None:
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
        if output is not None:
            raise RuntimeError("Rebuild the native library to encode into a buffer")
        if alpha_lut is not None or alpha_levels is not None:
            raise RuntimeError("Rebuild the native library to configure alpha")
        out = _ptr()
        n = _lib.encode_image(self._ctx, level, src, width, height, C.byref(out))
        if not n:
            raise ValueError("Encoding failed")
        try:
            return C.string_at(out, n)
        finally:
            _lib.release_image(level, out)

    def _dimensions(self, data, size, max_pixels):
        if type(max_pixels) is not int:
            raise TypeError("max_pixels must be an integer")
        if size > self._max_input:
            raise ValueError("Image exceeds max_input_bytes")
        w, h = _int(), _int()
        if _lib.wll_get_info(data, size, C.byref(w), C.byref(h)):
            raise ValueError("Expected a still WebP")
        width, height = w.value, h.value
        if width * height > max_pixels:
            raise ValueError("Image exceeds max_pixels")
        return width, height

    def _decode(self, data, size, max_pixels, pixels):
        width, height = self._dimensions(data, size, max_pixels)
        needed = width * height * 4
        allocate = pixels is None
        if allocate:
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
            if _decode_status is not None:
                status = _decode_status(self._ctx, data, size, width, height, out)
                if status == 2:
                    raise MemoryError("Could not allocate WebP workspace")
                if status == 5:
                    raise ValueError("Image exceeds decoder resource limits")
                if status:
                    raise ValueError("Decoding failed")
            elif not _lib.decode_image(self._ctx, 0, data, size, width, height, out):
                raise ValueError("Decoding failed")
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
