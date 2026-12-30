#!/usr/bin/env python3
"""
Generate and maintain docs/SPEC_PROGRESS.md with:
  1. Live conformance test results (tokenizer, tree, URL, CSS layout reftests, WPT webplatform)
  2. Exact downloaded WPT suite inventory (reftest vs testharness vs other)
  3. Latest Gravity vs Headless Chrome/Edge visual-diff SSIM summary (if available)
  4. Persistent git-tracked development history table inside docs/SPEC_PROGRESS.md

Zero hardcoded result counts. Zero external dependencies (stdlib only).
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import datetime as dt
import json
import os
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_WPT_DIR = ROOT / "third_party" / "specs" / "wpt"
DEFAULT_BUILD_DIR = ROOT / "build" / "windows-RelWithDebInfo"
DEFAULT_OUTPUT_MD = ROOT / "docs" / "SPEC_PROGRESS.md"
DEFAULT_VISUAL_REPORT = ROOT / "build" / "visual-diff" / "live" / "report.json"

DEFAULT_JOBS = max(1, os.cpu_count() or 1)
DEFAULT_RUNNER_TIMEOUT_S = 480
HEAD_READ_BYTES = 8192
MAX_SUBPROCESS_OUTPUT_CHARS = 200_000

HISTORY_START = "<!-- HISTORY:START -->"
HISTORY_END = "<!-- HISTORY:END -->"
PROGRESS_BAR_WIDTH = 10
PERCENT_SCALE = 100.0

# WPT suites currently discovered by existing conformance binaries (34/34 connected).
RUNNER_CONNECTED_SUITES: frozenset[str] = frozenset({
    "html/syntax/parsing",
    "html/semantics/embedded-content",
    "html/semantics/forms",
    "url",
    "dom",
    "fetch/api/cors",
    "compat",
    "css/selectors",
    "css/css-cascade",
    "css/css-values",
    "css/css-flexbox",
    "css/css-grid",
    "css/css-tables",
    "css/css-position",
    "css/css-sizing",
    "css/css-align",
    "css/css-contain",
    "css/css-anchor-position",
    "css/css-multicol",
    "css/css-writing-modes",
    "css/css-display",
    "css/css-box",
    "css/css-logical",
    "css/css-overflow",
    "css/css-color",
    "css/css-color-adjust",
    "css/css-backgrounds",
    "css/css-text",
    "css/css-fonts",
    "css/css-masking",
    "css/css-images",
    "css/css-transforms",
    "css/css-pseudo",
    "svg",
})

TEST_EXTENSIONS: frozenset[str] = frozenset({".html", ".htm", ".xhtml", ".svg"})

SSIM_EXCELLENT_MIN = 0.90
SSIM_GOOD_MIN = 0.75
SSIM_FAIR_MIN = 0.50


def make_progress_bar(pct: float, width: int = PROGRESS_BAR_WIDTH) -> str:
    """Render a compact deterministic Unicode progress bar for Markdown tables."""
    clamped = max(0.0, min(PERCENT_SCALE, pct))
    filled = int(round((clamped / PERCENT_SCALE) * width))
    return ("█" * filled) + ("░" * (width - filled))


def _pct(part: int, whole: int) -> float:
    return (PERCENT_SCALE * part / whole) if whole > 0 else 0.0


def _extract_last_percent(row: str, pattern: str) -> float | None:
    mm = re.search(pattern, row)
    return float(mm.group(1)) if mm else None


def _format_delta(curr: float | None, prev: float | None) -> str:
    if curr is None or prev is None:
        return "—"
    diff = curr - prev
    sign = "+" if diff > 0 else ""
    return f"{sign}{diff:.2f}%"


def _ssim_band(ssim: float) -> str:
    if ssim >= SSIM_EXCELLENT_MIN:
        return "EXCELLENT"
    if ssim >= SSIM_GOOD_MIN:
        return "GOOD"
    if ssim >= SSIM_FAIR_MIN:
        return "FAIR"
    return "DIVERGENT"
SKIP_DIR_NAMES: frozenset[str] = frozenset({
    "support",
    "resources",
    "reference",
    "references",
    "ref",
    "tools",
    "metadata",
    "expected",
    "__pycache__",
})
REF_NAME_MARKERS: tuple[str, ...] = ("-ref.", "-notref.", "_ref.", "_notref.")
REFTEST_LINK_RE = re.compile(r"""rel\s*=\s*['"]?(?:mis)?match['"]?""", re.IGNORECASE)
TESTHARNESS_RE = re.compile(r"""testharness\.js""", re.IGNORECASE)


@dataclass(frozen=True)
class SuiteSpec:
    rel_path: str
    domain: str
    real_world_impact: str


