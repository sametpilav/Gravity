"""Report emitters for JSON, Markdown, and interactive XSS-safe HTML visual gallery."""

from __future__ import annotations

from dataclasses import dataclass
import datetime
import html
import json
import pathlib
import statistics
from typing import Any

from . import constants as C
from .capture import CaptureResult
from .metrics import ComparisonMetrics


@dataclass(frozen=True)
class SiteComparisonRecord:
    """Aggregated result for one compared site."""

    name: str
    url: str
    is_offline: bool
    ok: bool
    error: str
    gravity: CaptureResult
    reference: CaptureResult
    metrics: ComparisonMetrics | None
    triptych_rel: str
    gravity_rel: str
    reference_rel: str
    heatmap_rel: str

    def to_dict(self) -> dict[str, Any]:
        return {
            "name": self.name,
            "url": self.url,
            "is_offline": self.is_offline,
            "ok": self.ok,
            "error": self.error,
            "metrics": None if self.metrics is None else self.metrics.to_dict(),
            "gravity": {
                "ok": self.gravity.ok,
                "exit_code": self.gravity.exit_code,
                "wall_ms": round(self.gravity.wall_ms, 2),
                "load_ms": self.gravity.load_ms,
                "render_ms": self.gravity.render_ms,
                "dom_nodes": self.gravity.dom_nodes,
                "display_commands": self.gravity.display_commands,
                "js_error": self.gravity.js_error,
                "error": self.gravity.error,
            },
            "reference": {
                "engine": self.reference.engine,
                "ok": self.reference.ok,
                "exit_code": self.reference.exit_code,
                "wall_ms": round(self.reference.wall_ms, 2),
                "error": self.reference.error,
            },
            "artifacts": {
                "triptych": self.triptych_rel,
                "gravity": self.gravity_rel,
                "reference": self.reference_rel,
                "heatmap": self.heatmap_rel,
            },
        }


def _summary_stats(records: list[SiteComparisonRecord]) -> dict[str, Any]:
    ssims = [r.metrics.ssim for r in records if r.ok and r.metrics is not None]
    mismatches = [r.metrics.mismatch_ratio_tol for r in records if r.ok and r.metrics is not None]
    return {
        "total_sites": len(records),
        "compared_ok": len(ssims),
        "failed_sites": len(records) - len(ssims),
        "mean_ssim": None if not ssims else round(statistics.fmean(ssims), 6),
        "median_ssim": None if not ssims else round(statistics.median(ssims), 6),
        "min_ssim": None if not ssims else round(min(ssims), 6),
        "max_ssim": None if not ssims else round(max(ssims), 6),
        "mean_mismatch_tol": None if not mismatches else round(statistics.fmean(mismatches), 6),
    }


def write_json_report(
    out_path: pathlib.Path,
    *,
    reference_browser: str,
    reference_version: str,
    viewport_width: int,
    viewport_height: int,
    dark: bool,
    records: list[SiteComparisonRecord],
) -> pathlib.Path:
    payload = {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "reference_browser": reference_browser,
        "reference_version": reference_version,
        "viewport": {"width": viewport_width, "height": viewport_height},
        "color_scheme": "dark" if dark else "light",
        "summary": _summary_stats(records),
        "sites": [r.to_dict() for r in records],
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(payload, indent=2, ensure_ascii=False), encoding="utf-8")
    return out_path


def _band_label(ssim: float) -> str:
    if ssim >= C.SSIM_BAND_EXCELLENT:
        return "EXCELLENT"
    if ssim >= C.SSIM_BAND_GOOD:
        return "GOOD"
    if ssim >= C.SSIM_BAND_FAIR:
        return "FAIR"
    return "DIVERGENT"


def write_markdown_report(
    out_path: pathlib.Path,
    *,
    reference_browser: str,
    reference_version: str,
    viewport_width: int,
    viewport_height: int,
    records: list[SiteComparisonRecord],
) -> pathlib.Path:
    stats = _summary_stats(records)
    lines = [
        f"# Gravity vs {reference_browser.title()} — Pixel Comparison Report",
        "",
        f"- **Reference:** `{reference_version}`",
        f"- **Viewport:** `{viewport_width}x{viewport_height}` (`DPR=1`)",
        f"- **Compared:** `{stats['compared_ok']} / {stats['total_sites']}`",
    ]
    if stats["mean_ssim"] is not None:
        lines.append(
            f"- **Mean SSIM:** `{stats['mean_ssim']:.4f}`  |  "
            f"**Median SSIM:** `{stats['median_ssim']:.4f}`  |  "
            f"**Min/Max:** `{stats['min_ssim']:.4f}` / `{stats['max_ssim']:.4f}`"
        )
    lines.extend([
        "",
        "| Site | Band | SSIM | PSNR (dB) | Mismatch (tol) | Mismatch (0) | MAE | G render | G load | Triptych |",
        "| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |",
    ])
    ordered = sorted(
        records,
        key=lambda r: (0, r.metrics.ssim) if (r.ok and r.metrics is not None) else (1, -1.0),
    )
    for r in ordered:
        if r.ok and r.metrics is not None:
            m = r.metrics
            psnr = "inf" if m.psnr_db is None else f"{m.psnr_db:.2f}"
            g_ren = "-" if r.gravity.render_ms is None else f"{r.gravity.render_ms:.2f} ms"
            g_load = "-" if r.gravity.load_ms is None else f"{r.gravity.load_ms:.0f} ms"
            lines.append(
                f"| `{r.name}` | {_band_label(m.ssim)} | `{m.ssim:.4f}` | `{psnr}` | "
                f"`{m.mismatch_ratio_tol * 100:.2f}%` | `{m.mismatch_ratio_strict * 100:.2f}%` | "
                f"`{m.mae:.2f}` | `{g_ren}` | `{g_load}` | [triptych]({r.triptych_rel}) |"
            )
        else:
            err_clean = r.error.replace("|", "/").replace("\n", " ")[:80]
            lines.append(f"| `{r.name}` | FAIL | - | - | - | - | - | - | - | `{err_clean}` |")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return out_path


