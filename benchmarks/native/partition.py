"""One post-freeze diagnostic prefix, independent of image category and speed."""

import json
import random
from hashlib import sha256
from pathlib import Path

import qoi

SEED = 132491
COUNT = 256


def split():
    items = qoi.records()
    random.Random(SEED).shuffle(items)
    assert len(items) == 2821
    return items[:COUNT], items[COUNT:]


def diagnostic():
    items, _ = split()
    return items


if __name__ == "__main__":
    sample, rest = split()
    ids = [r["id"] for r in sample]
    names = [r["name"] for r in sample]
    report = {
        "seed": SEED,
        "count": COUNT,
        "ordering": "random.Random(seed).shuffle of unique eligible QOI manifest in archive order",
        "ids": ids,
        "names_sha256": sha256(json.dumps(names).encode()).hexdigest(),
        "remaining": len(rest),
    }
    path = Path("benchmarks/data/diagnostic-split.json")
    if path.exists():
        assert json.loads(path.read_text()) == report
    else:
        path.write_text(json.dumps(report, indent=2) + "\n")
    print(COUNT, "diagnostics,", len(rest), "held back")
