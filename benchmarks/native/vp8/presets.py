"""Compare both QuickWebP lossy presets and libwebp on the same RGBA inputs."""

import argparse
import gzip
import json
import math
import random
from pathlib import Path
from statistics import median

import controls as ctl
import cpu
import inputs
import race
import resources
from bench import Codec, library, stock, tuned

SOURCES = ("quick", "compact")


def writers(args):
    q, t = args.quality, args.threads
    codecs = {
        "Quick": Codec(tuned, 256 + q, t),
        "Compact": Codec(tuned, 512 + q, t),
        "HeadRawAlpha": ctl.google(q, 0, t, ctl.HEAD, flags=1 << 12),
        "Head": ctl.google(q, 0, t, ctl.HEAD),
        "Head2": ctl.google(q, 2, t, ctl.HEAD),
        "Head4": ctl.google(q, 4, t, ctl.HEAD),
    }
    if args.baseline:
        old = library(str(args.baseline.resolve().with_suffix("")))
        codecs["Baseline"] = Codec(old, 256 + q, t)
        if args.baseline_compact:
            codecs["BaselineCompact"] = Codec(old, 512 + q, t)
    return codecs


def verify(img, codecs, cross):
    files = {k: ctl.encode(c, img) for k, c in codecs.items()}
    for k, c in cross.items():
        if files[k] != ctl.encode(c, img):
            raise ValueError(f"{k} changed bytes across worker counts")
    # Use one independent decoder and the same metric implementation throughout.
    alpha = img[2][3::4]
    metrics = {}
    for k, data in files.items():
        if data[:4] != b"RIFF" or data[8:12] != b"WEBP":
            raise ValueError(f"{k} did not return WebP")
        rgba = ctl.decode(ctl.REF, img, data)
        if rgba[3::4] != alpha:
            raise ValueError(f"{k} changed alpha")
        key = race.digest(rgba)
        if k in ("HeadRawAlpha", "Head", "Baseline"):
            if key != metrics["Quick"]["rgba"]:
                raise ValueError(f"{k} and Quick produced different pixels")
            scores = {m: metrics["Quick"][m] for m in ("ssim", "sse")}
        else:
            scores = ctl.quality(img, rgba)
        metrics[k] = dict(bytes=len(data), sha=race.digest(data), rgba=key, **scores)
    files.update(quick=files["Quick"], compact=files["Compact"])
    return files, metrics


def collect(args, meta):
    timer = cpu.build()
    meta["hashes"]["cost.dylib"] = race.digest(
        Path(".work/cpu/cost.dylib").read_bytes()
    )
    codecs = writers(args)
    cross = {
        k: Codec(tuned, codecs[k].mode, 1 - args.threads) for k in ("Quick", "Compact")
    }
    enc = {k: cpu.Implementation(c) for k, c in codecs.items()}
    readers = {
        "Quick": Codec(tuned, 0, args.threads),
        "WPD": Codec(stock, 2, args.threads),
        "Head": Codec(ctl.HEAD, 0, args.threads),
    }
    if "Baseline" in codecs:
        readers["Baseline"] = Codec(codecs["Baseline"].lib, 0, args.threads)
    dec = {k: cpu.Implementation(c) for k, c in readers.items()}
    rng = random.Random(args.seed)
    for i, (name, img, _) in enumerate(inputs.cases(args.group, args.seed), 1):
        try:
            files, metrics = verify(img, codecs, cross)
            # The native timer checks each decoder's output against libwebp
            # after timing and checks every timed encoder's file length.
            timed = resources.costs(
                timer, img, files, enc, dec, args, rng, ("encode", *args.sources)
            )
        except Exception as exc:
            raise RuntimeError(f"Failed on {name}") from exc
        yield dict(
            name=name,
            w=img[0],
            h=img[1],
            input=race.digest(img[2]),
            streams=metrics,
            measurements=timed,
        )
        if i % 128 == 0:
            print(f"{i} images", flush=True)
        if args.limit == i:
            return


def summarize(rows):
    times = resources.summarize(rows, memory=False)
    pixels = sum(r["w"] * r["h"] for r in rows)
    for k, item in times["encode"].items():
        sse = sum(r["streams"][k]["sse"] for r in rows)
        item["bytes"] = sum(r["streams"][k]["bytes"] for r in rows)
        item["psnr"] = 10 * math.log10(3 * 255**2 * pixels / sse) if sse else None
        item["ssim"] = (
            sum(r["streams"][k]["ssim"] * r["w"] * r["h"] for r in rows) / pixels
        )

    def wall(row, op, key):
        return median(t[0] for t in row["measurements"][op][key]["ms"])

    for op, implementations in times.items():
        for key in ("Quick", "Compact") if op == "encode" else ("Quick",):
            for other in implementations:
                if key != other:
                    implementations[key]["wins_vs_" + other] = sum(
                        wall(row, op, key) < wall(row, op, other) for row in rows
                    )
    return dict(images=len(rows), pixels=pixels, **times)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument(
        "--group", choices=[k for k in inputs.SETS if k != "wpd"], default="development"
    )
    parser.add_argument(
        "--baseline",
        type=Path,
        help="Older QuickWebP benchmark dylib with the same bridge ABI",
    )
    parser.add_argument(
        "--baseline-compact",
        action="store_true",
        help="Also measure the compact preset in a baseline that supports it",
    )
    parser.add_argument(
        "--external-decode",
        action="store_true",
        help="Also open the same libwebp method 0 and method 4 files in every decoder",
    )
    parser.add_argument("--quality", type=int, default=75)
    parser.add_argument(
        "--threads",
        type=int,
        choices=[0, 1],
        default=0,
        help="0 for automatic, 1 for serial",
    )
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--seed", type=int, default=race.SEEDS[0])
    parser.add_argument("--limit", type=int)
    args = parser.parse_args()
    if args.out.exists() or not args.out.name.endswith(".json.gz"):
        parser.error("Choose a new .json.gz file")
    if args.baseline_compact and not args.baseline:
        parser.error("--baseline-compact requires --baseline")
    if args.baseline and args.baseline.suffix != ".dylib":
        parser.error("Expected a .dylib baseline")
    if (
        args.rounds < 1
        or not 0 <= args.quality <= 100
        or (args.limit is not None and args.limit < 1)
    ):
        parser.error(
            "Expected positive rounds, positive limit and quality from 0 to 100"
        )
    args.suite, args.ms, args.sources = "presets", 0, SOURCES
    if args.external_decode:
        args.sources += ("Head", "Head4")
    meta = race.stamp(args)
    meta["threads"] = args.threads
    if args.baseline:
        meta["hashes"]["baseline"] = race.digest(args.baseline.read_bytes())
    rows = list(collect(args, meta))
    summary = summarize(rows)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with gzip.open(args.out, "xt") as f:
        json.dump(dict(meta=meta, raw=rows, summary=summary), f, separators=(",", ":"))
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
