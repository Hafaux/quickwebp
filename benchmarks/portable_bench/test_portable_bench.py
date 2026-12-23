"""Focused unit and integration tests for benchmarks/portable_bench."""

from __future__ import annotations

import gzip
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

BENCH_DIR = Path(__file__).resolve().parent
BENCHMARKS = BENCH_DIR.parent
if str(BENCHMARKS) not in sys.path:
    sys.path.insert(0, str(BENCHMARKS))

from portable_bench import SCHEMA_VERSION  # noqa: E402
from portable_bench.backends import (  # noqa: E402
    PillowAdapter,
    QuickWebPAdapter,
    detect_pillow,
    locate_and_import_quickwebp,
)
from portable_bench.corpus import (  # noqa: E402
    generate_synthetic_corpus,
    load_corpus_pack,
    load_user_corpus,
    save_corpus_pack,
)
from portable_bench.metrics import (  # noqa: E402
    _quality_image_numpy,
    _quality_image_python,
    compute_corpus_quality,
    compute_throughput,
    numpy_version,
    percentile,
    validate_alpha_exact,
    validate_lossless_pixels,
    validate_webp_container,
)
from portable_bench.report import compare_reports, format_report_summary  # noqa: E402
from portable_bench.runner import build_parser, run_benchmark  # noqa: E402
from portable_bench.sysinfo import (  # noqa: E402
    collect_build_info,
    collect_host_info,
    peak_rss_bytes,
    process_cpu_ns,
)


class TestSysinfo(unittest.TestCase):
    def test_host_and_build_info_strict_json(self) -> None:
        qw = locate_and_import_quickwebp()
        pil = detect_pillow()
        host = collect_host_info()
        build = collect_build_info(qw, pil, numpy_version())

        self.assertIn("os_system", host)
        self.assertIn("machine", host)
        self.assertIn("python", host)
        self.assertGreaterEqual(host["pointer_bits"], 32)
        self.assertIn("quickwebp", build)
        self.assertIn("pillow", build)
        # Ensure strict JSON serialization (no NaN/Infinity).
        payload = json.dumps({"host": host, "build": build}, allow_nan=False)
        self.assertIsInstance(payload, str)

    def test_rss_and_cpu_helpers(self) -> None:
        rss, rss_kind, rss_err = peak_rss_bytes()
        if rss is not None:
            self.assertGreater(rss, 0)
            self.assertIsNotNone(rss_kind)
            self.assertIsNone(rss_err)
        else:
            self.assertIsNotNone(rss_err)

        cpu_ns, cpu_kind, cpu_err = process_cpu_ns()
        if cpu_ns is not None:
            self.assertGreaterEqual(cpu_ns, 0)
            self.assertIsNotNone(cpu_kind)
            self.assertIsNone(cpu_err)
        else:
            self.assertIsNotNone(cpu_err)


