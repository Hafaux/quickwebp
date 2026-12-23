"""Generate the actual bytes fed to every candidate once, before timing."""

import ctypes as C
import hashlib
import json
import os
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "bindings/python"))
clt = Path("/Library/Developer/CommandLineTools")
if (clt / "usr" / "bin" / "clang").exists():
    os.environ.setdefault("DEVELOPER_DIR", str(clt))
import bench  # noqa: E402 - apply the toolchain before loading the native adapters

cache = root / ".work" / "corpus"
# Order is part of the packed QOI fixture format. These are external
# controls only. The .fast extension always means stock WLL Fast.
sources = {
    "fast": "WLL Fast",
    "z0": "libwebp z0",
    "z6": "libwebp z6",
    "zen": "zenwebp",
    "rust": "image-webp",
}
pools = {
    "gallery": sorted(Path(".cache").glob("*.png")),
    "kodak": sorted(Path(".cache/kodak").glob("*.png")),
    "misc": sorted(Path(".holdout").glob("*.png")),
}


def fixtures(groups=("gallery", "kodak", "misc")):
    for group in groups:
        for record in json.loads((cache / group / "index.json").read_text()):
            yield group, record, cache / group / record["id"]


def load(groups=("gallery", "kodak", "misc"), kinds=tuple(sources)):
    for group, r, base in fixtures(groups):
        raw = base.with_suffix(".rgba").read_bytes()
        files = {k: base.with_suffix("." + k).read_bytes() for k in kinds}
        yield group, r["id"], (r["w"], r["h"], raw), files


def prepare(group, paths):
    enc, dec = bench.codecs(True)
    enc["libwebp z6"] = bench.Codec(bench.stock, 7)
    out = cache / group
    out.mkdir(parents=True, exist_ok=True)
    records = []
    for path in paths:
        base = out / path.stem
        im = bench.read(path)
        w, h, raw = im
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        records.append(dict(id=path.stem, w=w, h=h, sha256=digest))
        pixels = C.create_string_buffer(len(raw))
        for kind, name in sources.items():
            f = enc[name].encode(im, True)
            C.memset(pixels, 0xA5, len(raw))
            dec["libwebp"].decode(im, f, pixels)
            if pixels.raw != raw:
                raise ValueError((path, kind, "libwebp pixel mismatch"))
            target = base.with_suffix("." + kind)
            if kind == "fast" and target.exists():
                if target.read_bytes() != f:
                    raise ValueError(f"{target} differs from stock WLL Fast")
            else:
                target.write_bytes(f)
        base.with_suffix(".rgba").write_bytes(raw)
    (out / "index.json").write_text(json.dumps(records, indent=2) + "\n")
    print(
        group, len(records), sum(r["w"] * r["h"] for r in records), "pixels", flush=True
    )


if __name__ == "__main__":
    assert [len(paths) for paths in pools.values()] == [10, 24, 30], (
        "Run ./benchmarks/native/build.sh and ./benchmarks/native/prepare-misc.sh first"
    )
    for group, paths in pools.items():
        prepare(group, paths)
