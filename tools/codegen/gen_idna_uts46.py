#!/usr/bin/env python3
"""
Generate compact 3-stage O(1) binary radix trie & NFC tables from authoritative Unicode UTS #46 files:
  - IdnaMappingTable.txt
  - UnicodeData.txt
  - CompositionExclusions.txt
  - DerivedJoiningType.txt
"""
from __future__ import annotations

import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
UNICODE_DIR = ROOT / "third_party" / "specs" / "unicode"
OUT_PATH = ROOT / "src" / "url" / "generated_idna_uts46.inc"

MAX_CP = 0x110000
BLOCK_BITS = 6
BLOCK_SIZE = 1 << BLOCK_BITS
MID_BITS = 4
MID_SIZE = 1 << MID_BITS

STATUS_VALID = 0
STATUS_IGNORED = 1
STATUS_MAPPED = 2
STATUS_DISALLOWED = 3
STATUS_DEVIATION = 4

BIDI_OTHER = 0
BIDI_L = 1
BIDI_R_AL = 2
BIDI_AN = 3
BIDI_EN = 4
BIDI_ES_CS_ET_ON_BN = 5
BIDI_NSM = 6

JOIN_U = 0
JOIN_C = 1
JOIN_D = 2
JOIN_L = 3
JOIN_R = 4
JOIN_T = 5

BIDI_MAP = {
    "L": BIDI_L,
    "R": BIDI_R_AL,
    "AL": BIDI_R_AL,
    "AN": BIDI_AN,
    "EN": BIDI_EN,
    "ES": BIDI_ES_CS_ET_ON_BN,
    "CS": BIDI_ES_CS_ET_ON_BN,
    "ET": BIDI_ES_CS_ET_ON_BN,
    "ON": BIDI_ES_CS_ET_ON_BN,
    "BN": BIDI_ES_CS_ET_ON_BN,
    "NSM": BIDI_NSM,
}

JOIN_MAP = {
    "U": JOIN_U,
    "C": JOIN_C,
    "D": JOIN_D,
    "L": JOIN_L,
    "R": JOIN_R,
    "T": JOIN_T,
}


def parse_cp_range(field: str) -> tuple[int, int]:
    field = field.strip()
    if ".." in field:
        a, b = field.split("..", 1)
        return int(a, 16), int(b, 16)
    v = int(field, 16)
    return v, v