class TestCorpus(unittest.TestCase):
    def test_synthetic_corpus_deterministic_and_tagged(self) -> None:
        c1 = generate_synthetic_corpus("smoke")
        c2 = generate_synthetic_corpus("smoke")
        self.assertEqual(c1.kind, "synthetic")
        self.assertTrue(c1.synthetic)
        self.assertEqual(c1.manifest_sha256, c2.manifest_sha256)
        self.assertEqual(len(c1.images), 4)
        # Verify hidden RGB under A==0 and odd dimensions are present.
        self.assertTrue(any(img.has_transparent_rgb for img in c1.images))
        self.assertTrue(
            any(img.width % 16 != 0 and img.height % 16 != 0 for img in c1.images)
        )
        for img in c1.images:
            self.assertIs(type(img.rgba), bytes)

    def test_corpus_pack_roundtrip(self) -> None:
        corpus = generate_synthetic_corpus("smoke")
        with tempfile.TemporaryDirectory() as tmp:
            manifest = save_corpus_pack(corpus, Path(tmp))
            loaded = load_corpus_pack(manifest)
            self.assertEqual(len(loaded), len(corpus.images))
            for orig, got in zip(corpus.images, loaded):
                self.assertEqual(orig.name, got.name)
                self.assertEqual((orig.width, orig.height), (got.width, got.height))
                self.assertEqual(orig.rgba, got.rgba)
                self.assertIs(type(got.rgba), bytes)

    def test_pack_loads_one_image_at_a_time_and_checks_hashes(self) -> None:
        corpus = generate_synthetic_corpus("smoke")
        with tempfile.TemporaryDirectory() as tmp:
            manifest = save_corpus_pack(corpus, Path(tmp))
            with patch.object(
                Path, "read_bytes", side_effect=AssertionError("whole pack read")
            ):
                self.assertEqual(load_corpus_pack(manifest), list(corpus.images))
            body = json.loads(manifest.read_text())
            blob = manifest.parent / body["blob_file"]
            with blob.open("r+b") as output:
                output.truncate(blob.stat().st_size - 1)
            with self.assertRaisesRegex(ValueError, "Corrupt packed input"):
                load_corpus_pack(manifest)

    def test_user_corpus_webp_and_skip_without_pillow(self) -> None:
        qw = locate_and_import_quickwebp()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rgba = bytes((i * 31) & 255 for i in range(32 * 24 * 4))
            with QuickWebPAdapter(qw, threads=1) as enc:
                webp_bytes = enc.encode(rgba, 32, 24, mode="fast")
            (root / "sample.webp").write_bytes(webp_bytes)
            (root / "ignored.png").write_bytes(b"not-a-real-png")
            (root / "notes.txt").write_text("hello", encoding="utf-8")

            # Without Pillow: .webp loads cleanly; .png and .txt are honestly skipped.
            user_corpus = load_user_corpus(
                [root], quickwebp_mod=qw, pillow_available=False
            )
            self.assertEqual(user_corpus.kind, "user")
            self.assertFalse(user_corpus.synthetic)
            self.assertEqual(len(user_corpus.images), 1)
            self.assertEqual(user_corpus.images[0].rgba, rgba)
            skipped_names = {s["name"]: s["reason"] for s in user_corpus.skipped_files}
            self.assertIn("ignored.png", skipped_names)
            self.assertIn("Pillow", skipped_names["ignored.png"])
            self.assertIn("notes.txt", skipped_names)


class TestMetrics(unittest.TestCase):
    def test_percentile_and_throughput(self) -> None:
        self.assertAlmostEqual(percentile([10.0, 20.0, 30.0, 40.0], 50.0), 25.0)
        self.assertAlmostEqual(percentile([10.0, 20.0, 30.0, 40.0], 95.0), 38.5)
        self.assertAlmostEqual(percentile([7.5], 95.0), 7.5)

        tp = compute_throughput(1_000_000, 4 * 1024 * 1024, 2, 500.0)
        self.assertAlmostEqual(tp["megapixels_per_sec"], 2.0)
        self.assertAlmostEqual(tp["raw_mib_per_sec"], 8.0)
        self.assertAlmostEqual(tp["images_per_sec"], 4.0)

    def test_validation_catches_hidden_rgb_and_alpha_changes(self) -> None:
        orig = bytes([10, 20, 30, 0, 100, 150, 200, 255])
        self.assertTrue(validate_lossless_pixels(orig, orig)["exact_rgba"])

        # Zeroed RGB under A=0 should fail exact lossless while keeping exact alpha.
        zeroed_hidden = bytes([0, 0, 0, 0, 100, 150, 200, 255])
        res = validate_lossless_pixels(orig, zeroed_hidden)
        self.assertFalse(res["exact_rgba"])
        self.assertTrue(res["exact_alpha"])
        self.assertFalse(res["transparent_rgb_preserved"])

        # Altered alpha should fail alpha check.
        bad_alpha = bytes([10, 20, 30, 1, 100, 150, 200, 255])
        ok, reason = validate_alpha_exact(orig, bad_alpha)
        self.assertFalse(ok)
        self.assertIsNotNone(reason)

    def test_quality_python_and_numpy_match_and_honest_skip(self) -> None:
        w, h = 19, 13  # Non-multiple of 8 to test partial right/bottom SSIM windows.
        ref = bytes(((i * 53 + 17) & 255) for i in range(w * h * 4))
        got = bytearray(ref)
        for idx in range(0, len(got), 4):
            got[idx] = max(0, got[idx] - 3)
            got[idx + 1] = min(255, got[idx + 1] + 2)
        got_b = bytes(got)

        py_sse, py_ssim = _quality_image_python(ref, got_b, w, h)
        if numpy_version() is not None:
            np_sse, np_ssim = _quality_image_numpy(ref, got_b, w, h)
            self.assertEqual(py_sse, np_sse)
            self.assertAlmostEqual(py_ssim, np_ssim, places=9)

        # Disabled quality metrics must report skipped honestly.
        off = compute_corpus_quality([(ref, got_b, w, h)], mode="off")
        self.assertFalse(off["computed"])
        self.assertIsNone(off["rgb_psnr_db"])
        self.assertIsNotNone(off["skipped_reason"])

        # Exact match must not emit Infinity in JSON.
        exact = compute_corpus_quality([(ref, ref, w, h)], mode="full")
        self.assertTrue(exact["computed"])
        self.assertTrue(exact["rgb_exact_match"])
        self.assertIsNone(exact["rgb_psnr_db"])
        self.assertAlmostEqual(exact["luma_ssim"], 1.0, places=6)
        json.dumps(exact, allow_nan=False)


