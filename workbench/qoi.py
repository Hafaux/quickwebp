"""Reproducible external VP8L inputs for the complete public QOI corpus.

Only upstream encoders run during preparation. The candidate is first run on
these inputs by the final verification and timing jobs.
"""

import ctypes as C
import json
import struct
import subprocess
import tarfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
from io import BytesIO
from pathlib import Path
from zlib import crc32

from corpus import bench, pools, sources
from PIL import Image

url = "https://qoiformat.org/benchmark/qoi_benchmark_suite.tar"
digest = "00166f555ca760e23647025e46d9b046e03cd2e22869d4ecb496edc527cd0d7d"
folder = Path(".work/qoi")
archive = folder / "suite.tar"
index = folder / "inputs.json"
source_keys = tuple(sources)
store_format = struct.Struct("<" + "I" * len(source_keys))
thread = threading.local()


def check_archive():
    folder.mkdir(exist_ok=True, parents=True)
    file = archive
    if not file.exists():
        file = archive.with_suffix(".tar.part")
        subprocess.run(
            ["curl", "-fsSL", "--retry", "3", "-o", str(file), url], check=True
        )
    hashed = sha256()
    with file.open("rb") as stream:
        while chunk := stream.read(2**20):
            hashed.update(chunk)
    if hashed.hexdigest() != digest:
        raise ValueError(f"{file} does not match pinned QOI release")
    if file != archive:
        file.replace(archive)


def read_png(entry):
    with archive.open("rb") as f:
        f.seek(entry["offset"])
        b = f.read(entry["png"])
    # The archive has one damaged ancillary iCCP chunk. We read raw RGB
    # values everywhere, without applying color profiles. Skip only a
    # bad-CRC iCCP, leaving every pixel-bearing chunk and CRC untouched.
    p = 8
    while p + 12 <= len(b):
        tag = b[p + 4 : p + 8]
        if tag == b"IDAT":
            break
        length = int.from_bytes(b[p : p + 4], "big")
        end = p + 8 + length
        if tag == b"iCCP" and crc32(b[p + 4 : end]) != int.from_bytes(
            b[end : end + 4], "big"
        ):
            b = b[:p] + b[end + 4 :]
            entry["ignored_metadata"] = "iCCP checksum"
            break
        p = end + 4
    with Image.open(BytesIO(b), formats=["PNG"]) as im:
        if im.size != (entry["w"], entry["h"]):
            raise ValueError(entry)
        return im.width, im.height, im.convert("RGBA").tobytes()


def members():
    with tarfile.open(archive, mode="r:") as arc:
        for i, item in enumerate(arc):
            if not (item.isfile() and item.name.endswith(".png")):
                continue
            src = arc.extractfile(item)
            header = src.read(32)
            if not header.startswith(b"\x89PNG\r\n\x1a\n"):
                raise ValueError(item.name)
            w, h = struct.unpack(">II", header[16:24])
            yield dict(
                id=i,
                name=item.name.removeprefix("images/"),
                pool=item.name.split("/")[1],
                w=w,
                h=h,
                offset=item.offset_data,
                png=item.size,
            )


def source_file(entry):
    return folder / "streams" / f"{entry['id']:05}.bin"


def source_data(entry):
    with source_file(entry).open("rb") as f:
        lengths = store_format.unpack(f.read(store_format.size))
        files = {k: f.read(size) for k, size in zip(source_keys, lengths)}
        if any(
            len(files[k]) != size for k, size in zip(source_keys, lengths)
        ) or f.read(1):
            raise ValueError(f"Bad cached lengths for {entry['name']}")
        return files


def encode_sample(entry):
    if max(entry["w"], entry["h"]) > 16384:
        entry["excluded"] = "outside VP8L dimensions"
        return entry
    img = read_png(entry)
    entry["rgba"] = sha256(img[2]).hexdigest()
    if not hasattr(thread, "enc"):
        thread.enc = {
            "fast": bench.Codec(bench.stock, 0),
            "z0": bench.Codec(bench.stock, 1),
            "z6": bench.Codec(bench.stock, 7),
            "zen": bench.Codec(bench.challengers, 0),
            "rust": bench.Codec(bench.challengers, 1),
        }
        thread.ref = bench.Codec(bench.stock, 1)
    output = C.create_string_buffer(len(img[2]))
    path = source_file(entry)
    files = source_data(entry) if path.exists() else {}
    for kind in source_keys:
        if kind not in files:
            files[kind] = thread.enc[kind].encode(img, True)
        C.memset(output, 0xA7, len(output))
        thread.ref.decode(img, files[kind], output)
        if output.raw != img[2]:
            raise ValueError((entry["name"], kind, "external encode mismatch"))
    if not path.exists():
        tmp = path.with_suffix(".part")
        with tmp.open("wb") as f:
            f.write(store_format.pack(*(len(files[k]) for k in source_keys)))
            for k in source_keys:
                f.write(files[k])
        tmp.replace(path)
    entry["bytes"] = {k: len(files[k]) for k in source_keys}
    return entry


def safe_encode(entry):
    try:
        return encode_sample(entry)
    except Exception as exc:
        print("REFERENCE FAILURE", entry["name"], repr(exc), flush=True)
        return {**entry, "failure": str(exc)}


def prepare():
    started = time.perf_counter()
    check_archive()
    (folder / "streams").mkdir(exist_ok=True)
    inputs = list(members())
    known = {}
    for pool, paths in pools.items():
        for path in paths:
            w, h, rgba = bench.read(path)
            known[(w, h, sha256(rgba).hexdigest())] = f"{pool}/{path.stem}"
    seen = {}
    with ThreadPoolExecutor(max_workers=3) as pool:
        result = []
        for i, rec in enumerate(pool.map(safe_encode, inputs)):
            if "rgba" in rec:
                key = rec["w"], rec["h"], rec["rgba"]
                if key in known:
                    rec["overlap"] = known[key]
                elif rec["pool"] == "photo_kodak":
                    rec["overlap"] = "kodak"
                if key in seen:
                    rec["duplicate"] = seen[key]
                else:
                    seen[key] = rec["name"]
            result.append(rec)
            if (i + 1) % 200 == 0:
                print(
                    f"{i + 1}/{len(inputs)} after {time.perf_counter() - started:.1f}s",
                    flush=True,
                )
    index.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
    for category in ("excluded", "overlap", "duplicate", "failure"):
        print(category, sum(category in r for r in result))
    print("prepared", len(result), round(time.perf_counter() - started, 1), "seconds")
    if any("failure" in r for r in result):
        raise SystemExit(1)


def records():
    data = json.loads(index.read_text())
    if any("failure" in r for r in data):
        raise ValueError("Reference failures remain")
    return [
        r
        for r in data
        if "excluded" not in r and "overlap" not in r and "duplicate" not in r
    ]


if __name__ == "__main__":
    prepare()
