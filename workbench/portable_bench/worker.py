"""Isolated fresh-subprocess benchmark worker for clean peak RSS and CPU metrics."""

from __future__ import annotations

import argparse
import hashlib
import json
import random
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Any

_PACKAGE_PARENT = str(Path(__file__).resolve().parent.parent)
if _PACKAGE_PARENT not in sys.path:
    sys.path.insert(0, _PACKAGE_PARENT)

from portable_bench.backends import (  # noqa: E402
    PillowAdapter,
    QuickWebPAdapter,
    detect_pillow,
    locate_and_import_quickwebp,
)
from portable_bench.corpus import ImageItem, load_corpus_pack  # noqa: E402
from portable_bench.metrics import (  # noqa: E402
    compute_corpus_quality,
    compute_throughput,
    summarize_samples_ms,
    validate_alpha_exact,
    validate_lossless_pixels,
    validate_webp_container,
)
from portable_bench.sysinfo import peak_rss_bytes, process_cpu_ns  # noqa: E402


def _make_adapter(backend: str, quickwebp_mod: Any, threads: int | None) -> Any:
    if backend == "quickwebp":
        return QuickWebPAdapter(
            quickwebp_mod, threads=0 if threads is None else threads
        )
    if backend == "pillow":
        return PillowAdapter()
    raise ValueError(f"Unknown backend: {backend!r}")


def _is_lossless_mode(backend: str, mode: str) -> bool:
    if backend == "quickwebp":
        return mode in ("fast", "compact")
    if backend == "pillow":
        return mode.startswith("lossless")
    raise ValueError(f"Unknown backend/mode: {backend}/{mode}")


def _rss_block(
    base_rss: int | None,
    peak_rss: int | None,
    rss_kind: str | None,
    rss_err: str | None,
) -> dict[str, Any]:
    delta = None
    if base_rss is not None and peak_rss is not None:
        delta = max(0, peak_rss - base_rss)
    return {
        "baseline_rss_bytes": base_rss,
        "peak_rss_bytes": peak_rss,
        "delta_rss_bytes": delta,
        "rss_metric": rss_kind,
        "rss_skipped_reason": rss_err,
    }


def _save_stream_pack(
    stream_path: Path,
    images: list[ImageItem],
    blobs: list[bytes],
    decoded_hashes: list[str],
    source_label: str,
    is_lossless: bool,
) -> None:
    stream_path.parent.mkdir(parents=True, exist_ok=True)
    blob_bin = stream_path.with_suffix(".bin")
    entries: list[dict[str, Any]] = []
    offset = 0
    with blob_bin.open("wb") as fh:
        for img, blob, decoded in zip(images, blobs, decoded_hashes, strict=True):
            fh.write(blob)
            entries.append(
                {
                    "name": img.name,
                    "offset": offset,
                    "length": len(blob),
                    "sha256": hashlib.sha256(blob).hexdigest(),
                    "rgba_sha256": decoded,
                }
            )
            offset += len(blob)
    manifest = {
        "source_label": source_label,
        "is_lossless": is_lossless,
        "blob_file": blob_bin.name,
        "streams": entries,
    }
    stream_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def _streams_digest(streams: list[bytes]) -> str:
    hashes = (hashlib.sha256(s).hexdigest() for s in streams)
    return hashlib.sha256("\n".join(hashes).encode()).hexdigest()


def _load_stream_pack(stream_path: Path) -> tuple[str, bool, list[bytes], list[str]]:
    manifest = json.loads(stream_path.read_text(encoding="utf-8"))
    streams = []
    hashes = []
    with (stream_path.parent / manifest["blob_file"]).open("rb") as fh:
        for entry in manifest["streams"]:
            fh.seek(entry["offset"])
            data = fh.read(entry["length"])
            if hashlib.sha256(data).hexdigest() != entry["sha256"]:
                raise ValueError(f"Corrupt stream fixture: {entry['name']}")
            streams.append(data)
            hashes.append(entry["rgba_sha256"])
    return manifest["source_label"], bool(manifest["is_lossless"]), streams, hashes