def _badge_css_class(ssim: float) -> str:
    if ssim >= C.SSIM_BAND_EXCELLENT:
        return "good"
    if ssim >= C.SSIM_BAND_GOOD:
        return "warn"
    return "bad"


def write_html_report(
    out_path: pathlib.Path,
    *,
    reference_browser: str,
    reference_version: str,
    viewport_width: int,
    viewport_height: int,
    records: list[SiteComparisonRecord],
) -> pathlib.Path:
    stats = _summary_stats(records)
    ref_title = html.escape(reference_browser.title())
    ref_ver = html.escape(reference_version)

    cards_html: list[str] = []
    ordered = sorted(
        records,
        key=lambda r: (0, r.metrics.ssim) if (r.ok and r.metrics is not None) else (1, -1.0),
    )
    for idx, r in enumerate(ordered):
        sname = html.escape(r.name)
        surl = html.escape(r.url)
        if not r.ok or r.metrics is None:
            serr = html.escape(r.error or "Capture failed")
            cards_html.append(
                f'<section class="card failed"><div class="card-hd"><h2>{sname}</h2>'
                f'<span class="badge bad">FAIL</span></div>'
                f'<p class="url">{surl}</p><pre class="err">{serr}</pre></section>'
            )
            continue

        m = r.metrics
        bcls = _badge_css_class(m.ssim)
        psnr = "&infin;" if m.psnr_db is None else f"{m.psnr_db:.2f} dB"
        trip = html.escape(r.triptych_rel, quote=True)
        grav = html.escape(r.gravity_rel, quote=True)
        ref = html.escape(r.reference_rel, quote=True)
        js_note = (
            f'<div class="js-err">JS: {html.escape(r.gravity.js_error)}</div>'
            if r.gravity.js_error
            else ""
        )
        cards_html.append(
            f'<section class="card">'
            f'<div class="card-hd"><div><h2>{sname}</h2><p class="url">{surl}</p></div>'
            f'<span class="badge {bcls}">SSIM {m.ssim:.4f}</span></div>'
            f'<div class="stats">'
            f'<span>L: <b>{m.ssim_luminance:.4f}</b></span>'
            f'<span>C: <b>{m.ssim_contrast:.4f}</b></span>'
            f'<span>S: <b>{m.ssim_structure:.4f}</b></span>'
            f'<span>PSNR: <b>{psnr}</b></span>'
            f'<span>Mismatch(&gt;{m.channel_tolerance}): <b>{m.mismatch_ratio_tol * 100:.2f}%</b></span>'
            f'<span>MAE: <b>{m.mae:.2f}</b></span>'
            f'</div>'
            f'{js_note}'
            f'<div class="split-wrap" data-idx="{idx}">'
            f'<img class="base" src="{ref}" alt="{sname} {ref_title}" loading="lazy">'
            f'<div class="overlay" style="width:50%"><img src="{grav}" alt="{sname} Gravity" loading="lazy"></div>'
            f'<div class="divider" style="left:50%"></div>'
            f'<input class="slider" type="range" min="0" max="100" value="50" aria-label="Split compare {sname}">'
            f'<span class="lbl l">Gravity</span><span class="lbl r">{ref_title}</span>'
            f'</div>'
            f'<details class="trip"><summary>Triptych &amp; Heatmap ({sname})</summary>'
            f'<a href="{trip}" target="_blank" rel="noopener"><img src="{trip}" alt="{sname} triptych" loading="lazy"></a>'
            f'</details>'
            f'</section>'
        )

    mean_ssim_s = "-" if stats["mean_ssim"] is None else f"{stats['mean_ssim']:.4f}"
    med_ssim_s = "-" if stats["median_ssim"] is None else f"{stats['median_ssim']:.4f}"
    doc = f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Gravity vs {ref_title} Visual Comparison</title>
