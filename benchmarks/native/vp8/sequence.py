"""Time shuffled sequences of distinct still images with independent callers."""

import argparse
import ctypes as C
import gzip
import json
import random
import subprocess
from collections import defaultdict
from pathlib import Path
from statistics import median

import controls as ctl
import cpu
import inputs
import race
import resources as res


class Picture(C.Structure):
    _fields_ = [
        ("src", C.c_char_p),
        ("size", C.c_size_t),
        ("w", C.c_int),
        ("h", C.c_int),
        ("out", C.c_void_p),
        ("expected", C.c_char_p),
    ]


def build(meta):
    path = ctl.ROOT / "build" / "sequence.dylib"
    subprocess.run(
        [
            "clang",
            "-std=c11",
            "-O3",
            "-mcpu=native",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-dynamiclib",
            "benchmarks/native/vp8/sequence.c",
            "-o",
            path,
        ],
        check=True,
    )
    meta["hashes"][path.name] = race.digest(path.read_bytes())
    fn = C.CDLL(str(path.resolve())).sequence
    fn.argtypes = [
        C.POINTER(cpu.Implementation),
        C.c_size_t,
        C.POINTER(Picture),
        C.c_size_t,
        C.POINTER(C.c_uint64),
    ]
    fn.restype = C.c_int
    return fn


def batches(args, seed):
    # Bound input and output storage even when streaming a multi-GB corpus.
    batch = []
    pixels = 0
    for i, (name, image, _) in enumerate(inputs.cases(args.group, seed)):
        if args.limit and i >= args.limit:
            break
        area = image[0] * image[1]
        if batch and pixels + area > 24_000_000:
            yield batch
            batch = []
            pixels = 0
        pixels += area
        batch.append((name, image))
    if batch:
        yield batch


def pictures(op, images, files, players):
    # Only an encode's expected length varies between players. Preserve
    # every input and output through context destruction for borrowed APIs.
    def make(key):
        rows = (Picture * len(images))()
        for i, ((_, (w, h, rgba)), data) in enumerate(zip(images, files)):
            if op == "encode":
                rows[i] = Picture(rgba, len(data[key]), w, h, None, None)
            else:
                stream = data[op]
                expected = ctl.decode(ctl.REF, (w, h, rgba), stream)
                out = C.create_string_buffer(4 * w * h)
                rows[i] = Picture(
                    stream, len(stream), w, h, C.cast(out, C.c_void_p), expected
                )
        return rows

    if op == "encode":
        return {k: make(k) for k in players}
    shared = make(None)
    return dict.fromkeys(players, shared)


def sessions(player, count, rows):
    handles = (cpu.Implementation * count)()
    # ctypes copies only the C fields into an array, so it needs an explicit
    # reference to the objects that own the native handles.
    handles.owners = []
    for i in range(count):
        c = ctl.Codec(player.lib, player.mode, player.threads)
        c._borrow = rows
        handles.owners.append(c)
        handles[i] = cpu.Implementation(c)
    return handles


def trial(fn, players, rows, callers, rng, rounds):
    contexts = {k: sessions(c, callers, rows[k]) for k, c in players.items()}
    ns = (C.c_uint64 * 2)()
    samples = {k: [] for k in players}
    order = list(players)
    for _ in range(rounds + 1):
        rng.shuffle(order)
        for k in order:
            if not fn(contexts[k], callers, rows[k], len(rows[k]), ns):
                raise ValueError(f"{k} returned incorrect sizes or pixels")
            samples[k].append([n / 1e6 for n in ns])
    return samples


def measure(args, seed, fn):
    rng = random.Random(seed)
    enc, dec = res.players(args.quality)
    # Include the 3- and 6-worker WPD settings in addition to the CPU study.
    for n in (3, 6):
        dec[f"WPD{n}"] = ctl.Codec(ctl.stock, 2, n)
    for images in batches(args, seed):
        files = [res.payloads(im, enc, args.quality) for _, im in images]
        results = {}
        for op in rng.sample(res.OPS, len(res.OPS)):
            players = enc if op == "encode" else dec
            rows = pictures(op, images, files, players)
            results[op] = {
                n: trial(fn, players, rows, n, rng, args.rounds)
                for n in rng.sample(args.callers, len(args.callers))
            }
            del rows
        yield dict(
            seed=seed,
            inputs=[
                dict(
                    name=name,
                    pixels=w * h,
                    rgba=race.digest(src),
                    streams={k: race.digest(v) for k, v in data.items()},
                )
                for (name, (w, h, src)), data in zip(images, files)
            ],
            measurements=results,
        )


def summary(raw):
    # First sample warms a complete batch. Give each subsequent pass over
    # the whole collection equal weight, even if the batch boundaries move.
    sums = defaultdict(lambda: [0.0, 0.0])
    for batch in raw:
        for op, trials in batch["measurements"].items():
            for n, players in trials.items():
                for k, samples in players.items():
                    totals = sums[(batch["seed"], op, n, k)]
                    for j, times in enumerate(zip(*samples[1:])):
                        totals[j] += median(times)
    passes = defaultdict(list)
    for (_, op, n, k), totals in sums.items():
        passes[(op, n, k)].append(totals)
    output = {}
    for (op, n, k), samples in passes.items():
        wall, cpu_ms = map(median, zip(*samples))
        output.setdefault(op, {}).setdefault(n, {})[k] = dict(
            wall_ms=wall, cpu_ms=cpu_ms, passes=samples
        )
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument(
        "--group", choices=[k for k in inputs.SETS if k != "wpd"], default="development"
    )
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--callers", nargs="+", type=int, default=[1, 2, 4, 8])
    parser.add_argument("--quality", type=int, default=75)
    parser.add_argument("--seeds", nargs="+", type=int, default=race.SEEDS)
    parser.add_argument("--limit", type=int)
    args = parser.parse_args()
    if (
        args.rounds < 1
        or not 0 <= args.quality <= 100
        or len(set(args.callers)) != len(args.callers)
        or not all(1 <= n <= 12 for n in args.callers)
        or len(set(args.seeds)) != len(args.seeds)
        or (args.limit is not None and (args.limit < 1 or len(args.seeds) != 1))
    ):
        parser.error("Check rounds, quality, seeds, limit and caller counts (1–12)")
    if args.out.exists() or not args.out.name.endswith(".json.gz"):
        parser.error("Choose a new .json.gz file")
    args.seed = args.seeds[0]
    args.suite, args.ms, args.sources = "sequence", None, res.OPS[1:]
    meta = race.stamp(args)
    meta.pop("seed")
    meta.update(callers=args.callers, seeds=args.seeds, batch_pixels=24_000_000)
    fn = build(meta)
    raw = []
    names = None
    for seed in args.seeds:
        rows = list(measure(args, seed, fn))
        seen = [(f["name"], f["rgba"]) for r in rows for f in r["inputs"]]
        if (
            not seen
            or len(set(seen)) != len(seen)
            or (names is not None and names != set(seen))
        ):
            raise ValueError("Empty, duplicate or inconsistent input set")
        names = set(seen)
        raw.extend(rows)
        print(f"Seed {seed} completed {len(seen)} inputs across {len(rows)} batches")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with gzip.open(args.out, "xt") as f:
        json.dump(
            dict(meta=meta, raw=raw, summary=summary(raw)), f, separators=(",", ":")
        )


if __name__ == "__main__":
    main()
