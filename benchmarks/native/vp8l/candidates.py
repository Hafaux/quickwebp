"""Small test harness for native candidate builds and differential measurements."""

import ctypes as C
import random
import subprocess
from collections import defaultdict
from pathlib import Path
from statistics import median
from tempfile import TemporaryDirectory
from time import perf_counter_ns

from corpus import bench, load, sources


def build(name, files=None, flags=()):
    """Build a throwaway copy so relative header includes see the edits."""
    Path(".work").mkdir(exist_ok=True)
    with TemporaryDirectory(prefix=name + "-", dir=".work") as tmp:
        folder = Path(tmp)
        edits = dict(files or {})
        for unit in ("src/vp8l", "src/core", "include/quickwebp", "include/webp"):
            for path in Path(unit).glob("*.[ch]"):
                dst = folder / path
                dst.parent.mkdir(exist_ok=True, parents=True)
                dst.write_text(edits.pop(str(path), path.read_text()))
        if edits:
            raise ValueError(f"Unknown lossless candidate sources {list(edits)}")
        manifest = Path("src/sources.txt").read_text().splitlines()
        subprocess.run(
            [
                "clang",
                "-O3",
                "-mcpu=native",
                "-flto",
                "-std=c11",
                "-dynamiclib",
                "-D_DARWIN_C_SOURCE",
                "-DQUICKWEBP_NO_LOSSY",
                "-ffp-contract=off",
                f"-I{folder}/src",
                f"-I{folder}/include/quickwebp",
                "-I.",
                *flags,
                "bindings/python/bridge.c",
                *(folder / p for p in manifest if not p.startswith("src/vp8/")),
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
    reference = bench.Codec(bench.tuned, mode, 1)
    fixtures = list(load(groups, ()))
    rows = []
    for run in range(passes):
        rng.shuffle(fixtures)
        for group, name, img, files in fixtures:
            out = C.create_string_buffer(len(img[2]))
            sizes = {}
            expected = reference.encode(img, True) if check_bytes else None
            for k, enc in codecs.items():
                data = enc.encode(img, True)
                if check_bytes and data != expected:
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
