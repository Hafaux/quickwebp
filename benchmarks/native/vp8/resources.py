"""Measure total process CPU time or fresh-process peak RSS on Darwin."""

import argparse
import ctypes as C
import gzip
import json
import random
import subprocess
from collections import defaultdict
from pathlib import Path
from statistics import median
from tempfile import TemporaryDirectory

import controls as ctl
import cpu
import inputs
import race
from bench import read

WRITE = ("Quick", "Quick1", "Head", "Head1", "HeadRawAlpha")
READ = (
    "Quick",
    "Quick1",
    "Quick2",
    "Head",
    "Head1",
    "WPD1",
    "WPD2",
    "WPD4",
    "WPD8",
    "WPD",
)
OPS = ("encode", "google0", "google4", "quick")


def players(q):
    enc = ctl.encoders("core", q)
    dec = ctl.decoders("decode")
    return {k: enc[k] for k in WRITE}, {k: dec[k] for k in READ}


def payloads(img, enc, q):
    files = {k: ctl.encode(c, img) for k, c in enc.items()}
    files["google0"] = ctl.encode(ctl.google(q), img)
    expected = ctl.decode(ctl.REF, img, files["google0"])
    if files["Quick"] != files["Quick1"] or expected[3::4] != img[2][3::4]:
        raise ValueError("File or alpha mismatch")
    for name in WRITE:
        if ctl.decode(ctl.REF, img, files[name]) != expected:
            raise ValueError(f"{name} reconstruction mismatch")
    files["google4"] = ctl.encode(ctl.google(q, 4), img)
    files["quick"] = files["Quick"]
    return files


def costs(fn, img, files, writers, readers, args, rng, ops=OPS):
    w, h, rgba = img
    out = C.create_string_buffer(4 * w * h)
    times = (cpu.u64 * 2)()
    result = {}
    for op in rng.sample(ops, len(ops)):
        data = files.get(op)
        group = readers if data else writers
        expected = ctl.decode(ctl.REF, img, data) if data else rgba
        rows = result[op] = {k: dict(ms=[]) for k in group}
        order = list(group)
        # A zero target means one native call per sample. The untimed
        # correctness pass already exercised each encoder on this input.
        for rep in range(0 if args.ms else 1, args.rounds + 1):
            rng.shuffle(order)
            for k in order:
                row, imp = rows[k], group[k]
                n = row.get("count", 1)
                length = len(data or files[k])
                if not fn(C.byref(imp), expected, w, h, data, length, out, n, times):
                    raise ValueError((op, k, "wrong size, pixels or process clock"))
                if data:
                    imp.codec._borrow = (data, out)
                sample = [t / (n * 1e6) for t in times]
                if rep:
                    row["ms"].append(sample)
                else:
                    row["warm_ms"] = sample
                    row["count"] = min(
                        1000, max(1, round(args.ms / max(sample[0], 0.00005)))
                    )
    return result


def summarize(rows, memory):
    # Median within a pass, then across passes for each image, then sum.
    per_image = defaultdict(list)
    for row in rows:
        for op, items in row["measurements"].items():
            for k, v in items.items():
                if memory:
                    sample = [
                        v["baseline"],
                        v["first"],
                        v["peak"],
                        v["peak"] - v["baseline"],
                    ]
                else:
                    sample = [median(col) for col in zip(*v["ms"])]
                per_image[(row["name"], op, k)].append(sample)
    summary = {}
    for (name, op, k), samples in per_image.items():
        a = list(map(median, zip(*samples)))
        if memory:
            summary.setdefault(name, {}).setdefault(op, {})[k] = dict(
                zip(("base", "first", "peak", "increase"), a)
            )
        else:
            d = summary.setdefault(op, {}).setdefault(k, dict(wall_ms=0, cpu_ms=0))
            d["wall_ms"] += a[0]
            d["cpu_ms"] += a[1]
    if not memory:
        for op in summary.values():
            for d in op.values():
                d["cpu_per_wall"] = d["cpu_ms"] / d["wall_ms"]
    return summary


def collect_cpu(args, meta):
    fn = cpu.build()
    meta["hashes"]["cost.dylib"] = race.digest(
        Path(".work/cpu/cost.dylib").read_bytes()
    )
    for seed in args.seeds:
        rng = random.Random(seed)
        enc, dec = players(args.quality)
        writers = {k: cpu.Implementation(c) for k, c in enc.items()}
        readers = {k: cpu.Implementation(c) for k, c in dec.items()}
        for i, (name, img, _) in enumerate(inputs.cases(args.group, seed), 1):
            data = payloads(img, enc, args.quality)
            yield dict(
                name=name,
                seed=seed,
                w=img[0],
                h=img[1],
                sha=race.digest(img[2]),
                streams={k: race.digest(v) for k, v in data.items()},
                measurements=costs(fn, img, data, writers, readers, args, rng),
            )
            if args.limit and i >= args.limit:
                break


