"""Still WebP for packed RGBA8 on Apple Silicon or Windows x64. One codec per thread."""

import ctypes as C
from pathlib import Path
from sys import platform
from threading import current_thread
from weakref import finalize


def _library_path():
    root = Path(__file__).resolve().parent
    if platform != "win32":
        return root / ".cache/tuned.dylib"
    if C.sizeof(C.c_void_p) != 8:
        raise OSError("QuickWebP needs 64-bit x86 Python on Windows")
    # Check the CPU that actually executes the code. A compatibility layer's
    # reported Windows features can differ from the guest instruction set.
    probe = root / "_qw_cpu.dll"
    if not probe.is_file():
        return root / "quickwebp.dll"
    detect = C.CDLL(str(probe)).qw_cpu_level
    detect.argtypes = []
    detect.restype = C.c_int
    level = detect()
    for folder, required in (("avx2", 2), ("ssse3", 1)):
        dll = root / folder / "quickwebp.dll"
        if level >= required and dll.is_file():
            return dll
    return root / "quickwebp.dll"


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
    _fn = getattr(_lib, _symbol)
    _fn.restype = _result
    _fn.argtypes = _args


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


class Codec:
    """One reusable encoder/decoder per caller. Use threads=1 to disable parallel work.

    The default, threads=0, selects up to 16 tasks according to image size.
    The legacy pipeline flag maps False to one worker and True to two.
    """

    def __init__(self, *, threads=None, pipeline=None):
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
        self._owner = current_thread()
        self._ctx = _lib.create(threads)
        if not self._ctx:
            raise MemoryError("Could not allocate WebP workspace")
        self._release = finalize(self, _lib.destroy, self._ctx)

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
        self, rgba: bytes, width: int, height: int, *, mode: str = "fast", quality=None
    ) -> bytes:
        """Encode packed, unpremultiplied RGBA.

        Fast and compact preserve all bytes. Lossy and lossy-compact take
        integer quality 0..100 (default 75), preserve alpha and can change RGB
        even at quality 100. Lossy-compact spends slightly more time on
        prediction and rate-distortion quantization for smaller files.
        """
        self._check()
        if type(rgba) is not bytes or type(width) is not int or type(height) is not int:
            raise TypeError("Expected bytes and two integer dimensions")
        if not (
            1 <= width <= 16384
            and 1 <= height <= 16384
            and len(rgba) == 4 * width * height
        ):
            raise ValueError("Invalid RGBA dimensions or byte count")
        level = _encode_mode(mode, quality, width, height)
        out = _ptr()
        n = _lib.encode_image(self._ctx, level, rgba, width, height, C.byref(out))
        if not n:
            raise ValueError("Encoding failed")
        try:
            return C.string_at(out, n)
        finally:
            _lib.release_image(level, out)

    def _dimensions(self, data, max_pixels):
        self._check()
        if type(data) is not bytes:
            raise TypeError("Expected bytes")
        if type(max_pixels) is not int:
            raise TypeError("max_pixels must be an integer")
        w, h = _int(), _int()
        if _lib.wll_get_info(data, len(data), C.byref(w), C.byref(h)):
            raise ValueError("Expected a still WebP")
        width, height = w.value, h.value
        if width * height > max_pixels:
            raise ValueError("Image exceeds max_pixels")
        return width, height

    def _decode(self, data, width, height, pixels):
        # Pin the complete bytearray for the duration of the GIL-free call.
        buf = C.c_uint8.from_buffer(pixels)
        if not _lib.decode_image(
            self._ctx, 0, data, len(data), width, height, C.byref(buf)
        ):
            raise ValueError("Decoding failed")

    def decode(
        self, data: bytes, *, max_pixels=32_000_000
    ) -> tuple[int, int, bytearray]:
        """Return (width, height, packed RGBA). Check the pixel limit before allocating."""
        width, height = self._dimensions(data, max_pixels)
        pixels = bytearray(width * height * 4)
        self._decode(data, width, height, pixels)
        return width, height, pixels

    def decode_into(
        self, data: bytes, pixels: bytearray, *, max_pixels=32_000_000
    ) -> tuple[int, int]:
        """Write packed RGBA into the start of pixels and return (width, height).

        The buffer must be exclusively available until this call returns.
        Its contents are unspecified if the native decoder fails.
        """
        width, height = self._dimensions(data, max_pixels)
        if type(pixels) is not bytearray:
            raise TypeError("Expected a bytearray output buffer")
        if len(pixels) < width * height * 4:
            raise ValueError("Output buffer is too small")
        self._decode(data, width, height, pixels)
        return width, height
