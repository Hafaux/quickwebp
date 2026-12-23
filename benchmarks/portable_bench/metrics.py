"""Timing statistics, throughput, exact alpha/lossless validation, and quality metrics."""

from __future__ import annotations

import math
from typing import Any, Sequence

# Pure-Python SSIM budget when NumPy is absent so runs stay responsive.
DEFAULT_PURE_PYTHON_PIXEL_BUDGET = 1_500_000


def numpy_version() -> str | None:
    # Keep optional quality-analysis libraries out of timed workers' RSS.
    try:
        import numpy as np
    except ImportError:
        return None
    return np.__version__


def percentile(values: Sequence[float], pct: float) -> float:
    """Compute linear-interpolated percentile (R-7 / NumPy default)."""
    if not values:
        raise ValueError("Cannot compute percentile of an empty sequence")
    ordered = sorted(values)
    if len(ordered) == 1:
        return float(ordered[0])
    rank = (pct / 100.0) * (len(ordered) - 1)
    lo = int(math.floor(rank))
    hi = int(math.ceil(rank))
    frac = rank - lo
    return float(ordered[lo] + (ordered[hi] - ordered[lo]) * frac)


def summarize_samples_ms(samples_ms: Sequence[float]) -> dict[str, float]:
    """Return min, mean, p50, p95, max in milliseconds."""
    if not samples_ms:
        raise ValueError("Empty timing sample list")
    return {
        "count": len(samples_ms),
        "min_ms": float(min(samples_ms)),
        "mean_ms": float(sum(samples_ms) / len(samples_ms)),
        "p50_ms": percentile(samples_ms, 50.0),
        "p95_ms": percentile(samples_ms, 95.0),
        "max_ms": float(max(samples_ms)),
    }


def compute_throughput(
    total_pixels: int, total_raw_bytes: int, item_count: int, wall_ms: float
) -> dict[str, float | None]:
    """Compute throughput metrics from elapsed wall time in ms."""
    if wall_ms <= 0.0:
        return {
            "megapixels_per_sec": None,
            "raw_mib_per_sec": None,
            "images_per_sec": None,
        }
    wall_s = wall_ms / 1000.0
    return {
        "megapixels_per_sec": (total_pixels / 1e6) / wall_s,
        "raw_mib_per_sec": (total_raw_bytes / (1024.0 * 1024.0)) / wall_s,
        "images_per_sec": item_count / wall_s,
    }


def validate_webp_container(data: bytes) -> bool:
    if len(data) < 16:
        return False
    if data[:4] != b"RIFF" or data[8:12] != b"WEBP":
        return False
    riff_size = int.from_bytes(data[4:8], "little")
    return riff_size + 8 == len(data)


def validate_lossless_pixels(
    expected_rgba: bytes, decoded_rgba: bytes | bytearray
) -> dict[str, Any]:
    """Check exact byte-for-byte RGBA match, including hidden RGB under A==0."""
    got = bytes(decoded_rgba) if type(decoded_rgba) is not bytes else decoded_rgba
    length_ok = len(got) == len(expected_rgba)
    if not length_ok:
        return {
            "exact_rgba": False,
            "exact_alpha": False,
            "transparent_rgb_preserved": False,
            "detail": f"length mismatch: got {len(got)}, expected {len(expected_rgba)}",
        }
    exact = got == expected_rgba
    if exact:
        return {
            "exact_rgba": True,
            "exact_alpha": True,
            "transparent_rgb_preserved": True,
            "detail": None,
        }
    alpha_exact = got[3::4] == expected_rgba[3::4]
    # Check whether differences are only under A==0 or also in visible pixels.
    transparent_rgb_ok = True
    visible_diff = False
    for idx in range(0, len(expected_rgba), 4):
        if expected_rgba[idx + 3] == 0:
            if got[idx : idx + 3] != expected_rgba[idx : idx + 3]:
                transparent_rgb_ok = False
        elif got[idx : idx + 4] != expected_rgba[idx : idx + 4]:
            visible_diff = True
        if not transparent_rgb_ok and visible_diff:
            break
    detail = (
        "RGB under A==0 was modified"
        if (alpha_exact and not visible_diff and not transparent_rgb_ok)
        else "decoded RGBA pixels differed from original"
    )
    return {
        "exact_rgba": False,
        "exact_alpha": alpha_exact,
        "transparent_rgb_preserved": transparent_rgb_ok,
        "detail": detail,
    }