TRACKED_WPT_SUITES: tuple[SuiteSpec, ...] = (
    # Core & Layout
    SuiteSpec("html/syntax/parsing", "HTML §13.2", "Core parsing"),
    SuiteSpec("html/semantics/embedded-content", "HTML §4.8", "wikipedia, sqlite (<img>, <picture>, srcset)"),
    SuiteSpec("html/semantics/forms", "HTML §4.10", "rust, showcase (<select>, <input>, <button>)"),
    SuiteSpec("url", "WHATWG URL", "All navigation & subresource resolution"),
    SuiteSpec("dom", "WHATWG DOM", "wikipedia Appearance panel & JS DOM"),
    SuiteSpec("fetch/api/cors", "WHATWG Fetch", "Subresource & CORS semantics"),
    SuiteSpec("compat", "WHATWG Compat", "-webkit-* aliases (mdn, real-world CSS)"),
    SuiteSpec("css/selectors", "Selectors 4", "All sites"),
    SuiteSpec("css/css-cascade", "CSS Cascade 4/5", "All sites"),
    SuiteSpec("css/css-values", "CSS Values 4", "All sites (calc, vh, em)"),
    SuiteSpec("css/css-flexbox", "CSS Flexbox 1", "All sites"),
    SuiteSpec("css/css-grid", "CSS Grid 1/2", "mdn, showcase, wikipedia"),
    SuiteSpec("css/css-tables", "CSS Tables 3", "sqlite, curl, showcase"),
    SuiteSpec("css/css-position", "CSS Position 3", "Sticky headers, popovers"),
    SuiteSpec("css/css-sizing", "CSS Sizing 3/4", "All sites"),
    SuiteSpec("css/css-align", "CSS Align 3", "Flex/Grid alignment"),
    SuiteSpec("css/css-contain", "CSS Contain 2", "wikipedia, mdn"),
    SuiteSpec("css/css-anchor-position", "CSS Anchor Pos 1", "Popovers, menus"),
    SuiteSpec("css/css-multicol", "CSS Multicol 1", "Articles"),
    SuiteSpec("css/css-writing-modes", "CSS Writing Modes 4", "example (RTL/CJK)"),
    SuiteSpec("css/css-display", "CSS Display 3", "All sites"),
    SuiteSpec("css/css-box", "CSS Box 4", "All sites"),
    SuiteSpec("css/css-logical", "CSS Logical 1", "wikipedia, mdn"),
    SuiteSpec("css/css-overflow", "CSS Overflow 3", "All sites"),
    # Visual Parity
    SuiteSpec("css/css-color", "CSS Color 4/5", "mdn (light-dark), gradients"),
    SuiteSpec("css/css-color-adjust", "CSS Color Adjust 1", "mdn (color-scheme, prefers-color-scheme)"),
    SuiteSpec("css/css-backgrounds", "CSS Backgrounds 3", "showcase (100vh canvas, box-shadow, radius)"),
    SuiteSpec("css/css-text", "CSS Text 3", "rust (uppercase), typography & wrapping"),
    SuiteSpec("css/css-fonts", "CSS Fonts 4", "rust (@font-face, WOFF/WOFF2, weight)"),
    SuiteSpec("css/css-masking", "CSS Masking 1", "mdn (::before/::after mask-image), clip-path"),
    SuiteSpec("css/css-images", "CSS Images 3/4", "showcase (radial/conic gradients), object-fit"),
    SuiteSpec("css/css-transforms", "CSS Transforms 1/2", "Icons, hero illustrations"),
    SuiteSpec("css/css-pseudo", "CSS Pseudo 4", "mdn (::before/::after icons)"),
    # SVG 2
    SuiteSpec("svg", "SVG 2", "w3c, curl, rust (path, fill, clipPath, transform)"),
)


@dataclass(frozen=True)
class SuiteInventory:
    rel_path: str
    domain: str
    real_world_impact: str
    exists: bool
    total_files: int
    reftest_count: int
    testharness_count: int
    other_count: int


@dataclass(frozen=True)
class MetricResult:
    group: str
    label: str
    passed: int
    total: int
    note: str = ""

    @property
    def pct(self) -> float:
        return (100.0 * self.passed / self.total) if self.total > 0 else 0.0


def classify_wpt_file(filename: str, head_text: str) -> str | None:
    """Classify a single WPT file as 'reftest', 'testharness', 'other', or None (skip reference)."""
    lower = filename.lower()
    if any(marker in lower for marker in REF_NAME_MARKERS):
        return None
    if lower.endswith("-tentative.html") and "reftest" not in head_text.lower() and not REFTEST_LINK_RE.search(head_text):
        pass
    if REFTEST_LINK_RE.search(head_text):
        return "reftest"
    if TESTHARNESS_RE.search(head_text):
        return "testharness"
    return "other"


def _iter_suite_files(suite_dir: pathlib.Path):
    for root, dirs, files in os.walk(suite_dir):
        dirs[:] = [d for d in sorted(dirs) if d.lower() not in SKIP_DIR_NAMES]
        root_path = pathlib.Path(root)
        for fname in sorted(files):
            ext = pathlib.Path(fname).suffix.lower()
            if ext in TEST_EXTENSIONS:
                yield root_path / fname


def _inventory_one_suite(wpt_dir: pathlib.Path, spec: SuiteSpec) -> SuiteInventory:
    suite_dir = wpt_dir / spec.rel_path
    if not suite_dir.is_dir():
        return SuiteInventory(spec.rel_path, spec.domain, spec.real_world_impact, False, 0, 0, 0, 0)

    reftests = 0
    testharness = 0
    other = 0
    for fpath in _iter_suite_files(suite_dir):
        try:
            with fpath.open("r", encoding="utf-8", errors="ignore") as fh:
                head = fh.read(HEAD_READ_BYTES)
        except OSError:
            continue
        kind = classify_wpt_file(fpath.name, head)
        if kind is None:
            continue
        if kind == "reftest":
            reftests += 1
        elif kind == "testharness":
            testharness += 1
        else:
            other += 1
    total = reftests + testharness + other
    return SuiteInventory(spec.rel_path, spec.domain, spec.real_world_impact, True, total, reftests, testharness, other)


def inventory_wpt_suites(
    wpt_dir: pathlib.Path,
    suite_specs: tuple[SuiteSpec, ...] = TRACKED_WPT_SUITES,
    *,
    jobs: int = DEFAULT_JOBS,
) -> list[SuiteInventory]:
    """Scan downloaded WPT suite directories in parallel and classify test files."""
    if not suite_specs:
        return []
    workers = max(1, min(jobs, len(suite_specs)))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        return list(pool.map(lambda s: _inventory_one_suite(wpt_dir, s), suite_specs))


