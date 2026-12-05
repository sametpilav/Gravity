#!/usr/bin/env python3
"""
Compile WHATWG encodings.json and single-byte index tables into static C++23 lookup tables.
Source: https://encoding.spec.whatwg.org/encodings.json
"""
from __future__ import annotations

import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
SPECS_DIR = ROOT / "third_party" / "specs"
DEFAULT_OUTPUT = ROOT / "src" / "encoding" / "generated_encodings.inc"

CANONICAL_ENUM_MAP = {
    "UTF-8": "GRAVITY_ENC_UTF8",
    "UTF-16LE": "GRAVITY_ENC_UTF16LE",
    "UTF-16BE": "GRAVITY_ENC_UTF16BE",
    "replacement": "GRAVITY_ENC_REPLACEMENT",
    "x-user-defined": "GRAVITY_ENC_X_USER_DEFINED",
    "IBM866": "GRAVITY_ENC_IBM866",
    "ISO-8859-2": "GRAVITY_ENC_ISO_8859_2",
    "ISO-8859-3": "GRAVITY_ENC_ISO_8859_3",
    "ISO-8859-4": "GRAVITY_ENC_ISO_8859_4",
    "ISO-8859-5": "GRAVITY_ENC_ISO_8859_5",
    "ISO-8859-6": "GRAVITY_ENC_ISO_8859_6",
    "ISO-8859-7": "GRAVITY_ENC_ISO_8859_7",
    "ISO-8859-8": "GRAVITY_ENC_ISO_8859_8",
    "ISO-8859-8-I": "GRAVITY_ENC_ISO_8859_8_I",
    "ISO-8859-10": "GRAVITY_ENC_ISO_8859_10",
    "ISO-8859-13": "GRAVITY_ENC_ISO_8859_13",
    "ISO-8859-14": "GRAVITY_ENC_ISO_8859_14",
    "ISO-8859-15": "GRAVITY_ENC_ISO_8859_15",
    "ISO-8859-16": "GRAVITY_ENC_ISO_8859_16",
    "KOI8-R": "GRAVITY_ENC_KOI8_R",
    "KOI8-U": "GRAVITY_ENC_KOI8_U",
    "macintosh": "GRAVITY_ENC_MACINTOSH",
    "windows-874": "GRAVITY_ENC_WINDOWS_874",
    "windows-1250": "GRAVITY_ENC_WINDOWS_1250",
    "windows-1251": "GRAVITY_ENC_WINDOWS_1251",
    "windows-1252": "GRAVITY_ENC_WINDOWS_1252",
    "windows-1253": "GRAVITY_ENC_WINDOWS_1253",
    "windows-1254": "GRAVITY_ENC_WINDOWS_1254",
    "windows-1255": "GRAVITY_ENC_WINDOWS_1255",
    "windows-1256": "GRAVITY_ENC_WINDOWS_1256",
    "windows-1257": "GRAVITY_ENC_WINDOWS_1257",
    "windows-1258": "GRAVITY_ENC_WINDOWS_1258",
    "x-mac-cyrillic": "GRAVITY_ENC_X_MAC_CYRILLIC",
    "GBK": "GRAVITY_ENC_GBK",
    "gb18030": "GRAVITY_ENC_GB18030",
    "Big5": "GRAVITY_ENC_BIG5",
    "EUC-JP": "GRAVITY_ENC_EUC_JP",
    "ISO-2022-JP": "GRAVITY_ENC_ISO_2022_JP",
    "Shift_JIS": "GRAVITY_ENC_SHIFT_JIS",
    "EUC-KR": "GRAVITY_ENC_EUC_KR",
}


def parse_single_byte_index(path: pathlib.Path) -> list[int]:
    table = [0xFFFD] * 128
    if not path.exists():
        return table
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 2:
            continue
        pointer = int(parts[0].strip())
        cp_str = parts[1].strip()
        cp = int(cp_str, 16) if cp_str.lower().startswith("0x") else int(cp_str)
        if 0 <= pointer < 128:
            table[pointer] = cp
    return table


def parse_index_pairs(path: pathlib.Path) -> list[tuple[int, int]]:
    pairs: list[tuple[int, int]] = []
    if not path.exists():
        return pairs
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 2:
            continue
        pointer = int(parts[0].strip())
        cp_str = parts[1].strip()
        cp = int(cp_str, 16) if cp_str.lower().startswith("0x") else int(cp_str)
        pairs.append((pointer, cp))
    pairs.sort(key=lambda item: item[0])
    return pairs


