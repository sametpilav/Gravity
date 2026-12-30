#!/usr/bin/env python3
"""
Fetch authoritative WHATWG specifications & official WPT conformance suites into Gravity/third_party/specs.
Never modifies anything outside Gravity.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import subprocess
import sys
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
SPECS_DIR = ROOT / "third_party" / "specs"
HTTP_TIMEOUT_S = 60
USER_AGENT = "GravitySpecSync/1.0"

WPT_REPO_URL = "https://github.com/web-platform-tests/wpt.git"
QUICKJS_REPO_URL = "https://github.com/quickjs-ng/quickjs.git"
HTML5LIB_REPO_URL = "https://github.com/html5lib/html5lib-tests.git"

CJK_ENCODING_INDEXES: tuple[str, ...] = (
    "gb18030",
    "gb18030-ranges",
    "big5",
    "jis0208",
    "jis0212",
    "iso-2022-jp-katakana",
    "euc-kr",
)

UNICODE_FILES: tuple[tuple[str, str], ...] = (
    ("IdnaMappingTable.txt", "https://www.unicode.org/Public/idna/latest/IdnaMappingTable.txt"),
    ("UnicodeData.txt", "https://www.unicode.org/Public/UCD/latest/ucd/UnicodeData.txt"),
    ("CompositionExclusions.txt", "https://www.unicode.org/Public/UCD/latest/ucd/CompositionExclusions.txt"),
    ("DerivedJoiningType.txt", "https://www.unicode.org/Public/UCD/latest/ucd/extracted/DerivedJoiningType.txt"),
    ("SpecialCasing.txt", "https://www.unicode.org/Public/UCD/latest/ucd/SpecialCasing.txt"),
    ("CaseFolding.txt", "https://www.unicode.org/Public/UCD/latest/ucd/CaseFolding.txt"),
)

# Official WPT sparse paths covering HTML, URL, Fetch, DOM, CSS (core + visual parity),
# SVG 2, and WHATWG Compat suites.
WPT_SPARSE_PATHS: tuple[str, ...] = (
    # Core HTML / DOM / URL / Fetch
    "html/syntax/parsing",
    "html/semantics/embedded-content",
    "html/semantics/forms",
    "url",
    "dom",
    "fetch/api/cors",
    "compat",
    # CSS Layout & Cascade (existing locked suites)
    "css/selectors",
    "css/support",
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
    # CSS Visual Parity (backgrounds, color, text, fonts, masking, images, transforms, pseudo)
    "css/css-color",
    "css/css-color-adjust",
    "css/css-backgrounds",
    "css/css-text",
    "css/css-fonts",
    "css/css-masking",
    "css/css-images",
    "css/css-transforms",
    "css/css-pseudo",
    # SVG 2 (path, shapes, painting, pservers, coordinate systems, clip/mask, text, struct)
    "svg",
    "images",
    "fonts",
    # Official WPT shared support libraries referenced by CSS/HTML/DOM suites
    "common",
    "css/css-conditional/container-queries/support",
    "css/css-transitions/support",
    "css/css-animations/support",
    "css/mediaqueries/resources",
    "css/css-typed-om/resources",
    "css/css-scroll-snap/support",
    "wai-aria/scripts",
    "web-animations",
)


def download_file(url: str, dest: pathlib.Path) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    print(f"[fetch_specs] Downloading {url} -> {dest}")
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT_S) as resp:
        data = resp.read()
    dest.write_bytes(data)
    print(f"[fetch_specs] Wrote {len(data)} bytes to {dest.name}")


def sync_git_sparse(
    repo_url: str,
    dest: pathlib.Path,
    paths: tuple[str, ...] | None = None,
    *,
    update_upstream: bool = False,
) -> None:
    if (dest / ".git").exists():
        print(f"[fetch_specs] Syncing {dest} (update_upstream={update_upstream})")
        if paths:
            subprocess.run(["git", "-C", str(dest), "sparse-checkout", "set", *paths], check=True)
        if update_upstream:
            subprocess.run(["git", "-C", str(dest), "fetch", "--depth=1", "origin"], check=True)
            subprocess.run(["git", "-C", str(dest), "reset", "--hard", "FETCH_HEAD"], check=True)
        return

    dest.parent.mkdir(parents=True, exist_ok=True)
    if paths:
        print(f"[fetch_specs] Sparse shallow clone {repo_url} -> {dest}")
        subprocess.run(
            ["git", "clone", "--depth=1", "--filter=blob:none", "--sparse", repo_url, str(dest)],
            check=True,
        )
        subprocess.run(["git", "-C", str(dest), "sparse-checkout", "set", *paths], check=True)
    else:
        print(f"[fetch_specs] Shallow clone {repo_url} -> {dest}")
        subprocess.run(["git", "clone", "--depth=1", repo_url, str(dest)], check=True)


def verify_wpt_paths(wpt_dir: pathlib.Path, paths: tuple[str, ...]) -> list[str]:
    missing: list[str] = []
    for rel in paths:
        if not (wpt_dir / rel).exists():
            missing.append(rel)
    return missing


def sync_encodings() -> None:
    download_file("https://html.spec.whatwg.org/entities.json", SPECS_DIR / "entities.json")
    enc_path = SPECS_DIR / "encodings.json"
    download_file("https://encoding.spec.whatwg.org/encodings.json", enc_path)

    enc_data = json.loads(enc_path.read_text(encoding="utf-8"))
    for group in enc_data:
        if group.get("heading") == "Legacy single-byte encodings":
            for enc in group["encodings"]:
                slug = enc["name"].lower()
                if slug == "iso-8859-8-i":
                    slug = "iso-8859-8"
                url = f"https://encoding.spec.whatwg.org/index-{slug}.txt"
                dest = SPECS_DIR / f"index-{enc['name'].lower()}.txt"
                try:
                    download_file(url, dest)
                except Exception as exc:
                    print(f"[fetch_specs] Note: {url} skipped ({exc})")

    for slug in CJK_ENCODING_INDEXES:
        url = f"https://encoding.spec.whatwg.org/index-{slug}.txt"
        dest = SPECS_DIR / f"index-{slug}.txt"
        try:
            download_file(url, dest)
        except Exception as exc:
            print(f"[fetch_specs] Note: {url} skipped ({exc})")


def sync_unicode() -> None:
    for fname, url in UNICODE_FILES:
        try:
            download_file(url, SPECS_DIR / "unicode" / fname)
        except Exception as exc:
            print(f"[fetch_specs] Note: {url} skipped ({exc})")


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Sync WHATWG/W3C/Unicode specs and WPT suites.")
    parser.add_argument("--wpt-only", action="store_true", help="Only sync WPT sparse paths.")
    parser.add_argument("--unicode-only", action="store_true", help="Only download Unicode tables.")
    parser.add_argument(
        "--update",
        action="store_true",
        help="Advance existing git checkouts to upstream HEAD (default keeps pinned commits).",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.wpt_only and args.unicode_only:
        print("[fetch_specs] Error: --wpt-only and --unicode-only are mutually exclusive.", file=sys.stderr)
        return 2

    if args.unicode_only:
        sync_unicode()
        return 0

    if not args.wpt_only:
        sync_encodings()
        sync_unicode()
        sync_git_sparse(QUICKJS_REPO_URL, ROOT / "third_party" / "quickjs", update_upstream=args.update)
        sync_git_sparse(HTML5LIB_REPO_URL, SPECS_DIR / "html5lib-tests", update_upstream=args.update)

    wpt_dir = SPECS_DIR / "wpt"
    sync_git_sparse(WPT_REPO_URL, wpt_dir, paths=WPT_SPARSE_PATHS, update_upstream=args.update)
    missing = verify_wpt_paths(wpt_dir, WPT_SPARSE_PATHS)
    if missing:
        print(f"[fetch_specs] Warning: missing WPT paths: {', '.join(missing)}", file=sys.stderr)
    else:
        print(f"[fetch_specs] Verified all {len(WPT_SPARSE_PATHS)} WPT sparse paths exist.")

    print("[fetch_specs] Sync complete.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
