"""Validate all passes before aggregating. No native libraries are required."""

import argparse
import csv
import gzip
import json
from collections import Counter
from pathlib import Path
from statistics import median

EXTERNAL = ("fast", "z0", "z6", "zen", "rust")
QUICK_KINDS = ("quick_fast", "compact")
KINDS = (*EXTERNAL, *QUICK_KINDS)
ENC = ("Fast 1", "Fast 2", "Fast auto", "Compact 1", "Compact 2", "Compact auto")
DEC = ("Quick 1", "Quick 2", "Quick auto")
# Explicit controls only. Opaque platform APIs and unknown worker settings
# can contribute raw measurements without entering a speed comparison.
SINGLE = {
    "WLL Fast",
    "WLL",
    "WPD 1",
    "libwebp",
    "libwebp z0",
    "libwebp z6",
    "zenwebp",
    "image-webp",
    "head",
    "head z0",
    "head z6",
    "Wuffs",
}
AUTO = {"libwebp z0 MT", "head z0 MT", "WPD auto", "head MT"}


def load(folder, label):
    freeze = json.loads((folder / "freeze.json").read_text())
    kinds = KINDS
    if set(freeze.get("stream_sources", {})) != set(kinds):
        raise ValueError("Unexpected decoder input set")
    tests = ("encode", *kinds)
    rows = {}
    issues = []
    for run, seed in enumerate(freeze["seeds"]):
        seen = set()
        filename = folder / f"{label}-{run + 1}.jsonl.gz"
        with gzip.open(filename, "rt") as infile:
            for line in infile:
                r = json.loads(line)
                name = r["name"]
                if (
                    r["seed"] != seed
                    or r["runtime"] != freeze["runtime"]
                    or name in seen
                ):
                    raise ValueError(f"{name} duplicate or different build")
                seen.add(name)
                if (
                    set(r["times"]) != set(tests)
                    or set(r["streams"]) != set(kinds)
                    or set(r["bytes"]) != set(kinds)
                ):
                    raise ValueError((name, "missing or unexpected streams"))
                for kind in tests:
                    candidates = ENC if kind == "encode" else DEC
                    values = r["times"][kind]
                    if any(k not in values for k in (*candidates, "Previous")):
                        raise ValueError((name, kind, "missing result"))
                    if kind != "encode" and "libwebp" not in values:
                        raise ValueError((name, kind, "missing libwebp check"))
                    if any(
                        len(v) != freeze["rounds"] or min(v) <= 0
                        for v in values.values()
                    ):
                        raise ValueError((name, kind, "invalid samples"))
                if r["errors"]:
                    issues.append(dict(run=run, name=name, errors=r["errors"]))
                for kind, names in (
                    ("fast", ("WLL Fast", "Previous")),
                    ("quick_fast", ("Fast 1", "Fast 2", "Fast auto")),
                    ("compact", ("Compact 1", "Compact 2", "Compact auto")),
                ):
                    if not all(r["sizes"][k] == r["bytes"][kind] for k in names):
                        raise ValueError((name, kind, "encoder size mismatch"))
                entry = rows.setdefault(
                    name,
                    {
                        k: r[k]
                        for k in (
                            "name",
                            "pool",
                            "w",
                            "h",
                            "rgba",
                            "streams",
                            "sizes",
                            "bytes",
                        )
                    },
                )
                for k in ("pool", "w", "h", "rgba", "streams", "sizes", "bytes"):
                    if r[k] != entry[k]:
                        raise ValueError((name, k, "different results between passes"))
                entry.setdefault("data", []).append(
                    {
                        kind: {k: median(v) for k, v in times.items()}
                        for kind, times in r["times"].items()
                    }
                )
                entry.setdefault("elapsed", []).append(r["wall_s"])
                entry.setdefault("loads", []).append(r["load"])
                entry.setdefault("rss", []).append(r["rss"])
                entry.setdefault("variants", []).append(r["variants"])
        if set(rows) != seen:
            raise ValueError(f"{filename} incomplete")
    for r in rows.values():
        values = r["data"]
        if len(values) != 3:
            raise ValueError("Expected three complete passes")
        # A codec is eligible for a particular file only if it decoded it
        # correctly in all three passes.
        r["typical"] = {
            kind: {
                k: median(v[kind][k] for v in values)
                for k in set.intersection(*(set(v[kind]) for v in values))
            }
            for kind in tests
        }
    data = sorted(rows.values(), key=lambda r: r["name"])
    return data, issues


