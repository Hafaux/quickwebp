"""Terminal summary formatting and two-report comparison CLI for portable_bench JSON."""

from __future__ import annotations

import argparse
import gzip
import json
from pathlib import Path
from typing import Any


def _fmt_num(val: float | None, digits: int = 2, suffix: str = "") -> str:
    if val is None:
        return "n/a"
    return f"{val:.{digits}f}{suffix}"


def _fmt_mib(nbytes: int | None) -> str:
    if nbytes is None:
        return "n/a"
    return f"{nbytes / (1024 * 1024):.1f}"


def _fmt_table(headers: list[str], rows: list[list[str]], right_align: set[int]) -> str:
    widths = [len(h) for h in headers]
    for row in rows:
        for i, cell in enumerate(row):
            widths[i] = max(widths[i], len(cell))

    def fmt_row(cells: list[str]) -> str:
        parts = []
        for i, cell in enumerate(cells):
            if i in right_align:
                parts.append(cell.rjust(widths[i]))
            else:
                parts.append(cell.ljust(widths[i]))
        return "  ".join(parts)

    sep = "  ".join("-" * w for w in widths)
    lines = [fmt_row(headers), sep]
    lines.extend(fmt_row(r) for r in rows)
    return "\n".join(lines)


def format_report_summary(report: dict[str, Any]) -> str:
    """Render a readable plain-text summary of a portable_bench JSON report."""
    lines: list[str] = []
    host = report["host"]
    build = report["build"]
    corpus = report["corpus"]

    ram_gb = (
        f"{host['total_ram_bytes'] / (1024**3):.1f} GiB"
        if host.get("total_ram_bytes")
        else "unknown RAM"
    )
    cores = f"{host.get('logical_cpus') or '?'} logical"
    if host.get("physical_cpus"):
        cores += f" / {host['physical_cpus']} physical"

    lines.append("=== QuickWebP Portable Benchmark Report ===")
    lines.append(
        f"Host:    {host['os_system']} {host['os_release']} ({host['machine']}, "
        f"{host['pointer_bits']}-bit) | {host.get('cpu_model') or 'unknown CPU'} "
        f"| {cores} | {ram_gb}"
    )
    qw = build["quickwebp"]
    pil = build["pillow"]
    pil_str = (
        f"Pillow {pil['version']} (libwebp {pil['libwebp_version']})"
        if pil.get("webp_supported")
        else f"Pillow unavailable ({pil.get('unavailable_reason')})"
    )
    git_str = (
        f"{build['git']['short_commit']}{'-dirty' if build['git']['dirty'] else ''}"
        if build["git"].get("available")
        else "no-git"
    )
    lines.append(
        f"Build:   Python {host['python']['version']} | QuickWebP {qw.get('native_library_name') or 'unknown'} "
        f"({qw.get('version') or 'unknown version'}, sha256:{(qw.get('native_library_sha256') or 'n/a')[:12]}) "
        f"| git {git_str} | {pil_str}"
    )
    kind_tag = "SYNTHETIC" if corpus["synthetic"] else "USER-LOCAL"
    lines.append(
        f"Corpus:  [{kind_tag}] {corpus['label']} | {corpus['image_count']} images | "
        f"{corpus['total_pixels'] / 1e6:.2f} MPix ({corpus['total_raw_rgba_bytes'] / (1024**2):.2f} MiB RGBA) | "
        f"manifest:{corpus['manifest_sha256'][:12]}"
    )
    if corpus["synthetic"]:
        lines.append(f"Note:    {corpus['disclaimer']}")

    enc_rows = report.get("results", {}).get("encode", [])
    if enc_rows:
        lines.append("")
        lines.append(
            "--- Encode (End-to-End In-Memory, Fresh Subprocess per Config) ---"
        )
        headers = [
            "Config",
            "Thr",
            "p50 ms",
            "p95 ms",
            "CPU ms",
            "CPU/W",
            "MPix/s",
            "Bytes",
            "bpp",
            "PSNR",
            "SSIM",
            "Peak MiB",
            "OK",
        ]
        table_rows = []
        for r in enc_rows:
            qm = r["quality_metrics"]
            psnr_str = (
                "exact"
                if r["is_lossless"] and r["validation"]["lossless_exact_rgba"]
                else (
                    "exact"
                    if qm.get("rgb_exact_match")
                    else _fmt_num(qm.get("rgb_psnr_db"), 2)
                )
            )
            ssim_str = _fmt_num(qm.get("luma_ssim"), 4)
            cpu_p50 = r["cpu_round_ms"]["p50_ms"] if r.get("cpu_round_ms") else None
            table_rows.append(
                [
                    r["label"],
                    str(r["threads"]),
                    _fmt_num(r["wall_round_ms"]["p50_ms"], 2),
                    _fmt_num(r["wall_round_ms"]["p95_ms"], 2),
                    _fmt_num(cpu_p50, 2),
                    _fmt_num(r.get("cpu_per_wall"), 2, "x"),
                    _fmt_num(r["throughput"]["megapixels_per_sec"], 1),
                    f"{r['total_encoded_bytes']:,}",
                    _fmt_num(r["bits_per_pixel"], 2),
                    psnr_str,
                    ssim_str,
                    _fmt_mib(r["memory"]["peak_rss_bytes"]),
                    "PASS" if r["validation"]["passed"] else "FAIL",
                ]
            )
        lines.append(
            _fmt_table(headers, table_rows, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11})
        )

    dec_rows = report.get("results", {}).get("decode", [])
    if dec_rows:
        lines.append("")
        lines.append(
            "--- Decode (End-to-End In-Memory, Fresh Subprocess per Config) ---"
        )
        headers = [
            "Config",
            "API",
            "Thr",
            "Source",
            "p50 ms",
            "p95 ms",
            "CPU ms",
            "CPU/W",
            "MPix/s",
            "Peak MiB",
            "OK",
        ]
        table_rows = []
        for r in dec_rows:
            cpu_p50 = r["cpu_round_ms"]["p50_ms"] if r.get("cpu_round_ms") else None
            table_rows.append(
                [
                    r["label"],
                    r["decode_api"],
                    str(r["threads"]),
                    r["source_label"],
                    _fmt_num(r["wall_round_ms"]["p50_ms"], 2),
                    _fmt_num(r["wall_round_ms"]["p95_ms"], 2),
                    _fmt_num(cpu_p50, 2),
                    _fmt_num(r.get("cpu_per_wall"), 2, "x"),
                    _fmt_num(r["throughput"]["megapixels_per_sec"], 1),
                    _fmt_mib(r["memory"]["peak_rss_bytes"]),
                    "PASS" if r["validation"]["passed"] else "FAIL",
                ]
            )
        lines.append(_fmt_table(headers, table_rows, {2, 4, 5, 6, 7, 8, 9}))

    conc_rows = report.get("results", {}).get("concurrency", [])
    if conc_rows:
        lines.append("")
        lines.append(
            "--- Concurrency (Fixed Work, 1 Reusable Codec per Calling Thread) ---"
        )
        headers = [
            "Config",
            "Callers",
            "Thr/C",
            "Jobs",
            "Batch p50",
            "Batch p95",
            "Job p95",
            "CPU ms",
            "MPix/s",
            "Peak MiB",
            "OK",
        ]
        table_rows = []
        for r in conc_rows:
            cpu_p50 = r["cpu_batch_ms"]["p50_ms"] if r.get("cpu_batch_ms") else None
            table_rows.append(
                [
                    r["label"],
                    str(r["callers"]),
                    str(r["threads_per_codec"]),
                    str(r["fixed_jobs"]),
                    _fmt_num(r["wall_batch_ms"]["p50_ms"], 2),
                    _fmt_num(r["wall_batch_ms"]["p95_ms"], 2),
                    _fmt_num(r["wall_per_job_ms"]["p95_ms"], 2),
                    _fmt_num(cpu_p50, 2),
                    _fmt_num(r["throughput"]["megapixels_per_sec"], 1),
                    _fmt_mib(r["memory"]["peak_rss_bytes"]),
                    "PASS" if r["validation"]["passed"] else "FAIL",
                ]
            )
        lines.append(_fmt_table(headers, table_rows, {1, 2, 3, 4, 5, 6, 7, 8, 9}))

    val = report.get("validation_summary", {})
    lines.append("")
    lines.append(
        f"Validation: all_passed={val.get('all_passed')} | "
        f"threads_1_vs_auto_identical={val.get('threads_1_vs_auto_identical')}"
    )
    skipped = report.get("skipped", [])
    if skipped:
        lines.append("Skipped:")
        for item in skipped:
            lines.append(f"  - {item['item']}: {item['reason']}")

    return "\n".join(lines)


