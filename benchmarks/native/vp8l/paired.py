"""Interleave two local builds on the same inputs to measure a change directly."""

import argparse
import ctypes
import gzip
import json
import random
from pathlib import Path
from statistics import median

import measure as m
from analyze import EXTERNAL, by_size
from native_timer import decode_ms, encode_ms
from partition import diagnostic


def interleave(tasks, rng):
    samples = {name: [] for name in tasks}
    for _ in range(m.ROUNDS):
        for k in m.ordered(tasks, rng):
            samples[k].append(tasks[k]())
    return samples


def first_lib(lib):
    # bench.library uses an absolute path unchanged, and appends the Mac suffix.
    if lib.suffix != ".dylib":
        raise ValueError("Expected the baseline dynamic library")
    return m.bench.library(str(lib.resolve().with_suffix("")))


def measure(before, after, entries, seed):
    rng = random.Random(seed)
    libs = {"before": before, "after": after}
    configurations = [
        (stage, w) for stage in ("Fast", "Compact", "Decode") for w in (1, 0)
    ]
    ref = m.bench.Codec(m.bench.stock, 1, 1)
    codecs = {
        (stage, w): {
            k: m.bench.Codec(lib, int(stage == "Compact"), w) for k, lib in libs.items()
        }
        for stage, w in configurations
    }
    for r in m.ordered(entries, rng):
        image, files = m.read(r)
        w, h, rgba = image
        out = ctypes.create_string_buffer(len(rgba))
        sizes = {}
        enc = {}
        times = {}
        n = max(1, min(12, 32768 // (w * h)))
        for key in m.ordered(configurations, rng):
            stage, workers = key
            pair = codecs[key]
            name = stage + (" auto" if not workers else " 1")
            if stage == "Decode":
                for src in m.ordered(EXTERNAL, rng):
                    data = files[src]
                    for k in m.ordered(pair, rng):
                        ctypes.memset(out, 0x71, len(rgba))
                        decode_ms(pair[k], image, data, out, 1)
                    tasks = {
                        k: (lambda c=c: decode_ms(c, image, data, out, n))
                        for k, c in pair.items()
                    }
                    times[name + " " + src] = interleave(tasks, rng)
            else:
                sizes.setdefault(stage, {})
                for k in m.ordered(pair, rng):
                    data = pair[k].encode(image, True)
                    if enc.setdefault((stage, k), data) != data:
                        raise ValueError(
                            (r["name"], stage, k, "different worker counts")
                        )
                    decode_ms(ref, image, data, out, 1)
                    decode_ms(codecs["Decode", workers][k], image, data, out, 1)
                    sizes[stage][k] = len(data)
                tasks = {
                    k: (lambda k=k, c=c: encode_ms(c, image, sizes[stage][k], n))
                    for k, c in pair.items()
                }
                times[name] = interleave(tasks, rng)
        yield dict(
            name=r["name"],
            pool=r["pool"],
            w=w,
            h=h,
            seed=seed,
            rgba=m.digest(rgba),
            loops=n,
            sizes=sizes,
            streams={
                stage: {k: m.digest(enc[stage, k]) for k in libs} for stage in sizes
            },
            ms=times,
        )


def summary(rows):
    groups = {
        "Fast": ["Fast auto"],
        "Compact": ["Compact auto"],
        "Fast 1": ["Fast 1"],
        "Compact 1": ["Compact 1"],
    }
    for w in ("auto", "1"):
        groups["Decode " + w] = ["Decode " + w + " " + src for src in EXTERNAL]
    groups.update({src: ["Decode auto " + src] for src in EXTERNAL})
    out = {}
    for name, kinds in groups.items():
        total = {
            k: [
                sum(
                    median(r["ms"][label][k])
                    for r in rows
                    if r["seed"] == seed
                    for label in kinds
                )
                for seed in m.SEEDS
            ]
            for k in ("before", "after")
        }
        if any(min(t) <= 0 for t in total.values()):
            raise ValueError((name, "incomplete timing records"))
        out[name] = dict(
            ms=total, speedup=median(total["before"]) / median(total["after"])
        )
    first = [r for r in rows if r["seed"] == m.SEEDS[0]]
    out["bytes"] = {
        key: sum(r["sizes"]["Compact"][key] for r in first)
        for key in ("before", "after")
    }
    out["fast_bytes"] = {
        key: sum(r["sizes"]["Fast"][key] for r in first) for key in ("before", "after")
    }
    out["images"] = len(first)
    return out


def report(rows, folder):
    def signatures(group):
        return {r["name"]: (r["rgba"], r["sizes"], r.get("streams")) for r in group}

    baseline = signatures(r for r in rows if r["seed"] == m.SEEDS[0])
    for seed in m.SEEDS:
        subset = [r for r in rows if r["seed"] == seed]
        if len(subset) != len(baseline) or signatures(subset) != baseline:
            raise ValueError("Inconsistent inputs or encoded streams")
    results = {
        "all": summary(rows),
        "by_pixels": {
            k: summary([r for r in rows if by_size(r) == k])
            for k in sorted({by_size(r) for r in rows})
        },
        "by_pool": {
            k: summary([r for r in rows if r["pool"] == k])
            for k in sorted({r["pool"] for r in rows})
        },
    }
    (folder / "paired.json").write_text(json.dumps(results, indent=2) + "\n")
    print(
        {
            k: round(v["speedup"], 3)
            for k, v in results["all"].items()
            if isinstance(v, dict) and "speedup" in v
        }
    )
    print("Fast bytes", results["all"]["fast_bytes"])
    print("Compact bytes", results["all"]["bytes"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", required=True, type=Path)
    parser.add_argument("--before", required=True, type=Path)
    parser.add_argument("--after", type=Path, default=Path(".cache/tuned.dylib"))
    parser.add_argument(
        "--dataset", choices=["qoi", "dev", "diagnostic"], default="qoi"
    )
    parser.add_argument("--limit", type=int)
    args = parser.parse_args()
    args.dest.mkdir(exist_ok=True, parents=True)
    records = diagnostic() if args.dataset == "diagnostic" else m.records(args.dataset)
    if args.limit:
        records = records[: args.limit]
    meta = dict(
        before=m.digest(args.before.read_bytes()),
        after=m.digest(args.after.read_bytes()),
        source=m.digest(Path(__file__).read_bytes()),
        dataset=args.dataset,
        images=len(records),
        seeds=list(m.SEEDS),
        rounds=m.ROUNDS,
    )
    path = args.dest / "paired-builds.json"
    if path.exists() and json.loads(path.read_text()) != meta:
        raise ValueError("Changed inputs or libraries, choose an unused directory")
    path.write_text(json.dumps(meta, indent=2) + "\n")
    before = first_lib(args.before)
    after = first_lib(args.after)
    rows = []
    for seed in m.SEEDS:
        dest = args.dest / f"paired-{seed}.jsonl.gz"
        if not dest.exists():
            temp = dest.with_suffix(".tmp")
            with gzip.open(temp, "wt") as file:
                for i, row in enumerate(measure(before, after, records, seed)):
                    file.write(json.dumps(row, separators=(",", ":")) + "\n")
                    if (i + 1) % 256 == 0:
                        print(seed, i + 1, flush=True)
            temp.replace(dest)
        with gzip.open(dest, "rt") as file:
            data = [json.loads(line) for line in file]
        if {r["name"] for r in data} != {r["name"] for r in records}:
            raise ValueError("Unexpected image set")
        rows.extend(data)
        print("Verified", len(data), "pairs", seed, flush=True)
    report(rows, args.dest)


if __name__ == "__main__":
    main()
