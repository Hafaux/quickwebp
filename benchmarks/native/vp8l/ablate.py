"""Build each change in isolation and measure it against the current codec.

Ablations can change which other branches become eligible. The measured
differences therefore must not be added as independent speedups.
"""

import argparse
import ctypes as C
import json
import random
from pathlib import Path
from statistics import median

from candidates import build
from corpus import bench, load
from measure import SEEDS, read
from native_timer import decode_ms, encode_ms
from partition import diagnostic

# (filename, old text, replacement). An accidental stale source hook fails.
DEC = {
    "no_speculative_slices": (
        "src/vp8l/read_pipeline.h",
        "int i = split_stream(b, s, p, m, workers);",
        "int i = 0;",
    ),
    "no_pipeline": (
        "src/vp8l/read_pipeline.h",
        "if (workers > 1 && !i && b->end",
        "if (0 && workers > 1 && !i && b->end",
    ),
    "no_combined_lookup": (
        "src/vp8l/read_jump.h",
        "if ((m && m->skip_optional) || s->width * s->height < 512 * s->count)",
        "if (1)",
    ),
    "serial_tables": (
        "src/vp8l/read_jump.h",
        "int jobs = qw_min(s->count, workers);",
        "int jobs = 1;",
    ),
    "no_palette_table": (
        "src/vp8l/read_pixels.h",
        "pack > 1 && w * h >= 4096",
        "0 && pack > 1 && w * h >= 4096",
    ),
}
FAST = {
    "one_prefix_group": (
        "src/vp8l/write.c",
        "int split = pixels >= 32768;",
        "int split = 0;",
    ),
    "fixed_predictor": (
        "src/vp8l/write.c",
        "int mode = fast_mode(rgba, width, height, stride);",
        "int mode = 11;",
    ),
    "one_strip": (
        "src/vp8l/write.c",
        "int count = qw_min(rows, qw_min(MAX_STRIPS, qw_max(1, pixels / 40000)));",
        "int count = 1;",
    ),
}
COMPACT = {
    "no_palette": (
        "src/vp8l/write_compact.h",
        "int palette = enumerate(&pal, rgba, width, rows, stride);",
        "int palette = 0;",
    ),
    "one_cluster": (
        "src/vp8l/write_compact.h",
        "int target = qw_min(high ? 11 : 8, 1 + pixels / 24000);",
        "int target = 1;",
    ),
    "no_color_cache": (
        "src/vp8l/write_compact.h",
        "if (options.cache && (seen & 0xffff00ffu))",
        "if (0)",
    ),
}


def replace_file(name, old, new):
    s = Path(name).read_text()
    if s.count(old) != 1 or old == new:
        raise ValueError((name, old, s.count(old)))
    return {name: s.replace(old, new)}


def prepare(changes):
    for name, args in changes.items():
        build("omit_" + name, replace_file(*args))


def measure(changes, kind, fixtures, folder):
    mode = int(kind == "compact")
    codecs = {
        "full": bench.Codec(bench.tuned, mode, 0),
        "single": bench.Codec(bench.tuned, mode, 1),
    }
    codecs.update(
        {name: bench.Codec(bench.library("omit_" + name), mode, 0) for name in changes}
    )
    ref = bench.Codec(bench.stock, 1)
    results = []
    for seed in SEEDS:
        rng = random.Random(seed)
        sample = fixtures.copy()
        rng.shuffle(sample)
        for group, name, img, files in sample:
            out = C.create_string_buffer(len(img[2]))
            for src, data in files.items() if kind == "decode" else [(kind, None)]:
                sizes = {}
                ms = {k: [] for k in codecs}
                for k, c in codecs.items():
                    if data is not None:
                        decode_ms(c, img, data, out, 1)
                    else:
                        stream = c.encode(img, True)
                        if k in ("full", "single") and stream != files["quick_" + kind]:
                            raise ValueError((name, k, "non-deterministic", kind))
                        decode_ms(ref, img, stream, out, 1)
                        sizes[k] = len(stream)
                order = list(codecs)
                for _ in range(3):
                    rng.shuffle(order)
                    for k in order:
                        if data is None:
                            dt = encode_ms(codecs[k], img, sizes[k], 1)
                        else:
                            dt = decode_ms(codecs[k], img, data, out, 1)
                        ms[k].append(dt)
                results.append(
                    dict(
                        seed=seed, pool=group, name=name, source=src, ms=ms, bytes=sizes
                    )
                )
    report = {}
    for src in sorted({r["source"] for r in results}) + ["all"]:
        data = [r for r in results if src == "all" or r["source"] == src]
        times = {
            k: [sum(median(r["ms"][k]) for r in data if r["seed"] == s) for s in SEEDS]
            for k in codecs
        }
        sizes = {
            k: sum(r["bytes"].get(k, 0) for r in data if r["seed"] == SEEDS[0])
            for k in codecs
        }
        report[src] = {
            k: dict(
                ms=median(t),
                passes=t,
                vs_full_time=median(t) / median(times["full"]),
                bytes=sizes[k],
            )
            for k, t in times.items()
        }
    print(
        kind,
        {k: round(s["vs_full_time"], 3) for k, s in report["all"].items()},
        flush=True,
    )
    (folder / f"ablation-{kind}.json").write_text(json.dumps(report, indent=2) + "\n")
    import gzip

    (folder / f"ablation-{kind}-raw.json.gz").write_bytes(
        gzip.compress(json.dumps(results).encode(), mtime=0)
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, default=Path(".work/replay"))
    parser.add_argument("--check-hooks", action="store_true")
    parser.add_argument(
        "--with-diagnostics",
        action="store_true",
        help="Include the 256 development images from the registered split",
    )
    parser.add_argument("--kind", choices=("fast", "compact", "decode"))
    args = parser.parse_args()
    tests = {"fast": FAST, "compact": COMPACT, "decode": DEC}
    for changes in tests.values():
        for key, edit in changes.items():
            try:
                replace_file(*edit)
            except ValueError as ex:
                raise ValueError(key, ex) from ex
    if args.check_hooks:
        return
    args.dest.mkdir(exist_ok=True, parents=True)
    data = list(load())
    if args.with_diagnostics:
        for record in diagnostic():
            img, streams = read(record)
            data.append((record["pool"], record["name"], img, streams))
    fast = bench.Codec(bench.tuned, 0, 1)
    comp = bench.Codec(bench.tuned, 1, 1)
    for _, _, img, files in data:
        files["quick_fast"] = fast.encode(img, True)
        files["quick_compact"] = comp.encode(img, True)
    for kind, changes in tests.items():
        if args.kind and args.kind != kind:
            continue
        prepare(changes)
        measure(changes, kind, data, args.dest)


if __name__ == "__main__":
    main()
