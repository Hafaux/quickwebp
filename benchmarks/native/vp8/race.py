"""Check lossless alpha, reconstructed pixels, file size and full-call latency.

Run from the root with PYTHONPATH=benchmarks/native:bindings/python . The three seeds shuffle both
the input order and the interleaved calls within an image. Timing excludes
fixtures, Python, validation, reconstruction metrics and disk access.
"""

import argparse
import ctypes as C
import datetime
import gzip
import json
import platform
import random
import statistics
import subprocess
from collections import defaultdict
from hashlib import sha256
from pathlib import Path

import controls as ctl
import inputs

SEEDS = (132491, 315067, 677560)
SUITES = ("core", "field", "video", "curve", "wpd", "decode")
SOURCE_NAMES = ("google0", "google4", "google6", "quick", "zen", "vpx")
EQUAL = ("Quick", "Quick1", "Google", "Google1", "Head", "Head1", "HeadRawAlpha")


def digest(buf):
    return sha256(buf).hexdigest()


def stamp(args):
    def command(*cmd):
        return subprocess.check_output(cmd, text=True).splitlines()[0]

    libs = [
        Path(".cache/tuned.dylib"),
        Path(".cache/stock.dylib"),
        Path(".cache/timer.dylib"),
        Path("benchmarks/native/challengers/target/release/libchallengers.dylib"),
        ctl.GO,
        *(ctl.ROOT / "build" / f"{k}.dylib" for k in ("head", "google", "other")),
    ]
    # Release source packages can be unpacked without Git metadata.
    commit = subprocess.run(
        ["git", "rev-parse", "HEAD"], text=True, capture_output=True, check=False
    )
    return dict(
        suite=args.suite,
        group=args.group,
        quality=args.quality,
        rounds=args.rounds,
        ms=args.ms,
        limit=args.limit,
        sources=args.sources,
        seed=args.seed,
        utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        machine=command("sysctl", "-n", "machdep.cpu.brand_string"),
        cores=command("sysctl", "-n", "hw.physicalcpu"),
        os=platform.mac_ver()[0],
        clang=command("clang", "--version"),
        rust=command("rustc", "-V"),
        go=command("go", "version"),
        python=platform.python_version(),
        commit=commit.stdout.strip() if not commit.returncode else None,
        hashes={p.name: digest(p.read_bytes()) for p in libs},
    )


def measure(calls, args, rng):
    # Every sample keeps its own loop count. Repeating tiny inputs avoids
    # a Python timer floor. Do not rank methods on their fastest observation.
    names = list(calls)
    rng.shuffle(names)
    samples = {}
    for name in names:
        # Every implementation has just processed this image for validation.
        # A zero target times one call without a separate calibration loop.
        warm = calls[name](1) if args.ms else None
        n = (
            1
            if warm is None
            else max(1, min(1000, round(args.ms / max(warm, 0.00005))))
        )
        samples[name] = dict(n=n, warm_ms=warm, ms=[])
    for _ in range(args.rounds):
        rng.shuffle(names)
        for name in names:
            r = samples[name]
            r["ms"].append(calls[name](r["n"]))
    return samples


def encodings(img, players, args, rng):
    files = {name: ctl.encode(c, img) for name, c in players.items()}
    if files["Quick"] != files["Quick1"]:
        raise ValueError("Worker count changed the output file")
    reference = ctl.decode(ctl.REF, img, files["Google1"])
    alpha = img[2][3::4]
    results = {}
    metrics = {}
    for name, data in files.items():
        # All encoders here produce a bare VP8 chunk or VP8X + ALPH + VP8.
        if not (
            data.startswith(b"RIFF")
            and int.from_bytes(data[4:8], "little") == len(data) - 8
            and data[8:12] == b"WEBP"
        ):
            raise ValueError((name, "not a complete WebP file"))
        chunks = []
        pos = 12
        while pos + 8 <= len(data):
            chunks.append(data[pos : pos + 4])
            n = int.from_bytes(data[pos + 4 : pos + 8], "little")
            pos += 8 + n + (n & 1)
        if pos != len(data) or chunks.count(b"VP8 ") != 1 or b"VP8L" in chunks:
            raise ValueError((name, "expected one lossy WebP image"))
        pix = ctl.decode(ctl.REF, img, data)
        if pix[3::4] != alpha:
            raise ValueError((name, "changed alpha"))
        if name in EQUAL and pix != reference:
            raise ValueError((name, "different reconstruction from libwebp method 0"))
        key = digest(pix)
        if key not in metrics:
            metrics[key] = ctl.quality(img, pix)
        results[name] = dict(
            bytes=len(data), sha=digest(data), rgba=key, **metrics[key]
        )
    calls = {name: ctl.timer(c, img, files[name]) for name, c in players.items()}
    times = measure(calls, args, rng)
    for name in files:
        results[name].update(times[name])
    return results, files


