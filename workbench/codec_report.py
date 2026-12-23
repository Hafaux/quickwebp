"""Recompute the 0.5 comparisons from raw VP8 and VP8L timings using only Python."""

import argparse
import gzip
import json
import math
from pathlib import Path
from statistics import median

from analyze import EXTERNAL
from vp8.preset_report import aggregate, read


def check(ok, message):
    if not ok:
        raise ValueError(message)


def verify(total, saved, context):
    for k, v in total.items():
        check(
            k in saved and math.isclose(v, saved[k], rel_tol=1e-10),
            f"Different {k} in {context}",
        )


def lines(path):
    with gzip.open(path, "rt") as f:
        for record in f:
            yield json.loads(record)


def vp8(folder):
    # Reuse the report's checks for the image split, reference pixels and totals.
    build = read(folder)["build"]
    summaries, originals = {}, set()
    development = None
    for tag, count, quality, workers, rounds in (
        ("reserved", 2565, 75, 0, 3),
        ("dev", 64, 75, 0, 5),
        ("dev_single", 64, 75, 1, 5),
        ("diag80", 256, 80, 1, 3),
        ("diag90", 256, 90, 1, 3),
    ):
        with gzip.open(folder / f"{tag}.json.gz") as f:
            run = json.load(f)
        rows, meta = run["raw"], run["meta"]
        check(
            (len(rows), meta["quality"], meta["threads"]) == (count, quality, workers)
            and meta["rounds"] == rounds
            and meta["hashes"] == build["hashes"]
            and meta["commit"] == build["commit"],
            f"Unexpected configuration in {tag}",
        )
        for row in rows:
            ref = row["streams"]["Quick"]["rgba"]
            for key in ("Head", "HeadRawAlpha", "Baseline"):
                check(row["streams"][key]["rgba"] == ref, f"Pixel difference in {tag}")
            for op in ("encode", "quick", "compact", "Head", "Head4"):
                for entry in row["measurements"][op].values():
                    check(len(entry["ms"]) == meta["rounds"], f"Missing round in {tag}")
        results = aggregate(rows)
        for op in ("encode", "quick", "compact", "Head", "Head4"):
            for name, metrics in results[op].items():
                verify(metrics, run["summary"][op][name], f"{tag}/{op}/{name}")
        # Keep the identities of the two QOI sets separate from the development set.
        if tag in ("reserved", "diag80"):
            originals.update(r["input"] for r in rows)
        elif tag in ("dev", "dev_single"):
            streams = {
                r["name"]: (
                    r["streams"]["Quick"]["sha"],
                    r["streams"]["Compact"]["sha"],
                )
                for r in rows
            }
            if tag == "dev":
                development = streams
            else:
                check(
                    streams == development, "Different QuickWebP files across workers"
                )
        summaries[tag] = results
    check(len(originals) == 2821, "Incomplete QOI set")
    return build, originals, summaries


def lossless(folder, hashes, originals):
    meta = json.loads((folder / "paired-builds.json").read_text())
    seeds, rounds = meta["seeds"], meta["rounds"]
    check(
        (len(seeds), rounds, len(set(seeds))) == (3, 3, 3),
        "Expected three passes with three rounds",
    )
    check(
        meta["before"] == hashes["baseline"] and meta["after"] == hashes["tuned.dylib"],
        "Mixed codec versions",
    )
    check(meta["images"] == len(originals), "Inconsistent lossless input count")
    pairs = json.loads((folder / "paired.json").read_text())["all"]
    results, identity = {}, {}
    labels = {
        "Fast": ["Fast auto"],
        "Compact": ["Compact auto"],
        "Fast 1": ["Fast 1"],
        "Compact 1": ["Compact 1"],
    }
    for w in ("auto", "1"):
        labels[f"Decode {w}"] = [f"Decode {w} {src}" for src in EXTERNAL]
    labels.update({src: [f"Decode auto {src}"] for src in EXTERNAL})
    # paired.py records individual single-worker streams only in the raw rows.
    # Check their sum against its independently reported total for each pass.
    single = {f"{src} 1": [f"Decode 1 {src}"] for src in EXTERNAL}
    labels.update(single)
    for i, seed in enumerate(seeds):
        rows = list(lines(folder / f"paired-{seed}.jsonl.gz"))
        check(
            len(rows) == len(originals) and {r["rgba"] for r in rows} == originals,
            "Different paired inputs",
        )
        for r in rows:
            check(
                r["seed"] == seed
                and all(len(s) == rounds for g in r["ms"].values() for s in g.values()),
                "Missing round",
            )
            key = (r["name"], r["w"], r["h"], r["streams"], r["sizes"])
            check(
                identity.setdefault(r["rgba"], key) == key,
                "Inconsistent lossless streams",
            )
        for name, group in labels.items():
            for side in ("before", "after"):
                ms = sum(median(r["ms"][g][side]) for r in rows for g in group)
                if name not in single:
                    check(
                        math.isclose(ms, pairs[name]["ms"][side][i], rel_tol=1e-10),
                        f"Different totals for {name}",
                    )
                results.setdefault(name, {}).setdefault(side, []).append(ms)
        for side in ("before", "after"):
            check(
                math.isclose(
                    sum(results[k][side][i] for k in single),
                    results["Decode 1"][side][i],
                    rel_tol=1e-10,
                ),
                "Different single-worker decoder totals",
            )
    out = {}
    for name, p in results.items():
        totals = {k + "_ms": median(v) for k, v in p.items()}
        totals["speedup"] = totals["before_ms"] / totals["after_ms"]
        if name not in single:
            verify({"speedup": totals["speedup"]}, pairs[name], name)
        out[name] = totals
    for name, field in (("Fast", "fast_bytes"), ("Compact", "bytes")):
        sizes = {k: sum(r["sizes"][name][k] for r in rows) for k in ("before", "after")}
        check(sizes == pairs[field], f"Different sizes for {name}")
        out[name].update({k + "_bytes": v for k, v in sizes.items()})
    return out, identity, seeds, rounds


