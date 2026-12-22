"""Small test harness for native candidate builds and differential measurements."""

import ctypes as C
import random
import subprocess
from collections import defaultdict
from pathlib import Path
from statistics import median
from time import perf_counter_ns

from corpus import bench, load, sources

base = Path("native")


def build(name, files=None, flags=()):
    folder = Path(".work") / name
    folder.mkdir(exist_ok=True, parents=True)
    for k, v in (files or {}).items():
        (folder / k).write_text(v)
    src = [
        str(folder / p.name if p.name in (files or {}) else p)
        for p in sorted(base.glob("*.c"))
    ]
    subprocess.run(
        [
            "clang",
            "-O3",
            "-mcpu=native",
            "-flto",
            "-std=c11",
            "-dynamiclib",
            "-fblocks",
            "-DPATCH_ONLY",
            "-Inative",
            *flags,
            "bridge.c",
            *src,
            "-o",
            f".cache/{name}.dylib",
        ],
        check=True,
    )


def timed(funcs, rng, rounds=5, loops=1):
    keys = list(funcs)
    samples = defaultdict(list)
    for _ in range(rounds):
        rng.shuffle(keys)
        for k in keys:
            f = funcs[k]
            t = perf_counter_ns()
            for i in range(loops):
                f()
            samples[k].append((perf_counter_ns() - t) / (loops * 1e6))
    return {k: median(samples[k]) for k in keys}


def decoder(
    names,
    groups=("gallery", "kodak", "misc"),
    kinds=tuple(sources),
    threads=2,
    seed=281,
    rounds=5,
    passes=1,
    more=None,
    fast_only=False,
):
    codecs = {k: bench.Codec(bench.library(k), 0, threads) for k in names}
    if more:
        codecs.update(more)
    rng = random.Random(seed)
    fixtures = list(load(groups, kinds))
    rows = []
    for run in range(passes):
        rng.shuffle(fixtures)
        for group, name, img, files in fixtures:
            out = C.create_string_buffer(len(img[2]))
            if fast_only and len(img[2]) < 100000:
                continue
            for src, data in files.items():
                tasks = {
                    k: lambda d=d, img=img, data=data, out=out: d.decode(img, data, out)
                    for k, d in codecs.items()
                }
                for k, task in tasks.items():
                    C.memset(out, 0xA5, len(out))
                    task()
                    if out.raw != img[2]:
                        raise ValueError(f"{name} {src} {k} output mismatch")
                ms = timed(tasks, rng, rounds)
                rows.append(dict(group=group, name=name, run=run, source=src, ms=ms))
    return rows


def encoder(
    names,
    groups=("gallery", "kodak", "misc"),
    seed=824,
    rounds=5,
    passes=1,
    check_bytes=True,
    more=None,
    mode=0,
    threads=1,
):
    codecs = {k: bench.Codec(bench.library(k), mode, threads) for k in names}
    if more:
        codecs.update(more)
    ref = bench.Codec(bench.stock, 1)
    rng = random.Random(seed)
    fixtures = list(load(groups, ("fast",)))
    rows = []
    for run in range(passes):
        rng.shuffle(fixtures)
        for group, name, img, files in fixtures:
            out = C.create_string_buffer(len(img[2]))
            sizes = {}
            for k, enc in codecs.items():
                data = enc.encode(img, True)
                if check_bytes and data != files["fast"]:
                    raise ValueError(f"{name} {k} stream mismatch")
                C.memset(out, 0xA5, len(out))
                ref.decode(img, data, out)
                if out.raw != img[2]:
                    raise ValueError(f"{name} {k} output mismatch")
                sizes[k] = len(data)
            tasks = {k: lambda e=e, img=img: e.encode(img) for k, e in codecs.items()}
            ms = timed(tasks, rng, rounds)
            rows.append(
                dict(
                    group=group, name=name, run=run, source="encode", ms=ms, sizes=sizes
                )
            )
    return rows


def summarize(rows, metric="ms", by="group"):
    out = defaultdict(lambda: defaultdict(lambda: defaultdict(float)))
    for row in rows:
        key = f"{row[by]}/{row['source']}" if by else row["source"]
        for k, v in row[metric].items():
            out[key][k][row["run"]] += v
            out["Total"][k][row["run"]] += v
    cols = sorted(out["Total"])
    print(f"{'group':17}", *(f"{c:>11}" for c in cols))
    for label in sorted(out):
        print(f"{label:17}", *(f"{median(out[label][c].values()):11.3f}" for c in cols))