def emit_index_array(lines: list[str], sym: str, pairs: list[tuple[int, int]]) -> None:
    lines.append(f"constexpr size_t {sym}Count = {len(pairs)}U;")
    lines.append(f"constexpr WhatwgPointerEntry {sym}[{max(1, len(pairs))}] = {{")
    if not pairs:
        lines.append("    {0U, 0xFFFDU},")
    else:
        for i in range(0, len(pairs), 6):
            chunk = ", ".join(f"{{{ptr}U, 0x{cp:04X}U}}" for ptr, cp in pairs[i : i + 6])
            lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")


def c_escape(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"')


def generate(specs_dir: pathlib.Path, output_path: pathlib.Path) -> None:
    enc_json = json.loads((specs_dir / "encodings.json").read_text(encoding="utf-8"))

    label_pairs: list[tuple[str, str]] = []
    single_byte_tables: dict[str, list[int]] = {}

    for group in enc_json:
        heading = group["heading"]
        for enc in group["encodings"]:
            name = enc["name"]
            enum_name = CANONICAL_ENUM_MAP[name]
            for label in enc["labels"]:
                label_pairs.append((label.lower(), enum_name))
            if heading == "Legacy single-byte encodings":
                idx_file = specs_dir / f"index-{name.lower()}.txt"
                if idx_file.exists():
                    single_byte_tables[name] = parse_single_byte_index(idx_file)

    label_pairs.sort(key=lambda item: item[0])

    output_path.parent.mkdir(parents=True, exist_ok=True)
    lines: list[str] = [
        "// GENERATED FILE - DO NOT EDIT MANUALLY.",
        "// Source: https://encoding.spec.whatwg.org/encodings.json",
        "",
        "struct WhatwgLabelEntry {",
        "    const char* label;",
        "    size_t label_len;",
        "    GravityEncodingId id;",
        "};",
        "",
        f"constexpr size_t kWhatwgLabelCount = {len(label_pairs)}U;",
        "constexpr WhatwgLabelEntry kWhatwgLabels[kWhatwgLabelCount] = {",
    ]
    for label, enum_name in label_pairs:
        lines.append(f'    {{"{c_escape(label)}", {len(label)}U, {enum_name}}},')
    lines.append("};")
    lines.append("")

    sb_names = sorted(single_byte_tables.keys())
    lines.append("struct WhatwgSingleByteTable {")
    lines.append("    GravityEncodingId id;")
    lines.append("    uint32_t high_map[128];")
    lines.append("};")
    lines.append("")
    lines.append(f"constexpr size_t kSingleByteTableCount = {len(sb_names)}U;")
    lines.append("constexpr WhatwgSingleByteTable kSingleByteTables[kSingleByteTableCount] = {")
    for name in sb_names:
        tbl = single_byte_tables[name]
        lines.append(f"    {{{CANONICAL_ENUM_MAP[name]}, {{")
        for row_start in range(0, 128, 16):
            row = ", ".join(f"0x{cp:04X}U" for cp in tbl[row_start : row_start + 16])
            lines.append(f"        {row},")
        lines.append("    }},")
    lines.append("};")
    lines.append("")

    # Optional multi-byte WHATWG CJK index tables (gated by GRAVITY_HAVE_CJK_ENCODINGS)
    lines.append("#ifdef GRAVITY_HAVE_CJK_ENCODINGS")
    lines.append("struct WhatwgPointerEntry {")
    lines.append("    uint32_t pointer;")
    lines.append("    uint32_t code_point;")
    lines.append("};")
    lines.append("")
    cjk_specs = [
        ("kIdxGb18030", "index-gb18030.txt"),
        ("kIdxGb18030Ranges", "index-gb18030-ranges.txt"),
        ("kIdxBig5", "index-big5.txt"),
        ("kIdxJis0208", "index-jis0208.txt"),
        ("kIdxJis0212", "index-jis0212.txt"),
        ("kIdxIso2022JpKatakana", "index-iso-2022-jp-katakana.txt"),
        ("kIdxEucKr", "index-euc-kr.txt"),
    ]
    cjk_counts: list[int] = []
    for sym, fname in cjk_specs:
        pairs = parse_index_pairs(specs_dir / fname)
        cjk_counts.append(len(pairs))
        emit_index_array(lines, sym, pairs)
    lines.append("#endif /* GRAVITY_HAVE_CJK_ENCODINGS */")
    lines.append("")

    output_path.write_text("\n".join(lines), encoding="utf-8")
    print(
        f"[gen_encodings] Generated {output_path.name}: {len(label_pairs)} labels, "
        f"{len(sb_names)} single-byte tables, CJK entries={sum(cjk_counts)}"
    )


if __name__ == "__main__":
    s_dir = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else SPECS_DIR
    out_p = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else DEFAULT_OUTPUT
    generate(s_dir, out_p)
