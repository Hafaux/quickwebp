"""Build the offline comparison from completed presets.py runs (stdlib only)."""

import argparse
import gzip
import json
import math
from pathlib import Path
from statistics import median

# Complete disjoint groups in the QOI collection, identified by original names.
GROUPS = {
    "Photos": "photo_",
    "Textures": "textures_",
    "Screenshots": "screenshot_",
    "Icons": "icon_",
    "Cutouts": "pngimg/",
}


def aggregate(rows):
    px = sum(r["w"] * r["h"] for r in rows)
    stats = dict(images=len(rows), pixels=px)
    for op, players in rows[0]["measurements"].items():
        result = stats[op] = {}
        for name in players:
            clocks = [r["measurements"][op][name]["ms"] for r in rows]
            wall = sum(median(t[0] for t in values) for values in clocks)
            cpu = sum(median(t[1] for t in values) for values in clocks)
            item = result[name] = dict(wall_ms=wall, cpu_ms=cpu)
            if op == "encode":
                sse = sum(r["streams"][name]["sse"] for r in rows)
                item["psnr"] = 10 * math.log10(3 * 255**2 * px / sse) if sse else None
                item["ssim"] = (
                    sum(r["streams"][name]["ssim"] * r["w"] * r["h"] for r in rows) / px
                )
                item["bytes"] = sum(r["streams"][name]["bytes"] for r in rows)
    return stats


def read(folder):
    build = None
    samples = {}
    collections = {}
    jobs = [
        ("reserved", "All images", "reserved", 0, None),
        ("dev", "Development · auto", "development", 0, None),
        ("dev_single", "Development · one worker", "development", 1, None),
    ]
    for q in (80, 90):
        if (folder / f"diag{q}.json.gz").is_file():
            jobs.append(
                (f"diag{q}", f"Q{q} · Diagnostic · one worker", "diagnostic", 1, q)
            )
    for stem, label, group, threads, quality in jobs:
        with gzip.open(folder / f"{stem}.json.gz") as data:
            run = json.load(data)
        meta, rows = run["meta"], run["raw"]
        signature = {
            k: meta[k]
            for k in ("commit", "machine", "os", "hashes", "quality", "sources")
        }
        if build is None:
            build = signature
        if (
            signature != (build if quality is None else dict(build, quality=quality))
            or meta["suite"] != "presets"
            or meta["limit"] is not None
            or (meta["group"], meta["threads"]) != (group, threads)
        ):
            raise ValueError(f"Inconsistent measurements in {stem}")
        seen = set()
        for row in rows:
            # The development set includes gray and RGB files of one
            # chessboard. Its historical scores count both files.
            identity = row["name"] if group == "development" else row["input"]
            if identity in seen:
                raise ValueError(f"Duplicate image in {stem}")
            seen.add(identity)
            if set(row["measurements"]) != {"encode", *meta["sources"]}:
                raise ValueError(f"Missing operation on {row['name']}")
            streams = row["streams"]
            if any(
                streams[k]["rgba"] != streams["Quick"]["rgba"]
                for k in ("Head", "HeadRawAlpha", "Baseline")
            ):
                raise ValueError(f"Mismatch on {row['name']}")
            for readers in row["measurements"].values():
                for info in readers.values():
                    if len(info["ms"]) != meta["rounds"]:
                        raise ValueError(f"Incomplete timing for {row['name']}")
        originals = {(r["name"], r["input"], r["w"], r["h"]) for r in rows}
        if collections.setdefault(group, originals) != originals:
            raise ValueError(f"Different source images in {stem}")
        full = samples[label] = aggregate(rows)
        if quality is not None:
            full["quality"] = quality
        # Cross-check the independently accumulated totals against the runner.
        for key in ("images", "pixels"):
            if run["summary"][key] != full[key]:
                raise ValueError(f"Wrong {key} in {stem}")
        for op in ("encode", *meta["sources"]):
            for name, metrics in full[op].items():
                saved = run["summary"][op][name]
                # Python 3.12+ uses compensated summation for floats. The
                # native benchmark summary accumulates times with +=.
                if any(
                    saved[k] != v
                    and (
                        v is None
                        or saved[k] is None
                        or not math.isclose(saved[k], v, rel_tol=1e-12)
                    )
                    for k, v in metrics.items()
                ):
                    raise ValueError(f"Totals differ in {stem} for {name} {op}")
        if group == "reserved":
            for title, prefix in GROUPS.items():
                subset = [r for r in rows if r["name"].startswith(prefix)]
                if subset:
                    samples[title] = aggregate(subset)
            if sum(samples[k]["images"] for k in GROUPS if k in samples) != len(rows):
                raise ValueError("Unclassified reserved images")
    return dict(build=build, samples=samples)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("folder", type=Path)
    cli.add_argument("out", type=Path)
    args = cli.parse_args()
    record = read(args.folder)
    page = Path(__file__).with_name("presets.html").read_text()
    encoded = json.dumps(record, separators=(",", ":"), allow_nan=False)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(page.replace("/*DATA*/null", encoded.replace("<", r"\u003c")))
