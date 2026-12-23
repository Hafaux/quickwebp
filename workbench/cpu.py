"""Time latency and cumulative process CPU use on 96 images or the full QOI set."""

import argparse
import ctypes as C
import gzip
import json
import random
import subprocess
from pathlib import Path
from statistics import median

import measure as m
from analyze import EXTERNAL
from implementations import codec, encoders
from results_dir import artifact

WRITE = (
    "Fast 1",
    "Fast 2",
    "Fast auto",
    "Compact 1",
    "Compact auto",
    "WLL Fast",
    "image-webp",
)
READ = ("Quick 1", "Quick 2", "Quick auto", "WPD 1", "WPD 2", "WPD auto", "libwebp")
# The full run revisits the fastest external writers and readers from the
# original study. Keep the 96-image comparison unchanged for earlier reports.
FULL_WRITE = ("Fast 1", "Fast auto", "Compact 1", "Compact auto", "WLL Fast")
FULL_READ = ("Quick 1", "Quick auto", "WPD auto")
vp, i, n, u64 = C.c_void_p, C.c_int, C.c_size_t, C.c_uint64


class Implementation(C.Structure):
    _fields_ = [
        ("encode", vp),
        ("release", vp),
        ("decode", vp),
        ("ctx", vp),
        ("mode", i),
    ]

    def __init__(self, c):
        self.codec = c  # Own the context as long as any of its pointers are in use.
        lib = c.lib
        super().__init__(
            C.cast(lib.encode_image, vp),
            C.cast(lib.release_image, vp),
            C.cast(lib.decode_image, vp),
            c.ctx,
            c.mode,
        )


def build():
    p = Path(".work/cpu")
    p.mkdir(parents=True, exist_ok=True)
    lib = p / "cost.dylib"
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
            "workbench/cpu.c",
            "-o",
            lib,
        ],
        check=True,
    )
    fn = C.CDLL(str(lib.resolve())).measure_work
    fn.argtypes = [C.POINTER(Implementation), vp, i, i, vp, n, vp, i, C.POINTER(u64)]
    fn.restype = i
    return fn


def trial(fn, image, files, enc, dec, reference, rng):
    w, h, raw = image
    out = C.create_string_buffer(len(raw))
    result = (u64 * 2)()
    loops = min(128, max(1, (131072 + w * h - 1) // (w * h)))
    sample = {}
    sizes = {}
    for name in m.ordered(enc, rng):
        data = enc[name].codec.encode(image, True)
        kind = encoders[name][3]
        if kind in m.bench.QUICK_MODES and kind not in files:
            files[kind] = data
            for check in (reference, dec["Quick 1"].codec):
                m.verification(check, image, data, out)
        elif data != files[kind]:
            raise ValueError(f"{name} different bytes")
        sizes[name] = len(data)
    for op in m.ordered(("encode", *EXTERNAL), rng):
        payload = files.get(op)
        group = dec if payload else enc
        timings = {name: [] for name in group}
        for rep in range(m.ROUNDS + 1):
            for key in m.ordered(group, rng):
                imp = group[key]
                count = loops if rep else 1
                length = len(payload) if payload else sizes[key]
                if not fn(C.byref(imp), raw, w, h, payload, length, out, count, result):
                    raise ValueError(
                        (op, key, w, h, "unexpected size, pixels or clock")
                    )
                if payload:
                    # WPD borrows both buffers through opening its next input.
                    imp.codec._borrow = (payload, out)
                if rep:
                    timings[key].append([x / (count * 1e6) for x in result])
        sample[op] = timings
    return dict(loops=loops, ms=sample)


def summarize(rows, seeds, writers=WRITE, readers=READ):
    report = {}
    groups = {
        "encode": ("encode",),
        "external_decode": EXTERNAL,
        **{k: (k,) for k in EXTERNAL},
    }
    for label, inputs in groups.items():
        stats = report[label] = {}
        for name in writers if label == "encode" else readers:
            totals = []
            for seed in seeds:
                block = [r for r in rows if r["seed"] == seed]
                totals.append(
                    [
                        sum(
                            median(item[d] for item in r["ms"][op][name])
                            for op in inputs
                            for r in block
                        )
                        for d in (0, 1)
                    ]
                )
            clock, cpu = map(median, zip(*totals))
            stats[name] = dict(
                wall_ms=clock,
                cpu_ms=cpu,
                cpu_per_wall=cpu / clock,
                passes_wall_cpu_ms=totals,
            )
    return report


def run(smoke, full=False):
    fn = build()
    records = m.records("qoi", api=not full)
    writers, readers = (FULL_WRITE, FULL_READ) if full else (WRITE, READ)
    seeds = m.SEEDS[:1] if smoke else m.SEEDS
    if len(records) != (2821 if full else 96):
        raise ValueError("Incomplete QOI sample")
    if smoke:
        records = records[:2]
    rows = []
    for seed in seeds:
        rng = random.Random(seed)
        enc = {k: Implementation(codec(k, True)) for k in writers}
        dec = {k: Implementation(codec(k, False)) for k in readers}
        reference = codec("libwebp", False)
        for i, rec in enumerate(m.ordered(records, rng), 1):
            image, files = m.read(rec)
            item = trial(fn, image, files, enc, dec, reference, rng)
            if full:
                kinds = (*EXTERNAL, *m.bench.QUICK_MODES)
                item["rgba"] = rec["rgba"]
                item["bytes"] = {k: len(files[k]) for k in kinds}
                item["sha256"] = {k: m.digest(files[k]) for k in kinds}
                if i % 256 == 0:
                    print(seed, i, flush=True)
            rows.append(
                dict(
                    name=rec["name"],
                    pool=rec["pool"],
                    seed=seed,
                    w=rec["w"],
                    h=rec["h"],
                    **item,
                )
            )
        print("Finished seed", seed, flush=True)
    report = summarize(rows, seeds, writers, readers)
    if full:
        first = {r["name"]: r["sha256"] for r in rows if r["seed"] == seeds[0]}
        if len(first) != len(records) or any(
            r["sha256"] != first[r["name"]] for r in rows
        ):
            raise ValueError("Lossless streams changed across passes")
    for label in ("encode", "external_decode"):
        for key, record in report[label].items():
            print(
                label,
                key,
                *(round(record[k], 3) for k in ("wall_ms", "cpu_ms", "cpu_per_wall")),
            )
    if not smoke:
        meta = dict(
            notes="Native warm calls in milliseconds. Cumulative CPU time covers all threads of the process. It is not a measurement of energy.",
            images=len(records),
            seeds=seeds,
            rounds=m.ROUNDS,
            stats=report,
        )
        stem = "cpu-full" if full else "cpu"
        if full:
            meta["bytes"] = {
                k: sum(r["bytes"][k] for r in rows if r["seed"] == seeds[0])
                for k in rows[0]["bytes"]
            }
            meta["hashes"] = {
                path.name: m.digest(path.read_bytes())
                for path in (Path(m.bench.stock._name), Path(m.bench.tuned._name))
            }
        artifact(stem + ".json").write_text(json.dumps(meta, indent=2) + "\n")
        with gzip.open(artifact(stem + ".jsonl.gz"), "wt") as f:
            for row in rows:
                print(json.dumps(row, separators=(",", ":")), file=f)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--smoke", action="store_true")
    p.add_argument(
        "--full",
        action="store_true",
        help="Compare with WLL Fast and WPD auto on all 2,821 originals",
    )
    args = p.parse_args()
    run(args.smoke, args.full)