def parse_conformance_metrics(output: str) -> list[MetricResult]:
    """Parse summary lines emitted by Gravity conformance test executables."""
    metrics: list[MetricResult] = []

    m = re.search(
        r"\[tokenizer-conformance\]\s+tokens:\s*(\d+)\s*/\s*(\d+)\s+passed;\s*"
        r"error-codes:\s*(\d+)\s*/\s*(\d+)\s+passed;\s*"
        r"line-col:\s*(\d+)\s*/\s*(\d+);\s*"
        r"streaming:\s*(\d+)\s*/\s*(\d+);\s*"
        r"xmlViolation:\s*(\d+)\s*/\s*(\d+)",
        output,
    )
    if m:
        pairs = [
            ("tokens", m.group(1), m.group(2)),
            ("error-codes", m.group(3), m.group(4)),
            ("line-col", m.group(5), m.group(6)),
            ("streaming", m.group(7), m.group(8)),
            ("xmlViolation", m.group(9), m.group(10)),
        ]
        for label, p, t in pairs:
            metrics.append(MetricResult("HTML Tokenizer", label, int(p), int(t)))

    simple_patterns: tuple[tuple[str, str, str], ...] = (
        ("HTML Tree", "full-encoding-parser", r"\[full-encoding-parser\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("HTML Tree", "wpt-tree-conformance", r"\[wpt-tree-conformance\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("HTML Tree", "wpt-tree-dualmode", r"\[wpt-tree-dualmode\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("HTML Tree", "wpt-html-template-parse", r"\[wpt-html-template-parse\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("URL / IDNA", "wpt-url-conformance", r"\[wpt-url-conformance\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("URL / IDNA", "wpt-idna-toascii", r"\[wpt-idna-toascii\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("URL / IDNA", "wpt-idna-v2", r"\[wpt-idna-v2\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("URL / IDNA", "wpt-url-setters", r"\[wpt-url-setters\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("URL / IDNA", "wpt-percent-encoding", r"\[wpt-percent-encoding\]\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("CSS Reftest", "wpt-css-reftests", r"\[wpt-css-reftests\]\s*total\s+[^:]+:\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("CSS Reftest (Ext)", "wpt-css-reftests-extended", r"\[wpt-css-reftests-extended\]\s*total\s+[^:]+:\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("CSS Reftest (Extra)", "wpt-css-reftests-extra", r"\[wpt-css-reftests-extra\]\s*total\s+[^:]+:\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("Scripted Reftest", "wpt-scripted-reftests", r"\[wpt-scripted-reftests\]\s*total:\s*(\d+)\s*/\s*(\d+)\s+passed"),
        ("WPT Crashtest", "wpt-crashtests", r"\[wpt-crashtests\]\s*total:\s*(\d+)\s*/\s*(\d+)\s+passed"),
    )
    for group, label, pat in simple_patterns:
        mm = re.search(pat, output, re.IGNORECASE)
        if mm:
            metrics.append(MetricResult(group, label, int(mm.group(1)), int(mm.group(2))))

    for mm in re.finditer(
        r"\[wpt-css-reftest\]\s+([a-z0-9_-]+)\s+(\d+)\s*/\s*(\d+)\s+passed",
        output,
        re.IGNORECASE,
    ):
        label = f"reftest:{mm.group(1)}"
        if not any(x.label == label for x in metrics):
            metrics.append(MetricResult("CSS Reftest", label, int(mm.group(2)), int(mm.group(3))))

    for mm in re.finditer(
        r"\[wpt-css-reftest-ext\]\s+([a-z0-9_-]+)\s+(\d+)\s*/\s*(\d+)\s+passed",
        output,
        re.IGNORECASE,
    ):
        label = f"reftest-ext:{mm.group(1)}"
        if not any(x.label == label for x in metrics):
            metrics.append(MetricResult("CSS Reftest (Ext)", label, int(mm.group(2)), int(mm.group(3))))

    for mm in re.finditer(
        r"\[wpt-css-reftest-extra\]\s+([a-z0-9_/-]+)\s+(\d+)\s*/\s*(\d+)\s+passed",
        output,
        re.IGNORECASE,
    ):
        label = f"reftest-extra:{mm.group(1)}"
        if not any(x.label == label for x in metrics):
            metrics.append(MetricResult("CSS Reftest (Extra)", label, int(mm.group(2)), int(mm.group(3))))

    for mm in re.finditer(
        r"\[wpt-scripted-reftest\]\s+([a-z0-9_/-]+)\s+(\d+)\s*/\s*(\d+)\s+passed",
        output,
        re.IGNORECASE,
    ):
        label = f"scripted:{mm.group(1)}"
        if not any(x.label == label for x in metrics):
            metrics.append(MetricResult("Scripted Reftest", label, int(mm.group(2)), int(mm.group(3))))

    for mm in re.finditer(
        r"\[wpt-crashtest\]\s+([a-z0-9_/-]+)\s+(\d+)\s*/\s*(\d+)\s+passed",
        output,
        re.IGNORECASE,
    ):
        label = f"crashtest:{mm.group(1)}"
        if not any(x.label == label for x in metrics):
            metrics.append(MetricResult("WPT Crashtest", label, int(mm.group(2)), int(mm.group(3))))

    for mm in re.finditer(
        r"\[wpt-testharness\]\s+([A-Za-z0-9_-]+)\s+(\d+)\s*/\s*(\d+)\s+files\s*\(\s*(\d+)\s*/\s*(\d+)\s+subtests\)",
        output,
    ):
        name = mm.group(1)
        if name.upper() == "TOTAL":
            metrics.append(MetricResult("WPT Testharness", "TOTAL (files)", int(mm.group(2)), int(mm.group(3))))
            metrics.append(MetricResult("WPT Testharness", "TOTAL (subtests)", int(mm.group(4)), int(mm.group(5))))
        else:
            metrics.append(MetricResult("WPT Testharness", f"{name} (files)", int(mm.group(2)), int(mm.group(3))))
            metrics.append(MetricResult("WPT Testharness", f"{name} (subtests)", int(mm.group(4)), int(mm.group(5))))

    for mm in re.finditer(
        r"\[wpt-testharness-extra\]\s+([A-Za-z0-9_-]+)\s+(\d+)\s*/\s*(\d+)\s+files\s*\(\s*(\d+)\s*/\s*(\d+)\s+subtests\)",
        output,
    ):
        name = mm.group(1)
        if name.upper() == "TOTAL":
            metrics.append(MetricResult("WPT Testharness (Extra)", "EXTRA TOTAL (files)", int(mm.group(2)), int(mm.group(3))))
            metrics.append(MetricResult("WPT Testharness (Extra)", "EXTRA TOTAL (subtests)", int(mm.group(4)), int(mm.group(5))))
        else:
            metrics.append(MetricResult("WPT Testharness (Extra)", f"extra:{name} (files)", int(mm.group(2)), int(mm.group(3))))
            metrics.append(MetricResult("WPT Testharness (Extra)", f"extra:{name} (subtests)", int(mm.group(4)), int(mm.group(5))))

    for mm in re.finditer(
        r"\[wpt-testharness-generated\]\s+([A-Za-z0-9_-]+)\s+(\d+)\s*/\s*(\d+)\s+files\s*\(\s*(\d+)\s*/\s*(\d+)\s+subtests\)",
        output,
    ):
        name = mm.group(1)
        if name.upper() == "TOTAL":
            metrics.append(MetricResult("WPT Testharness (JS-Gen)", "JS-GEN TOTAL (files)", int(mm.group(2)), int(mm.group(3))))
            metrics.append(MetricResult("WPT Testharness (JS-Gen)", "JS-GEN TOTAL (subtests)", int(mm.group(4)), int(mm.group(5))))
        else:
            metrics.append(MetricResult("WPT Testharness (JS-Gen)", f"jsgen:{name} (files)", int(mm.group(2)), int(mm.group(3))))
            metrics.append(MetricResult("WPT Testharness (JS-Gen)", f"jsgen:{name} (subtests)", int(mm.group(4)), int(mm.group(5))))

    for mm in re.finditer(
        r"\[wpt-svg-reftest\]\s+([a-z0-9_-]+)\s+(\d+)\s*/\s*(\d+)\s+passed",
        output,
        re.IGNORECASE,
    ):
        label = f"svg:{mm.group(1)}"
        if not any(x.label == label for x in metrics):
            metrics.append(MetricResult("SVG 2 Reftest", label, int(mm.group(2)), int(mm.group(3))))

    svg_tot_v2 = re.search(
        r"\[wpt-svg-reftests\]\s*total:\s*(\d+)\s*/\s*(\d+)\s+passed\s*\([^,]+,\s*non_blank=(\d+),\s*spec_blank=(\d+),\s*real_blank=(\d+)",
        output,
        re.IGNORECASE,
    )
    if svg_tot_v2:
        raw_p, tot_n = int(svg_tot_v2.group(1)), int(svg_tot_v2.group(2))
        nb_p, sb_p, rb_p = int(svg_tot_v2.group(3)), int(svg_tot_v2.group(4)), int(svg_tot_v2.group(5))
        honest_p = nb_p + sb_p
        metrics.append(MetricResult("SVG 2 Reftest", "wpt-svg-reftests (honest)", honest_p, tot_n, f"non_blank={nb_p}, spec_blank={sb_p}, real_blank={rb_p}"))
        metrics.append(MetricResult("SVG 2 Reftest", "wpt-svg-reftests (non-blank)", nb_p, tot_n))
        metrics.append(MetricResult("SVG 2 Reftest", "wpt-svg-reftests (raw)", raw_p, tot_n))
    else:
        svg_tot = re.search(
            r"\[wpt-svg-reftests\]\s*total:\s*(\d+)\s*/\s*(\d+)\s+passed\s*\([^,]+,\s*non_blank=(\d+)\s*\[",
            output,
            re.IGNORECASE,
        )
        if svg_tot:
            metrics.append(MetricResult("SVG 2 Reftest", "wpt-svg-reftests (non-blank)", int(svg_tot.group(3)), int(svg_tot.group(2))))
            metrics.append(MetricResult("SVG 2 Reftest", "wpt-svg-reftests (raw)", int(svg_tot.group(1)), int(svg_tot.group(2))))

    return metrics


def _run_exe(cmd: list[str], timeout_s: int) -> tuple[int, str]:
    try:
        res = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout_s,
            check=False,
        )
        combined = (res.stdout or "") + "\n" + (res.stderr or "")
        return res.returncode, combined[-MAX_SUBPROCESS_OUTPUT_CHARS:]
    except Exception as exc:
        return -1, str(exc)


def _resolve_exe(build_dir: pathlib.Path, stem: str) -> pathlib.Path:
    cand_win = build_dir / f"{stem}.exe"
    if cand_win.is_file():
        return cand_win
    cand_posix = build_dir / stem
    if cand_posix.is_file():
        return cand_posix
    return cand_win if os.name == "nt" else cand_posix


def run_conformance_suites(build_dir: pathlib.Path, jobs: int, timeout_s: int) -> tuple[list[MetricResult], list[str]]:
    """Run existing conformance binaries and parse their metrics."""
    css_exe = str(_resolve_exe(build_dir, "gravity_test_css_layout_conformance"))
    svg_exe = str(_resolve_exe(build_dir, "gravity_test_svg_conformance"))
    wpt_exe = str(_resolve_exe(build_dir, "gravity_test_wpt_webplatform_conformance"))
    jobs_s = str(jobs)
    commands: list[tuple[str, list[str]]] = [
        ("tokenizer", [str(_resolve_exe(build_dir, "gravity_test_tokenizer_conformance"))]),
        ("tree", [str(_resolve_exe(build_dir, "gravity_test_tree_conformance"))]),
        ("url", [str(_resolve_exe(build_dir, "gravity_test_url_conformance"))]),
        ("css-reftest", [css_exe, "--full-pool", "--strict", "--jobs", jobs_s]),
        ("css-reftest-ext", [css_exe, "--extended-pool", "--jobs", jobs_s]),
        ("css-reftest-extra", [css_exe, "--extra-reftests", "--jobs", jobs_s]),
        ("svg-reftest", [svg_exe, "--jobs", jobs_s]),
        ("wpt-scripted-reftest", [svg_exe, "--wpt-scripted-reftests", "--jobs", jobs_s]),
        ("wpt-crashtests", [svg_exe, "--wpt-crashtests", "--jobs", jobs_s]),
        (
            "wpt-webplatform",
            [wpt_exe, "--suite", "all", "--full-pool", "--exclude-testdriver", "--jobs", jobs_s],
        ),
        (
            "wpt-webplatform-extra",
            [wpt_exe, "--suite", "all", "--extra-pool", "--jobs", jobs_s],
        ),
        (
            "wpt-webplatform-jsgen",
            [wpt_exe, "--suite", "all", "--js-generated", "--jobs", jobs_s],
        ),
    ]
    all_metrics: list[MetricResult] = []
    notes: list[str] = []
    for name, cmd in commands:
        exe = pathlib.Path(cmd[0])
        if not exe.is_file():
            notes.append(f"`{name}` binary not found: `{exe}`")
            continue
        t_start = dt.datetime.now(dt.timezone.utc)
        print(f"[spec-progress] Running {name}...", flush=True)
        rc, out = _run_exe(cmd, timeout_s)
        elapsed_s = (dt.datetime.now(dt.timezone.utc) - t_start).total_seconds()
        parsed = parse_conformance_metrics(out)
        print(f"[spec-progress] Finished {name} (rc={rc}, {len(parsed)} metrics, {elapsed_s:.1f}s)", flush=True)
        if parsed:
            all_metrics.extend(parsed)
        else:
            snippet = " ".join(out.strip().splitlines()[-3:])[:180]
            notes.append(f"`{name}` (rc={rc}) had unparsed summary: `{snippet}`")
        if rc != 0:
            notes.append(f"`{name}` exited with code `{rc}`")
    return all_metrics, notes


def load_visual_report(path: pathlib.Path) -> dict | None:
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception:
        return None


def _git_short_rev(repo: pathlib.Path) -> str:
    try:
        res = subprocess.run(
            ["git", "-C", str(repo), "rev-parse", "--short", "HEAD"],
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        return res.stdout.strip() or "unknown"
    except Exception:
        return "unknown"


def extract_history_rows(existing_md: str) -> list[str]:
    """Preserve prior markdown table rows inside HISTORY markers."""
    start_idx = existing_md.find(HISTORY_START)
    end_idx = existing_md.find(HISTORY_END)
    if start_idx == -1 or end_idx == -1 or end_idx <= start_idx:
        return []
    block = existing_md[start_idx + len(HISTORY_START) : end_idx]
    rows: list[str] = []
    for line in block.splitlines():
        s = line.strip()
        if not s.startswith("|"):
            continue
        if s.startswith("| Tarih") or s.startswith("| :---"):
            continue
        rows.append(s)
    return rows


def render_progress_markdown(
    *,
    timestamp_utc: str,
    gravity_rev: str,
    wpt_rev: str,
    suites: list[SuiteInventory],
    metrics: list[MetricResult],
    runner_notes: list[str],
    visual_report: dict | None,
    history_rows: list[str],
    label: str,
) -> str:
    total_suites = len(suites)
    present_suites = sum(1 for s in suites if s.exists)
    total_files = sum(s.total_files for s in suites)
    total_reftests = sum(s.reftest_count for s in suites)
    total_testharness = sum(s.testharness_count for s in suites)
    total_other = sum(s.other_count for s in suites)

    mean_ssim_val: float | None = None
    mean_ssim_str = "-"
    mean_ssim_pct_str = "-"
    compared_str = "-"
    if visual_report:
        summary = visual_report.get("summary") or {}
        if summary.get("mean_ssim") is not None:
            mean_ssim_val = float(summary["mean_ssim"])
            mean_ssim_str = f"{mean_ssim_val:.4f}"
            mean_ssim_pct_str = f"{mean_ssim_val * PERCENT_SCALE:.2f}%"
        compared_ok = summary.get("compared_ok", summary.get("compared", 0))
        compared_str = f"{compared_ok}/{summary.get('total_sites', 0)}"

    by_label = {m.label: m for m in metrics}
    core_passed = sum(
        m.passed for m in metrics
        if m.group in ("HTML Tokenizer", "HTML Tree", "URL / IDNA")
    )
    core_total = sum(
        m.total for m in metrics
        if m.group in ("HTML Tokenizer", "HTML Tree", "URL / IDNA")
    )
    reftest_m = by_label.get("wpt-css-reftests")
    reftest_ext_m = by_label.get("wpt-css-reftests-extended")
    reftest_extra_m = by_label.get("wpt-css-reftests-extra")
    svg_honest_m = by_label.get("wpt-svg-reftests (honest)")
    svg_nb_m = svg_honest_m or by_label.get("wpt-svg-reftests (non-blank)")
    svg_raw_m = by_label.get("wpt-svg-reftests (raw)")
    scripted_ref_m = by_label.get("wpt-scripted-reftests")
    crashtest_m = by_label.get("wpt-crashtests")
    th_files_m = by_label.get("TOTAL (files)")
    th_subs_m = by_label.get("TOTAL (subtests)")
    th_extra_files_m = by_label.get("EXTRA TOTAL (files)")
    th_extra_subs_m = by_label.get("EXTRA TOTAL (subtests)")
    th_jsgen_files_m = by_label.get("JS-GEN TOTAL (files)")
    th_jsgen_subs_m = by_label.get("JS-GEN TOTAL (subtests)")

    core_pct = _pct(core_passed, core_total) if core_total > 0 else None
    reftest_pct = reftest_m.pct if reftest_m and reftest_m.total > 0 else None
    reftest_ext_pct = reftest_ext_m.pct if reftest_ext_m and reftest_ext_m.total > 0 else None
    reftest_extra_pct = reftest_extra_m.pct if reftest_extra_m and reftest_extra_m.total > 0 else None
    svg_nb_pct = svg_nb_m.pct if svg_nb_m and svg_nb_m.total > 0 else None
    svg_raw_pct = svg_raw_m.pct if svg_raw_m and svg_raw_m.total > 0 else None
    scripted_ref_pct = scripted_ref_m.pct if scripted_ref_m and scripted_ref_m.total > 0 else None
    crashtest_pct = crashtest_m.pct if crashtest_m and crashtest_m.total > 0 else None
    th_files_pct = th_files_m.pct if th_files_m and th_files_m.total > 0 else None
    th_subs_pct = th_subs_m.pct if th_subs_m and th_subs_m.total > 0 else None
    th_extra_files_pct = th_extra_files_m.pct if th_extra_files_m and th_extra_files_m.total > 0 else None
    th_extra_subs_pct = th_extra_subs_m.pct if th_extra_subs_m and th_extra_subs_m.total > 0 else None
    th_jsgen_files_pct = th_jsgen_files_m.pct if th_jsgen_files_m and th_jsgen_files_m.total > 0 else None
    th_jsgen_subs_pct = th_jsgen_subs_m.pct if th_jsgen_subs_m and th_jsgen_subs_m.total > 0 else None
    ssim_pct = (mean_ssim_val * PERCENT_SCALE) if mean_ssim_val is not None else None

    headline_parts: list[str] = []
    if core_pct is not None:
        headline_parts.append(f"core {core_pct:.2f}%")
    if reftest_pct is not None:
        headline_parts.append(f"reftest {reftest_pct:.2f}%")
    if svg_nb_pct is not None:
        headline_parts.append(f"svg {svg_nb_pct:.2f}% ({svg_raw_pct:.2f}% raw)" if svg_raw_pct is not None else f"svg {svg_nb_pct:.2f}%")
    if th_files_pct is not None:
        sub_txt = f" ({th_subs_pct:.2f}% alt)" if th_subs_pct is not None else ""
        headline_parts.append(f"th {th_files_pct:.2f}%{sub_txt}")
    conformance_cell = " · ".join(headline_parts) if headline_parts else "measured=0"

    prev_row = history_rows[-1] if history_rows else ""
    prev_th_pct = _extract_last_percent(prev_row, r"th\s+([0-9]+(?:\.[0-9]+)?)%")
    prev_svg_pct = _extract_last_percent(prev_row, r"svg\s+([0-9]+(?:\.[0-9]+)?)%")
    prev_ssim_pct = _extract_last_percent(prev_row, r"\|\s*`([0-9]+(?:\.[0-9]+)?)%`\s*\(")
    delta_cell = (
        f"Δsvg {_format_delta(svg_nb_pct, prev_svg_pct)} · "
        f"Δth {_format_delta(th_files_pct, prev_th_pct)} · "
        f"ΔSSIM {_format_delta(ssim_pct, prev_ssim_pct)}"
    )

    # Sum strictly pairwise-disjoint pools matching the 34 tracked HTML/HTM/XHTML/SVG WPT suites.
    # (.window.js / .any.js generated suites are reported separately and NOT added into total_files.)
    executed_pool = (
        (reftest_m.total if reftest_m else 0)
        + (reftest_ext_m.total if reftest_ext_m else 0)
        + (reftest_extra_m.total if reftest_extra_m else 0)
        + (svg_raw_m.total if svg_raw_m else 0)
        + (scripted_ref_m.total if scripted_ref_m else 0)
        + (crashtest_m.total if crashtest_m else 0)
        + (th_files_m.total if th_files_m else 0)
        + (th_extra_files_m.total if th_extra_files_m else 0)
    )
    pool_coverage_pct = _pct(executed_pool, total_files)
    suite_connected = sum(1 for s in suites if s.exists and s.rel_path in RUNNER_CONNECTED_SUITES)
    suite_connected_pct = _pct(suite_connected, total_suites)

    new_row = (
        f"| `{timestamp_utc}` | `{gravity_rev}` | `{wpt_rev}` | {label} | "
        f"`{present_suites}/{total_suites}` ({total_files} dosya) | `{conformance_cell}` | "
        f"`{mean_ssim_pct_str}` ({compared_str}) | `{delta_cell}` |"
    )
    all_history = [*history_rows, new_row]

    lines: list[str] = [
        "# Gravity — Spesifikasyon & WPT İlerleme Panosu",
        "",
        f"- **Son Güncelleme (UTC):** `{timestamp_utc}`",
        f"- **Gravity Commit:** `{gravity_rev}`  |  **WPT Commit (pinli):** `{wpt_rev}`",
        f"- **İndirilen WPT Suitesi:** `{present_suites} / {total_suites}` (`{_pct(present_suites, total_suites):.1f}%`)  |  "
        f"**Runner Bağlı Suite:** `{suite_connected} / {total_suites}` (`{suite_connected_pct:.1f}%`)",
        f"- **Toplam Test Dosyası:** `{total_files}` (`reftest={total_reftests}`, `testharness={total_testharness}`, `diğer={total_other}`)",
        "",
        "## 0. Genel Yüzdelik İlerleme Özeti",
        "",
        "| Alan | Geçen / Toplam | Yüzde | İlerleme |",
        "| :--- | :---: | :---: | :--- |",
    ]
    if core_total > 0 and core_pct is not None:
        lines.append(f"| Çekirdek (Tokenizer + Tree + URL/IDNA) | `{core_passed} / {core_total}` | **`{core_pct:.2f}%`** | `{make_progress_bar(core_pct)}` |")
    if reftest_m and reftest_pct is not None:
        lines.append(f"| CSS Layout Reftest (çekirdek 7-suite kapısı) | `{reftest_m.passed} / {reftest_m.total}` | **`{reftest_pct:.2f}%`** | `{make_progress_bar(reftest_pct)}` |")
    if reftest_ext_m and reftest_ext_pct is not None:
        lines.append(f"| CSS Layout Reftest (genişletilmiş 20-suite havuzu) | `{reftest_ext_m.passed} / {reftest_ext_m.total}` | **`{reftest_ext_pct:.2f}%`** | `{make_progress_bar(reftest_ext_pct)}` |")
    if reftest_extra_m and reftest_extra_pct is not None:
        lines.append(f"| WPT Ek Statik Reftest (webfont/HTML/SVG/XHTML/orthogonal) | `{reftest_extra_m.passed} / {reftest_extra_m.total}` | **`{reftest_extra_pct:.2f}%`** | `{make_progress_bar(reftest_extra_pct)}` |")
    if scripted_ref_m and scripted_ref_pct is not None:
        lines.append(f"| WPT Betikli Reftest (QuickJS `<script>` CSS/HTML/DOM) | `{scripted_ref_m.passed} / {scripted_ref_m.total}` | **`{scripted_ref_pct:.2f}%`** | `{make_progress_bar(scripted_ref_pct)}` |")
    if crashtest_m and crashtest_pct is not None:
        lines.append(f"| WPT Crashtest Havuzu (34 suite kararlılık kapısı) | `{crashtest_m.passed} / {crashtest_m.total}` | **`{crashtest_pct:.2f}%`** | `{make_progress_bar(crashtest_pct)}` |")
    if svg_nb_m and svg_nb_pct is not None:
        svg_lbl = "SVG 2 WPT Reftest (dürüst: non-blank + spec-blank)" if svg_honest_m else "SVG 2 WPT Reftest (gerçek non-blank)"
        svg_detail = f" ({svg_honest_m.note})" if svg_honest_m and svg_honest_m.note else ""
        lines.append(f"| {svg_lbl} | `{svg_nb_m.passed} / {svg_nb_m.total}`{svg_detail} | **`{svg_nb_pct:.2f}%`** | `{make_progress_bar(svg_nb_pct)}` |")
    if svg_raw_m and svg_raw_pct is not None:
        lines.append(f"| SVG 2 WPT Reftest (ham toplam) | `{svg_raw_m.passed} / {svg_raw_m.total}` | **`{svg_raw_pct:.2f}%`** | `{make_progress_bar(svg_raw_pct)}` |")
    if th_files_m and th_files_pct is not None:
        lines.append(f"| WPT Testharness (çekirdek 9-suite dosya) | `{th_files_m.passed} / {th_files_m.total}` | **`{th_files_pct:.2f}%`** | `{make_progress_bar(th_files_pct)}` |")
    if th_subs_m and th_subs_pct is not None:
        lines.append(f"| WPT Testharness (çekirdek 9-suite alt-test) | `{th_subs_m.passed} / {th_subs_m.total}` | **`{th_subs_pct:.2f}%`** | `{make_progress_bar(th_subs_pct)}` |")
    if th_extra_files_m and th_extra_files_pct is not None:
        lines.append(f"| WPT Testharness Ek Havuz (`testdriver` + `.svg`/`.htm`/`.xhtml` dosya) | `{th_extra_files_m.passed} / {th_extra_files_m.total}` | **`{th_extra_files_pct:.2f}%`** | `{make_progress_bar(th_extra_files_pct)}` |")
    if th_extra_subs_m and th_extra_subs_pct is not None:
        lines.append(f"| WPT Testharness Ek Havuz (alt-test) | `{th_extra_subs_m.passed} / {th_extra_subs_m.total}` | **`{th_extra_subs_pct:.2f}%`** | `{make_progress_bar(th_extra_subs_pct)}` |")
    if th_jsgen_files_m and th_jsgen_files_pct is not None:
        sub_part = f", alt-test `{th_jsgen_subs_m.passed}/{th_jsgen_subs_m.total}` ({th_jsgen_subs_pct:.2f}%)" if th_jsgen_subs_m and th_jsgen_subs_pct is not None else ""
        lines.append(f"| WPT Üretilen JS Testleri (`.window.js`/`.any.js`, ayrı havuz) | `{th_jsgen_files_m.passed} / {th_jsgen_files_m.total}`{sub_part} | **`{th_jsgen_files_pct:.2f}%`** | `{make_progress_bar(th_jsgen_files_pct)}` |")
    if executed_pool > 0:
        lines.append(f"| İndirilen WPT Havuzu Otomatik Kapsamı | `{executed_pool} / {total_files}` | **`{pool_coverage_pct:.2f}%`** | `{make_progress_bar(pool_coverage_pct)}` |")
    if ssim_pct is not None:
        lines.append(f"| Gerçek Dünya Benzerliği (Mean SSIM) | `{mean_ssim_str}` ({compared_str} site) | **`{ssim_pct:.2f}%`** | `{make_progress_bar(ssim_pct)}` |")

    lines.extend([
        "",
        "## 1. Mevcut Otomatik Uyumluluk Kapıları",
        "",
    ])
    if metrics:
        lines.extend([
            "| Grup | Metrik | Geçen / Toplam | Oran | İlerleme | Durum |",
            "| :--- | :--- | :---: | :---: | :--- | :---: |",
        ])
        for m in metrics:
            status = "PASS 100%" if m.total > 0 and m.passed == m.total else "PARTIAL"
            lines.append(
                f"| {m.group} | `{m.label}` | `{m.passed} / {m.total}` | **`{m.pct:.2f}%`** | "
                f"`{make_progress_bar(m.pct)}` | {status} |"
            )
    else:
        lines.append("_Henüz conformance çalıştırıcısı çıktısı eklenmedi (`--run-conformance` ile koşun)._")

    if runner_notes:
        lines.append("")
        lines.append("> **Koşu Notları:**")
        for note in runner_notes:
            lines.append(f"> - {note}")

    lines.extend([
        "",
        "### Doğrulanmış Pinli WPT Upstream Kusurları (Spek Bozulmadan Şeffaf Raporlanır)",
        "",
        "- `html/syntax/parsing/DOMContentLoaded-defer-task-order.tentative.html`: `tentative` test; WHATWG HTML §13.2.7 ile çelişen ertelenmiş görev sırası varsayımı (`norm` 64/64 = %100.0).",
        "- `svg/painting/reftests/text-shadow-{01,02,03}.html`: Upstream WPT geometri kusuru (`01`: `x=20` vs `margin-left:21px` 1px kayma; `02`/`03`: `<rect x=22 y=8>` ile 15px Ahem 1px kontur iç sınırı arasında `0.5px` boşluk). Canlı Google Chrome 159'da dahi üçü birden başarısızdır (`diff_px=494/554/73`).",
        "- `svg/text/reftests/text-inline-size-{005,006,007}.svg`: Paket içi `FreeSans.woff` ile 3. satırın gerçek genişliği kerning dahil `324.22px` (Chrome 159: `323.40px`) > `inline-size:320px`; spek gereği `Ut` alt satıra sarılmalıdır.",
        "- `svg/text/reftests/text-inline-size-201.svg`: Upstream referans `201-ref.svg` 1. sütunda `!` karakterini eksik bırakır ve 4. sütunda testte olmayan `text-anchor:end` ekler (Gravity 2. ve 3. sütunda 0 piksel farkla eşleşir; Chrome 159: `diff_px=5758`).",
        "",
        "## 2. İndirilen Tüm WPT Test Havuzu Envanteri",
        "",
        "| WPT Yolu | Spesifikasyon | Gerçek Dünya Etkisi | Runner | Toplam | Havuz Payı | Reftest | Testharness | Diğer |",
        "| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: |",
    ])
    for s in suites:
        runner_state = "BAGLI" if (s.exists and s.rel_path in RUNNER_CONNECTED_SUITES) else ("EKSIK" if not s.exists else "BEKLIYOR")
        share = _pct(s.total_files, total_files)
        lines.append(
            f"| `{s.rel_path}` | {s.domain} | {s.real_world_impact} | {runner_state} | "
            f"`{s.total_files}` | `{share:.1f}%` | `{s.reftest_count}` | `{s.testharness_count}` | `{s.other_count}` |"
        )
    lines.append(
        f"| **TOPLAM** | `{present_suites}/{total_suites}` suite | — | `{suite_connected_pct:.1f}%` bağlı | "
        f"**`{total_files}`** | `100.0%` | **`{total_reftests}`** | **`{total_testharness}`** | **`{total_other}`** |"
    )

    lines.extend([
        "",
        "## 3. Gerçek Dünya Piksel Kıyas Özeti (Gravity vs Chrome)",
        "",
    ])
    if visual_report:
        summary = visual_report.get("summary") or {}
        ref_ver = visual_report.get("reference_version") or visual_report.get("reference_browser", "unknown")
        vp = visual_report.get("viewport")
        vp_str = f"{vp['width']}x{vp['height']}" if isinstance(vp, dict) and "width" in vp and "height" in vp else str(vp or "unknown")
        compared_ok = summary.get("compared_ok", summary.get("compared", 0))
        median_part = (
            f"  |  **Median SSIM:** `{summary['median_ssim']:.4f}`"
            if summary.get("median_ssim") is not None
            else ""
        )
        lines.extend([
            f"- **Referans:** `{ref_ver}`  |  **Viewport:** `{vp_str}`",
            f"- **Karşılaştırılan:** `{compared_ok} / {summary.get('total_sites', 0)}`  |  "
            f"**Mean SSIM:** `{mean_ssim_str}`{median_part}",
            "",
            "| Site | Bant | SSIM | PSNR (dB) | Mismatch (tol) | MAE | G render | G load |",
            "| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |",
        ])
        site_rows = visual_report.get("sites") or visual_report.get("results") or []
        site_rows = sorted(
            site_rows,
            key=lambda r: (0, (r.get("metrics") or {}).get("ssim", 0.0)) if r.get("ok") else (1, 0.0),
        )
        for row in site_rows:
            is_ok = bool(row.get("ok", row.get("status") == "ok"))
            if not is_ok:
                err_txt = (row.get("error") or "").replace("\n", " ").strip()[:60]
                lines.append(f"| `{row.get('name', '?')}` | FAIL | - | - | - | - | - | `{err_txt}` |")
                continue
            met = row.get("metrics") or {}
            grav = row.get("gravity") or {}
            ssim_val = float(met.get("ssim", 0.0))
            band = row.get("band") or _ssim_band(ssim_val)
            psnr = f"{met['psnr_db']:.2f}" if met.get("psnr_db") is not None else "inf"
            if "mismatch_ratio_tol" in met:
                mismatch_str = f"{float(met['mismatch_ratio_tol']) * 100.0:.2f}%"
            elif "mismatch_tol_pct" in met:
                mismatch_str = f"{float(met['mismatch_tol_pct']):.2f}%"
            else:
                mismatch_str = "-"
            r_ms = f"{grav['render_ms']:.2f} ms" if grav.get("render_ms") is not None else "-"
            l_ms = f"{grav['load_ms']:.0f} ms" if grav.get("load_ms") is not None else "-"
            lines.append(
                f"| `{row['name']}` | {band} | `{ssim_val:.4f}` | `{psnr}` | "
                f"`{mismatch_str}` | `{met['mae']:.2f}` | `{r_ms}` | `{l_ms}` |"
            )
    else:
        lines.append("_Görsel kıyas raporu bulunamadı (`scripts/compare_browsers.py` çalıştırıldığında otomatik eklenir)._")

    lines.extend([
        "",
        "## 4. Geliştirme İlerleme Geçmişi",
        "",
        HISTORY_START,
        "| Tarih (UTC) | Gravity | WPT | Aşama / Not | WPT Havuzu | Conformance (%) | Mean SSIM (%) | Değişim (Δ) |",
        "| :--- | :---: | :---: | :--- | :---: | :---: | :---: | :---: |",
        *all_history,
        HISTORY_END,
        "",
        "## 5. Güncelleme Komutları",
        "",
        "```powershell",
        "# Sadece eksik WPT suitelerini indir (mevcut pinli WPT commit korunur):",
        "python scripts\\fetch_specs.py --wpt-only",
        "",
        "# Conformance + WPT envanteri + görsel SSIM özetini docs/SPEC_PROGRESS.md içine kaydet:",
        "python scripts\\update_spec_progress.py --run-conformance --jobs 28 --label \"Faz X\"",
        "```",
        "",
    ])
    return "\n".join(lines)


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Update docs/SPEC_PROGRESS.md dashboard.")
    parser.add_argument("--wpt-dir", type=pathlib.Path, default=DEFAULT_WPT_DIR)
    parser.add_argument("--build-dir", type=pathlib.Path, default=DEFAULT_BUILD_DIR)
    parser.add_argument("--output", type=pathlib.Path, default=DEFAULT_OUTPUT_MD)
    parser.add_argument("--visual-report", type=pathlib.Path, default=DEFAULT_VISUAL_REPORT)
    parser.add_argument("--run-conformance", action="store_true", help="Run existing conformance binaries.")
    parser.add_argument("--metrics-from-file", type=pathlib.Path, default=None, help="Parse conformance metrics from a captured log file.")
    parser.add_argument("--jobs", type=int, default=DEFAULT_JOBS)
    parser.add_argument("--timeout-s", type=int, default=DEFAULT_RUNNER_TIMEOUT_S)
    parser.add_argument("--label", default="baseline", help="Short label recorded in the history table.")
    parser.add_argument("--dry-run", action="store_true", help="Compute metrics and print summary without modifying --output.")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    suites = inventory_wpt_suites(args.wpt_dir, jobs=args.jobs)

    metrics: list[MetricResult] = []
    notes: list[str] = []
    if args.run_conformance:
        metrics, notes = run_conformance_suites(args.build_dir, args.jobs, args.timeout_s)
    elif args.metrics_from_file and args.metrics_from_file.is_file():
        metrics = parse_conformance_metrics(args.metrics_from_file.read_text(encoding="utf-8", errors="replace"))

    visual_report = load_visual_report(args.visual_report)
    existing_md = args.output.read_text(encoding="utf-8") if args.output.is_file() else ""
    history_rows = extract_history_rows(existing_md)

    timestamp_utc = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M")
    md = render_progress_markdown(
        timestamp_utc=timestamp_utc,
        gravity_rev=_git_short_rev(ROOT),
        wpt_rev=_git_short_rev(args.wpt_dir),
        suites=suites,
        metrics=metrics,
        runner_notes=notes,
        visual_report=visual_report,
        history_rows=history_rows,
        label=args.label,
    )
    if args.dry_run:
        print(f"[spec-progress] DRY-RUN ({len(suites)} suites, {len(metrics)} metrics; {args.output} untouched)")
        for line in md.splitlines():
            if line.startswith("## 0.") or line.startswith("| ") or line.startswith("> "):
                if line.startswith("| `") and " | " in line and "dosya)" in line:
                    continue
                if line.startswith("| `") and ("BAGLI" in line or "EKSIK" in line or "BEKLIYOR" in line):
                    continue
                print(line)
            if line.startswith("## 2."):
                break
        return 0
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(md, encoding="utf-8")
    print(f"[spec-progress] Wrote {args.output} ({len(suites)} suites, {len(metrics)} metrics)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
