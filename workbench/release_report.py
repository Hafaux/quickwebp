"""Verify the QuickWebP 0.4 records and build the offline, single-chart report."""

from __future__ import annotations

import argparse
import gzip
import json
import zipfile
from pathlib import Path
from statistics import median

from portable_bench.metrics import percentile
from portable_bench.report import read_report

ROOT = Path(__file__).resolve().parent
RECORDS = ("wheel-1.json.gz", "wheel-2.json.gz", "wheel-3.json.gz")
CLIENT = "c-defaults.json.gz"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def summarize(reports):
    first = reports[0]
    common = ("config", "build", "corpus", "host", "schema_version", "runner_version")
    require(
        first["corpus"]["image_count"] == 29 and not first["corpus"]["synthetic"],
        "Wrong corpus",
    )
    require(first["build"]["quickwebp"]["version"] == "0.4.0", "Unexpected package")
    require(first["config"]["rounds"] == 5, "Expected five passes per worker")
    by_label = {}
    for report in reports:
        require(all(report[k] == first[k] for k in common), "Mismatched configurations")
        summary = report["validation_summary"]
        require(
            summary["all_passed"] and summary["threads_1_vs_auto_identical"],
            "Checks failed",
        )
        for group, rows in report["results"].items():
            for row in rows:
                label = row["label"]
                require(row["validation"]["passed"], label)
                samples = row["round_samples_ms"]
                series = "batch" if group == "concurrency" else "round"
                for metric in ("wall", "cpu"):
                    raw = samples[metric]
                    require(
                        len(raw) == row["rounds"], f"{label} missing {metric} samples"
                    )
                    stats = row[f"{metric}_{series}_ms"]
                    require(
                        stats["p50_ms"] == median(raw), f"{label} inconsistent median"
                    )
                    require(
                        stats["p95_ms"] == percentile(raw, 95),
                        f"{label} inconsistent p95",
                    )
                if group == "encode":
                    require(row["validation"]["cross_decode_pillow_ok"], label)
                    if row["is_lossless"]:
                        require(row["validation"]["lossless_exact_rgba"], label)
                    else:
                        require(row["quality_metrics"]["computed"], label)
                if group == "concurrency":
                    require(
                        row["fixed_jobs"] == 29
                        and row["codec_instances_created"] == row["callers"],
                        label,
                    )
                by_label.setdefault(label, []).append(row)
    require(len(by_label) == 90, "Incomplete benchmark")
    results = {}
    orders = set()
    for label, rows in by_label.items():
        require(len(rows) == len(reports), label)
        a = rows[0]
        for field in (
            "job_order_sha256",
            "streams_sha256",
            "total_encoded_bytes",
            "quality_metrics",
        ):
            require(
                all(r.get(field) == a.get(field) for r in rows),
                f"{label}: different {field}",
            )
        if a.get("source_label"):
            source = by_label[a["source_label"]][0]
            require(
                a["streams_sha256"] == source["streams_sha256"],
                f"{label} source changed",
            )
        if a.get("job_order_sha256"):
            orders.add(a["job_order_sha256"])
        q = a.get("quality_metrics", {})
        wall = [ms for r in rows for ms in r["round_samples_ms"]["wall"]]
        cpu = [ms for r in rows for ms in r["round_samples_ms"]["cpu"]]
        results[label] = dict(
            wall=median(wall),
            p95=percentile(wall, 95),
            cpu=median(cpu),
            rss=median(r["memory"]["peak_rss_bytes"] for r in rows) / (1024**2),
            bytes=a.get("total_encoded_bytes"),
            psnr=q.get("rgb_psnr_db"),
            ssim=q.get("luma_ssim"),
        )
    require(len(orders) == 1, "Fixed-work job order changed")
    return results


def client_results(data):
    require(len(data["images"]) == 64 and len(data["runs"]) == 2, "Unexpected C inputs")
    results = {}
    for label, run in zip(("0.3", "0.4"), data["runs"], strict=True):
        expected = len(data["images"]) * data["rounds"] * len(data["modes"])
        samples = {(i, r, j): (n, ns) for i, r, j, n, ns in run["samples"]}
        require(len(samples) == len(run["samples"]) == expected, "Missing C samples")
        for j, mode in enumerate(data["modes"]):
            raw = run["results"][mode]
            times = []
            for r in range(data["rounds"]):
                items = [samples[i, r, j] for i in range(len(data["images"]))]
                require(
                    sum(n for n, ns in items) == raw["bytes"], "C output size changed"
                )
                times.append(sum(ns for n, ns in items))
            require(
                times == raw["round_ns"] and median(times) / 1e6 == raw["median_ms"],
                mode,
            )
            results[f"{label}/{mode}"] = {
                "bytes": raw["bytes"],
                "wall": raw["median_ms"],
            }
    for mode in ("fast_1", "fast_auto", "compact_auto"):
        require(
            results[f"0.3/{mode}"]["bytes"] == results[f"0.4/{mode}"]["bytes"], mode
        )
    return results


def build(records: Path, dest: Path, bundle: bool):
    reports = [read_report(records / name) for name in RECORDS]
    table = summarize(reports)
    with gzip.open(records / CLIENT, "rt", encoding="utf-8") as file:
        table.update(client_results(json.load(file)))
    template = (ROOT / "release_report.html").read_text(encoding="utf-8")
    payload = json.dumps(table, separators=(",", ":"), allow_nan=False).replace(
        "<", "\\u003c"
    )
    dest.mkdir(parents=True, exist_ok=True)
    target = dest / "QuickWebP-results.html"
    target.write_text(template.replace("/*DATA*/{}", payload), encoding="utf-8")
    print(f"Verified the records and wrote {target}")
    if not bundle:
        return
    archive = dest / "QuickWebP-benchmarks.zip"
    scripts = [
        Path(__file__),
        ROOT / "release_report.html",
        ROOT / "c_defaults.py",
        ROOT / "c_defaults.c",
        ROOT / "pins/inputs.sha256",
        *sorted((ROOT / "portable_bench").glob("*.py")),
        ROOT / "portable_bench/README.md",
    ]
    sources = {
        "README.md": ROOT / "release_benchmarks.md",
        "LICENSE": ROOT.parent / "LICENSE",
        "NOTICE": ROOT.parent / "NOTICE",
        "native/wll.h": ROOT.parent / "native/wll.h",
        target.name: target,
    }
    sources.update({"workbench/" + p.relative_to(ROOT).as_posix(): p for p in scripts})
    sources.update({"records/" + name: records / name for name in (*RECORDS, CLIENT)})
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as out:
        for name, path in sorted(sources.items()):
            out.writestr("QuickWebP/" + name, path.read_bytes())
    print(f"Packaged {archive}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("records", type=Path)
    parser.add_argument("dest", type=Path)
    parser.add_argument("--bundle", action="store_true")
    args = parser.parse_args()
    build(args.records, args.dest, args.bundle)
