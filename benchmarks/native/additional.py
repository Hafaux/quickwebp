"""Prepare unrelated small graphics and image-codec test files without running QuickWebP."""

import ctypes
import hashlib
import io
import json
import struct
import subprocess
import tarfile
from collections import Counter
from pathlib import Path

import qoi
from corpus import bench, load, sources
from native_timer import decode_ms
from PIL import Image

# Twitter Twemoji v14.0.2 (graphics under CC BY 4.0) and libjxl testdata.
# Only hashes, sizes and results belong in the repository.
ARCHIVES = {
    "twemoji": (
        "twitter/twemoji",
        "7a3dad4a4da30497093dab22eafba135f02308e1",
        "13d9df947d58bd96a9f8426828d83fbe91513b99e5c7f0324e2f1bc2bf576ecd",
    ),
    "testdata": (
        "libjxl/testdata",
        "73695d303670c90e4d506ea89d9901b081385089",
        "380a58890e11513d34f1ed1e686e3c2cee97931cc9faaa80b33fd6c8d2640301",
    ),
}
FOLDER = Path(".work/more")


def download(name):
    repo, rev, expected = ARCHIVES[name]
    path = FOLDER / (name + ".tar.gz")
    dl = path if path.exists() else path.with_suffix(".part")
    if not path.exists():
        url = f"https://codeload.github.com/{repo}/tar.gz/{rev}"
        subprocess.run(["curl", "-fsSL", "--retry", "3", url, "-o", dl], check=True)
    with dl.open("rb") as f:
        hashed = hashlib.sha256()
        while chunk := f.read(1 << 20):
            hashed.update(chunk)
    if hashed.hexdigest() != expected:
        raise ValueError(f"{name} archive hash mismatch")
    if dl != path:
        dl.replace(path)
    return path


def digest(b):
    return hashlib.sha256(b).hexdigest()


def png_files():
    for pool in ARCHIVES:
        with tarfile.open(download(pool)) as archive:
            for item in archive:
                if not item.isfile() or not item.name.lower().endswith(".png"):
                    continue
                name = pool + "/" + item.name.split("/", 1)[1]
                data = archive.extractfile(item).read()
                yield pool, name, data


def pictures(files, previous):
    known = {
        (r["w"], r["h"], r["rgba"]): r["name"]
        for r in json.loads(qoi.index.read_text())
        if "rgba" in r
    }
    for group, key, (w, h, raw), _ in load(kinds=()):
        known[(w, h, digest(raw))] = f"{group}/{key}"
    for r in previous:
        known[(r["w"], r["h"], r["rgba"])] = r["name"]
    seen = {}
    for pool, name, data in files:
        if not data.startswith(b"\x89PNG\r\n\x1a\n"):
            raise ValueError(name)
        w, h, bits = struct.unpack(">IIB", data[16:25])
        row = dict(name=name, pool=pool, w=w, h=h, bits=bits, original=digest(data))
        if bits > 8 or max(w, h) > 16384:
            yield {**row, "excluded": "outside RGBA8 or VP8L dimensions"}, None
            continue
        with Image.open(io.BytesIO(data), formats=["PNG"]) as im:
            if im.size != (w, h):
                raise ValueError(name)
            if getattr(im, "n_frames", 1) > 1:
                yield {**row, "excluded": "animation"}, None
                continue
            raw = im.convert("RGBA").tobytes()
        row["rgba"] = digest(raw)
        key = w, h, row["rgba"]
        if key in known:
            yield {**row, "overlap": known[key]}, None
        elif key in seen:
            yield {**row, "duplicate": seen[key]}, None
        else:
            seen[key] = name
            yield row, (w, h, raw)


def prepare(folder=FOLDER, files=None, previous=()):
    folder.mkdir(exist_ok=True, parents=True)
    pack = folder / "inputs.bin"
    manifest = folder / "inputs.json"
    if files is None:
        files = png_files()
    # Match the five test streams from the main comparison.
    enc = {
        "fast": bench.Codec(bench.stock, 0),
        "z0": bench.Codec(bench.stock, 1),
        "z6": bench.Codec(bench.stock, 7),
        "zen": bench.Codec(bench.challengers, 0),
        "rust": bench.Codec(bench.challengers, 1),
    }
    ref = bench.Codec(bench.stock, 1)
    rows = []
    tmp = pack.with_suffix(".part")
    with tmp.open("wb") as file:
        for i, (r, img) in enumerate(pictures(files, previous)):
            rows.append(r)
            if img is None:
                continue
            r["offset"] = file.tell()
            r["bytes"] = {}
            r["streams"] = {}
            file.write(img[2])
            out = ctypes.create_string_buffer(len(img[2]))
            for k, c in enc.items():
                data = c.encode(img, True)
                ctypes.memset(out, 0xA5, len(img[2]))
                decode_ms(ref, img, data, out, 1)
                r["bytes"][k] = len(data)
                r["streams"][k] = digest(data)
                file.write(data)
            if (i + 1) % 500 == 0:
                print(i + 1, r["pool"], flush=True)
    tmp.replace(pack)
    index = manifest.with_suffix(".part")
    index.write_text(json.dumps(rows, ensure_ascii=False, indent=2) + "\n")
    index.replace(manifest)
    print(
        "Archive files",
        len(rows),
        Counter(
            k for r in rows for k in ("excluded", "duplicate", "overlap") if k in r
        ),
    )
    print("Eligible", Counter(r["pool"] for r in records(folder)))


def records(folder=FOLDER):
    return [
        r for r in json.loads((folder / "inputs.json").read_text()) if "offset" in r
    ]


def read(row, folder=FOLDER):
    w, h = row["w"], row["h"]
    with (folder / "inputs.bin").open("rb") as fin:
        fin.seek(row["offset"])
        rgba = fin.read(w * h * 4)
        files = {k: fin.read(row["bytes"][k]) for k in sources}
    if digest(rgba) != row["rgba"] or any(
        digest(data) != row["streams"][k] for k, data in files.items()
    ):
        raise ValueError(f"Cached pixels or compressed data differ for {row['name']}")
    return (w, h, rgba), files


if __name__ == "__main__":
    prepare()