def _run_encode(args: argparse.Namespace, quickwebp_mod: Any) -> dict[str, Any]:
    images = load_corpus_pack(args.corpus_pack)
    total_pixels = sum(img.pixels for img in images)
    total_raw_bytes = sum(img.raw_bytes for img in images)
    is_lossless = _is_lossless_mode(args.backend, args.mode)

    base_rss, rss_kind, rss_err = peak_rss_bytes()

    encoded_sizes = []
    round_wall_ms: list[float] = []
    round_cpu_ms: list[float] = []
    per_image_call_ms: list[float] = []
    cpu_metric: str | None = None
    cpu_err: str | None = None

    with (
        tempfile.TemporaryFile(dir=args.corpus_pack.parent) as spool,
        _make_adapter(args.backend, quickwebp_mod, args.threads) as adapter,
    ):
        # Keep the warmup streams on disk until after the memory reading.
        for img in images:
            blob = adapter.encode(
                img.rgba, img.width, img.height, mode=args.mode, quality=args.quality
            )
            encoded_sizes.append(len(blob))
            spool.write(blob)
            del blob
        spool.flush()

        rng = random.Random(args.seed)
        indices = list(range(len(images)))
        for _ in range(args.rounds):
            rng.shuffle(indices)
            c0, cpu_metric, cpu_err = process_cpu_ns()
            t_round_0 = time.perf_counter_ns()
            for idx in indices:
                img = images[idx]
                t0 = time.perf_counter_ns()
                out = adapter.encode(
                    img.rgba,
                    img.width,
                    img.height,
                    mode=args.mode,
                    quality=args.quality,
                )
                t1 = time.perf_counter_ns()
                if len(out) != encoded_sizes[idx]:
                    raise ValueError(
                        f"Non-deterministic encoded byte length for {img.name}: "
                        f"{len(out)} != {encoded_sizes[idx]}"
                    )
                call_ms = (t1 - t0) / 1e6
                per_image_call_ms.append(call_ms)
                del out
            t_round_1 = time.perf_counter_ns()
            c1, _, _ = process_cpu_ns()
            round_wall_ms.append((t_round_1 - t_round_0) / 1e6)
            if c0 is not None and c1 is not None:
                round_cpu_ms.append(max(0.0, (c1 - c0) / 1e6))

        end_rss, end_rss_kind, end_rss_err = peak_rss_bytes()
        spool.seek(0)
        encoded_blobs = [spool.read(size) for size in encoded_sizes]

    rss_kind = end_rss_kind or rss_kind
    rss_err = end_rss_err or rss_err
    cross_pillow = None
    if not args.no_pillow and detect_pillow()["webp_supported"]:
        cross_pillow = PillowAdapter()
    decoded_hashes: list[str] = []
    container_ok = True
    lossless_exact_all = True
    transparent_rgb_all = True
    alpha_exact_all = True
    cross_decode_checked = False
    cross_decode_ok: bool | None = None
    validation_errors: list[str] = []
    quality_pairs: list[tuple[bytes, bytes, int, int]] = []
    stream_hashes: list[str] = []
    per_image_bytes: list[dict[str, Any]] = []

    with QuickWebPAdapter(quickwebp_mod, threads=1) as verifier:
        for img, blob in zip(images, encoded_blobs):
            if not validate_webp_container(blob):
                container_ok = False
                validation_errors.append(f"{img.name}: invalid RIFF/WEBP container")
            stream_hashes.append(hashlib.sha256(blob).hexdigest())
            per_image_bytes.append(
                {
                    "name": img.name,
                    "encoded_bytes": len(blob),
                    "sha256": stream_hashes[-1],
                    "bpp": round((len(blob) * 8.0) / img.pixels, 4),
                }
            )
            dw, dh, decoded = verifier.decode(blob)
            decoded_hashes.append(hashlib.sha256(decoded).hexdigest())
            if (dw, dh) != (img.width, img.height):
                lossless_exact_all = False
                alpha_exact_all = False
                validation_errors.append(
                    f"{img.name}: decoded dims {dw}x{dh} != {img.width}x{img.height}"
                )
                continue
            decoded_bytes = bytes(decoded)
            if is_lossless:
                chk = validate_lossless_pixels(img.rgba, decoded_bytes)
                if not chk["exact_rgba"]:
                    lossless_exact_all = False
                    validation_errors.append(
                        f"{img.name}: lossless mismatch ({chk['detail']})"
                    )
                if not chk["exact_alpha"]:
                    alpha_exact_all = False
                if not chk["transparent_rgb_preserved"]:
                    transparent_rgb_all = False
            else:
                ok_a, err_a = validate_alpha_exact(img.rgba, decoded_bytes)
                if not ok_a:
                    alpha_exact_all = False
                    validation_errors.append(f"{img.name}: alpha mismatch ({err_a})")
                quality_pairs.append((img.rgba, decoded_bytes, img.width, img.height))

            if cross_pillow is not None:
                cross_decode_checked = True
                if cross_decode_ok is None:
                    cross_decode_ok = True
                pw, ph, pdec = cross_pillow.decode(blob)
                if (pw, ph) != (img.width, img.height):
                    cross_decode_ok = False
                    validation_errors.append(
                        f"{img.name}: Pillow cross-decode dim mismatch"
                    )
                elif pdec != decoded_bytes:
                    cross_decode_ok = False
                    validation_errors.append(
                        f"{img.name}: Pillow cross-decode RGBA mismatch"
                    )

    if args.save_streams:
        _save_stream_pack(
            args.save_streams,
            images,
            encoded_blobs,
            decoded_hashes,
            args.label,
            is_lossless,
        )

    if is_lossless:
        quality_summary: dict[str, Any] = {
            "computed": False,
            "method": None,
            "rgb_psnr_db": None,
            "rgb_exact_match": lossless_exact_all,
            "luma_ssim": 1.0 if lossless_exact_all else None,
            "skipped_reason": "lossless mode verified for exact RGBA equality",
        }
    else:
        quality_summary = compute_corpus_quality(
            quality_pairs, mode=args.quality_metrics
        )

    round_stats = summarize_samples_ms(round_wall_ms)
    call_stats = summarize_samples_ms(per_image_call_ms)
    cpu_stats = summarize_samples_ms(round_cpu_ms) if round_cpu_ms else None
    cpu_per_wall = (
        round(cpu_stats["p50_ms"] / round_stats["p50_ms"], 3)
        if cpu_stats is not None and round_stats["p50_ms"] > 0.0
        else None
    )

    total_encoded_bytes = sum(len(b) for b in encoded_blobs)
    throughput = compute_throughput(
        total_pixels, total_raw_bytes, len(images), round_stats["p50_ms"]
    )
    streams_digest = hashlib.sha256(
        "\n".join(stream_hashes).encode("utf-8")
    ).hexdigest()

    return {
        "kind": "encode",
        "label": args.label,
        "backend": args.backend,
        "mode": args.mode,
        "is_lossless": is_lossless,
        "quality": args.quality,
        "threads": args.threads if args.backend == "quickwebp" else "library_default",
        "rounds": args.rounds,
        "images": len(images),
        "total_pixels": total_pixels,
        "total_raw_rgba_bytes": total_raw_bytes,
        "total_encoded_bytes": total_encoded_bytes,
        "bits_per_pixel": round((total_encoded_bytes * 8.0) / total_pixels, 4),
        "compression_ratio": round(total_raw_bytes / max(1, total_encoded_bytes), 4),
        "streams_sha256": streams_digest,
        "wall_round_ms": round_stats,
        "wall_per_image_ms": call_stats,
        "cpu_round_ms": cpu_stats,
        "cpu_metric": cpu_metric,
        "cpu_skipped_reason": cpu_err,
        "cpu_per_wall": cpu_per_wall,
        "round_samples_ms": {"wall": round_wall_ms, "cpu": round_cpu_ms},
        "throughput": throughput,
        "memory": _rss_block(base_rss, end_rss, rss_kind, rss_err),
        "validation": {
            "container_valid": container_ok,
            "lossless_exact_rgba": lossless_exact_all if is_lossless else None,
            "transparent_rgb_preserved": transparent_rgb_all if is_lossless else None,
            "exact_alpha": alpha_exact_all,
            "cross_decode_pillow_checked": cross_decode_checked,
            "cross_decode_pillow_ok": cross_decode_ok,
            "errors": validation_errors,
            "passed": container_ok
            and alpha_exact_all
            and (lossless_exact_all if is_lossless else True)
            and (cross_decode_ok is not False),
        },
        "quality_metrics": quality_summary,
        "per_image_bytes": per_image_bytes,
    }