def compare(rows, kinds):
    encode = kinds == ("encode",)
    own = ENC if encode else DEC
    jobs = [(r, k) for r in rows for k in kinds]
    eligible = set.intersection(*(set(r["typical"][k]) for r, k in jobs))
    times = {
        impl: [sum(r["data"][i][k][impl] for r, k in jobs) for i in range(3)]
        for impl in sorted(eligible)
    }
    med = {k: median(v) for k, v in times.items()}
    # Report one worker by default. Keep other budgets separate, and omit
    # a ratio if no matching control was correct on the whole input set.
    refs, ratios, wins, per_pass = {}, {}, {}, {}
    for suffix, controls in ((" 1", SINGLE), (" 2", {"WPD 2"}), (" auto", AUTO)):
        rivals = sorted(eligible & controls)
        if not rivals:
            continue
        fastest = min(rivals, key=med.get)
        best = [min(times[x][i] for x in rivals) for i in range(3)]
        best_each = [
            min(v for k, v in r["typical"][kind].items() if k in controls)
            for r, kind in jobs
        ]
        for k in own:
            if k.endswith(suffix):
                refs[k] = fastest
                ratios[k] = med[fastest] / med[k]
                per_pass[k] = [ref / val for ref, val in zip(best, times[k])]
                wins[k] = sum(
                    r["typical"][kind][k] < t for (r, kind), t in zip(jobs, best_each)
                )
    if own[0] not in refs:
        raise ValueError("No matching single-worker control")
    return dict(
        jobs=len(jobs),
        fastest=refs[own[0]],
        reference=refs,
        ms=med,
        passes_ms=times,
        per_pass_vs_best=per_pass,
        speedup=ratios,
        wins=wins,
    )


def by_size(r):
    n = r["w"] * r["h"]
    return (
        "1-4096"
        if n <= 4096
        else "4097-65536"
        if n <= 65536
        else "65537-1048576"
        if n <= 1048576
        else "1048577+"
    )


def overview(rows, detail=False):
    sizes = {k: sum(r["bytes"][k] for r in rows) for k in KINDS}
    smaller = sum(r["bytes"]["compact"] < r["sizes"]["Fast auto"] for r in rows)
    bigger = sum(r["bytes"]["compact"] > r["sizes"]["Fast auto"] for r in rows)
    results = dict(
        images=len(rows),
        pixels=sum(r["w"] * r["h"] for r in rows),
        sizes=sizes,
        compact_smaller=smaller,
        compact_larger=bigger,
        encode=compare(rows, ("encode",)),
        decode_external=compare(rows, EXTERNAL),
    )
    if detail:
        results["decode"] = {src: compare(rows, (src,)) for src in KINDS}
        results["decode_all"] = compare(rows, KINDS)
        results["best_external_per_source_ms"] = sum(
            results["decode"][k]["ms"][results["decode"][k]["fastest"]]
            for k in EXTERNAL
        )
    return results


