"""Portable end-to-end QuickWebP benchmark runner (macOS, Linux, Windows)."""

from __future__ import annotations

import argparse
import datetime as dt
import gzip
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

_PACKAGE_PARENT = str(Path(__file__).resolve().parent.parent)
if _PACKAGE_PARENT not in sys.path:
    sys.path.insert(0, _PACKAGE_PARENT)

from portable_bench import RUNNER_VERSION, SCHEMA_VERSION  # noqa: E402
from portable_bench.backends import (  # noqa: E402
    detect_pillow,
    locate_and_import_quickwebp,
)
from portable_bench.corpus import (  # noqa: E402
    Corpus,
    generate_synthetic_corpus,
    load_user_corpus,
    save_corpus_pack,
)
from portable_bench.metrics import numpy_version  # noqa: E402
from portable_bench.report import format_report_summary  # noqa: E402
from portable_bench.sysinfo import collect_build_info, collect_host_info  # noqa: E402

WORKER_SCRIPT = Path(__file__).resolve().parent / "worker.py"


def _parse_int_csv(raw: str, name: str, *, lo: int, hi: int) -> list[int]:
    vals: list[int] = []
    for part in raw.split(","):
        part = part.strip()
        if not part:
            continue
        v = int(part)
        if not lo <= v <= hi:
            raise ValueError(f"{name} value {v} out of range [{lo}, {hi}]")
        if v not in vals:
            vals.append(v)
    if not vals:
        raise ValueError(f"{name} must specify at least one integer")
    return vals


def _default_callers(profile: str) -> list[int]:
    cpus = max(1, os.cpu_count() or 1)
    if profile == "smoke":
        candidates = [1, min(4, cpus)]
    elif profile == "standard":
        candidates = [1, 2, min(4, cpus), min(8, cpus)]
    else:
        candidates = [1, 2, 4, 8, cpus]
    out: list[int] = []
    for c in candidates:
        if 1 <= c <= cpus and c not in out:
            out.append(c)
    return out or [1]


def _default_rounds(profile: str) -> int:
    if profile == "smoke":
        return 3
    if profile == "standard":
        return 5
    return 7


def _run_worker(cmd_args: list[str], *, quickwebp_dir: Path | None) -> dict[str, Any]:
    cmd = [sys.executable, str(WORKER_SCRIPT), *cmd_args]
    if quickwebp_dir is not None:
        cmd.extend(["--quickwebp-dir", str(quickwebp_dir)])
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Worker failed (exit {proc.returncode}): {' '.join(cmd_args)}\n"
            f"STDERR:\n{proc.stderr.strip()}\nSTDOUT:\n{proc.stdout.strip()}"
        )
    lines = [line for line in proc.stdout.splitlines() if line.strip()]
    if not lines:
        raise RuntimeError(f"Worker produced empty output for: {' '.join(cmd_args)}")
    return json.loads(lines[-1])


