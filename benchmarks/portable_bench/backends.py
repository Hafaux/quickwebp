"""Public-API codec adapters for QuickWebP (bytes only) and optional Pillow libwebp."""

from __future__ import annotations

import importlib
import importlib.util
import io
import sys
from pathlib import Path
from typing import Any


def locate_and_import_quickwebp(quickwebp_dir: Path | None = None) -> Any:
    """Import the shipped `quickwebp` module using only standard module discovery."""
    if quickwebp_dir is not None:
        resolved = quickwebp_dir.resolve()
        if (resolved / "bindings/python/quickwebp.py").is_file():
            resolved /= "bindings/python"
        if not (resolved / "quickwebp.py").is_file():
            raise ValueError(f"No quickwebp.py in {resolved}")
        sys.path.insert(0, str(resolved))
        module = importlib.import_module("quickwebp")
        if Path(module.__file__).resolve().parent != resolved:
            raise ValueError(
                f"A different quickwebp module is already loaded: {module.__file__}"
            )
        return module

    if importlib.util.find_spec("quickwebp") is not None:
        return importlib.import_module("quickwebp")

    # Fall back to the source build beside this runner. An extracted
    # package elsewhere can be selected explicitly with --quickwebp-dir.
    source = Path(__file__).resolve().parent.parent.parent / "bindings/python"
    if (source / "quickwebp.py").is_file():
        return locate_and_import_quickwebp(source)

    raise ImportError(
        "Could not locate quickwebp.py. Run from the QuickWebP root or pass --quickwebp-dir."
    )


def detect_pillow() -> dict[str, Any]:
    """Detect optional Pillow installation and WebP/libwebp support without failing."""
    try:
        import PIL
        from PIL import Image, features  # noqa: F401
    except Exception as exc:
        return {
            "available": False,
            "version": None,
            "webp_supported": False,
            "libwebp_version": None,
            "webp_anim_supported": False,
            "unavailable_reason": f"Pillow not installed ({exc})",
        }

    webp_ok = bool(features.check("webp"))
    webp_ver = features.version("webp") if webp_ok else None
    return {
        "available": True,
        "version": getattr(PIL, "__version__", None),
        "webp_supported": webp_ok,
        "libwebp_version": webp_ver,
        "unavailable_reason": None
        if webp_ok
        else "Pillow is installed without WebP support",
    }


class QuickWebPAdapter:
    """Thin wrapper over quickwebp.Codec public API using strict `bytes` inputs."""

    backend_name = "quickwebp"

    def __init__(self, quickwebp_mod: Any, *, threads: int) -> None:
        self.threads = int(threads)
        self._codec = quickwebp_mod.Codec(threads=self.threads)

    def close(self) -> None:
        self._codec.close()

    def __enter__(self) -> QuickWebPAdapter:
        return self

    def __exit__(self, *_: Any) -> None:
        self.close()

    def encode(
        self,
        rgba: bytes,
        width: int,
        height: int,
        *,
        mode: str,
        quality: int | None = None,
    ) -> bytes:
        if mode in ("fast", "compact"):
            return self._codec.encode(
                rgba, width, height, lossless=True, effort=int(mode == "compact")
            )
        if mode in ("lossy", "lossy-compact"):
            return self._codec.encode(
                rgba,
                width,
                height,
                effort=int(mode == "lossy-compact"),
                quality=75 if quality is None else int(quality),
            )
        raise ValueError(f"Unsupported QuickWebP mode: {mode!r}")

    def decode(self, webp_bytes: bytes) -> tuple[int, int, bytearray]:
        return self._codec.decode(webp_bytes)

    def decode_into(self, webp_bytes: bytes, output: bytearray) -> tuple[int, int]:
        return self._codec.decode_into(webp_bytes, output)


class PillowAdapter:
    """Optional reference adapter using Pillow's public in-memory WebP API."""

    backend_name = "pillow"

    def __init__(self) -> None:
        from PIL import Image

        self._Image = Image

    def close(self) -> None:
        pass

    def __enter__(self) -> PillowAdapter:
        return self

    def __exit__(self, *_: Any) -> None:
        self.close()

    def encode(
        self,
        rgba: bytes,
        width: int,
        height: int,
        *,
        mode: str,
        quality: int | None = None,
    ) -> bytes:
        im = self._Image.frombytes("RGBA", (width, height), rgba)
        buf = io.BytesIO()
        if mode == "lossless-m0":
            im.save(buf, format="WEBP", lossless=True, exact=True, method=0)
        elif mode == "lossless-m4":
            im.save(buf, format="WEBP", lossless=True, exact=True, method=4)
        elif mode == "lossy-m0":
            im.save(
                buf,
                format="WEBP",
                lossless=False,
                quality=75 if quality is None else int(quality),
                method=0,
            )
        elif mode == "lossy-m4":
            im.save(
                buf,
                format="WEBP",
                lossless=False,
                quality=75 if quality is None else int(quality),
                method=4,
            )
        else:
            raise ValueError(f"Unsupported Pillow mode: {mode!r}")
        return buf.getvalue()

    def decode(self, webp_bytes: bytes) -> tuple[int, int, bytes]:
        with self._Image.open(io.BytesIO(webp_bytes)) as im:
            rgba_im = im if im.mode == "RGBA" else im.convert("RGBA")
            data = rgba_im.tobytes()
            return rgba_im.width, rgba_im.height, data
