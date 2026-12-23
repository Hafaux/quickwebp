"""Interleaved latency and correctness tests. Run from the project root."""

import argparse
import ctypes as C
import datetime
import gzip
import json
import os
import platform
import random
import resource
import subprocess
import sys
import time
from hashlib import sha256
from pathlib import Path

import qoi
import quickwebp
from corpus import bench, fixtures, sources
from implementations import codec, decoders, encoders
from native_timer import decode_ms, encode_ms

SEEDS = (132491, 315067, 677560)
ROUNDS = 3
DEST = Path(".work/replay")
KINDS = (*sources, *bench.QUICK_MODES)
RUNTIME = [
    *(
        p
        for tree in ("src/core", "src/vp8", "src/vp8l")
        for p in sorted(Path(tree).rglob("*.[ch]"))
    ),
    Path("include/quickwebp/wll.h"),
    Path("src/sources.txt"),
    Path("platform/windows/quickwebp.def"),
    Path("bindings/python/bridge.c"),
    Path("bindings/python/quickwebp.py"),
    Path("scripts/macos/build-native.sh"),
    Path("scripts/macos/toolchain.sh"),
]
FILES = [
    *RUNTIME,
    Path("benchmarks/native/challengers/Cargo.toml"),
    Path("benchmarks/native/challengers/src/lib.rs"),
    Path("benchmarks/native/challengers/Cargo.lock"),
    *[
        Path("benchmarks/native", k)
        for k in (
            "bench.py",
            "build.sh",
            "compile.sh",
            "prepare-misc.sh",
            "pins/inputs.sha256",
            "pins/misc.sha256",
            "pins/references.sha256",
            "patches/apple.patch",
            "measure.py",
            "analyze.py",
            "corpus.py",
            "qoi.py",
            "timer.c",
            "native_timer.py",
            "implementations.py",
            "imageio.c",
        )
    ],
]
LIBS = [
    Path(".cache", n + ".dylib") for n in ("stock", "tuned", "previous", "timer")
] + [Path("benchmarks/native/challengers/target/release/libchallengers.dylib")]


def digest(data):
    return sha256(data).hexdigest()


def fingerprints(files):
    return {str(p): digest(p.read_bytes()) for p in files}


def freeze():
    DEST.mkdir(exist_ok=True, parents=True)
    lib = bench.stock
    lib.WebPGetEncoderVersion.restype = C.c_int
    lib.WebPGetDecoderVersion.restype = C.c_int

    def version(n):
        return ".".join(str((n >> s) & 255) for s in (16, 8, 0))

    def command(cmd):
        return subprocess.check_output(cmd.split(), text=True).strip()

    meta = dict(
        when=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        cpu=command("sysctl -n machdep.cpu.brand_string"),
        cores=os.cpu_count(),
        memory=int(command("sysctl -n hw.memsize")),
        platform=platform.platform(),
        python=sys.version,
        clang=command("clang --version"),
        rust=command("rustc --version"),
        libwebp=[
            version(lib.WebPGetEncoderVersion()),
            version(lib.WebPGetDecoderVersion()),
        ],
        sources=fingerprints(FILES),
        runtime=digest(json.dumps(fingerprints(RUNTIME), sort_keys=True).encode()),
        binaries=fingerprints(LIBS),
        stream_sources={
            **sources,
            "quick_fast": "QuickWebP Fast",
            "compact": "QuickWebP Compact",
        },
        seeds=SEEDS,
        rounds=ROUNDS,
    )
    path = DEST / "freeze.json"
    if path.exists():
        old = json.loads(path.read_text())
        if any(
            old.get(k) != meta[k]
            for k in ("sources", "runtime", "binaries", "stream_sources")
        ):
            raise ValueError(
                f"{path} already identifies another build. Select another output directory."
            )
        return old
    path.write_text(json.dumps(meta, indent=2) + "\n")
    print("Frozen runtime", meta["runtime"], flush=True)
    return meta


def records(dataset, api=False):
    if dataset == "dev":
        return [
            dict(r, pool=g, name=g + "/" + r["id"], path=base)
            for g, r, base in fixtures()
        ]
    items = qoi.records()
    if api:
        # Fixed in advance. No performance or size metric participates.
        items = [
            r
            for g in sorted({e["pool"] for e in items})
            for r in sorted(
                (e for e in items if e["pool"] == g), key=lambda e: e["rgba"]
            )[:8]
        ]
    return items


