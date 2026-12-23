"""Regression checks for worker matching. No native build or image data needed."""

import unittest

import analyze
from vp8.summarize import summarize


class ReportTests(unittest.TestCase):
    def test_lossless(self):
        times = {
            "Quick 1": 8,
            "Quick 2": 5,
            "Quick auto": 2,
            "WPD 1": 16,
            "WPD 2": 10,
            "WPD auto": 3,
            "ImageIO": 1,
        }
        trial = {"fast": times}
        rows = [{"typical": trial, "data": [trial] * 3}]
        summary = analyze.compare(rows, ("fast",))
        self.assertEqual(summary["fastest"], "WPD 1")
        self.assertEqual(
            summary["speedup"], {"Quick 1": 2, "Quick 2": 2, "Quick auto": 1.5}
        )
        del times["WPD 2"]
        self.assertNotIn("Quick 2", analyze.compare(rows, ("fast",))["speedup"])

    def test_lossy(self):
        # The fastest entries have either a different budget or wrong pixels.
        samples = {
            "Quick": 4,
            "Quick1": 10,
            "WPD2": 1,
            "WPD": 2,
            "Head": 6,
            "Head1": 12,
            "Google1": 13,
        }
        data = {
            "times": {name: {"ms": [t]} for name, t in samples.items()},
            "different": {"WPD": {}},
        }
        row = {"w": 1, "h": 1, "decode": {"google0": data}}
        report = summarize([{"image": row}], "google0", ["image"])
        self.assertEqual(report["matching"]["fastest"], "Head")
        self.assertEqual(report["matching"]["per_image_ms"], 6)
        self.assertEqual(report["single_worker"]["speedup"], 1.2)
        for key in ("WPD2", "WPD"):
            self.assertNotIn("speedup", report["players"][key])


if __name__ == "__main__":
    unittest.main()
