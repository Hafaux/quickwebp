"""Measure throughput across independent images and caller counts."""

import argparse
import ctypes as C
import json
import random
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from statistics import median

from analyze import EXTERNAL, QUICK_KINDS

worker = threading.local()
CALLERS = (1, 2, 4, 8, 12)
ENCODE = (
    "Fast 1",
    "Fast 2",
    "Fast auto",
    "Compact 1",
    "Compact auto",
    "Previous",
    "WLL Fast",
    "libwebp z0",
    "libwebp z0 MT",
    "libwebp z6",
    "zenwebp",
    "image-webp",
)
DECODE = (
    "Quick 1",
    "Quick 2",
    "Quick auto",
    "Previous",
    "WPD 1",
    "WPD 2",
    "WPD auto",
    "ImageIO",
    "WLL",
    "libwebp",
    "zenwebp",
    "image-webp",
)


def setup(name, encode):
    from implementations import codec

    worker.handle = codec(name, encode)


def execute(job):
    img, data, buffer = job
    if data is None:
        return worker.handle.encode(img)
    worker.handle.decode(img, data, buffer)
    return 0


def make_fixtures():
    from corpus import bench, load
    from implementations import codec

    modes = bench.quick_encoders()
    threaded = codec("libwebp z0 MT", True)
    checks = {k: codec(k, False) for k in ("libwebp", "Quick 1")}
    items = []
    for group, key, img, streams in load():
        for kind, workers in modes.items():
            streams[kind] = bench.checked_encode(img, workers, (group, key, kind))
        # libwebp may choose a different representation in threaded mode.
        streams["z0mt"] = threaded.encode(img, True)
        out = C.create_string_buffer(len(img[2]))
        for k in ("z0mt", *modes):
            for name, check in checks.items():
                C.memset(out, 0xA5, len(img[2]))
                check.decode(img, streams[k], out)
                if out.raw != img[2]:
                    raise ValueError((group, key, k, name, "pixel mismatch"))
        items.append((img, streams))
    if len(items) != 64:
        raise ValueError("Missing development files")
    return items


def execute_series(pool, jobs, expected):
    # Buffers for distinct tasks never alias, including different streams
    # of the same original. Verify all images again after each timed batch.
    for img, data, out in jobs:
        if data is not None:
            C.memset(out, 0xA5, len(img[2]))
    start = time.perf_counter_ns()
    result = list(pool.map(execute, jobs))
    elapsed = (time.perf_counter_ns() - start) / 1e6
    if expected is not None:
        if result != expected:
            raise ValueError("Different encoded sizes")
    else:
        for img, _, out in jobs:
            if img[2] != out.raw:
                raise ValueError("Different decoded pixels")
    return elapsed


def run_trial(items, order, callers, name, source):
    from implementations import encoders

    encode = source == "encode"
    expected = None
    jobs = []
    if encode:
        kind = encoders[name][-1]
        jobs = [(items[i][0], None, None) for i in order]
        expected = [len(items[i][1][kind]) for i in order]
    else:
        for i, k in order:
            img, files = items[i]
            jobs.append((img, files[k], C.create_string_buffer(len(img[2]))))
    with ThreadPoolExecutor(
        max_workers=callers, initializer=setup, initargs=(name, encode)
    ) as pool:
        execute_series(pool, jobs, expected)
        return [execute_series(pool, jobs, expected) for _ in range(3)]


def collect(path):
    from measure import SEEDS

    inputs = make_fixtures()
    runs = []
    for run, seed in enumerate(SEEDS):
        rng = random.Random(seed)
        callers_list = list(CALLERS)
        rng.shuffle(callers_list)
        for callers in callers_list:
            order = list(range(len(inputs)))
            rng.shuffle(order)
            external = [(i, k) for k in EXTERNAL for i in order]
            rng.shuffle(external)
            jobs = (
                [(k, "encode", order) for k in ENCODE]
                + [(k, "external", external) for k in DECODE]
                + [
                    (k, kind, [(i, kind) for i in order])
                    for kind in QUICK_KINDS
                    for k in DECODE
                ]
            )
            rng.shuffle(jobs)
            for name, src, sequence in jobs:
                values = run_trial(inputs, sequence, callers, name, src)
                runs.append(
                    dict(
                        run=run,
                        seed=seed,
                        callers=callers,
                        source=src,
                        codec=name,
                        images=len(sequence),
                        ms=values,
                    )
                )
            print("Batch pass", run + 1, "completed", callers, "callers", flush=True)
    path.write_text(json.dumps(runs, indent=2) + "\n")
    return runs


def summarize(rows, folder):
    out = []
    for source in ("encode", "external", *QUICK_KINDS):
        if source == "quick_fast" and not any(r["source"] == source for r in rows):
            continue  # Archived runs only recorded Compact separately.
        for n in CALLERS:
            subset = [r for r in rows if r["callers"] == n and r["source"] == source]
            med = {
                k: median(median(r["ms"]) for r in subset if r["codec"] == k)
                for k in sorted({r["codec"] for r in subset})
            }
            ours = [
                k
                for k in med
                if k.startswith("Fast " if source == "encode" else "Quick ")
            ]
            rivals = [
                k
                for k in med
                if k not in ours and not k.startswith("Compact ") and k != "Previous"
            ]
            quickest = min(ours, key=med.get)
            best = min(rivals, key=med.get)
            out.append(
                dict(
                    source=source,
                    callers=n,
                    ms=med,
                    best_quick=quickest,
                    best_external=best,
                    speedup=med[best] / med[quickest],
                    default_speedup=med[best]
                    / med["Fast auto" if source == "encode" else "Quick auto"],
                )
            )
            print(source, n, quickest, best, round(med[best] / med[quickest], 3))
    (folder / "batch-report.json").write_text(json.dumps(out, indent=2) + "\n")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--dest", type=Path, default=Path(".work/replay"))
    p.add_argument("--report-only", action="store_true")
    args = p.parse_args()
    f = args.dest / "batch.json"
    summarize(json.loads(f.read_text()) if args.report_only else collect(f), args.dest)
