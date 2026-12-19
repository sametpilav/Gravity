from __future__ import annotations

import pathlib
import sys
import tempfile
import unittest

SCRIPTS_DIR = pathlib.Path(__file__).resolve().parents[2] / "scripts"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import fetch_specs  # noqa: E402
import update_spec_progress as usp  # noqa: E402


class SpecProgressTests(unittest.TestCase):
    def test_tracked_suites_match_fetch_specs_paths(self) -> None:
        fetch_set = set(fetch_specs.WPT_SPARSE_PATHS)
        tracked_set = {s.rel_path for s in usp.TRACKED_WPT_SUITES}
        self.assertTrue(
            tracked_set.issubset(fetch_set),
            f"Tracked suites missing from fetch_specs.WPT_SPARSE_PATHS: {tracked_set - fetch_set}",
        )

    def test_classify_wpt_file_kinds(self) -> None:
        self.assertIsNone(usp.classify_wpt_file("foo-ref.html", "<link rel=match href=a>"))
        self.assertIsNone(usp.classify_wpt_file("bar-notref.svg", ""))
        self.assertEqual(usp.classify_wpt_file("a.html", '<link rel="match" href="a-ref.html">'), "reftest")
        self.assertEqual(usp.classify_wpt_file("b.html", '<link rel=mismatch href="b-ref.html">'), "reftest")
        self.assertEqual(usp.classify_wpt_file("c.html", '<script src="/resources/testharness.js"></script>'), "testharness")
        self.assertEqual(usp.classify_wpt_file("d.svg", "<svg></svg>"), "other")

    def test_inventory_skips_support_and_reference_dirs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            wpt = pathlib.Path(tmp)
            suite = wpt / "svg"
            (suite / "support").mkdir(parents=True)
            (suite / "reference").mkdir(parents=True)
            (suite / "t1.html").write_text('<link rel="match" href="reference/t1-ref.html">', encoding="utf-8")
            (suite / "t2.html").write_text('<script src="/resources/testharness.js"></script>', encoding="utf-8")
            (suite / "t3.svg").write_text("<svg></svg>", encoding="utf-8")
            (suite / "support" / "helper.html").write_text("<p>ignore</p>", encoding="utf-8")
            (suite / "reference" / "t1-ref.html").write_text("<p>ignore</p>", encoding="utf-8")

            inv = usp.inventory_wpt_suites(wpt, (usp.SuiteSpec("svg", "SVG 2", "test"),))
            self.assertEqual(len(inv), 1)
            self.assertTrue(inv[0].exists)
            self.assertEqual(inv[0].total_files, 3)
            self.assertEqual(inv[0].reftest_count, 1)
            self.assertEqual(inv[0].testharness_count, 1)
            self.assertEqual(inv[0].other_count, 1)

    def test_parse_conformance_metrics(self) -> None:
        sample = """
[tokenizer-conformance] tokens: 7046 / 7046 passed; error-codes: 7046 / 7046 passed; line-col: 2779 / 2779; streaming: 7030 / 7030; xmlViolation: 4 / 4
[wpt-tree-conformance] 1973 / 1973 passed
[wpt-url-conformance] 915 / 915 passed (100.0%)
[wpt-css-reftest] css-flexbox    120 / 120 passed (pool=120, 42.0 ms)
[wpt-css-reftests] total full-pool: 1330 / 1330 passed (100.0%, pool=1330, 1705.8 ms)
[wpt-svg-reftest] shapes                   24 /   29 passed ( 82.8%)
[wpt-svg-reftests] total: 388 / 712 passed (54.49%, non_blank=286 [40.17%], blank=102, 1300.0 ms, 28 workers)
[wpt-testharness] dom       599 /  600 files  ( 4200 /  4205 subtests) | core: 599/600 (99.83%) files
[wpt-testharness] TOTAL    2700 / 2720 files  (15000 / 15100 subtests) | core: 2700/2720 files
"""
        parsed = usp.parse_conformance_metrics(sample)
        by_label = {m.label: (m.passed, m.total) for m in parsed}
        self.assertEqual(by_label["tokens"], (7046, 7046))
        self.assertEqual(by_label["line-col"], (2779, 2779))
        self.assertEqual(by_label["wpt-tree-conformance"], (1973, 1973))
        self.assertEqual(by_label["wpt-url-conformance"], (915, 915))
        self.assertEqual(by_label["wpt-css-reftests"], (1330, 1330))
        self.assertEqual(by_label["reftest:css-flexbox"], (120, 120))
        self.assertEqual(by_label["svg:shapes"], (24, 29))
        self.assertEqual(by_label["wpt-svg-reftests (non-blank)"], (286, 712))
        self.assertEqual(by_label["wpt-svg-reftests (raw)"], (388, 712))
        self.assertEqual(by_label["dom (files)"], (599, 600))
        self.assertEqual(by_label["dom (subtests)"], (4200, 4205))
        self.assertEqual(by_label["TOTAL (files)"], (2700, 2720))

    def test_render_preserves_history_rows(self) -> None:
        first_md = usp.render_progress_markdown(
            timestamp_utc="2026-12-19 20:00",
            gravity_rev="abc1234",
            wpt_rev="55076cd3",
            suites=[usp.SuiteInventory("svg", "SVG 2", "w3c", True, 10, 4, 5, 1)],
            metrics=[usp.MetricResult("URL / IDNA", "wpt-url-conformance", 915, 915)],
            runner_notes=[],
            visual_report=None,
            history_rows=[],
            label="baseline",
        )
        prior_rows = usp.extract_history_rows(first_md)
        self.assertEqual(len(prior_rows), 1)
        second_md = usp.render_progress_markdown(
            timestamp_utc="2026-12-20 10:00",
            gravity_rev="def5678",
            wpt_rev="55076cd3",
            suites=[usp.SuiteInventory("svg", "SVG 2", "w3c", True, 10, 4, 5, 1)],
            metrics=[usp.MetricResult("URL / IDNA", "wpt-url-conformance", 915, 915)],
            runner_notes=[],
            visual_report={
                "reference_browser": "chrome",
                "reference_version": "Google Chrome 159",
                "viewport": {"width": 1280, "height": 720},
                "summary": {"compared_ok": 8, "total_sites": 10, "mean_ssim": 0.6855, "median_ssim": 0.7322},
                "sites": [
                    {
                        "name": "lua",
                        "ok": True,
                        "metrics": {"ssim": 0.9443, "psnr_db": 21.36, "mismatch_ratio_tol": 0.1909, "mae": 3.87},
                        "gravity": {"render_ms": 5.58, "load_ms": 3619.0},
                    },
                    {"name": "cern", "ok": False, "error": "ERR_BLOCKED_BY_CLIENT"},
                ],
            },
            history_rows=prior_rows,
            label="faz-36",
        )
        self.assertEqual(len(usp.extract_history_rows(second_md)), 2)
        self.assertIn("baseline", second_md)
        self.assertIn("faz-36", second_md)
        self.assertIn("68.55%", second_md)
        self.assertIn("`8 / 10`", second_md)
        self.assertIn("`19.09%`", second_md)
        self.assertIn("EXCELLENT", second_md)
        self.assertIn("ERR_BLOCKED_BY_CLIENT", second_md)
        self.assertEqual(usp.make_progress_bar(0.0, 10), "░░░░░░░░░░")
        self.assertEqual(usp.make_progress_bar(50.0, 10), "█████░░░░░")
        self.assertEqual(usp.make_progress_bar(100.0, 10), "██████████")

    def test_delta_formatting_between_snapshots(self) -> None:
        m1 = [
            usp.MetricResult("WPT Testharness", "TOTAL (files)", 3000, 5000),
            usp.MetricResult("WPT Testharness", "TOTAL (subtests)", 100000, 200000),
        ]
        m2 = [
            usp.MetricResult("WPT Testharness", "TOTAL (files)", 3500, 5000),
            usp.MetricResult("WPT Testharness", "TOTAL (subtests)", 120000, 200000),
        ]
        vr1 = {"summary": {"compared_ok": 8, "total_sites": 10, "mean_ssim": 0.60}, "sites": []}
        vr2 = {"summary": {"compared_ok": 8, "total_sites": 10, "mean_ssim": 0.725}, "sites": []}
        md1 = usp.render_progress_markdown(
            timestamp_utc="2026-12-19 20:00", gravity_rev="aaa", wpt_rev="wpt",
            suites=[usp.SuiteInventory("svg", "SVG 2", "w3c", True, 10, 4, 5, 1)],
            metrics=m1, runner_notes=[], visual_report=vr1, history_rows=[], label="s1",
        )
        md2 = usp.render_progress_markdown(
            timestamp_utc="2026-12-20 20:00", gravity_rev="bbb", wpt_rev="wpt",
            suites=[usp.SuiteInventory("svg", "SVG 2", "w3c", True, 10, 4, 5, 1)],
            metrics=m2, runner_notes=[], visual_report=vr2,
            history_rows=usp.extract_history_rows(md1), label="s2",
        )
        self.assertIn("Δth +10.00%", md2)
        self.assertIn("ΔSSIM +12.50%", md2)


if __name__ == "__main__":
    unittest.main()
