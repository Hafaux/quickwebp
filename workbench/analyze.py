"""Validate all passes before aggregating. No native libraries are required."""

import argparse
import csv
import gzip
import json
from collections import Counter
from pathlib import Path
from statistics import median

# In archived runs Fast had to reproduce the external WLL .fast file.
# Current runs include a seventh decoder input from the independent writer.
EXTERNAL = ("fast", "z0", "z6", "zen", "rust")
QUICK_KINDS = ("quick_fast", "compact")
LEGACY_KINDS = (*EXTERNAL, "compact")
KINDS = (*EXTERNAL, *QUICK_KINDS)
ENC = ("Fast 1", "Fast 2", "Fast auto", "Compact 1", "Compact 2", "Compact auto")
DEC = ("Quick 1", "Quick 2", "Quick auto")
OWN = (*ENC, *DEC, "Previous")


def load(folder, label):
    freeze = json.loads((folder / "freeze.json").read_text())
    current = "stream_sources" in freeze
    kinds = KINDS if current else LEGACY_KINDS
    if current and set(freeze["stream_sources"]) != set(kinds):
        raise ValueError("Unexpected decoder input set")
    fast = "quick_fast" if current else "fast"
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
                    if current and kind != "encode" and "libwebp" not in values:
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
                    (fast, ("Fast 1", "Fast 2", "Fast auto")),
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
    rivals = sorted(eligible.difference(OWN))
    times = {
        impl: [sum(r["data"][i][k][impl] for r, k in jobs) for i in range(3)]
        for impl in sorted(eligible)
    }
    med = {k: median(v) for k, v in times.items()}
    fastest = min(rivals, key=med.get)
    ours = "Fast auto" if encode else "Quick auto"

    def oracle(d):
        return min(t for k, t in d.items() if k not in OWN)

    switches = [sum(oracle(r["data"][i][kind]) for r, kind in jobs) for i in range(3)]
    wins = {
        k: sum(r["typical"][kind][k] < oracle(r["typical"][kind]) for r, kind in jobs)
        for k in own
    }
    pass_ratios = {
        k: [min(times[x][i] for x in rivals) / times[k][i] for i in range(3)]
        for k in own
    }
    return dict(
        jobs=len(jobs),
        fastest=fastest,
        ms=med,
        passes_ms=times,
        per_pass_vs_best=pass_ratios,
        speedup={k: med[fastest] / med[k] for k in own},
        vs_previous={k: med["Previous"] / med[k] for k in own},
        wins=wins,
        oracle_ms=median(switches),
        vs_oracle={k: median(switches) / med[k] for k in own},
        winner=min((ours, *rivals), key=med.get),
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
    kinds = KINDS if "quick_fast" in rows[0]["bytes"] else LEGACY_KINDS
    sizes = {k: sum(r["bytes"][k] for r in rows) for k in kinds}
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
        results["decode"] = {src: compare(rows, (src,)) for src in kinds}
        results["decode_with_compact"] = compare(rows, LEGACY_KINDS)
        if "quick_fast" in sizes:
            results["decode_all"] = compare(rows, kinds)
        results["best_external_per_source_ms"] = sum(
            results["decode"][k]["ms"][results["decode"][k]["fastest"]]
            for k in EXTERNAL
        )
    return results


def write_csv(rows, path):
    current = "quick_fast" in rows[0]["bytes"]
    kinds = KINDS if current else LEGACY_KINDS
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
                "best_external",
                "best_external_ms",
                "previous_ms",
                "one_ms",
                "two_ms",
                "auto_ms",
                "vs_best",
                "compact_auto_ms",
                "compact_bytes",
                "fast_bytes",
                "z6_bytes",
                *(["wll_fast_bytes"] if current else []),
            ]
        )
        for r in rows:
            for kind in ("encode", *kinds):
                d = r["typical"][kind]
                rivals = sorted(k for k in d if k not in OWN)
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
                        round(d[fastest] / d[own[2]], 6),
                        round(d["Compact auto"], 7) if kind == "encode" else "",
                        r["bytes"]["compact"],
                        r["sizes"]["Fast auto"],
                        r["bytes"]["z6"],
                        *([r["bytes"]["fast"]] if current else []),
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
        ("encode", result["encode"], "Fast auto"),
        ("decode", result["decode_external"], "Quick auto"),
        *((k, d, "Quick auto") for k, d in result["decode"].items()),
    ]:
        print(
            f"{tag:9} {x['fastest']:12} {x['ms'][x['fastest']]:10.2f} vs {x['ms'][chosen]:10.2f} ms  {x['speedup'][chosen]:5.3f}x    {x['wins'][chosen]}/{x['jobs']} files"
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
