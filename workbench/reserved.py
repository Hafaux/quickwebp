"""Recompute the reserved-set comparison from the three raw benchmark passes.

Run from webp/. Requires only the Python standard library and benchmark records.
The split is by original image. All five external encodings of one image are
always in the same partition.
"""

import argparse
import gzip
import json
import random
from hashlib import sha256
from pathlib import Path
from statistics import median

from analyze import EXTERNAL, OWN, by_size, compare, load, overview


def names(folder, split):
    with gzip.open(folder / "qoi-inputs.json.gz", "rt") as infile:
        manifest = json.load(infile)
    if any("failure" in r for r in manifest):
        raise ValueError("Unresolved reference failures")
    eligible = [
        r for r in manifest if not {"duplicate", "excluded", "overlap"}.intersection(r)
    ]
    random.Random(split["seed"]).shuffle(eligible)
    training = eligible[: split["count"]]
    reserved = eligible[split["count"] :]
    if (
        [r["id"] for r in training] != split["ids"]
        or sha256(json.dumps([r["name"] for r in training]).encode()).hexdigest()
        != split["names_sha256"]
        or len(reserved) != split["remaining"]
    ):
        raise ValueError("The manifest no longer matches the diagnostic split")
    by_name = {r["name"]: r for r in eligible}
    unique = {(r["w"], r["h"], r["rgba"]) for r in eligible}
    if len(unique) != len(eligible) or len(by_name) != len(eligible):
        raise ValueError("Overlapping pixels or filenames in the benchmark")
    return by_name, {r["name"] for r in reserved}


def detail(rows, kinds):
    enc = kinds == ("encode",)
    ours = "Fast auto" if enc else "Quick auto"
    serial = "Fast 1" if enc else "Quick 1"
    result = compare(rows, kinds)
    rival = result["fastest"]
    # Match the worker budget. WPD also advertises two-worker and auto modes.
    multi = {"WPD 2", "WPD auto", "libwebp z0 MT", "ImageIO"}
    single = sorted(result["ms"].keys() - set(OWN) - multi)
    rival_one = min(single, key=result["ms"].get)
    samples = [r["typical"][s] for r in rows for s in kinds]
    ratios = [sample[rival] / sample[ours] for sample in samples]
    best = [
        min(v for k, v in sample.items() if k not in OWN) / sample[ours]
        for sample in samples
    ]
    # Rank entire images, including all their streams, by the rival's time.
    ordered = sorted(
        rows,
        key=lambda r: sum(r["typical"][s][rival] for s in kinds),
        reverse=True,
    )
    return {
        "external": rival,
        "serial_external": rival_one,
        "serial_speedup": result["ms"][rival_one] / result["ms"][serial],
        "wins_vs_external": sum(r > 1 for r in ratios),
        "median_vs_external": median(ratios),
        "median_vs_best_each": median(best),
        "wins_vs_best_each": sum(r > 1 for r in best),
        "jobs": len(samples),
        "without_largest": {
            n: compare(ordered[n:], kinds)["speedup"][ours]
            for n in sorted({1, 10, len(rows) // 100})
            if 0 < n < len(rows)
        },
        "without_pool": {
            pool: compare([r for r in rows if r["pool"] != pool], kinds)["speedup"][
                ours
            ]
            for pool in sorted({r["pool"] for r in rows})
            if any(r["pool"] != pool for r in rows)
        },
    }


def report(folder, label, split):
    manifest, remaining = names(folder, split)
    rows, issues = load(folder, label)
    expected = set(manifest)
    if label.endswith("-api"):
        expected = {
            r["name"]
            for pool in {x["pool"] for x in manifest.values()}
            for r in sorted(
                (x for x in manifest.values() if x["pool"] == pool),
                key=lambda x: x["rgba"],
            )[:8]
        }
    if {r["name"] for r in rows} != expected:
        raise ValueError("Unexpected benchmark inputs")
    for r in rows:
        ref = manifest[r["name"]]
        if any(ref[k] != r[k] for k in ("w", "h", "pool", "rgba")) or any(
            ref["bytes"][s] != r["bytes"][s] for s in EXTERNAL
        ):
            raise ValueError(f"Different source for {r['name']}")
    test = [r for r in rows if r["name"] in remaining]
    diagnostic = [r for r in rows if r["name"] not in remaining]
    result = {
        "label": label,
        "runtime": json.loads((folder / "freeze.json").read_text())["runtime"],
        "diagnostic": overview(diagnostic, True),
        "reserved": overview(test, True),
        "reserved_errors": [r for r in issues if r["name"] in remaining],
        "sensitivity": {
            "encode": detail(test, ("encode",)),
            "decode_external": detail(test, EXTERNAL),
        },
        "by_pool": {
            pool: overview([r for r in test if r["pool"] == pool])
            for pool in sorted({r["pool"] for r in test})
        },
        "by_pixels": {
            group: overview([r for r in test if by_size(r) == group])
            for group in sorted({by_size(r) for r in test})
        },
    }
    (folder / f"{label}-reserved.json").write_text(json.dumps(result, indent=2) + "\n")
    print(label, len(test), "reserved images", len(diagnostic), "diagnostic images")
    for task, key in [("encode", "Fast auto"), ("decode_external", "Quick auto")]:
        r = result["reserved"][task]
        print(
            task,
            r["fastest"],
            round(r["speedup"][key], 3),
            "x",
            r["wins"][key],
            "/",
            r["jobs"],
        )
    print("bytes", result["reserved"]["sizes"])
    return result


if __name__ == "__main__":
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--dest", type=Path, default=Path(".work/replay"))
    args.add_argument(
        "--split", type=Path, default=Path("evidence/diagnostic-split.json")
    )
    args.add_argument("labels", nargs="*", default=["qoi-native", "qoi-api"])
    opt = args.parse_args()
    for label in opt.labels:
        report(opt.dest, label, json.loads(opt.split.read_text()))