def validate_alpha_exact(
    expected_rgba: bytes, decoded_rgba: bytes | bytearray
) -> tuple[bool, str | None]:
    """Check that every pixel's alpha byte matches exactly."""
    if len(decoded_rgba) != len(expected_rgba):
        return (
            False,
            f"length mismatch: got {len(decoded_rgba)}, expected {len(expected_rgba)}",
        )
    if decoded_rgba[3::4] == expected_rgba[3::4]:
        return True, None
    return False, "alpha channel differed from original"


def _quality_image_numpy(
    ref_rgba: bytes, got_rgba: bytes, width: int, height: int
) -> tuple[int, float]:
    """Match benchmarks/native/vp8/quality.c exactly using NumPy integer math."""
    import numpy as np

    ref = (
        np.frombuffer(ref_rgba, dtype=np.uint8)
        .reshape(height, width, 4)
        .astype(np.int32)
    )
    got = (
        np.frombuffer(got_rgba, dtype=np.uint8)
        .reshape(height, width, 4)
        .astype(np.int32)
    )

    ref_rgb = (ref[:, :, :3] * ref[:, :, 3:4] + 127) // 255
    got_rgb = (got[:, :, :3] * got[:, :, 3:4] + 127) // 255

    diff = ref_rgb - got_rgb
    sse = int(np.sum(diff.astype(np.int64) * diff.astype(np.int64)))

    u = (
        299 * ref_rgb[:, :, 0] + 587 * ref_rgb[:, :, 1] + 114 * ref_rgb[:, :, 2] + 500
    ) // 1000
    v = (
        299 * got_rgb[:, :, 0] + 587 * got_rgb[:, :, 1] + 114 * got_rgb[:, :, 2] + 500
    ) // 1000

    score = 0.0
    full_h = (height // 8) * 8
    full_w = (width // 8) * 8

    def _accumulate_blocks(u_slice: Any, v_slice: Any, bh: int, bw: int) -> float:
        if u_slice.size == 0:
            return 0.0
        rows = u_slice.shape[0] // bh
        cols = u_slice.shape[1] // bw
        ub = u_slice.reshape(rows, bh, cols, bw).astype(np.int64)
        vb = v_slice.reshape(rows, bh, cols, bw).astype(np.int64)
        n = float(bh * bw)
        a = ub.sum(axis=(1, 3)).astype(np.float64)
        b = vb.sum(axis=(1, 3)).astype(np.float64)
        aa = (ub * ub).sum(axis=(1, 3)).astype(np.float64)
        bb = (vb * vb).sum(axis=(1, 3)).astype(np.float64)
        ab = (ub * vb).sum(axis=(1, 3)).astype(np.float64)
        c1 = (2.55 * n) ** 2
        c2 = (7.65 * n) ** 2
        brightness = (2.0 * a * b + c1) / (a * a + b * b + c1)
        structure = (2.0 * (n * ab - a * b) + c2) / (n * (aa + bb) - a * a - b * b + c2)
        return float(np.sum(n * brightness * structure))

    score += _accumulate_blocks(u[:full_h, :full_w], v[:full_h, :full_w], 8, 8)
    rem_w = width - full_w
    rem_h = height - full_h
    if rem_w:
        score += _accumulate_blocks(u[:full_h, full_w:], v[:full_h, full_w:], 8, rem_w)
    if rem_h:
        score += _accumulate_blocks(u[full_h:, :full_w], v[full_h:, :full_w], rem_h, 8)
    if rem_w and rem_h:
        score += _accumulate_blocks(
            u[full_h:, full_w:], v[full_h:, full_w:], rem_h, rem_w
        )
    return sse, score


def _quality_image_python(
    ref_rgba: bytes, got_rgba: bytes, width: int, height: int
) -> tuple[int, float]:
    """Pure-Python reference matching benchmarks/native/vp8/quality.c exactly."""
    sse = 0
    score = 0.0
    ref = memoryview(ref_rgba)
    got = memoryview(got_rgba)
    for y0 in range(0, height, 8):
        y1 = min(y0 + 8, height)
        for x0 in range(0, width, 8):
            x1 = min(x0 + 8, width)
            n = 0
            a = b = aa = bb = ab = 0
            for y in range(y0, y1):
                row_off = y * width * 4
                for x in range(x0, x1):
                    off = row_off + x * 4
                    ra = ref[off + 3]
                    ga = got[off + 3]
                    pr = (ref[off] * ra + 127) // 255
                    pg = (ref[off + 1] * ra + 127) // 255
                    pb = (ref[off + 2] * ra + 127) // 255
                    qr = (got[off] * ga + 127) // 255
                    qg = (got[off + 1] * ga + 127) // 255
                    qb = (got[off + 2] * ga + 127) // 255
                    dr = pr - qr
                    dg = pg - qg
                    db = pb - qb
                    sse += dr * dr + dg * dg + db * db
                    u = (299 * pr + 587 * pg + 114 * pb + 500) // 1000
                    v = (299 * qr + 587 * qg + 114 * qb + 500) // 1000
                    n += 1
                    a += u
                    b += v
                    aa += u * u
                    bb += v * v
                    ab += u * v
            c1 = (2.55 * n) ** 2
            c2 = (7.65 * n) ** 2
            brightness = (2.0 * a * b + c1) / (a * a + b * b + c1)
            structure = (2.0 * (n * ab - a * b) + c2) / (
                n * (aa + bb) - a * a - b * b + c2
            )
            score += n * brightness * structure
    return sse, score


def compute_corpus_quality(
    pairs: Sequence[tuple[bytes, bytes, int, int]],
    *,
    mode: str = "auto",
    pure_python_pixel_budget: int = DEFAULT_PURE_PYTHON_PIXEL_BUDGET,
) -> dict[str, Any]:
    """Compute pooled composited-on-black RGB PSNR (dB) and 8x8 luma SSIM.

    mode:
      - "off": skip honestly
      - "auto": use NumPy if available, else pure Python up to pixel budget
      - "full": always compute (pure Python if NumPy unavailable)
    """
    if mode == "off":
        return {
            "computed": False,
            "method": None,
            "rgb_psnr_db": None,
            "rgb_exact_match": None,
            "luma_ssim": None,
            "skipped_reason": "quality metrics disabled via --quality-metrics off",
        }

    total_pixels = sum(w * h for _, _, w, h in pairs)
    if total_pixels == 0:
        return {
            "computed": False,
            "method": None,
            "rgb_psnr_db": None,
            "rgb_exact_match": None,
            "luma_ssim": None,
            "skipped_reason": "empty image set",
        }

    use_numpy = numpy_version() is not None
    if not use_numpy and mode == "auto" and total_pixels > pure_python_pixel_budget:
        return {
            "computed": False,
            "method": None,
            "rgb_psnr_db": None,
            "rgb_exact_match": None,
            "luma_ssim": None,
            "skipped_reason": (
                f"NumPy not installed and corpus ({total_pixels:,} pixels) exceeds "
                f"pure-Python quality budget ({pure_python_pixel_budget:,} pixels); "
                "install numpy or pass --quality-metrics full"
            ),
        }

    total_sse = 0
    total_ssim_weighted = 0.0
    fn = _quality_image_numpy if use_numpy else _quality_image_python
    for ref_rgba, got_rgba, w, h in pairs:
        got_bytes = bytes(got_rgba) if type(got_rgba) is not bytes else got_rgba
        sse, score = fn(ref_rgba, got_bytes, w, h)
        total_sse += sse
        total_ssim_weighted += score

    if total_sse == 0:
        psnr_db = None
        exact = True
    else:
        psnr_db = 10.0 * math.log10((255.0 * 255.0 * 3.0 * total_pixels) / total_sse)
        exact = False

    return {
        "computed": True,
        "method": "numpy_composited_rgb_psnr_and_8x8_luma_ssim"
        if use_numpy
        else "python_composited_rgb_psnr_and_8x8_luma_ssim",
        "rgb_psnr_db": round(psnr_db, 4) if psnr_db is not None else None,
        "rgb_exact_match": exact,
        "luma_ssim": round(total_ssim_weighted / total_pixels, 6),
        "skipped_reason": None,
    }
