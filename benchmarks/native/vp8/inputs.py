"""Prepare original pixels independently of the VP8 implementations."""

import argparse
import json
import random
from hashlib import sha256
from io import BytesIO
from itertools import chain
from pathlib import Path

import bench
import corpus
import partition
import qoi
from PIL import Image

BASE = Path(".work/vp8")
RAW = BASE / "rgba"
INDEX = RAW / "index.json"
WPD = BASE / "pins/data"
SPLIT = Path("benchmarks/data/diagnostic-split.json")
EXTRAS = RAW / "extras.json"
EXTRA_GROUPS = ("twemoji", "testdata", "scenes")
SETS = ("development", "diagnostic", "reserved", "all", "wpd", "photos", *EXTRA_GROUPS)


def development():
    if [len(p) for p in corpus.pools.values()] != [10, 24, 30]:
        raise ValueError(
            "Run benchmarks/native/build.sh and benchmarks/native/prepare-misc.sh first"
        )
    for group, paths in corpus.pools.items():
        for path in paths:
            yield f"{group}/{path.stem}", bench.read(path)


def key(img):
    w, h, rgba = img
    return w, h, sha256(rgba).hexdigest()


def split(records):
    items = records.copy()
    random.Random(partition.SEED).shuffle(items)
    check = json.loads(SPLIT.read_text())
    first = items[: partition.COUNT]
    if (
        [r["id"] for r in first] != check["ids"]
        or len(items) - len(first) != check["remaining"]
        or sha256(json.dumps([r["name"] for r in first]).encode()).hexdigest()
        != check["names_sha256"]
    ):
        raise ValueError("Corpus differs from the fixed diagnostic split")
    return first, items[len(first) :]


def cache(ident, name, img):
    w, h, digest = key(img)
    path = RAW / f"{ident}.rgba"
    if not path.exists() or path.read_bytes() != img[2]:
        tmp = path.with_suffix(".part")
        tmp.write_bytes(img[2])
        tmp.replace(path)
    return dict(id=ident, name=name, w=w, h=h, sha=digest)


def prepare():
    known = {key(img) for _, img in development()}
    qoi.check_archive()
    RAW.mkdir(exist_ok=True, parents=True)
    records, seen = [], set()
    for entry in qoi.members():
        if max(entry["w"], entry["h"]) > 16383:
            continue
        img = qoi.read_png(entry)
        k = key(img)
        if k in known or k in seen or entry["pool"] == "photo_kodak":
            continue
        seen.add(k)
        records.append(cache(entry["id"], entry["name"], img))
        if len(records) % 500 == 0:
            print(len(records), "images", flush=True)
    diagnostic, reserved = split(records)
    INDEX.write_text(json.dumps(records, indent=2) + "\n")
    print(len(diagnostic), "diagnostic and", len(reserved), "reserved images")


def extras():
    import additional
    import scenes

    records = json.loads(INDEX.read_text())
    split(records)
    seen = {(r["w"], r["h"], r["sha"]) for r in records}
    seen.update(key(img) for _, img in development())
    extra = {g: [] for g in EXTRA_GROUPS}
    for i, (pool, name, data) in enumerate(
        chain(additional.png_files(), scenes.png_files())
    ):
        if data[24] > 8:
            continue
        with Image.open(BytesIO(data), formats=["PNG"]) as im:
            if max(im.size) > 16383 or im.n_frames != 1:
                continue
            img = (*im.size, im.convert("RGBA").tobytes())
        k = key(img)
        if k not in seen:
            seen.add(k)
            group = "scenes" if pool in scenes.SOURCES else pool
            extra[group].append(cache(f"extra-{i}", name, img))
    EXTRAS.write_text(json.dumps(extra, indent=2) + "\n")
    print({k: len(v) for k, v in extra.items()})


def cases(group, seed):
    if group == "wpd":
        paths = sorted(
            [*WPD.glob("*lossy*.webp"), *WPD.glob("alpha_uncompressed_*.webp")]
        )
        if len(paths) != 11:
            raise ValueError("Expected 11 pinned lossy WebP stills")
        random.Random(seed).shuffle(paths)
        for f in paths:
            with Image.open(f) as im:
                w, h = im.size
            yield f.stem, (w, h, None), f.read_bytes()
    elif group == "development":
        rows = list(development())
        random.Random(seed).shuffle(rows)
        for name, img in rows:
            yield name, img, None
    else:
        if group in EXTRA_GROUPS:
            rows = json.loads(EXTRAS.read_text())[group]
        else:
            entries = json.loads(INDEX.read_text())
            diagnostic, reserved = split(entries)
            rows = {
                "diagnostic": diagnostic,
                "reserved": reserved,
                "all": entries,
                "photos": [e for e in reserved if e["name"].startswith("photo_")],
            }[group]
        random.Random(seed).shuffle(rows)
        for e in rows:
            img = (e["w"], e["h"], (RAW / f"{e['id']}.rgba").read_bytes())
            if key(img)[2] != e["sha"]:
                raise ValueError(e["name"])
            yield e["name"], img, None


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--extras",
        action="store_true",
        help="prepare supplemental PNGs after the main set",
    )
    if parser.parse_args().extras:
        extras()
    else:
        prepare()