def compare_reports(report_a: dict[str, Any], report_b: dict[str, Any]) -> str:
    """Compare two portable_bench JSON reports side by side."""
    lines = ["=== QuickWebP Portable Benchmark Comparison ==="]
    ca, cb = report_a["corpus"], report_b["corpus"]
    ha, hb = report_a["host"], report_b["host"]
    lines.append(
        f"A: {ha['os_system']} {ha['machine']} ({ha.get('cpu_model') or 'unknown'}) | "
        f"corpus={ca['kind']}:{ca['manifest_sha256'][:12]}"
    )
    lines.append(
        f"B: {hb['os_system']} {hb['machine']} ({hb.get('cpu_model') or 'unknown'}) | "
        f"corpus={cb['kind']}:{cb['manifest_sha256'][:12]}"
    )
    same_corpus = ca["manifest_sha256"] == cb["manifest_sha256"]
    if not same_corpus:
        lines.append(
            "WARNING: Corpora differ (manifest SHA-256 mismatch). "
            "Wall times and byte totals are not directly comparable!"
        )
    if ca["synthetic"] or cb["synthetic"]:
        lines.append("Note: At least one report uses synthetic images.")

    for section, wall_key in (
        ("encode", "wall_round_ms"),
        ("decode", "wall_round_ms"),
        ("concurrency", "wall_batch_ms"),
    ):
        map_a = {r["label"]: r for r in report_a.get("results", {}).get(section, [])}
        map_b = {r["label"]: r for r in report_b.get("results", {}).get(section, [])}
        common = [k for k in map_a if k in map_b]
        if not common:
            continue
        lines.append("")
        lines.append(
            f"--- {section.title()} (A p50 / B p50, above 1 means B is faster) ---"
        )
        headers = [
            "Config",
            "A p50 ms",
            "B p50 ms",
            "A/B speed",
            "A MPix/s",
            "B MPix/s",
        ]
        rows = []
        for label in common:
            ra, rb = map_a[label], map_b[label]
            pa = ra[wall_key]["p50_ms"]
            pb = rb[wall_key]["p50_ms"]
            comparable = same_corpus and all(
                ra.get(field) == rb.get(field)
                for field in ("threads", "threads_per_codec", "callers", "quality")
            )
            if section == "decode" or ra.get("op") == "decode":
                comparable &= bool(ra.get("streams_sha256")) and ra.get(
                    "streams_sha256"
                ) == rb.get("streams_sha256")
            if section == "concurrency":
                comparable &= bool(ra.get("job_order_sha256")) and ra.get(
                    "job_order_sha256"
                ) == rb.get("job_order_sha256")
            ratio = (pa / pb) if comparable and pb > 0 else None
            rows.append(
                [
                    label,
                    _fmt_num(pa, 2),
                    _fmt_num(pb, 2),
                    _fmt_num(ratio, 2, "x"),
                    _fmt_num(ra["throughput"]["megapixels_per_sec"], 1),
                    _fmt_num(rb["throughput"]["megapixels_per_sec"], 1),
                ]
            )
        lines.append(_fmt_table(headers, rows, {1, 2, 3, 4, 5}))
    return "\n".join(lines)


def read_report(path: Path) -> dict[str, Any]:
    opener = gzip.open if path.suffix == ".gz" else open
    with opener(path, "rt", encoding="utf-8") as file:
        return json.load(file)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Display or compare QuickWebP portable_bench JSON reports."
    )
    parser.add_argument(
        "reports", nargs="+", type=Path, help="1 JSON file to view, or 2 to compare"
    )
    args = parser.parse_args(argv)
    if len(args.reports) == 1:
        data = read_report(args.reports[0])
        print(format_report_summary(data))
        return 0
    if len(args.reports) == 2:
        a = read_report(args.reports[0])
        b = read_report(args.reports[1])
        print(compare_reports(a, b))
        return 0
    parser.error("Pass 1 report path to summarize or 2 report paths to compare.")
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
