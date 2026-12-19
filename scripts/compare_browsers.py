#!/usr/bin/env python3
"""Compare Gravity renders against Headless Chrome/Edge with SSIM, PSNR & Δ heatmaps."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import datetime
import json
import pathlib
import sys
import numpy as np
from PIL import Image

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from visual_compare import (  # noqa: E402
    ChromiumHeadlessCapture,
    GravityCliCapture,
    SiteComparisonRecord,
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
from visual_compare.capture import probe_browser_version  # noqa: E402


def load_site_entries(manifest_path: pathlib.Path, *, include_offline: bool, name_filter: set[str] | None) -> list[dict[str, object]]:
    raw = json.loads(manifest_path.read_text(encoding="utf-8"))
    sites = raw.get("sites", [])
    if not isinstance(sites, list):
        raise ValueError("Manifest 'sites' field must be a list")
    selected: list[dict[str, object]] = []
    for entry in sites:
        name = str(entry["name"])
        is_offline = bool(entry.get("offline", False))
        if is_offline and not include_offline:
            continue
        if name_filter and name not in name_filter:
            continue
        selected.append(entry)
    return selected


def _resolve_gravity_cli(explicit: str | None) -> pathlib.Path:
    if explicit:
        p = pathlib.Path(explicit)
    elif sys.platform == "win32":
        p = REPO_ROOT / C.DEFAULT_GRAVITY_CLI_WINDOWS
    else:
        p = REPO_ROOT / C.DEFAULT_GRAVITY_CLI_POSIX
    if not p.is_file():
        raise FileNotFoundError(f"gravity_cli binary not found: {p}")
    return p.resolve()


def _load_rgb(path: pathlib.Path) -> np.ndarray:
    with Image.open(path) as img:
        return np.asarray(img.convert("RGB"), dtype=np.uint8)


def compare_single_site(
    entry: dict[str, object],
    *,
    gravity_cap: GravityCliCapture,
    ref_cap: ChromiumHeadlessCapture,
    out_dir: pathlib.Path,
    width: int,
    height: int,
    dark: bool,
    scrollbars: bool,
    timeout_s: int,
    tolerance: int,
    include_ssim_map: bool,
) -> SiteComparisonRecord:
    name = str(entry["name"])
    is_offline = bool(entry.get("offline", False))
    raw_target = str(entry["url"])
    target = str((REPO_ROOT / raw_target).resolve()) if is_offline else raw_target

    site_dir = out_dir / name
    g_png = site_dir / "gravity.png"
    r_png = site_dir / f"{ref_cap.engine_label}.png"
    h_png = site_dir / "heatmap.png"
    t_png = site_dir / "triptych.png"

    g_res = gravity_cap.capture(
        target=target, is_file=is_offline, out_png=g_png,
        width=width, height=height, dark=dark, scrollbars=scrollbars, timeout_s=timeout_s,
    )
    r_res = ref_cap.capture(
        target=target, is_file=is_offline, out_png=r_png,
        width=width, height=height, dark=dark, scrollbars=scrollbars, timeout_s=timeout_s,
    )

    if not g_res.ok or not r_res.ok:
        err_parts = []
        if not g_res.ok:
            err_parts.append(f"gravity: {g_res.error}")
        if not r_res.ok:
            err_parts.append(f"{ref_cap.engine_label}: {r_res.error}")
        return SiteComparisonRecord(
            name=name, url=raw_target, is_offline=is_offline, ok=False,
            error="; ".join(err_parts), gravity=g_res, reference=r_res, metrics=None,
            triptych_rel="", gravity_rel="", reference_rel="", heatmap_rel="",
        )

    g_rgb = _load_rgb(g_png)
    r_rgb = _load_rgb(r_png)
    metrics, aligned_g, aligned_r, ssim_map, _ = compute_metrics(g_rgb, r_rgb, channel_tolerance=tolerance)
    heatmap = build_diff_heatmap(aligned_g, aligned_r, ssim_map)
    Image.fromarray(heatmap, mode="RGB").save(h_png, format="PNG")
    ssim_vis = build_ssim_map(ssim_map) if include_ssim_map else None

    compose_comparison_image(
        site_name=name,
        target_label=raw_target,
        reference_label=ref_cap.engine_label.title(),
        gravity_aligned=aligned_g,
        reference_aligned=aligned_r,
        heatmap_rgb=heatmap,
        metrics=metrics,
        out_path=t_png,
        ssim_map_rgb=ssim_vis,
        gravity_render_ms=g_res.render_ms,
        gravity_load_ms=g_res.load_ms,
        reference_wall_ms=r_res.wall_ms,
    )

    return SiteComparisonRecord(
        name=name,
        url=raw_target,
        is_offline=is_offline,
        ok=True,
        error="",
        gravity=g_res,
        reference=r_res,
        metrics=metrics,
        triptych_rel=f"{name}/triptych.png",
        gravity_rel=f"{name}/gravity.png",
        reference_rel=f"{name}/{ref_cap.engine_label}.png",
        heatmap_rel=f"{name}/heatmap.png",
    )


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    p = argparse.ArgumentParser(description="Compare Gravity vs Headless Chrome/Edge screenshots.")
    p.add_argument("--sites", default=str(REPO_ROOT / C.DEFAULT_SITES_MANIFEST), help="Path to site manifest JSON")
    p.add_argument("--filter", default="", help="Comma-separated subset of site names")
    p.add_argument("--browser", default="auto", choices=("auto", "chrome", "edge"), help="Reference browser (default: auto -> Chrome first)")
    p.add_argument("--gravity-cli", default="", help="Path to gravity_cli executable")
    p.add_argument("--width", type=int, default=C.DEFAULT_VIEWPORT_WIDTH)
    p.add_argument("--height", type=int, default=C.DEFAULT_VIEWPORT_HEIGHT)
    p.add_argument("--dark", action="store_true", help="Use dark color scheme for both engines")
    p.add_argument("--scrollbars", action="store_true", help="Keep scrollbars visible")
    p.add_argument("--jobs", type=int, default=C.DEFAULT_MAX_WORKERS, help="Parallel site workers (1..28)")
    p.add_argument("--timeout-s", type=int, default=C.DEFAULT_SUBPROCESS_TIMEOUT_S)
    p.add_argument("--tolerance", type=int, default=C.DEFAULT_CHANNEL_TOLERANCE, help="Per-channel AA tolerance")
    p.add_argument("--include-offline", action="store_true", help="Include offline fixture entries")
    p.add_argument("--include-ssim-map", action="store_true", help="Add 4th SSIM structural map panel")
    p.add_argument("--out-dir", default="", help="Output directory (default: build/visual-diff/<timestamp>)")
    p.add_argument("--min-ssim", type=float, default=None, help="Optional CI gate minimum SSIM per compared site")
    return p.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.width <= 0 or args.height <= 0:
        print("Error: --width and --height must be positive", file=sys.stderr)
        return 2
    if args.jobs < 1 or args.jobs > C.MAX_ALLOWED_WORKERS:
        print(f"Error: --jobs must be in [1, {C.MAX_ALLOWED_WORKERS}]", file=sys.stderr)
        return 2

    gravity_cli = _resolve_gravity_cli(args.gravity_cli or None)
    browser_kind, browser_bin = discover_chromium_binary(args.browser)
    browser_ver = probe_browser_version(browser_bin)

    name_filter = {s.strip() for s in args.filter.split(",") if s.strip()} or None
    entries = load_site_entries(pathlib.Path(args.sites), include_offline=args.include_offline, name_filter=name_filter)
    if not entries:
        print("Error: no sites matched selection", file=sys.stderr)
        return 2

    if args.out_dir:
        out_dir = pathlib.Path(args.out_dir)
    else:
        stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        out_dir = REPO_ROOT / C.DEFAULT_OUTPUT_ROOT / stamp
    out_dir.mkdir(parents=True, exist_ok=True)

    gravity_cap = GravityCliCapture(str(gravity_cli))
    ref_cap = ChromiumHeadlessCapture(browser_kind, browser_bin)

    workers = min(args.jobs, len(entries))
    print(f"[compare] gravity={gravity_cli.name} ref={browser_kind} ({browser_ver}) sites={len(entries)} jobs={workers}")

    records: list[SiteComparisonRecord] = []
    with ThreadPoolExecutor(max_workers=workers) as pool:
        futs = {
            pool.submit(
                compare_single_site,
                e,
                gravity_cap=gravity_cap,
                ref_cap=ref_cap,
                out_dir=out_dir,
                width=args.width,
                height=args.height,
                dark=args.dark,
                scrollbars=args.scrollbars,
                timeout_s=args.timeout_s,
                tolerance=args.tolerance,
                include_ssim_map=args.include_ssim_map,
            ): str(e["name"])
            for e in entries
        }
        for fut in as_completed(futs):
            rec = fut.result()
            records.append(rec)
            if rec.ok and rec.metrics is not None:
                m = rec.metrics
                psnr_s = "inf" if m.psnr_db is None else f"{m.psnr_db:.2f}dB"
                print(
                    f"  [OK]   {rec.name:<12} SSIM={m.ssim:.4f}  PSNR={psnr_s:<9}  "
                    f"mismatch={m.mismatch_ratio_tol * 100:5.2f}%  MAE={m.mae:5.2f}"
                )
            else:
                print(f"  [FAIL] {rec.name:<12} {rec.error}")

    json_p = write_json_report(
        out_dir / "report.json",
        reference_browser=browser_kind,
        reference_version=browser_ver,
        viewport_width=args.width,
        viewport_height=args.height,
        dark=args.dark,
        records=records,
    )
    md_p = write_markdown_report(
        out_dir / "report.md",
        reference_browser=browser_kind,
        reference_version=browser_ver,
        viewport_width=args.width,
        viewport_height=args.height,
        records=records,
    )
    html_p = write_html_report(
        out_dir / "report.html",
        reference_browser=browser_kind,
        reference_version=browser_ver,
        viewport_width=args.width,
        viewport_height=args.height,
        records=records,
    )
    print(f"[compare] reports: {json_p} | {md_p} | {html_p}")

    if args.min_ssim is not None:
        for r in records:
            if not r.ok or r.metrics is None or r.metrics.ssim < args.min_ssim:
                print(f"[compare] gate FAILED for {r.name} (min_ssim={args.min_ssim})", file=sys.stderr)
                return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
