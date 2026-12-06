#!/usr/bin/env python3
"""
Fetch authoritative WHATWG specifications & official HTML5 conformance suites into Gravity/third_party/specs.
Never modifies anything outside Gravity.
"""
from __future__ import annotations

import json
import pathlib
import subprocess
import sys
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
SPECS_DIR = ROOT / "third_party" / "specs"


def download_file(url: str, dest: pathlib.Path) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    print(f"[fetch_specs] Downloading {url} -> {dest}")
    req = urllib.request.Request(url, headers={"User-Agent": "GravitySpecSync/1.0"})
    with urllib.request.urlopen(req, timeout=60) as resp:
        data = resp.read()
    dest.write_bytes(data)
    print(f"[fetch_specs] Wrote {len(data)} bytes to {dest.name}")


def sync_git_sparse(repo_url: str, dest: pathlib.Path, paths: list[str] | None = None) -> None:
    if (dest / ".git").exists():
        print(f"[fetch_specs] Updating {dest}")
        if paths:
            subprocess.run(["git", "-C", str(dest), "sparse-checkout", "set", *paths], check=True)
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


def main() -> int:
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

    # Multi-byte CJK WHATWG encoding index tables (Encoding spec sections 9-12)
    cjk_indexes = [
        "gb18030",
        "gb18030-ranges",
        "big5",
        "jis0208",
        "jis0212",
        "iso-2022-jp-katakana",
        "euc-kr",
    ]
    for slug in cjk_indexes:
        url = f"https://encoding.spec.whatwg.org/index-{slug}.txt"
        dest = SPECS_DIR / f"index-{slug}.txt"
        try:
            download_file(url, dest)
        except Exception as exc:
            print(f"[fetch_specs] Note: {url} skipped ({exc})")

    # Unicode UTS #46 & UCD tables for compact full IDNA binary trie
    unicode_files = [
        ("IdnaMappingTable.txt", "https://www.unicode.org/Public/idna/latest/IdnaMappingTable.txt"),
        ("UnicodeData.txt", "https://www.unicode.org/Public/UCD/latest/ucd/UnicodeData.txt"),
        ("CompositionExclusions.txt", "https://www.unicode.org/Public/UCD/latest/ucd/CompositionExclusions.txt"),
        ("DerivedJoiningType.txt", "https://www.unicode.org/Public/UCD/latest/ucd/extracted/DerivedJoiningType.txt"),
    ]
    for fname, url in unicode_files:
        try:
            download_file(url, SPECS_DIR / "unicode" / fname)
        except Exception as exc:
            print(f"[fetch_specs] Note: {url} skipped ({exc})")

    sync_git_sparse("https://github.com/quickjs-ng/quickjs.git", ROOT / "third_party" / "quickjs")
    sync_git_sparse("https://github.com/html5lib/html5lib-tests.git", SPECS_DIR / "html5lib-tests")
    sync_git_sparse(
        "https://github.com/web-platform-tests/wpt.git",
        SPECS_DIR / "wpt",
        paths=[
            "html/syntax/parsing",
            "url",
            "css/selectors",
            "css/support",
            "css/css-cascade",
            "css/css-values",
            "css/css-flexbox",
            "css/css-grid",
            "css/css-tables",
            "css/css-position",
            "css/css-color",
            "css/css-backgrounds",
            "css/css-text",
            "css/css-transforms",
            "css/css-writing-modes",
            "css/css-multicol",
            "css/css-images",
            "css/css-sizing",
            "css/css-align",
            "css/css-contain",
            "css/css-anchor-position",
            "dom",
            "fetch/api/cors",
        ],
    )
    print("[fetch_specs] Sync complete.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
