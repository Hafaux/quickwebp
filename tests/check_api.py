"""Cross-check the Python API including buffer boundaries and thread ownership."""

import sys
from concurrent.futures import ThreadPoolExecutor
from io import BytesIO
from pathlib import Path
from unittest import TestCase

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bindings/python"))
from quickwebp import Codec  # noqa: E402

raises = TestCase().assertRaises
paths = sorted(Path(".cache").glob("*.png")) + sorted(
    Path(".cache/kodak").glob("*.png")
)
if not paths:
    raise RuntimeError(
        "Run ./benchmarks/native/build.sh to get the reference images first"
    )
controls = {}
for settings in (
    dict(pipeline=False),
    dict(pipeline=True),
    {},
    dict(threads=3),
    dict(threads=16),
):
    with Codec(**settings) as codec:
        for i, path in enumerate(paths):
            with Image.open(path) as src:
                w, h = src.size
                rgba = src.convert("RGBA")
                raw = rgba.tobytes()
            if path not in controls:
                # Exercise the reverse direction, including VP8 predictions
                # and alpha streams produced outside QuickWebP.
                stream = BytesIO()
                rgba.save(
                    stream, "WEBP", quality=(10, 60, 85, 100)[i % 4], method=i % 7
                )
                controls[path] = stream.getvalue()
            with Image.open(BytesIO(controls[path])) as decoded:
                assert codec.decode(controls[path]) == (
                    w,
                    h,
                    decoded.convert("RGBA").tobytes(),
                )
            storage = bytearray(len(raw) + 7)
            for mode in ("fast", "compact", "lossy", "lossy-compact"):
                data = codec.encode(raw, w, h, mode=mode)
                with Image.open(BytesIO(data)) as decoded:
                    assert decoded.size == (w, h)
                    reference = decoded.convert("RGBA").tobytes()
                if mode in ("lossy", "lossy-compact"):
                    assert reference[3::4] == raw[3::4]
                else:
                    assert reference == raw
                assert codec.decode(data) == (w, h, reference)
                storage[:] = b"\x91" * len(storage)
                assert codec.decode_into(data, storage) == (w, h)
                assert storage[:-7] == reference and storage[-7:] == b"\x91" * 7
                with raises(ValueError):
                    codec.decode(data, max_pixels=w * h - 1)
                with raises(ValueError):
                    codec.decode_into(data, storage, max_pixels=w * h - 1)
                with raises(ValueError):
                    codec.decode_into(data, bytearray(len(raw) - 1))
                with raises(TypeError):
                    codec.decode_into(data, bytes(len(raw)))
        with ThreadPoolExecutor(1) as pool:
            with raises(RuntimeError):
                pool.submit(codec.encode, b"RGBA", 1, 1).result()
        with raises(ValueError):
            codec.encode(b"RGBA", 1, 1, mode="unknown")
        with raises(ValueError):
            codec.encode(b"RGBA", 2, 1)
        with raises(TypeError):
            codec.encode(b"RGBA", True, 1)
        one = codec.encode(b"ABC\0", 1, 1)
        assert codec.encode(b"ABC\0", 1, 1, mode="fast") == one
        assert codec.decode(one) == (1, 1, b"ABC\0")
    with raises(RuntimeError):
        codec.encode(b"RGBA", 1, 1)
    codec.close()

for setting in (dict(threads=-1), dict(threads=17), dict(threads=0, pipeline=False)):
    with raises(ValueError):
        Codec(**setting)
for setting in (dict(threads=False), dict(pipeline=0), dict(threads="auto")):
    with raises(TypeError):
        Codec(**setting)
print(
    f"Verified Python API, four modes and five scheduling configurations on {len(paths)} inputs."
)
