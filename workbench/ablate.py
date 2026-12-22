"""Rebuild one change at a time against the frozen release in disposable folders.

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
    "no_parallel_entropy": (
        "dec.c",
        "if (dec->workers > 1 && n >= 16384",
        "if (0 && n >= 16384",
    ),
    "no_row_pipeline": (
        "dec.c",
        "if (dec->workers > 1 && n >= 32768",
        "if (0 && n >= 32768",
    ),
    "no_split_pipeline": ("dec.c", "if (n >= 81920 && parts >= 3)", "if (0)"),
    "no_local_copies": ("dec.c", "if (pos < dist) return 0;", "return 0;"),
    "no_combined_repeat": (
        "dec.c",
        "if (d == 1 && skip + dl",
        "if (0 && d == 1 && skip + dl",
    ),
    "no_green_table": (
        "dec.c",
        "if (g->pair_mask && !single_literal(",
        "if (!g->green_only && g->pair_mask && !single_literal(",
    ),
    "no_blue_alpha_lookup": ("dec.c", "if (!(ba & 192))", "if (0 && !(ba & 192))"),
    "no_parallel_tables": ("dec.c", "if (next < 4096) jobs = 1;", "jobs = 1;"),
    "no_top_rows": ("dec.c", "st.top = top_only(&st);", "st.top = 0;"),
    "no_rgb_fusion": (
        "dec.c",
        "const int fuse = g->alpha_trivial",
        "const int fuse = 0 && g->alpha_trivial",
    ),
    "no_multigroup_loop": (
        "dec.c",
        "dec->multi = num_groups > 1",
        "dec->multi = 0 && num_groups > 1",
    ),
    "no_grayscale_rows": (
        "dec.c",
        "st.gray = gray_eligible(",
        "st.gray = 0 && gray_eligible(",
    ),
    "no_select_diagonals": (
        "dec.c",
        "static int four_eligible(const state* st, int y) {",
        "static int four_eligible(const state* st, int y) { return 0;",
    ),
    "no_twelve_rows": (
        "dec.c",
        "if (y + 12 <= end_row &&",
        "if (0 && y + 12 <= end_row &&",
    ),
    "no_mixed_diagonals": (
        "dec.c",
        "if (y + 4 <= end_row && mixed_four(",
        "if (0 && y + 4 <= end_row && mixed_four(",
    ),
    "no_direct_literals": (
        "dec.c",
        "const int skip_pairs =",
        "st.raw=GENERAL; const int skip_pairs =",
    ),
}
FAST = {
    "serial_transform": ("fast.c", "if (width < 64) stripes = 1;", "stripes = 1;"),
    "no_joint_codes": (
        "fast.c",
        "if (!solid && !f->mono && n >= 131072u * parts)",
        "if(0)",
    ),
    "no_mono_counts": (
        "fast.c",
        "alpha_groups(f, tiles);",
        "f->mono=0; alpha_groups(f, tiles);",
    ),
    "no_parallel_emit": (
        "encoder_shared.h",
        "run_jobs(parts, f->workers, ^(size_t i) {\n    write_strip",
        "run_jobs(parts, 1, ^(size_t i) {\n    write_strip",
    ),
}
COMPACT = {
    "no_palette": ("enc.c", "compact ? try_palette(", "0 ? try_palette("),
    "no_wide_palette": ("enc.c", "try_wide(&bw,", "0 && try_wide(&bw,"),
    "no_cross": ("compact.c", "need_cross = count &&", "need_cross = 0 && count &&"),
    "always_subtract_green": (
        "compact.c",
        "original = need_cross &&",
        "original = 0 && need_cross &&",
    ),
    "literal_maps": (
        "encoder_shared.h",
        "if (n >= 128 && !bw->error)",
        "if (0 && n >= 128 && !bw->error)",
    ),
    "no_row_repetition": (
        "enc.c",
        "const int period = repeated_rows(",
        "const int period = 0 && repeated_rows(",
    ),
    "no_raw_bytes": ("enc.c", "raw = wll_try_bytes(", "raw = 0 && wll_try_bytes("),
    "no_distant_copies": (
        "compact.c",
        "const int distant =",
        "const int distant = 0 &&",
    ),
    "no_cache": ("encoder_shared.h", "int hit = cache[slot] == v;", "int hit = 0;"),
    "single_cluster": (
        "compact.c",
        "cluster_labels(f, tiles_y, jobs, stripes);",
        "alpha_groups(f, tiles);",
    ),
    "constant_predictor": (
        "compact.c",
        "choose_mode(f, i * GROUP_TILE, y);",
        "WLL_PRED_SELECT;",
    ),
}


def replace_file(name, old, new):
    p = Path("native") / name
    s = p.read_text()
    if s.count(old) != 1 or old == new:
        raise ValueError((name, old, s.count(old)))
    replacements = {p.name: p.read_text() for p in Path("native").glob("*.[ch]")}
    replacements[name] = s.replace(old, new)
    return replacements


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
                        if kind == "fast" and stream != files["fast"]:
                            raise ValueError((name, k, "fast"))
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
    comp = bench.Codec(bench.tuned, 1, 1)
    for _, _, img, files in data:
        files["compact"] = comp.encode(img, True)
    for kind, changes in tests.items():
        if args.kind and args.kind != kind:
            continue
        prepare(changes)
        measure(changes, kind, data, args.dest)


if __name__ == "__main__":
    main()