def run_benchmark(args: argparse.Namespace) -> dict[str, Any]:
    for arg in ("rounds", "max_images", "fixed_jobs"):
        value = getattr(args, arg)
        if value is not None and value < 1:
            raise ValueError(f"--{arg.replace('_', '-')} must be positive")
    quickwebp_mod = locate_and_import_quickwebp(args.quickwebp_dir)
    # Pin all children to the exact module whose binary the report identifies.
    args.quickwebp_dir = Path(quickwebp_mod.__file__).resolve().parent
    pillow_info = detect_pillow()
    use_pillow = bool(pillow_info["webp_supported"]) and not args.no_pillow
    skipped: list[dict[str, str]] = []

    if args.no_pillow:
        skipped.append(
            {"item": "pillow_reference", "reason": "disabled via --no-pillow"}
        )
    elif not pillow_info["webp_supported"]:
        skipped.append(
            {
                "item": "pillow_reference",
                "reason": pillow_info.get("unavailable_reason")
                or "Pillow WebP unavailable",
            }
        )

    # Prepare corpus (synthetic vs local user corpus).
    if args.corpus:
        corpus: Corpus = load_user_corpus(
            args.corpus,
            quickwebp_mod=quickwebp_mod,
            pillow_available=bool(pillow_info["available"]),
            max_images=args.max_images,
        )
    else:
        corpus = generate_synthetic_corpus(profile=args.profile)

    for sk in corpus.skipped_files:
        skipped.append({"item": f"corpus:{sk['name']}", "reason": sk["reason"]})

    host_info = collect_host_info()
    build_info = collect_build_info(quickwebp_mod, pillow_info, numpy_version())

    if host_info["measurement_capabilities"]["rss_metric"] is None:
        skipped.append(
            {
                "item": "peak_rss",
                "reason": host_info["measurement_capabilities"][
                    "rss_unavailable_reason"
                ]
                or "unsupported on this platform",
            }
        )
    if host_info["measurement_capabilities"]["cpu_metric"] is None:
        skipped.append(
            {
                "item": "process_cpu_time",
                "reason": host_info["measurement_capabilities"][
                    "cpu_unavailable_reason"
                ]
                or "unsupported on this platform",
            }
        )

    qualities = _parse_int_csv(args.qualities, "qualities", lo=0, hi=100)
    callers_list = (
        _parse_int_csv(args.callers, "callers", lo=1, hi=256)
        if args.callers
        else _default_callers(args.profile)
    )
    rounds = args.rounds if args.rounds is not None else _default_rounds(args.profile)
    fixed_jobs = (
        args.fixed_jobs
        if args.fixed_jobs is not None
        else max(
            len(corpus.images) * (4 if args.profile == "smoke" else 8),
            max(callers_list) * 2,
        )
    )

    if use_pillow:
        skipped.append(
            {
                "item": "pillow_decode_into",
                "reason": "Pillow public API does not expose a caller-buffer decode_into(bytearray)",
            }
        )
        skipped.append(
            {
                "item": "pillow_worker_threads",
                "reason": "Pillow WebP save/open does not expose libwebp worker-thread selection",
            }
        )

    scratch_root: Path | None = None
    temp_ctx = None
    if args.scratch_dir is not None:
        args.scratch_dir.mkdir(parents=True, exist_ok=True)
        temp_ctx = tempfile.TemporaryDirectory(
            prefix="pbench-", dir=str(args.scratch_dir)
        )
    else:
        temp_ctx = tempfile.TemporaryDirectory(prefix="pbench-")

    encode_results: list[dict[str, Any]] = []
    decode_results: list[dict[str, Any]] = []
    concurrency_results: list[dict[str, Any]] = []
    stream_packs: dict[str, Path] = {}

    try:
        scratch_root = Path(temp_ctx.name)
        corpus_pack = save_corpus_pack(corpus, scratch_root / "corpus")
        streams_dir = scratch_root / "streams"
        references = {}

        # 1. Single-caller encode suite (fresh subprocess per configuration).
        encode_jobs: list[dict[str, Any]] = []
        if not args.lossy_only:
            for mode in ("fast", "compact"):
                for thr in (1, 0):
                    thr_tag = "t1" if thr == 1 else "auto"
                    save_key = f"qw-{mode}" if thr == 0 else None
                    encode_jobs.append(
                        dict(
                            label=f"quickwebp/{mode}/{thr_tag}",
                            backend="quickwebp",
                            mode=mode,
                            quality=None,
                            threads=thr,
                            save_key=save_key,
                        )
                    )
            if use_pillow:
                for pmode in ("lossless-m0", "lossless-m4"):
                    save_key = f"pillow-{pmode}" if pmode == "lossless-m4" else None
                    encode_jobs.append(
                        dict(
                            label=f"pillow/{pmode}",
                            backend="pillow",
                            mode=pmode,
                            quality=None,
                            threads=1,
                            save_key=save_key,
                        )
                    )

        if not args.lossless_only:
            primary_q = 75 if 75 in qualities else qualities[0]
            for q in qualities:
                for mode in ("lossy", "lossy-compact"):
                    for thr in (1, 0):
                        thr_tag = "t1" if thr == 1 else "auto"
                        save_key = (
                            f"qw-{mode}-q{q}" if (thr == 0 and q == primary_q) else None
                        )
                        encode_jobs.append(
                            dict(
                                label=f"quickwebp/{mode}/q{q}/{thr_tag}",
                                backend="quickwebp",
                                mode=mode,
                                quality=q,
                                threads=thr,
                                save_key=save_key,
                            )
                        )
                if use_pillow:
                    for pmode in ("lossy-m0", "lossy-m4"):
                        save_key = (
                            f"pillow-{pmode}-q{q}"
                            if (pmode == "lossy-m4" and q == primary_q)
                            else None
                        )
                        encode_jobs.append(
                            dict(
                                label=f"pillow/{pmode}/q{q}",
                                backend="pillow",
                                mode=pmode,
                                quality=q,
                                threads=1,
                                save_key=save_key,
                            )
                        )

        for idx, job in enumerate(encode_jobs):
            if not args.quiet:
                print(
                    f"[encode {idx + 1}/{len(encode_jobs)}] {job['label']}",
                    file=sys.stderr,
                    flush=True,
                )
            w_args = [
                "--task",
                "encode",
                "--label",
                job["label"],
                "--backend",
                job["backend"],
                "--corpus-pack",
                str(corpus_pack),
                "--mode",
                job["mode"],
                "--threads",
                str(job["threads"]),
                "--rounds",
                str(rounds),
                "--seed",
                str(args.seed),
                "--quality-metrics",
                args.quality_metrics,
            ]
            if not use_pillow:
                w_args.append("--no-pillow")
            if job["quality"] is not None:
                w_args.extend(["--quality", str(job["quality"])])
            if job["save_key"]:
                sp = streams_dir / f"{job['save_key']}.json"
                w_args.extend(["--save-streams", str(sp)])
                stream_packs[job["save_key"]] = sp
            res = _run_worker(w_args, quickwebp_dir=args.quickwebp_dir)
            encode_results.append(res)
            if job["threads"] == 1 and not args.skip_concurrency:
                key = (job["backend"], job["mode"], job["quality"])
                path = scratch_root / f"reference-{idx}.json"
                path.write_text(
                    json.dumps([item["sha256"] for item in res["per_image_bytes"]]),
                    encoding="utf-8",
                )
                references[key] = path

        # 2. Single-caller decode suite on produced streams.
        if not args.skip_decode:
            decode_sources = [
                k
                for k in (
                    "qw-fast",
                    "qw-compact",
                    f"qw-lossy-q{75 if 75 in qualities else qualities[0]}",
                    f"qw-lossy-compact-q{75 if 75 in qualities else qualities[0]}",
                    "pillow-lossless-m4",
                    f"pillow-lossy-m4-q{75 if 75 in qualities else qualities[0]}",
                )
                if k in stream_packs
            ]
            # Keep smoke compact while still covering lossless, lossy, and external Pillow streams.
            if args.profile == "smoke":
                q_sel = 75 if 75 in qualities else qualities[0]
                preferred = [
                    "qw-fast",
                    f"qw-lossy-q{q_sel}",
                    "pillow-lossless-m4",
                    f"pillow-lossy-m4-q{q_sel}",
                ]
                decode_sources = [k for k in preferred if k in stream_packs]

            decode_jobs: list[dict[str, Any]] = []
            for src_key in decode_sources:
                for thr in (1, 0):
                    thr_tag = "t1" if thr == 1 else "auto"
                    decode_jobs.append(
                        dict(
                            label=f"quickwebp/decode/{src_key}/{thr_tag}",
                            backend="quickwebp",
                            decode_api="decode",
                            threads=thr,
                            src_key=src_key,
                        )
                    )
                # Also benchmark QuickWebP reusable-buffer decode_into (auto in smoke; 1+auto in standard/full).
                di_threads = (0,) if args.profile == "smoke" else (1, 0)
                for thr in di_threads:
                    thr_tag = "t1" if thr == 1 else "auto"
                    decode_jobs.append(
                        dict(
                            label=f"quickwebp/decode_into/{src_key}/{thr_tag}",
                            backend="quickwebp",
                            decode_api="decode_into",
                            threads=thr,
                            src_key=src_key,
                        )
                    )
                if use_pillow:
                    decode_jobs.append(
                        dict(
                            label=f"pillow/decode/{src_key}",
                            backend="pillow",
                            decode_api="decode",
                            threads=1,
                            src_key=src_key,
                        )
                    )

            for idx, job in enumerate(decode_jobs):
                if not args.quiet:
                    print(
                        f"[decode {idx + 1}/{len(decode_jobs)}] {job['label']}",
                        file=sys.stderr,
                        flush=True,
                    )
                w_args = [
                    "--task",
                    "decode",
                    "--label",
                    job["label"],
                    "--backend",
                    job["backend"],
                    "--corpus-pack",
                    str(corpus_pack),
                    "--streams-pack",
                    str(stream_packs[job["src_key"]]),
                    "--decode-api",
                    job["decode_api"],
                    "--threads",
                    str(job["threads"]),
                    "--rounds",
                    str(rounds),
                    "--seed",
                    str(args.seed + 1000),
                ]
                res = _run_worker(w_args, quickwebp_dir=args.quickwebp_dir)
                decode_results.append(res)
        else:
            skipped.append(
                {"item": "decode_suite", "reason": "disabled via --skip-decode"}
            )

        # 3. Fixed-work concurrency suite (1 reusable Codec per calling thread).
        if not args.skip_concurrency:
            q_sel = 75 if 75 in qualities else qualities[0]
            conc_jobs: list[dict[str, Any]] = []
            for callers in callers_list:
                if not args.lossy_only:
                    for thr in (1, 0):
                        thr_tag = "t1" if thr == 1 else "auto"
                        conc_jobs.append(
                            dict(
                                label=f"quickwebp/enc-fast/c{callers}/{thr_tag}",
                                op="encode",
                                backend="quickwebp",
                                mode="fast",
                                quality=None,
                                threads=thr,
                                callers=callers,
                                src_key=None,
                            )
                        )
                    if use_pillow:
                        conc_jobs.append(
                            dict(
                                label=f"pillow/enc-lossless-m0/c{callers}",
                                op="encode",
                                backend="pillow",
                                mode="lossless-m0",
                                quality=None,
                                threads=1,
                                callers=callers,
                                src_key=None,
                            )
                        )

                if not args.lossless_only:
                    for thr in (1, 0):
                        thr_tag = "t1" if thr == 1 else "auto"
                        conc_jobs.append(
                            dict(
                                label=f"quickwebp/enc-lossy-q{q_sel}/c{callers}/{thr_tag}",
                                op="encode",
                                backend="quickwebp",
                                mode="lossy",
                                quality=q_sel,
                                threads=thr,
                                callers=callers,
                                src_key=None,
                            )
                        )
                    if use_pillow:
                        conc_jobs.append(
                            dict(
                                label=f"pillow/enc-lossy-m0-q{q_sel}/c{callers}",
                                op="encode",
                                backend="pillow",
                                mode="lossy-m0",
                                quality=q_sel,
                                threads=1,
                                callers=callers,
                                src_key=None,
                            )
                        )

                dec_src_key = (
                    f"qw-lossy-q{q_sel}"
                    if f"qw-lossy-q{q_sel}" in stream_packs
                    else ("qw-fast" if "qw-fast" in stream_packs else None)
                )
                if dec_src_key is not None:
                    for thr in (1, 0):
                        thr_tag = "t1" if thr == 1 else "auto"
                        conc_jobs.append(
                            dict(
                                label=f"quickwebp/dec-{dec_src_key}/c{callers}/{thr_tag}",
                                op="decode",
                                backend="quickwebp",
                                mode="fast",
                                quality=None,
                                threads=thr,
                                callers=callers,
                                src_key=dec_src_key,
                            )
                        )
                    if use_pillow:
                        conc_jobs.append(
                            dict(
                                label=f"pillow/dec-{dec_src_key}/c{callers}",
                                op="decode",
                                backend="pillow",
                                mode="fast",
                                quality=None,
                                threads=1,
                                callers=callers,
                                src_key=dec_src_key,
                            )
                        )

            for idx, job in enumerate(conc_jobs):
                if not args.quiet:
                    print(
                        f"[concurrency {idx + 1}/{len(conc_jobs)}] {job['label']}",
                        file=sys.stderr,
                        flush=True,
                    )
                w_args = [
                    "--task",
                    "concurrency",
                    "--label",
                    job["label"],
                    "--op",
                    job["op"],
                    "--backend",
                    job["backend"],
                    "--corpus-pack",
                    str(corpus_pack),
                    "--mode",
                    job["mode"],
                    "--threads",
                    str(job["threads"]),
                    "--callers",
                    str(job["callers"]),
                    "--fixed-jobs",
                    str(fixed_jobs),
                    "--rounds",
                    str(rounds),
                    "--seed",
                    str(args.seed + 2000),
                ]
                if job["quality"] is not None:
                    w_args.extend(["--quality", str(job["quality"])])
                if job["src_key"] is not None:
                    w_args.extend(["--streams-pack", str(stream_packs[job["src_key"]])])
                else:
                    key = (job["backend"], job["mode"], job["quality"])
                    w_args.extend(["--expected-hashes", str(references[key])])
                res = _run_worker(w_args, quickwebp_dir=args.quickwebp_dir)
                concurrency_results.append(res)
        else:
            skipped.append(
                {
                    "item": "concurrency_suite",
                    "reason": "disabled via --skip-concurrency",
                }
            )
    finally:
        temp_ctx.cleanup()

    # Cross-check QuickWebP determinism between threads=1 and threads=0.
    by_mode_q: dict[tuple[str, int | None], dict[int, str]] = {}
    for r in encode_results:
        if r["backend"] == "quickwebp" and isinstance(r["threads"], int):
            by_mode_q.setdefault((r["mode"], r["quality"]), {})[r["threads"]] = r[
                "streams_sha256"
            ]
    determinism_checks: list[dict[str, Any]] = []
    for (mode, quality), hashes in sorted(
        by_mode_q.items(), key=lambda kv: (kv[0][0], kv[0][1] or -1)
    ):
        if 1 in hashes and 0 in hashes:
            determinism_checks.append(
                {
                    "mode": mode,
                    "quality": quality,
                    "identical": hashes[1] == hashes[0],
                    "threads_1_sha256": hashes[1],
                    "threads_0_sha256": hashes[0],
                }
            )
    threads_identical = (
        all(c["identical"] for c in determinism_checks) if determinism_checks else None
    )

    all_rows = encode_results + decode_results + concurrency_results
    all_passed = all(r["validation"]["passed"] for r in all_rows) and (
        threads_identical is not False
    )

    # Record quality metric skips if any lossy row skipped quality.
    for r in encode_results:
        qm = r["quality_metrics"]
        if not r["is_lossless"] and not qm.get("computed") and qm.get("skipped_reason"):
            entry = {"item": "lossy_quality_metrics", "reason": qm["skipped_reason"]}
            if entry not in skipped:
                skipped.append(entry)

    report = {
        "schema_version": SCHEMA_VERSION,
        "runner_version": RUNNER_VERSION,
        "timestamp_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "config": {
            "profile": args.profile,
            "rounds": rounds,
            "seed": args.seed,
            "qualities": qualities,
            "callers": callers_list,
            "fixed_jobs": fixed_jobs,
            "quality_metrics_mode": args.quality_metrics,
            "include_pillow": use_pillow,
            "lossless_only": args.lossless_only,
            "lossy_only": args.lossy_only,
            "skip_decode": args.skip_decode,
            "skip_concurrency": args.skip_concurrency,
        },
        "notes": [
            "All timings measure real end-to-end in-memory Python API calls including output bytes/bytearray.",
            "Each configuration runs in a fresh Python subprocess so peak RSS reflects that configuration alone.",
            "Process CPU time sums user and kernel time across threads. Energy is unmeasured.",
            "Pillow reference timings include Pillow's Image.frombytes/BytesIO/save and Image.open/convert('RGBA').tobytes overhead.",
            "Compare PSNR, SSIM and bytes together. Equal quality settings can look different.",
        ],
        "host": host_info,
        "build": build_info,
        "corpus": corpus.metadata(),
        "validation_summary": {
            "all_passed": all_passed,
            "threads_1_vs_auto_identical": threads_identical,
            "determinism_checks": determinism_checks,
            "failed_configs": [
                {"label": r["label"], "errors": r["validation"]["errors"]}
                for r in all_rows
                if not r["validation"]["passed"]
            ],
        },
        "results": {
            "encode": encode_results,
            "decode": decode_results,
            "concurrency": concurrency_results,
        },
        "skipped": skipped,
    }
    return report


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Portable end-to-end benchmark runner for QuickWebP's public Python API."
    )
    parser.add_argument(
        "--profile",
        choices=("smoke", "standard", "full"),
        default="smoke",
        help="Preset size/rounds/caller sweep (default: smoke, quick & fair).",
    )
    parser.add_argument(
        "--corpus",
        type=Path,
        nargs="+",
        default=None,
        help="One or more local image files or directories (.webp always; PNG/JPEG/etc. with Pillow).",
    )
    parser.add_argument(
        "--max-images",
        type=int,
        default=None,
        help="Optional cap on number of images loaded from --corpus.",
    )
    parser.add_argument(
        "--qualities",
        default="50,75,90",
        help="Comma-separated lossy quality settings 0..100 (default: 50,75,90).",
    )
    parser.add_argument(
        "--callers",
        default=None,
        help="Comma-separated concurrent caller thread counts (default depends on profile & CPU count).",
    )
    parser.add_argument(
        "--fixed-jobs",
        type=int,
        default=None,
        help="Fixed job count executed across all concurrency caller counts.",
    )
    parser.add_argument(
        "--rounds",
        type=int,
        default=None,
        help="Timed rounds per configuration after 1 warmup round.",
    )
    parser.add_argument(
        "--seed", type=int, default=42, help="Deterministic shuffle seed."
    )
    parser.add_argument(
        "--quality-metrics",
        choices=("auto", "full", "off"),
        default="auto",
        help="Lossy PSNR/SSIM computation mode (default: auto).",
    )
    parser.add_argument(
        "--no-pillow",
        action="store_true",
        help="Skip optional Pillow libwebp reference benchmarks even if Pillow is installed.",
    )
    scope = parser.add_mutually_exclusive_group()
    scope.add_argument(
        "--lossless-only", action="store_true", help="Benchmark lossless modes only."
    )
    scope.add_argument(
        "--lossy-only", action="store_true", help="Benchmark lossy modes only."
    )
    parser.add_argument(
        "--skip-decode", action="store_true", help="Skip single-caller decode suite."
    )
    parser.add_argument(
        "--skip-concurrency",
        action="store_true",
        help="Skip multi-caller concurrency suite.",
    )
    parser.add_argument(
        "--output",
        "-o",
        type=Path,
        default=None,
        help="Write JSON, or compressed JSON for a .gz filename.",
    )
    parser.add_argument(
        "--scratch-dir",
        type=Path,
        default=None,
        help="Optional directory for temporary packed corpus/streams (defaults to system TMPDIR).",
    )
    parser.add_argument(
        "--quickwebp-dir",
        type=Path,
        default=None,
        help="Optional directory containing quickwebp.py and its native library.",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress per-config progress lines on stderr.",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        report = run_benchmark(args)
    except (ValueError, ImportError) as exc:
        parser.error(str(exc))

    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        raw = (json.dumps(report, indent=2, allow_nan=False) + "\n").encode()
        if args.output.suffix == ".gz":
            raw = gzip.compress(raw, mtime=0)
        args.output.write_bytes(raw)
        if not args.quiet:
            print(f"Wrote JSON report: {args.output}", file=sys.stderr)

    print(format_report_summary(report))
    return 0 if report["validation_summary"]["all_passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