<style>
  :root {{ color-scheme: dark; }}
  * {{ box-sizing: border-box; }}
  body {{ margin: 0; font-family: system-ui, -apple-system, Segoe UI, sans-serif; background: #0f172a; color: #e2e8f0; }}
  header {{ padding: 24px 32px; background: #0b1120; border-bottom: 1px solid #1e293b; }}
  header h1 {{ margin: 0 0 6px; font-size: 22px; }}
  header p {{ margin: 0; color: #94a3b8; font-size: 13px; }}
  .kpi {{ display: flex; gap: 16px; margin-top: 14px; flex-wrap: wrap; }}
  .kpi div {{ background: #1e293b; padding: 8px 14px; border-radius: 8px; font-size: 13px; }}
  main {{ max-width: 1360px; margin: 24px auto; padding: 0 24px 48px; display: grid; gap: 24px; }}
  .card {{ background: #111827; border: 1px solid #1f2937; border-radius: 12px; padding: 18px; }}
  .card-hd {{ display: flex; justify-content: space-between; align-items: flex-start; gap: 12px; }}
  .card-hd h2 {{ margin: 0; font-size: 18px; }}
  .url {{ margin: 2px 0 0; color: #64748b; font-size: 12px; word-break: break-all; }}
  .badge {{ padding: 5px 12px; border-radius: 999px; font-weight: 700; font-size: 13px; white-space: nowrap; }}
  .badge.good {{ background: rgba(34,197,94,.16); color: #4ade80; border: 1px solid #22c55e; }}
  .badge.warn {{ background: rgba(245,158,11,.16); color: #fbbf24; border: 1px solid #f59e0b; }}
  .badge.bad  {{ background: rgba(239,68,68,.16); color: #f87171; border: 1px solid #ef4444; }}
  .stats {{ display: flex; gap: 16px; flex-wrap: wrap; margin: 12px 0; font-size: 12px; color: #cbd5e1; }}
  .js-err {{ background: rgba(239,68,68,.12); border: 1px solid rgba(239,68,68,.4); color: #fca5a5; padding: 6px 10px; border-radius: 6px; font-size: 12px; margin-bottom: 10px; }}
  .split-wrap {{ position: relative; width: 100%; overflow: hidden; border-radius: 8px; border: 1px solid #334155; background: #fff; }}
  .split-wrap img.base {{ display: block; width: 100%; height: auto; }}
  .split-wrap .overlay {{ position: absolute; inset: 0 auto 0 0; overflow: hidden; }}
  .split-wrap .overlay img {{ display: block; width: {viewport_width}px; max-width: none; height: auto; }}
  .split-wrap .divider {{ position: absolute; top: 0; bottom: 0; width: 2px; background: #38bdf8; pointer-events: none; }}
  .split-wrap .slider {{ position: absolute; inset: 0; width: 100%; height: 100%; margin: 0; opacity: 0; cursor: ew-resize; }}
  .split-wrap .lbl {{ position: absolute; top: 8px; padding: 3px 8px; border-radius: 4px; font-size: 11px; font-weight: 700; background: rgba(15,23,42,.82); color: #f8fafc; pointer-events: none; }}
  .split-wrap .lbl.l {{ left: 8px; }}
  .split-wrap .lbl.r {{ right: 8px; }}
  details.trip {{ margin-top: 12px; }}
  details.trip summary {{ cursor: pointer; font-size: 13px; color: #93c5fd; margin-bottom: 8px; }}
  details.trip img {{ width: 100%; height: auto; border-radius: 6px; border: 1px solid #334155; }}
  pre.err {{ background: #1e293b; padding: 10px; border-radius: 6px; color: #fca5a5; overflow-x: auto; font-size: 12px; }}
</style>
</head>
<body>
<header>
  <h1>Gravity vs {ref_title} — Pixel Comparison Gallery</h1>
  <p>Reference: {ref_ver} &middot; Viewport: {viewport_width}&times;{viewport_height} (DPR=1) &middot; Drag across any preview to compare Gravity (left) vs {ref_title} (right)</p>
  <div class="kpi">
    <div>Compared: <b>{stats['compared_ok']} / {stats['total_sites']}</b></div>
    <div>Mean SSIM: <b>{mean_ssim_s}</b></div>
    <div>Median SSIM: <b>{med_ssim_s}</b></div>
  </div>
</header>
<main>
{"".join(cards_html)}
</main>
<script>
  function syncOverlayWidths() {{
    document.querySelectorAll('.split-wrap').forEach(w => {{
      const base = w.querySelector('img.base');
      const ovImg = w.querySelector('.overlay img');
      if (base && ovImg) ovImg.style.width = base.getBoundingClientRect().width + 'px';
    }});
  }}
  document.querySelectorAll('.split-wrap .slider').forEach(sl => {{
    sl.addEventListener('input', e => {{
      const wrap = e.target.closest('.split-wrap');
      const pct = e.target.value + '%';
      wrap.querySelector('.overlay').style.width = pct;
      wrap.querySelector('.divider').style.left = pct;
    }});
  }});
  window.addEventListener('resize', syncOverlayWidths);
  window.addEventListener('load', syncOverlayWidths);
  setTimeout(syncOverlayWidths, 150);
</script>
</body>
</html>
"""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(doc, encoding="utf-8")
    return out_path
