"""Public API comparison with two pure Go encoders. No timer includes IPC."""

import argparse
import ctypes
import gzip
import json
import random
import statistics
import struct
import subprocess
from pathlib import Path

from measure import (
    ROUNDS,
    SEEDS,
    api_decode,
    api_encode,
    api_time,
    bench,
    decode_ms,
    digest,
    ordered,
    quickwebp,
    read,
    records,
)
from results_dir import artifact

ROOT = Path(".work/rivals").resolve()
REV = "294fe4b1cc91d425b1258eac13f2de5e12478e34"
ALT_REV = "7c2a27513cbed762a3c5ac41d5262de31c677fa5"
NAME = "vpx Go"
ALTERNATIVE = "gowebper"
KEYS = (NAME, "Quick 1", "Quick auto")


def checkout(repo, revision):
    ROOT.mkdir(exist_ok=True, parents=True)
    src = ROOT / repo.split("/")[-1]
    if not src.exists():
        subprocess.run(["git", "init", "-q", str(src)], check=True)
        subprocess.run(
            ["git", "fetch", "--depth=1", f"https://github.com/{repo}.git", revision],
            cwd=src,
            check=True,
        )
        subprocess.run(
            ["git", "checkout", "-q", "--detach", "FETCH_HEAD"], cwd=src, check=True
        )
    if subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=src, text=True
    ).strip() != revision or subprocess.check_output(
        ["git", "status", "--porcelain"], cwd=src
    ):
        raise ValueError(f"Expected clean {repo} checkout at {revision}")


def build():
    checkout("gen2brain/vpx", REV)
    checkout("eringen/gowebper", ALT_REV)
    src = ROOT / "go-comparison"
    src.mkdir(exist_ok=True)
    (src / "go.mod").write_text(
        "module example.com/quickwebp/benchmark\n\ngo 1.24.0\n"
        "require (\n github.com/gen2brain/vpx v0.0.0\n github.com/eringen/gowebper v0.0.0\n)\n"
        "replace github.com/gen2brain/vpx => ../vpx\n"
        "replace github.com/eringen/gowebper => ../gowebper\n"
    )
    exe = ROOT / "go-vpx"
    subprocess.run(
        [
            "go",
            "build",
            "-mod=readonly",
            "-p",
            "1",
            "-o",
            str(exe),
            str(Path(__file__).with_name("go-vpx.go").resolve()),
        ],
        cwd=src,
        check=True,
    )
    return exe


class Go:
    def __init__(self, process):
        self.p = process
        self.expected = {}

    def request(self, img, data, count, name):
        payload = b"" if count else img[2] if data is None else data
        mode = 2 if name == ALTERNATIVE else int(data is not None)
        header = struct.pack("<5I", img[0], img[1], len(payload), count, mode)
        self.p.stdin.write(header)
        if payload:
            self.p.stdin.write(payload)
        self.p.stdin.flush()
        reply = self.p.stdout.read(16)
        if len(reply) != 16:
            raise RuntimeError("Go codec exited")
        ns, length = struct.unpack("<2Q", reply)
        if count:
            if length != self.expected[mode]:
                raise ValueError("Go changed output length")
            return ns / (1e6 * count)
        self.expected[mode] = length
        result = self.p.stdout.read(length)
        if len(result) != length:
            raise ValueError("Incomplete Go output")
        return result


def compare(r, go, rng):
    img, files = read(r)
    count = max(1, min(9, 8192 // (img[0] * img[1])))
    sizes = {}
    samples = {}
    ref = bench.Codec(bench.stock, 1, 1)
    out = ctypes.create_string_buffer(len(img[2]))
    with quickwebp.Codec(threads=1) as serial, quickwebp.Codec() as auto:
        codecs = dict(zip(KEYS, (go, serial, auto)))

        def run(k, data, iterations):
            if k in (NAME, ALTERNATIVE):
                return go.request(img, data, iterations, k)
            fn, args = (
                (api_encode, (codecs[k], "Fast " + k, img))
                if data is None
                else (api_decode, (codecs[k], k, img, data))
            )
            return api_time(fn, iterations, *args) if iterations else fn(*args)

        # One untimed call per implementation validates a fresh output.
        for kind in ("encode", *ordered([*files, "go", "gowebper"], rng)):
            data = files.get(kind)
            names = (*KEYS, ALTERNATIVE) if kind == "encode" else KEYS
            times = {k: [] for k in names}
            for k in ordered(names, rng):
                result = run(k, data, 0)
                if kind == "encode":
                    decode_ms(ref, img, result, out, 1)
                    if k == NAME:
                        files["go"] = result
                    elif k == ALTERNATIVE:
                        files["gowebper"] = result
                    elif files.setdefault("quick_fast", result) != result:
                        raise ValueError(f"Different Fast output on {r['name']}")
                    elif codecs[k].decode(result) != img:
                        raise ValueError(f"Fast round trip failed on {r['name']}")
                    sizes[k] = len(result)
                else:
                    expected = img[2] if k == NAME else img
                    if result != expected:
                        raise ValueError((k, kind, r["name"], "wrong pixels"))
            for _ in range(ROUNDS):
                for k in ordered(names, rng):
                    times[k].append(run(k, data, count))
            samples[kind] = times
    return dict(
        name=r["name"], w=img[0], h=img[1], count=count, sizes=sizes, samples=samples
    )


def summarize(passes):
    stats = {}
    for kind in passes[0][0]["samples"]:
        entries = {}
        for k in passes[0][0]["samples"][kind]:
            totals = [
                sum(statistics.median(r["samples"][kind][k]) for r in rows)
                for rows in passes
            ]
            entries[k] = statistics.median(totals)
        stats[kind] = entries
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--dataset",
        choices=["dev", "qoi"],
        default="dev",
        help="QOI uses the fixed API sample",
    )
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    exe = build()
    items = records(args.dataset, api=True)
    if args.smoke:
        items = items[:2]
    passes = []
    with subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as p:
        go = Go(p)
        for seed in SEEDS:
            rng = random.Random(seed)
            sample = items.copy()
            rng.shuffle(sample)
            rows = [compare(r, go, rng) for r in sample]
            passes.append(rows)
            print("Checked", len(rows), "images with seed", seed, flush=True)
        p.stdin.close()
        if p.wait():
            raise RuntimeError("Go benchmark failed")
    summary = summarize(passes)
    print(json.dumps(summary, indent=2))
    if args.smoke:
        return
    meta = dict(
        commit=REV,
        gowebper_commit=ALT_REV,
        go=subprocess.check_output(["go", "version"], text=True).strip(),
        library=digest(Path(".cache/tuned.dylib").read_bytes()),
        binary=digest(exe.read_bytes()),
        seeds=SEEDS,
        median_ms=summary,
        passes=passes,
    )
    with gzip.open(artifact(f"{args.dataset}-go.json.gz"), "wt") as f:
        json.dump(meta, f, separators=(",", ":"))


if __name__ == "__main__":
    main()
