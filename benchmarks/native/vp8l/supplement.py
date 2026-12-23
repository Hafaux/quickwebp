"""Re-run the interleaved comparison on extra inputs or with a newer libwebp."""

import argparse
import ctypes as C
import gzip
import json
import os
import random
import resource
import time
from pathlib import Path

import additional
import analyze
import measure as m
import scenes
from implementations import decoders, encoders

HEAD = "b1609178add37f26742464283179a69cd836620d"
WUFFS = "38daabfd0423f56e4d9f691039760de68c1446a8"
CONTROLS = Path(".cache/decoder-controls.dylib")


def prepare(archive, use_head):
    if use_head:
        tip = m.bench.library("libwebp-head")
        encoders.update(
            {
                "head z0": (tip, 1, 1, "z0"),
                "head z0 MT": (tip, 1, 2, "z0mt"),
                "head z6": (tip, 7, 1, "z6"),
            }
        )
        decoders["head"] = (tip, 1, 1)
        controls = C.CDLL(str(CONTROLS.resolve()))
        for key in ("create", "destroy", "decode_image"):
            src, target = getattr(tip, key), getattr(controls, key)
            target.restype, target.argtypes = src.restype, src.argtypes
        decoders["Wuffs"] = (controls, 0, 1)
        decoders["head MT"] = (controls, 1, 2)
    if archive:
        return additional.records(archive)
    return m.records("dev") + m.records("qoi", api=True)


def evaluate(r, seed, archive):
    rng = random.Random(m.digest((str(seed) + "/" + r["name"]).encode()))
    img, files = additional.read(r, archive) if archive else m.read(r)
    w, h, rgba = img
    # Amortize calls on small icons with the same repetition count for everyone.
    n = max(1, min(16, 32768 // (w * h)))
    enc, sizes, variants = m.encode_part(img, files, rng, False, n, m.ROUNDS)
    dec, errors = m.decode_part(img, files, rng, False, n, m.ROUNDS)
    return dict(
        name=r["name"],
        pool=r["pool"],
        w=w,
        h=h,
        count=n,
        rgba=m.digest(rgba),
        streams={k: m.digest(v) for k, v in files.items()},
        sizes=sizes,
        bytes={k: len(v) for k, v in files.items()},
        variants=variants,
        errors=errors,
        times={"encode": enc, **dec},
    )


def summarize(folder, label, records):
    rows, issues = analyze.load(folder, label)
    expected = {r["name"]: r for r in records}
    if set(expected) != {r["name"] for r in rows}:
        raise ValueError("Incomplete supplement")
    for row in rows:
        meta = expected[row["name"]]
        if "rgba" in meta and row["rgba"] != meta["rgba"]:
            raise ValueError(row["name"])
        if "streams" in meta and any(
            row["streams"][k] != meta["streams"][k] for k in analyze.EXTERNAL
        ):
            raise ValueError(f"Different external stream for {row['name']}")
    result = dict(
        label=label,
        errors=issues,
        **analyze.overview(rows, True),
        encoder_bytes={k: sum(r["sizes"][k] for r in rows) for k in rows[0]["sizes"]},
        by_pool={
            k: analyze.overview([r for r in rows if r["pool"] == k], True)
            for k in sorted({r["pool"] for r in rows})
        },
    )
    (folder / (label + "-report.json")).write_text(json.dumps(result, indent=2) + "\n")
    for group, summary in [("all", result), *result["by_pool"].items()]:
        print(
            group,
            summary["images"],
            *(
                f"1 worker · {summary[src]['fastest']} {summary[src]['speedup'][name]:.3f}x"
                for src, name in [
                    ("encode", "Fast 1"),
                    ("decode_external", "Quick 1"),
                ]
            ),
            flush=True,
        )


def run(args):
    folder = args.dest
    folder.mkdir(exist_ok=True, parents=True)
    if args.scenes:
        label, archive, sources = "scenes", scenes.FOLDER, scenes.SOURCES
    elif args.additional:
        label, archive, sources = "more", additional.FOLDER, additional.ARCHIVES
    else:
        label, archive, sources = "head", None, {}
    entries = prepare(archive, True)
    if args.smoke:
        entries = entries[:2]
        label = "smoke-" + label
    m.DEST = folder
    m.FILES = [
        *m.FILES,
        Path(__file__),
        Path(additional.__file__),
        Path(scenes.__file__),
        Path("benchmarks/native/build-head.sh"),
        Path("benchmarks/native/decoders.c"),
    ]
    m.FILES = [Path(os.path.relpath(f)) for f in m.FILES]
    m.LIBS = [*m.LIBS, Path(".cache/libwebp-head.dylib"), CONTROLS]
    frozen = m.freeze()
    metadata = dict(
        head=HEAD,
        wuffs=WUFFS,
        additional=args.additional,
        scenes=args.scenes,
        archives=sources,
        names_sha256=m.digest(json.dumps([r["name"] for r in entries]).encode()),
    )
    path = folder / (label + "-sources.json")
    text = json.dumps(metadata, indent=2) + "\n"
    if path.exists() and path.read_text() != text:
        raise ValueError("Supplementary inputs changed")
    path.write_text(text)
    if archive:
        (folder / (label + "-inputs.json.gz")).write_bytes(
            gzip.compress((archive / "inputs.json").read_bytes(), mtime=0)
        )
    for k, seed in enumerate(m.SEEDS):
        items = m.ordered(entries, random.Random(seed))
        dest = folder / f"{label}-{k + 1}.jsonl.gz"
        partial = dest.with_suffix(".part")
        if dest.exists():
            continue
        done = m.check_partial(partial, items)
        last = start = time.perf_counter()
        with partial.open("ab") as file:
            for i, r in enumerate(items[done:], done + 1):
                begin = time.perf_counter()
                try:
                    row = evaluate(r, seed, archive)
                except Exception:
                    print("Failure", r["name"], flush=True)
                    raise
                now = time.perf_counter()
                row.update(
                    runtime=frozen["runtime"],
                    seed=seed,
                    wall_s=now - begin,
                    load=os.getloadavg()[0],
                    rss=resource.getrusage(resource.RUSAGE_SELF).ru_maxrss,
                )
                file.write((json.dumps(row, separators=(",", ":")) + "\n").encode())
                file.flush()
                if now - last >= 60 or i == len(items):
                    print(label, k + 1, i, len(items), round(now - start), flush=True)
                    last = now
        temp = dest.with_suffix(".tmp")
        temp.write_bytes(gzip.compress(partial.read_bytes(), compresslevel=5, mtime=0))
        temp.replace(dest)
        partial.unlink()
    summarize(folder, label, entries)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--dest", type=Path, required=True)
    select = p.add_mutually_exclusive_group()
    select.add_argument(
        "--scenes",
        action="store_true",
        help="Use the game and editor documentation images",
    )
    select.add_argument(
        "--additional",
        action="store_true",
        help="Use the unrelated icons and codec testdata set",
    )
    p.add_argument("--smoke", action="store_true")
    options = p.parse_args()
    if not __debug__:
        p.error("Run without -O so assertions are active")
    run(options)