def main() -> int:
    for req in ("IdnaMappingTable.txt", "UnicodeData.txt", "CompositionExclusions.txt", "DerivedJoiningType.txt"):
        if not (UNICODE_DIR / req).exists():
            print(f"Missing {UNICODE_DIR / req}; run scripts/fetch_specs.py first.", file=sys.stderr)
            return 1

    # 1. Per-codepoint flat arrays during build time (1.1M entries -> fast direct indexing)
    status_arr = [STATUS_DISALLOWED] * MAX_CP
    ccc_arr = [0] * MAX_CP
    bidi_arr = [BIDI_OTHER] * MAX_CP
    join_arr = [JOIN_U] * MAX_CP
    is_mark_arr = [0] * MAX_CP
    map_idx_arr = [0] * MAX_CP
    map_len_arr = [0] * MAX_CP
    decomp_idx_arr = [0] * MAX_CP
    decomp_len_arr = [0] * MAX_CP

    seq_pool: list[int] = [0]  # index 0 unused sentinel
    seq_cache: dict[tuple[int, ...], int] = {}

    def intern_seq(cps: tuple[int, ...]) -> int:
        if not cps:
            return 0
        if cps in seq_cache:
            return seq_cache[cps]
        off = len(seq_pool)
        seq_pool.extend(cps)
        seq_cache[cps] = off
        return off

    # Parse IdnaMappingTable.txt (UseSTD3ASCIIRules=false semantics for WHATWG URL)
    for raw in (UNICODE_DIR / "IdnaMappingTable.txt").read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        parts = [p.strip() for p in line.split(";")]
        lo, hi = parse_cp_range(parts[0])
        st_name = parts[1]
        map_field = parts[2] if len(parts) > 2 else ""
        if st_name in ("valid", "disallowed_STD3_valid"):
            st = STATUS_VALID
            mapped = ()
        elif st_name == "ignored":
            st = STATUS_IGNORED
            mapped = ()
        elif st_name in ("mapped", "disallowed_STD3_mapped"):
            st = STATUS_MAPPED
            mapped = tuple(int(x, 16) for x in map_field.split()) if map_field else ()
        elif st_name == "deviation":
            st = STATUS_DEVIATION
            mapped = tuple(int(x, 16) for x in map_field.split()) if map_field else ()
        else:
            st = STATUS_DISALLOWED
            mapped = ()
        m_off = intern_seq(mapped)
        m_len = len(mapped)
        for cp in range(lo, hi + 1):
            status_arr[cp] = st
            map_idx_arr[cp] = m_off
            map_len_arr[cp] = m_len

    # Parse CompositionExclusions.txt
    comp_exclusions: set[int] = set()
    for raw in (UNICODE_DIR / "CompositionExclusions.txt").read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if line:
            comp_exclusions.add(int(line.split()[0], 16))

    # Parse UnicodeData.txt (including First/Last ranges)
    ucd_lines = (UNICODE_DIR / "UnicodeData.txt").read_text(encoding="utf-8").splitlines()
    comp_pairs: list[tuple[int, int, int]] = []
    range_start: int | None = None
    for raw in ucd_lines:
        if not raw.strip():
            continue
        cols = raw.split(";")
        cp = int(cols[0], 16)
        name = cols[1]
        cat = cols[2]
        ccc = int(cols[3]) if cols[3] else 0
        bidi = BIDI_MAP.get(cols[4], BIDI_OTHER)
        decomp = cols[5].strip()
        mark = 1 if cat.startswith("M") else 0

        if name.endswith(", First>"):
            range_start = cp
            continue
        if name.endswith(", Last>") and range_start is not None:
            for c in range(range_start, cp + 1):
                ccc_arr[c] = ccc
                bidi_arr[c] = bidi
                is_mark_arr[c] = mark
            range_start = None
            continue

        ccc_arr[cp] = ccc
        bidi_arr[cp] = bidi
        is_mark_arr[cp] = mark

        if decomp and not decomp.startswith("<"):
            d_cps = tuple(int(x, 16) for x in decomp.split())
            d_off = intern_seq(d_cps)
            decomp_idx_arr[cp] = d_off
            decomp_len_arr[cp] = len(d_cps)
            if len(d_cps) == 2 and cp not in comp_exclusions and ccc_arr[d_cps[0]] == 0:
                comp_pairs.append((d_cps[0], d_cps[1], cp))

    # Filter composition pairs where lead ccc == 0 (second check after full ccc table loaded)
    comp_pairs = [(a, b, c) for (a, b, c) in comp_pairs if ccc_arr[a] == 0]
    comp_pairs.sort(key=lambda t: (t[0] << 21) | t[1])

    # Parse DerivedJoiningType.txt
    for raw in (UNICODE_DIR / "DerivedJoiningType.txt").read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line or ";" not in line:
            continue
        rng, jt = [p.strip() for p in line.split(";", 1)]
        lo, hi = parse_cp_range(rng)
        jval = JOIN_MAP.get(jt, JOIN_U)
        for cp in range(lo, hi + 1):
            join_arr[cp] = jval

    # RFC 5892 Joining_Type=T includes Mn/Me/Cf not explicitly listed if needed? Note DerivedJoiningType already sets T!
    # Also mark transparent joiners explicitly from DerivedJoiningType + General_Category fallback:
    # Note: DerivedJoiningType.txt in Unicode 18 already derives T from Mn/Me/Cf except explicit C/D/L/R/U.

    # 2. Deduplicate Meta entries and pack into compact structs
    meta_list: list[tuple[int, int, int, int, int, int, int, int, int]] = []
    meta_map: dict[tuple[int, int, int, int, int, int, int, int, int], int] = {}
    cp_meta = [0] * MAX_CP
    for cp in range(MAX_CP):
        tup = (
            status_arr[cp],
            ccc_arr[cp],
            bidi_arr[cp],
            join_arr[cp],
            is_mark_arr[cp],
            map_len_arr[cp],
            decomp_len_arr[cp],
            map_idx_arr[cp],
            decomp_idx_arr[cp],
        )
        idx = meta_map.get(tup)
        if idx is None:
            idx = len(meta_list)
            meta_list.append(tup)
            meta_map[tup] = idx
        cp_meta[cp] = idx

    # 3. Build deduplicated 3-stage radix trie (64-entry leaves, 16-entry mid nodes, 1088 root entries)
    leaf_blocks: list[tuple[int, ...]] = []
    leaf_map: dict[tuple[int, ...], int] = {}
    num_leaves = MAX_CP // BLOCK_SIZE
    leaf_indices = [0] * num_leaves
    for li in range(num_leaves):
        base = li * BLOCK_SIZE
        blk = tuple(cp_meta[base : base + BLOCK_SIZE])
        bid = leaf_map.get(blk)
        if bid is None:
            bid = len(leaf_blocks)
            leaf_blocks.append(blk)
            leaf_map[blk] = bid
        leaf_indices[li] = bid

    mid_blocks: list[tuple[int, ...]] = []
    mid_map: dict[tuple[int, ...], int] = {}
    num_mids = num_leaves // MID_SIZE
    root_indices = [0] * num_mids
    for mi in range(num_mids):
        base = mi * MID_SIZE
        mblk = tuple(leaf_indices[base : base + MID_SIZE])
        mid = mid_map.get(mblk)
        if mid is None:
            mid = len(mid_blocks)
            mid_blocks.append(mblk)
            mid_map[mblk] = mid
        root_indices[mi] = mid

    # 4. Emit C++ .inc file
    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    lines: list[str] = []
    lines.append("/* Auto-generated by tools/codegen/gen_idna_uts46.py from Unicode UTS #46 / UCD 18.0.0. DO NOT EDIT. */")
    lines.append(f"static constexpr uint32_t kUts46MaxCp = {MAX_CP}U;")
    lines.append(f"static constexpr uint32_t kUts46LeafBits = {BLOCK_BITS}U;")
    lines.append(f"static constexpr uint32_t kUts46LeafMask = {BLOCK_SIZE - 1}U;")
    lines.append(f"static constexpr uint32_t kUts46MidBits = {MID_BITS}U;")
    lines.append(f"static constexpr uint32_t kUts46MidMask = {MID_SIZE - 1}U;")
    lines.append("")
    lines.append("enum Uts46Status : uint8_t {")
    lines.append("    kUts46Valid = 0, kUts46Ignored = 1, kUts46Mapped = 2, kUts46Disallowed = 3, kUts46Deviation = 4")
    lines.append("};")
    lines.append("enum Uts46Bidi : uint8_t {")
    lines.append("    kBidiOther = 0, kBidiL = 1, kBidiRAl = 2, kBidiAn = 3, kBidiEn = 4, kBidiWeakOn = 5, kBidiNsm = 6")
    lines.append("};")
    lines.append("enum Uts46Join : uint8_t {")
    lines.append("    kJoinU = 0, kJoinC = 1, kJoinD = 2, kJoinL = 3, kJoinR = 4, kJoinT = 5")
    lines.append("};")
    lines.append("")
    lines.append("struct Uts46Meta {")
    lines.append("    uint8_t status;")
    lines.append("    uint8_t ccc;")
    lines.append("    uint8_t bidi;")
    lines.append("    uint8_t join_type;")
    lines.append("    uint8_t is_mark;")
    lines.append("    uint8_t map_len;")
    lines.append("    uint8_t decomp_len;")
    lines.append("    uint16_t map_off;")
    lines.append("    uint16_t decomp_off;")
    lines.append("};")
    lines.append("")

    # Emit kUts46CpPool
    lines.append(f"static const uint32_t kUts46CpPool[{len(seq_pool)}] = {{")
    for i in range(0, len(seq_pool), 12):
        chunk = ", ".join(f"0x{v:X}U" for v in seq_pool[i : i + 12])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")

    # Emit kUts46MetaTable
    lines.append(f"static const Uts46Meta kUts46MetaTable[{len(meta_list)}] = {{")
    for tup in meta_list:
        lines.append(
            f"    {{{tup[0]}U, {tup[1]}U, {tup[2]}U, {tup[3]}U, {tup[4]}U, {tup[5]}U, {tup[6]}U, {tup[7]}U, {tup[8]}U}},"
        )
    lines.append("};")
    lines.append("")

    # Emit kUts46Stage1
    lines.append(f"static const uint16_t kUts46Stage1[{len(root_indices)}] = {{")
    for i in range(0, len(root_indices), 16):
        chunk = ", ".join(str(v) for v in root_indices[i : i + 16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")

    # Emit kUts46Stage2
    flat_s2 = [v for blk in mid_blocks for v in blk]
    lines.append(f"static const uint16_t kUts46Stage2[{len(mid_blocks)}][{MID_SIZE}] = {{")
    for blk in mid_blocks:
        lines.append("    {" + ", ".join(str(v) for v in blk) + "},")
    lines.append("};")
    lines.append("")

    # Emit kUts46Stage3
    lines.append(f"static const uint16_t kUts46Stage3[{len(leaf_blocks)}][{BLOCK_SIZE}] = {{")
    for blk in leaf_blocks:
        lines.append("    {" + ", ".join(str(v) for v in blk) + "},")
    lines.append("};")
    lines.append("")

    # Emit kUts46NfcCompPairs
    lines.append("struct Uts46CompPair { uint64_t key; uint32_t composed; };")
    lines.append(f"static const Uts46CompPair kUts46NfcCompPairs[{len(comp_pairs)}] = {{")
    for a, b, c in comp_pairs:
        key = (a << 21) | b
        lines.append(f"    {{0x{key:X}ULL, 0x{c:X}U}},")
    lines.append("};")
    lines.append("")
    lines.append("static inline const Uts46Meta& uts46_lookup(uint32_t cp) noexcept {")
    lines.append("    if (cp >= kUts46MaxCp) return kUts46MetaTable[0];")
    lines.append("    const uint16_t mid = kUts46Stage1[cp >> (kUts46LeafBits + kUts46MidBits)];")
    lines.append("    const uint16_t leaf = kUts46Stage2[mid][(cp >> kUts46LeafBits) & kUts46MidMask];")
    lines.append("    return kUts46MetaTable[kUts46Stage3[leaf][cp & kUts46LeafMask]];")
    lines.append("}")

    OUT_PATH.write_text("\n".join(lines) + "\n", encoding="utf-8")
    est_bytes = (
        len(seq_pool) * 4
        + len(meta_list) * 12
        + len(root_indices) * 2
        + len(flat_s2) * 2
        + len(leaf_blocks) * BLOCK_SIZE * 2
        + len(comp_pairs) * 16
    )
    print(
        f"[gen_idna_uts46] Generated {OUT_PATH.name}: {len(meta_list)} metas, "
        f"{len(mid_blocks)} mid blocks, {len(leaf_blocks)} leaf blocks, {len(comp_pairs)} NFC pairs "
        f"(~{est_bytes / 1024:.1f} KiB static ROM)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
