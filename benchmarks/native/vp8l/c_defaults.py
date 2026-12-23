"""Measure public lossless C calls on macOS or Linux using the development corpus."""

import argparse
import hashlib
import json
import random
import statistics
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MODES = ("one_shot", "new_context_reused", "fast_1", "fast_auto", "compact_auto")


def checksum(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def measure(lib, args, images):
    lib = lib.absolute()
    with tempfile.TemporaryDirectory() as work:
        app = Path(work) / "client"
        subprocess.run(
            [
                args.cc,
                "-std=c11",
                "-O3",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                HERE.parents[2] / "include/quickwebp",
                HERE / "c_defaults.c",
                lib,
                f"-Wl,-rpath,{lib.parent}",
                "-o",
                app,
            ],
            check=True,
        )
        command = [app, str(args.rounds)]
        for row in images:
            command.extend((str(row["width"]), str(row["height"]), row["path"]))
        lines = subprocess.check_output(command, text=True).splitlines()
    samples = [list(map(int, line.split())) for line in lines]
    expected = len(images) * args.rounds * len(MODES)
    if len(samples) != expected:
        raise ValueError(f"Expected {expected} samples, got {len(samples)}")
    totals = {}
    for j, name in enumerate(MODES):
        elapsed = [0] * args.rounds
        size = 0
        for _, r, mode, n, ns in samples:
            if mode == j:
                elapsed[r] += ns
                if r == 0:
                    size += n
        totals[name] = dict(
            bytes=size, median_ms=statistics.median(elapsed) / 1e6, round_ns=elapsed
        )
    return dict(library=lib.name, sha256=checksum(lib), results=totals, samples=samples)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("libraries", nargs="+", type=Path)
    parser.add_argument("--corpus", type=Path, default=HERE.parent / ".work/corpus")
    parser.add_argument("--cc", default="clang")
    parser.add_argument(
        "--rounds", default=5, type=int, choices=range(1, 1001), metavar="N"
    )
    parser.add_argument("-o", type=Path, required=True)
    args = parser.parse_args()
    images = []
    for group in ("gallery", "kodak", "misc"):
        base = args.corpus / group
        for item in json.loads((base / "index.json").read_text()):
            path = base / (item["id"] + ".rgba")
            images.append(
                dict(
                    name=group + "/" + item["id"],
                    width=item["w"],
                    height=item["h"],
                    sha256=checksum(path),
                    path=path,
                )
            )
    random.Random(41821).shuffle(images)
    runs = []
    for lib in args.libraries:
        report = measure(lib, args, images)
        print(lib.name, json.dumps(report["results"]), flush=True)
        runs.append(report)
    for image in images:
        del image["path"]
    record = dict(
        images=images,
        modes=MODES,
        rounds=args.rounds,
        fields=["image", "round", "mode", "bytes", "elapsed_ns"],
        runs=runs,
    )
    args.o.write_text(json.dumps(record, separators=(",", ":")) + "\n")


if __name__ == "__main__":
    main()