def _run_decode(args: argparse.Namespace, quickwebp_mod: Any) -> dict[str, Any]:
    images = load_corpus_pack(args.corpus_pack)
    source_label, is_lossless, streams, expected_hashes = _load_stream_pack(
        args.streams_pack
    )
    if len(streams) != len(images):
        raise ValueError(f"Stream count {len(streams)} != corpus count {len(images)}")

    total_pixels = sum(img.pixels for img in images)
    total_raw_bytes = sum(img.raw_bytes for img in images)
    total_input_bytes = sum(len(s) for s in streams)
    use_decode_into = args.decode_api == "decode_into"

    if use_decode_into and args.backend != "quickwebp":
        raise ValueError("decode_into is only supported by quickwebp")

    reusable_buf = (
        bytearray(max(img.raw_bytes for img in images)) if use_decode_into else None
    )

    base_rss, rss_kind, rss_err = peak_rss_bytes()

    round_wall_ms: list[float] = []
    round_cpu_ms: list[float] = []
    per_image_call_ms: list[float] = []
    warmup_hashes: list[str] = []
    cpu_metric: str | None = None
    cpu_err: str | None = None

    with _make_adapter(args.backend, quickwebp_mod, args.threads) as adapter:
        # Warmup + capture decoded outputs for validation.
        for img, stream in zip(images, streams):
            if use_decode_into:
                assert reusable_buf is not None
                dw, dh = adapter.decode_into(stream, reusable_buf)
                if (dw, dh) != (img.width, img.height):
                    raise ValueError(f"Decode dim mismatch for {img.name}")
                warmup_hashes.append(
                    hashlib.sha256(
                        memoryview(reusable_buf)[: img.raw_bytes]
                    ).hexdigest()
                )
            else:
                dw, dh, pixels = adapter.decode(stream)
                if (dw, dh) != (img.width, img.height):
                    raise ValueError(f"Decode dim mismatch for {img.name}")
                warmup_hashes.append(hashlib.sha256(pixels).hexdigest())
                del pixels

        rng = random.Random(args.seed)
        indices = list(range(len(images)))
        for _ in range(args.rounds):
            rng.shuffle(indices)
            c0, cpu_metric, cpu_err = process_cpu_ns()
            t_round_0 = time.perf_counter_ns()
            for idx in indices:
                stream = streams[idx]
                t0 = time.perf_counter_ns()
                if use_decode_into:
                    assert reusable_buf is not None
                    adapter.decode_into(stream, reusable_buf)
                else:
                    adapter.decode(stream)
                t1 = time.perf_counter_ns()
                per_image_call_ms.append((t1 - t0) / 1e6)
            t_round_1 = time.perf_counter_ns()
            c1, _, _ = process_cpu_ns()
            round_wall_ms.append((t_round_1 - t_round_0) / 1e6)
            if c0 is not None and c1 is not None:
                round_cpu_ms.append(max(0.0, (c1 - c0) / 1e6))

    end_rss, end_rss_kind, end_rss_err = peak_rss_bytes()
    rss_kind = end_rss_kind or rss_kind
    rss_err = end_rss_err or rss_err

    # Each source pack records the corresponding validated RGBA result.
    validation_errors = [
        f"{img.name}: decoded RGBA differs from the verified stream"
        for img, got, ref in zip(images, warmup_hashes, expected_hashes, strict=True)
        if got != ref
    ]
    match = not validation_errors
    round_stats = summarize_samples_ms(round_wall_ms)
    call_stats = summarize_samples_ms(per_image_call_ms)
    cpu_stats = summarize_samples_ms(round_cpu_ms) if round_cpu_ms else None
    cpu_per_wall = (
        round(cpu_stats["p50_ms"] / round_stats["p50_ms"], 3)
        if cpu_stats is not None and round_stats["p50_ms"] > 0.0
        else None
    )
    throughput = compute_throughput(
        total_pixels, total_raw_bytes, len(images), round_stats["p50_ms"]
    )

    return {
        "kind": "decode",
        "label": args.label,
        "backend": args.backend,
        "decode_api": args.decode_api,
        "source_label": source_label,
        "source_is_lossless": is_lossless,
        "threads": args.threads if args.backend == "quickwebp" else "library_default",
        "rounds": args.rounds,
        "images": len(images),
        "total_pixels": total_pixels,
        "total_raw_rgba_bytes": total_raw_bytes,
        "total_input_webp_bytes": total_input_bytes,
        "streams_sha256": _streams_digest(streams),
        "wall_round_ms": round_stats,
        "wall_per_image_ms": call_stats,
        "cpu_round_ms": cpu_stats,
        "cpu_metric": cpu_metric,
        "cpu_skipped_reason": cpu_err,
        "cpu_per_wall": cpu_per_wall,
        "round_samples_ms": {"wall": round_wall_ms, "cpu": round_cpu_ms},
        "throughput": throughput,
        "memory": _rss_block(base_rss, end_rss, rss_kind, rss_err),
        "validation": {
            "matches_verified_rgba": match,
            "lossless_exact_rgba": match if is_lossless else None,
            "transparent_rgb_preserved": match if is_lossless else None,
            "exact_alpha": True if match else None,
            "errors": validation_errors,
            "passed": match,
        },
    }