def tile(w, h, alpha):
    def rows(path):
        tw, th, pixels = read(path)
        for y in range(h):
            start = y % th * 4 * tw
            yield (pixels[start : start + 4 * tw] * ((w + tw - 1) // tw))[: 4 * w]

    rgba = bytearray().join(rows(".cache/kodak/kodim01.png"))
    if alpha:
        rgba[3::4] = b"".join(row[3::4] for row in rows(".cache/alpha2.png"))
    return w, h, bytes(rgba)


def footprint(exe, folder, img, files, players, op, key, runs):
    codec = players[key]
    writing = op == "encode"
    stream = key if writing else op
    src = "rgba" if writing else stream
    dst = key if writing else stream + ".rgba"
    cmd = [
        exe,
        codec.lib._name,
        "encode" if writing else "decode",
        str(codec.mode),
        str(codec.threads),
        str(img[0]),
        str(img[1]),
        str(len(files[stream])),
        folder / src,
        folder / dst,
        str(runs),
    ]
    return json.loads(subprocess.check_output(cmd))


def collect_memory(args, meta):
    exe = ctl.ROOT / "build" / "footprint"
    subprocess.run(
        [
            "clang",
            "-O3",
            "-mcpu=native",
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "benchmarks/native/vp8/footprint.c",
            "-o",
            exe,
        ],
        check=True,
    )
    meta["hashes"][exe.name] = race.digest(exe.read_bytes())
    enc, dec = players(args.quality)
    for alpha in (False, True):
        img = tile(3840, 2160, alpha)
        files = payloads(img, enc, args.quality)
        with TemporaryDirectory(dir=ctl.ROOT) as temp:
            path = Path(temp)
            (path / "rgba").write_bytes(img[2])
            for k, data in files.items():
                (path / k).write_bytes(data)
                if k in OPS:
                    (path / (k + ".rgba")).write_bytes(ctl.decode(ctl.REF, img, data))
            for seed in args.seeds:
                rng = random.Random(seed)
                results = {}
                for op in rng.sample(OPS, len(OPS)):
                    group = enc if op == "encode" else dec
                    results[op] = {
                        k: footprint(
                            exe, path, img, files, group, op, k, args.rounds + 1
                        )
                        for k in rng.sample(list(group), len(group))
                    }
                yield dict(
                    name="alpha" if alpha else "opaque",
                    seed=seed,
                    w=img[0],
                    h=img[1],
                    sha=race.digest(img[2]),
                    streams={k: race.digest(v) for k, v in files.items()},
                    measurements=results,
                )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("suite", choices=["cpu", "memory"])
    parser.add_argument("out", type=Path)
    parser.add_argument("--group", choices=[k for k in inputs.SETS if k != "wpd"])
    parser.add_argument("--quality", type=int, default=75)
    parser.add_argument("--seeds", nargs="+", type=int, default=race.SEEDS)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--ms", type=float)
    parser.add_argument("--limit", type=int)
    args = parser.parse_args()
    memory = args.suite == "memory"
    if memory and any(x is not None for x in (args.limit, args.group, args.ms)):
        parser.error("Memory uses two fixed 4K images and one call per round")
    args.group = "4K" if memory else args.group or "development"
    if not memory and args.ms is None:
        args.ms = 0.7
    if (
        args.rounds < 1
        or not 0 <= args.quality <= 100
        or (args.limit is not None and (args.limit < 1 or len(args.seeds) != 1))
        or (not memory and args.ms <= 0)
        or len(set(args.seeds)) != len(args.seeds)
    ):
        parser.error(
            "Check quality, rounds, seeds and limits. Use --limit with one seed"
        )
    if args.out.exists() or not args.out.name.endswith(".json.gz"):
        parser.error("Choose a new .json.gz file")
    args.seed = args.seeds[0]
    args.sources = OPS[1:]
    meta = race.stamp(args)
    meta.pop("seed")
    meta["seeds"] = args.seeds
    collect = collect_memory if memory else collect_cpu
    rows = list(collect(args, meta))
    if not rows:
        raise ValueError("Empty group")
    summary = summarize(rows, memory)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with gzip.open(args.out, "xt") as f:
        json.dump(dict(meta=meta, raw=rows, summary=summary), f, separators=(",", ":"))
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
