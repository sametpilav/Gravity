"""Unit tests for scripts/visual_compare (SSIM, PSNR, compositor, reports, manifest)."""

from __future__ import annotations

import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock
import numpy as np
from PIL import Image

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "scripts"))

from visual_compare import (  # noqa: E402
    CaptureResult,
    SiteComparisonRecord,
    align_rgb_arrays,
    build_diff_heatmap,
    build_ssim_map,
    compose_comparison_image,
    compute_metrics,
    discover_chromium_binary,
    write_html_report,
    write_json_report,
    write_markdown_report,
)
from visual_compare import constants as C  # noqa: E402
from visual_compare.metrics import rgb_to_luma_bt709  # noqa: E402


def _make_pattern(h: int = 64, w: int = 96) -> np.ndarray:
    rng = np.random.default_rng(42)
    yy, xx = np.mgrid[0:h, 0:w]
    arr = np.zeros((h, w, 3), dtype=np.uint8)
    arr[:, :, 0] = ((xx * 255) // max(1, w - 1)).astype(np.uint8)
    arr[:, :, 1] = ((yy * 255) // max(1, h - 1)).astype(np.uint8)
    arr[:, :, 2] = rng.integers(0, 256, size=(h, w), dtype=np.uint8)
    return arr


class VisualCompareTests(unittest.TestCase):
    def test_identical_images_return_exact_identity(self) -> None:
        img = _make_pattern()
        m, _, _, ssim_map, _ = compute_metrics(img, img)
        self.assertTrue(m.exact_match)
        self.assertFalse(m.size_mismatch)
        self.assertAlmostEqual(m.ssim, 1.0, places=6)
        self.assertAlmostEqual(m.ssim_luminance, 1.0, places=6)
        self.assertAlmostEqual(m.ssim_contrast, 1.0, places=6)
        self.assertAlmostEqual(m.ssim_structure, 1.0, places=6)
        self.assertIsNone(m.psnr_db)
        self.assertEqual(m.mae, 0.0)
        self.assertEqual(m.rmse, 0.0)
        self.assertEqual(m.mismatch_ratio_strict, 0.0)
        self.assertEqual(m.mismatch_ratio_tol, 0.0)
        self.assertEqual(ssim_map.shape, (img.shape[0], img.shape[1]))

    def test_ssim_symmetry_bounds_and_monotonic_degradation(self) -> None:
        base = _make_pattern()
        mild = np.clip(base.astype(np.int16) + 12, 0, 255).astype(np.uint8)
        heavy = np.clip(base.astype(np.int16) + 80, 0, 255).astype(np.uint8)
        inverted = (255 - base).astype(np.uint8)

        m_ab, *_ = compute_metrics(base, mild)
        m_ba, *_ = compute_metrics(mild, base)
        m_heavy, *_ = compute_metrics(base, heavy)
        m_inv, *_ = compute_metrics(base, inverted)

        self.assertAlmostEqual(m_ab.ssim, m_ba.ssim, places=9)
        self.assertGreaterEqual(m_inv.ssim, -1.0)
        self.assertLessEqual(m_ab.ssim, 1.0)
        self.assertGreater(m_ab.ssim, m_heavy.ssim)
        self.assertGreater(m_heavy.ssim, m_inv.ssim)
        self.assertIsNotNone(m_ab.psnr_db)
        self.assertGreater(m_ab.psnr_db, m_heavy.psnr_db)

    def test_bt709_luma_weights(self) -> None:
        pure_r = np.array([[[255.0, 0.0, 0.0]]], dtype=np.float64)
        pure_g = np.array([[[0.0, 255.0, 0.0]]], dtype=np.float64)
        pure_b = np.array([[[0.0, 0.0, 255.0]]], dtype=np.float64)
        self.assertAlmostEqual(float(rgb_to_luma_bt709(pure_r)[0, 0]), 255.0 * C.LUMA_R, places=6)
        self.assertAlmostEqual(float(rgb_to_luma_bt709(pure_g)[0, 0]), 255.0 * C.LUMA_G, places=6)
        self.assertAlmostEqual(float(rgb_to_luma_bt709(pure_b)[0, 0]), 255.0 * C.LUMA_B, places=6)

    def test_align_rgb_pads_without_resampling(self) -> None:
        a = np.zeros((30, 40, 3), dtype=np.uint8)
        b = np.zeros((50, 60, 3), dtype=np.uint8)
        ca, cb, mismatched = align_rgb_arrays(a, b)
        self.assertTrue(mismatched)
        self.assertEqual(ca.shape, (50, 60, 3))
        self.assertEqual(cb.shape, (50, 60, 3))
        self.assertEqual(float(ca[49, 59, 0]), float(C.CANVAS_PAD_VALUE))
        self.assertEqual(float(ca[0, 0, 0]), 0.0)

    def test_compositor_outputs_3_and_4_panel_dimensions(self) -> None:
        a = _make_pattern(48, 80)
        b = np.clip(a.astype(np.int16) + 20, 0, 255).astype(np.uint8)
        m, ca, cb, ssim_map, _ = compute_metrics(a, b)
        heat = build_diff_heatmap(ca, cb, ssim_map)
        svis = build_ssim_map(ssim_map)
        self.assertEqual(heat.dtype, np.uint8)
        self.assertEqual(svis.dtype, np.uint8)

        with tempfile.TemporaryDirectory() as tmp:
            p3 = pathlib.Path(tmp) / "trip3.png"
            compose_comparison_image(
                site_name="demo", target_label="https://demo.test", reference_label="Chrome",
                gravity_aligned=ca, reference_aligned=cb, heatmap_rgb=heat,
                metrics=m, out_path=p3,
            )
            with Image.open(p3) as im3:
                self.assertEqual(im3.size[0], 3 * 80 + 4 * C.COMPOSITOR_GUTTER)
                self.assertEqual(
                    im3.size[1],
                    C.COMPOSITOR_HEADER_HEIGHT + C.COMPOSITOR_PANEL_LABEL_HEIGHT + 48 + C.COMPOSITOR_GUTTER,
                )

            p4 = pathlib.Path(tmp) / "trip4.png"
            compose_comparison_image(
                site_name="demo", target_label="https://demo.test", reference_label="Chrome",
                gravity_aligned=ca, reference_aligned=cb, heatmap_rgb=heat,
                ssim_map_rgb=svis, metrics=m, out_path=p4,
            )
            with Image.open(p4) as im4:
                self.assertEqual(im4.size[0], 4 * 80 + 5 * C.COMPOSITOR_GUTTER)

    def test_reports_escape_xss_and_write_valid_schemas(self) -> None:
        a = _make_pattern(32, 48)
        m, *_ = compute_metrics(a, a)
        g_cap = CaptureResult("gravity", True, "g.png", 12.0, 0, js_error="<script>alert(1)</script>")
        r_cap = CaptureResult("chrome", True, "c.png", 150.0, 0)
        rec = SiteComparisonRecord(
            name='site<img src=x onerror=1>', url="https://a.test/?x=<b>",
            is_offline=False, ok=True, error="", gravity=g_cap, reference=r_cap,
            metrics=m, triptych_rel="s/t.png", gravity_rel="s/g.png",
            reference_rel="s/c.png", heatmap_rel="s/h.png",
        )
        with tempfile.TemporaryDirectory() as tmp:
            td = pathlib.Path(tmp)
            jp = write_json_report(
                td / "report.json", reference_browser="chrome", reference_version="Chrome 130",
                viewport_width=1280, viewport_height=720, dark=False, records=[rec],
            )
            mp = write_markdown_report(
                td / "report.md", reference_browser="chrome", reference_version="Chrome 130",
                viewport_width=1280, viewport_height=720, records=[rec],
            )
            hp = write_html_report(
                td / "report.html", reference_browser="chrome", reference_version="Chrome 130",
                viewport_width=1280, viewport_height=720, records=[rec],
            )
            data = json.loads(jp.read_text(encoding="utf-8"))
            self.assertEqual(data["summary"]["compared_ok"], 1)
            self.assertAlmostEqual(data["summary"]["mean_ssim"], 1.0, places=6)
            self.assertIn("EXCELLENT", mp.read_text(encoding="utf-8"))
            html_txt = hp.read_text(encoding="utf-8")
            self.assertNotIn("<script>alert(1)</script>", html_txt)
            self.assertNotIn("<img src=x onerror=1>", html_txt)
            self.assertIn("&lt;script&gt;alert(1)&lt;/script&gt;", html_txt)

    def test_manifest_has_10_unique_live_sites_and_no_volatile_entries(self) -> None:
        manifest = json.loads((REPO_ROOT / C.DEFAULT_SITES_MANIFEST).read_text(encoding="utf-8"))
        sites = manifest["sites"]
        names = [s["name"] for s in sites]
        self.assertEqual(len(names), len(set(names)))
        live = [s for s in sites if not s.get("offline", False)]
        self.assertEqual(len(live), 10)
        for forbidden in ("gnu", "hn", "lobsters"):
            self.assertNotIn(forbidden, names)

    def test_discover_chromium_invalid_selector_and_chrome_priority(self) -> None:
        with self.assertRaises(ValueError):
            discover_chromium_binary("safari")
        with mock.patch("os.path.isfile", side_effect=lambda p: "chrome" in p.lower()):
            kind, path = discover_chromium_binary("auto")
            self.assertEqual(kind, "chrome")
            self.assertIn("chrome", path.lower())


if __name__ == "__main__":
    unittest.main()