def _run_concurrency(args: argparse.Namespace, quickwebp_mod: Any) -> dict[str, Any]:
    """Fixed-work multi-caller benchmark with one reusable Codec per calling thread."""
    images = load_corpus_pack(args.corpus_pack)
    op = args.op  # "encode" or "decode"
    callers = int(args.callers)
    fixed_jobs = int(args.fixed_jobs)
    if callers < 1 or fixed_jobs < 1:
        raise ValueError("callers and fixed_jobs must be >= 1")

    source_label: str | None = None
    is_lossless = False
    streams: list[bytes] | None = None
    if op == "decode":
        source_label, is_lossless, streams, expected_hashes = _load_stream_pack(
            args.streams_pack
        )
    else:
        is_lossless = _is_lossless_mode(args.backend, args.mode)
        expected_hashes = json.loads(args.expected_hashes.read_text(encoding="utf-8"))
    if len(expected_hashes) != len(images):
        raise ValueError("Reference output count differs from corpus")

    # Build a deterministic fixed job list of exact length `fixed_jobs`.
    rng = random.Random(args.seed)
    job_indices: list[int] = []
    while len(job_indices) < fixed_jobs:
        order = list(range(len(images)))
        rng.shuffle(order)
        job_indices.extend(order)
    job_indices = job_indices[:fixed_jobs]

    fixed_total_pixels = sum(images[i].pixels for i in job_indices)
    fixed_total_raw_bytes = sum(images[i].raw_bytes for i in job_indices)

    base_rss, rss_kind, rss_err = peak_rss_bytes()

    total_rounds = args.rounds + 1  # Round 0 is untimed warmup + validation.
    start_barrier = threading.Barrier(callers + 1)
    end_barrier = threading.Barrier(callers + 1)
    # Keep context destruction out of the last batch's wall and CPU time.
    finished = threading.Event()
    cursor_lock = threading.Lock()
    cursor = [0]
    warmup_results: list[str | None] = [None] * fixed_jobs
    per_thread_latencies: list[list[float]] = [[] for _ in range(callers)]
    thread_errors: list[BaseException] = []
    codec_instances_created = [0]

    def worker_thread(tid: int) -> None:
        local_lat = per_thread_latencies[tid]
        try:
            with _make_adapter(args.backend, quickwebp_mod, args.threads) as adapter:
                with cursor_lock:
                    codec_instances_created[0] += 1
                for r_idx in range(total_rounds):
                    start_barrier.wait()
                    while True:
                        with cursor_lock:
                            slot = cursor[0]
                            if slot >= fixed_jobs:
                                break
                            cursor[0] = slot + 1
                        img_idx = job_indices[slot]
                        img = images[img_idx]
                        t0 = time.perf_counter_ns()
                        if op == "encode":
                            res = adapter.encode(
                                img.rgba,
                                img.width,
                                img.height,
                                mode=args.mode,
                                quality=args.quality,
                            )
                        else:
                            assert streams is not None
                            dw, dh, res = adapter.decode(streams[img_idx])
                            if (dw, dh) != (img.width, img.height):
                                raise ValueError(f"Decode dim mismatch for {img.name}")
                        t1 = time.perf_counter_ns()
                        if r_idx == 0:
                            warmup_results[slot] = hashlib.sha256(res).hexdigest()
                        else:
                            local_lat.append((t1 - t0) / 1e6)
                        del res
                    end_barrier.wait()
                finished.wait()
        except BaseException as exc:  # pragma: no cover - defensive
            thread_errors.append(exc)
            try:
                start_barrier.abort()
            except Exception:
                pass
            try:
                end_barrier.abort()
            except Exception:
                pass

    threads = [
        threading.Thread(target=worker_thread, args=(tid,), daemon=False)
        for tid in range(callers)
    ]
    for th in threads:
        th.start()

    round_wall_ms: list[float] = []
    round_cpu_ms: list[float] = []
    cpu_metric: str | None = None
    cpu_err: str | None = None

    try:
        for r_idx in range(total_rounds):
            cursor[0] = 0
            c0, cpu_metric, cpu_err = process_cpu_ns()
            t0 = time.perf_counter_ns()
            start_barrier.wait()
            end_barrier.wait()
            t1 = time.perf_counter_ns()
            c1, _, _ = process_cpu_ns()
            if r_idx > 0:
                round_wall_ms.append((t1 - t0) / 1e6)
                if c0 is not None and c1 is not None:
                    round_cpu_ms.append(max(0.0, (c1 - c0) / 1e6))
    except threading.BrokenBarrierError:
        if not thread_errors:
            raise
    finally:
        finished.set()
        if any(th.is_alive() for th in threads) and len(round_wall_ms) != args.rounds:
            start_barrier.abort()
            end_barrier.abort()
        for th in threads:
            th.join()

    if thread_errors:
        raise RuntimeError(
            f"Concurrency worker thread error: {thread_errors[0]!r}"
        ) from thread_errors[0]

    end_rss, end_rss_kind, end_rss_err = peak_rss_bytes()
    rss_kind = end_rss_kind or rss_kind
    rss_err = end_rss_err or rss_err

    # Compare every warmup job with the corresponding verified single-caller
    # result, including lossy RGB. Keep one digest per job, never a full image.
    validation_errors = [
        f"slot {slot} ({images[idx].name}): output differs from single caller"
        for slot, idx in enumerate(job_indices)
        if warmup_results[slot] != expected_hashes[idx]
    ]
    all_job_latencies = [x for sub in per_thread_latencies for x in sub]
    batch_stats = summarize_samples_ms(round_wall_ms)
    job_stats = summarize_samples_ms(all_job_latencies)
    cpu_stats = summarize_samples_ms(round_cpu_ms) if round_cpu_ms else None
    cpu_per_wall = (
        round(cpu_stats["p50_ms"] / batch_stats["p50_ms"], 3)
        if cpu_stats is not None and batch_stats["p50_ms"] > 0.0
        else None
    )
    throughput = compute_throughput(
        fixed_total_pixels, fixed_total_raw_bytes, fixed_jobs, batch_stats["p50_ms"]
    )

    return {
        "kind": "concurrency",
        "label": args.label,
        "op": op,
        "backend": args.backend,
        "mode": args.mode if op == "encode" else None,
        "quality": args.quality if op == "encode" else None,
        "source_label": source_label,
        "callers": callers,
        "codec_instances_created": codec_instances_created[0],
        "threads_per_codec": args.threads
        if args.backend == "quickwebp"
        else "library_default",
        "fixed_jobs": fixed_jobs,
        "streams_sha256": _streams_digest(streams) if streams is not None else None,
        "job_order_sha256": hashlib.sha256(
            json.dumps(job_indices).encode()
        ).hexdigest(),
        "fixed_total_pixels": fixed_total_pixels,
        "fixed_total_raw_rgba_bytes": fixed_total_raw_bytes,
        "rounds": args.rounds,
        "wall_batch_ms": batch_stats,
        "wall_per_job_ms": job_stats,
        "cpu_batch_ms": cpu_stats,
        "cpu_metric": cpu_metric,
        "cpu_skipped_reason": cpu_err,
        "cpu_per_wall": cpu_per_wall,
        "round_samples_ms": {"wall": round_wall_ms, "cpu": round_cpu_ms},
        "throughput": throughput,
        "memory": _rss_block(base_rss, end_rss, rss_kind, rss_err),
        "validation": {
            "matches_single_caller": not validation_errors,
            "lossless_exact_rgba": (not validation_errors) if is_lossless else None,
            "exact_alpha": True if not validation_errors else None,
            "errors": validation_errors,
            "passed": not validation_errors,
        },
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Isolated portable_bench subprocess worker."
    )
    parser.add_argument(
        "--task", choices=("encode", "decode", "concurrency"), required=True
    )
    parser.add_argument("--label", required=True)
    parser.add_argument("--backend", choices=("quickwebp", "pillow"), required=True)
    parser.add_argument("--corpus-pack", type=Path, required=True)
    parser.add_argument("--quickwebp-dir", type=Path, default=None)
    parser.add_argument("--mode", default="fast")
    parser.add_argument("--quality", type=int, default=None)
    parser.add_argument("--threads", type=int, default=0)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument(
        "--quality-metrics", choices=("auto", "full", "off"), default="auto"
    )
    parser.add_argument("--save-streams", type=Path, default=None)
    parser.add_argument("--expected-hashes", type=Path, default=None)
    parser.add_argument("--no-pillow", action="store_true")
    parser.add_argument("--streams-pack", type=Path, default=None)
    parser.add_argument(
        "--decode-api", choices=("decode", "decode_into"), default="decode"
    )
    parser.add_argument("--op", choices=("encode", "decode"), default="encode")
    parser.add_argument("--callers", type=int, default=1)
    parser.add_argument("--fixed-jobs", type=int, default=16)

    args = parser.parse_args(argv)
    quickwebp_mod = locate_and_import_quickwebp(args.quickwebp_dir)

    if args.task == "encode":
        result = _run_encode(args, quickwebp_mod)
    elif args.task == "decode":
        result = _run_decode(args, quickwebp_mod)
    else:
        result = _run_concurrency(args, quickwebp_mod)

    print(json.dumps(result, allow_nan=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