class TestBackendsAndEndToEnd(unittest.TestCase):
    def test_quickwebp_public_api_all_modes(self) -> None:
        qw = locate_and_import_quickwebp()
        w, h = 47, 33
        rgba = bytearray(((i * 97) ^ (i >> 2)) & 255 for i in range(w * h * 4))
        rgba[3] = 0
        rgba[0:3] = b"\x12\x34\x56"
        rgba_bytes = bytes(rgba)

        with QuickWebPAdapter(qw, threads=1) as adapter:
            buf = bytearray(len(rgba_bytes))
            for mode in ("fast", "compact"):
                blob = adapter.encode(rgba_bytes, w, h, mode=mode)
                self.assertTrue(validate_webp_container(blob))
                dw, dh, dec = adapter.decode(blob)
                self.assertEqual((dw, dh), (w, h))
                self.assertEqual(bytes(dec), rgba_bytes)
                self.assertEqual(adapter.decode_into(blob, buf), (w, h))
                self.assertEqual(bytes(buf), rgba_bytes)

            for mode in ("lossy", "lossy-compact"):
                blob = adapter.encode(rgba_bytes, w, h, mode=mode, quality=75)
                self.assertTrue(validate_webp_container(blob))
                dw, dh, dec = adapter.decode(blob)
                self.assertEqual((dw, dh), (w, h))
                self.assertEqual(dec[3::4], rgba_bytes[3::4])

    def test_pillow_adapter_if_installed(self) -> None:
        pil = detect_pillow()
        if not pil["webp_supported"]:
            self.skipTest("Pillow with WebP support is not installed")
        w, h = 32, 24
        rgba = bytearray(((i * 41) & 255) for i in range(w * h * 4))
        rgba[0:4] = b"\xaa\xbb\xcc\x00"
        rgba_bytes = bytes(rgba)
        with PillowAdapter() as adapter:
            blob = adapter.encode(rgba_bytes, w, h, mode="lossless-m0")
            self.assertTrue(validate_webp_container(blob))
            dw, dh, dec = adapter.decode(blob)
            self.assertEqual((dw, dh), (w, h))
            self.assertEqual(dec, rgba_bytes)

    def test_invalid_work_size(self) -> None:
        for option in ("--rounds", "--fixed-jobs", "--max-images"):
            with self.subTest(option=option), self.assertRaises(ValueError):
                run_benchmark(build_parser().parse_args([option, "0"]))

    def test_end_to_end_isolated_runner_and_report_comparison(self) -> None:
        parser = build_parser()
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            out_a = tmp_path / "run_a.json"
            out_b = tmp_path / "run_b.json"

            # Fast end-to-end run exercising encode, decode, decode_into, concurrency,
            # multi-quality, fresh subprocess peak RSS, validation, and honest skip logging.
            args_a = parser.parse_args(
                [
                    "--profile",
                    "smoke",
                    "--qualities",
                    "50,75",
                    "--callers",
                    "1,2",
                    "--fixed-jobs",
                    "5",
                    "--rounds",
                    "2",
                    "--no-pillow",
                    "--quiet",
                    "--scratch-dir",
                    str(tmp_path / "scratch"),
                    "-o",
                    str(out_a),
                ]
            )
            report_a = run_benchmark(args_a)
            out_a.write_text(
                json.dumps(report_a, indent=2, allow_nan=False) + "\n", encoding="utf-8"
            )

            self.assertEqual(report_a["schema_version"], SCHEMA_VERSION)
            self.assertTrue(report_a["corpus"]["synthetic"])
            self.assertEqual(report_a["corpus"]["kind"], "synthetic")
            self.assertTrue(report_a["validation_summary"]["all_passed"])
            self.assertTrue(
                report_a["validation_summary"]["threads_1_vs_auto_identical"]
            )

            # Verify --no-pillow was recorded honestly in skipped.
            skipped_items = {s["item"] for s in report_a["skipped"]}
            self.assertIn("pillow_reference", skipped_items)

            # Verify encode, decode (including decode_into), and concurrency results exist.
            self.assertGreater(len(report_a["results"]["encode"]), 0)
            self.assertGreater(len(report_a["results"]["decode"]), 0)
            self.assertTrue(
                any(
                    r["decode_api"] == "decode_into"
                    for r in report_a["results"]["decode"]
                )
            )
            conc = report_a["results"]["concurrency"]
            self.assertGreater(len(conc), 0)
            # Five jobs is a partial second pass through the image set.
            self.assertEqual(len({r["job_order_sha256"] for r in conc}), 1)
            self.assertEqual(len({r["fixed_total_pixels"] for r in conc}), 1)
            for group in report_a["results"].values():
                for row in group:
                    self.assertEqual(
                        len(row["round_samples_ms"]["wall"]), row["rounds"]
                    )
            for row in report_a["results"]["decode"]:
                self.assertTrue(row["validation"]["matches_verified_rgba"])
            for row in report_a["results"]["encode"]:
                self.assertFalse(row["validation"]["cross_decode_pillow_checked"])
            for row in conc:
                self.assertEqual(row["codec_instances_created"], row["callers"])
                self.assertEqual(row["fixed_jobs"], 5)
                if row["op"] == "decode":
                    self.assertEqual(len(row["streams_sha256"]), 64)
                self.assertTrue(row["validation"]["matches_single_caller"])
                self.assertTrue(row["validation"]["passed"])

            # Verify report summary & comparison CLI work cleanly.
            summary_text = format_report_summary(report_a)
            self.assertIn("SYNTHETIC", summary_text)
            self.assertIn("quickwebp/fast/t1", summary_text)

            # A matching label alone cannot establish equal worker counts.
            report_b = json.loads(out_a.read_text(encoding="utf-8"))
            first = report_b["results"]["encode"][0]
            first["threads"] = 16
            row = next(
                line
                for line in compare_reports(report_a, report_b).splitlines()
                if first["label"] in line
            )
            self.assertIn("n/a", row)

            # Write a second report with a tweaked manifest to test mismatch warning.
            report_b["corpus"]["manifest_sha256"] = "0" * 64
            out_b = out_b.with_suffix(".json.gz")
            out_b.write_bytes(
                gzip.compress(json.dumps(report_b, allow_nan=False).encode())
            )
            cmp_text = compare_reports(report_a, report_b)
            self.assertIn("WARNING: Corpora differ", cmp_text)

            # Smoke test report.py subprocess CLI.
            proc = subprocess.run(
                [sys.executable, str(BENCH_DIR / "report.py"), str(out_a), str(out_b)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertIn("Comparison", proc.stdout)


if __name__ == "__main__":
    unittest.main()
