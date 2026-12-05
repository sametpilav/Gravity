#!/usr/bin/env python3
"""
Compile WHATWG entities.json into a static, zero-allocation deterministic prefix trie.
Guarantees O(L) worst-case longest-match lookup (L = max entity length).
"""
from __future__ import annotations

import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
DEFAULT_INPUT = ROOT / "third_party" / "specs" / "entities.json"
DEFAULT_OUTPUT = ROOT / "src" / "html" / "generated_entities.inc"


class TrieNode:
    __slots__ = ("edges", "cp0", "cp1", "has_value", "ends_semicolon")

    def __init__(self) -> None:
        self.edges: dict[int, int] = {}
        self.cp0: int = 0
        self.cp1: int = 0
        self.has_value: bool = False
        self.ends_semicolon: bool = False


def generate(input_path: pathlib.Path, output_path: pathlib.Path) -> None:
    raw = json.loads(input_path.read_text(encoding="utf-8"))
    nodes: list[TrieNode] = [TrieNode()]
    max_len = 0

    for key, val in raw.items():
        if not key.startswith("&"):
            raise ValueError(f"Unexpected entity key without '&': {key!r}")
        name = key[1:]
        if len(name) > max_len:
            max_len = len(name)
        codepoints = val["codepoints"]
        if not (1 <= len(codepoints) <= 2):
            raise ValueError(f"Entity {key!r} has {len(codepoints)} codepoints; update generator")

        cur = 0
        for b in name.encode("ascii"):
            nxt = nodes[cur].edges.get(b)
            if nxt is None:
                nxt = len(nodes)
                nodes[cur].edges[b] = nxt
                nodes.append(TrieNode())
            cur = nxt

        nodes[cur].has_value = True
        nodes[cur].cp0 = int(codepoints[0])
        nodes[cur].cp1 = int(codepoints[1]) if len(codepoints) > 1 else 0
        nodes[cur].ends_semicolon = name.endswith(";")

    flat_edges: list[tuple[int, int]] = []
    node_records: list[tuple[int, int, int, int, int, int]] = []
    for node in nodes:
        first_edge = len(flat_edges)
        sorted_items = sorted(node.edges.items(), key=lambda kv: kv[0])
        for ch, target in sorted_items:
            flat_edges.append((ch, target))
        edge_count = len(sorted_items)
        node_records.append(
            (
                first_edge,
                edge_count,
                node.cp0,
                node.cp1,
                1 if node.has_value else 0,
                1 if node.ends_semicolon else 0,
            )
        )

    output_path.parent.mkdir(parents=True, exist_ok=True)
    lines: list[str] = [
        "// GENERATED FILE - DO NOT EDIT MANUALLY.",
        "// Source: https://html.spec.whatwg.org/entities.json (WHATWG HTML 13.5)",
        f"constexpr size_t kEntityMaxNameLength = {max_len}U;",
        f"constexpr size_t kEntityTrieNodeCount = {len(node_records)}U;",
        f"constexpr size_t kEntityTrieEdgeCount = {len(flat_edges)}U;",
        "",
        "struct EntityTrieEdge {",
        "    uint8_t ch;",
        "    uint32_t next_node;",
        "};",
        "",
        "struct EntityTrieNode {",
        "    uint32_t first_edge;",
        "    uint16_t edge_count;",
        "    uint8_t has_value;",
        "    uint8_t ends_semicolon;",
        "    uint32_t cp0;",
        "    uint32_t cp1;",
        "};",
        "",
        "constexpr EntityTrieEdge kEntityTrieEdges[kEntityTrieEdgeCount] = {",
    ]
    for ch, target in flat_edges:
        lines.append(f"    {{{ch}U, {target}U}},")
    lines.append("};")
    lines.append("")
    lines.append("constexpr EntityTrieNode kEntityTrieNodes[kEntityTrieNodeCount] = {")
    for first_edge, edge_count, cp0, cp1, has_val, ends_semi in node_records:
        lines.append(
            f"    {{{first_edge}U, {edge_count}U, {has_val}U, {ends_semi}U, {cp0}U, {cp1}U}},"
        )
    lines.append("};")
    lines.append("")

    output_path.write_text("\n".join(lines), encoding="utf-8")
    print(
        f"[gen_entities] Generated {output_path.name}: {len(node_records)} nodes, "
        f"{len(flat_edges)} edges, max_len={max_len}"
    )


if __name__ == "__main__":
    in_p = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_INPUT
    out_p = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else DEFAULT_OUTPUT
    generate(in_p, out_p)
