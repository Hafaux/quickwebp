"""Materialize the QOI suite's source pixels without running a codec under test."""

import json
import random
from hashlib import sha256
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
SPLIT = Path("evidence/diagnostic-split.json")
SETS = ("development", "diagnostic", "reserved", "all", "wpd", "photos")


def development():
    if [len(p) for p in corpus.pools.values()] != [10, 24, 30]:
        raise ValueError("Run workbench/build.sh and workbench/prepare-misc.sh first")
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
        path = RAW / f"{entry['id']}.rgba"
        if not path.exists() or path.read_bytes() != img[2]:
            tmp = path.with_suffix(".part")
            tmp.write_bytes(img[2])
            tmp.replace(path)
        records.append(
            dict(id=entry["id"], name=entry["name"], w=img[0], h=img[1], sha=k[2])
        )
        if len(records) % 500 == 0:
            print(len(records), "images", flush=True)
    diagnostic, reserved = split(records)
    INDEX.write_text(json.dumps(records, indent=2) + "\n")
    print(len(diagnostic), "diagnostic and", len(reserved), "reserved images")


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
    prepare()