def decodings(img, data, players, args, rng):
    reference = ctl.decode(ctl.REF, img, data)
    w, h = img[:2]
    buf = C.create_string_buffer(4 * w * h)
    calls = {}
    differences = {}
    for name, c in players.items():
        got = ctl.decode(c, img, data)
        if got == reference:
            got = reference
        else:
            if name.startswith(("Quick", "Google", "Head")):
                raise ValueError((name, "different decode from libwebp"))
            differences[name] = dict(
                rgba=digest(got),
                **ctl.quality((w, h, reference), got),
                alpha=got[3::4] != reference[3::4],
            )
        calls[name] = ctl.timer(c, img, data, got, buf)
    return dict(
        bytes=len(data),
        sha=digest(data),
        rgba=digest(reference),
        different=differences,
        times=measure(calls, args, rng),
    )


def sources(img, files, original, args):
    if original is not None:
        yield "original", original
        return
    q = args.quality
    for name in args.sources:
        if name == "google0":
            data = files.get("Google1") or ctl.encode(ctl.google(q), img)
        elif name == "quick":
            data = files.get("Quick") or ctl.encode(
                ctl.Codec(ctl.tuned, 256 + q, 0), img
            )
        elif name == "zen":
            data = files.get("Zen") or ctl.encode(
                ctl.Codec(ctl.challengers, 1024 + q), img
            )
        elif name == "vpx":
            data = ctl.encode(ctl.libvpx(20, 4, -16, 3), img)
        else:
            data = ctl.encode(ctl.google(q, int(name[-1])), img)
        yield name, data


def run(args, out):
    info = stamp(args)
    rng = random.Random(args.seed)
    enc = ctl.encoders(args.suite, args.quality)
    dec = ctl.decoders(args.suite)
    print(json.dumps({"meta": info}), file=out)
    totals = defaultdict(lambda: defaultdict(float))
    done = skipped = pixels = 0
    try:
        for name, img, original in inputs.cases(args.group, args.seed):
            w, h, src = img
            alpha = src is not None and src[3::4].count(255) != w * h
            if alpha and args.suite in ("video", "curve"):
                skipped += 1
                continue
            row = dict(
                name=name,
                w=w,
                h=h,
                alpha=alpha if src is not None else None,
                input=digest(src if src is not None else original),
            )
            files = {}
            try:
                if enc:
                    row["encode"], files = encodings(img, enc, args, rng)
                    for key, v in row["encode"].items():
                        totals["encode"][key] += statistics.median(v["ms"])
                row["decode"] = {}
                if dec:
                    for key, data in sources(img, files, original, args):
                        result = decodings(img, data, dec, args, rng)
                        row["decode"][key] = result
                        for who, t in result["times"].items():
                            totals[key][who] += statistics.median(t["ms"])
            except Exception as exc:
                raise RuntimeError(f"Comparison failed on {name} ({w}x{h})") from exc
            print(json.dumps(row, separators=(",", ":")), file=out)
            done += 1
            pixels += w * h
            if done % 100 == 0:
                out.flush()
                print(done, "inputs", flush=True)
            if args.limit and done >= args.limit:
                break
    finally:
        for c in (*enc.values(), *dec.values()):
            if isinstance(c, ctl.Go):
                c.close()
    if not done:
        raise ValueError("Empty comparison")
    print(json.dumps(dict(count=done, pixels=pixels, skipped=skipped)), file=out)
    print(done, "images", pixels, "pixels", skipped, "non-opaque inputs skipped")
    for action, t in totals.items():
        print(action, "ms", " ".join(f"{k}={v:.3f}" for k, v in t.items()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("suite", choices=SUITES)
    parser.add_argument("out", type=Path, help="A new .jsonl.gz file")
    parser.add_argument("--group", choices=inputs.SETS)
    parser.add_argument("--quality", type=int, default=75)
    parser.add_argument("--sources", choices=SOURCE_NAMES, nargs="+")
    parser.add_argument("--seed", type=int, default=SEEDS[0])
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument(
        "--ms",
        type=float,
        default=0.4,
        help="Calibration target per sample, or 0 for one call",
    )
    parser.add_argument("--limit", type=int)
    args = parser.parse_args()
    args.group = args.group or ("wpd" if args.suite == "wpd" else "development")
    if (args.group == "wpd") != (args.suite == "wpd"):
        parser.error("Choose the wpd suite for the original WPD files")
    if args.sources and args.suite in ("curve", "wpd"):
        parser.error("This suite uses fixed inputs")
    if not args.sources:
        args.sources = {
            "wpd": ["original"],
            "curve": [],
            "video": ["google0", "google4", "vpx", "quick"],
        }.get(args.suite, ["google0", "google4", "quick"])
    if "vpx" in args.sources and args.suite != "video":
        parser.error("Raw VP8 comparisons require the video suite's opaque subset")
    if (
        not 0 <= args.quality <= 100
        or args.rounds < 1
        or args.ms < 0
        or (args.limit is not None and args.limit < 1)
    ):
        parser.error(
            "Expected quality 0–100, nonnegative target ms, positive rounds and sample count"
        )
    dest = args.out
    if not dest.name.endswith(".jsonl.gz") or dest.exists():
        parser.error("Choose a new .jsonl.gz file")
    dest.parent.mkdir(parents=True, exist_ok=True)
    part = dest.with_suffix(".part")
    with gzip.open(part, "wt", compresslevel=2) as f:
        run(args, f)
    part.replace(dest)


if __name__ == "__main__":
    main()