def read(r):
    if "path" in r:
        base = r["path"]
        rgba = base.with_suffix(".rgba").read_bytes()
        files = {k: base.with_suffix("." + k).read_bytes() for k in sources}
        assert len(rgba) == 4 * r["w"] * r["h"]
        return (r["w"], r["h"], rgba), files
    img = qoi.read_png(r)
    if digest(img[2]) != r["rgba"]:
        raise ValueError(f"Different source pixels for {r['name']}")
    return img, qoi.source_data(r)


def ordered(collection, rng):
    keys = list(collection)
    rng.shuffle(keys)
    return keys


def api_encode(c, key, img):
    if key.startswith(("Fast ", "Compact ")):
        return c.encode(
            img[2],
            img[0],
            img[1],
            mode="compact" if key.startswith("Compact") else "fast",
        )
    return c.encode(img, True)


def api_decode(c, key, img, data):
    if key.startswith("Quick "):
        return c.decode(data)
    pixels = bytearray(len(img[2]))
    c.decode(img, data, C.byref(C.c_ubyte.from_buffer(pixels)))
    return img[0], img[1], pixels


def api_time(fn, count, *args):
    start = time.perf_counter_ns()
    for _ in range(count):
        fn(*args)
    return (time.perf_counter_ns() - start) / (1e6 * count)


def contexts(encode, api):
    def make(k, spec):
        if api and k.startswith(("Fast ", "Compact ", "Quick ")):
            return quickwebp.Codec(threads=spec[2])
        return codec(k, encode)

    return {k: make(k, s) for k, s in (encoders if encode else decoders).items()}


def verification(dec, img, data, out):
    decode_ms(dec, img, data, out, 1)


def check_encodes(img, files, enc, api, rng):
    ref = codec("libwebp", False)
    own = codec("Quick 1", False)
    out = C.create_string_buffer(len(img[2]))
    sizes = {}
    variants = {}
    for k in ordered(enc, rng):
        c = enc[k]
        data = api_encode(c, k, img) if api else c.encode(img, True)
        src = encoders[k][-1]
        sizes[k] = len(data)
        if src in bench.QUICK_MODES:
            if src not in files:
                files[src] = data
                verification(own, img, data, out)
            elif data != files[src]:
                raise ValueError(f"Different worker output for {k}")
        elif src == "fast":
            if data != files["fast"]:
                raise ValueError(f"{k} differs from the frozen WLL Fast fixture")
        elif data != files.get("z0" if src == "z0mt" else src):
            variants[k] = digest(data)
        verification(ref, img, data, out)
    return sizes, variants


def encode_part(img, files, rng, api, count, rounds):
    enc = contexts(True, api)
    sizes, variants = check_encodes(img, files, enc, api, rng)
    samples = {k: [] for k in enc}
    for _ in range(rounds):
        for k in ordered(enc, rng):
            c = enc[k]
            dt = (
                api_time(api_encode, count, c, k, img)
                if api
                else encode_ms(c, img, sizes[k], count)
            )
            samples[k].append(dt)
    return samples, sizes, variants


def decode_part(img, files, rng, api, count, rounds):
    dec = contexts(False, api)
    out = C.create_string_buffer(len(img[2])) if not api else None
    samples = {}
    errors = {}
    for kind in ordered(KINDS, rng):
        data = files[kind]
        tasks = {}
        for k in ordered(dec, rng):
            try:
                if api:
                    if api_decode(dec[k], k, img, data) != img:
                        raise ValueError("Wrong pixels")
                else:
                    verification(dec[k], img, data, out)
            except ValueError as exc:
                if k.startswith("Quick ") or k == "libwebp":
                    raise ValueError((k, kind, str(exc))) from exc
                errors.setdefault(kind, {})[k] = str(exc)
                continue
            tasks[k] = []
        for _ in range(rounds):
            for k in ordered(tasks, rng):
                if api:
                    dt = api_time(api_decode, count, dec[k], k, img, data)
                else:
                    dt = decode_ms(dec[k], img, data, out, count)
                tasks[k].append(dt)
        samples[kind] = tasks
    return samples, errors


