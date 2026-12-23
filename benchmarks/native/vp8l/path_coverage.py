"""Measure reachable code on valid lossless WebPs. No instrumentation enters the timers."""

import argparse
import ctypes
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

import default_compat
import group_cases
import noise
import periods
import qoi
import transform_cases
import verify
from corpus import bench, load
from partition import diagnostic
from results_dir import artifact

ROOT = Path(".work/coverage")


def fixtures(seed, with_diagnostics):
    for group, key, img, streams in load():
        yield group + "/" + key, img, streams
    for name, img in verify.patterns(seed):
        yield name, img, {}
    for w, h, k, unit in periods.cases():
        raw = (unit * (h // k + 1))[: 4 * w * h]
        yield f"{w}x{h} period {k}", (w, h, raw), {}
    for ch in [1, 3, 4]:
        for alpha in [0, 127, 255]:
            w, h = 621, 157
            yield (
                f"random {ch}/{alpha}",
                (w, h, bytes(noise.noise(seed, w, h, ch, alpha))),
                {},
            )
    if with_diagnostics:
        for record in diagnostic():
            yield record["name"], qoi.read_png(record), qoi.source_data(record)


def sample(lib, seed, with_diagnostics):
    instrumented = bench.library(str(lib.resolve().with_suffix("")))
    print(seed, "legacy", default_compat.check(instrumented, seed), flush=True)
    print(seed, "transforms", transform_cases.check(instrumented)[0], flush=True)
    print(seed, "groups", group_cases.check(instrumented)[0], flush=True)
    fast = bench.Codec(bench.stock, 0)
    quick = bench.Codec(bench.tuned, 0, 1)
    reference = bench.Codec(bench.stock, 1)
    workers = (1, 2, 0)
    codecs = {
        (mode, k): bench.Codec(instrumented, mode, k)
        for k in workers
        for mode in (0, 1)
    }
    images = 0
    checks = 0
    for i, (name, img, streams) in enumerate(fixtures(seed, with_diagnostics)):
        key = workers[(i + seed) % 3]
        out = ctypes.create_string_buffer(len(img[2]))
        if "fast" not in streams:
            streams["fast"] = fast.encode(img, True)
        streams["quick_fast"] = quick.encode(img, True)
        if codecs[0, key].encode(img, True) != streams["quick_fast"]:
            raise ValueError(f"{name} bitstream")
        streams["compact"] = codecs[1, key].encode(img, True)
        for key in ("quick_fast", "compact"):
            reference.decode(img, streams[key], out)
            if out.raw != img[2]:
                raise ValueError(f"{name} {key}")
        for j, (kind, source) in enumerate(streams.items()):
            ctypes.memset(out, 0xA5, len(img[2]))
            codecs[0, workers[(i + j + seed) % 3]].decode(img, source, out)
            if out.raw != img[2]:
                raise ValueError((name, kind, "pixels"))
            checks += 1
        images += 1
    print(seed, images, "images and", checks, "decodes", flush=True)


def compiler_tool(name):
    return subprocess.check_output(["xcrun", "-f", name], text=True).strip()


def summarize(lib, data, seeds, with_diagnostics):
    payload = subprocess.check_output(
        [
            compiler_tool("llvm-cov"),
            "export",
            str(lib),
            "-instr-profile=" + str(data),
            "-summary-only",
        ]
    )
    report = json.loads(payload)["data"][0]
    files = {}
    for f in report["files"]:
        src = Path(f["filename"]).resolve().relative_to(Path.cwd())
        files[src.as_posix()] = f["summary"]
    item = dict(
        seeds=seeds,
        diagnostics=with_diagnostics,
        legacy=True,
        transform_orders=65,
        totals=report["totals"],
        files=files,
    )
    artifact("coverage.json").write_text(json.dumps(item, indent=2) + "\n")
    print(
        "Combined",
        {k: (v.get("covered"), v.get("count")) for k, v in item["totals"].items()},
        flush=True,
    )


def collect(args):
    ROOT.mkdir(exist_ok=True, parents=True)
    lib = ROOT / "coverage.dylib"
    subprocess.run(
        [
            "clang",
            "-mcpu=native",
            "-O2",
            "-std=c11",
            "-dynamiclib",
            "-D_DARWIN_C_SOURCE",
            "-I.",
            "-fprofile-instr-generate",
            "-fcoverage-mapping",
            "-fprofile-update=atomic",
            "-DQUICKWEBP_NO_LOSSY",
            "-Isrc",
            "-Iinclude/quickwebp",
            "bindings/python/bridge.c",
            *(
                p
                for p in Path("src/sources.txt").read_text().splitlines()
                if not p.startswith("src/vp8/")
            ),
            "-o",
            lib,
        ],
        check=True,
    )
    with tempfile.TemporaryDirectory(dir=ROOT) as scratch:
        for seed in args.seeds:
            env = dict(
                os.environ,
                LLVM_PROFILE_FILE=str(Path(scratch).resolve() / f"run-{seed}.profraw"),
            )
            cmd = [sys.executable, __file__, "--run", str(seed)]
            if args.with_diagnostics:
                cmd.append("--with-diagnostics")
            subprocess.run(cmd, env=env, check=True)
        profiles = list(Path(scratch).glob("*.profraw"))
        if len(profiles) != len(args.seeds):
            raise ValueError("Missing LLVM counters")
        data = ROOT / "codec.profdata"
        subprocess.run(
            [compiler_tool("llvm-profdata"), "merge", "-sparse", *profiles, "-o", data],
            check=True,
        )
    summarize(lib, data, args.seeds, args.with_diagnostics)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--seeds", nargs="+", type=int, default=[7, 29, 381])
    p.add_argument("--with-diagnostics", action="store_true")
    p.add_argument("--run", type=int, help=argparse.SUPPRESS)
    args = p.parse_args()
    if args.run is not None:
        sample(ROOT / "coverage.dylib", args.run, args.with_diagnostics)
    else:
        collect(args)
