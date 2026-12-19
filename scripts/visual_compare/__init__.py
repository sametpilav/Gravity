"""Gravity vs Headless Chromium pixel-level visual comparison package."""

from .capture import (
    BrowserCapturePort,
    CaptureResult,
    ChromiumHeadlessCapture,
    GravityCliCapture,
    discover_chromium_binary,
)
from .compositor import compose_comparison_image
from .metrics import ComparisonMetrics, align_rgb_arrays, build_diff_heatmap, build_ssim_map, compute_metrics
from .report import SiteComparisonRecord, write_html_report, write_json_report, write_markdown_report

__all__ = [
    "BrowserCapturePort",
    "CaptureResult",
    "ChromiumHeadlessCapture",
    "ComparisonMetrics",
    "GravityCliCapture",
    "SiteComparisonRecord",
    "align_rgb_arrays",
    "build_diff_heatmap",
    "build_ssim_map",
    "compose_comparison_image",
    "compute_metrics",
    "discover_chromium_binary",
    "write_html_report",
    "write_json_report",
    "write_markdown_report",
]
