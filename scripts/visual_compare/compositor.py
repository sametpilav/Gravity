"""Annotated side-by-side comparison PNG compositor (3-panel or 4-panel)."""

from __future__ import annotations

import pathlib
import numpy as np
from PIL import Image, ImageDraw, ImageFont

from . import constants as C
from .metrics import ComparisonMetrics


def _load_ui_font(size: int) -> ImageFont.ImageFont | ImageFont.FreeTypeFont:
    for candidate in (
        r"C:\Windows\Fonts\segoeuib.ttf",
        r"C:\Windows\Fonts\segoeui.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    ):
        try:
            return ImageFont.truetype(candidate, size=size)
        except OSError:
            continue
    return ImageFont.load_default()


def _badge_color(ssim: float) -> tuple[int, int, int]:
    if ssim >= C.SSIM_BAND_EXCELLENT:
        return C.COMPOSITOR_BADGE_GOOD_RGB
    if ssim >= C.SSIM_BAND_GOOD:
        return C.COMPOSITOR_BADGE_WARN_RGB
    return C.COMPOSITOR_BADGE_BAD_RGB


def compose_comparison_image(
    *,
    site_name: str,
    target_label: str,
    reference_label: str,
    gravity_aligned: np.ndarray,
    reference_aligned: np.ndarray,
    heatmap_rgb: np.ndarray,
    metrics: ComparisonMetrics,
    out_path: pathlib.Path,
    ssim_map_rgb: np.ndarray | None = None,
    gravity_render_ms: float | None = None,
    gravity_load_ms: float | None = None,
    reference_wall_ms: float | None = None,
) -> pathlib.Path:
    """Save annotated Gravity | Reference | Δ Heatmap (| SSIM Map) PNG."""
    panels: list[tuple[str, np.ndarray]] = [
        ("Gravity", np.clip(np.round(gravity_aligned), 0, C.SSIM_DYNAMIC_RANGE_L).astype(np.uint8)),
        (reference_label, np.clip(np.round(reference_aligned), 0, C.SSIM_DYNAMIC_RANGE_L).astype(np.uint8)),
        ("Delta Heatmap (SSIM + L-inf)", heatmap_rgb),
    ]
    if ssim_map_rgb is not None:
        panels.append(("SSIM Structural Map", ssim_map_rgb))

    panel_h, panel_w = metrics.height, metrics.width
    num_panels = len(panels)
    gutter = C.COMPOSITOR_GUTTER
    total_w = num_panels * panel_w + (num_panels + 1) * gutter
    total_h = C.COMPOSITOR_HEADER_HEIGHT + C.COMPOSITOR_PANEL_LABEL_HEIGHT + panel_h + gutter

    canvas = Image.new("RGB", (total_w, total_h), C.COMPOSITOR_BG_RGB)
    draw = ImageDraw.Draw(canvas)
    title_font = _load_ui_font(18)
    label_font = _load_ui_font(14)

    # Header bar
    draw.rectangle((0, 0, total_w, C.COMPOSITOR_HEADER_HEIGHT), fill=C.COMPOSITOR_HEADER_BG_RGB)
    psnr_str = "inf" if metrics.psnr_db is None else f"{metrics.psnr_db:.2f} dB"
    mismatch_pct = metrics.mismatch_ratio_tol * 100.0
    header_left = f"{site_name}  ({target_label})  [{metrics.width}x{metrics.height}]"
    draw.text((gutter * 2, 16), header_left, fill=C.COMPOSITOR_TEXT_RGB, font=title_font)

    timing_parts: list[str] = []
    if gravity_render_ms is not None:
        timing_parts.append(f"G render {gravity_render_ms:.1f}ms")
    if gravity_load_ms is not None:
        timing_parts.append(f"G load {gravity_load_ms:.0f}ms")
    if reference_wall_ms is not None:
        timing_parts.append(f"{reference_label} {reference_wall_ms:.0f}ms")
    timing_str = "  |  ".join(timing_parts)

    metrics_str = (
        f"SSIM {metrics.ssim:.4f}   PSNR {psnr_str}   "
        f"Mismatch(>{metrics.channel_tolerance}) {mismatch_pct:.2f}%   "
        f"MAE {metrics.mae:.2f}"
    )
    if timing_str:
        metrics_str += f"   |   {timing_str}"

    badge_col = _badge_color(metrics.ssim)
    text_bbox = draw.textbbox((0, 0), metrics_str, font=title_font)
    tw = text_bbox[2] - text_bbox[0]
    tx = max(gutter * 2, total_w - tw - gutter * 3)
    draw.rounded_rectangle((tx - 12, 11, tx + tw + 12, 44), radius=6, outline=badge_col, width=2)
    draw.text((tx, 16), metrics_str, fill=badge_col, font=title_font)

    # Panels
    y_label = C.COMPOSITOR_HEADER_HEIGHT
    y_img = y_label + C.COMPOSITOR_PANEL_LABEL_HEIGHT
    for idx, (label, arr) in enumerate(panels):
        px = gutter + idx * (panel_w + gutter)
        draw.rectangle((px, y_label, px + panel_w, y_img), fill=C.COMPOSITOR_PANEL_BAR_RGB)
        draw.text((px + 10, y_label + 5), label, fill=C.COMPOSITOR_MUTED_RGB, font=label_font)
        panel_img = Image.fromarray(arr, mode="RGB")
        canvas.paste(panel_img, (px, y_img))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(out_path, format="PNG", optimize=False)
    return out_path