def rivals(folder, hashes, identity, seeds, rounds):
    meta = json.loads((folder / "cpu-full.json").read_text())
    check(
        (meta["seeds"], meta["rounds"]) == (seeds, rounds),
        "Unexpected CPU pass settings",
    )
    check(
        all(meta["hashes"][k] == hashes[k] for k in ("stock.dylib", "tuned.dylib")),
        "Different CPU libraries",
    )
    groups = {"encode": ("encode",), "external_decode": EXTERNAL}
    totals = {op: {k: [] for k in meta["stats"][op]} for op in groups}
    seen = {seed: set() for seed in seeds}
    sizes = {}
    for row in lines(folder / "cpu-full.jsonl.gz"):
        seed, src = row["seed"], row["rgba"]
        check(src not in seen[seed], "Duplicate CPU row")
        seen[seed].add(src)
        name, w, h, digests, lengths = identity[src]
        check((row["name"], row["w"], row["h"]) == (name, w, h), "Source mismatch")
        for key, label in (("quick_fast", "Fast"), ("compact", "Compact")):
            check(
                row["sha256"][key] == digests[label]["after"]
                and row["bytes"][key] == lengths[label]["after"],
                "Different encoded file across runs",
            )
        check(
            sizes.setdefault(src, (row["bytes"], row["sha256"]))
            == (row["bytes"], row["sha256"]),
            "External stream mismatch",
        )
        for op, streams in groups.items():
            for impl, t in totals[op].items():
                if not t:
                    t.extend([[0.0, 0.0] for _ in seeds])
                result = t[seeds.index(seed)]
                for stream in streams:
                    samples = row["ms"][stream][impl]
                    check(len(samples) == rounds, "Missing CPU sample")
                    for i in (0, 1):
                        result[i] += median(pair[i] for pair in samples)
    check(
        all(keys == identity.keys() for keys in seen.values()), "Incomplete CPU passes"
    )
    result = {
        "bytes": {k: sum(item[0][k] for item in sizes.values()) for k in meta["bytes"]}
    }
    check(result["bytes"] == meta["bytes"], "Size mismatch")
    for op, impls in totals.items():
        result[op] = {}
        for name, passes in impls.items():
            clock, cpu = map(median, zip(*passes))
            item = dict(wall_ms=clock, cpu_ms=cpu)
            verify(item, meta["stats"][op][name], f"{op}/{name}")
            result[op][name] = item
    return result


def lossless_page(report):
    template = Path(__file__).with_name("lossless.html").read_text()
    data = {key: report[key] for key in ("build", "lossless", "controls")}
    packed = json.dumps(data, separators=(",", ":"), allow_nan=False)
    return template.replace("/*DATA*/null", packed.replace("<", r"\u003c"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "folder", type=Path, help="Directory containing vp8/ and vp8l/ records"
    )
    parser.add_argument("--out", type=Path)
    parser.add_argument("--html", type=Path, help="Write the offline lossless report")
    args = parser.parse_args()
    if args.html and args.out and args.html.resolve() == args.out.resolve():
        parser.error("Choose different paths for the JSON and HTML reports")
    build, originals, lossy = vp8(args.folder / "vp8")
    folder = args.folder / "vp8l"
    paired, identity, seeds, rounds = lossless(folder, build["hashes"], originals)
    report = dict(
        build=build,
        lossy=lossy,
        lossless=paired,
        controls=rivals(folder, build["hashes"], identity, seeds, rounds),
    )
    text = json.dumps(report, indent=2, allow_nan=False) + "\n"
    if args.out:
        args.out.write_text(text)
    elif not args.html:
        print(text, end="")
    if args.html:
        args.html.write_text(lossless_page(report))


if __name__ == "__main__":
    main()