def write_csv(rows, path):
    with path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(
            [
                "image",
                "pool",
                "width",
                "height",
                "operation",
                "input_bytes",
                "best_single",
                "best_single_ms",
                "previous_ms",
                "one_ms",
                "two_ms",
                "auto_ms",
                "one_vs_best_single",
                "compact_auto_ms",
                "compact_bytes",
                "fast_bytes",
                "z6_bytes",
                "wll_fast_bytes",
            ]
        )
        for r in rows:
            for kind in ("encode", *KINDS):
                d = r["typical"][kind]
                rivals = sorted(SINGLE.intersection(d))
                fastest = min(rivals, key=d.get)
                own = ENC if kind == "encode" else DEC
                n = r["w"] * r["h"] * 4 if kind == "encode" else r["bytes"][kind]
                writer.writerow(
                    [
                        r["name"],
                        r["pool"],
                        r["w"],
                        r["h"],
                        kind,
                        n,
                        fastest,
                        round(d[fastest], 7),
                        round(d["Previous"], 7),
                        *(round(d[k], 7) for k in own[:3]),
                        round(d[fastest] / d[own[0]], 6),
                        round(d["Compact auto"], 7) if kind == "encode" else "",
                        r["bytes"]["compact"],
                        r["sizes"]["Fast auto"],
                        r["bytes"]["z6"],
                        r["bytes"]["fast"],
                    ]
                )


def report(folder, label):
    rows, issues = load(folder, label)
    counts = {"dev-native": 64, "dev-api": 64, "qoi-native": 2821, "qoi-api": 96}
    if len(rows) != counts[label]:
        raise ValueError(f"Expected {counts[label]} inputs, got {len(rows)}")
    if label.startswith("qoi"):
        manifest = json.loads(
            gzip.decompress((folder / "qoi-inputs.json.gz").read_bytes())
        )
        keep = {
            r["name"]: r
            for r in manifest
            if not any(k in r for k in ("failure", "excluded", "duplicate", "overlap"))
        }
        if label.endswith("-api"):
            keep = {
                r["name"]: r
                for group in set(r["pool"] for r in keep.values())
                for r in sorted(
                    (r for r in keep.values() if r["pool"] == group),
                    key=lambda r: r["rgba"],
                )[:8]
            }
        if {r["name"] for r in rows} != set(keep):
            raise ValueError("Reserved set differs")
        for r in rows:
            x = keep[r["name"]]
            if r["rgba"] != x["rgba"] or any(
                r["bytes"][s] != x["bytes"][s] for s in EXTERNAL
            ):
                raise ValueError((x["name"], "changed inputs"))
    result = dict(
        label=label,
        **overview(rows, True),
        errors=issues,
        variants=dict(Counter(k for r in rows for run in r["variants"] for k in run)),
        by_pool={
            g: overview([r for r in rows if r["pool"] == g])
            for g in sorted(set(r["pool"] for r in rows))
        },
        by_pixels={
            g: overview([r for r in rows if by_size(r) == g])
            for g in sorted(set(by_size(r) for r in rows))
        },
        environment={
            "wall_s": sum(sum(r["elapsed"]) for r in rows),
            "median_load": median(x for r in rows for x in r["loads"]),
            "peak_rss": max(max(r["rss"]) for r in rows),
        },
    )
    write_csv(rows, folder / f"{label}-images.csv")
    (folder / f"{label}-report.json").write_text(json.dumps(result, indent=2) + "\n")
    print(label, len(rows), result["pixels"], "pixels", len(issues), "external errors")
    for tag, x, chosen in [
        ("encode", result["encode"], "Fast 1"),
        ("decode", result["decode_external"], "Quick 1"),
        *((k, d, "Quick 1") for k, d in result["decode"].items()),
    ]:
        print(
            f"1 worker · {tag:9} {x['fastest']:12} {x['ms'][x['fastest']]:10.2f} vs {x['ms'][chosen]:10.2f} ms  {x['speedup'][chosen]:5.3f}x    {x['wins'][chosen]}/{x['jobs']} files"
        )
    print("bytes", result["sizes"])
    return result


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument(
        "labels", nargs="*", default=["dev-native", "dev-api", "qoi-native", "qoi-api"]
    )
    p.add_argument("--dest", type=Path, default=Path(".work/replay"))
    a = p.parse_args()
    for label in a.labels:
        report(a.dest, label)