def evaluate(r, seed, api, rounds=ROUNDS):
    rng = random.Random(digest((str(seed) + "/" + r["name"]).encode()))
    img, files = read(r)
    w, h, rgba = img
    count = max(1, min(9, 8192 // (w * h)))
    enc, sizes, variants = encode_part(img, files, rng, api, count, rounds)
    dec, errors = decode_part(img, files, rng, api, count, rounds)
    return dict(
        name=r["name"],
        pool=r["pool"],
        w=w,
        h=h,
        count=count,
        rgba=digest(rgba),
        streams={k: digest(v) for k, v in files.items()},
        sizes=sizes,
        bytes={k: len(v) for k, v in files.items()},
        variants=variants,
        errors=errors,
        times={"encode": enc, **dec},
    )


def check_partial(path, items):
    """Truncate only an incomplete final record, never discard a completed job."""
    done = 0
    if path.exists():
        with path.open("rb+") as f:
            while line := f.readline():
                if not line.endswith(b"\n"):
                    f.truncate(f.tell() - len(line))
                    break
                row = json.loads(line)
                if row["name"] != items[done]["name"]:
                    raise ValueError("Input order differs from checkpoint")
                done += 1
    return done


def benchmark(
    dataset, api, meta, rounds=ROUNDS, pass_indices=range(len(SEEDS)), limit=None
):
    inputs = records(dataset, api)
    if limit:
        inputs = inputs[:limit]
    if dataset == "qoi":
        compact = DEST / "qoi-inputs.json.gz"
        if not compact.exists():
            compact.write_bytes(gzip.compress(qoi.index.read_bytes(), mtime=0))
        elif gzip.decompress(compact.read_bytes()) != qoi.index.read_bytes():
            raise ValueError("QOI manifest changed")
    label = dataset + "-" + ("api" if api else "native")
    for idx in pass_indices:
        start = time.perf_counter()
        seed = SEEDS[idx]
        items = ordered(inputs, random.Random(seed))
        target = DEST / f"{label}-{idx + 1}.jsonl.gz"
        tmp = target.with_suffix(".part")
        if target.exists():
            if len(gzip.decompress(target.read_bytes()).splitlines()) != len(items):
                raise ValueError(target)
            print("Already complete", target, flush=True)
            continue
        done = check_partial(tmp, items)
        print(f"{label} pass {idx + 1} starting at {done} of {len(items)}", flush=True)
        last = start
        with tmp.open("ab") as log:
            for i, r in enumerate(items[done:], done + 1):
                begin = time.perf_counter()
                cpu = time.process_time()
                try:
                    row = evaluate(r, seed, api, rounds)
                except Exception:
                    print("Failure", r["name"], flush=True)
                    raise
                row.update(
                    runtime=meta["runtime"],
                    seed=seed,
                    wall_s=time.perf_counter() - begin,
                    cpu_s=time.process_time() - cpu,
                    load=os.getloadavg()[0],
                    rss=resource.getrusage(resource.RUSAGE_SELF).ru_maxrss,
                )
                log.write(
                    (
                        json.dumps(row, separators=(",", ":"), ensure_ascii=False)
                        + "\n"
                    ).encode()
                )
                log.flush()
                now = time.perf_counter()
                if row["errors"]:
                    print("Competitor error", r["name"], row["errors"], flush=True)
                if i == done + 1 or i == len(items) or now - last >= 50:
                    last = now
                    print(
                        f"{label} {idx + 1}  {i}/{len(items)}  {now - start:.0f}s  peak {row['rss'] / 2**20:.0f} MiB   load {row['load']:.1f}",
                        flush=True,
                    )
        compressed = target.with_suffix(".tmp")
        compressed.write_bytes(
            gzip.compress(tmp.read_bytes(), compresslevel=5, mtime=0)
        )
        compressed.replace(target)
        tmp.unlink()


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Use Python without -O so validation checks remain enabled.")
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("dataset", choices=("dev", "qoi", "freeze"))
    args.add_argument("--api", action="store_true")
    args.add_argument("--dest", type=Path, default=DEST)
    args.add_argument("--passes", type=int, nargs="+", choices=(1, 2, 3))
    args.add_argument(
        "--smoke",
        type=int,
        help="Use a separate output directory for a small development check.",
    )
    a = args.parse_args()
    DEST = a.dest
    if a.smoke:
        if a.dataset != "dev":
            raise ValueError("Use development inputs for smoke testing")
        DEST = Path(".work/smoke") / str(a.smoke)
    meta = freeze()
    if a.dataset != "freeze":
        benchmark(
            a.dataset,
            a.api,
            meta,
            pass_indices=[0]
            if a.smoke
            else [i - 1 for i in a.passes]
            if a.passes
            else range(3),
            limit=a.smoke,
        )
