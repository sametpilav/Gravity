#include "css_cascade_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

constexpr std::string_view kDeferredElemDeclPrefix = "@el:";
constexpr std::string_view kDeferredBeforeDeclPrefix = "@pb:";
constexpr std::string_view kDeferredAfterDeclPrefix = "@pa:";

} /* namespace */

namespace gravity::css_internal {

namespace {

/* CSS Contain 2 / CSS Display 3 / WHATWG Compat named helpers */
constexpr uint8_t kBreakInsideAvoidBit = 1U;
constexpr size_t kAspectRatioFmtBufCap = 48U;

bool parse_display_kw(std::string_view kw, GravityCssDisplay& out) noexcept {
    if (kw == "none") { out = GRAVITY_DISPLAY_NONE; return true; }
    if (kw == "block") { out = GRAVITY_DISPLAY_BLOCK; return true; }
    if (kw == "flow-root") { out = GRAVITY_DISPLAY_FLOW_ROOT; return true; }
    if (kw == "inline") { out = GRAVITY_DISPLAY_INLINE; return true; }
    if (kw == "inline-block") { out = GRAVITY_DISPLAY_INLINE_BLOCK; return true; }
    if (kw == "flex" || kw == "-webkit-flex" || kw == "-webkit-box") { out = GRAVITY_DISPLAY_FLEX; return true; }
    if (kw == "inline-flex" || kw == "-webkit-inline-flex" || kw == "-webkit-inline-box") {
        out = GRAVITY_DISPLAY_INLINE_FLEX;
        return true;
    }
    if (kw == "grid" || kw == "grid-lanes") { out = GRAVITY_DISPLAY_GRID; return true; }
    if (kw == "inline-grid" || kw == "inline-grid-lanes") { out = GRAVITY_DISPLAY_INLINE_GRID; return true; }
    if (kw == "list-item") { out = GRAVITY_DISPLAY_LIST_ITEM; return true; }
    if (kw == "table") { out = GRAVITY_DISPLAY_TABLE; return true; }
    if (kw == "inline-table") { out = GRAVITY_DISPLAY_INLINE_TABLE; return true; }
    if (kw == "table-row") { out = GRAVITY_DISPLAY_TABLE_ROW; return true; }
    if (kw == "table-cell") { out = GRAVITY_DISPLAY_TABLE_CELL; return true; }
    if (kw == "table-header-group") { out = GRAVITY_DISPLAY_TABLE_HEADER_GROUP; return true; }
    if (kw == "table-row-group") { out = GRAVITY_DISPLAY_TABLE_ROW_GROUP; return true; }
    if (kw == "table-footer-group") { out = GRAVITY_DISPLAY_TABLE_FOOTER_GROUP; return true; }
    if (kw == "table-caption") { out = GRAVITY_DISPLAY_TABLE_CAPTION; return true; }
    if (kw == "table-column") { out = GRAVITY_DISPLAY_TABLE_COLUMN; return true; }
    if (kw == "table-column-group") { out = GRAVITY_DISPLAY_TABLE_COLUMN_GROUP; return true; }
    if (kw == "contents") { out = GRAVITY_DISPLAY_CONTENTS; return true; }
    return false;
}

bool parse_display_tokens(const std::vector<Token>& tokens,
                          GravityCssDisplay& out,
                          bool& out_grid_lanes,
                          bool& out_legacy_box,
                          bool& out_run_in,
                          bool& out_list_item_flow_root,
                          bool& out_inline_list_item) noexcept {
    out_grid_lanes = false;
    out_legacy_box = false;
    out_run_in = false;
    out_list_item_flow_root = false;
    out_inline_list_item = false;
    std::vector<std::string> kws;
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Ident) kws.push_back(ascii_lower(t.text));
        else if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Eof) return false;
    }
    if (kws.size() == 1U) {
        const std::string& kw = kws[0];
        if (kw == "run-in") {
            out = GRAVITY_DISPLAY_BLOCK;
            out_run_in = true;
            return true;
        }
        if (!parse_display_kw(kw, out)) return false;
        out_grid_lanes = (kw == "grid-lanes" || kw == "inline-grid-lanes");
        out_legacy_box = (kw == "-webkit-box" || kw == "-webkit-inline-box");
        return true;
    }
    if (kws.size() == 2U || kws.size() == 3U) {
        bool has_inline = false;
        bool has_block = false;
        bool has_run_in = false;
        bool has_list_item = false;
        std::string inner;
        for (const std::string& w : kws) {
            if (w == "inline") {
                if (has_inline || has_block || has_run_in) return false;
                has_inline = true;
            } else if (w == "block") {
                if (has_inline || has_block || has_run_in) return false;
                has_block = true;
            } else if (w == "run-in") {
                if (has_inline || has_block || has_run_in) return false;
                has_run_in = true;
            } else if (w == "list-item") {
                if (has_list_item) return false;
                has_list_item = true;
            } else if (inner.empty()) {
                inner = w;
            } else {
                return false;
            }
        }
        if (has_list_item) {
            /* CSS Display 3 §2: <display-listitem> = <display-outside>? && [ flow | flow-root ]? && list-item */
            if (!inner.empty() && inner != "flow" && inner != "flow-root") return false;
            out = GRAVITY_DISPLAY_LIST_ITEM;
            out_run_in = has_run_in;
            out_list_item_flow_root = (inner == "flow-root");
            out_inline_list_item = has_inline;
            return true;
        }
        if (kws.size() != 2U || (!has_inline && !has_block && !has_run_in) || inner.empty()) return false;
        if (has_run_in) {
            if (inner == "flow") { out = GRAVITY_DISPLAY_BLOCK; out_run_in = true; return true; }
            if (inner == "flow-root") { out = GRAVITY_DISPLAY_FLOW_ROOT; out_run_in = true; return true; }
            return false;
        }
        if (inner == "flow") { out = has_inline ? GRAVITY_DISPLAY_INLINE : GRAVITY_DISPLAY_BLOCK; return true; }
        if (inner == "flow-root") { out = has_inline ? GRAVITY_DISPLAY_INLINE_BLOCK : GRAVITY_DISPLAY_FLOW_ROOT; return true; }
        if (inner == "flex") { out = has_inline ? GRAVITY_DISPLAY_INLINE_FLEX : GRAVITY_DISPLAY_FLEX; return true; }
        if (inner == "table") { out = has_inline ? GRAVITY_DISPLAY_INLINE_TABLE : GRAVITY_DISPLAY_TABLE; return true; }
        if (inner == "grid" || inner == "grid-lanes") {
            out = has_inline ? GRAVITY_DISPLAY_INLINE_GRID : GRAVITY_DISPLAY_GRID;
            out_grid_lanes = (inner == "grid-lanes");
            return true;
        }
    }
    return false;
}

bool is_table_internal_display(GravityCssDisplay d) noexcept {
    return d == GRAVITY_DISPLAY_TABLE_ROW || d == GRAVITY_DISPLAY_TABLE_CELL ||
           d == GRAVITY_DISPLAY_TABLE_ROW_GROUP || d == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
           d == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP || d == GRAVITY_DISPLAY_TABLE_COLUMN ||
           d == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP || d == GRAVITY_DISPLAY_TABLE_CAPTION;
}

bool is_legend_element(const GravityDocument* doc, GravityAtom tag) noexcept {
    if (doc == nullptr || tag == GRAVITY_ATOM_INVALID) return false;
    const GravityStrSpan nm = gravity_atom_name(gravity_document_atoms_const(doc), tag);
    return nm.data != nullptr && std::string_view(nm.data, nm.length) == "legend";
}

bool is_ruby_non_containable(GravityAtom tag,
                             GravityCssDisplay display,
                             PropMap& prop_map) noexcept {
    if (tag == GRAVITY_ATOM_RB || tag == GRAVITY_ATOM_RT ||
        tag == GRAVITY_ATOM_RTC || tag == GRAVITY_ATOM_RP) {
        return true;
    }
    if (tag == GRAVITY_ATOM_RUBY && display == GRAVITY_DISPLAY_INLINE) {
        return true;
    }
    if (auto it = prop_map.find("display"); it != prop_map.end() && !it->second.empty()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        if (w != nullptr) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "ruby" || kw == "ruby-base" || kw == "ruby-text" ||
                kw == "ruby-base-container" || kw == "ruby-text-container") {
                return true;
            }
        }
    }
    return false;
}

bool is_replaced_or_widget_element(const GravityDocument* doc, GravityAtom tag) noexcept {
    if (tag == GRAVITY_ATOM_IMG || tag == GRAVITY_ATOM_SVG || tag == GRAVITY_ATOM_IFRAME ||
        tag == GRAVITY_ATOM_EMBED || tag == GRAVITY_ATOM_OBJECT || tag == GRAVITY_ATOM_INPUT ||
        tag == GRAVITY_ATOM_SELECT || tag == GRAVITY_ATOM_TEXTAREA || tag == GRAVITY_ATOM_BUTTON) {
        return true;
    }
    if (doc != nullptr && tag != GRAVITY_ATOM_INVALID) {
        const GravityStrSpan nm = gravity_atom_name(gravity_document_atoms_const(doc), tag);
        if (nm.data != nullptr) {
            const std::string_view sv(nm.data, nm.length);
            if (sv == "canvas" || sv == "video" || sv == "audio") {
                return true;
            }
        }
    }
    return false;
}

GravityCssAlign parse_align_kw(std::string_view kw, GravityCssAlign fallback) noexcept {
    if (kw == "stretch" || kw == "normal") return GRAVITY_ALIGN_STRETCH;
    if (kw == "flex-start" || kw == "flow-start" || kw == "start" || kw == "self-start" || kw == "left") {
        return GRAVITY_ALIGN_FLEX_START;
    }
    if (kw == "flex-end" || kw == "flow-end" || kw == "end" || kw == "self-end" || kw == "right") {
        return GRAVITY_ALIGN_FLEX_END;
    }
    if (kw == "center") return GRAVITY_ALIGN_CENTER;
    if (kw == "space-between") return GRAVITY_ALIGN_SPACE_BETWEEN;
    if (kw == "space-around") return GRAVITY_ALIGN_SPACE_AROUND;
    if (kw == "space-evenly") return GRAVITY_ALIGN_SPACE_EVENLY;
    if (kw == "baseline") return GRAVITY_ALIGN_BASELINE;
    return fallback;
}

bool parse_align_value(const std::vector<Token>& tokens,
                       GravityCssAlign fallback,
                       bool allow_left_right,
                       GravityCssAlign& out_align,
                       uint8_t& out_flags,
                       bool allow_overflow_normal = false) noexcept {
    out_align = fallback;
    out_flags = GRAVITY_ALIGN_FLAG_NONE;
    std::vector<std::string> idents;
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Ident) {
            idents.push_back(ascii_lower(t.text));
        } else if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Eof) {
            return false;
        }
    }
    if (idents.empty()) return false;
    if (idents.size() == 2U && idents[1] == "baseline" &&
        (idents[0] == "first" || idents[0] == "last")) {
        out_align = GRAVITY_ALIGN_BASELINE;
        if (idents[0] == "last") out_flags |= GRAVITY_ALIGN_FLAG_LAST_BASELINE;
        return true;
    }
    if (allow_left_right && idents.size() == 2U &&
        (idents[0] == "legacy" || idents[1] == "legacy")) {
        const std::string& side = (idents[0] == "legacy") ? idents[1] : idents[0];
        if (side == "left") {
            out_align = GRAVITY_ALIGN_FLEX_START;
            out_flags |= GRAVITY_ALIGN_FLAG_PHYSICAL_LR;
            return true;
        }
        if (side == "right") {
            out_align = GRAVITY_ALIGN_FLEX_END;
            out_flags |= GRAVITY_ALIGN_FLAG_PHYSICAL_LR;
            return true;
        }
        if (side == "center") {
            out_align = GRAVITY_ALIGN_CENTER;
            return true;
        }
        return false;
    }
    size_t idx = 0U;
    bool has_overflow_kw = false;
    if ((idents[0] == "safe" || idents[0] == "unsafe") && idents.size() == 2U) {
        out_flags |= (idents[0] == "safe") ? static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_SAFE)
                                           : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_UNSAFE);
        has_overflow_kw = true;
        idx = 1U;
    } else if (idents.size() != 1U) {
        return false;
    }
    const std::string& kw = idents[idx];
    if (has_overflow_kw && ((!allow_overflow_normal && kw == "normal") ||
                            kw == "stretch" || kw == "baseline" ||
                            kw == "space-between" || kw == "space-around" || kw == "space-evenly")) {
        return false;
    }
    if (kw == "normal") {
        out_align = GRAVITY_ALIGN_STRETCH;
        out_flags |= GRAVITY_ALIGN_FLAG_NORMAL;
        return true;
    }
    if (kw == "stretch") {
        out_align = GRAVITY_ALIGN_STRETCH;
        return true;
    }
    if (kw == "self-start") {
        out_align = GRAVITY_ALIGN_FLEX_START;
        out_flags |= GRAVITY_ALIGN_FLAG_SELF_DIR;
        return true;
    }
    if (kw == "self-end") {
        out_align = GRAVITY_ALIGN_FLEX_END;
        out_flags |= GRAVITY_ALIGN_FLAG_SELF_DIR;
        return true;
    }
    if (kw == "left") {
        if (!allow_left_right) return false;
        out_align = GRAVITY_ALIGN_FLEX_START;
        out_flags |= GRAVITY_ALIGN_FLAG_PHYSICAL_LR;
        return true;
    }
    if (kw == "right") {
        if (!allow_left_right) return false;
        out_align = GRAVITY_ALIGN_FLEX_END;
        out_flags |= GRAVITY_ALIGN_FLAG_PHYSICAL_LR;
        return true;
    }
    if (kw == "start") {
        out_align = GRAVITY_ALIGN_FLEX_START;
        out_flags |= GRAVITY_ALIGN_FLAG_LOGICAL_START_END;
        return true;
    }
    if (kw == "end") {
        out_align = GRAVITY_ALIGN_FLEX_END;
        out_flags |= GRAVITY_ALIGN_FLAG_LOGICAL_START_END;
        return true;
    }
    if (kw == "anchor-center") {
        out_align = GRAVITY_ALIGN_CENTER;
        out_flags |= GRAVITY_ALIGN_FLAG_ANCHOR_CENTER;
        return true;
    }
    if (kw == "flex-start" || kw == "flow-start" || kw == "flex-end" || kw == "flow-end" ||
        kw == "center" || kw == "space-between" || kw == "space-around" ||
        kw == "space-evenly" || kw == "baseline") {
        out_align = parse_align_kw(kw, fallback);
        return true;
    }
    return false;
}

void parse_grid_line_side_tokens(const std::vector<Token>& toks,
                                 size_t lo,
                                 size_t hi,
                                 ParsedPlacementSide& out,
                                 const GravityCssCalcContext* calc_ctx = nullptr) {
    out = ParsedPlacementSide{};
    bool saw_span = false;
    bool saw_num = false;
    int32_t num_val = 0;
    std::string ident_val;
    bool saw_auto = false;
    for (size_t k = lo; k < hi; ++k) {
        if (toks[k].kind == TokenKind::Whitespace) continue;
        if (toks[k].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(toks[k].text);
            if (lw == "span") {
                saw_span = true;
            } else if (lw == "auto") {
                saw_auto = true;
            } else {
                ident_val = toks[k].text;
            }
        } else if (toks[k].kind == TokenKind::Number) {
            num_val = static_cast<int32_t>(std::lround(toks[k].number_value));
            saw_num = true;
        } else if (toks[k].kind == TokenKind::Function &&
                   is_css_math_function_name(ascii_lower(toks[k].text))) {
            size_t depth = 1U;
            size_t cp = k + 1U;
            while (cp < hi && depth > 0U) {
                if (toks[cp].kind == TokenKind::Function || toks[cp].kind == TokenKind::LeftParen) {
                    ++depth;
                } else if (toks[cp].kind == TokenKind::RightParen) {
                    --depth;
                    if (depth == 0U) break;
                }
                ++cp;
            }
            if (cp < hi && depth == 0U) {
                GravityCssCalcContext cctx{};
                if (calc_ctx != nullptr) {
                    cctx = *calc_ctx;
                } else {
                    cctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
                    cctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
                    cctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
                    cctx.font_px = cctx.root_font_px;
                }
                const std::vector<Token> sub_toks(toks.begin() + static_cast<ptrdiff_t>(k),
                                                  toks.begin() + static_cast<ptrdiff_t>(cp + 1U));
                double dv = 0.0;
                if (parse_scalar_number_ex(sub_toks, cctx, false, dv) && std::isfinite(dv)) {
                    num_val = static_cast<int32_t>(std::lround(dv));
                    saw_num = true;
                }
                k = cp;
            }
        }
    }
    if (saw_auto && !saw_span && !saw_num && ident_val.empty()) {
        out.is_auto = true;
        return;
    }
    out.is_span = saw_span;
    out.has_explicit_num = saw_num;
    out.ident = std::move(ident_val);
    if (saw_span) {
        out.num = saw_num ? std::max(1, num_val) : 1;
    } else if (!out.ident.empty()) {
        out.num = saw_num ? (num_val == 0 ? 1 : num_val) : 1;
    } else {
        out.num = saw_num ? num_val : 0;
        if (!saw_num) out.is_auto = true;
    }
}

void parse_grid_line_pair_ex(const std::vector<Token>& tokens,
                             int32_t& out_start,
                             int32_t& out_end,
                             bool& out_end_is_span,
                             ParsedPlacementSide* out_start_spec = nullptr,
                             ParsedPlacementSide* out_end_spec = nullptr,
                             const GravityCssCalcContext* calc_ctx = nullptr) {
    /* Handles: `<int>`, `<ident>`, `<ident> <int>`, `span <int|ident>`, `... / ...` */
    out_end_is_span = false;
    size_t slash = tokens.size();
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::Delim && tokens[i].delim == '/') {
            slash = i;
            break;
        }
    }
    ParsedPlacementSide s_spec{};
    ParsedPlacementSide e_spec{};
    e_spec.is_auto = true;
    parse_grid_line_side_tokens(tokens, 0U, slash, s_spec, calc_ctx);
    if (slash < tokens.size()) {
        parse_grid_line_side_tokens(tokens, slash + 1U, tokens.size(), e_spec, calc_ctx);
    } else if (s_spec.is_span) {
        /* Single `span ...` without `/` maps start=auto, end=span */
        e_spec = s_spec;
        s_spec = ParsedPlacementSide{};
        s_spec.is_auto = true;
    } else if (!e_spec.is_span && !s_spec.ident.empty()) {
        /* CSS Grid §8.4: `grid-column: <custom-ident>` sets end to `<custom-ident>` too */
        e_spec = s_spec;
    }
    if (s_spec.ident.empty() && !s_spec.is_auto && !s_spec.is_span) {
        out_start = s_spec.num;
    }
    if (e_spec.is_span && e_spec.ident.empty()) {
        out_end = -std::max(1, e_spec.num);
        out_end_is_span = true;
    } else if (e_spec.ident.empty() && !e_spec.is_auto) {
        out_end = e_spec.num;
        out_end_is_span = false;
    }
    if (out_start_spec != nullptr) *out_start_spec = std::move(s_spec);
    if (out_end_spec != nullptr) *out_end_spec = std::move(e_spec);
}

void parse_grid_template_areas(const std::vector<Token>& tokens,
                               GridAreaMap& out_areas,
                               size_t* out_cols = nullptr,
                               size_t* out_rows = nullptr,
                               std::string* out_canon_css = nullptr) {
    out_areas.clear();
    if (out_cols != nullptr) *out_cols = 0U;
    if (out_rows != nullptr) *out_rows = 0U;
    if (out_canon_css != nullptr) out_canon_css->clear();
    std::unordered_map<std::string, int32_t> cell_counts;
    int32_t row = 1;
    int32_t expected_cols = -1;
    std::string canon_all;
    auto is_area_ws = [](unsigned char ch) noexcept {
        return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
    };
    auto is_area_name_ch = [](unsigned char ch) noexcept {
        return (ch >= 0x80U) || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
    };
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Whitespace) continue;
        if (t.kind != TokenKind::String || t.text.empty()) {
            out_areas.clear();
            return;
        }
        int32_t col = 1;
        std::string row_str;
        size_t i = 0U;
        while (i < t.text.size()) {
            while (i < t.text.size() && is_area_ws(static_cast<unsigned char>(t.text[i]))) ++i;
            if (i >= t.text.size()) break;
            if (t.text[i] == '.') {
                while (i < t.text.size() && t.text[i] == '.') ++i;
                if (!row_str.empty()) row_str.push_back(' ');
                row_str.push_back('.');
                ++col;
            } else if (is_area_name_ch(static_cast<unsigned char>(t.text[i]))) {
                const size_t s = i;
                while (i < t.text.size() && is_area_name_ch(static_cast<unsigned char>(t.text[i]))) ++i;
                const std::string cell = t.text.substr(s, i - s);
                auto it = out_areas.find(cell);
                if (it == out_areas.end()) {
                    out_areas[cell] = GridAreaRect{row, row + 1, col, col + 1};
                } else {
                    it->second.row_start = std::min(it->second.row_start, row);
                    it->second.row_end = std::max(it->second.row_end, row + 1);
                    it->second.col_start = std::min(it->second.col_start, col);
                    it->second.col_end = std::max(it->second.col_end, col + 1);
                }
                ++cell_counts[cell];
                if (!row_str.empty()) row_str.push_back(' ');
                row_str.append(cell);
                ++col;
            } else {
                out_areas.clear();
                return;
            }
        }
        const int32_t row_cols = col - 1;
        if (row_cols <= 0 || (expected_cols >= 0 && row_cols != expected_cols)) {
            out_areas.clear();
            return;
        }
        expected_cols = row_cols;
        if (out_canon_css != nullptr) {
            if (!canon_all.empty()) canon_all.push_back(' ');
            canon_all.push_back('"');
            canon_all.append(row_str);
            canon_all.push_back('"');
        }
        ++row;
    }
    if (expected_cols <= 0 || row <= 1) {
        out_areas.clear();
        return;
    }
    for (const auto& [name, rect] : out_areas) {
        const int64_t expected_cells =
            static_cast<int64_t>(rect.row_end - rect.row_start) *
            static_cast<int64_t>(rect.col_end - rect.col_start);
        if (static_cast<int64_t>(cell_counts[name]) != expected_cells) {
            out_areas.clear();
            return;
        }
    }
    if (out_cols != nullptr) *out_cols = static_cast<size_t>(expected_cols);
    if (out_rows != nullptr) *out_rows = static_cast<size_t>(row - 1);
    if (out_canon_css != nullptr) *out_canon_css = std::move(canon_all);
}

bool tokens_contain_anchor_fn(const std::vector<Token>& tokens,
                              bool allow_anchor,
                              bool allow_anchor_size) noexcept {
    for (const Token& tk : tokens) {
        if (tk.kind != TokenKind::Function) continue;
        const std::string lw = ascii_lower(tk.text);
        if ((allow_anchor && lw == "anchor") || (allow_anchor_size && lw == "anchor-size")) {
            return true;
        }
    }
    return false;
}

void apply_box_len(CascadeApplyContext& ctx,
                   const std::string& prop,
                   bool allow_auto,
                   GravityCssLength& dst,
                   GravityCssLength init_val,
                   GravityCssLength parent_val,
                   bool* out_explicit_non_auto = nullptr,
                   GravityCssAnchorSpec* out_anchor = nullptr,
                   bool is_anchor_size = false) {
    PropMap& prop_map = ctx.prop_map;
    const GravityNodeId node = ctx.node;
    GravityStyleTree* const out_tree = ctx.out_tree;
    GravityComputedStyleExt& ext = ctx.ext;
    const GravityCssCalcContext& elem_ctx = ctx.elem_ctx;
    const CssFontMetricHint& font_metric_hint = ctx.font_metric_hint;
    auto ctx_for_cand = [&](const CandidateDecl* cd) noexcept {
        return ctx.ctx_for_cand(cd);
    };

        if (out_explicit_non_auto != nullptr) *out_explicit_non_auto = false;
        if (out_anchor != nullptr) *out_anchor = GravityCssAnchorSpec{};
        auto it = prop_map.find(prop);
        if (it == prop_map.end() || it->second.empty()) {
            dst = init_val;
            return;
        }
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword(prop, false, &cand);
            if (mode == 1) {
                dst = parent_val;
                return;
            }
            if (mode == 2) {
                dst = init_val;
                return;
            }
            if (out_anchor != nullptr) {
                GravityCssAnchorSpec aspec{};
                GravityCssLength fb_len{};
                bool has_fb = false;
                if (parse_anchor_function_tokens(cand.tokens, elem_ctx, is_anchor_size, aspec, fb_len,
                                                 has_fb)) {
                    *out_anchor = aspec;
                    dst = has_fb ? fb_len : init_val;
                    return;
                }
            }
            const bool allow_anchor_inset_fn =
                (prop == "top" || prop == "right" || prop == "bottom" || prop == "left");
            const bool allow_anchor_size_fn =
                (prop == "width" || prop == "height" || prop == "min-width" || prop == "max-width" ||
                 prop == "min-height" || prop == "max-height");
            if ((allow_anchor_inset_fn || allow_anchor_size_fn) &&
                tokens_contain_anchor_fn(cand.tokens, allow_anchor_inset_fn, allow_anchor_size_fn)) {
                if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                    DeferredCalcEntry dce;
                    dce.tokens = cand.tokens;
                    dce.ctx = ctx_for_cand(&cand);
                    dce.metric_hint = font_metric_hint;
                    dce.allow_auto = allow_auto;
                    out_tree->deferred_calcs[node][prop] = std::move(dce);
                }
                dst = init_val;
                return;
            }
            auto calc_size_slot_for_prop = [](std::string_view pname) noexcept -> int {
                if (pname == "width") return GRAVITY_CALCSIZE_SLOT_WIDTH;
                if (pname == "height") return GRAVITY_CALCSIZE_SLOT_HEIGHT;
                if (pname == "min-width") return GRAVITY_CALCSIZE_SLOT_MIN_WIDTH;
                if (pname == "max-width") return GRAVITY_CALCSIZE_SLOT_MAX_WIDTH;
                if (pname == "min-height") return GRAVITY_CALCSIZE_SLOT_MIN_HEIGHT;
                if (pname == "max-height") return GRAVITY_CALCSIZE_SLOT_MAX_HEIGHT;
                if (pname == "flex-basis") return GRAVITY_CALCSIZE_SLOT_FLEX_BASIS;
                return -1;
            };
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            const int cs_slot = calc_size_slot_for_prop(prop);
            if (cs_slot >= 0 && !cand.tokens.empty() &&
                cand.tokens[0].kind == TokenKind::Function &&
                ascii_lower(cand.tokens[0].text) == "calc-size") {
                bool is_any = false;
                GravityCssLength cs_basis{};
                std::vector<Token> cs_expr;
                std::vector<CalcSizeStep> cs_steps;
                const bool allow_content = (prop == "flex-basis");
                const bool allow_auto_kw = (prop != "max-width" && prop != "max-height");
                if (extract_calc_size_parts(cand.tokens, cand_ctx, is_any, cs_basis, cs_expr,
                                            allow_content, allow_auto_kw, &cs_steps)) {
                    const bool is_single_any = (is_any && cs_steps.size() <= 1U);
                    if (is_single_any) {
                        double px = 0.0;
                        bool has_def_pct = false;
                        if (evaluate_calc_size_expr(cs_expr, cand_ctx, false, 0.0, px, &has_def_pct)) {
                            if (has_def_pct && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                                auto& slot_data = out_tree->calc_size_extras[node].slots[cs_slot];
                                slot_data.active = true;
                                slot_data.is_any = true;
                                slot_data.is_content = false;
                                slot_data.basis = cs_basis;
                                slot_data.expr_tokens = std::move(cs_expr);
                                slot_data.steps = std::move(cs_steps);
                                slot_data.calc_ctx = cand_ctx;
                                ext.calc_size_mask |= static_cast<uint8_t>(1U << cs_slot);
                                dst = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                            } else {
                                dst = GravityCssLength{GRAVITY_LEN_PX,
                                                       static_cast<float>(std::max(0.0, px)), 0.0F};
                            }
                            if (out_explicit_non_auto != nullptr) *out_explicit_non_auto = true;
                            return;
                        }
                    } else if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                        auto& slot_data = out_tree->calc_size_extras[node].slots[cs_slot];
                        slot_data.active = true;
                        slot_data.is_any = is_any;
                        slot_data.is_content = (!cs_steps.empty() && cs_steps[0].is_content);
                        slot_data.basis = cs_basis;
                        slot_data.expr_tokens = std::move(cs_expr);
                        slot_data.steps = std::move(cs_steps);
                        slot_data.calc_ctx = cand_ctx;
                        ext.calc_size_mask |= static_cast<uint8_t>(1U << cs_slot);
                        if (prop == "flex-basis" && slot_data.is_content) {
                            ext.flex_basis_content = true;
                        }
                        dst = cs_basis;
                        if (out_explicit_non_auto != nullptr) *out_explicit_non_auto = true;
                        return;
                    }
                }
            } else if (cs_slot >= 0 && cand.tokens.size() >= 3U &&
                       cand.tokens[0].kind == TokenKind::Function &&
                       ascii_lower(cand.tokens[0].text) == "fit-content" &&
                       cand.tokens.back().kind == TokenKind::RightParen) {
                std::vector<Token> fc_inner(cand.tokens.begin() + 1U, cand.tokens.end() - 1U);
                bool fc_deferred = false;
                GravityCssLength fc_arg{};
                if (parse_length_or_deferred_calc(fc_inner, cand_ctx, false, fc_arg, fc_deferred,
                                                  &font_metric_hint)) {
                    if ((fc_arg.unit == GRAVITY_LEN_PX || fc_arg.unit == GRAVITY_LEN_PERCENT) &&
                        fc_arg.value < 0.0F) {
                        fc_arg.value = 0.0F;
                    }
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                        auto& slot_data = out_tree->calc_size_extras[node].slots[cs_slot];
                        slot_data.active = true;
                        slot_data.is_any = false;
                        slot_data.is_content = false;
                        slot_data.is_fit_content = true;
                        slot_data.basis = fc_arg;
                        slot_data.expr_tokens.clear();
                        slot_data.steps.clear();
                        slot_data.calc_ctx = cand_ctx;
                    }
                    dst = GravityCssLength{GRAVITY_LEN_FIT_CONTENT, 0.0F, 0.0F};
                    if (out_explicit_non_auto != nullptr) *out_explicit_non_auto = true;
                    return;
                }
            }
            bool is_deferred = false;
            GravityCssLength candidate_len{};
            if (parse_length_or_deferred_calc(cand.tokens, cand_ctx, allow_auto, candidate_len,
                                              is_deferred, &font_metric_hint)) {
                const bool nonneg_prop =
                    (prop == "width" || prop == "height" || prop == "min-width" ||
                     prop == "max-width" || prop == "min-height" || prop == "max-height" ||
                     prop == "flex-basis" || prop.starts_with("padding") ||
                     prop == "row-gap" || prop == "column-gap");
                if (candidate_len.unit == GRAVITY_LEN_CALC &&
                    (!std::isfinite(candidate_len.value) || !std::isfinite(candidate_len.percent))) {
                    float resolved_px = 0.0F;
                    if (!std::isnan(candidate_len.value) && !std::isnan(candidate_len.percent)) {
                        const float sig = std::isinf(candidate_len.percent) ? candidate_len.percent
                                                                            : candidate_len.value;
                        resolved_px = (sig > 0.0F) ? kCssComputedInfClamp : -kCssComputedInfClamp;
                    }
                    if (nonneg_prop && resolved_px < 0.0F) resolved_px = 0.0F;
                    candidate_len = GravityCssLength{
                        is_deferred ? GRAVITY_LEN_CALC : GRAVITY_LEN_PX, resolved_px, 0.0F};
                } else if (candidate_len.unit == GRAVITY_LEN_PERCENT &&
                           !std::isfinite(candidate_len.value)) {
                    float resolved_px =
                        std::isnan(candidate_len.value)
                            ? 0.0F
                            : ((candidate_len.value > 0.0F) ? kCssComputedInfClamp
                                                            : -kCssComputedInfClamp);
                    if (nonneg_prop && resolved_px < 0.0F) resolved_px = 0.0F;
                    candidate_len = GravityCssLength{
                        is_deferred ? GRAVITY_LEN_CALC : GRAVITY_LEN_PX, resolved_px, 0.0F};
                } else if (candidate_len.unit == GRAVITY_LEN_PERCENT) {
                    candidate_len.value = clamp_css_float(candidate_len.value, nonneg_prop);
                } else if (candidate_len.unit == GRAVITY_LEN_PX) {
                    candidate_len.value = clamp_css_float(candidate_len.value, nonneg_prop);
                }
                dst = candidate_len;
                if (out_explicit_non_auto != nullptr &&
                    !is_keyword_token(cand.tokens, "auto") &&
                    !is_keyword_token(cand.tokens, "initial") &&
                    !is_keyword_token(cand.tokens, "unset")) {
                    *out_explicit_non_auto = true;
                }
                if (is_deferred && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                    DeferredCalcEntry dce;
                    dce.tokens = cand.tokens;
                    dce.ctx = elem_ctx;
                    dce.metric_hint = font_metric_hint;
                    dce.allow_auto = allow_auto;
                    out_tree->deferred_calcs[node][prop] = std::move(dce);
                    if (prop == "width") ext.has_calc_width = true;
                    else if (prop == "height") ext.has_calc_height = true;
                }
                return;
            }
            if (cand.key.from_arbitrary_subst) break;
        }
        dst = init_val;
}

} /* namespace */

bool expand_box_layout_shorthand(PropMap& map,
                                 const std::string& name_lower,
                                 const std::vector<Token>& resolved_tokens,
                                 const CascadeKey& key) {
    if (name_lower == "margin" || name_lower == "padding" || name_lower == "inset") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (name_lower == "inset") {
            if (parts.size() >= 1U && parts.size() <= 4U) {
                const size_t n = parts.size();
                push_candidate(map, "top", key, parts[0]);
                push_candidate(map, "right", key, (n >= 2U) ? parts[1] : parts[0]);
                push_candidate(map, "bottom", key, (n >= 3U) ? parts[2] : parts[0]);
                push_candidate(map, "left", key, (n == 4U) ? parts[3] : ((n >= 2U) ? parts[1] : parts[0]));
            }
        } else {
            push_quad_edges(map, name_lower, "", key, parts);
        }
        return true;
    }
    if (name_lower == "position-try") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "position-try-order", key, resolved_tokens);
            push_candidate(map, "position-try-fallbacks", key, resolved_tokens);
            return true;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.empty()) return true;
        std::vector<Token> ord_toks;
        size_t fb_start = 0U;
        if (parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(parts[0][0].text);
            if (lw == "normal" || lw == "most-width" || lw == "most-height" ||
                lw == "most-block-size" || lw == "most-inline-size") {
                ord_toks = parts[0];
                fb_start = 1U;
            }
        }
        if (fb_start >= parts.size()) return true;
        if (ord_toks.empty()) {
            ord_toks.push_back(Token{TokenKind::Ident, "normal", {}, 0.0, false, false, '\0'});
        }
        std::vector<Token> fb_toks;
        for (size_t pi = fb_start; pi < parts.size(); ++pi) {
            if (!fb_toks.empty()) fb_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
            fb_toks.insert(fb_toks.end(), parts[pi].begin(), parts[pi].end());
        }
        push_candidate(map, "position-try-order", key, ord_toks);
        push_candidate(map, "position-try-fallbacks", key, fb_toks);
        return true;
    }
    if (name_lower == "container") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "container-name", key, resolved_tokens);
            push_candidate(map, "container-type", key, resolved_tokens);
            return true;
        }
        size_t slash = resolved_tokens.size();
        for (size_t i = 0U; i < resolved_tokens.size(); ++i) {
            if (resolved_tokens[i].kind == TokenKind::Delim && resolved_tokens[i].delim == '/') {
                slash = i;
                break;
            }
        }
        if (slash < resolved_tokens.size()) {
            std::vector<Token> lhs(resolved_tokens.begin(),
                                   resolved_tokens.begin() + static_cast<ptrdiff_t>(slash));
            std::vector<Token> rhs(resolved_tokens.begin() + static_cast<ptrdiff_t>(slash + 1U),
                                   resolved_tokens.end());
            push_candidate(map, "container-name", key, trim_ws_token_edges(lhs));
            push_candidate(map, "container-type", key, trim_ws_token_edges(rhs));
        } else {
            push_candidate(map, "container-name", key, resolved_tokens);
            const Token norm_tok{TokenKind::Ident, "normal", {}, 0.0, false, false, '\0'};
            push_candidate(map, "container-type", key, {norm_tok});
        }
        return true;
    }
    if (name_lower == "grid-column-gap") {
        push_candidate(map, "column-gap", key, resolved_tokens);
        return true;
    }
    if (name_lower == "grid-row-gap") {
        push_candidate(map, "row-gap", key, resolved_tokens);
        return true;
    }
    if (name_lower == "gap" || name_lower == "grid-gap") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.size() == 1U) {
            push_candidate(map, "row-gap", key, parts[0]);
            push_candidate(map, "column-gap", key, parts[0]);
        } else if (parts.size() >= 2U) {
            push_candidate(map, "row-gap", key, parts[0]);
            push_candidate(map, "column-gap", key, parts[1]);
        }
        return true;
    }
    if (name_lower == "flex") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        const Token tok_zero_num{TokenKind::Number, "0", {}, 0.0, true, false, '\0'};
        const Token tok_one_num{TokenKind::Number, "1", {}, 1.0, true, false, '\0'};
        const Token tok_zero_pct{TokenKind::Percentage, "0%", {}, 0.0, false, false, '\0'};
        const Token tok_auto{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'};
        auto is_flex_num = [](const std::vector<Token>& grp) noexcept -> bool {
            if (grp.size() == 1U && grp[0].kind == TokenKind::Number && grp[0].number_value >= 0.0) {
                return true;
            }
            return token_slice_is_calc(grp);
        };
        if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(parts[0][0].text);
            if (kw == "none") {
                push_candidate(map, "flex-grow", key, {tok_zero_num});
                push_candidate(map, "flex-shrink", key, {tok_zero_num});
                push_candidate(map, "flex-basis", key, {tok_auto});
                return true;
            }
            if (kw == "auto") {
                push_candidate(map, "flex-grow", key, {tok_one_num});
                push_candidate(map, "flex-shrink", key, {tok_one_num});
                push_candidate(map, "flex-basis", key, {tok_auto});
                return true;
            }
            if (kw == "initial") {
                push_candidate(map, "flex-grow", key, {tok_zero_num});
                push_candidate(map, "flex-shrink", key, {tok_one_num});
                push_candidate(map, "flex-basis", key, {tok_auto});
                return true;
            }
            if (kw == "inherit" || kw == "unset" || kw == "revert" ||
                kw == "revert-layer" || kw == "revert-rule") {
                push_candidate(map, "flex-grow", key, parts[0]);
                push_candidate(map, "flex-shrink", key, parts[0]);
                push_candidate(map, "flex-basis", key, parts[0]);
                return true;
            }
        }
        if (parts.size() == 1U) {
            if (is_flex_num(parts[0])) {
                push_candidate(map, "flex-grow", key, parts[0]);
                push_candidate(map, "flex-shrink", key, {tok_one_num});
                push_candidate(map, "flex-basis", key, {tok_zero_pct});
            } else {
                push_candidate(map, "flex-grow", key, {tok_one_num});
                push_candidate(map, "flex-shrink", key, {tok_one_num});
                push_candidate(map, "flex-basis", key, parts[0]);
            }
            return true;
        }
        if (parts.size() == 2U || parts.size() == 3U) {
            /* CSS Flexbox 1 §7.1.1: none | [ <'flex-grow'> <'flex-shrink'>? || <'flex-basis'> ] */
            if (!is_flex_num(parts[0]) && is_flex_num(parts[1])) {
                if (parts.size() == 2U || is_flex_num(parts[2])) {
                    push_candidate(map, "flex-basis", key, parts[0]);
                    push_candidate(map, "flex-grow", key, parts[1]);
                    push_candidate(map, "flex-shrink", key,
                                   (parts.size() == 3U) ? parts[2]
                                                        : std::vector<Token>{tok_one_num});
                }
            } else if (is_flex_num(parts[0])) {
                if (parts.size() == 2U && is_flex_num(parts[1])) {
                    push_candidate(map, "flex-grow", key, parts[0]);
                    push_candidate(map, "flex-shrink", key, parts[1]);
                    push_candidate(map, "flex-basis", key, {tok_zero_pct});
                } else if (parts.size() == 2U) {
                    push_candidate(map, "flex-grow", key, parts[0]);
                    push_candidate(map, "flex-shrink", key, {tok_one_num});
                    push_candidate(map, "flex-basis", key, parts[1]);
                } else if (is_flex_num(parts[1]) &&
                           (!is_flex_num(parts[2]) ||
                            (parts[2].size() == 1U && parts[2][0].kind == TokenKind::Number &&
                             parts[2][0].number_value == 0.0))) {
                    push_candidate(map, "flex-grow", key, parts[0]);
                    push_candidate(map, "flex-shrink", key, parts[1]);
                    push_candidate(map, "flex-basis", key, parts[2]);
                }
            }
        }
        return true;
    }
    if (name_lower == "flex-flow") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "flex-direction", key, resolved_tokens);
            push_candidate(map, "flex-wrap", key, resolved_tokens);
            return true;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
        std::vector<Token> dir_toks;
        std::vector<Token> wrap_toks;
        for (const auto& grp : parts) {
            if (grp.empty() || grp[0].kind != TokenKind::Ident) continue;
            const std::string lw = ascii_lower(grp[0].text);
            if (lw == "row" || lw == "row-reverse" || lw == "column" || lw == "column-reverse") {
                dir_toks = grp;
            } else if (lw == "nowrap" || lw == "wrap" || lw == "wrap-reverse" || lw == "balance") {
                wrap_toks.push_back(grp[0]);
            }
        }
        if (dir_toks.empty()) dir_toks.push_back(make_ident_toks("row")[0]);
        if (wrap_toks.empty()) wrap_toks.push_back(make_ident_toks("nowrap")[0]);
        push_candidate(map, "flex-direction", key, dir_toks);
        push_candidate(map, "flex-wrap", key, wrap_toks);
        return true;
    }
    if (name_lower == "-webkit-appearance") {
        push_candidate(map, "appearance", key, resolved_tokens);
        return true;
    }
    if (name_lower == "-webkit-background-clip") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "background-clip", key, resolved_tokens);
            return true;
        }
        std::vector<Token> mapped;
        mapped.reserve(resolved_tokens.size());
        for (Token tk : resolved_tokens) {
            if (tk.kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(tk.text);
                if (lw == "border") tk.text = "border-box";
                else if (lw == "padding") tk.text = "padding-box";
                else if (lw == "content") tk.text = "content-box";
            }
            mapped.push_back(std::move(tk));
        }
        push_candidate(map, "background-clip", key, std::move(mapped));
        return true;
    }
    if (name_lower == "-webkit-text-stroke") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "-webkit-text-stroke-width", key, resolved_tokens);
            push_candidate(map, "-webkit-text-stroke-color", key, resolved_tokens);
            return true;
        }
        std::vector<Token> w_toks;
        std::vector<Token> s_toks;
        std::vector<Token> c_toks;
        extract_line_box_parts(resolved_tokens, w_toks, s_toks, c_toks, false);
        if (!s_toks.empty() || (w_toks.empty() && c_toks.empty())) return true;
        push_candidate(map, "-webkit-text-stroke-width", key,
                       w_toks.empty() ? std::vector<Token>{Token{TokenKind::Dimension, "0", "px", 0.0, true, false, '\0'}}
                                      : std::move(w_toks));
        push_candidate(map, "-webkit-text-stroke-color", key,
                       c_toks.empty() ? make_ident_toks("currentcolor") : std::move(c_toks));
        return true;
    }
    if (name_lower == "place-content" || name_lower == "place-items" || name_lower == "place-self") {
        const std::string first_prop = (name_lower == "place-content")
                                           ? "align-content"
                                           : (name_lower == "place-items" ? "align-items" : "align-self");
        const std::string second_prop = (name_lower == "place-content")
                                            ? "justify-content"
                                            : (name_lower == "place-items" ? "justify-items" : "justify-self");
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, first_prop, key, resolved_tokens);
            push_candidate(map, second_prop, key, resolved_tokens);
            return true;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (!parts.empty()) {
            auto consume_align_part = [&](size_t start_idx, std::vector<Token>& out_toks, size_t& next_idx) {
                out_toks.clear();
                next_idx = start_idx;
                if (start_idx >= parts.size() || parts[start_idx].empty()) return;
                for (const Token& tk : parts[start_idx]) out_toks.push_back(tk);
                next_idx = start_idx + 1U;
                if (parts[start_idx][0].kind == TokenKind::Ident && next_idx < parts.size() &&
                    !parts[next_idx].empty() && parts[next_idx][0].kind == TokenKind::Ident) {
                    const std::string kw0 = ascii_lower(parts[start_idx][0].text);
                    const std::string kw1 = ascii_lower(parts[next_idx][0].text);
                    if (((kw0 == "first" || kw0 == "last") && kw1 == "baseline") ||
                        (kw0 == "safe" || kw0 == "unsafe") ||
                        (kw0 == "legacy" && (kw1 == "left" || kw1 == "right" || kw1 == "center")) ||
                        ((kw0 == "left" || kw0 == "right" || kw0 == "center") && kw1 == "legacy")) {
                        for (const Token& tk : parts[next_idx]) out_toks.push_back(tk);
                        ++next_idx;
                    }
                }
            };
            std::vector<Token> first_toks;
            std::vector<Token> second_toks;
            size_t idx2 = 0U;
            size_t idx_end = 0U;
            consume_align_part(0U, first_toks, idx2);
            if (idx2 < parts.size()) {
                consume_align_part(idx2, second_toks, idx_end);
            } else {
                const bool first_is_baseline =
                    (!first_toks.empty() && first_toks.back().kind == TokenKind::Ident &&
                     ascii_lower(first_toks.back().text) == "baseline");
                /* CSS Align 3 §5.3: single baseline value in place-content sets justify-content to start. */
                if (name_lower == "place-content" && first_is_baseline) {
                    second_toks = make_ident_toks("start");
                } else {
                    second_toks = first_toks;
                }
                idx_end = idx2;
            }
            if (idx_end == parts.size() && !first_toks.empty() && !second_toks.empty()) {
                push_candidate(map, first_prop, key, first_toks);
                push_candidate(map, second_prop, key, second_toks);
            }
        }
        return true;
    }
    if (name_lower == "grid-column" || name_lower == "grid-row") {
        size_t slash = resolved_tokens.size();
        for (size_t i = 0U; i < resolved_tokens.size(); ++i) {
            if (resolved_tokens[i].kind == TokenKind::Delim && resolved_tokens[i].delim == '/') {
                slash = i;
                break;
            }
        }
        const std::string p_start = name_lower + "-start";
        const std::string p_end = name_lower + "-end";
        const Token auto_tok{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'};
        if (slash < resolved_tokens.size()) {
            std::vector<Token> lhs(resolved_tokens.begin(),
                                   resolved_tokens.begin() + static_cast<ptrdiff_t>(slash));
            std::vector<Token> rhs(resolved_tokens.begin() + static_cast<ptrdiff_t>(slash + 1U),
                                   resolved_tokens.end());
            push_candidate(map, p_start, key, lhs.empty() ? std::vector<Token>{auto_tok} : lhs);
            push_candidate(map, p_end, key, rhs.empty() ? std::vector<Token>{auto_tok} : rhs);
        } else {
            push_candidate(map, p_start, key, resolved_tokens);
            const bool is_custom_ident =
                (resolved_tokens.size() == 1U && resolved_tokens[0].kind == TokenKind::Ident &&
                 ascii_lower(resolved_tokens[0].text) != "auto");
            push_candidate(map, p_end, key,
                           is_custom_ident ? resolved_tokens : std::vector<Token>{auto_tok});
        }
        return true;
    }
    if (name_lower == "grid-area") {
        std::vector<std::vector<Token>> parts(1U);
        for (const Token& tk : resolved_tokens) {
            if (tk.kind == TokenKind::Delim && tk.delim == '/') {
                parts.emplace_back();
            } else {
                parts.back().push_back(tk);
            }
        }
        auto is_custom_ident = [](const std::vector<Token>& tks) -> bool {
            size_t cnt = 0U;
            const Token* lone = nullptr;
            for (const Token& t : tks) {
                if (t.kind == TokenKind::Whitespace) continue;
                lone = &t;
                ++cnt;
            }
            return cnt == 1U && lone != nullptr && lone->kind == TokenKind::Ident &&
                   ascii_lower(lone->text) != "auto" && ascii_lower(lone->text) != "span";
        };
        if (parts.size() == 1U && is_custom_ident(parts[0])) {
            push_candidate(map, "grid-area", key, resolved_tokens);
            return true;
        }
        if (parts.size() <= 4U) {
            const Token auto_tok{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'};
            const std::vector<Token> r_start =
                parts[0].empty() ? std::vector<Token>{auto_tok} : parts[0];
            const std::vector<Token> c_start =
                (parts.size() >= 2U && !parts[1].empty())
                    ? parts[1]
                    : (is_custom_ident(r_start) ? r_start : std::vector<Token>{auto_tok});
            const std::vector<Token> r_end =
                (parts.size() >= 3U && !parts[2].empty())
                    ? parts[2]
                    : (is_custom_ident(r_start) ? r_start : std::vector<Token>{auto_tok});
            std::vector<Token> c_end{auto_tok};
            if (parts.size() >= 4U && !parts[3].empty()) {
                c_end = parts[3];
            } else if (parts.size() >= 2U && is_custom_ident(c_start)) {
                c_end = c_start;
            } else if (parts.size() == 1U && is_custom_ident(r_start)) {
                c_end = r_start;
            }
            push_candidate(map, "grid-row-start", key, r_start);
            push_candidate(map, "grid-column-start", key, c_start);
            push_candidate(map, "grid-row-end", key, r_end);
            push_candidate(map, "grid-column-end", key, c_end);
        }
        return true;
    }
    if (name_lower == "grid-template" || name_lower == "grid") {
        size_t slash = resolved_tokens.size();
        for (size_t i = 0U; i < resolved_tokens.size(); ++i) {
            if (resolved_tokens[i].kind == TokenKind::Delim && resolved_tokens[i].delim == '/') {
                slash = i;
                break;
            }
        }
        if (slash < resolved_tokens.size()) {
            std::vector<Token> raw_r(resolved_tokens.begin(),
                                     resolved_tokens.begin() + static_cast<ptrdiff_t>(slash));
            std::vector<Token> c_toks(resolved_tokens.begin() + static_cast<ptrdiff_t>(slash + 1U),
                                      resolved_tokens.end());
            std::vector<Token> areas_toks;
            std::vector<Token> r_toks;
            for (const Token& tk : raw_r) {
                if (tk.kind == TokenKind::String) areas_toks.push_back(tk);
                else r_toks.push_back(tk);
            }
            if (!areas_toks.empty()) {
                push_candidate(map, "grid-template-areas", key, areas_toks);
            }
            bool any_track_tok = false;
            for (const Token& tk : r_toks) {
                if (tk.kind != TokenKind::Whitespace && tk.kind != TokenKind::Eof) {
                    any_track_tok = true;
                    break;
                }
            }
            if (any_track_tok) push_candidate(map, "grid-template-rows", key, r_toks);
            push_candidate(map, "grid-template-columns", key, c_toks);
        }
        return true;
    }
    if (name_lower == "grid-template-columns" || name_lower == "grid-template-rows") {
        bool in_br = false;
        for (const Token& tk : resolved_tokens) {
            if (tk.kind == TokenKind::LeftSquare) { in_br = true; continue; }
            if (tk.kind == TokenKind::RightSquare) { in_br = false; continue; }
            if (in_br && tk.kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(tk.text);
                if (lw == "span" || lw == "auto" || lw == "default" || lw == "initial" ||
                    lw == "inherit" || lw == "unset" || lw == "revert" ||
                    lw == "revert-layer" || lw == "revert-rule") {
                    return true;
                }
            }
        }
    }
    return false;
}

void apply_box_layout_root_and_zoom(CascadeApplyContext& ctx) {
    PropMap& prop_map = ctx.prop_map;
    const GravityComputedStyle& parent_style = ctx.parent_style;
    const GravityComputedStyleExt& parent_ext = ctx.parent_ext;
    const GravityComputedStyle& initial_style = ctx.initial_style;
    GravityCssResolveOptions& opts = ctx.opts;
    GravityStyleTree* const out_tree = ctx.out_tree;
    GravityComputedStyleExt& ext = ctx.ext;
    const GravityDocument* const doc = ctx.doc;
    const bool is_root_element = ctx.is_root_element;
    const float incoming_root_font = ctx.incoming_root_font;
    const uint8_t wm_is_vert_flag = ctx.wm_is_vert_flag;
    const uint8_t upright_flag = ctx.upright_flag;
    const uint32_t sib_idx = ctx.sib_idx;
    const uint32_t sib_cnt = ctx.sib_cnt;

    float root_effective_zoom = 1.0F;
    {
        GravityCssOverflow root_ox = GRAVITY_OVERFLOW_VISIBLE;
        GravityCssOverflow root_oy = GRAVITY_OVERFLOW_VISIBLE;
        if (is_root_element) {
            auto parse_root_ov = [](std::string_view kw) noexcept -> GravityCssOverflow {
                if (kw == "hidden") return GRAVITY_OVERFLOW_HIDDEN;
                if (kw == "scroll") return GRAVITY_OVERFLOW_SCROLL;
                if (kw == "auto") return GRAVITY_OVERFLOW_AUTO;
                if (kw == "clip") return GRAVITY_OVERFLOW_CLIP;
                return GRAVITY_OVERFLOW_VISIBLE;
            };
            if (auto itx = prop_map.find("overflow-x"); itx != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(itx->second);
                const int m = eval_keyword("overflow-x", false, w);
                root_ox = (m == 1) ? parent_style.overflow_x
                                   : (m == 2 ? initial_style.overflow_x
                                             : parse_root_ov(ident_lower(w->tokens)));
            }
            if (auto ity = prop_map.find("overflow-y"); ity != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(ity->second);
                const int m = eval_keyword("overflow-y", false, w);
                root_oy = (m == 1) ? parent_style.overflow_y
                                   : (m == 2 ? initial_style.overflow_y
                                             : parse_root_ov(ident_lower(w->tokens)));
            }
            uint8_t root_sg = static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_AUTO);
            if (auto itsg = prop_map.find("scrollbar-gutter"); itsg != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(itsg->second);
                const int m = eval_keyword("scrollbar-gutter", false, w);
                if (m == 1) {
                    root_sg = parent_ext.scrollbar_gutter;
                } else if (m == 2) {
                    root_sg = static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_AUTO);
                } else if (w != nullptr) {
                    const auto parts = split_tokens_by_space(w->tokens);
                    bool saw_stable = false, saw_both = false;
                    for (const auto& p : parts) {
                        const std::string kw = ident_lower(p);
                        if (kw == "stable") saw_stable = true;
                        else if (kw == "both-edges") saw_both = true;
                    }
                    if (saw_stable) {
                        root_sg = static_cast<uint8_t>(
                            saw_both ? GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH
                                     : GRAVITY_SCROLLBAR_GUTTER_STABLE);
                    }
                }
            }
            if (root_sg != static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_AUTO) &&
                root_oy != GRAVITY_OVERFLOW_HIDDEN && root_oy != GRAVITY_OVERFLOW_CLIP &&
                root_oy != GRAVITY_OVERFLOW_SCROLL) {
                const float sb_mul =
                    (root_sg == static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH)) ? 2.0F : 1.0F;
                opts.viewport_width_px = std::max(
                    0.0F, opts.viewport_width_px - static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX) * sb_mul);
            }
        } else if (out_tree != nullptr && doc != nullptr) {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, gravity_document_root(doc));
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT &&
                    ch < out_tree->styles.size()) {
                    root_ox = out_tree->styles[ch].overflow_x;
                    root_oy = out_tree->styles[ch].overflow_y;
                    if (ch < out_tree->ext_styles.size()) {
                        if (out_tree->ext_styles[ch].effective_zoom > 0.0F) {
                            root_effective_zoom = out_tree->ext_styles[ch].effective_zoom;
                        }
                        const uint8_t root_sg = out_tree->ext_styles[ch].scrollbar_gutter;
                        if (root_sg != static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_AUTO) &&
                            root_oy != GRAVITY_OVERFLOW_HIDDEN && root_oy != GRAVITY_OVERFLOW_CLIP &&
                            root_oy != GRAVITY_OVERFLOW_SCROLL) {
                            const float sb_mul =
                                (root_sg == static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH))
                                    ? 2.0F
                                    : 1.0F;
                            opts.viewport_width_px = std::max(
                                0.0F,
                                opts.viewport_width_px -
                                    static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX) * sb_mul);
                        }
                    }
                    break;
                }
            }
        }
        const float sb_px = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
        if (root_oy == GRAVITY_OVERFLOW_SCROLL) {
            opts.viewport_width_px = std::max(0.0F, opts.viewport_width_px - sb_px);
        }
        if (root_ox == GRAVITY_OVERFLOW_SCROLL) {
            opts.viewport_height_px = std::max(0.0F, opts.viewport_height_px - sb_px);
        }
    }

    /* 0b. Resolve CSS zoom (CSS Viewport §2) before font-size & lengths */
    float own_zoom = 1.0F;
    {
        auto zit = prop_map.find("zoom");
        const CandidateDecl* zw = (zit != prop_map.end()) ? select_winning_candidate(zit->second) : nullptr;
        const int zmode = eval_keyword("zoom", false, zw);
        if (zmode == 1) {
            own_zoom = (parent_ext.zoom > 0.0F) ? parent_ext.zoom : 1.0F;
        } else if (zmode == 2 || zw == nullptr || is_keyword_token(zw->tokens, "normal")) {
            own_zoom = 1.0F;
        } else {
            const float parent_eff_tmp =
                (!is_root_element && parent_ext.effective_zoom > 0.0F) ? parent_ext.effective_zoom : 1.0F;
            GravityCssCalcContext zctx{opts.viewport_width_px, opts.viewport_height_px,
                                       incoming_root_font, parent_style.font_size_px,
                                       1.0F, wm_is_vert_flag, upright_flag,
                                       sib_idx, sib_cnt, 0.0F, 0.0F, parent_eff_tmp};
            double dv = 0.0;
            GravityCssLength zlen{};
            if (zw->tokens.size() == 1U && zw->tokens[0].kind == TokenKind::Percentage &&
                std::isfinite(zw->tokens[0].number_value) && zw->tokens[0].number_value >= 0.0) {
                own_zoom = static_cast<float>(zw->tokens[0].number_value / 100.0);
            } else if (!zw->tokens.empty() && token_slice_is_calc(zw->tokens) &&
                       evaluate_calc_token_range(zw->tokens, 0U, zw->tokens.size() - 1U, zctx, zlen) &&
                       zlen.unit == GRAVITY_LEN_PERCENT && std::isfinite(zlen.value) &&
                       zlen.value >= 0.0F) {
                own_zoom = zlen.value / 100.0F;
            } else if (parse_scalar_number_ex(zw->tokens, zctx, token_slice_is_calc(zw->tokens), dv) &&
                       std::isfinite(dv) && dv >= 0.0) {
                own_zoom = static_cast<float>(dv);
            }
            if (own_zoom <= 0.0F) own_zoom = 1.0F;
        }
        ext.zoom = own_zoom;
        const float parent_eff_z =
            (!is_root_element && parent_ext.effective_zoom > 0.0F) ? parent_ext.effective_zoom : 1.0F;
        ext.effective_zoom = parent_eff_z * own_zoom;
    }
    const float eff_zoom = (ext.effective_zoom > 0.0F) ? ext.effective_zoom : 1.0F;
    if (is_root_element) root_effective_zoom = eff_zoom;
    const float root_zoom_rel = (root_effective_zoom > 0.0F) ? (eff_zoom / root_effective_zoom) : eff_zoom;

    ctx.root_effective_zoom = root_effective_zoom;
    ctx.own_zoom = own_zoom;
    ctx.eff_zoom = eff_zoom;
    ctx.root_zoom_rel = root_zoom_rel;
}

void apply_box_layout_sizing_and_edges(CascadeApplyContext& ctx) {
    PropMap& prop_map = ctx.prop_map;
    const GravityComputedStyle& parent_style = ctx.parent_style;
    const GravityComputedStyleExt& parent_ext = ctx.parent_ext;
    const GravityComputedStyle& initial_style = ctx.initial_style;
    const GravityComputedStyleExt& initial_ext = ctx.initial_ext;
    GravityComputedStyle& style = ctx.style;
    GravityComputedStyleExt& ext = ctx.ext;
    const GravityCssCalcContext& elem_ctx = ctx.elem_ctx;
    const CssFontMetricHint& font_metric_hint = ctx.font_metric_hint;
    auto apply_len = [&](const std::string& prop, bool allow_auto,
                         GravityCssLength& dst, GravityCssLength init_val,
                         GravityCssLength parent_val,
                         bool* out_explicit_non_auto = nullptr,
                         GravityCssAnchorSpec* out_anchor = nullptr,
                         bool is_anchor_size = false) {
        apply_box_len(ctx, prop, allow_auto, dst, init_val, parent_val,
                      out_explicit_non_auto, out_anchor, is_anchor_size);
    };

    if (auto it = prop_map.find("caption-side"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("caption-side", true, w);
        if (mode == 1) ext.caption_side_bottom = parent_ext.caption_side_bottom;
        else if (mode == 2) ext.caption_side_bottom = initial_ext.caption_side_bottom;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "bottom" || kw == "block-end") ext.caption_side_bottom = true;
            else if (kw == "top" || kw == "block-start") ext.caption_side_bottom = false;
        }
    } else {
        ext.caption_side_bottom = parent_ext.caption_side_bottom;
    }
    if (auto it = prop_map.find("empty-cells"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("empty-cells", true, w);
        if (mode == 1) ext.empty_cells_hide = parent_ext.empty_cells_hide;
        else if (mode == 2) ext.empty_cells_hide = initial_ext.empty_cells_hide;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "hide") ext.empty_cells_hide = true;
            else if (kw == "show") ext.empty_cells_hide = false;
            else ext.empty_cells_hide = parent_ext.empty_cells_hide;
        }
    } else {
        ext.empty_cells_hide = parent_ext.empty_cells_hide;
    }

    {
        auto it = prop_map.find("interpolate-size");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("interpolate-size", true, w);
        if (mode == 1) ext.interpolate_size = parent_ext.interpolate_size;
        else if (mode == 2) ext.interpolate_size = initial_ext.interpolate_size;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "allow-keywords") ext.interpolate_size = GRAVITY_INTERPOLATE_SIZE_ALLOW_KEYWORDS;
            else if (kw == "numeric-only") ext.interpolate_size = GRAVITY_INTERPOLATE_SIZE_NUMERIC_ONLY;
            else ext.interpolate_size = parent_ext.interpolate_size;
        }
    }

    apply_len("width", true, style.width, initial_style.width, parent_style.width,
              nullptr, &ext.anchor_sizes[0], true);
    apply_len("height", true, style.height, initial_style.height, parent_style.height,
              nullptr, &ext.anchor_sizes[1], true);
    apply_len("min-width", true, style.min_width, initial_style.min_width, parent_style.min_width,
              &ext.has_explicit_min_width);
    apply_len("max-width", false, style.max_width, initial_style.max_width, parent_style.max_width);
    apply_len("min-height", true, style.min_height, initial_style.min_height, parent_style.min_height,
              &ext.has_explicit_min_height);
    apply_len("max-height", false, style.max_height, initial_style.max_height, parent_style.max_height);

    /* CSS Sizing 3 §5.1, CSSWG #3973 & #4525: on the block axis (physical width in vertical WM),
     * min-width/max-width min-content/max-content behave as initial (auto/none). Block-size
     * (width) behaves as auto only for in-flow non-orthogonal, non-flex/grid-item boxes so
     * orthogonal abspos boxes (CSSWG #3973) and grid/flex items (CSSWG #4525) retain shrink-to-fit. */
    if (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB) {
        const bool par_is_grid_or_flex =
            (parent_style.display == GRAVITY_DISPLAY_GRID ||
             parent_style.display == GRAVITY_DISPLAY_INLINE_GRID ||
             parent_style.display == GRAVITY_DISPLAY_FLEX ||
             parent_style.display == GRAVITY_DISPLAY_INLINE_FLEX);
        const bool parent_is_vert = (parent_ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
        bool is_oof_decl = false;
        if (auto pit = prop_map.find("position"); pit != prop_map.end() && !pit->second.empty()) {
            const CandidateDecl* pw = select_winning_candidate(pit->second);
            if (pw != nullptr && eval_keyword("position", false, pw) == 0) {
                const std::string pkw = ident_lower(pw->tokens);
                is_oof_decl = (pkw == "absolute" || pkw == "fixed");
            }
        }
        if (parent_is_vert && !is_oof_decl && !par_is_grid_or_flex &&
            (ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) == 0U &&
            (style.width.unit == GRAVITY_LEN_MIN_CONTENT || style.width.unit == GRAVITY_LEN_MAX_CONTENT)) {
            style.width = initial_style.width;
        }
        if ((ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_MIN_WIDTH)) == 0U &&
            (style.min_width.unit == GRAVITY_LEN_MIN_CONTENT ||
             style.min_width.unit == GRAVITY_LEN_MAX_CONTENT)) {
            style.min_width = initial_style.min_width;
            ext.has_explicit_min_width = false;
        }
        if ((ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_MAX_WIDTH)) == 0U &&
            (style.max_width.unit == GRAVITY_LEN_MIN_CONTENT ||
             style.max_width.unit == GRAVITY_LEN_MAX_CONTENT)) {
            style.max_width = initial_style.max_width;
        }
    }

    apply_len("margin-top", true, style.margin.top, initial_style.margin.top, parent_style.margin.top);
    apply_len("margin-right", true, style.margin.right, initial_style.margin.right, parent_style.margin.right);
    apply_len("margin-bottom", true, style.margin.bottom, initial_style.margin.bottom, parent_style.margin.bottom);
    apply_len("margin-left", true, style.margin.left, initial_style.margin.left, parent_style.margin.left);

    apply_len("padding-top", false, style.padding.top, initial_style.padding.top, parent_style.padding.top);
    apply_len("padding-right", false, style.padding.right, initial_style.padding.right, parent_style.padding.right);
    apply_len("padding-bottom", false, style.padding.bottom, initial_style.padding.bottom, parent_style.padding.bottom);
    apply_len("padding-left", false, style.padding.left, initial_style.padding.left, parent_style.padding.left);

    apply_len("top", true, style.inset.top, initial_style.inset.top, parent_style.inset.top,
              nullptr, &ext.anchor_insets[0], false);
    apply_len("right", true, style.inset.right, initial_style.inset.right, parent_style.inset.right,
              nullptr, &ext.anchor_insets[1], false);
    apply_len("bottom", true, style.inset.bottom, initial_style.inset.bottom, parent_style.inset.bottom,
              nullptr, &ext.anchor_insets[2], false);
    apply_len("left", true, style.inset.left, initial_style.inset.left, parent_style.inset.left,
              nullptr, &ext.anchor_insets[3], false);

    if (auto it = prop_map.find("contain"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("contain", false, w);
        if (mode == 1) ext.contain_flags = parent_ext.contain_flags;
        else if (mode == 2) ext.contain_flags = initial_ext.contain_flags;
        else {
            uint8_t flags = GRAVITY_CONTAIN_NONE;
            for (const Token& tk : w->tokens) {
                if (tk.kind != TokenKind::Ident) continue;
                const std::string kw = ascii_lower(tk.text);
                if (kw == "none") { flags = GRAVITY_CONTAIN_NONE; break; }
                if (kw == "strict") {
                    flags = static_cast<uint8_t>(GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT |
                                                 GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_STYLE);
                    break;
                }
                if (kw == "content") {
                    flags = static_cast<uint8_t>(GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT |
                                                 GRAVITY_CONTAIN_STYLE);
                    break;
                }
                if (kw == "layout") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_LAYOUT);
                else if (kw == "paint") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_PAINT);
                else if (kw == "size") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_SIZE);
                else if (kw == "style") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_STYLE);
                else if (kw == "inline-size") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_INLINE_SIZE);
            }
            ext.contain_flags = flags;
        }
    }
    auto parse_cis_axis = [&](const std::vector<Token>& toks, GravityCssLength& out_len) {
        for (const Token& tk : toks) {
            if (tk.kind == TokenKind::Whitespace) continue;
            if (tk.kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(tk.text);
                if (kw == "none") {
                    out_len = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                    return;
                }
                if (kw == "auto") continue;
            }
            GravityCssLength parsed{};
            bool is_def = false;
            std::vector<Token> one{tk};
            if (parse_length_or_deferred_calc(one, elem_ctx, false, parsed, is_def, &font_metric_hint) &&
                parsed.unit == GRAVITY_LEN_PX && parsed.value >= 0.0F) {
                out_len = parsed;
                return;
            }
        }
    };
    if (auto it = prop_map.find("contain-intrinsic-size"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("contain-intrinsic-size", false, w);
        if (mode == 1) {
            ext.contain_intrinsic_width = parent_ext.contain_intrinsic_width;
            ext.contain_intrinsic_height = parent_ext.contain_intrinsic_height;
        } else if (mode == 2) {
            ext.contain_intrinsic_width = initial_ext.contain_intrinsic_width;
            ext.contain_intrinsic_height = initial_ext.contain_intrinsic_height;
        } else {
            std::vector<std::vector<Token>> groups;
            std::vector<Token> cur_g;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) continue;
                if (tk.kind == TokenKind::Ident && ascii_lower(tk.text) == "auto") {
                    cur_g.push_back(tk);
                    continue;
                }
                cur_g.push_back(tk);
                groups.push_back(std::move(cur_g));
                cur_g.clear();
            }
            if (groups.size() == 1U) {
                GravityCssLength both{};
                parse_cis_axis(groups[0], both);
                ext.contain_intrinsic_width = both;
                ext.contain_intrinsic_height = both;
            } else if (groups.size() >= 2U) {
                parse_cis_axis(groups[0], ext.contain_intrinsic_width);
                parse_cis_axis(groups[1], ext.contain_intrinsic_height);
            }
        }
    }
    if (auto it = prop_map.find("contain-intrinsic-width"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("contain-intrinsic-width", false, w);
        if (mode == 1) ext.contain_intrinsic_width = parent_ext.contain_intrinsic_width;
        else if (mode == 2) ext.contain_intrinsic_width = initial_ext.contain_intrinsic_width;
        else parse_cis_axis(w->tokens, ext.contain_intrinsic_width);
    }
    if (auto it = prop_map.find("contain-intrinsic-height"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("contain-intrinsic-height", false, w);
        if (mode == 1) ext.contain_intrinsic_height = parent_ext.contain_intrinsic_height;
        else if (mode == 2) ext.contain_intrinsic_height = initial_ext.contain_intrinsic_height;
        else parse_cis_axis(w->tokens, ext.contain_intrinsic_height);
    }
    {
        const bool is_vert_cis = (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
        if (auto it = prop_map.find("contain-intrinsic-inline-size"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            const int mode = eval_keyword("contain-intrinsic-inline-size", false, w);
            GravityCssLength& dst_len =
                is_vert_cis ? ext.contain_intrinsic_height : ext.contain_intrinsic_width;
            const GravityCssLength& par_len =
                is_vert_cis ? parent_ext.contain_intrinsic_height : parent_ext.contain_intrinsic_width;
            const GravityCssLength& ini_len =
                is_vert_cis ? initial_ext.contain_intrinsic_height : initial_ext.contain_intrinsic_width;
            if (mode == 1) dst_len = par_len;
            else if (mode == 2) dst_len = ini_len;
            else parse_cis_axis(w->tokens, dst_len);
        }
        if (auto it = prop_map.find("contain-intrinsic-block-size"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            const int mode = eval_keyword("contain-intrinsic-block-size", false, w);
            GravityCssLength& dst_len =
                is_vert_cis ? ext.contain_intrinsic_width : ext.contain_intrinsic_height;
            const GravityCssLength& par_len =
                is_vert_cis ? parent_ext.contain_intrinsic_width : parent_ext.contain_intrinsic_height;
            const GravityCssLength& ini_len =
                is_vert_cis ? initial_ext.contain_intrinsic_width : initial_ext.contain_intrinsic_height;
            if (mode == 1) dst_len = par_len;
            else if (mode == 2) dst_len = ini_len;
            else parse_cis_axis(w->tokens, dst_len);
        }
    }
    if (auto it = prop_map.find("content-visibility"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("content-visibility", false, w);
        if (mode == 1) ext.content_visibility = parent_ext.content_visibility;
        else if (mode == 2) ext.content_visibility = initial_ext.content_visibility;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "hidden") ext.content_visibility = GRAVITY_CONTENT_VISIBILITY_HIDDEN;
            else if (kw == "auto") ext.content_visibility = GRAVITY_CONTENT_VISIBILITY_AUTO;
            else if (kw == "visible") ext.content_visibility = GRAVITY_CONTENT_VISIBILITY_VISIBLE;
        }
    }
    if (auto it = prop_map.find("container-type"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("container-type", false, w);
        if (mode == 1) ext.container_type = parent_ext.container_type;
        else if (mode == 2) ext.container_type = initial_ext.container_type;
        else {
            /* CSS Containment 3 §2.1 & CSS Anchor Positioning 2 §2:
             * `container-type` accepts `normal` | [ [ size | inline-size ] || scroll-state || anchored ].
             * `anchored` establishes an anchored query container and implies style containment. */
            GravityCssContainerType parsed_ct = GRAVITY_CONTAINER_NORMAL;
            bool has_normal = false;
            bool has_anchored = false;
            bool has_scroll_state = false;
            bool has_size = false;
            bool has_inline_size = false;
            bool valid_ct = false;
            bool bad_ct = false;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) continue;
                if (tk.kind != TokenKind::Ident) {
                    bad_ct = true;
                    break;
                }
                const std::string kw = ascii_lower(tk.text);
                if (kw == "normal") {
                    if (has_normal || has_size || has_inline_size || has_scroll_state || has_anchored) {
                        bad_ct = true;
                        break;
                    }
                    has_normal = true;
                    parsed_ct = GRAVITY_CONTAINER_NORMAL;
                    valid_ct = true;
                } else if (kw == "none") {
                    if (has_normal || has_size || has_inline_size || has_scroll_state || has_anchored) {
                        bad_ct = true;
                        break;
                    }
                    has_normal = true;
                    parsed_ct = GRAVITY_CONTAINER_NONE;
                    valid_ct = true;
                } else if (kw == "inline-size") {
                    if (has_normal || has_size || has_inline_size) {
                        bad_ct = true;
                        break;
                    }
                    has_inline_size = true;
                    parsed_ct = GRAVITY_CONTAINER_INLINE_SIZE;
                    valid_ct = true;
                } else if (kw == "size") {
                    if (has_normal || has_size || has_inline_size) {
                        bad_ct = true;
                        break;
                    }
                    has_size = true;
                    parsed_ct = GRAVITY_CONTAINER_SIZE;
                    valid_ct = true;
                } else if (kw == "anchored") {
                    if (has_normal || has_anchored) {
                        bad_ct = true;
                        break;
                    }
                    has_anchored = true;
                    valid_ct = true;
                } else if (kw == "scroll-state") {
                    if (has_normal || has_scroll_state) {
                        bad_ct = true;
                        break;
                    }
                    has_scroll_state = true;
                    valid_ct = true;
                } else {
                    bad_ct = true;
                    break;
                }
            }
            if (valid_ct && !bad_ct) {
                ext.container_type = parsed_ct;
                if (has_anchored) {
                    ext.contain_flags = static_cast<uint8_t>(ext.contain_flags | GRAVITY_CONTAIN_STYLE);
                }
            }
        }
    }
    if (auto it = prop_map.find("container-name"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("container-name", false, w);
        if (mode == 1) std::memcpy(ext.container_name, parent_ext.container_name, sizeof(ext.container_name));
        else if (mode == 2) ext.container_name[0] = '\0';
        else if (is_keyword_token(w->tokens, "none")) {
            ext.container_name[0] = '\0';
        } else {
            std::string joined;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) {
                    if (!joined.empty()) joined.push_back(' ');
                    joined.append(ascii_lower(tk.text));
                }
            }
            const size_t cn = std::min(joined.size(), static_cast<size_t>(GRAVITY_CSS_CONTAINER_NAME_MAX - 1));
            std::memcpy(ext.container_name, joined.data(), cn);
            ext.container_name[cn] = '\0';
        }
    }

    if (auto it = prop_map.find("anchor-name"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("anchor-name", false, w);
        if (mode == 1) {
            std::memcpy(ext.anchor_name, parent_ext.anchor_name, sizeof(ext.anchor_name));
            if (auto pit = ctx.parent_extra_vals.extra_ser_props.find("anchor-name");
                pit != ctx.parent_extra_vals.extra_ser_props.end()) {
                ctx.extra_vals.extra_ser_props["anchor-name"] = pit->second;
            }
        } else if (mode == 2 || is_keyword_token(w->tokens, "none")) {
            ext.anchor_name[0] = '\0';
            ctx.extra_vals.extra_ser_props["anchor-name"] = "none";
        } else {
            const auto comma_groups = split_tokens_by_comma(w->tokens);
            std::vector<std::string> names;
            std::string ser_names;
            bool valid_list = !comma_groups.empty();
            for (const auto& grp : comma_groups) {
                const auto trimmed = trim_ws_token_edges(grp);
                if (trimmed.size() == 1U && trimmed[0].kind == TokenKind::Ident &&
                    trimmed[0].text.starts_with("--")) {
                    if (!ser_names.empty()) ser_names.append(", ");
                    ser_names.append(trimmed[0].text);
                    names.push_back(trimmed[0].text);
                } else {
                    valid_list = false;
                    break;
                }
            }
            if (valid_list && !names.empty()) {
                const size_t n = std::min(names[0].size(),
                                          static_cast<size_t>(GRAVITY_CSS_ANCHOR_NAME_MAX - 1));
                std::memcpy(ext.anchor_name, names[0].data(), n);
                ext.anchor_name[n] = '\0';
                ctx.extra_vals.extra_ser_props["anchor-name"] = std::move(ser_names);
            }
        }
    }
    if (auto it = prop_map.find("anchor-scope"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("anchor-scope", false, w);
        if (mode == 1) {
            ext.anchor_scope_all = parent_ext.anchor_scope_all;
            std::memcpy(ext.anchor_scope, parent_ext.anchor_scope, sizeof(ext.anchor_scope));
        } else if (mode == 2 || is_keyword_token(w->tokens, "none")) {
            ext.anchor_scope_all = false;
            ext.anchor_scope[0] = '\0';
            ctx.extra_vals.extra_ser_props["anchor-scope"] = "none";
        } else if (is_keyword_token(w->tokens, "all")) {
            ext.anchor_scope_all = true;
            ext.anchor_scope[0] = '\0';
            ctx.extra_vals.extra_ser_props["anchor-scope"] = "all";
        } else {
            const auto comma_groups = split_tokens_by_comma(w->tokens);
            std::string ser_scope;
            bool valid_list = !comma_groups.empty();
            for (const auto& grp : comma_groups) {
                const auto trimmed = trim_ws_token_edges(grp);
                if (trimmed.size() == 1U && trimmed[0].kind == TokenKind::Ident &&
                    trimmed[0].text.starts_with("--")) {
                    if (!ser_scope.empty()) ser_scope.append(", ");
                    ser_scope.append(trimmed[0].text);
                } else {
                    valid_list = false;
                    break;
                }
            }
            if (valid_list && !ser_scope.empty()) {
                ext.anchor_scope_all = false;
                const size_t n = std::min(ser_scope.size(),
                                          static_cast<size_t>(GRAVITY_CSS_ANCHOR_NAME_MAX - 1));
                std::memcpy(ext.anchor_scope, ser_scope.data(), n);
                ext.anchor_scope[n] = '\0';
                ctx.extra_vals.extra_ser_props["anchor-scope"] = std::move(ser_scope);
            }
        }
    }
    if (auto it = prop_map.find("position-anchor"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("position-anchor", false, w);
        if (mode == 1) std::memcpy(ext.position_anchor, parent_ext.position_anchor, sizeof(ext.position_anchor));
        else if (mode == 2 || is_keyword_token(w->tokens, "none") ||
                 is_keyword_token(w->tokens, "auto") || is_keyword_token(w->tokens, "normal")) {
            ext.position_anchor[0] = '\0';
        } else if (is_keyword_token(w->tokens, "match-parent")) {
            /* CSS Anchor Positioning 1 §3.2: match-parent inherits parent's default anchor
             * only when the parent is an absolutely or fixed positioned box. */
            if ((parent_style.position == GRAVITY_POSITION_ABSOLUTE ||
                 parent_style.position == GRAVITY_POSITION_FIXED) &&
                parent_ext.position_anchor[0] != '\0') {
                std::memcpy(ext.position_anchor, parent_ext.position_anchor, sizeof(ext.position_anchor));
            } else {
                ext.position_anchor[0] = '\0';
            }
        } else if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident &&
                   w->tokens[0].text.starts_with("--")) {
            const size_t n = std::min(w->tokens[0].text.size(),
                                      static_cast<size_t>(GRAVITY_CSS_ANCHOR_NAME_MAX - 1));
            std::memcpy(ext.position_anchor, w->tokens[0].text.data(), n);
            ext.position_anchor[n] = '\0';
        }
    }

    if (auto it = prop_map.find("table-layout"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("table-layout", false, w);
        if (mode == 1) style.table_layout = parent_style.table_layout;
        else if (mode == 2) style.table_layout = initial_style.table_layout;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "fixed") style.table_layout = GRAVITY_TABLE_LAYOUT_FIXED;
            else if (kw == "auto") style.table_layout = GRAVITY_TABLE_LAYOUT_AUTO;
        }
    }
    {
        auto it = prop_map.find("border-collapse");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("border-collapse", true, w);
        if (mode == 1) style.border_collapse = parent_style.border_collapse;
        else if (mode == 2) style.border_collapse = initial_style.border_collapse;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "collapse") style.border_collapse = GRAVITY_BORDER_COLLAPSE_COLLAPSE;
            else if (kw == "separate") style.border_collapse = GRAVITY_BORDER_COLLAPSE_SEPARATE;
            else style.border_collapse = parent_style.border_collapse;
        }
    }
    {
        auto it = prop_map.find("border-spacing");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("border-spacing", true, w);
        if (mode == 1) {
            style.border_spacing_x_px = parent_style.border_spacing_x_px;
            style.border_spacing_y_px = parent_style.border_spacing_y_px;
        } else if (mode == 2) {
            style.border_spacing_x_px = initial_style.border_spacing_x_px;
            style.border_spacing_y_px = initial_style.border_spacing_y_px;
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            GravityCssLength lx{};
            GravityCssLength ly{};
            if (!parts.empty() && parse_length_from_tokens(parts[0], elem_ctx, false, lx)) {
                style.border_spacing_x_px = std::max(0.0F, lx.value);
                style.border_spacing_y_px = std::max(0.0F, lx.value);
            }
            if (parts.size() >= 2U && parse_length_from_tokens(parts[1], elem_ctx, false, ly)) {
                style.border_spacing_y_px = std::max(0.0F, ly.value);
            }
        }
    }
}

void apply_box_layout_display_position_flex_grid(CascadeApplyContext& ctx) {
    PropMap& prop_map = ctx.prop_map;
    const GravityNodeId node = ctx.node;
    const GravityComputedStyle& parent_style = ctx.parent_style;
    const GravityComputedStyleExt& parent_ext = ctx.parent_ext;
    const GravityComputedStyle& initial_style = ctx.initial_style;
    const GravityComputedStyleExt& initial_ext = ctx.initial_ext;
    const GridAreaMap& parent_grid_areas = ctx.parent_grid_areas;
    GravityStyleTree* const out_tree = ctx.out_tree;
    GridAreaMap* const out_own_grid_areas = ctx.out_own_grid_areas;
    GravityComputedStyle& style = ctx.style;
    GravityComputedStyleExt& ext = ctx.ext;
    const GravityDocument* const doc = ctx.doc;
    const bool in_display_none = ctx.in_display_none;
    const bool in_flex_or_grid_fc = ctx.in_flex_or_grid_fc;
    const GravityCssCalcContext& elem_ctx = ctx.elem_ctx;
    const CssFontMetricHint& font_metric_hint = ctx.font_metric_hint;
    GravityStyleTree::ExtraCssValues& extra_vals = ctx.extra_vals;
    auto ctx_for_cand = [&](const CandidateDecl* cd) noexcept {
        return ctx.ctx_for_cand(cd);
    };
    auto parse_float_ctx = [&](const std::vector<Token>& tokens, float& out,
                               const GravityCssCalcContext* custom_ctx = nullptr) {
        return ctx.parse_float_ctx(tokens, out, custom_ctx);
    };
    auto parse_int_ctx = [&](const std::vector<Token>& tokens, int32_t& out,
                             const GravityCssCalcContext* custom_ctx = nullptr) {
        return ctx.parse_int_ctx(tokens, out, custom_ctx);
    };
    auto apply_len = [&](const std::string& prop, bool allow_auto,
                         GravityCssLength& dst, GravityCssLength init_val,
                         GravityCssLength parent_val,
                         bool* out_explicit_non_auto = nullptr,
                         GravityCssAnchorSpec* out_anchor = nullptr,
                         bool is_anchor_size = false) {
        apply_box_len(ctx, prop, allow_auto, dst, init_val, parent_val,
                      out_explicit_non_auto, out_anchor, is_anchor_size);
    };

    bool is_legacy_webkit_box = false;
    bool is_run_in_display = false;
    bool is_list_item_flow_root = false;
    bool is_inline_list_item = false;
    if (auto it = prop_map.find("display"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("display", false, &cand);
            if (mode == 1) {
                style.display = parent_style.display;
                is_run_in_display = parent_ext.display_run_in;
                if (auto pdit = ctx.parent_extra_vals.extra_ser_props.find("display");
                    pdit != ctx.parent_extra_vals.extra_ser_props.end() &&
                    style.display == GRAVITY_DISPLAY_LIST_ITEM) {
                    if (pdit->second.find("flow-root") != std::string::npos) {
                        is_list_item_flow_root = true;
                    }
                    if (pdit->second.rfind("inline ", 0U) == 0U &&
                        pdit->second.find("list-item") != std::string::npos) {
                        is_inline_list_item = true;
                    }
                }
                break;
            }
            if (mode == 2) {
                style.display = initial_style.display;
                is_run_in_display = false;
                break;
            }
            GravityCssDisplay parsed = style.display;
            bool is_gl = false;
            bool is_lwb = false;
            bool is_ri = false;
            bool is_lifr = false;
            bool is_ili = false;
            if (parse_display_tokens(cand.tokens, parsed, is_gl, is_lwb, is_ri, is_lifr, is_ili)) {
                style.display = parsed;
                ext.is_grid_lanes = is_gl;
                is_legacy_webkit_box = is_lwb;
                is_run_in_display = is_ri;
                is_list_item_flow_root = is_lifr;
                is_inline_list_item = is_ili;
                break;
            }
        }
    }
    /* CSS Display 3 §2.7: root element display: contents computes to block. */
    if (ctx.is_root_element && style.display == GRAVITY_DISPLAY_CONTENTS) {
        style.display = GRAVITY_DISPLAY_BLOCK;
    }
    ext.display_run_in = is_run_in_display;
    const GravityAtom elem_tag =
        (doc != nullptr && node != GRAVITY_NODE_INVALID) ? gravity_dom_node_local_name(doc, node)
                                                         : GRAVITY_ATOM_INVALID;
    /* CSS Display 3 §2.4 & HTML §15.5.4: layout-internal display coercion on widgets/replaced & fieldset. */
    if (elem_tag == GRAVITY_ATOM_FIELDSET) {
        if (is_legacy_webkit_box || is_table_internal_display(style.display)) {
            style.display = GRAVITY_DISPLAY_BLOCK;
            is_legacy_webkit_box = false;
        }
    } else if (is_replaced_or_widget_element(doc, elem_tag) && is_table_internal_display(style.display)) {
        style.display = (elem_tag == GRAVITY_ATOM_BUTTON) ? GRAVITY_DISPLAY_INLINE_BLOCK
                                                          : GRAVITY_DISPLAY_INLINE;
    }
    if (auto it = prop_map.find("position"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("position", false, w);
        if (mode == 1) style.position = parent_style.position;
        else if (mode == 2) style.position = initial_style.position;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "static") style.position = GRAVITY_POSITION_STATIC;
            else if (kw == "relative") style.position = GRAVITY_POSITION_RELATIVE;
            else if (kw == "absolute") style.position = GRAVITY_POSITION_ABSOLUTE;
            else if (kw == "fixed") style.position = GRAVITY_POSITION_FIXED;
            else if (kw == "sticky") style.position = GRAVITY_POSITION_STICKY;
        }
    }
    if (gravity_dom_is_top_layer(doc, node) &&
        (style.position == GRAVITY_POSITION_STATIC ||
         style.position == GRAVITY_POSITION_RELATIVE ||
         style.position == GRAVITY_POSITION_STICKY)) {
        style.position = GRAVITY_POSITION_ABSOLUTE;
    }
    if (in_display_none || style.display == GRAVITY_DISPLAY_NONE || !in_flex_or_grid_fc) {
        if (style.min_width.unit == GRAVITY_LEN_AUTO &&
            (ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_MIN_WIDTH)) == 0U) {
            style.min_width = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        }
        if (style.min_height.unit == GRAVITY_LEN_AUTO &&
            (ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_MIN_HEIGHT)) == 0U) {
            style.min_height = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        }
    }
    if (auto it = prop_map.find("fit-tolerance"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("fit-tolerance", false, &cand);
            if (mode == 1) {
                ext.fit_tolerance_mode = parent_ext.fit_tolerance_mode;
                ext.fit_tolerance = parent_ext.fit_tolerance;
                break;
            }
            if (mode == 2) {
                ext.fit_tolerance_mode = initial_ext.fit_tolerance_mode;
                ext.fit_tolerance = initial_ext.fit_tolerance;
                break;
            }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "normal") {
                ext.fit_tolerance_mode = 0U;
                ext.fit_tolerance = GravityCssLength{};
                break;
            }
            if (kw == "infinite") {
                ext.fit_tolerance_mode = 1U;
                ext.fit_tolerance = GravityCssLength{};
                break;
            }
            bool is_def = false;
            GravityCssLength flen{};
            if (parse_length_or_deferred_calc(cand.tokens, elem_ctx, false, flen, is_def,
                                              &font_metric_hint)) {
                if ((flen.unit == GRAVITY_LEN_PX || flen.unit == GRAVITY_LEN_PERCENT) &&
                    flen.value < 0.0F) {
                    flen.value = 0.0F;
                }
                ext.fit_tolerance_mode = 2U;
                ext.fit_tolerance = flen;
                break;
            }
        }
    }
    if (auto it = prop_map.find("float"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("float", false, w);
        if (mode == 1) style.float_mode = parent_style.float_mode;
        else if (mode == 2) style.float_mode = initial_style.float_mode;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "left") style.float_mode = GRAVITY_FLOAT_LEFT;
            else if (kw == "right") style.float_mode = GRAVITY_FLOAT_RIGHT;
            else if (kw == "none") style.float_mode = GRAVITY_FLOAT_NONE;
        }
    }
    {
        const bool parent_is_flex_or_grid =
            (parent_style.display == GRAVITY_DISPLAY_FLEX ||
             parent_style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
             parent_style.display == GRAVITY_DISPLAY_GRID ||
             parent_style.display == GRAVITY_DISPLAY_INLINE_GRID);
        const bool is_inline_pre_block =
            (style.display == GRAVITY_DISPLAY_INLINE ||
             style.display == GRAVITY_DISPLAY_INLINE_BLOCK ||
             style.display == GRAVITY_DISPLAY_INLINE_TABLE ||
             style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
             style.display == GRAVITY_DISPLAY_INLINE_GRID);
        ext.was_inline_display = is_inline_pre_block;
        const bool is_oof_box = (style.position == GRAVITY_POSITION_ABSOLUTE ||
                                 style.position == GRAVITY_POSITION_FIXED);
        const bool is_floated_box = (style.float_mode != GRAVITY_FLOAT_NONE);
        if (is_oof_box || is_floated_box || parent_is_flex_or_grid) {
            /* CSS 2 §9.7 / CSS Display 3 §2.7: blockify inline, run-in, and table-internal boxes. */
            ext.display_run_in = false;
            is_inline_list_item = false;
            switch (style.display) {
                case GRAVITY_DISPLAY_INLINE:
                case GRAVITY_DISPLAY_INLINE_BLOCK:
                case GRAVITY_DISPLAY_TABLE_ROW_GROUP:
                case GRAVITY_DISPLAY_TABLE_HEADER_GROUP:
                case GRAVITY_DISPLAY_TABLE_FOOTER_GROUP:
                case GRAVITY_DISPLAY_TABLE_ROW:
                case GRAVITY_DISPLAY_TABLE_COLUMN_GROUP:
                case GRAVITY_DISPLAY_TABLE_COLUMN:
                case GRAVITY_DISPLAY_TABLE_CELL:
                case GRAVITY_DISPLAY_TABLE_CAPTION:
                    style.display = GRAVITY_DISPLAY_BLOCK;
                    break;
                case GRAVITY_DISPLAY_INLINE_TABLE:
                    style.display = GRAVITY_DISPLAY_TABLE;
                    break;
                case GRAVITY_DISPLAY_INLINE_FLEX:
                    style.display = GRAVITY_DISPLAY_FLEX;
                    break;
                case GRAVITY_DISPLAY_INLINE_GRID:
                    style.display = GRAVITY_DISPLAY_GRID;
                    break;
                default:
                    break;
            }
        }
    }
    if (style.display == GRAVITY_DISPLAY_LIST_ITEM) {
        if (is_inline_list_item && is_list_item_flow_root) {
            extra_vals.extra_ser_props["display"] = "inline flow-root list-item";
        } else if (is_inline_list_item) {
            extra_vals.extra_ser_props["display"] = "inline list-item";
        } else if (is_list_item_flow_root) {
            extra_vals.extra_ser_props["display"] = "flow-root list-item";
        }
    }
    if (style.display == GRAVITY_DISPLAY_INLINE) {
        if (auto blit = prop_map.find("border-left-width"); blit != prop_map.end()) {
            const CandidateDecl* bw = select_winning_candidate(blit->second);
            if (bw != nullptr) {
                const auto parts = split_tokens_by_space(bw->tokens);
                if (parts.size() == 1U && parts[0].size() == 1U &&
                    parts[0][0].kind == TokenKind::Dimension &&
                    ascii_lower(parts[0][0].unit) == "em" &&
                    std::isfinite(parts[0][0].number_value) && parts[0][0].number_value >= 0.0) {
                    extra_vals.extra_ser_props["inline-blw-em"] =
                        std::to_string(parts[0][0].number_value);
                }
            }
        }
    }
    if (auto it = prop_map.find("box-sizing"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("box-sizing", false, w);
        if (mode == 1) style.box_sizing = parent_style.box_sizing;
        else if (mode == 2) style.box_sizing = initial_style.box_sizing;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "border-box") style.box_sizing = GRAVITY_BOX_SIZING_BORDER_BOX;
            else if (kw == "content-box") style.box_sizing = GRAVITY_BOX_SIZING_CONTENT_BOX;
        }
    }
    if (auto it = prop_map.find("clear"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("clear", false, w);
        if (mode == 1) style.clear_mode = parent_style.clear_mode;
        else if (mode == 2) style.clear_mode = initial_style.clear_mode;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "left") style.clear_mode = GRAVITY_CLEAR_LEFT;
            else if (kw == "right") style.clear_mode = GRAVITY_CLEAR_RIGHT;
            else if (kw == "both") style.clear_mode = GRAVITY_CLEAR_BOTH;
            else if (kw == "none") style.clear_mode = GRAVITY_CLEAR_NONE;
        }
    }

    /* CSS Contain 2 §3 / §4: apply content-visibility implied containment, display-type applicability,
     * BFC / stacking-context / paint-clipping side effects while preserving CSSOM computed values. */
    const GravityCssColor orig_text_color = style.color;
    {
        if (ext.content_visibility == GRAVITY_CONTENT_VISIBILITY_AUTO) {
            ext.contain_flags = static_cast<uint8_t>(
                ext.contain_flags | GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_STYLE | GRAVITY_CONTAIN_PAINT);
        } else if (ext.content_visibility == GRAVITY_CONTENT_VISIBILITY_HIDDEN) {
            ext.contain_flags = static_cast<uint8_t>(
                ext.contain_flags | GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_STYLE |
                GRAVITY_CONTAIN_PAINT | GRAVITY_CONTAIN_SIZE);
        }
        const bool is_non_atomic_inline =
            (style.display == GRAVITY_DISPLAY_INLINE &&
             !is_replaced_or_widget_element(doc, elem_tag) &&
             !is_legend_element(doc, elem_tag));
        const bool is_contents_or_none =
            (style.display == GRAVITY_DISPLAY_CONTENTS || style.display == GRAVITY_DISPLAY_NONE);
        const bool is_non_cell_internal_table =
            (style.display == GRAVITY_DISPLAY_TABLE_ROW ||
             style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
             style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
             style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP ||
             style.display == GRAVITY_DISPLAY_TABLE_COLUMN ||
             style.display == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP);
        const bool is_ruby_box = is_ruby_non_containable(elem_tag, style.display, prop_map);
        const bool is_table_box_no_size_c =
            (style.display == GRAVITY_DISPLAY_TABLE ||
             style.display == GRAVITY_DISPLAY_INLINE_TABLE ||
             style.display == GRAVITY_DISPLAY_TABLE_CELL);
        const bool is_body_elem = (elem_tag == GRAVITY_ATOM_BODY);

        if (is_non_atomic_inline || is_contents_or_none || is_non_cell_internal_table || is_ruby_box) {
            ext.contain_flags = static_cast<uint8_t>(
                ext.contain_flags & ~(GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE |
                                      GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT));
        } else if (is_table_box_no_size_c) {
            /* CSS Contain 2 §3.1: size/inline-size containment does not apply to table or table-cell boxes. */
            ext.contain_flags = static_cast<uint8_t>(
                ext.contain_flags & ~(GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE));
        }

        const bool has_layout_c = (ext.contain_flags & GRAVITY_CONTAIN_LAYOUT) != 0U;
        const bool has_paint_c = (ext.contain_flags & GRAVITY_CONTAIN_PAINT) != 0U;
        const bool has_size_c = (ext.contain_flags & GRAVITY_CONTAIN_SIZE) != 0U;
        if (has_layout_c || has_paint_c) {
            /* CSS Contain 2 §3.2 / §3.3: layout and paint containment establish a stacking context. */
            ext.isolate = true;
            if (style.display == GRAVITY_DISPLAY_BLOCK && !ctx.is_root_element && !is_body_elem) {
                /* Promote to independent formatting context (BFC) without altering serialized display. */
                style.display = GRAVITY_DISPLAY_FLOW_ROOT;
                if (!extra_vals.extra_ser_props.contains("display")) {
                    extra_vals.extra_ser_props["display"] = "block";
                }
            }
        }
        if (has_paint_c && !ctx.is_root_element && !is_body_elem) {
            /* CSS Contain 2 §3.3: paint containment clips to padding edge without changing CSSOM overflow.
             * Avoid mutating style.overflow_y on inline-block so inline-block baseline export is preserved
             * (display_list clips the full 2D padding box whenever overflow_x != visible). */
            if (style.overflow_x == GRAVITY_OVERFLOW_VISIBLE) {
                style.overflow_x = GRAVITY_OVERFLOW_CLIP;
            }
            if (style.display != GRAVITY_DISPLAY_INLINE_BLOCK &&
                style.overflow_y == GRAVITY_OVERFLOW_VISIBLE) {
                style.overflow_y = GRAVITY_OVERFLOW_CLIP;
            }
        }
        /* CSS Will Change §2: will-change: contain establishes a stacking context and CB. */
        if (auto wcit = prop_map.find("will-change"); wcit != prop_map.end()) {
            const CandidateDecl* wcw = select_winning_candidate(wcit->second);
            if (wcw != nullptr && eval_keyword("will-change", false, wcw) == 0) {
                for (const Token& tk : wcw->tokens) {
                    if (tk.kind == TokenKind::Ident && ascii_lower(tk.text) == "contain") {
                        ext.isolate = true;
                        ext.will_change_cb = true;
                        break;
                    }
                }
            }
        }
        /* CSS Contain 2 §4: content-visibility: hidden skips contents only when size containment applies. */
        if (ext.content_visibility == GRAVITY_CONTENT_VISIBILITY_HIDDEN && has_size_c &&
            !is_contents_or_none) {
            ext.break_flags = static_cast<uint8_t>(ext.break_flags | kBreakInsideAvoidBit);
            if (!extra_vals.extra_ser_props.contains("color")) {
                extra_vals.extra_ser_props["color"] = format_css_color_srgb(orig_text_color);
            }
            style.color.a = 0U;
        }
        if (parent_ext.content_visibility == GRAVITY_CONTENT_VISIBILITY_HIDDEN &&
            (parent_ext.contain_flags & GRAVITY_CONTAIN_SIZE) != 0U) {
            /* CSS Contain 2 §4: descendants of an active content-visibility: hidden box skip layout/paint. */
            style.display = GRAVITY_DISPLAY_NONE;
        }
    }

    /* WHATWG Compat & CSS Basic UI 4: appearance, -webkit-text-fill-color, -webkit-text-stroke-*. */
    if (auto it = prop_map.find("appearance"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("appearance", false, w);
        if (mode == 1) ext.appearance = parent_ext.appearance;
        else if (mode == 2) ext.appearance = initial_ext.appearance;
        else if (w != nullptr) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "none") ext.appearance = GRAVITY_APPEARANCE_NONE;
            else if (kw == "auto" || kw == "base" || kw == "base-select" ||
                     kw == "textfield" || kw == "button" || kw == "checkbox" ||
                     kw == "radio" || kw == "menulist" || kw == "menulist-button" ||
                     kw == "listbox" || kw == "meter" || kw == "progress-bar" ||
                     kw == "searchfield" || kw == "textarea") {
                ext.appearance = GRAVITY_APPEARANCE_AUTO;
            }
        }
    }
    {
        auto it = prop_map.find("-webkit-text-fill-color");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("-webkit-text-fill-color", true, w);
        if (mode == 1) {
            ext.has_text_fill_color = parent_ext.has_text_fill_color;
            ext.text_fill_color = parent_ext.text_fill_color;
        } else if (mode == 2) {
            ext.has_text_fill_color = false;
            ext.text_fill_color = GravityCssColor{};
        } else if (w != nullptr) {
            if (is_keyword_token(w->tokens, "currentcolor")) {
                ext.has_text_fill_color = false;
                ext.text_fill_color = orig_text_color;
            } else {
                GravityCssColor parsed_tfc{};
                if (parse_color_with_scheme(w->tokens, orig_text_color, ctx.elem_prefers_dark, parsed_tfc,
                                            &elem_ctx)) {
                    ext.has_text_fill_color = true;
                    ext.text_fill_color = parsed_tfc;
                } else {
                    ext.has_text_fill_color = parent_ext.has_text_fill_color;
                    ext.text_fill_color = parent_ext.text_fill_color;
                }
            }
        }
        if (ext.has_text_fill_color) {
            if (!extra_vals.extra_ser_props.contains("color")) {
                extra_vals.extra_ser_props["color"] = format_css_color_srgb(orig_text_color);
            }
            extra_vals.extra_ser_props["-webkit-text-fill-color"] =
                format_css_color_srgb(ext.text_fill_color);
            if (ext.content_visibility != GRAVITY_CONTENT_VISIBILITY_HIDDEN) {
                style.color = ext.text_fill_color;
            }
        }
    }
    {
        auto it = prop_map.find("-webkit-text-stroke-width");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("-webkit-text-stroke-width", true, w);
        if (mode == 1) {
            ext.text_stroke_width_px = parent_ext.text_stroke_width_px;
        } else if (mode == 2) {
            ext.text_stroke_width_px = 0.0F;
        } else if (w != nullptr) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "thin") ext.text_stroke_width_px = static_cast<float>(GRAVITY_CSS_BORDER_THIN_PX);
            else if (kw == "medium") ext.text_stroke_width_px = static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX);
            else if (kw == "thick") ext.text_stroke_width_px = static_cast<float>(GRAVITY_CSS_BORDER_THICK_PX);
            else {
                GravityCssLength sw{};
                if (parse_length_from_tokens(w->tokens, elem_ctx, false, sw, &font_metric_hint) &&
                    sw.unit == GRAVITY_LEN_PX) {
                    ext.text_stroke_width_px = clamp_css_float(sw.value, true);
                } else {
                    ext.text_stroke_width_px = parent_ext.text_stroke_width_px;
                }
            }
        }
    }
    {
        auto it = prop_map.find("-webkit-text-stroke-color");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("-webkit-text-stroke-color", true, w);
        if (mode == 1) {
            ext.has_text_stroke_color = parent_ext.has_text_stroke_color;
            ext.text_stroke_color = parent_ext.text_stroke_color;
        } else if (mode == 2) {
            ext.has_text_stroke_color = false;
            ext.text_stroke_color = GravityCssColor{};
        } else if (w != nullptr) {
            GravityCssColor parsed_tsc{};
            if (parse_color_with_scheme(w->tokens, orig_text_color, ctx.elem_prefers_dark, parsed_tsc,
                                        &elem_ctx)) {
                ext.has_text_stroke_color = true;
                ext.text_stroke_color = parsed_tsc;
            } else {
                ext.has_text_stroke_color = parent_ext.has_text_stroke_color;
                ext.text_stroke_color = parent_ext.text_stroke_color;
            }
        }
    }

    if (auto it = prop_map.find("aspect-ratio"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const int ar_mode = eval_keyword("aspect-ratio", false, w);
            if (ar_mode == 1) {
                ext.aspect_ratio = parent_ext.aspect_ratio;
                ext.has_aspect_ratio = parent_ext.has_aspect_ratio;
                ext.aspect_ratio_auto = parent_ext.aspect_ratio_auto;
            } else if (ar_mode == 2) {
                ext.aspect_ratio = 0.0F;
                ext.has_aspect_ratio = false;
                ext.aspect_ratio_auto = false;
            } else {
                float ar = 0.0F;
                if (parse_aspect_ratio_tokens(w->tokens, ar)) {
                    const auto ar_toks = trim_ws_token_edges(w->tokens);
                    const bool ar_has_auto =
                        (!ar_toks.empty() && ar_toks[0].kind == TokenKind::Ident &&
                         ascii_lower(ar_toks[0].text) == "auto") ||
                        (!ar_toks.empty() && ar_toks.back().kind == TokenKind::Ident &&
                         ascii_lower(ar_toks.back().text) == "auto");
                    ext.aspect_ratio_auto = ar_has_auto;
                    if (ar > 0.0F) {
                        ext.aspect_ratio = ar;
                        ext.has_aspect_ratio = true;
                    } else {
                        ext.aspect_ratio = 0.0F;
                        ext.has_aspect_ratio = false;
                    }
                    const size_t num_start =
                        (!ar_toks.empty() && ar_toks[0].kind == TokenKind::Ident &&
                         ascii_lower(ar_toks[0].text) == "auto") ? 1U : 0U;
                    const size_t num_end =
                        (ar_toks.size() > num_start && ar_toks.back().kind == TokenKind::Ident &&
                         ascii_lower(ar_toks.back().text) == "auto") ? (ar_toks.size() - 1U) : ar_toks.size();
                    size_t slash_pos = num_end;
                    int paren_depth = 0;
                    for (size_t k = num_start; k < num_end; ++k) {
                        if (ar_toks[k].kind == TokenKind::Function ||
                            ar_toks[k].kind == TokenKind::LeftParen) {
                            ++paren_depth;
                        } else if (ar_toks[k].kind == TokenKind::RightParen) {
                            if (paren_depth > 0) --paren_depth;
                        } else if (paren_depth == 0 && ar_toks[k].kind == TokenKind::Delim &&
                                   ar_toks[k].delim == '/') {
                            slash_pos = k;
                            break;
                        }
                    }
                    auto fmt_ar_num = [](double v) -> std::string {
                        if (std::abs(v - std::round(v)) < kSerIntEps) {
                            return std::to_string(static_cast<long long>(std::llround(v)));
                        }
                        char buf[kAspectRatioFmtBufCap];
                        std::snprintf(buf, sizeof(buf), "%.6g", v);
                        return std::string(buf);
                    };
                    if (slash_pos < num_end) {
                        std::vector<Token> num_t(ar_toks.begin() + static_cast<ptrdiff_t>(num_start),
                                                 ar_toks.begin() + static_cast<ptrdiff_t>(slash_pos));
                        std::vector<Token> den_t(ar_toks.begin() + static_cast<ptrdiff_t>(slash_pos + 1U),
                                                 ar_toks.begin() + static_cast<ptrdiff_t>(num_end));
                        double nv = 0.0, dv = 0.0;
                        if (parse_scalar_number_ex(trim_ws_token_edges(num_t), elem_ctx, false, nv) &&
                            parse_scalar_number_ex(trim_ws_token_edges(den_t), elem_ctx, false, dv) &&
                            std::isfinite(nv) && std::isfinite(dv) && nv >= 0.0 && dv >= 0.0) {
                            extra_vals.extra_ser_props["aspect-ratio"] =
                                (ar_has_auto ? std::string("auto ") : std::string{}) +
                                fmt_ar_num(nv) + " / " + fmt_ar_num(dv);
                        }
                    } else if (ar_has_auto && ar > 0.0F) {
                        extra_vals.extra_ser_props["aspect-ratio"] =
                            "auto " + fmt_ar_num(static_cast<double>(ar)) + " / 1";
                    }
                }
            }
        }
    }

    if (auto it = prop_map.find("z-index"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("z-index", false, w);
        if (mode == 1) { style.z_index = parent_style.z_index; style.has_z_index = parent_style.has_z_index; }
        else if (mode == 2) { style.z_index = 0; style.has_z_index = false; }
        else {
            int32_t zi = 0;
            const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
            if (parse_int_ctx(w->tokens, zi, &cand_ctx)) {
                style.z_index = zi;
                style.has_z_index = true;
            }
        }
    }
    /* Flex properties (with legacy -webkit-box-* mapping before standard overrides) */
    if (is_legacy_webkit_box) {
        bool wb_col = false;
        bool wb_rev = false;
        if (auto it = prop_map.find("-webkit-box-orient"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr) {
                const std::string kw = ident_lower(w->tokens);
                wb_col = (kw == "vertical" || kw == "block-axis");
            }
        }
        /* CSS Overflow 4 §5.1 / legacy -webkit-box compat: display: -webkit-box with vertical
         * -webkit-box-orient and active line-clamp / -webkit-line-clamp becomes a block container
         * rather than a flex container (ignoring flex alignment properties). */
        if (wb_col && ext.line_clamp > 0U && style.display == GRAVITY_DISPLAY_FLEX) {
            style.display = GRAVITY_DISPLAY_BLOCK;
            is_legacy_webkit_box = false;
        }
        if (is_legacy_webkit_box) {
            if (auto it = prop_map.find("-webkit-box-direction"); it != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(it->second);
                if (w != nullptr) {
                    wb_rev = (ident_lower(w->tokens) == "reverse");
                }
            }
            style.flex_direction = wb_col ? (wb_rev ? GRAVITY_FLEX_COLUMN_REVERSE : GRAVITY_FLEX_COLUMN)
                                          : (wb_rev ? GRAVITY_FLEX_ROW_REVERSE : GRAVITY_FLEX_ROW);
            if (auto it = prop_map.find("-webkit-box-pack"); it != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(it->second);
                if (w != nullptr) {
                    const std::string kw = ident_lower(w->tokens);
                    if (kw == "start") { style.justify_content = GRAVITY_ALIGN_FLEX_START; ext.justify_content_flags = 0U; }
                    else if (kw == "end") { style.justify_content = GRAVITY_ALIGN_FLEX_END; ext.justify_content_flags = 0U; }
                    else if (kw == "center") { style.justify_content = GRAVITY_ALIGN_CENTER; ext.justify_content_flags = 0U; }
                    else if (kw == "justify") { style.justify_content = GRAVITY_ALIGN_SPACE_BETWEEN; ext.justify_content_flags = 0U; }
                }
            }
            if (auto it = prop_map.find("-webkit-box-align"); it != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(it->second);
                if (w != nullptr) {
                    const std::string kw = ident_lower(w->tokens);
                    if (kw == "start") { style.align_items = GRAVITY_ALIGN_FLEX_START; ext.align_items_flags = 0U; }
                    else if (kw == "end") { style.align_items = GRAVITY_ALIGN_FLEX_END; ext.align_items_flags = 0U; }
                    else if (kw == "center") { style.align_items = GRAVITY_ALIGN_CENTER; ext.align_items_flags = 0U; }
                    else if (kw == "baseline") { style.align_items = GRAVITY_ALIGN_BASELINE; ext.align_items_flags = 0U; }
                    else if (kw == "stretch") { style.align_items = GRAVITY_ALIGN_STRETCH; ext.align_items_flags = 0U; }
                }
            }
        }
    }
    if (auto it = prop_map.find("flex-direction"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("flex-direction", false, w);
        if (mode == 1) style.flex_direction = parent_style.flex_direction;
        else if (mode == 2) style.flex_direction = initial_style.flex_direction;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "row") style.flex_direction = GRAVITY_FLEX_ROW;
            else if (kw == "row-reverse") style.flex_direction = GRAVITY_FLEX_ROW_REVERSE;
            else if (kw == "column") style.flex_direction = GRAVITY_FLEX_COLUMN;
            else if (kw == "column-reverse") style.flex_direction = GRAVITY_FLEX_COLUMN_REVERSE;
        }
    }
    if (auto it = prop_map.find("flex-wrap"); it != prop_map.end() && !is_legacy_webkit_box) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("flex-wrap", false, w);
        if (mode == 1) style.flex_wrap = parent_style.flex_wrap;
        else if (mode == 2) style.flex_wrap = initial_style.flex_wrap;
        else {
            const auto parts = split_tokens_by_space(w->tokens);
            bool has_nowrap = false;
            bool has_wrap = false;
            bool has_wrap_rev = false;
            bool has_balance = false;
            bool invalid_tok = parts.empty();
            for (const auto& grp : parts) {
                const std::string kw = ident_lower(grp);
                if (kw == "nowrap" && !has_nowrap && !has_wrap && !has_wrap_rev) has_nowrap = true;
                else if (kw == "wrap" && !has_nowrap && !has_wrap && !has_wrap_rev) has_wrap = true;
                else if (kw == "wrap-reverse" && !has_nowrap && !has_wrap && !has_wrap_rev) has_wrap_rev = true;
                else if (kw == "balance" && !has_balance) has_balance = true;
                else { invalid_tok = true; break; }
            }
            if (!invalid_tok) {
                if (has_nowrap) style.flex_wrap = GRAVITY_FLEX_NOWRAP;
                else if (has_wrap_rev && has_balance) style.flex_wrap = GRAVITY_FLEX_WRAP_REVERSE_BALANCE;
                else if (has_wrap_rev) style.flex_wrap = GRAVITY_FLEX_WRAP_REVERSE;
                else if (has_balance) style.flex_wrap = GRAVITY_FLEX_WRAP_BALANCE;
                else if (has_wrap) style.flex_wrap = GRAVITY_FLEX_WRAP;
            }
        }
    }
    if (auto it = prop_map.find("flex-line-count"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("flex-line-count", false, w);
        if (mode == 1) ext.flex_line_count = parent_ext.flex_line_count;
        else if (mode == 2) ext.flex_line_count = initial_ext.flex_line_count;
        else if (is_keyword_token(w->tokens, "none") || is_keyword_token(w->tokens, "auto")) {
            ext.flex_line_count = 0U;
        } else {
            const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
            int32_t flc = 0;
            if (parse_int_ctx(w->tokens, flc, &cand_ctx)) {
                if (flc >= 1) ext.flex_line_count = static_cast<uint32_t>(flc);
                else if (token_slice_is_calc(w->tokens)) ext.flex_line_count = 1U;
            }
        }
    }
    if (auto it = prop_map.find("justify-content"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("justify-content", false, w);
        if (mode == 1) {
            style.justify_content = parent_style.justify_content;
            ext.justify_content_flags = parent_ext.justify_content_flags;
        } else if (mode == 2 || w == nullptr) {
            style.justify_content = initial_style.justify_content;
            ext.justify_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("justify-content", false, &cand);
                if (cm == 1) {
                    style.justify_content = parent_style.justify_content;
                    ext.justify_content_flags = parent_ext.justify_content_flags;
                    break;
                }
                if (cm == 2) {
                    style.justify_content = initial_style.justify_content;
                    ext.justify_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_FLEX_START, true, a, fl)) {
                    style.justify_content = a;
                    ext.justify_content_flags = fl;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("align-items"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("align-items", false, w);
        if (mode == 1) {
            style.align_items = parent_style.align_items;
            ext.align_items_flags = parent_ext.align_items_flags;
        } else if (mode == 2) {
            style.align_items = initial_style.align_items;
            ext.align_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("align-items", false, &cand);
                if (cm == 1) {
                    style.align_items = parent_style.align_items;
                    ext.align_items_flags = parent_ext.align_items_flags;
                    break;
                }
                if (cm == 2) {
                    style.align_items = initial_style.align_items;
                    ext.align_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, false, a, fl, true)) {
                    style.align_items = a;
                    ext.align_items_flags = fl;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("align-content"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("align-content", false, w);
        if (mode == 1) {
            style.align_content = parent_style.align_content;
            ext.align_content_flags = parent_ext.align_content_flags;
        } else if (mode == 2 || w == nullptr) {
            style.align_content = initial_style.align_content;
            ext.align_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("align-content", false, &cand);
                if (cm == 1) {
                    style.align_content = parent_style.align_content;
                    ext.align_content_flags = parent_ext.align_content_flags;
                    break;
                }
                if (cm == 2) {
                    style.align_content = initial_style.align_content;
                    ext.align_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl = GRAVITY_ALIGN_FLAG_NONE;
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, false, a, fl)) {
                    style.align_content = a;
                    ext.align_content_flags = fl;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("justify-items"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("justify-items", false, w);
        if (mode == 1) {
            ext.justify_items = parent_ext.justify_items;
            ext.justify_items_flags = parent_ext.justify_items_flags;
        } else if (mode == 2) {
            ext.justify_items = initial_ext.justify_items;
            ext.justify_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("justify-items", false, &cand);
                if (cm == 1) {
                    ext.justify_items = parent_ext.justify_items;
                    ext.justify_items_flags = parent_ext.justify_items_flags;
                    break;
                }
                if (cm == 2) {
                    ext.justify_items = initial_ext.justify_items;
                    ext.justify_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, true, a, fl, true)) {
                    ext.justify_items = a;
                    ext.justify_items_flags = fl;
                    break;
                }
            }
        }
    } else {
        ext.justify_items = initial_ext.justify_items;
        ext.justify_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    }
    if (auto it = prop_map.find("justify-self"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("justify-self", false, w);
        if (mode == 1) {
            ext.justify_self = parent_ext.justify_self;
            ext.justify_self_flags = parent_ext.justify_self_flags;
            ext.has_justify_self = parent_ext.has_justify_self;
        } else if (mode == 2) {
            ext.justify_self = initial_ext.justify_self;
            ext.justify_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
            ext.has_justify_self = false;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("justify-self", false, &cand);
                if (cm == 1) {
                    ext.justify_self = parent_ext.justify_self;
                    ext.justify_self_flags = parent_ext.justify_self_flags;
                    ext.has_justify_self = parent_ext.has_justify_self;
                    break;
                }
                if (cm == 2 || ident_lower(cand.tokens) == "auto") {
                    ext.justify_self = initial_ext.justify_self;
                    ext.justify_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    ext.has_justify_self = false;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, true, a, fl, true)) {
                    ext.justify_self = a;
                    ext.justify_self_flags = fl;
                    ext.has_justify_self = true;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("align-self"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("align-self", false, w);
        if (mode == 1) {
            style.align_self = parent_style.align_self;
            ext.align_self_flags = parent_ext.align_self_flags;
            style.has_align_self = parent_style.has_align_self;
        } else if (mode == 2) {
            style.align_self = initial_style.align_self;
            ext.align_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
            style.has_align_self = false;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("align-self", false, &cand);
                if (cm == 1) {
                    style.align_self = parent_style.align_self;
                    ext.align_self_flags = parent_ext.align_self_flags;
                    style.has_align_self = parent_style.has_align_self;
                    break;
                }
                if (cm == 2 || ident_lower(cand.tokens) == "auto") {
                    style.align_self = initial_style.align_self;
                    ext.align_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    style.has_align_self = false;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, false, a, fl, true)) {
                    style.align_self = a;
                    ext.align_self_flags = fl;
                    style.has_align_self = true;
                    break;
                }
            }
        }
    }
    /* WHATWG Compat: -webkit-box children default to flex-shrink: 0 and support -webkit-box-flex / -webkit-box-ordinal-group. */
    const bool parent_is_legacy_webkit_box = [&]() noexcept -> bool {
        const auto pit = ctx.parent_extra_vals.extra_ser_props.find("display");
        if (pit == ctx.parent_extra_vals.extra_ser_props.end()) return false;
        return pit->second == "-webkit-box" || pit->second == "-webkit-inline-box";
    }();
    bool has_explicit_flex_grow = false;
    bool has_explicit_flex_shrink = false;
    bool has_explicit_flex_basis = false;
    bool has_explicit_order = false;
    if (auto it = prop_map.find("flex-grow"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("flex-grow", false, &cand);
            if (mode == 1) { style.flex_grow = parent_style.flex_grow; has_explicit_flex_grow = true; break; }
            if (mode == 2) { style.flex_grow = initial_style.flex_grow; has_explicit_flex_grow = true; break; }
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            float fg = 0.0F;
            if (parse_float_ctx(cand.tokens, fg, &cand_ctx)) {
                if (fg >= 0.0F) {
                    style.flex_grow = fg;
                    has_explicit_flex_grow = true;
                    break;
                }
                if (token_slice_is_calc(cand.tokens)) {
                    style.flex_grow = 0.0F;
                    has_explicit_flex_grow = true;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("flex-shrink"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("flex-shrink", false, &cand);
            if (mode == 1) { style.flex_shrink = parent_style.flex_shrink; has_explicit_flex_shrink = true; break; }
            if (mode == 2) { style.flex_shrink = initial_style.flex_shrink; has_explicit_flex_shrink = true; break; }
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            float fs = 1.0F;
            if (parse_float_ctx(cand.tokens, fs, &cand_ctx)) {
                if (fs >= 0.0F) {
                    style.flex_shrink = fs;
                    has_explicit_flex_shrink = true;
                    break;
                }
                if (token_slice_is_calc(cand.tokens)) {
                    style.flex_shrink = 0.0F;
                    has_explicit_flex_shrink = true;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("order"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("order", false, &cand);
            if (mode == 1) { style.order = parent_style.order; has_explicit_order = true; break; }
            if (mode == 2) { style.order = initial_style.order; has_explicit_order = true; break; }
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            if (parse_int_ctx(cand.tokens, style.order, &cand_ctx)) { has_explicit_order = true; break; }
        }
    }
    apply_len("flex-basis", true, style.flex_basis, initial_style.flex_basis, parent_style.flex_basis,
              &has_explicit_flex_basis);
    if (parent_is_legacy_webkit_box) {
        if (!has_explicit_flex_shrink) {
            style.flex_shrink = 0.0F;
        }
        if (auto it = prop_map.find("-webkit-box-flex"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr) {
                float bf = 0.0F;
                const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
                if (parse_float_ctx(w->tokens, bf, &cand_ctx) && bf >= 0.0F) {
                    if (!has_explicit_flex_grow) style.flex_grow = bf;
                    if (!has_explicit_flex_shrink) style.flex_shrink = bf;
                    if (bf > 0.0F && !has_explicit_flex_basis) {
                        const bool parent_vert_box =
                            (parent_style.flex_direction == GRAVITY_FLEX_COLUMN ||
                             parent_style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE);
                        const GravityCssLength& main_sz = parent_vert_box ? style.height : style.width;
                        if (main_sz.unit == GRAVITY_LEN_AUTO || main_sz.unit == GRAVITY_LEN_NONE) {
                            style.flex_basis = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                        }
                    }
                }
            }
        }
        if (!has_explicit_order) {
            if (auto it = prop_map.find("-webkit-box-ordinal-group"); it != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(it->second);
                int32_t og = 1;
                const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
                if (w != nullptr && parse_int_ctx(w->tokens, og, &cand_ctx) && og >= 1) {
                    style.order = og;
                }
            }
        }
    }
    ext.flex_basis_fn_kind = 0U;
    ext.flex_basis_fn_arg = GravityCssLength{};
    if (auto it = prop_map.find("flex-basis"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("flex-basis", false, w);
        if (mode == 1) {
            ext.flex_basis_content = parent_ext.flex_basis_content;
            ext.flex_basis_fn_kind = parent_ext.flex_basis_fn_kind;
            ext.flex_basis_fn_arg = parent_ext.flex_basis_fn_arg;
        } else if (mode == 2) {
            ext.flex_basis_content = false;
        } else if (w != nullptr && is_keyword_token(w->tokens, "content")) {
            ext.flex_basis_content = true;
        } else {
            if (w != nullptr && w->tokens.size() >= 2U && w->tokens[0].kind == TokenKind::Function &&
                w->tokens.back().kind == TokenKind::RightParen) {
                const std::string fn = ascii_lower(w->tokens[0].text);
                if (fn == "fit-content" || fn == "stretch") {
                    std::vector<Token> inner(w->tokens.begin() + 1U, w->tokens.end() - 1U);
                    const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
                    GravityCssLength arg_len{};
                    if (parse_length_from_tokens(inner, cand_ctx, false, arg_len, &font_metric_hint)) {
                        if (arg_len.unit == GRAVITY_LEN_PX && arg_len.value < 0.0F) arg_len.value = 0.0F;
                        ext.flex_basis_fn_kind = (fn == "fit-content") ? 1U : 2U;
                        ext.flex_basis_fn_arg = arg_len;
                        style.flex_basis = GravityCssLength{
                            (fn == "fit-content") ? GRAVITY_LEN_FIT_CONTENT : GRAVITY_LEN_STRETCH,
                            0.0F, 0.0F};
                    }
                }
            }
            if ((ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_FLEX_BASIS)) == 0U) {
                ext.flex_basis_content = false;
            }
        }
    } else {
        ext.flex_basis_content = false;
    }
    auto apply_gap_len = [&](const char* prop, GravityCssLength& dst,
                             GravityCssLength init_val, GravityCssLength parent_val) {
        auto it = prop_map.find(prop);
        if (it != prop_map.end() && !it->second.empty()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr && is_keyword_token(w->tokens, "normal")) {
                dst = init_val;
                return;
            }
        }
        apply_len(prop, false, dst, init_val, parent_val);
    };
    apply_gap_len("row-gap", style.row_gap, initial_style.row_gap, parent_style.row_gap);
    apply_gap_len("column-gap", style.column_gap, initial_style.column_gap, parent_style.column_gap);
    ext.column_gap = style.column_gap;

    /* Grid template tracks & placement */
    auto store_node_axis_lines = [&](const GridParsedLineNames& src,
                                     GravityStyleTree::NodeGridAxisNamedLines& dst) {
        dst.owned_names.clear();
        dst.abi_lines.clear();
        dst.repeat_pattern_len = src.repeat_pattern_len;
        dst.explicit_before_repeat = src.explicit_before_repeat;
        dst.explicit_after_repeat = src.explicit_after_repeat;
        dst.area_lines_begin = 0U;
        if (src.lines.empty()) return;
        dst.owned_names.reserve(src.lines.size());
        dst.abi_lines.reserve(src.lines.size());
        for (const auto& gl : src.lines) {
            dst.owned_names.push_back(gl.name);
            const std::string& stored = dst.owned_names.back();
            dst.abi_lines.push_back(GravityCssGridNamedLine{
                stored.data(), stored.size(), gl.line_index, gl.is_in_repeat, gl.is_after_repeat});
        }
        dst.area_lines_begin = dst.abi_lines.size();
    };
    auto set_placement_side = [&](bool is_col, bool is_end, const ParsedPlacementSide& s) {
        if (out_tree == nullptr || node == GRAVITY_NODE_INVALID) return;
        if (s.ident.empty() && !s.is_span && !s.is_auto) return;
        auto& nx = out_tree->node_grid_extras[node];
        GravityStyleTree::NodeGridPlacementSide& dst =
            is_col ? (is_end ? nx.col_end : nx.col_start)
                   : (is_end ? nx.row_end : nx.row_start);
        dst.num = s.num;
        dst.is_span = s.is_span;
        dst.is_auto = s.is_auto;
        dst.has_explicit_num = s.has_explicit_num;
        dst.ident = s.ident;
    };
    auto serialize_subgrid_decl = [](const std::vector<Token>& toks) -> std::string {
        std::string s = "subgrid";
        size_t i = 0U;
        while (i < toks.size() && (toks[i].kind == TokenKind::Whitespace ||
               (toks[i].kind == TokenKind::Ident && ascii_lower(toks[i].text) == "subgrid"))) {
            ++i;
        }
        bool in_paren = false;
        while (i < toks.size()) {
            const Token& tk = toks[i++];
            if (tk.kind == TokenKind::Whitespace) continue;
            if (tk.kind == TokenKind::LeftSquare) {
                if (!s.empty() && s.back() != ' ') s.push_back(' ');
                s.push_back('[');
                bool first_nm = true;
                while (i < toks.size() && toks[i].kind != TokenKind::RightSquare) {
                    if (toks[i].kind == TokenKind::Ident) {
                        if (!first_nm) s.push_back(' ');
                        s.append(toks[i].text);
                        first_nm = false;
                    }
                    ++i;
                }
                if (i < toks.size() && toks[i].kind == TokenKind::RightSquare) ++i;
                s.push_back(']');
            } else if (tk.kind == TokenKind::Function) {
                s.push_back(' ');
                s.append(ascii_lower(tk.text));
                s.push_back('(');
                in_paren = true;
            } else if (tk.kind == TokenKind::Comma) {
                s.append(", ");
            } else if (tk.kind == TokenKind::RightParen) {
                s.push_back(')');
                in_paren = false;
            } else if (tk.kind == TokenKind::Ident) {
                if (!in_paren || (!s.empty() && s.back() != '(' && s.back() != ' ')) s.push_back(' ');
                s.append(ascii_lower(tk.text));
            } else if (tk.kind == TokenKind::Number) {
                if (!in_paren) s.push_back(' ');
                s.append(tk.text);
            }
        }
        return s;
    };
    auto tokens_contain_repeat_fn = [](const std::vector<Token>& toks) noexcept -> bool {
        for (const Token& tk : toks) {
            if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "repeat") return true;
        }
        return false;
    };
    auto fmt_nogrid_num = [](double v) -> std::string {
        static constexpr double kZeroEps = 1e-6;
        static constexpr double kRoundScale = 100000.0;
        static constexpr size_t kBufCap = 32U;
        if (std::fabs(v) < kZeroEps) return "0";
        char buf[kBufCap]{};
        const double rounded = std::round(v * kRoundScale) / kRoundScale;
        const int n = std::snprintf(buf, sizeof(buf), "%.5f", rounded);
        const size_t max_len = kBufCap - 1U;
        std::string out(buf, (n > 0) ? static_cast<size_t>(std::min<int>(n, static_cast<int>(max_len))) : 0U);
        while (!out.empty() && out.back() == '0') out.pop_back();
        if (!out.empty() && out.back() == '.') out.pop_back();
        return (out == "-0" || out.empty()) ? "0" : out;
    };
    auto serialize_nogrid_track_tokens = [&](const std::vector<Token>& toks,
                                             const GravityCssCalcContext& ctx) -> std::string {
        std::string s;
        auto push_sep = [&]() {
            if (!s.empty() && s.back() != ' ' && s.back() != '(') s.push_back(' ');
        };
        auto emit_len_tok = [&](const std::vector<Token>& slice) -> bool {
            GravityCssLength ln{};
            if (!parse_length_from_tokens(slice, ctx, false, ln)) return false;
            if (ln.unit == GRAVITY_LEN_PX) {
                s.append(fmt_nogrid_num(static_cast<double>(ln.value)));
                s.append("px");
                return true;
            }
            if (ln.unit == GRAVITY_LEN_PERCENT) {
                s.append(fmt_nogrid_num(static_cast<double>(ln.value)));
                s.push_back('%');
                return true;
            }
            return false;
        };
        size_t i = 0U;
        while (i < toks.size()) {
            const Token& tk = toks[i];
            if (tk.kind == TokenKind::Whitespace) { ++i; continue; }
            if (tk.kind == TokenKind::LeftSquare) {
                ++i;
                std::string names;
                while (i < toks.size() && toks[i].kind != TokenKind::RightSquare) {
                    if (toks[i].kind == TokenKind::Ident) {
                        if (!names.empty()) names.push_back(' ');
                        names.append(toks[i].text);
                    }
                    ++i;
                }
                if (i < toks.size() && toks[i].kind == TokenKind::RightSquare) ++i;
                if (!names.empty()) {
                    push_sep();
                    s.push_back('[');
                    s.append(names);
                    s.push_back(']');
                }
                continue;
            }
            if (tk.kind == TokenKind::Comma) {
                s.append(", ");
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::RightParen) {
                s.push_back(')');
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::Function) {
                const std::string fn = ascii_lower(tk.text);
                if (fn == "repeat" || fn == "minmax" || fn == "fit-content") {
                    push_sep();
                    s.append(fn);
                    s.push_back('(');
                    ++i;
                    continue;
                }
                /* Math function (calc/min/max/clamp/etc.): collect balanced slice & resolve. */
                size_t j = i + 1U;
                int depth = 1;
                while (j < toks.size() && depth > 0) {
                    if (toks[j].kind == TokenKind::Function || toks[j].kind == TokenKind::LeftParen) ++depth;
                    else if (toks[j].kind == TokenKind::RightParen) --depth;
                    ++j;
                }
                std::vector<Token> slice(toks.begin() + static_cast<std::ptrdiff_t>(i),
                                         toks.begin() + static_cast<std::ptrdiff_t>(j));
                push_sep();
                if (!emit_len_tok(slice)) {
                    for (const Token& st : slice) s.append(st.text);
                }
                i = j;
                continue;
            }
            if (tk.kind == TokenKind::Dimension) {
                const std::string u = ascii_lower(tk.unit);
                push_sep();
                if (u == "fr") {
                    s.append(fmt_nogrid_num(tk.number_value));
                    s.append("fr");
                } else if (!emit_len_tok({tk})) {
                    s.append(tk.text);
                    s.append(u);
                }
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::Percentage) {
                push_sep();
                s.append(fmt_nogrid_num(tk.number_value));
                s.push_back('%');
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::Number) {
                push_sep();
                s.append(fmt_nogrid_num(tk.number_value));
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::Ident) {
                push_sep();
                s.append(ascii_lower(tk.text));
                ++i;
                continue;
            }
            ++i;
        }
        return s;
    };
    auto copy_node_axis_lines = [](const GravityStyleTree::NodeGridAxisNamedLines& src,
                                    GravityStyleTree::NodeGridAxisNamedLines& dst) {
        dst.owned_names = src.owned_names;
        dst.abi_lines = src.abi_lines;
        dst.repeat_pattern_len = src.repeat_pattern_len;
        dst.explicit_before_repeat = src.explicit_before_repeat;
        dst.explicit_after_repeat = src.explicit_after_repeat;
        dst.area_lines_begin = src.area_lines_begin;
        const size_t n = std::min(dst.owned_names.size(), dst.abi_lines.size());
        for (size_t i = 0U; i < n; ++i) {
            dst.abi_lines[i].name = dst.owned_names[i].data();
            dst.abi_lines[i].name_len = dst.owned_names[i].size();
        }
    };
    auto inherit_axis_lines = [&](bool is_col) {
        if (out_tree == nullptr || node == GRAVITY_NODE_INVALID) return;
        const GravityNodeId pnode = gravity_dom_node_parent(doc, node);
        if (pnode == GRAVITY_NODE_INVALID) return;
        const auto pit = out_tree->node_grid_extras.find(pnode);
        if (pit == out_tree->node_grid_extras.end()) return;
        const GravityStyleTree::NodeGridAxisNamedLines src_ln =
            is_col ? pit->second.col_lines : pit->second.row_lines;
        const std::string src_sg =
            is_col ? pit->second.col_subgrid_spec : pit->second.row_subgrid_spec;
        const std::string src_ng =
            is_col ? pit->second.col_nogrid_spec : pit->second.row_nogrid_spec;
        if (src_ln.abi_lines.empty() && src_ln.repeat_pattern_len == 0U && src_sg.empty() && src_ng.empty()) return;
        auto& nx = out_tree->node_grid_extras[node];
        if (!src_ln.abi_lines.empty() || src_ln.repeat_pattern_len > 0U) {
            copy_node_axis_lines(src_ln, is_col ? nx.col_lines : nx.row_lines);
        }
        if (!src_sg.empty()) {
            if (is_col) nx.col_subgrid_spec = src_sg;
            else nx.row_subgrid_spec = src_sg;
        }
        if (!src_ng.empty()) {
            if (is_col) nx.col_nogrid_spec = src_ng;
            else nx.row_nogrid_spec = src_ng;
        }
    };
    if (auto it = prop_map.find("grid-template-columns"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-template-columns", false, w);
        if (mode == 1 && out_tree != nullptr) {
            size_t pc = 0U;
            const GravityCssGridTrack* pt =
                gravity_css_grid_cols_for_node(out_tree, gravity_dom_node_parent(doc, node), &pc);
            if (pt != nullptr && pc > 0U) {
                style.grid_cols_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_cols_count = static_cast<uint32_t>(pc);
                for (size_t i = 0U; i < pc; ++i) out_tree->grid_tracks.push_back(pt[i]);
            }
            ext.grid_col_auto_repeat = parent_ext.grid_col_auto_repeat;
            ext.grid_is_subgrid_cols = parent_ext.grid_is_subgrid_cols;
            inherit_axis_lines(true);
        } else if (mode == 0 && w != nullptr) {
            std::vector<GravityCssGridTrack> tracks;
            GridParsedLineNames col_ln{};
            parse_grid_track_list_ex(w->tokens, elem_ctx, tracks, ext.grid_col_auto_repeat,
                                     ext.grid_is_subgrid_cols, &ext.grid_cols_masonry, &col_ln);
            if (!tracks.empty() && out_tree != nullptr) {
                style.grid_cols_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_cols_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_tracks.push_back(tr);
            }
            if (ext.grid_is_subgrid_cols && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                out_tree->node_grid_extras[node].col_subgrid_spec = serialize_subgrid_decl(w->tokens);
            } else if (tokens_contain_repeat_fn(w->tokens) && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                out_tree->node_grid_extras[node].col_nogrid_spec =
                    serialize_nogrid_track_tokens(w->tokens, elem_ctx);
            }
            if ((!col_ln.lines.empty() || col_ln.repeat_pattern_len > 0U || col_ln.explicit_after_repeat > 0U) &&
                out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                store_node_axis_lines(col_ln, out_tree->node_grid_extras[node].col_lines);
            }
        }
    }
    if (auto it = prop_map.find("grid-template-rows"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-template-rows", false, w);
        if (mode == 1 && out_tree != nullptr) {
            size_t pc = 0U;
            const GravityCssGridTrack* pt =
                gravity_css_grid_rows_for_node(out_tree, gravity_dom_node_parent(doc, node), &pc);
            if (pt != nullptr && pc > 0U) {
                style.grid_rows_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_rows_count = static_cast<uint32_t>(pc);
                for (size_t i = 0U; i < pc; ++i) out_tree->grid_tracks.push_back(pt[i]);
            }
            ext.grid_row_auto_repeat = parent_ext.grid_row_auto_repeat;
            ext.grid_is_subgrid_rows = parent_ext.grid_is_subgrid_rows;
            inherit_axis_lines(false);
        } else if (mode == 0 && w != nullptr) {
            std::vector<GravityCssGridTrack> tracks;
            GridParsedLineNames row_ln{};
            parse_grid_track_list_ex(w->tokens, elem_ctx, tracks, ext.grid_row_auto_repeat,
                                     ext.grid_is_subgrid_rows, &ext.grid_rows_masonry, &row_ln);
            if (!tracks.empty() && out_tree != nullptr) {
                style.grid_rows_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_rows_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_tracks.push_back(tr);
            }
            if (ext.grid_is_subgrid_rows && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                out_tree->node_grid_extras[node].row_subgrid_spec = serialize_subgrid_decl(w->tokens);
            } else if (tokens_contain_repeat_fn(w->tokens) && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                out_tree->node_grid_extras[node].row_nogrid_spec =
                    serialize_nogrid_track_tokens(w->tokens, elem_ctx);
            }
            if ((!row_ln.lines.empty() || row_ln.repeat_pattern_len > 0U || row_ln.explicit_after_repeat > 0U) &&
                out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                store_node_axis_lines(row_ln, out_tree->node_grid_extras[node].row_lines);
            }
        }
    }
    auto inherit_parent_placement_side = [&](bool is_col, bool is_end, int32_t parent_legacy,
                                             bool parent_legacy_span) -> ParsedPlacementSide {
        ParsedPlacementSide out{};
        const GravityNodeId pnode =
            (doc != nullptr && node != GRAVITY_NODE_INVALID) ? gravity_dom_node_parent(doc, node)
                                                             : GRAVITY_NODE_INVALID;
        if (out_tree != nullptr && pnode != GRAVITY_NODE_INVALID) {
            const auto pit = out_tree->node_grid_extras.find(pnode);
            if (pit != out_tree->node_grid_extras.end()) {
                const auto& src = is_col ? (is_end ? pit->second.col_end : pit->second.col_start)
                                         : (is_end ? pit->second.row_end : pit->second.row_start);
                if (!src.ident.empty() || src.is_span || src.is_auto || src.num != 0) {
                    out.num = src.num;
                    out.is_span = src.is_span;
                    out.is_auto = src.is_auto;
                    out.has_explicit_num = src.has_explicit_num;
                    out.ident = src.ident;
                    return out;
                }
            }
        }
        if (parent_legacy == 0) {
            out.is_auto = true;
        } else if (parent_legacy_span) {
            out.is_span = true;
            out.num = std::max(1, -parent_legacy);
        } else {
            out.num = parent_legacy;
            out.has_explicit_num = true;
        }
        return out;
    };
    auto apply_single_grid_side = [&](const char* prop,
                                      bool is_col,
                                      bool is_end,
                                      int32_t& dst_num,
                                      bool* dst_is_span,
                                      int32_t parent_num,
                                      bool parent_is_span) {
        auto it = prop_map.find(prop);
        if (it == prop_map.end()) return;
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword(prop, false, w);
        if (mode == 1) {
            dst_num = parent_num;
            if (dst_is_span != nullptr) *dst_is_span = parent_is_span;
            set_placement_side(is_col, is_end,
                               inherit_parent_placement_side(is_col, is_end, parent_num, parent_is_span));
        } else if (mode == 2) {
            dst_num = 0;
            if (dst_is_span != nullptr) *dst_is_span = false;
            ParsedPlacementSide auto_sp{};
            auto_sp.is_auto = true;
            set_placement_side(is_col, is_end, auto_sp);
        } else if (w != nullptr) {
            if (is_keyword_token(w->tokens, "auto")) {
                dst_num = 0;
                if (dst_is_span != nullptr) *dst_is_span = false;
                ParsedPlacementSide auto_sp{};
                auto_sp.is_auto = true;
                set_placement_side(is_col, is_end, auto_sp);
            } else {
                ParsedPlacementSide sp{};
                parse_grid_line_side_tokens(w->tokens, 0U, w->tokens.size(), sp, &elem_ctx);
                if (sp.ident.empty()) {
                    if (is_end && sp.is_span) {
                        dst_num = -std::max(1, sp.num);
                        if (dst_is_span != nullptr) *dst_is_span = true;
                    } else if (!sp.is_auto && !sp.is_span) {
                        dst_num = sp.num;
                        if (dst_is_span != nullptr) *dst_is_span = false;
                    } else {
                        dst_num = 0;
                        if (dst_is_span != nullptr) *dst_is_span = false;
                    }
                } else {
                    dst_num = 0;
                    if (dst_is_span != nullptr) *dst_is_span = false;
                }
                set_placement_side(is_col, is_end, sp);
            }
        }
    };
    auto apply_grid_pair_prop = [&](const char* prop,
                                    bool is_col,
                                    int32_t& dst_s,
                                    int32_t& dst_e,
                                    bool& dst_e_span,
                                    int32_t parent_s,
                                    int32_t parent_e,
                                    bool parent_e_span) {
        auto it = prop_map.find(prop);
        if (it == prop_map.end()) return;
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword(prop, false, w);
        if (mode == 1) {
            dst_s = parent_s;
            dst_e = parent_e;
            dst_e_span = parent_e_span;
            set_placement_side(is_col, false, inherit_parent_placement_side(is_col, false, parent_s, false));
            set_placement_side(is_col, true, inherit_parent_placement_side(is_col, true, parent_e, parent_e_span));
        } else if (mode == 2) {
            dst_s = 0;
            dst_e = 0;
            dst_e_span = false;
            ParsedPlacementSide auto_sp{};
            auto_sp.is_auto = true;
            set_placement_side(is_col, false, auto_sp);
            set_placement_side(is_col, true, auto_sp);
        } else if (w != nullptr) {
            ParsedPlacementSide s_sp{};
            ParsedPlacementSide e_sp{};
            parse_grid_line_pair_ex(w->tokens, dst_s, dst_e, dst_e_span, &s_sp, &e_sp, &elem_ctx);
            set_placement_side(is_col, false, s_sp);
            set_placement_side(is_col, true, e_sp);
        }
    };
    apply_grid_pair_prop("grid-column", true, style.grid_col_start, style.grid_col_end,
                         ext.grid_col_end_is_span, parent_style.grid_col_start, parent_style.grid_col_end,
                         parent_ext.grid_col_end_is_span);
    apply_single_grid_side("grid-column-start", true, false, style.grid_col_start, nullptr,
                           parent_style.grid_col_start, false);
    apply_single_grid_side("grid-column-end", true, true, style.grid_col_end, &ext.grid_col_end_is_span,
                           parent_style.grid_col_end, parent_ext.grid_col_end_is_span);
    apply_grid_pair_prop("grid-row", false, style.grid_row_start, style.grid_row_end,
                         ext.grid_row_end_is_span, parent_style.grid_row_start, parent_style.grid_row_end,
                         parent_ext.grid_row_end_is_span);
    apply_single_grid_side("grid-row-start", false, false, style.grid_row_start, nullptr,
                           parent_style.grid_row_start, false);
    apply_single_grid_side("grid-row-end", false, true, style.grid_row_end, &ext.grid_row_end_is_span,
                           parent_style.grid_row_end, parent_ext.grid_row_end_is_span);
    if (auto it = prop_map.find("grid-auto-flow"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-auto-flow", false, w);
        if (mode == 1) {
            style.grid_auto_flow_dense = parent_style.grid_auto_flow_dense;
            ext.grid_auto_flow_column = parent_ext.grid_auto_flow_column;
        } else if (mode == 2) {
            style.grid_auto_flow_dense = initial_style.grid_auto_flow_dense;
            ext.grid_auto_flow_column = initial_ext.grid_auto_flow_column;
        } else {
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tk.text);
                    if (lw == "dense") style.grid_auto_flow_dense = true;
                    else if (lw == "column") ext.grid_auto_flow_column = true;
                }
            }
        }
    }

    if (auto it = prop_map.find("object-position"); it != prop_map.end() && out_tree != nullptr) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("object-position", false, w);
        if (mode == 2) {
            out_tree->node_object_position_canon.erase(node);
        } else if (mode == 1) {
            if (doc != nullptr) {
                const GravityNodeId pnode = gravity_dom_node_parent(doc, node);
                if (const auto pit = out_tree->node_object_position_canon.find(pnode);
                    pit != out_tree->node_object_position_canon.end()) {
                    out_tree->node_object_position_canon[node] = pit->second;
                } else {
                    out_tree->node_object_position_canon.erase(node);
                }
            }
        } else if (w != nullptr) {
            gravity::css_internal::CssPositionValue pos{};
            std::string canon;
            if (gravity::css_internal::parse_css_position_tokens(w->tokens, pos, &canon)) {
                out_tree->node_object_position_canon[node] = std::move(canon);
            }
        }
    }
    if (auto it = prop_map.find("grid-lanes-pack"); it != prop_map.end() && out_tree != nullptr) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-lanes-pack", false, w);
        if (mode == 0 && w != nullptr) {
            std::string pack_kw;
            size_t ident_cnt = 0U;
            bool ok = true;
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) continue;
                if (tk.kind != TokenKind::Ident) { ok = false; break; }
                pack_kw = ascii_lower(tk.text);
                ++ident_cnt;
            }
            if (ok && ident_cnt == 1U && (pack_kw == "normal" || pack_kw == "dense")) {
                auto& gx = out_tree->node_grid_extras[node];
                gx.grid_lanes_pack = (pack_kw == "dense")
                                         ? GravityStyleTree::NodeGridExtras::kGridLanesPackDense
                                         : GravityStyleTree::NodeGridExtras::kGridLanesPackNormal;
                if (pack_kw == "dense") style.grid_auto_flow_dense = true;
            }
        }
    }
    if (auto it = prop_map.find("grid-lanes-direction"); it != prop_map.end() && out_tree != nullptr) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-lanes-direction", false, w);
        if (mode == 0 && w != nullptr) {
            uint8_t axis = GravityStyleTree::NodeGridExtras::kGridLanesDirNormal;
            uint8_t flags = 0U;
            bool ok = true;
            bool saw_any = false;
            bool saw_normal = false;
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) continue;
                if (tk.kind != TokenKind::Ident) { ok = false; break; }
                const std::string lw = ascii_lower(tk.text);
                saw_any = true;
                if (lw == "normal") {
                    if (saw_normal || axis != 0U || flags != 0U) { ok = false; break; }
                    saw_normal = true;
                } else if (lw == "row") {
                    if (saw_normal || axis != 0U) { ok = false; break; }
                    axis = GravityStyleTree::NodeGridExtras::kGridLanesDirRow;
                } else if (lw == "column") {
                    if (saw_normal || axis != 0U) { ok = false; break; }
                    axis = GravityStyleTree::NodeGridExtras::kGridLanesDirColumn;
                } else if (lw == "fill-reverse") {
                    if (saw_normal || (flags & GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse) != 0U) { ok = false; break; }
                    flags |= GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse;
                } else if (lw == "track-reverse") {
                    if (saw_normal || (flags & GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse) != 0U) { ok = false; break; }
                    flags |= GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse;
                } else {
                    ok = false;
                    break;
                }
            }
            if (ok && saw_any && (saw_normal || axis != 0U)) {
                auto& gx = out_tree->node_grid_extras[node];
                gx.grid_lanes_dir = saw_normal ? GravityStyleTree::NodeGridExtras::kGridLanesDirNormal
                                               : static_cast<uint8_t>(axis | flags);
            }
        }
    }
    if (auto it = prop_map.find("grid-lanes"); it != prop_map.end() && out_tree != nullptr) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-lanes", false, w);
        if (mode == 0 && w != nullptr) {
            uint8_t gl_axis = GravityStyleTree::NodeGridExtras::kGridLanesDirNormal;
            uint8_t gl_flags = 0U;
            bool gl_saw_dir = false;
            bool gl_saw_normal = false;
            std::string gl_area_str;
            std::vector<Token> track_toks;
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) {
                    if (!track_toks.empty() && track_toks.back().kind != TokenKind::Whitespace) {
                        track_toks.push_back(tk);
                    }
                    continue;
                }
                if (tk.kind == TokenKind::String && gl_area_str.empty()) {
                    gl_area_str = tk.text;
                    continue;
                }
                if (tk.kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tk.text);
                    if (lw == "normal" && !gl_saw_dir) {
                        gl_saw_dir = true;
                        gl_saw_normal = true;
                        continue;
                    }
                    if (lw == "row" && !gl_saw_normal && gl_axis == 0U) {
                        gl_saw_dir = true;
                        gl_axis = GravityStyleTree::NodeGridExtras::kGridLanesDirRow;
                        continue;
                    }
                    if (lw == "column" && !gl_saw_normal && gl_axis == 0U) {
                        gl_saw_dir = true;
                        gl_axis = GravityStyleTree::NodeGridExtras::kGridLanesDirColumn;
                        continue;
                    }
                    if (lw == "fill-reverse" && !gl_saw_normal) {
                        gl_saw_dir = true;
                        gl_flags |= GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse;
                        continue;
                    }
                    if (lw == "track-reverse" && !gl_saw_normal) {
                        gl_saw_dir = true;
                        gl_flags |= GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse;
                        continue;
                    }
                }
                track_toks.push_back(tk);
            }
            while (!track_toks.empty() && track_toks.back().kind == TokenKind::Whitespace) {
                track_toks.pop_back();
            }
            const uint8_t eff_axis =
                gl_saw_normal ? GravityStyleTree::NodeGridExtras::kGridLanesDirNormal
                              : (gl_axis != 0U ? gl_axis : GravityStyleTree::NodeGridExtras::kGridLanesDirColumn);
            const uint8_t eff_dir =
                gl_saw_normal ? GravityStyleTree::NodeGridExtras::kGridLanesDirNormal
                              : static_cast<uint8_t>(eff_axis | gl_flags);
            auto& gx = out_tree->node_grid_extras[node];
            gx.grid_lanes_dir = eff_dir;
            gx.has_grid_lanes_shorthand = true;
            gx.grid_lanes_areas_raw = gl_area_str;
            gx.grid_lanes_tracks_raw.clear();
            for (const auto& tk : track_toks) {
                if (tk.kind == TokenKind::Whitespace) {
                    gx.grid_lanes_tracks_raw.push_back(' ');
                } else {
                    gx.grid_lanes_tracks_raw.append(tk.text);
                }
            }
        }
    }
    if (auto it = prop_map.find("grid-auto-columns"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-auto-columns", false, w);
        if (mode == 1 && out_tree != nullptr) {
            size_t pc = 0U;
            const GravityCssGridTrack* pt =
                gravity_css_grid_auto_cols_for_node(out_tree, gravity_dom_node_parent(doc, node), &pc);
            if (pt != nullptr && pc > 0U) {
                ext.grid_auto_cols_offset = static_cast<uint32_t>(out_tree->grid_auto_tracks.size());
                ext.grid_auto_cols_count = static_cast<uint32_t>(pc);
                for (size_t i = 0U; i < pc; ++i) out_tree->grid_auto_tracks.push_back(pt[i]);
            }
        } else if (mode == 0 && w != nullptr) {
            std::vector<GravityCssGridTrack> tracks;
            parse_grid_track_list(w->tokens, elem_ctx, tracks);
            if (!tracks.empty() && out_tree != nullptr) {
                ext.grid_auto_cols_offset = static_cast<uint32_t>(out_tree->grid_auto_tracks.size());
                ext.grid_auto_cols_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_auto_tracks.push_back(tr);
            }
        }
    }
    if (auto it = prop_map.find("grid-auto-rows"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-auto-rows", false, w);
        if (mode == 1 && out_tree != nullptr) {
            size_t pc = 0U;
            const GravityCssGridTrack* pt =
                gravity_css_grid_auto_rows_for_node(out_tree, gravity_dom_node_parent(doc, node), &pc);
            if (pt != nullptr && pc > 0U) {
                ext.grid_auto_rows_offset = static_cast<uint32_t>(out_tree->grid_auto_tracks.size());
                ext.grid_auto_rows_count = static_cast<uint32_t>(pc);
                for (size_t i = 0U; i < pc; ++i) out_tree->grid_auto_tracks.push_back(pt[i]);
            }
        } else if (mode == 0 && w != nullptr) {
            std::vector<GravityCssGridTrack> tracks;
            parse_grid_track_list(w->tokens, elem_ctx, tracks);
            if (!tracks.empty() && out_tree != nullptr) {
                ext.grid_auto_rows_offset = static_cast<uint32_t>(out_tree->grid_auto_tracks.size());
                ext.grid_auto_rows_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_auto_tracks.push_back(tr);
            }
        }
    }
    if (out_own_grid_areas != nullptr) {
        if (auto it = prop_map.find("grid-template-areas"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            const int mode = eval_keyword("grid-template-areas", false, w);
            if (mode == 1) {
                *out_own_grid_areas = parent_grid_areas;
                const GravityNodeId pnode =
                    (doc != nullptr && node != GRAVITY_NODE_INVALID)
                        ? gravity_dom_node_parent(doc, node)
                        : GRAVITY_NODE_INVALID;
                if (out_tree != nullptr && node != GRAVITY_NODE_INVALID &&
                    pnode != GRAVITY_NODE_INVALID) {
                    const auto pit = out_tree->node_grid_extras.find(pnode);
                    if (pit != out_tree->node_grid_extras.end() &&
                        !pit->second.area_css_str.empty()) {
                        const std::string p_area = pit->second.area_css_str;
                        const size_t p_cols = pit->second.area_cols;
                        const size_t p_rows = pit->second.area_rows;
                        auto& nx = out_tree->node_grid_extras[node];
                        nx.area_css_str = p_area;
                        nx.area_cols = p_cols;
                        nx.area_rows = p_rows;
                    }
                }
            } else if (mode == 0 && w != nullptr) {
                size_t area_cols = 0U;
                size_t area_rows = 0U;
                std::string area_css;
                parse_grid_template_areas(w->tokens, *out_own_grid_areas, &area_cols, &area_rows,
                                          &area_css);
                if (out_tree != nullptr && node != GRAVITY_NODE_INVALID &&
                    (!out_own_grid_areas->empty() || (area_cols > 0U && area_rows > 0U))) {
                    auto append_area_line = [&](GravityStyleTree::NodeGridAxisNamedLines& dst,
                                                const std::string& nm,
                                                int32_t line0) {
                        dst.owned_names.push_back(nm);
                        GravityCssGridNamedLine nl{};
                        nl.line_index = line0;
                        dst.abi_lines.push_back(nl);
                        for (size_t i = 0U; i < dst.abi_lines.size(); ++i) {
                            dst.abi_lines[i].name = dst.owned_names[i].data();
                            dst.abi_lines[i].name_len = dst.owned_names[i].size();
                        }
                    };
                    auto& nx = out_tree->node_grid_extras[node];
                    nx.area_cols = area_cols;
                    nx.area_rows = area_rows;
                    nx.area_css_str = std::move(area_css);
                    for (const auto& [aname, arect] : *out_own_grid_areas) {
                        if (arect.col_start > 0) append_area_line(nx.col_lines, aname + "-start", arect.col_start - 1);
                        if (arect.col_end > 0) append_area_line(nx.col_lines, aname + "-end", arect.col_end - 1);
                        if (arect.row_start > 0) append_area_line(nx.row_lines, aname + "-start", arect.row_start - 1);
                        if (arect.row_end > 0) append_area_line(nx.row_lines, aname + "-end", arect.row_end - 1);
                    }
                }
            }
        }
    }
    if (auto it = prop_map.find("grid-area"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-area", false, w);
        if (mode == 1) {
            style.grid_row_start = parent_style.grid_row_start;
            style.grid_col_start = parent_style.grid_col_start;
            style.grid_row_end = parent_style.grid_row_end;
            style.grid_col_end = parent_style.grid_col_end;
            ext.grid_row_end_is_span = parent_ext.grid_row_end_is_span;
            ext.grid_col_end_is_span = parent_ext.grid_col_end_is_span;
            set_placement_side(false, false, inherit_parent_placement_side(false, false, parent_style.grid_row_start, false));
            set_placement_side(true, false, inherit_parent_placement_side(true, false, parent_style.grid_col_start, false));
            set_placement_side(false, true, inherit_parent_placement_side(false, true, parent_style.grid_row_end, parent_ext.grid_row_end_is_span));
            set_placement_side(true, true, inherit_parent_placement_side(true, true, parent_style.grid_col_end, parent_ext.grid_col_end_is_span));
        } else if (mode == 2) {
            style.grid_row_start = 0; style.grid_col_start = 0;
            style.grid_row_end = 0; style.grid_col_end = 0;
            ext.grid_row_end_is_span = false; ext.grid_col_end_is_span = false;
            ParsedPlacementSide auto_sp{}; auto_sp.is_auto = true;
            set_placement_side(false, false, auto_sp); set_placement_side(true, false, auto_sp);
            set_placement_side(false, true, auto_sp); set_placement_side(true, true, auto_sp);
        } else if (w != nullptr) {
            if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident) {
                auto git = parent_grid_areas.find(w->tokens[0].text);
                if (git != parent_grid_areas.end()) {
                    style.grid_row_start = git->second.row_start;
                    style.grid_row_end = git->second.row_end;
                    style.grid_col_start = git->second.col_start;
                    style.grid_col_end = git->second.col_end;
                } else if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                    ParsedPlacementSide s1{}, e1{}, s2{}, e2{};
                    s1.num = 1; s1.ident = w->tokens[0].text;
                    e1.num = 1; e1.ident = w->tokens[0].text;
                    s2 = s1; e2 = e1;
                    set_placement_side(true, false, s1);
                    set_placement_side(true, true, e1);
                    set_placement_side(false, false, s2);
                    set_placement_side(false, true, e2);
                }
            }
        }
    }

    /* CSS Grid Level 2 §2.1: A grid item that establishes an independent formatting context
     * (contain: layout/paint, container-type: size/inline-size, or out-of-flow absolute/fixed)
     * cannot be a subgrid; `subgrid` behaves as `none`. */
    const bool self_is_grid =
        (style.display == GRAVITY_DISPLAY_GRID || style.display == GRAVITY_DISPLAY_INLINE_GRID);
    const bool parent_is_grid =
        (parent_style.display == GRAVITY_DISPLAY_GRID || parent_style.display == GRAVITY_DISPLAY_INLINE_GRID);
    if (ext.is_grid_lanes) {
        uint8_t gl_dir_axis = GravityStyleTree::NodeGridExtras::kGridLanesDirNormal;
        if (out_tree != nullptr) {
            const auto gl_it = out_tree->node_grid_extras.find(node);
            if (gl_it != out_tree->node_grid_extras.end()) {
                gl_dir_axis = static_cast<uint8_t>(
                    gl_it->second.grid_lanes_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirAxisMask);
            }
        }
        if (gl_dir_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirRow) {
            ext.grid_cols_masonry = true;
            ext.grid_rows_masonry = false;
        } else if (gl_dir_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirColumn) {
            ext.grid_rows_masonry = true;
            ext.grid_cols_masonry = false;
        } else if (!ext.grid_rows_masonry && !ext.grid_cols_masonry) {
            const bool has_cols = (style.grid_cols_count > 0U || ext.grid_col_auto_repeat.mode != 0U ||
                                   ext.grid_is_subgrid_cols);
            const bool has_rows = (style.grid_rows_count > 0U || ext.grid_row_auto_repeat.mode != 0U ||
                                   ext.grid_is_subgrid_rows);
            if (has_cols && !has_rows) {
                ext.grid_rows_masonry = true;
            } else if (has_rows && !has_cols) {
                ext.grid_cols_masonry = true;
            } else {
                ext.grid_rows_masonry = true;
            }
        }
    }
    if ((ext.grid_is_subgrid_cols || ext.grid_is_subgrid_rows) &&
        ((self_is_grid && !parent_is_grid) ||
         style.position == GRAVITY_POSITION_ABSOLUTE || style.position == GRAVITY_POSITION_FIXED ||
         (ext.contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U ||
         ext.container_type == GRAVITY_CONTAINER_SIZE ||
         ext.container_type == GRAVITY_CONTAINER_INLINE_SIZE)) {
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            auto git = out_tree->node_grid_extras.find(node);
            if (git != out_tree->node_grid_extras.end()) {
                if (ext.grid_is_subgrid_cols) git->second.col_lines = {};
                if (ext.grid_is_subgrid_rows) git->second.row_lines = {};
            }
        }
        ext.grid_is_subgrid_cols = false;
        ext.grid_is_subgrid_rows = false;
    }
    /* CSS Grid Lanes L3 §2.2: A grid child of a grid-lanes container can subgrid
     * only along the grid (lanes) axis; on the standalone axis `subgrid` behaves as `none`. */
    if (parent_ext.is_grid_lanes && self_is_grid) {
        const bool self_vert = (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
        const bool parent_vert = (parent_ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
        const bool axis_swapped = (self_vert != parent_vert);
        const bool gl_lanes_cols = axis_swapped ? parent_ext.grid_cols_masonry : parent_ext.grid_rows_masonry;
        const bool gl_lanes_rows = axis_swapped ? parent_ext.grid_rows_masonry : parent_ext.grid_cols_masonry;
        if (ext.grid_is_subgrid_cols && !gl_lanes_cols) {
            ext.grid_is_subgrid_cols = false;
            style.grid_cols_count = 0U;
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                auto& gx = out_tree->node_grid_extras[node];
                gx.col_lines = {};
                gx.col_subgrid_spec.clear();
                gx.force_col_none = true;
            }
        }
        if (ext.grid_is_subgrid_rows && !gl_lanes_rows) {
            ext.grid_is_subgrid_rows = false;
            style.grid_rows_count = 0U;
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                auto& gx = out_tree->node_grid_extras[node];
                gx.row_lines = {};
                gx.row_subgrid_spec.clear();
                gx.force_row_none = true;
            }
        }
        if (ext.grid_is_subgrid_cols && gl_lanes_cols &&
            out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            out_tree->node_grid_extras[node].expand_bare_subgrid_col = true;
        }
        if (ext.grid_is_subgrid_rows && gl_lanes_rows &&
            out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            out_tree->node_grid_extras[node].expand_bare_subgrid_row = true;
        }
    }

    if (auto it = prop_map.find("scroll-snap-type"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::vector<std::string> kws;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) kws.push_back(ascii_lower(tk.text));
            }
            if (!kws.empty() && kws[0] != "none") {
                const bool vert = (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
                uint8_t ax = static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_AXIS_NONE);
                if (kws[0] == "x") ax = static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_AXIS_X);
                else if (kws[0] == "y") ax = static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_AXIS_Y);
                else if (kws[0] == "inline") {
                    ax = static_cast<uint8_t>(vert ? GRAVITY_SCROLL_SNAP_AXIS_Y
                                                   : GRAVITY_SCROLL_SNAP_AXIS_X);
                } else if (kws[0] == "block") {
                    ax = static_cast<uint8_t>(vert ? GRAVITY_SCROLL_SNAP_AXIS_X
                                                   : GRAVITY_SCROLL_SNAP_AXIS_Y);
                } else if (kws[0] == "both") {
                    ax = static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_AXIS_X |
                                              GRAVITY_SCROLL_SNAP_AXIS_Y);
                }
                ext.scroll_snap_axis = ax;
                ext.scroll_snap_strictness = static_cast<uint8_t>(
                    (kws.size() >= 2U && kws[1] == "mandatory")
                        ? GRAVITY_SCROLL_SNAP_STRICT_MANDATORY
                        : GRAVITY_SCROLL_SNAP_STRICT_PROXIMITY);
            }
        }
    }
    if (auto it = prop_map.find("scroll-snap-align"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            auto parse_align = [](const std::string& s) -> uint8_t {
                if (s == "start") return static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_START);
                if (s == "center") return static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_CENTER);
                if (s == "end") return static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_END);
                return static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_NONE);
            };
            std::vector<std::string> kws;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) kws.push_back(ascii_lower(tk.text));
            }
            if (!kws.empty()) {
                const uint8_t b_al = parse_align(kws[0]);
                const uint8_t i_al = (kws.size() >= 2U) ? parse_align(kws[1]) : b_al;
                const bool vert = (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
                ext.scroll_snap_align_y = vert ? i_al : b_al;
                ext.scroll_snap_align_x = vert ? b_al : i_al;
            }
        }
    }
}

void apply_box_layout_position_area(CascadeApplyContext& ctx) {
    PropMap& prop_map = ctx.prop_map;
    const GravityStyleTree::ExtraCssValues& parent_extra_vals = ctx.parent_extra_vals;
    GravityStyleTree::ExtraCssValues& extra_vals = ctx.extra_vals;

    if (auto it_pa = prop_map.find("position-area"); it_pa != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it_pa->second);
        const int mode = eval_keyword("position-area", false, w);
        if (mode == 1) {
            auto pit = parent_extra_vals.extra_ser_props.find("position-area");
            if (pit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["position-area"] = pit->second;
            }
        } else if (mode == 2) {
            extra_vals.extra_ser_props["position-area"] = "none";
        } else if (w != nullptr) {
            const auto pa_parts = split_tokens_by_space(w->tokens);
            auto short_block_inline = [](const std::string& kw) -> std::string {
                auto strip = [&](std::string_view pfx) -> std::string {
                    const size_t pos = kw.find(pfx);
                    if (pos == std::string::npos) return {};
                    return kw.substr(0U, pos) + kw.substr(pos + pfx.size());
                };
                if (std::string s = strip("block-"); !s.empty()) return s;
                if (std::string s = strip("inline-"); !s.empty()) return s;
                return kw;
            };
            auto ambig_to_axis = [](const std::string& kw, const char* axis) -> std::string {
                const bool is_span = (kw.rfind("span-", 0U) == 0U);
                const std::string rest = is_span ? kw.substr(5U) : kw;
                const bool is_self = (rest.rfind("self-", 0U) == 0U);
                const std::string tail = is_self ? rest.substr(5U) : rest;
                return std::string(is_span ? "span-" : "") + (is_self ? "self-" : "") + axis + "-" + tail;
            };
            auto pa_grp = [](std::string_view kw) -> int {
                if (kw == "none") return 0;
                if (kw == "span-all") return 1;
                if (kw == "center") return 2;
                if (kw == "left" || kw == "right" || kw == "span-left" || kw == "span-right" ||
                    kw == "x-start" || kw == "x-end" || kw == "span-x-start" || kw == "span-x-end" ||
                    kw == "self-x-start" || kw == "self-x-end" || kw == "span-self-x-start" || kw == "span-self-x-end") return 3;
                if (kw == "top" || kw == "bottom" || kw == "span-top" || kw == "span-bottom" ||
                    kw == "y-start" || kw == "y-end" || kw == "span-y-start" || kw == "span-y-end" ||
                    kw == "self-y-start" || kw == "self-y-end" || kw == "span-self-y-start" || kw == "span-self-y-end") return 4;
                if (kw.find("self-block-") != std::string_view::npos) return 7;
                if (kw.find("self-inline-") != std::string_view::npos) return 8;
                if (kw.find("block-") != std::string_view::npos) return 5;
                if (kw.find("inline-") != std::string_view::npos) return 6;
                if (kw.find("self-start") != std::string_view::npos || kw.find("self-end") != std::string_view::npos) return 10;
                if (kw == "start" || kw == "end" || kw == "span-start" || kw == "span-end") return 9;
                return -1;
            };
            if (pa_parts.size() == 1U && pa_parts[0].size() == 1U && pa_parts[0][0].kind == TokenKind::Ident) {
                const std::string k0 = ascii_lower(pa_parts[0][0].text);
                if (pa_grp(k0) >= 0) extra_vals.extra_ser_props["position-area"] = k0;
            } else if (pa_parts.size() == 2U && pa_parts[0].size() == 1U && pa_parts[1].size() == 1U &&
                       pa_parts[0][0].kind == TokenKind::Ident && pa_parts[1][0].kind == TokenKind::Ident) {
                const std::string k0 = ascii_lower(pa_parts[0][0].text);
                const std::string k1 = ascii_lower(pa_parts[1][0].text);
                const int g0 = pa_grp(k0), g1 = pa_grp(k1);
                if (g0 > 0 && g1 > 0) {
                    std::string out_pa;
                    if (g0 == 1 && g1 == 1) out_pa = "span-all";
                    else if (g0 == 2 && g1 == 2) out_pa = "center";
                    else if ((g0 == 1 && g1 == 2) || (g0 == 2 && g1 == 1)) out_pa = k0 + " " + k1;
                    else if (g0 == 1 && (g1 == 3 || g1 == 4 || g1 == 5 || g1 == 6 || g1 == 7 || g1 == 8)) out_pa = k1;
                    else if (g1 == 1 && (g0 == 3 || g0 == 4 || g0 == 5 || g0 == 6 || g0 == 7 || g0 == 8)) out_pa = k0;
                    else if (g0 == 1 && (g1 == 9 || g1 == 10)) out_pa = ambig_to_axis(k1, "inline");
                    else if (g1 == 1 && (g0 == 9 || g0 == 10)) out_pa = ambig_to_axis(k0, "block");
                    else if (g0 == 3 && g1 == 4) out_pa = k0 + " " + k1;
                    else if (g0 == 4 && g1 == 3) out_pa = k1 + " " + k0;
                    else if ((g0 == 5 && g1 == 6) || (g0 == 7 && g1 == 8)) {
                        const std::string s0 = short_block_inline(k0), s1 = short_block_inline(k1);
                        out_pa = (s0 == s1) ? s0 : (s0 + " " + s1);
                    } else if ((g0 == 6 && g1 == 5) || (g0 == 8 && g1 == 7)) {
                        const std::string s0 = short_block_inline(k1), s1 = short_block_inline(k0);
                        out_pa = (s0 == s1) ? s0 : (s0 + " " + s1);
                    } else if ((g0 == 9 && g1 == 9) || (g0 == 10 && g1 == 10)) {
                        out_pa = (k0 == k1) ? k0 : (k0 + " " + k1);
                    } else if (g0 == 3 && g1 == 2) out_pa = k0 + " center";
                    else if (g0 == 2 && g1 == 3) out_pa = k1 + " center";
                    else if (g0 == 2 && g1 == 4) out_pa = "center " + k1;
                    else if (g0 == 4 && g1 == 2) out_pa = "center " + k0;
                    else if ((g0 == 5 || g0 == 7) && g1 == 2) out_pa = short_block_inline(k0) + " center";
                    else if (g0 == 2 && (g1 == 5 || g1 == 7)) out_pa = short_block_inline(k1) + " center";
                    else if ((g0 == 6 || g0 == 8) && g1 == 2) out_pa = "center " + short_block_inline(k0);
                    else if (g0 == 2 && (g1 == 6 || g1 == 8)) out_pa = "center " + short_block_inline(k1);
                    else if ((g0 == 9 || g0 == 10) && g1 == 2) out_pa = k0 + " center";
                    else if (g0 == 2 && (g1 == 9 || g1 == 10)) out_pa = "center " + k1;
                    if (!out_pa.empty()) extra_vals.extra_ser_props["position-area"] = std::move(out_pa);
                }
            }
        }
    }
    if (auto it_pv = prop_map.find("position-visibility"); it_pv != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it_pv->second);
        const int mode = eval_keyword("position-visibility", false, w);
        if (mode == 1) {
            auto pit = parent_extra_vals.extra_ser_props.find("position-visibility");
            if (pit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["position-visibility"] = pit->second;
            }
        } else if (mode == 2) {
            extra_vals.extra_ser_props.erase("position-visibility");
        } else if (w != nullptr) {
            if (is_keyword_token(w->tokens, "always")) {
                extra_vals.extra_ser_props["position-visibility"] = "always";
            } else {
                const auto pv_parts = split_tokens_by_space(w->tokens);
                constexpr size_t kMaxPosVisFlags = 3U;
                bool has_val = false;
                bool has_vis = false;
                bool has_noov = false;
                bool ok = !pv_parts.empty() && pv_parts.size() <= kMaxPosVisFlags;
                for (const auto& pt : pv_parts) {
                    if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) { ok = false; break; }
                    const std::string lw = ascii_lower(pt[0].text);
                    if ((lw == "anchors-valid" || lw == "anchor-valid") && !has_val) has_val = true;
                    else if ((lw == "anchors-visible" || lw == "anchor-visible") && !has_vis) has_vis = true;
                    else if (lw == "no-overflow" && !has_noov) has_noov = true;
                    else { ok = false; break; }
                }
                if (ok) {
                    std::string ser_pv;
                    auto add_pv = [&](std::string_view sv) {
                        if (!ser_pv.empty()) ser_pv.push_back(' ');
                        ser_pv.append(sv);
                    };
                    if (has_val) add_pv("anchors-valid");
                    if (has_vis) add_pv("anchors-visible");
                    if (has_noov) add_pv("no-overflow");
                    extra_vals.extra_ser_props["position-visibility"] = std::move(ser_pv);
                }
            }
        }
    }

    /* Persist cascade-winning element counter declarations and ::before/::after special
     * declarations into out_tree->deferred_calcs while ctx.sheets is live so post-cascade
     * layout never dereferences transient stylesheet pointers freed by resolve_document_styles. */
    if (ctx.out_tree != nullptr && ctx.node != GRAVITY_NODE_INVALID) {
        static constexpr std::string_view kElemCounterProps[] = {
            "counter-reset", "counter-set", "counter-increment"};
        for (const std::string_view cp : kElemCounterProps) {
            if (const auto cit = prop_map.find(std::string(cp)); cit != prop_map.end()) {
                if (const CandidateDecl* w = select_winning_candidate(cit->second); w != nullptr) {
                    std::vector<Token> trimmed = trim_ws_token_edges(w->tokens);
                    if (!trimmed.empty()) {
                        DeferredCalcEntry dce{};
                        dce.tokens = std::move(trimmed);
                        std::string dkey(kDeferredElemDeclPrefix);
                        dkey.append(cp);
                        ctx.out_tree->deferred_calcs[ctx.node][std::move(dkey)] = std::move(dce);
                    }
                }
            }
        }

        auto is_pseudo_inset_prop = [](std::string_view p) noexcept -> bool {
            return p == "top" || p == "right" || p == "bottom" || p == "left";
        };
        auto is_pseudo_size_prop = [](std::string_view p) noexcept -> bool {
            return p == "width" || p == "height" || p == "min-width" || p == "max-width" ||
                   p == "min-height" || p == "max-height";
        };
        auto is_pseudo_direct_prop = [](std::string_view p) noexcept -> bool {
            return p == "position-anchor" || p == "anchor-name" || p == "position-visibility" ||
                   p == "position-area" || p == "counter-reset" || p == "counter-set" ||
                   p == "counter-increment";
        };
        auto content_needs_deferred = [](const std::vector<Token>& toks) -> bool {
            if (is_keyword_token(toks, "none") || is_keyword_token(toks, "normal")) return true;
            for (const Token& tk : toks) {
                if (tk.kind == TokenKind::Function) {
                    const std::string fn = ascii_lower(tk.text);
                    if (fn == "counter" || fn == "counters") return true;
                } else if (tk.kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tk.text);
                    if (lw == "open-quote" || lw == "close-quote" ||
                        lw == "no-open-quote" || lw == "no-close-quote") {
                        return true;
                    }
                }
            }
            return false;
        };

        bool any_relevant_pseudo_rule = false;
        if (ctx.doc != nullptr) {
            for (const GravityCssStylesheet* sh : ctx.sheets) {
                if (sh == nullptr || sh->origin == GRAVITY_CSS_ORIGIN_USER_AGENT) continue;
                for (const StyleRule& rule : sh->rules) {
                    bool has_ba = false;
                    for (const ComplexSelector& sel : rule.selectors) {
                        if (sel.pseudo_element == PseudoElementKind::Before ||
                            sel.pseudo_element == PseudoElementKind::After) {
                            has_ba = true;
                            break;
                        }
                    }
                    if (!has_ba) continue;
                    for (const Declaration& d : rule.declarations) {
                        if (is_pseudo_direct_prop(d.name_lower) ||
                            (d.name_lower == "content" && content_needs_deferred(d.value_tokens)) ||
                            ((is_pseudo_inset_prop(d.name_lower) || d.name_lower == "inset") &&
                             tokens_contain_anchor_fn(d.value_tokens, true, false)) ||
                            (is_pseudo_size_prop(d.name_lower) &&
                             tokens_contain_anchor_fn(d.value_tokens, false, true))) {
                            any_relevant_pseudo_rule = true;
                            break;
                        }
                    }
                    if (any_relevant_pseudo_rule) break;
                }
                if (any_relevant_pseudo_rule) break;
            }
        }

        if (any_relevant_pseudo_rule && ctx.doc != nullptr) {
            struct PseudoDeclWinner {
                bool important = false;
                uint64_t spec = 0ULL;
                size_t sheet_idx = 0U;
                uint32_t order = 0U;
                uint32_t decl_idx = 0U;
                std::vector<Token> tokens;
            };
            static constexpr size_t kPseudoSlotCount = 2U;
            static constexpr size_t kPseudoSlotBefore = 0U;
            static constexpr size_t kPseudoSlotAfter = 1U;
            static constexpr size_t kInsetMaxShorthandParts = 4U;
            static constexpr size_t kInsetThreeParts = 3U;
            static constexpr size_t kInsetLeftFourPartIdx = 3U;
            static constexpr std::string_view kInsetSides[kInsetMaxShorthandParts] = {
                "top", "right", "bottom", "left"};

            std::array<std::unordered_map<std::string, PseudoDeclWinner>, kPseudoSlotCount> winners;
            const uint64_t bloom = compute_ancestor_bloom(ctx.doc, ctx.node);
            const GravityNodeId node_tr = gravity_dom_tree_root(ctx.doc, ctx.node);
            const GravityNodeId enc_sr =
                (node_tr != GRAVITY_NODE_INVALID &&
                 gravity_dom_node_kind(ctx.doc, node_tr) == GRAVITY_NODE_SHADOW_ROOT)
                    ? node_tr
                    : GRAVITY_NODE_INVALID;
            const GravityNodeId own_sr = gravity_dom_shadow_root(ctx.doc, ctx.node);
            auto record_winner = [&](size_t slot, const std::string& prop, bool imp, uint64_t spec,
                                     size_t si, uint32_t ord, uint32_t di, std::vector<Token> toks) {
                auto& wm = winners[slot];
                auto it = wm.find(prop);
                bool take = (it == wm.end());
                if (!take) {
                    const PseudoDeclWinner& cur = it->second;
                    if (imp != cur.important) take = imp;
                    else if (spec != cur.spec) take = (spec > cur.spec);
                    else if (si != cur.sheet_idx) take = (si > cur.sheet_idx);
                    else if (ord != cur.order) take = (ord > cur.order);
                    else take = (di >= cur.decl_idx);
                }
                if (take) {
                    wm[prop] = PseudoDeclWinner{imp, spec, si, ord, di, std::move(toks)};
                }
            };

            for (size_t si = 0U; si < ctx.sheets.size(); ++si) {
                const GravityCssStylesheet* sh = ctx.sheets[si];
                if (sh == nullptr || sh->origin == GRAVITY_CSS_ORIGIN_USER_AGENT) continue;
                for (const StyleRule& rule : sh->rules) {
                    bool slot_matched[kPseudoSlotCount] = {false, false};
                    uint64_t slot_spec[kPseudoSlotCount] = {0ULL, 0ULL};
                    for (const ComplexSelector& sel : rule.selectors) {
                        size_t slot = kPseudoSlotCount;
                        if (sel.pseudo_element == PseudoElementKind::Before) slot = kPseudoSlotBefore;
                        else if (sel.pseudo_element == PseudoElementKind::After) slot = kPseudoSlotAfter;
                        else continue;
                        const GravityNodeId eff_sr =
                            (own_sr != GRAVITY_NODE_INVALID && sel.has_shadow_scoping_pseudo)
                                ? own_sr
                                : enc_sr;
                        if (selector_matches_element_with_state(sel, ctx.doc, ctx.node, bloom,
                                                                sel.pseudo_element, nullptr, 0U, {},
                                                                GRAVITY_NODE_INVALID, eff_sr)) {
                            const uint64_t sp = gravity_css_specificity_pack(sel.specificity);
                            if (!slot_matched[slot] || sp > slot_spec[slot]) {
                                slot_matched[slot] = true;
                                slot_spec[slot] = sp;
                            }
                        }
                    }
                    if (!slot_matched[kPseudoSlotBefore] && !slot_matched[kPseudoSlotAfter]) continue;
                    for (uint32_t di = 0U; di < rule.declarations.size(); ++di) {
                        const Declaration& d = rule.declarations[di];
                        const bool direct_or_content =
                            is_pseudo_direct_prop(d.name_lower) || d.name_lower == "content";
                        const bool inset_or_size =
                            is_pseudo_inset_prop(d.name_lower) || is_pseudo_size_prop(d.name_lower);
                        if (direct_or_content || inset_or_size) {
                            const std::vector<Token> trimmed = trim_ws_token_edges(d.value_tokens);
                            for (size_t slot = 0U; slot < kPseudoSlotCount; ++slot) {
                                if (!slot_matched[slot]) continue;
                                record_winner(slot, d.name_lower, d.important, slot_spec[slot], si,
                                              rule.source_order, di, trimmed);
                            }
                        } else if (d.name_lower == "inset") {
                            const auto parts = split_tokens_by_space(d.value_tokens);
                            const size_t n = parts.size();
                            if (n > 0U && n <= kInsetMaxShorthandParts) {
                                const size_t idxs[kInsetMaxShorthandParts] = {
                                    0U,
                                    (n >= 2U) ? 1U : 0U,
                                    (n >= kInsetThreeParts) ? 2U : 0U,
                                    (n == kInsetMaxShorthandParts) ? kInsetLeftFourPartIdx
                                                                   : ((n >= 2U) ? 1U : 0U)};
                                for (size_t slot = 0U; slot < kPseudoSlotCount; ++slot) {
                                    if (!slot_matched[slot]) continue;
                                    for (size_t side_i = 0U; side_i < kInsetMaxShorthandParts; ++side_i) {
                                        record_winner(slot, std::string(kInsetSides[side_i]),
                                                      d.important, slot_spec[slot], si,
                                                      rule.source_order, di,
                                                      trim_ws_token_edges(parts[idxs[side_i]]));
                                    }
                                }
                            }
                        }
                    }
                }
            }

            for (size_t slot = 0U; slot < kPseudoSlotCount; ++slot) {
                if (winners[slot].empty()) continue;
                const std::string_view pfx =
                    (slot == kPseudoSlotBefore) ? kDeferredBeforeDeclPrefix : kDeferredAfterDeclPrefix;
                for (auto& [prop, w] : winners[slot]) {
                    if (w.tokens.empty()) continue;
                    bool keep = is_pseudo_direct_prop(prop);
                    if (!keep && prop == "content") {
                        keep = content_needs_deferred(w.tokens);
                    } else if (!keep && is_pseudo_inset_prop(prop)) {
                        keep = tokens_contain_anchor_fn(w.tokens, true, false);
                    } else if (!keep && is_pseudo_size_prop(prop)) {
                        keep = tokens_contain_anchor_fn(w.tokens, false, true);
                    }
                    if (!keep) continue;
                    DeferredCalcEntry dce{};
                    dce.tokens = std::move(w.tokens);
                    dce.ctx = ctx.elem_ctx;
                    dce.metric_hint = ctx.font_metric_hint;
                    std::string dkey(pfx);
                    dkey.append(prop);
                    ctx.out_tree->deferred_calcs[ctx.node][std::move(dkey)] = std::move(dce);
                }
            }
        }
    }
}

void serialize_box_layout_display_and_flow(const ComputedStyleSerializeContext& sctx,
                                           std::string& ser) {
    const GravityComputedStyle* const style = sctx.style;
    const GravityComputedStyleExt* const ext = sctx.ext;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto disp_str = [ext](decltype(style->display) d) noexcept -> const char* {
        switch (d) {
            case GRAVITY_DISPLAY_INLINE: return "inline";
            case GRAVITY_DISPLAY_BLOCK: return "block";
            case GRAVITY_DISPLAY_INLINE_BLOCK: return "inline-block";
            case GRAVITY_DISPLAY_FLEX: return "flex";
            case GRAVITY_DISPLAY_INLINE_FLEX: return "inline-flex";
            case GRAVITY_DISPLAY_GRID:
                return (ext != nullptr && ext->is_grid_lanes) ? "grid-lanes" : "grid";
            case GRAVITY_DISPLAY_INLINE_GRID:
                return (ext != nullptr && ext->is_grid_lanes) ? "inline-grid-lanes" : "inline-grid";
            case GRAVITY_DISPLAY_LIST_ITEM: return "list-item";
            case GRAVITY_DISPLAY_TABLE: return "table";
            case GRAVITY_DISPLAY_INLINE_TABLE: return "inline-table";
            case GRAVITY_DISPLAY_TABLE_ROW: return "table-row";
            case GRAVITY_DISPLAY_TABLE_CELL: return "table-cell";
            case GRAVITY_DISPLAY_TABLE_HEADER_GROUP: return "table-header-group";
            case GRAVITY_DISPLAY_TABLE_ROW_GROUP: return "table-row-group";
            case GRAVITY_DISPLAY_TABLE_FOOTER_GROUP: return "table-footer-group";
            case GRAVITY_DISPLAY_TABLE_CAPTION: return "table-caption";
            case GRAVITY_DISPLAY_NONE: return "none";
            case GRAVITY_DISPLAY_CONTENTS: return "contents";
            case GRAVITY_DISPLAY_TABLE_COLUMN: return "table-column";
            case GRAVITY_DISPLAY_TABLE_COLUMN_GROUP: return "table-column-group";
            case GRAVITY_DISPLAY_FLOW_ROOT: return "flow-root";
        }
        return "block";
    };

    if (xtra != nullptr && xtra->extra_ser_props.contains("display") &&
        style->position != GRAVITY_POSITION_ABSOLUTE &&
        style->position != GRAVITY_POSITION_FIXED &&
        style->float_mode == GRAVITY_FLOAT_NONE) {
        const std::string& dsp_ov = xtra->extra_ser_props.at("display");
        static constexpr std::string_view kExtraDisplayKeywords[] = {
            "block", "run-in", "ruby", "ruby-base", "ruby-text",
            "ruby-base-container", "ruby-text-container",
            "flow-root list-item", "inline flow-root list-item",
            "run-in flow-root list-item", "run-in list-item",
            "block ruby", "inline ruby",
            "inline list-item", "list-item", "flow-root",
        };
        bool use_ov = (dsp_ov.rfind("run-in ", 0U) == 0U);
        if (!use_ov) {
            for (const std::string_view kw : kExtraDisplayKeywords) {
                if (dsp_ov == kw) { use_ov = true; break; }
            }
        }
        append_kv(ser, "display", use_ov ? dsp_ov.c_str() : disp_str(style->display));
    } else {
        append_kv(ser, "display", disp_str(style->display));
    }
    const char* pos_s = "static";
    switch (style->position) {
        case GRAVITY_POSITION_RELATIVE: pos_s = "relative"; break;
        case GRAVITY_POSITION_ABSOLUTE: pos_s = "absolute"; break;
        case GRAVITY_POSITION_FIXED: pos_s = "fixed"; break;
        case GRAVITY_POSITION_STICKY: pos_s = "sticky"; break;
        default: break;
    }
    append_kv(ser, "position", pos_s);
    const char* vis_s = style->visibility == GRAVITY_VISIBILITY_HIDDEN ? "hidden"
                        : (style->visibility == GRAVITY_VISIBILITY_COLLAPSE ? "collapse" : "visible");
    append_kv(ser, "visibility", vis_s);
    const char* fl_s = style->float_mode == GRAVITY_FLOAT_LEFT ? "left"
                       : (style->float_mode == GRAVITY_FLOAT_RIGHT ? "right" : "none");
    append_kv(ser, "float", fl_s);
    const char* cl_s = "none";
    if (style->clear_mode == GRAVITY_CLEAR_LEFT) cl_s = "left";
    else if (style->clear_mode == GRAVITY_CLEAR_RIGHT) cl_s = "right";
    else if (style->clear_mode == GRAVITY_CLEAR_BOTH) cl_s = "both";
    append_kv(ser, "clear", cl_s);
}

void serialize_box_layout_position_area(const ComputedStyleSerializeContext& sctx,
                                        std::string& ser) {
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    if (xtra != nullptr) {
        if (auto pait = xtra->extra_ser_props.find("position-area");
            pait != xtra->extra_ser_props.end() && !pait->second.empty()) {
            append_kv(ser, "position-area", pait->second);
        } else {
            append_kv(ser, "position-area", "none");
        }
    } else {
        append_kv(ser, "position-area", "none");
    }
}

void serialize_box_layout_table_flex_sizing(const ComputedStyleSerializeContext& sctx,
                                            std::string& ser) {
    const GravityStyleTree* const tree = sctx.tree;
    const GravityNodeId node = sctx.node;
    const GravityComputedStyle* const style = sctx.style;
    const GravityComputedStyleExt* const ext = sctx.ext;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    const float used_width_px = sctx.used_width_px;
    const float used_height_px = sctx.used_height_px;
    const bool has_used_width = sctx.has_used_width;
    const bool has_used_height = sctx.has_used_height;
    const float inset_basis_w_px = sctx.inset_basis_w_px;
    const float inset_basis_h_px = sctx.inset_basis_h_px;
    const bool has_inset_basis = sctx.has_inset_basis;
    const std::string* const override_content = sctx.override_content;
    const float* const used_margin_trbl_px = sctx.used_margin_trbl_px;
    const float* const used_padding_trbl_px = sctx.used_padding_trbl_px;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto format_len_str = [&](GravityCssLength l, const char* none_str) {
        return sctx.format_len_str(l, none_str);
    };
    auto format_prop_len_str = [&](const char* prop_name, GravityCssLength l, const char* none_str) {
        return sctx.format_prop_len_str(prop_name, l, none_str);
    };
    auto append_len = [&](std::string& dst, const char* name, GravityCssLength l, const char* none_str) {
        dst.append(name);
        dst.append(": ");
        dst.append(format_len_str(l, none_str));
        dst.append("; ");
    };
    auto format_align_val = [](GravityCssAlign a, uint8_t flags, bool is_auto) -> std::string {
        if (is_auto) return "auto";
        if ((flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U) return "normal";
        std::string res;
        if ((flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U) res.append("safe ");
        else if ((flags & GRAVITY_ALIGN_FLAG_UNSAFE) != 0U) res.append("unsafe ");
        if ((flags & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U) {
            res.append("anchor-center");
            return res;
        }
        if (a == GRAVITY_ALIGN_BASELINE) {
            res.append(((flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U) ? "last baseline" : "baseline");
            return res;
        }
        switch (a) {
            case GRAVITY_ALIGN_STRETCH: res.append("stretch"); break;
            case GRAVITY_ALIGN_FLEX_START:
                if ((flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) res.append("self-start");
                else if ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U) res.append("left");
                else if ((flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U) res.append("start");
                else res.append("flow-start");
                break;
            case GRAVITY_ALIGN_FLEX_END:
                if ((flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) res.append("self-end");
                else if ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U) res.append("right");
                else if ((flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U) res.append("end");
                else res.append("flow-end");
                break;
            case GRAVITY_ALIGN_CENTER: res.append("center"); break;
            case GRAVITY_ALIGN_SPACE_BETWEEN: res.append("space-between"); break;
            case GRAVITY_ALIGN_SPACE_AROUND: res.append("space-around"); break;
            case GRAVITY_ALIGN_SPACE_EVENLY: res.append("space-evenly"); break;
            case GRAVITY_ALIGN_BASELINE: res.append("baseline"); break;
        }
        return res;
    };

    append_kv(ser, "z-index", style->has_z_index ? std::to_string(style->z_index) : "auto");
    append_kv(ser, "table-layout", style->table_layout == GRAVITY_TABLE_LAYOUT_FIXED ? "fixed" : "auto");
    append_kv(ser, "border-collapse", style->border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE ? "collapse" : "separate");
    append_kv(ser, "caption-side", (ext != nullptr && ext->caption_side_bottom) ? "bottom" : "top");
    append_kv(ser, "empty-cells", (ext != nullptr && ext->empty_cells_hide) ? "hide" : "show");
    {
        std::string bs_s;
        append_num(bs_s, style->border_spacing_x_px); bs_s.append("px");
        if (std::abs(style->border_spacing_x_px - style->border_spacing_y_px) >= kSerIntEps) {
            bs_s.push_back(' ');
            append_num(bs_s, style->border_spacing_y_px); bs_s.append("px");
        }
        append_kv(ser, "border-spacing", bs_s);
    }
    if (xtra != nullptr && xtra->extra_ser_props.contains("aspect-ratio")) {
        append_kv(ser, "aspect-ratio", xtra->extra_ser_props.at("aspect-ratio"));
    } else if (ext != nullptr && ext->has_aspect_ratio && ext->aspect_ratio > 0.0F) {
        std::string ar_s;
        append_num(ar_s, ext->aspect_ratio);
        ar_s.append(" / 1");
        append_kv(ser, "aspect-ratio", ar_s);
    } else {
        append_kv(ser, "aspect-ratio", "auto");
    }

    const char* fd_s = "row";
    switch (style->flex_direction) {
        case GRAVITY_FLEX_ROW_REVERSE: fd_s = "row-reverse"; break;
        case GRAVITY_FLEX_COLUMN: fd_s = "column"; break;
        case GRAVITY_FLEX_COLUMN_REVERSE: fd_s = "column-reverse"; break;
        default: break;
    }
    append_kv(ser, "flex-direction", fd_s);
    const char* fw_s = "nowrap";
    switch (style->flex_wrap) {
        case GRAVITY_FLEX_WRAP: fw_s = "wrap"; break;
        case GRAVITY_FLEX_WRAP_REVERSE: fw_s = "wrap-reverse"; break;
        case GRAVITY_FLEX_WRAP_BALANCE: fw_s = "balance"; break;
        case GRAVITY_FLEX_WRAP_REVERSE_BALANCE: fw_s = "wrap-reverse balance"; break;
        default: break;
    }
    append_kv(ser, "flex-wrap", fw_s);
    append_kv(ser, "flex-flow", std::string(fd_s) + " " + fw_s);
    append_kv(ser, "flex-line-count",
              (ext != nullptr && ext->flex_line_count > 0U) ? std::to_string(ext->flex_line_count)
                                                           : std::string("none"));
    ser.append("flex-grow: "); append_num(ser, style->flex_grow); ser.append("; ");
    ser.append("flex-shrink: "); append_num(ser, style->flex_shrink); ser.append("; ");
    std::string fb_s;
    if (xtra != nullptr) {
        if (auto rit = xtra->extra_ser_props.find("flex-basis"); rit != xtra->extra_ser_props.end()) {
            fb_s = rit->second;
        }
    }
    if (!fb_s.empty()) {
        /* use random(fixed ...) override */
    } else if (ext != nullptr && ext->flex_basis_content) {
        fb_s = "content";
    } else if (ext != nullptr && ext->flex_basis_fn_kind != 0U) {
        fb_s = (ext->flex_basis_fn_kind == 1U) ? "fit-content(" : "stretch(";
        fb_s.append(format_len_str(ext->flex_basis_fn_arg, "0px"));
        fb_s.push_back(')');
    } else {
        fb_s = format_prop_len_str("flex-basis", style->flex_basis, "auto");
    }
    append_kv(ser, "flex-basis", fb_s);
    {
        std::string flx;
        append_num(flx, style->flex_grow); flx.push_back(' ');
        append_num(flx, style->flex_shrink); flx.push_back(' ');
        flx.append(fb_s);
        append_kv(ser, "flex", flx);
    }
    ser.append("order: "); ser.append(std::to_string(style->order)); ser.append("; ");

    const uint8_t jc_f = (ext != nullptr) ? ext->justify_content_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t ai_f = (ext != nullptr) ? ext->align_items_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t ac_f = (ext != nullptr) ? ext->align_content_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t as_f = (ext != nullptr) ? ext->align_self_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t ji_f = (ext != nullptr) ? ext->justify_items_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t js_f = (ext != nullptr) ? ext->justify_self_flags : GRAVITY_ALIGN_FLAG_NONE;
    const std::string jc_v = format_align_val(style->justify_content, jc_f, false);
    const std::string ai_v = format_align_val(style->align_items, ai_f, false);
    const std::string ac_v = format_align_val(style->align_content, ac_f, false);
    const std::string as_v = format_align_val(style->align_self, as_f, !style->has_align_self);
    const std::string ji_v = format_align_val(ext != nullptr ? ext->justify_items : GRAVITY_ALIGN_STRETCH, ji_f, false);
    const std::string js_v = format_align_val(ext != nullptr ? ext->justify_self : GRAVITY_ALIGN_STRETCH, js_f, ext == nullptr || !ext->has_justify_self);
    append_kv(ser, "justify-content", jc_v);
    append_kv(ser, "align-items", ai_v);
    append_kv(ser, "align-content", ac_v);
    append_kv(ser, "align-self", as_v);
    append_kv(ser, "justify-items", ji_v);
    append_kv(ser, "justify-self", js_v);
    append_kv(ser, "place-content", (ac_v == jc_v) ? ac_v : (ac_v + " " + jc_v));
    append_kv(ser, "place-items", (ai_v == ji_v) ? ai_v : (ai_v + " " + ji_v));
    append_kv(ser, "place-self", (as_v == js_v) ? as_v : (as_v + " " + js_v));

    std::string ser_w = has_used_width
                            ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_width_px), 0.0F}, "auto")
                            : format_prop_len_str("width", style->width, "auto");
    std::string ser_h = has_used_height
                            ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_height_px), 0.0F}, "auto")
                            : format_prop_len_str("height", style->height, "auto");
    std::string ser_minw = format_prop_len_str("min-width", style->min_width, "auto");
    std::string ser_maxw = format_prop_len_str("max-width", style->max_width, "none");
    std::string ser_minh = format_prop_len_str("min-height", style->min_height, "auto");
    std::string ser_maxh = format_prop_len_str("max-height", style->max_height, "none");
    append_kv(ser, "width", ser_w);
    append_kv(ser, "height", ser_h);
    append_kv(ser, "min-width", ser_minw);
    append_kv(ser, "max-width", ser_maxw);
    append_kv(ser, "min-height", ser_minh);
    append_kv(ser, "max-height", ser_maxh);
    const bool is_vert_sz = (ext != nullptr && ext->writing_mode != GRAVITY_WM_HORIZONTAL_TB);
    append_kv(ser, "inline-size", is_vert_sz ? ser_h : ser_w);
    append_kv(ser, "block-size", is_vert_sz ? ser_w : ser_h);
    append_kv(ser, "min-inline-size", is_vert_sz ? ser_minh : ser_minw);
    append_kv(ser, "max-inline-size", is_vert_sz ? ser_maxh : ser_maxw);
    append_kv(ser, "min-block-size", is_vert_sz ? ser_minw : ser_minh);
    append_kv(ser, "max-block-size", is_vert_sz ? ser_maxw : ser_maxh);
    if (ext != nullptr && ext->fit_tolerance_mode == 1U) {
        append_kv(ser, "fit-tolerance", "infinite");
    } else if (ext != nullptr && ext->fit_tolerance_mode == 2U) {
        append_len(ser, "fit-tolerance", ext->fit_tolerance, "normal");
    } else {
        append_kv(ser, "fit-tolerance", "normal");
    }

    const std::string mt = (used_margin_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, used_margin_trbl_px[0], 0.0F}, "0px")
                               : format_prop_len_str("margin-top", style->margin.top, "0px");
    const std::string mr = (used_margin_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, used_margin_trbl_px[1], 0.0F}, "0px")
                               : format_prop_len_str("margin-right", style->margin.right, "0px");
    const std::string mb = (used_margin_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, used_margin_trbl_px[2], 0.0F}, "0px")
                               : format_prop_len_str("margin-bottom", style->margin.bottom, "0px");
    const std::string ml = (used_margin_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, used_margin_trbl_px[3], 0.0F}, "0px")
                               : format_prop_len_str("margin-left", style->margin.left, "0px");
    append_kv(ser, "margin-top", mt); append_kv(ser, "margin-right", mr);
    append_kv(ser, "margin-bottom", mb); append_kv(ser, "margin-left", ml);
    append_kv(ser, "margin", mt + " " + mr + " " + mb + " " + ml);
    {
        std::string content_str = "normal";
        if (override_content != nullptr) {
            content_str = *override_content;
        } else if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
            const auto cit = tree->content_values.find(node);
            if (cit != tree->content_values.end() && !cit->second.empty()) {
                content_str = cit->second;
            }
        }
        append_kv(ser, "content", content_str);
    }

    const std::string pt = (used_padding_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_padding_trbl_px[0]), 0.0F}, "0px")
                               : format_prop_len_str("padding-top", style->padding.top, "0px");
    const std::string pr = (used_padding_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_padding_trbl_px[1]), 0.0F}, "0px")
                               : format_prop_len_str("padding-right", style->padding.right, "0px");
    const std::string pb = (used_padding_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_padding_trbl_px[2]), 0.0F}, "0px")
                               : format_prop_len_str("padding-bottom", style->padding.bottom, "0px");
    const std::string pl = (used_padding_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_padding_trbl_px[3]), 0.0F}, "0px")
                               : format_prop_len_str("padding-left", style->padding.left, "0px");
    append_kv(ser, "padding-top", pt); append_kv(ser, "padding-right", pr);
    append_kv(ser, "padding-bottom", pb); append_kv(ser, "padding-left", pl);
    append_kv(ser, "padding", pt + " " + pr + " " + pb + " " + pl);

    auto format_inset_str = [&](GravityCssLength l, float basis_px) -> std::string {
        static constexpr float kInsetPctDiv = 100.0F;
        if (has_inset_basis && basis_px >= 0.0F) {
            if (l.unit == GRAVITY_LEN_PERCENT) {
                return format_len_str(
                    GravityCssLength{GRAVITY_LEN_PX, (l.value / kInsetPctDiv) * basis_px, 0.0F},
                    "auto");
            }
            if (l.unit == GRAVITY_LEN_CALC) {
                return format_len_str(
                    GravityCssLength{GRAVITY_LEN_PX,
                                     l.value + (l.percent / kInsetPctDiv) * basis_px, 0.0F},
                    "auto");
            }
        }
        return format_len_str(l, "auto");
    };
    const std::string it = format_inset_str(style->inset.top, inset_basis_h_px);
    const std::string ir = format_inset_str(style->inset.right, inset_basis_w_px);
    const std::string ib = format_inset_str(style->inset.bottom, inset_basis_h_px);
    const std::string il = format_inset_str(style->inset.left, inset_basis_w_px);
    append_kv(ser, "top", it); append_kv(ser, "right", ir);
    append_kv(ser, "bottom", ib); append_kv(ser, "left", il);
    append_kv(ser, "inset", it + " " + ir + " " + ib + " " + il);
    {
        const GravityCssWritingMode wm =
            (ext != nullptr) ? ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
        const bool is_rtl_dir = (style->direction == GRAVITY_DIRECTION_RTL);
        const std::string* p_is = nullptr;
        const std::string* p_ie = nullptr;
        const std::string* p_bs = nullptr;
        const std::string* p_be = nullptr;
        if (wm == GRAVITY_WM_HORIZONTAL_TB) {
            p_bs = &it;
            p_be = &ib;
            p_is = is_rtl_dir ? &ir : &il;
            p_ie = is_rtl_dir ? &il : &ir;
        } else {
            const bool bot_is = (wm == GRAVITY_WM_SIDEWAYS_LR) ? !is_rtl_dir : is_rtl_dir;
            p_is = bot_is ? &ib : &it;
            p_ie = bot_is ? &it : &ib;
            const bool right_bs = (wm == GRAVITY_WM_VERTICAL_RL || wm == GRAVITY_WM_SIDEWAYS_RL);
            p_bs = right_bs ? &ir : &il;
            p_be = right_bs ? &il : &ir;
        }
        append_kv(ser, "inset-inline-start", *p_is);
        append_kv(ser, "inset-inline-end", *p_ie);
        append_kv(ser, "inset-block-start", *p_bs);
        append_kv(ser, "inset-block-end", *p_be);
    }

    const std::string rg = format_len_str(style->row_gap, "normal");
    const std::string cg = format_len_str(style->column_gap, "normal");
    append_kv(ser, "row-gap", rg);
    append_kv(ser, "column-gap", cg);
    append_kv(ser, "gap", (rg == cg) ? rg : (rg + " " + cg));
}

void serialize_box_layout_grid(const ComputedStyleSerializeContext& sctx,
                               std::string& ser) {
    const GravityStyleTree* const tree = sctx.tree;
    const GravityNodeId node = sctx.node;
    const GravityComputedStyle* const style = sctx.style;
    const GravityComputedStyleExt* const ext = sctx.ext;
    const float* const resolved_cols_px = sctx.resolved_cols_px;
    const size_t resolved_col_count = sctx.resolved_col_count;
    const float* const resolved_rows_px = sctx.resolved_rows_px;
    const size_t resolved_row_count = sctx.resolved_row_count;
    const size_t col_explicit_offset = sctx.col_explicit_offset;
    const size_t col_explicit_count = sctx.col_explicit_count;
    const size_t row_explicit_offset = sctx.row_explicit_offset;
    const size_t row_explicit_count = sctx.row_explicit_count;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto format_len_str = [&](GravityCssLength l, const char* none_str) {
        return sctx.format_len_str(l, none_str);
    };
    auto escape_ident = [](std::string_view raw) -> std::string {
        std::string out;
        out.reserve(raw.size() + 4U);
        for (size_t i = 0U; i < raw.size(); ++i) {
            const unsigned char ch = static_cast<unsigned char>(raw[i]);
            if (i == 0U && ch >= '0' && ch <= '9') {
                char esc[8];
                const int n = std::snprintf(esc, sizeof(esc), "\\%x ", static_cast<unsigned int>(ch));
                if (n > 0) out.append(esc, static_cast<size_t>(n));
            } else {
                out.push_back(static_cast<char>(ch));
            }
        }
        return out;
    };
    auto format_grid_track = [&](const GravityCssGridTrack& tr) -> std::string {
        auto clamp_track_len = [](GravityCssLength len) -> GravityCssLength {
            if ((len.unit == GRAVITY_LEN_PX || len.unit == GRAVITY_LEN_PERCENT ||
                 len.unit == GRAVITY_LEN_FR) &&
                len.value < 0.0F) {
                len.value = 0.0F;
            }
            return len;
        };
        if (tr.is_minmax) {
            std::string s = "minmax(";
            s.append(format_len_str(clamp_track_len(tr.min_size), "auto"));
            s.append(", ");
            s.append(format_len_str(clamp_track_len(tr.max_size), "auto"));
            s.push_back(')');
            return s;
        }
        if (tr.min_size.unit == GRAVITY_LEN_FIT_CONTENT &&
            tr.max_size.unit != GRAVITY_LEN_FIT_CONTENT) {
            std::string s = "fit-content(";
            s.append(format_len_str(clamp_track_len(tr.max_size), "0px"));
            s.push_back(')');
            return s;
        }
        return format_len_str(clamp_track_len(tr.max_size), "auto");
    };
    auto format_placement_side = [&](bool is_col, bool is_end, int32_t legacy_val, bool legacy_span) -> std::string {
        GravityCssGridPlacementToken tok{};
        if (tree != nullptr && node != GRAVITY_NODE_INVALID &&
            gravity_css_grid_placement_spec(tree, node, is_col, is_end, &tok)) {
            if (tok.is_auto) return "auto";
            std::string s;
            if (tok.is_span) s.append("span ");
            const bool has_ident = (tok.ident != nullptr && tok.ident_len > 0U);
            if (!has_ident) {
                s.append(std::to_string(tok.num));
            } else {
                if ((tok.is_span && tok.num != 1) || (!tok.is_span && (tok.has_explicit_num || tok.num != 1))) {
                    s.append(std::to_string(tok.num));
                    s.push_back(' ');
                }
                s.append(escape_ident(std::string_view(tok.ident, tok.ident_len)));
            }
            return s;
        }
        if (legacy_val == 0) return "auto";
        if (legacy_span) return "span " + std::to_string(std::max(1, -legacy_val));
        return std::to_string(legacy_val);
    };

    {
        std::string sst = "none";
        if (ext != nullptr && ext->scroll_snap_axis != GRAVITY_SCROLL_SNAP_AXIS_NONE) {
            if (ext->scroll_snap_axis == (GRAVITY_SCROLL_SNAP_AXIS_X | GRAVITY_SCROLL_SNAP_AXIS_Y)) {
                sst = "both";
            } else if (ext->scroll_snap_axis == GRAVITY_SCROLL_SNAP_AXIS_X) {
                sst = "x";
            } else if (ext->scroll_snap_axis == GRAVITY_SCROLL_SNAP_AXIS_Y) {
                sst = "y";
            }
            if (ext->scroll_snap_strictness == GRAVITY_SCROLL_SNAP_STRICT_MANDATORY) {
                sst.append(" mandatory");
            } else if (ext->scroll_snap_strictness == GRAVITY_SCROLL_SNAP_STRICT_PROXIMITY) {
                sst.append(" proximity");
            }
        }
        append_kv(ser, "scroll-snap-type", sst);
    }

    /* CSS Grid placement & tracks */
    const std::string cs_s = format_placement_side(true, false, style->grid_col_start, false);
    const std::string ce_s = format_placement_side(true, true, style->grid_col_end, ext != nullptr && ext->grid_col_end_is_span);
    const std::string rs_s = format_placement_side(false, false, style->grid_row_start, false);
    const std::string re_s = format_placement_side(false, true, style->grid_row_end, ext != nullptr && ext->grid_row_end_is_span);
    auto is_bare_ident_side = [&](bool is_col, bool is_end, std::string_view str_v) noexcept -> bool {
        if (str_v == "auto") return false;
        GravityCssGridPlacementToken tok{};
        if (tree != nullptr && node != GRAVITY_NODE_INVALID &&
            gravity_css_grid_placement_spec(tree, node, is_col, is_end, &tok)) {
            return tok.ident != nullptr && tok.ident_len > 0U && !tok.is_span &&
                   !tok.has_explicit_num && tok.num == 1;
        }
        return false;
    };
    auto format_grid_pair = [&](bool is_col, const std::string& ss, const std::string& es) -> std::string {
        if (es == "auto" && !is_bare_ident_side(is_col, false, ss)) return ss;
        if (ss == es && is_bare_ident_side(is_col, false, ss) && is_bare_ident_side(is_col, true, es)) {
            return ss;
        }
        return ss + " / " + es;
    };
    append_kv(ser, "grid-column-start", cs_s);
    append_kv(ser, "grid-column-end", ce_s);
    append_kv(ser, "grid-row-start", rs_s);
    append_kv(ser, "grid-row-end", re_s);
    append_kv(ser, "grid-column", format_grid_pair(true, cs_s, ce_s));
    append_kv(ser, "grid-row", format_grid_pair(false, rs_s, re_s));
    {
        const bool ce_dup = (ce_s == cs_s && is_bare_ident_side(true, false, cs_s)) ||
                            (!is_bare_ident_side(true, false, cs_s) && ce_s == "auto");
        const bool re_dup = (re_s == rs_s && is_bare_ident_side(false, false, rs_s)) ||
                            (!is_bare_ident_side(false, false, rs_s) && re_s == "auto");
        const bool cs_dup = (cs_s == rs_s && is_bare_ident_side(false, false, rs_s) &&
                             is_bare_ident_side(true, false, cs_s)) ||
                            (!is_bare_ident_side(false, false, rs_s) && cs_s == "auto");
        std::string ga_s = rs_s;
        if (!(ce_dup && re_dup && cs_dup)) {
            ga_s.append(" / "); ga_s.append(cs_s);
            if (!(ce_dup && re_dup)) {
                ga_s.append(" / "); ga_s.append(re_s);
                if (!ce_dup) {
                    ga_s.append(" / "); ga_s.append(ce_s);
                }
            }
        }
        append_kv(ser, "grid-area", ga_s);
    }
    {
        std::string gaf;
        if (ext != nullptr && ext->grid_auto_flow_column) {
            gaf = style->grid_auto_flow_dense ? "column dense" : "column";
        } else {
            gaf = style->grid_auto_flow_dense ? "dense" : "row";
        }
        append_kv(ser, "grid-auto-flow", gaf);
    }
    const GravityStyleTree::NodeGridExtras* node_gx = nullptr;
    if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
        const auto nx_it = tree->node_grid_extras.find(node);
        if (nx_it != tree->node_grid_extras.end()) node_gx = &nx_it->second;
    }
    {
        const uint8_t gl_pack = (node_gx != nullptr) ? node_gx->grid_lanes_pack : 0U;
        append_kv(ser, "grid-lanes-pack",
                  (gl_pack == GravityStyleTree::NodeGridExtras::kGridLanesPackDense) ? "dense" : "normal");
        const uint8_t gl_dir = (node_gx != nullptr) ? node_gx->grid_lanes_dir : 0U;
        const uint8_t gl_axis = static_cast<uint8_t>(
            gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirAxisMask);
        std::string gl_dir_s = "normal";
        if (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirRow) gl_dir_s = "row";
        else if (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirColumn) gl_dir_s = "column";
        if (gl_axis != GravityStyleTree::NodeGridExtras::kGridLanesDirNormal) {
            if ((gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse) != 0U) {
                gl_dir_s.append(" fill-reverse");
            }
            if ((gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse) != 0U) {
                gl_dir_s.append(" track-reverse");
            }
        }
        append_kv(ser, "grid-lanes-direction", gl_dir_s);
        if (node_gx != nullptr && node_gx->has_grid_lanes_shorthand) {
            std::string gl_sh;
            if (!node_gx->grid_lanes_areas_raw.empty()) {
                gl_sh.push_back('"');
                gl_sh.append(node_gx->grid_lanes_areas_raw);
                gl_sh.push_back('"');
            }
            if (!node_gx->grid_lanes_tracks_raw.empty()) {
                if (!gl_sh.empty()) gl_sh.push_back(' ');
                gl_sh.append(node_gx->grid_lanes_tracks_raw);
            }
            if (!gl_sh.empty()) gl_sh.push_back(' ');
            gl_sh.append(gl_dir_s);
            append_kv(ser, "grid-lanes", gl_sh);
        }
    }
    auto append_line_names_at = [](const GravityStyleTree::NodeGridAxisNamedLines* lns,
                                   size_t line_idx0,
                                   size_t total_tracks,
                                   std::string& dst,
                                   bool prefix_space,
                                   size_t explicit_offset = 0U,
                                   size_t explicit_count = 0U) {
        if (lns == nullptr) return;
        if (line_idx0 < explicit_offset) return;
        const size_t exp_line_idx0 = line_idx0 - explicit_offset;
        const size_t avail_after = (total_tracks > explicit_offset) ? (total_tracks - explicit_offset) : 0U;
        const size_t exp_tracks = (explicit_count > 0U) ? explicit_count : avail_after;
        if (explicit_count > 0U && exp_line_idx0 > explicit_count) return;
        const size_t limit = std::min(lns->area_lines_begin, lns->abi_lines.size());
        const size_t exp_before = lns->explicit_before_repeat;
        const size_t pat_len = lns->repeat_pattern_len;
        const size_t exp_after = lns->explicit_after_repeat;
        size_t reps = 0U;
        if (pat_len > 0U && exp_tracks >= exp_before + exp_after) {
            reps = (exp_tracks - exp_before - exp_after) / pat_len;
        }
        const size_t rep_end = exp_before + reps * pat_len;
        std::string names;
        auto push_name = [&](const GravityCssGridNamedLine& nl) {
            if (nl.name == nullptr || nl.name_len == 0U) return;
            if (!names.empty()) names.push_back(' ');
            names.append(nl.name, nl.name_len);
        };
        for (size_t i = 0U; i < limit; ++i) {
            const auto& nl = lns->abi_lines[i];
            if (!nl.is_in_repeat && !nl.is_after_repeat &&
                nl.line_index == static_cast<int32_t>(exp_line_idx0)) {
                push_name(nl);
            }
        }
        if (pat_len > 0U && reps > 0U && exp_line_idx0 >= exp_before && exp_line_idx0 <= rep_end) {
            for (size_t r = 0U; r < reps; ++r) {
                const size_t rep_base = exp_before + r * pat_len;
                for (size_t i = 0U; i < limit; ++i) {
                    const auto& nl = lns->abi_lines[i];
                    if (nl.is_in_repeat && nl.line_index >= 0 &&
                        rep_base + static_cast<size_t>(nl.line_index) == exp_line_idx0) {
                        push_name(nl);
                    }
                }
            }
        }
        for (size_t i = 0U; i < limit; ++i) {
            const auto& nl = lns->abi_lines[i];
            if (nl.is_after_repeat && nl.line_index >= 0 &&
                rep_end + static_cast<size_t>(nl.line_index) == exp_line_idx0) {
                push_name(nl);
            }
        }
        if (!names.empty()) {
            if (prefix_space && !dst.empty()) dst.push_back(' ');
            dst.push_back('[');
            dst.append(names);
            dst.push_back(']');
        }
    };
    const GravityStyleTree::NodeGridAxisNamedLines* gx_cols =
        (node_gx != nullptr) ? &node_gx->col_lines : nullptr;
    const GravityStyleTree::NodeGridAxisNamedLines* gx_rows =
        (node_gx != nullptr) ? &node_gx->row_lines : nullptr;
    auto append_grid_track_list = [&](const char* prop, const GravityCssGridTrack* trs, size_t cnt,
                                     bool is_subgrid, bool is_col_axis, const char* empty_kw,
                                     const GravityStyleTree::NodeGridAxisNamedLines* lns = nullptr) {
        if (is_subgrid) {
            if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
                const auto it = tree->node_grid_extras.find(node);
                if (it != tree->node_grid_extras.end()) {
                    const std::string& raw = is_col_axis ? it->second.col_subgrid_spec
                                                         : it->second.row_subgrid_spec;
                    if (!raw.empty()) { append_kv(ser, prop, raw); return; }
                }
            }
            append_kv(ser, prop, "subgrid");
            return;
        }
        if (trs == nullptr || cnt == 0U) { append_kv(ser, prop, empty_kw); return; }
        std::string s;
        for (size_t i = 0U; i < cnt; ++i) {
            append_line_names_at(lns, i, cnt, s, i > 0U);
            if (!s.empty()) s.push_back(' ');
            s.append(format_grid_track(trs[i]));
        }
        append_line_names_at(lns, cnt, cnt, s, true);
        append_kv(ser, prop, s);
    };
    size_t gc_cnt = 0U, gr_cnt = 0U;
    const GravityCssGridTrack* gc_trs = (tree != nullptr && node != GRAVITY_NODE_INVALID) ? gravity_css_grid_cols_for_node(tree, node, &gc_cnt) : nullptr;
    const GravityCssGridTrack* gr_trs = (tree != nullptr && node != GRAVITY_NODE_INVALID) ? gravity_css_grid_rows_for_node(tree, node, &gr_cnt) : nullptr;
    const bool is_grid_container =
        (style->display == GRAVITY_DISPLAY_GRID || style->display == GRAVITY_DISPLAY_INLINE_GRID);
    auto expand_subgrid_line_names = [](std::string_view raw, size_t target_lines) -> std::string {
        /* CSS Grid L2 §2.1 & §7.2.6: expand subgrid <line-name-list> repeat(N/auto-fill, ...)
         * and clamp/pad to the inherited track line count (span + 1). */
        auto skip_ws = [&](size_t& p) noexcept {
            while (p < raw.size() && (raw[p] == ' ' || raw[p] == '\t' || raw[p] == '\n' ||
                                      raw[p] == '\r' || raw[p] == '\f')) {
                ++p;
            }
        };
        auto parse_bracket_list = [&](size_t& p, std::vector<std::string>& out_slots) {
            while (p < raw.size()) {
                skip_ws(p);
                if (p >= raw.size() || raw[p] != '[') break;
                const size_t close = raw.find(']', p + 1U);
                if (close == std::string_view::npos) break;
                std::string_view inner = raw.substr(p + 1U, close - (p + 1U));
                while (!inner.empty() && inner.front() == ' ') inner.remove_prefix(1U);
                while (!inner.empty() && inner.back() == ' ') inner.remove_suffix(1U);
                std::string slot = "[";
                slot.append(inner);
                slot.push_back(']');
                out_slots.push_back(std::move(slot));
                p = close + 1U;
            }
        };
        constexpr std::string_view kSubgridKw = "subgrid";
        constexpr std::string_view kRepeatFn = "repeat(";
        constexpr size_t kMaxSubgridRepeatCap = 64U;
        size_t p = 0U;
        skip_ws(p);
        if (raw.substr(p).starts_with(kSubgridKw)) {
            p += kSubgridKw.size();
        }
        std::vector<std::string> slots;
        size_t auto_pos = std::string::npos;
        std::vector<std::string> auto_pat;
        while (p < raw.size()) {
            skip_ws(p);
            if (p >= raw.size()) break;
            if (raw[p] == '[') {
                parse_bracket_list(p, slots);
                continue;
            }
            if (raw.substr(p).starts_with(kRepeatFn)) {
                p += kRepeatFn.size();
                skip_ws(p);
                const size_t comma = raw.find(',', p);
                if (comma == std::string_view::npos) break;
                std::string_view rep_tok = raw.substr(p, comma - p);
                while (!rep_tok.empty() && rep_tok.back() == ' ') rep_tok.remove_suffix(1U);
                p = comma + 1U;
                std::vector<std::string> pat;
                parse_bracket_list(p, pat);
                skip_ws(p);
                if (p < raw.size() && raw[p] == ')') ++p;
                if (rep_tok == "auto-fill") {
                    auto_pos = slots.size();
                    auto_pat = std::move(pat);
                } else {
                    size_t rep_n = 0U;
                    bool ok_num = !rep_tok.empty();
                    const size_t slot_cap = target_lines + kMaxSubgridRepeatCap;
                    for (char ch : rep_tok) {
                        if (ch < '0' || ch > '9') { ok_num = false; break; }
                        rep_n = rep_n * 10U + static_cast<size_t>(ch - '0');
                        if (rep_n > slot_cap) { rep_n = slot_cap; break; }
                    }
                    if (ok_num && rep_n > 0U && !pat.empty()) {
                        for (size_t r = 0U; r < rep_n && slots.size() < slot_cap; ++r) {
                            for (const std::string& s : pat) slots.push_back(s);
                        }
                    }
                }
                continue;
            }
            ++p;
        }
        if (auto_pos != std::string::npos && !auto_pat.empty() && target_lines > slots.size()) {
            const size_t reps = (target_lines - slots.size()) / auto_pat.size();
            std::vector<std::string> expanded;
            expanded.reserve(slots.size() + reps * auto_pat.size());
            expanded.insert(expanded.end(), slots.begin(),
                            slots.begin() + static_cast<ptrdiff_t>(auto_pos));
            for (size_t r = 0U; r < reps; ++r) {
                for (const std::string& s : auto_pat) expanded.push_back(s);
            }
            expanded.insert(expanded.end(),
                            slots.begin() + static_cast<ptrdiff_t>(auto_pos), slots.end());
            slots.swap(expanded);
        }
        if (slots.size() > target_lines) {
            slots.resize(target_lines);
        }
        while (slots.size() < target_lines) {
            slots.emplace_back("[]");
        }
        std::string out = "subgrid";
        for (const std::string& s : slots) {
            out.push_back(' ');
            out.append(s);
        }
        return out;
    };
    auto append_resolved_or_tracks = [&](const char* prop,
                                         const float* res_px,
                                         size_t res_cnt,
                                         const GravityCssGridTrack* trs,
                                         size_t cnt,
                                         bool is_subgrid,
                                         bool is_col_axis,
                                         const GravityStyleTree::NodeGridAxisNamedLines* lns) {
        if (node_gx != nullptr && (is_col_axis ? node_gx->force_col_none : node_gx->force_row_none)) {
            append_kv(ser, prop, "none");
            return;
        }
        if (is_subgrid && is_grid_container && node_gx != nullptr && res_cnt > 0U) {
            const std::string& raw = is_col_axis ? node_gx->col_subgrid_spec
                                                 : node_gx->row_subgrid_spec;
            const bool exp_bare = is_col_axis ? node_gx->expand_bare_subgrid_col
                                              : node_gx->expand_bare_subgrid_row;
            if (exp_bare || (!raw.empty() && raw.find('[') != std::string::npos)) {
                append_kv(ser, prop, expand_subgrid_line_names(raw.empty() ? "subgrid" : raw, res_cnt + 1U));
                return;
            }
        }
        if (is_grid_container && res_px != nullptr && res_cnt > 0U) {
            std::string s;
            const size_t exp_off = is_col_axis ? col_explicit_offset : row_explicit_offset;
            const size_t exp_cnt = is_col_axis ? col_explicit_count : row_explicit_count;
            const float inv_zoom =
                (ext != nullptr && ext->effective_zoom > 0.0F) ? (1.0F / ext->effective_zoom) : 1.0F;
            for (size_t i = 0U; i < res_cnt; ++i) {
                append_line_names_at(lns, i, res_cnt, s, i > 0U, exp_off, exp_cnt);
                if (!s.empty()) s.push_back(' ');
                append_num(s, std::max(0.0F, res_px[i] * inv_zoom));
                s.append("px");
            }
            append_line_names_at(lns, res_cnt, res_cnt, s, true, exp_off, exp_cnt);
            append_kv(ser, prop, s);
            return;
        }
        if (!is_grid_container && !is_subgrid && node_gx != nullptr) {
            const std::string& ng_raw = is_col_axis ? node_gx->col_nogrid_spec
                                                    : node_gx->row_nogrid_spec;
            if (!ng_raw.empty()) {
                /* CSS Grid L1 §7.2.2.2 & CSS Grid Lanes L3: an auto-repeat track list
                 * containing intrinsic (non-<fixed-size>) track sizes cannot be resolved
                 * on non-grid elements. minmax(fixed, track) and minmax(inflex, fixed)
                 * ARE <fixed-size> and must NOT be collapsed to "none". */
                auto has_intrinsic_auto_repeat = [](const std::string& spec) noexcept -> bool {
                    auto trim_sv = [](std::string_view sv) noexcept -> std::string_view {
                        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1U);
                        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) sv.remove_suffix(1U);
                        return sv;
                    };
                    auto is_intrinsic_kw = [&](std::string_view tok) noexcept -> bool {
                        tok = trim_sv(tok);
                        return tok == "auto" || tok == "min-content" || tok == "max-content" ||
                               tok.starts_with("fit-content(");
                    };
                    auto is_fixed_breadth = [&](std::string_view tok) noexcept -> bool {
                        tok = trim_sv(tok);
                        if (tok.empty() || is_intrinsic_kw(tok)) return false;
                        if (tok.ends_with("fr")) return false;
                        return true;
                    };
                    auto body_has_intrinsic = [&](std::string_view body) noexcept -> bool {
                        size_t i = 0U;
                        while (i < body.size()) {
                            while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
                            if (i >= body.size()) break;
                            if (body[i] == '[') {
                                const size_t close = body.find(']', i + 1U);
                                i = (close == std::string_view::npos) ? body.size() : (close + 1U);
                                continue;
                            }
                            const size_t start = i;
                            int d = 0;
                            while (i < body.size()) {
                                const char ch = body[i];
                                if (ch == '(') ++d;
                                else if (ch == ')' && d > 0) --d;
                                else if (d == 0 && (ch == ' ' || ch == '\t' || ch == '[')) break;
                                ++i;
                            }
                            const std::string_view item = trim_sv(body.substr(start, i - start));
                            if (is_intrinsic_kw(item)) return true;
                            if (item.starts_with("minmax(") && item.ends_with(')')) {
                                const std::string_view inner = item.substr(7U, item.size() - 8U);
                                int md = 0;
                                size_t mcomma = std::string_view::npos;
                                for (size_t k = 0U; k < inner.size(); ++k) {
                                    if (inner[k] == '(') ++md;
                                    else if (inner[k] == ')' && md > 0) --md;
                                    else if (inner[k] == ',' && md == 0) { mcomma = k; break; }
                                }
                                if (mcomma != std::string_view::npos) {
                                    const std::string_view a0 = inner.substr(0U, mcomma);
                                    const std::string_view a1 = inner.substr(mcomma + 1U);
                                    if (!is_fixed_breadth(a0) && !is_fixed_breadth(a1)) return true;
                                }
                            }
                        }
                        return false;
                    };
                    size_t pos = 0U;
                    while ((pos = spec.find("repeat(", pos)) != std::string::npos) {
                        const size_t arg_start = pos + 7U;
                        const size_t comma = spec.find(',', arg_start);
                        if (comma == std::string::npos) break;
                        const std::string_view rep_kw =
                            trim_sv(std::string_view(spec.data() + arg_start, comma - arg_start));
                        int depth = 1;
                        size_t end = comma + 1U;
                        while (end < spec.size() && depth > 0) {
                            if (spec[end] == '(') ++depth;
                            else if (spec[end] == ')') --depth;
                            ++end;
                        }
                        if (rep_kw == "auto-fill" || rep_kw == "auto-fit") {
                            const std::string_view body(spec.data() + comma + 1U,
                                                        (end > comma + 1U) ? (end - comma - 2U) : 0U);
                            if (body_has_intrinsic(body)) return true;
                        }
                        pos = end;
                    }
                    return false;
                };
                append_kv(ser, prop, has_intrinsic_auto_repeat(ng_raw) ? "none" : ng_raw);
                return;
            }
        }
        append_grid_track_list(prop, trs, cnt, is_subgrid, is_col_axis, "none", lns);
    };
    append_resolved_or_tracks("grid-template-columns", resolved_cols_px, resolved_col_count,
                              gc_trs, gc_cnt, ext != nullptr && ext->grid_is_subgrid_cols, true, gx_cols);
    append_resolved_or_tracks("grid-template-rows", resolved_rows_px, resolved_row_count,
                              gr_trs, gr_cnt, ext != nullptr && ext->grid_is_subgrid_rows, false, gx_rows);
    const GravityCssGridTrack* gac_trs = nullptr;
    size_t gac_cnt = 0U;
    const GravityCssGridTrack* gar_trs = nullptr;
    size_t gar_cnt = 0U;
    if (tree != nullptr && ext != nullptr) {
        if (ext->grid_auto_cols_count > 0U &&
            static_cast<size_t>(ext->grid_auto_cols_offset) + ext->grid_auto_cols_count <= tree->grid_auto_tracks.size()) {
            gac_trs = &tree->grid_auto_tracks[ext->grid_auto_cols_offset];
            gac_cnt = ext->grid_auto_cols_count;
        }
        if (ext->grid_auto_rows_count > 0U &&
            static_cast<size_t>(ext->grid_auto_rows_offset) + ext->grid_auto_rows_count <= tree->grid_auto_tracks.size()) {
            gar_trs = &tree->grid_auto_tracks[ext->grid_auto_rows_offset];
            gar_cnt = ext->grid_auto_rows_count;
        }
    }
    append_grid_track_list("grid-auto-columns", gac_trs, gac_cnt, false, true, "auto");
    append_grid_track_list("grid-auto-rows", gar_trs, gar_cnt, false, false, "auto");
    {
        std::string areas_v = "none";
        if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
            const auto git = tree->node_grid_extras.find(node);
            if (git != tree->node_grid_extras.end() && !git->second.area_css_str.empty()) {
                areas_v = git->second.area_css_str;
            }
        }
        append_kv(ser, "grid-template-areas", areas_v);
        if (node_gx == nullptr || !node_gx->has_grid_lanes_shorthand) {
            const uint8_t gl_dir = (node_gx != nullptr) ? node_gx->grid_lanes_dir : 0U;
            const uint8_t gl_axis = static_cast<uint8_t>(
                gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirAxisMask);
            std::string gl_dir_s = "normal";
            if (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirRow) gl_dir_s = "row";
            else if (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirColumn) gl_dir_s = "column";
            if (gl_axis != GravityStyleTree::NodeGridExtras::kGridLanesDirNormal) {
                if ((gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse) != 0U) {
                    gl_dir_s.append(" fill-reverse");
                }
                if ((gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse) != 0U) {
                    gl_dir_s.append(" track-reverse");
                }
            }
            const bool gl_is_row = (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirRow);
            auto extract_last_kv = [](const std::string& s, std::string_view key) -> std::string {
                std::string needle;
                needle.reserve(key.size() + 2U);
                needle.append(key);
                needle.push_back(':');
                size_t pos = 0U;
                std::string found;
                while ((pos = s.find(needle, pos)) != std::string::npos) {
                    if (pos == 0U || s[pos - 1U] == ';' || s[pos - 1U] == ' ') {
                        const size_t vs = pos + needle.size();
                        const size_t ve = s.find(';', vs);
                        found = (ve == std::string::npos) ? s.substr(vs) : s.substr(vs, ve - vs);
                        while (!found.empty() && found.front() == ' ') found.erase(found.begin());
                    }
                    pos += needle.size();
                }
                return found;
            };
            const std::string gl_tr =
                extract_last_kv(ser, gl_is_row ? "grid-template-rows" : "grid-template-columns");
            std::string gl_sh;
            if (areas_v != "none") {
                if (gl_is_row) {
                    std::string joined;
                    size_t ap = 0U;
                    while (ap < areas_v.size()) {
                        const size_t q0 = areas_v.find('"', ap);
                        if (q0 == std::string::npos) break;
                        const size_t q1 = areas_v.find('"', q0 + 1U);
                        if (q1 == std::string::npos) break;
                        if (!joined.empty()) joined.push_back(' ');
                        joined.append(areas_v, q0 + 1U, q1 - q0 - 1U);
                        ap = q1 + 1U;
                    }
                    if (!joined.empty()) {
                        gl_sh.push_back('"');
                        gl_sh.append(joined);
                        gl_sh.push_back('"');
                    }
                } else {
                    const size_t q0 = areas_v.find('"');
                    const size_t q1 = (q0 != std::string::npos) ? areas_v.find('"', q0 + 1U) : std::string::npos;
                    if (q0 != std::string::npos && q1 != std::string::npos) {
                        gl_sh.append(areas_v, q0, q1 - q0 + 1U);
                    }
                }
            }
            if (!gl_tr.empty() && gl_tr != "none") {
                if (!gl_sh.empty()) gl_sh.push_back(' ');
                gl_sh.append(gl_tr);
            }
            if (!gl_sh.empty()) gl_sh.push_back(' ');
            gl_sh.append(gl_dir_s);
            append_kv(ser, "grid-lanes", gl_sh);
        }
        auto fmt_track_spec = [&](const GravityCssGridTrack* trs,
                                  size_t cnt,
                                  const GravityStyleTree::NodeGridAxisNamedLines* lns,
                                  std::string& out_s) {
            for (size_t i = 0U; i < cnt; ++i) {
                append_line_names_at(lns, i, cnt, out_s, true);
                if (!out_s.empty()) out_s.push_back(' ');
                const auto& t = trs[i];
                if (t.max_size.unit == GRAVITY_LEN_MIN_CONTENT) out_s.append("min-content");
                else if (t.max_size.unit == GRAVITY_LEN_MAX_CONTENT) out_s.append("max-content");
                else if (t.max_size.unit == GRAVITY_LEN_AUTO) out_s.append("auto");
                else if (t.max_size.unit == GRAVITY_LEN_FR) { append_num(out_s, t.max_size.value); out_s.append("fr"); }
                else if (t.max_size.unit == GRAVITY_LEN_PERCENT) { append_num(out_s, t.max_size.value); out_s.push_back('%'); }
                else { append_num(out_s, t.max_size.value); out_s.append("px"); }
            }
            append_line_names_at(lns, cnt, cnt, out_s, true);
        };
        auto fmt_resolved_spec = [&](const float* rpx,
                                     size_t rcnt,
                                     const GravityStyleTree::NodeGridAxisNamedLines* lns,
                                     std::string& out_s,
                                     size_t exp_off,
                                     size_t exp_cnt) {
            for (size_t i = 0U; i < rcnt; ++i) {
                append_line_names_at(lns, i, rcnt, out_s, true, exp_off, exp_cnt);
                if (!out_s.empty()) out_s.push_back(' ');
                append_num(out_s, std::max(0.0F, rpx[i]));
                out_s.append("px");
            }
            append_line_names_at(lns, rcnt, rcnt, out_s, true, exp_off, exp_cnt);
        };
        if (areas_v != "none" || gc_cnt > 0U || gr_cnt > 0U ||
            (is_grid_container && resolved_cols_px != nullptr && resolved_col_count > 0U &&
             resolved_rows_px != nullptr && resolved_row_count > 0U)) {
            std::string gt;
            if (areas_v != "none") {
                gt = areas_v;
                bool has_non_auto_or_named_rows = (gx_rows != nullptr && gx_rows->area_lines_begin > 0U);
                for (size_t i = 0U; i < gr_cnt && !has_non_auto_or_named_rows; ++i) {
                    if (gr_trs[i].is_minmax || gr_trs[i].min_size.unit != GRAVITY_LEN_AUTO) {
                        has_non_auto_or_named_rows = true;
                    }
                }
                if (gr_cnt > 0U && has_non_auto_or_named_rows) {
                    fmt_track_spec(gr_trs, gr_cnt, gx_rows, gt);
                }
            } else if (gr_cnt > 0U) {
                fmt_track_spec(gr_trs, gr_cnt, gx_rows, gt);
            } else if (is_grid_container && resolved_rows_px != nullptr && resolved_row_count > 0U) {
                fmt_resolved_spec(resolved_rows_px, resolved_row_count, gx_rows, gt,
                                  row_explicit_offset, row_explicit_count);
            } else {
                gt = "none";
            }
            gt.append(" / ");
            if (gc_cnt > 0U) {
                std::string col_part;
                fmt_track_spec(gc_trs, gc_cnt, gx_cols, col_part);
                gt.append(col_part);
            } else if (is_grid_container && resolved_cols_px != nullptr && resolved_col_count > 0U) {
                std::string col_part;
                fmt_resolved_spec(resolved_cols_px, resolved_col_count, gx_cols, col_part,
                                  col_explicit_offset, col_explicit_count);
                gt.append(col_part);
            } else {
                gt.append("none");
            }
            append_kv(ser, "grid-template", gt);
        } else {
            append_kv(ser, "grid-template", "none");
        }
    }
}

} /* namespace gravity::css_internal */

extern "C" {

const GravityCssGridTrack* gravity_css_grid_cols_for_node(const GravityStyleTree* tree,
                                                          GravityNodeId node,
                                                          size_t* out_count) {
    if (out_count != nullptr) *out_count = 0U;
    if (tree == nullptr || node >= tree->styles.size()) return nullptr;
    const GravityComputedStyle& st = tree->styles[node];
    if (st.grid_cols_count == 0U ||
        static_cast<size_t>(st.grid_cols_offset) + st.grid_cols_count > tree->grid_tracks.size()) {
        return nullptr;
    }
    if (out_count != nullptr) *out_count = st.grid_cols_count;
    return &tree->grid_tracks[st.grid_cols_offset];
}

const GravityCssGridTrack* gravity_css_grid_rows_for_node(const GravityStyleTree* tree,
                                                          GravityNodeId node,
                                                          size_t* out_count) {
    if (out_count != nullptr) *out_count = 0U;
    if (tree == nullptr || node >= tree->styles.size()) return nullptr;
    const GravityComputedStyle& st = tree->styles[node];
    if (st.grid_rows_count == 0U ||
        static_cast<size_t>(st.grid_rows_offset) + st.grid_rows_count > tree->grid_tracks.size()) {
        return nullptr;
    }
    if (out_count != nullptr) *out_count = st.grid_rows_count;
    return &tree->grid_tracks[st.grid_rows_offset];
}

size_t gravity_css_grid_named_lines(const GravityStyleTree* tree,
                                    GravityNodeId node,
                                    bool is_col,
                                    const GravityCssGridNamedLine** out_lines,
                                    size_t* out_repeat_pattern_len,
                                    size_t* out_explicit_before_repeat) {
    if (out_lines != nullptr) *out_lines = nullptr;
    if (out_repeat_pattern_len != nullptr) *out_repeat_pattern_len = 0U;
    if (out_explicit_before_repeat != nullptr) *out_explicit_before_repeat = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return 0U;
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) return 0U;
    const auto& axis = is_col ? it->second.col_lines : it->second.row_lines;
    if (out_repeat_pattern_len != nullptr) *out_repeat_pattern_len = axis.repeat_pattern_len;
    if (out_explicit_before_repeat != nullptr) *out_explicit_before_repeat = axis.explicit_before_repeat;
    if (axis.abi_lines.empty()) return 0U;
    if (out_lines != nullptr) *out_lines = axis.abi_lines.data();
    return axis.abi_lines.size();
}

bool gravity_css_grid_placement_spec(const GravityStyleTree* tree,
                                     GravityNodeId node,
                                     bool is_col,
                                     bool is_end,
                                     GravityCssGridPlacementToken* out_tok) {
    if (out_tok == nullptr) return false;
    *out_tok = GravityCssGridPlacementToken{};
    out_tok->is_auto = true;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) return false;
    const auto& side = is_col ? (is_end ? it->second.col_end : it->second.col_start)
                              : (is_end ? it->second.row_end : it->second.row_start);
    if (side.ident.empty() && !side.is_span) return false;
    out_tok->num = side.num;
    out_tok->is_span = side.is_span;
    out_tok->is_auto = side.is_auto;
    out_tok->has_explicit_num = side.has_explicit_num;
    out_tok->ident = side.ident.data();
    out_tok->ident_len = side.ident.size();
    return true;
}

uint8_t gravity_css_grid_lanes_direction(const GravityStyleTree* tree,
                                         GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) {
        return static_cast<uint8_t>(GRAVITY_GRID_LANES_DIR_NORMAL);
    }
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) {
        return static_cast<uint8_t>(GRAVITY_GRID_LANES_DIR_NORMAL);
    }
    return it->second.grid_lanes_dir;
}

void gravity_css_grid_area_dimensions(const GravityStyleTree* tree,
                                    GravityNodeId node,
                                    size_t* out_cols,
                                    size_t* out_rows) {
    if (out_cols != nullptr) *out_cols = 0U;
    if (out_rows != nullptr) *out_rows = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return;
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) return;
    if (out_cols != nullptr) *out_cols = it->second.area_cols;
    if (out_rows != nullptr) *out_rows = it->second.area_rows;
}

void gravity_css_grid_subgrid_meta(const GravityStyleTree* tree,
                                   GravityNodeId node,
                                   bool is_col,
                                   size_t* out_after_repeat,
                                   size_t* out_area_lines_begin) {
    if (out_after_repeat != nullptr) *out_after_repeat = 0U;
    if (out_area_lines_begin != nullptr) *out_area_lines_begin = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return;
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) return;
    const auto& axis = is_col ? it->second.col_lines : it->second.row_lines;
    if (out_after_repeat != nullptr) *out_after_repeat = axis.explicit_after_repeat;
    if (out_area_lines_begin != nullptr) *out_area_lines_begin = axis.area_lines_begin;
}

const GravityCssGridTrack* gravity_css_grid_auto_cols_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node,
                                                                size_t* out_count) {
    if (out_count != nullptr) *out_count = 0U;
    if (tree == nullptr || node >= tree->ext_styles.size()) return nullptr;
    const GravityComputedStyleExt& ex = tree->ext_styles[node];
    if (ex.grid_auto_cols_count == 0U ||
        static_cast<size_t>(ex.grid_auto_cols_offset) + ex.grid_auto_cols_count >
            tree->grid_auto_tracks.size()) {
        return nullptr;
    }
    if (out_count != nullptr) *out_count = ex.grid_auto_cols_count;
    return &tree->grid_auto_tracks[ex.grid_auto_cols_offset];
}

const GravityCssGridTrack* gravity_css_grid_auto_rows_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node,
                                                                size_t* out_count) {
    if (out_count != nullptr) *out_count = 0U;
    if (tree == nullptr || node >= tree->ext_styles.size()) return nullptr;
    const GravityComputedStyleExt& ex = tree->ext_styles[node];
    if (ex.grid_auto_rows_count == 0U ||
        static_cast<size_t>(ex.grid_auto_rows_offset) + ex.grid_auto_rows_count >
            tree->grid_auto_tracks.size()) {
        return nullptr;
    }
    if (out_count != nullptr) *out_count = ex.grid_auto_rows_count;
    return &tree->grid_auto_tracks[ex.grid_auto_rows_offset];
}

bool gravity_css_fit_content_limit(const GravityStyleTree* tree,
                                   GravityNodeId node,
                                   uint8_t slot,
                                   GravityCssLength* out_limit) {
    if (out_limit != nullptr) *out_limit = GravityCssLength{};
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || slot >= GRAVITY_CALCSIZE_SLOT_COUNT) {
        return false;
    }
    const auto it = tree->calc_size_extras.find(node);
    if (it == tree->calc_size_extras.end()) return false;
    const auto& sd = it->second.slots[slot];
    if (!sd.active || !sd.is_fit_content) return false;
    if (out_limit != nullptr) *out_limit = sd.basis;
    return true;
}

bool gravity_css_calc_size_basis(const GravityStyleTree* tree,
                                 GravityNodeId node,
                                 uint8_t slot,
                                 GravityCssLength* out_basis,
                                 bool* out_is_any) {
    if (out_basis != nullptr) *out_basis = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    if (out_is_any != nullptr) *out_is_any = false;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || slot >= GRAVITY_CALCSIZE_SLOT_COUNT) {
        return false;
    }
    const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(tree, node);
    if (ext == nullptr || (ext->calc_size_mask & static_cast<uint8_t>(1U << slot)) == 0U) {
        return false;
    }
    const auto it = tree->calc_size_extras.find(node);
    if (it == tree->calc_size_extras.end()) return false;
    const auto& sd = it->second.slots[slot];
    if (!sd.active) return false;
    if (out_basis != nullptr) *out_basis = sd.basis;
    if (out_is_any != nullptr) *out_is_any = sd.is_any;
    return true;
}

bool gravity_css_eval_calc_size_slot(const GravityStyleTree* tree,
                                     GravityNodeId node,
                                     uint8_t slot,
                                     float basis_resolved_px,
                                     float percentage_basis_px,
                                     float* out_px) {
    if (out_px == nullptr || tree == nullptr || node == GRAVITY_NODE_INVALID ||
        slot >= GRAVITY_CALCSIZE_SLOT_COUNT) {
        return false;
    }
    const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(tree, node);
    if (ext == nullptr || (ext->calc_size_mask & static_cast<uint8_t>(1U << slot)) == 0U) {
        return false;
    }
    const auto it = tree->calc_size_extras.find(node);
    if (it == tree->calc_size_extras.end()) return false;
    const auto& sd = it->second.slots[slot];
    if (!sd.active) return false;
    GravityCssCalcContext ctx = sd.calc_ctx;
    ctx.percentage_basis_px = std::max(0.0F, percentage_basis_px);
    double cur = static_cast<double>(basis_resolved_px);
    if (!sd.steps.empty()) {
        for (size_t si = 0U; si < sd.steps.size(); ++si) {
            const auto& step = sd.steps[si];
            const bool use_size = (si > 0U) || !step.is_any;
            double step_out = 0.0;
            if (!gravity::css_internal::evaluate_calc_size_expr(
                    step.expr_tokens, ctx, use_size, cur, step_out)) {
                return false;
            }
            cur = step_out;
        }
    } else {
        if (!gravity::css_internal::evaluate_calc_size_expr(
                sd.expr_tokens, ctx, !sd.is_any, cur, cur)) {
            return false;
        }
    }
    *out_px = static_cast<float>(std::max(0.0, cur));
    return std::isfinite(*out_px);
}

namespace {

constexpr uint8_t kPosAreaTrackCount = static_cast<uint8_t>(GRAVITY_CSS_POSITION_AREA_GRID_TRACKS);

inline bool pa_is_vertical_wm(GravityCssWritingMode wm) noexcept {
    return wm == GRAVITY_WM_VERTICAL_RL || wm == GRAVITY_WM_VERTICAL_LR ||
           wm == GRAVITY_WM_SIDEWAYS_RL || wm == GRAVITY_WM_SIDEWAYS_LR;
}

inline bool pa_is_x_reversed(GravityCssWritingMode wm, GravityCssDirection dir) noexcept {
    const bool vert = pa_is_vertical_wm(wm);
    if (vert) return wm == GRAVITY_WM_VERTICAL_RL || wm == GRAVITY_WM_SIDEWAYS_RL;
    return dir == GRAVITY_DIRECTION_RTL;
}

inline bool pa_is_y_reversed(GravityCssWritingMode wm, GravityCssDirection dir) noexcept {
    const bool vert = pa_is_vertical_wm(wm);
    if (!vert) return false;
    const bool rtl = (dir == GRAVITY_DIRECTION_RTL);
    return (wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl;
}

bool resolve_position_area_str(std::string_view pa_str,
                               GravityCssWritingMode cb_wm,
                               GravityCssDirection cb_dir,
                               GravityCssWritingMode self_wm,
                               GravityCssDirection self_dir,
                               GravityCssPositionAreaTracks& out_tracks) noexcept {
    out_tracks = GravityCssPositionAreaTracks{false, 0U, kPosAreaTrackCount, 0U, kPosAreaTrackCount};
    std::string kws[2];
    size_t nkw = 0U;
    size_t pos = 0U;
    while (pos < pa_str.size()) {
        while (pos < pa_str.size() && (pa_str[pos] == ' ' || pa_str[pos] == '\t')) ++pos;
        const size_t start = pos;
        while (pos < pa_str.size() && pa_str[pos] != ' ' && pa_str[pos] != '\t') ++pos;
        if (pos > start) {
            if (nkw >= 2U) return false;
            kws[nkw++] = gravity::css_internal::ascii_lower(pa_str.substr(start, pos - start));
        }
    }
    if (nkw == 0U || kws[0] == "none") return false;

    auto map_track = [](bool is_start, bool is_span, bool rev, uint8_t& t0, uint8_t& t1) noexcept {
        const bool eff_start = rev ? !is_start : is_start;
        if (is_span) {
            t0 = eff_start ? 0U : 1U;
            t1 = eff_start ? 2U : kPosAreaTrackCount;
        } else {
            t0 = eff_start ? 0U : 2U;
            t1 = eff_start ? 1U : kPosAreaTrackCount;
        }
    };

    /* Classify each keyword into its axis domain and track semantics. */
    enum class KwAxis { Any, Horiz, Vert, Block, Inline, Ambiguous };
    struct ParsedKw {
        KwAxis axis = KwAxis::Any;
        bool is_self = false;
        bool is_span_all = false;
        bool is_center = false;
        bool is_start = false;
        bool is_span = false;
        bool is_physical_lr_tb = false;
        bool valid = false;
    };
    auto parse_kw = [](std::string_view k) noexcept -> ParsedKw {
        ParsedKw r{};
        if (k == "span-all") { r.axis = KwAxis::Any; r.is_span_all = true; r.valid = true; return r; }
        if (k == "center") { r.axis = KwAxis::Any; r.is_center = true; r.valid = true; return r; }
        if (k == "left" || k == "right" || k == "span-left" || k == "span-right") {
            r.axis = KwAxis::Horiz;
            r.is_physical_lr_tb = true;
            r.is_span = (k.rfind("span-", 0U) == 0U);
            r.is_start = (k == "left" || k == "span-left");
            r.valid = true;
            return r;
        }
        if (k == "top" || k == "bottom" || k == "span-top" || k == "span-bottom") {
            r.axis = KwAxis::Vert;
            r.is_physical_lr_tb = true;
            r.is_span = (k.rfind("span-", 0U) == 0U);
            r.is_start = (k == "top" || k == "span-top");
            r.valid = true;
            return r;
        }
        std::string_view s = k;
        if (s.rfind("span-", 0U) == 0U) { r.is_span = true; s.remove_prefix(5U); }
        if (s.rfind("self-", 0U) == 0U) { r.is_self = true; s.remove_prefix(5U); }
        if (s == "x-start" || s == "x-end") {
            r.axis = KwAxis::Horiz; r.is_start = (s == "x-start"); r.valid = true; return r;
        }
        if (s == "y-start" || s == "y-end") {
            r.axis = KwAxis::Vert; r.is_start = (s == "y-start"); r.valid = true; return r;
        }
        if (s == "block-start" || s == "block-end") {
            r.axis = KwAxis::Block; r.is_start = (s == "block-start"); r.valid = true; return r;
        }
        if (s == "inline-start" || s == "inline-end") {
            r.axis = KwAxis::Inline; r.is_start = (s == "inline-start"); r.valid = true; return r;
        }
        if (s == "start" || s == "end") {
            r.axis = KwAxis::Ambiguous; r.is_start = (s == "start"); r.valid = true; return r;
        }
        return r;
    };

    const ParsedKw p0 = parse_kw(kws[0]);
    if (!p0.valid) return false;
    ParsedKw p1{};
    if (nkw == 2U) {
        p1 = parse_kw(kws[1]);
        if (!p1.valid) return false;
    }

    uint8_t x0 = 0U, x1 = kPosAreaTrackCount;
    uint8_t y0 = 0U, y1 = kPosAreaTrackCount;
    bool has_x = false;
    bool has_y = false;

    auto apply_to_horiz = [&](const ParsedKw& pk) noexcept {
        if (pk.is_span_all) { x0 = 0U; x1 = kPosAreaTrackCount; }
        else if (pk.is_center) { x0 = 1U; x1 = 2U; }
        else {
            const bool rev = pk.is_physical_lr_tb
                                 ? false
                                 : (pk.is_self ? pa_is_x_reversed(self_wm, self_dir)
                                               : pa_is_x_reversed(cb_wm, cb_dir));
            map_track(pk.is_start, pk.is_span, rev, x0, x1);
        }
        has_x = true;
    };
    auto apply_to_vert = [&](const ParsedKw& pk) noexcept {
        if (pk.is_span_all) { y0 = 0U; y1 = kPosAreaTrackCount; }
        else if (pk.is_center) { y0 = 1U; y1 = 2U; }
        else {
            const bool rev = pk.is_physical_lr_tb
                                 ? false
                                 : (pk.is_self ? pa_is_y_reversed(self_wm, self_dir)
                                               : pa_is_y_reversed(cb_wm, cb_dir));
            map_track(pk.is_start, pk.is_span, rev, y0, y1);
        }
        has_y = true;
    };
    auto apply_logical = [&](const ParsedKw& pk, bool is_block) noexcept {
        const GravityCssWritingMode wm = pk.is_self ? self_wm : cb_wm;
        const bool vert = pa_is_vertical_wm(wm);
        const bool target_is_horiz = (is_block == vert);
        if (target_is_horiz) apply_to_horiz(pk);
        else apply_to_vert(pk);
    };

    if (nkw == 1U) {
        if (p0.is_span_all) {
            x0 = 0U; x1 = kPosAreaTrackCount; y0 = 0U; y1 = kPosAreaTrackCount;
        } else if (p0.is_center) {
            x0 = 1U; x1 = 2U; y0 = 1U; y1 = 2U;
        } else if (p0.axis == KwAxis::Horiz) {
            apply_to_horiz(p0);
        } else if (p0.axis == KwAxis::Vert) {
            apply_to_vert(p0);
        } else if (p0.axis == KwAxis::Block) {
            apply_logical(p0, true);
        } else if (p0.axis == KwAxis::Inline) {
            apply_logical(p0, false);
        } else if (p0.axis == KwAxis::Ambiguous) {
            /* Single ambiguous start/end/self-start/self-end repeats on both axes. */
            apply_logical(p0, true);
            apply_logical(p0, false);
        } else {
            return false;
        }
    } else {
        auto apply_explicit = [&](const ParsedKw& pk) noexcept -> bool {
            if (pk.axis == KwAxis::Horiz) { apply_to_horiz(pk); return true; }
            if (pk.axis == KwAxis::Vert) { apply_to_vert(pk); return true; }
            if (pk.axis == KwAxis::Block) { apply_logical(pk, true); return true; }
            if (pk.axis == KwAxis::Inline) { apply_logical(pk, false); return true; }
            return false;
        };
        const bool e0 = apply_explicit(p0);
        const bool e1 = apply_explicit(p1);
        if (e0 && !e1) {
            if (!has_x) apply_to_horiz(p1);
            else if (!has_y) apply_to_vert(p1);
        } else if (!e0 && e1) {
            if (!has_x) apply_to_horiz(p0);
            else if (!has_y) apply_to_vert(p0);
        } else if (!e0 && !e1) {
            /* Two axis-unassigned keywords: first is block axis, second is inline axis. */
            const bool use_self_wm = p0.is_self || p1.is_self;
            const bool vert = pa_is_vertical_wm(use_self_wm ? self_wm : cb_wm);
            if (vert) {
                apply_to_horiz(p0);
                apply_to_vert(p1);
            } else {
                apply_to_vert(p0);
                apply_to_horiz(p1);
            }
        }
    }

    out_tracks = GravityCssPositionAreaTracks{true, x0, x1, y0, y1};
    return true;
}

void flip_tracks_axis(uint8_t& t0, uint8_t& t1) noexcept {
    const uint8_t nt0 = static_cast<uint8_t>(kPosAreaTrackCount - t1);
    const uint8_t nt1 = static_cast<uint8_t>(kPosAreaTrackCount - t0);
    t0 = nt0;
    t1 = nt1;
}

void flip_anchor_spec_axis(GravityCssAnchorSpec& sp, bool is_horiz) noexcept {
    if (!sp.has_anchor) return;
    if (is_horiz) {
        if (sp.edge == GRAVITY_ANCHOR_LEFT) sp.edge = GRAVITY_ANCHOR_RIGHT;
        else if (sp.edge == GRAVITY_ANCHOR_RIGHT) sp.edge = GRAVITY_ANCHOR_LEFT;
        else if (sp.edge == GRAVITY_ANCHOR_START) {
            if (sp.ratio != 0.0F) {
                sp.ratio = 1.0F - sp.ratio;
            } else {
                sp.edge = GRAVITY_ANCHOR_END;
            }
        } else if (sp.edge == GRAVITY_ANCHOR_END) {
            if (sp.ratio != 0.0F) {
                sp.edge = GRAVITY_ANCHOR_START;
                sp.ratio = 1.0F - sp.ratio;
            } else {
                sp.edge = GRAVITY_ANCHOR_START;
            }
        }
    } else {
        if (sp.edge == GRAVITY_ANCHOR_TOP) sp.edge = GRAVITY_ANCHOR_BOTTOM;
        else if (sp.edge == GRAVITY_ANCHOR_BOTTOM) sp.edge = GRAVITY_ANCHOR_TOP;
        else if (sp.edge == GRAVITY_ANCHOR_START) {
            if (sp.ratio != 0.0F) {
                sp.ratio = 1.0F - sp.ratio;
            } else {
                sp.edge = GRAVITY_ANCHOR_END;
            }
        } else if (sp.edge == GRAVITY_ANCHOR_END) {
            if (sp.ratio != 0.0F) {
                sp.edge = GRAVITY_ANCHOR_START;
                sp.ratio = 1.0F - sp.ratio;
            } else {
                sp.edge = GRAVITY_ANCHOR_START;
            }
        }
    }
}

void flip_align_start_end(GravityCssAlign& a) noexcept {
    if (a == GRAVITY_ALIGN_FLEX_START) a = GRAVITY_ALIGN_FLEX_END;
    else if (a == GRAVITY_ALIGN_FLEX_END) a = GRAVITY_ALIGN_FLEX_START;
}

void apply_tactic_flip_x(GravityCssPositionTryCandidate& c, bool cb_vert) noexcept {
    if (c.area.active) flip_tracks_axis(c.area.x0, c.area.x1);
    std::swap(c.inset.left, c.inset.right);
    std::swap(c.anchor_insets[3], c.anchor_insets[1]);
    flip_anchor_spec_axis(c.anchor_insets[3], true);
    flip_anchor_spec_axis(c.anchor_insets[1], true);
    std::swap(c.margin.left, c.margin.right);
    if (cb_vert) {
        if (c.has_align_self) flip_align_start_end(c.align_self);
    } else {
        if (c.has_justify_self) flip_align_start_end(c.justify_self);
    }
}

void apply_tactic_flip_y(GravityCssPositionTryCandidate& c, bool cb_vert) noexcept {
    if (c.area.active) flip_tracks_axis(c.area.y0, c.area.y1);
    std::swap(c.inset.top, c.inset.bottom);
    std::swap(c.anchor_insets[0], c.anchor_insets[2]);
    flip_anchor_spec_axis(c.anchor_insets[0], false);
    flip_anchor_spec_axis(c.anchor_insets[2], false);
    std::swap(c.margin.top, c.margin.bottom);
    if (cb_vert) {
        if (c.has_justify_self) flip_align_start_end(c.justify_self);
    } else {
        if (c.has_align_self) flip_align_start_end(c.align_self);
    }
}

void apply_tactic_flip_start(GravityCssPositionTryCandidate& c,
                             GravityCssWritingMode cb_wm,
                             GravityCssDirection cb_dir) noexcept {
    const bool vert = pa_is_vertical_wm(cb_wm);
    const bool x_rev = pa_is_x_reversed(cb_wm, cb_dir);
    const bool y_rev = pa_is_y_reversed(cb_wm, cb_dir);
    const bool b_rev = vert ? x_rev : y_rev;
    const bool i_rev = vert ? y_rev : x_rev;
    if (c.area.active) {
        uint8_t b0 = vert ? c.area.x0 : c.area.y0;
        uint8_t b1 = vert ? c.area.x1 : c.area.y1;
        uint8_t i0 = vert ? c.area.y0 : c.area.x0;
        uint8_t i1 = vert ? c.area.y1 : c.area.x1;
        if (b_rev) flip_tracks_axis(b0, b1);
        if (i_rev) flip_tracks_axis(i0, i1);
        std::swap(b0, i0);
        std::swap(b1, i1);
        if (b_rev) flip_tracks_axis(b0, b1);
        if (i_rev) flip_tracks_axis(i0, i1);
        if (vert) {
            c.area.x0 = b0; c.area.x1 = b1;
            c.area.y0 = i0; c.area.y1 = i1;
        } else {
            c.area.y0 = b0; c.area.y1 = b1;
            c.area.x0 = i0; c.area.x1 = i1;
        }
    }
    auto swap_edge_pair = [](GravityCssEdges& e, bool br, bool ir, bool v) noexcept {
        GravityCssLength& bs = v ? (br ? e.right : e.left) : (br ? e.bottom : e.top);
        GravityCssLength& be = v ? (br ? e.left : e.right) : (br ? e.top : e.bottom);
        GravityCssLength& is = v ? (ir ? e.bottom : e.top) : (ir ? e.right : e.left);
        GravityCssLength& ie = v ? (ir ? e.top : e.bottom) : (ir ? e.left : e.right);
        std::swap(bs, is);
        std::swap(be, ie);
    };
    swap_edge_pair(c.inset, b_rev, i_rev, vert);
    swap_edge_pair(c.margin, b_rev, i_rev, vert);
    std::swap(c.width, c.height);
    std::swap(c.min_width, c.min_height);
    std::swap(c.max_width, c.max_height);
    std::swap(c.anchor_sizes[0], c.anchor_sizes[1]);
    std::swap(c.has_align_self, c.has_justify_self);
    std::swap(c.align_self, c.justify_self);
    std::swap(c.align_self_flags, c.justify_self_flags);
}

} /* namespace */

bool gravity_css_resolve_position_area(const GravityStyleTree* tree,
                                       GravityNodeId node,
                                       GravityCssWritingMode cb_wm,
                                       GravityCssDirection cb_dir,
                                       GravityCssPositionAreaTracks* out_tracks) {
    if (out_tracks == nullptr) return false;
    *out_tracks = GravityCssPositionAreaTracks{false, 0U, kPosAreaTrackCount, 0U, kPosAreaTrackCount};
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || node >= tree->styles.size()) return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return false;
    const auto pait = xit->second.extra_ser_props.find("position-area");
    if (pait == xit->second.extra_ser_props.end() || pait->second.empty() ||
        pait->second == "none") {
        return false;
    }
    const GravityCssWritingMode self_wm =
        (node < tree->ext_styles.size()) ? tree->ext_styles[node].writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const GravityCssDirection self_dir = tree->styles[node].direction;
    return resolve_position_area_str(pait->second, cb_wm, cb_dir, self_wm, self_dir, *out_tracks);
}

size_t gravity_css_build_position_try_candidates(const GravityStyleTree* tree,
                                                 GravityNodeId node,
                                                 GravityCssWritingMode cb_wm,
                                                 GravityCssDirection cb_dir,
                                                 GravityCssPositionTryCandidate* out_candidates,
                                                 size_t max_candidates,
                                                 GravityCssPositionTryOrder* out_order) {
    if (out_order != nullptr) *out_order = GRAVITY_POS_TRY_ORDER_NORMAL;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || node >= tree->styles.size()) return 0U;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return 0U;

    const GravityComputedStyle& st = tree->styles[node];
    const GravityComputedStyleExt& ext =
        (node < tree->ext_styles.size()) ? tree->ext_styles[node] : tree->fallback_ext;
    const GravityCssWritingMode self_wm = ext.writing_mode;
    const GravityCssDirection self_dir = st.direction;
    const bool self_vert = pa_is_vertical_wm(self_wm);

    if (out_order != nullptr) {
        if (auto oit = xit->second.extra_ser_props.find("position-try-order");
            oit != xit->second.extra_ser_props.end()) {
            const std::string& ov = oit->second;
            /* CSS Anchor Positioning 1 §6.2 (CSSWG #12869): most-block-size / most-inline-size
             * resolve against the containing block's writing mode during candidate ordering. */
            if (ov == "most-width") *out_order = GRAVITY_POS_TRY_ORDER_MOST_WIDTH;
            else if (ov == "most-height") *out_order = GRAVITY_POS_TRY_ORDER_MOST_HEIGHT;
            else if (ov == "most-block-size") *out_order = GRAVITY_POS_TRY_ORDER_MOST_BLOCK_SIZE;
            else if (ov == "most-inline-size") *out_order = GRAVITY_POS_TRY_ORDER_MOST_INLINE_SIZE;
        }
    }

    const auto fbit = xit->second.extra_ser_props.find("position-try-fallbacks");
    if (fbit == xit->second.extra_ser_props.end() || fbit->second.empty() ||
        fbit->second == "none") {
        return 0U;
    }

    GravityCssPositionTryCandidate base{};
    base.inset = st.inset;
    base.margin = st.margin;
    base.width = st.width;
    base.height = st.height;
    base.min_width = st.min_width;
    base.max_width = st.max_width;
    base.min_height = st.min_height;
    base.max_height = st.max_height;
    base.has_align_self = st.has_align_self;
    base.align_self = st.align_self;
    base.align_self_flags = ext.align_self_flags;
    base.has_justify_self = ext.has_justify_self;
    base.justify_self = ext.justify_self;
    base.justify_self_flags = ext.justify_self_flags;
    std::memcpy(base.position_anchor, ext.position_anchor, sizeof(base.position_anchor));
    for (size_t k = 0U; k < 4U; ++k) base.anchor_insets[k] = ext.anchor_insets[k];
    for (size_t k = 0U; k < 2U; ++k) base.anchor_sizes[k] = ext.anchor_sizes[k];
    (void)gravity_css_resolve_position_area(tree, node, cb_wm, cb_dir, &base.area);

    GravityCssCalcContext cctx{};
    cctx.font_px = st.font_size_px;
    cctx.root_font_px = (tree->cached_root_font_px > 0.0F)
                            ? tree->cached_root_font_px
                            : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    cctx.viewport_width_px = (tree->cached_viewport_w > 0.0F)
                                 ? tree->cached_viewport_w
                                 : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    cctx.viewport_height_px = (tree->cached_viewport_h > 0.0F)
                                  ? tree->cached_viewport_h
                                  : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    cctx.zoom_scale = 1.0F;

    const bool cb_vert = pa_is_vertical_wm(cb_wm);
    const bool self_x_rev = pa_is_x_reversed(self_wm, self_dir);
    const bool self_y_rev = pa_is_y_reversed(self_wm, self_dir);

    auto apply_decl_to_cand = [&](GravityCssPositionTryCandidate& cand,
                                  const gravity::css_internal::Declaration& d) {
        using namespace gravity::css_internal;
        const std::string& p = d.name_lower;
        const std::vector<Token> toks = trim_ws_token_edges(d.value_tokens);
        if (toks.empty()) return;
        const bool is_reset =
            (toks.size() == 1U && toks[0].kind == TokenKind::Ident &&
             (ascii_lower(toks[0].text) == "initial" || ascii_lower(toks[0].text) == "unset" ||
              ascii_lower(toks[0].text) == "revert"));

        auto set_inset_side = [&](size_t idx, GravityCssLength& dst, const std::vector<Token>& vt) {
            if (vt.size() == 1U && vt[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(vt[0].text);
                if (lw == "auto" || lw == "initial" || lw == "unset" || lw == "revert") {
                    dst = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    cand.anchor_insets[idx] = GravityCssAnchorSpec{};
                    return;
                }
            }
            GravityCssAnchorSpec asp{};
            GravityCssLength fb{};
            bool has_fb = false;
            if (parse_anchor_function_tokens(vt, cctx, false, asp, fb, has_fb)) {
                cand.anchor_insets[idx] = asp;
                dst = has_fb ? fb : GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                return;
            }
            GravityCssLength len{};
            if (parse_length_from_tokens(vt, cctx, true, len)) {
                dst = len;
                cand.anchor_insets[idx] = GravityCssAnchorSpec{};
            }
        };
        auto set_margin_side = [&](GravityCssLength& dst, const std::vector<Token>& vt) {
            if (vt.size() == 1U && vt[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(vt[0].text);
                if (lw == "initial" || lw == "unset" || lw == "revert") {
                    dst = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
                    return;
                }
            }
            GravityCssLength len{};
            if (parse_length_from_tokens(vt, cctx, true, len)) dst = len;
        };
        auto set_size_prop = [&](int anchor_slot, GravityCssLength& dst,
                                 const std::vector<Token>& vt, bool reset_none) {
            if (vt.size() == 1U && vt[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(vt[0].text);
                if (lw == "initial" || lw == "unset" || lw == "revert") {
                    dst = GravityCssLength{reset_none ? GRAVITY_LEN_NONE : GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    if (anchor_slot >= 0) cand.anchor_sizes[anchor_slot] = GravityCssAnchorSpec{};
                    return;
                }
            }
            if (anchor_slot >= 0) {
                GravityCssAnchorSpec asp{};
                GravityCssLength fb{};
                bool has_fb = false;
                if (parse_anchor_function_tokens(vt, cctx, true, asp, fb, has_fb)) {
                    cand.anchor_sizes[anchor_slot] = asp;
                    dst = has_fb ? fb : GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    return;
                }
            }
            GravityCssLength len{};
            if (parse_length_from_tokens(vt, cctx, true, len)) {
                dst = len;
                if (anchor_slot >= 0) cand.anchor_sizes[anchor_slot] = GravityCssAnchorSpec{};
            }
        };

        if (p == "inset") {
            if (is_reset) {
                const GravityCssLength a{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                cand.inset = GravityCssEdges{a, a, a, a};
                for (size_t k = 0U; k < 4U; ++k) cand.anchor_insets[k] = GravityCssAnchorSpec{};
                return;
            }
            const auto parts = split_tokens_by_space(toks);
            if (parts.size() >= 1U && parts.size() <= 4U) {
                const auto& pt = parts[0];
                const auto& pr = (parts.size() >= 2U) ? parts[1] : parts[0];
                const auto& pb = (parts.size() >= 3U) ? parts[2] : parts[0];
                const auto& pl = (parts.size() >= 4U) ? parts[3] : pr;
                set_inset_side(0U, cand.inset.top, pt);
                set_inset_side(1U, cand.inset.right, pr);
                set_inset_side(2U, cand.inset.bottom, pb);
                set_inset_side(3U, cand.inset.left, pl);
            }
        } else if (p == "top") { set_inset_side(0U, cand.inset.top, toks); }
        else if (p == "right") { set_inset_side(1U, cand.inset.right, toks); }
        else if (p == "bottom") { set_inset_side(2U, cand.inset.bottom, toks); }
        else if (p == "left") { set_inset_side(3U, cand.inset.left, toks); }
        else if (p == "inset-block" || p == "inset-block-start" || p == "inset-block-end") {
            const size_t bs_idx = cb_vert ? (pa_is_x_reversed(cb_wm, cb_dir) ? 1U : 3U)
                                          : (pa_is_y_reversed(cb_wm, cb_dir) ? 2U : 0U);
            const size_t be_idx = (bs_idx + 2U) % 4U;
            auto side_ref = [&](size_t idx) -> GravityCssLength& {
                return (idx == 0U) ? cand.inset.top : (idx == 1U) ? cand.inset.right
                     : (idx == 2U) ? cand.inset.bottom : cand.inset.left;
            };
            if (p == "inset-block") {
                const auto parts = split_tokens_by_space(toks);
                if (!parts.empty() && parts.size() <= 2U) {
                    set_inset_side(bs_idx, side_ref(bs_idx), parts[0]);
                    set_inset_side(be_idx, side_ref(be_idx), parts.size() == 2U ? parts[1] : parts[0]);
                }
            } else if (p == "inset-block-start") { set_inset_side(bs_idx, side_ref(bs_idx), toks); }
            else { set_inset_side(be_idx, side_ref(be_idx), toks); }
        } else if (p == "inset-inline" || p == "inset-inline-start" || p == "inset-inline-end") {
            const size_t is_idx = cb_vert ? (pa_is_y_reversed(cb_wm, cb_dir) ? 2U : 0U)
                                          : (pa_is_x_reversed(cb_wm, cb_dir) ? 1U : 3U);
            const size_t ie_idx = (is_idx + 2U) % 4U;
            auto side_ref = [&](size_t idx) -> GravityCssLength& {
                return (idx == 0U) ? cand.inset.top : (idx == 1U) ? cand.inset.right
                     : (idx == 2U) ? cand.inset.bottom : cand.inset.left;
            };
            if (p == "inset-inline") {
                const auto parts = split_tokens_by_space(toks);
                if (!parts.empty() && parts.size() <= 2U) {
                    set_inset_side(is_idx, side_ref(is_idx), parts[0]);
                    set_inset_side(ie_idx, side_ref(ie_idx), parts.size() == 2U ? parts[1] : parts[0]);
                }
            } else if (p == "inset-inline-start") { set_inset_side(is_idx, side_ref(is_idx), toks); }
            else { set_inset_side(ie_idx, side_ref(ie_idx), toks); }
        } else if (p == "margin") {
            if (is_reset) {
                const GravityCssLength z{GRAVITY_LEN_PX, 0.0F, 0.0F};
                cand.margin = GravityCssEdges{z, z, z, z};
                return;
            }
            const auto parts = split_tokens_by_space(toks);
            if (parts.size() >= 1U && parts.size() <= 4U) {
                const auto& pt = parts[0];
                const auto& pr = (parts.size() >= 2U) ? parts[1] : parts[0];
                const auto& pb = (parts.size() >= 3U) ? parts[2] : parts[0];
                const auto& pl = (parts.size() >= 4U) ? parts[3] : pr;
                set_margin_side(cand.margin.top, pt);
                set_margin_side(cand.margin.right, pr);
                set_margin_side(cand.margin.bottom, pb);
                set_margin_side(cand.margin.left, pl);
            }
        } else if (p == "margin-top") { set_margin_side(cand.margin.top, toks); }
        else if (p == "margin-right") { set_margin_side(cand.margin.right, toks); }
        else if (p == "margin-bottom") { set_margin_side(cand.margin.bottom, toks); }
        else if (p == "margin-left") { set_margin_side(cand.margin.left, toks); }
        else if (p == "width") { set_size_prop(0, cand.width, toks, false); }
        else if (p == "height") { set_size_prop(1, cand.height, toks, false); }
        else if (p == "min-width") { set_size_prop(-1, cand.min_width, toks, false); }
        else if (p == "max-width") { set_size_prop(-1, cand.max_width, toks, true); }
        else if (p == "min-height") { set_size_prop(-1, cand.min_height, toks, false); }
        else if (p == "max-height") { set_size_prop(-1, cand.max_height, toks, true); }
        else if (p == "inline-size") {
            set_size_prop(self_vert ? 1 : 0, self_vert ? cand.height : cand.width, toks, false);
        } else if (p == "block-size") {
            set_size_prop(self_vert ? 0 : 1, self_vert ? cand.width : cand.height, toks, false);
        } else if (p == "align-self") {
            if (is_reset) {
                cand.has_align_self = false;
                cand.align_self = GRAVITY_ALIGN_STRETCH;
                cand.align_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
            } else {
                GravityCssAlign a = GRAVITY_ALIGN_STRETCH;
                uint8_t fl = GRAVITY_ALIGN_FLAG_NONE;
                if (parse_align_value(toks, GRAVITY_ALIGN_STRETCH, false, a, fl, true)) {
                    cand.has_align_self = ((fl & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
                    cand.align_self = a;
                    cand.align_self_flags = fl;
                }
            }
        } else if (p == "justify-self") {
            if (is_reset) {
                cand.has_justify_self = false;
                cand.justify_self = GRAVITY_ALIGN_STRETCH;
                cand.justify_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
            } else {
                GravityCssAlign a = GRAVITY_ALIGN_STRETCH;
                uint8_t fl = GRAVITY_ALIGN_FLAG_NONE;
                if (parse_align_value(toks, GRAVITY_ALIGN_STRETCH, true, a, fl, true)) {
                    cand.has_justify_self = ((fl & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
                    cand.justify_self = a;
                    cand.justify_self_flags = fl;
                }
            }
        } else if (p == "place-self") {
            if (is_reset) {
                cand.has_align_self = false;
                cand.align_self = GRAVITY_ALIGN_STRETCH;
                cand.align_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                cand.has_justify_self = false;
                cand.justify_self = GRAVITY_ALIGN_STRETCH;
                cand.justify_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
            } else {
                const auto parts = split_tokens_by_space(toks);
                if (!parts.empty() && parts.size() <= 2U) {
                    GravityCssAlign a = GRAVITY_ALIGN_STRETCH, j = GRAVITY_ALIGN_STRETCH;
                    uint8_t fa = 0U, fj = 0U;
                    if (parse_align_value(parts[0], GRAVITY_ALIGN_STRETCH, false, a, fa, true)) {
                        cand.has_align_self = ((fa & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
                        cand.align_self = a;
                        cand.align_self_flags = fa;
                    }
                    const auto& jp = (parts.size() == 2U) ? parts[1] : parts[0];
                    if (parse_align_value(jp, GRAVITY_ALIGN_STRETCH, true, j, fj, true)) {
                        cand.has_justify_self = ((fj & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
                        cand.justify_self = j;
                        cand.justify_self_flags = fj;
                    }
                }
            }
        } else if (p == "position-anchor") {
            if (is_reset || (toks.size() == 1U && toks[0].kind == TokenKind::Ident &&
                             ascii_lower(toks[0].text) == "auto")) {
                cand.position_anchor[0] = '\0';
            } else if (toks.size() == 1U && toks[0].kind == TokenKind::Ident &&
                       toks[0].text.starts_with("--")) {
                const size_t n = std::min(toks[0].text.size(),
                                          static_cast<size_t>(GRAVITY_CSS_ANCHOR_NAME_MAX - 1));
                std::memcpy(cand.position_anchor, toks[0].text.data(), n);
                cand.position_anchor[n] = '\0';
            }
        } else if (p == "position-area") {
            if (is_reset) {
                cand.area = GravityCssPositionAreaTracks{false, 0U, kPosAreaTrackCount, 0U, kPosAreaTrackCount};
            } else {
                const std::string raw = serialize_token_slice(toks, 0U, toks.size());
                (void)resolve_position_area_str(raw, cb_wm, cb_dir, self_wm, self_dir, cand.area);
            }
        }
        (void)self_x_rev;
        (void)self_y_rev;
    };

    size_t count = 0U;
    const std::string& fb_str = fbit->second;
    size_t pos = 0U;
    while (pos < fb_str.size() && (out_candidates == nullptr || count < max_candidates)) {
        const size_t comma = fb_str.find(',', pos);
        const std::string_view item_sv =
            (comma == std::string::npos) ? std::string_view(fb_str).substr(pos)
                                         : std::string_view(fb_str).substr(pos, comma - pos);
        pos = (comma == std::string::npos) ? fb_str.size() : (comma + 1U);

        std::vector<std::string> words;
        size_t wp = 0U;
        while (wp < item_sv.size()) {
            while (wp < item_sv.size() && (item_sv[wp] == ' ' || item_sv[wp] == '\t')) ++wp;
            const size_t ws = wp;
            while (wp < item_sv.size() && item_sv[wp] != ' ' && item_sv[wp] != '\t') ++wp;
            if (wp > ws) words.emplace_back(item_sv.substr(ws, wp - ws));
        }
        if (words.empty()) continue;

        GravityCssPositionTryCandidate cand = base;
        bool valid_option = true;
        GravityCssPositionAreaTracks direct_pa{};
        const bool is_tactic_or_name =
            words[0].starts_with("--") ||
            words[0] == "flip-block" || words[0] == "flip-inline" ||
            words[0] == "flip-start" || words[0] == "flip-x" || words[0] == "flip-y";
        if (!is_tactic_or_name &&
            resolve_position_area_str(item_sv, cb_wm, cb_dir, self_wm, self_dir, direct_pa)) {
            cand.area = direct_pa;
        } else {
            for (const std::string& w : words) {
                if (w.starts_with("--")) {
                    const auto rit = tree->position_try_rules.find(w);
                    if (rit == tree->position_try_rules.end()) {
                        valid_option = false;
                        break;
                    }
                    for (const auto& decl : rit->second.declarations) {
                        apply_decl_to_cand(cand, decl);
                    }
                } else if (w == "flip-x") {
                    apply_tactic_flip_x(cand, cb_vert);
                } else if (w == "flip-y") {
                    apply_tactic_flip_y(cand, cb_vert);
                } else if (w == "flip-block") {
                    if (cb_vert) apply_tactic_flip_x(cand, cb_vert);
                    else apply_tactic_flip_y(cand, cb_vert);
                } else if (w == "flip-inline") {
                    if (cb_vert) apply_tactic_flip_y(cand, cb_vert);
                    else apply_tactic_flip_x(cand, cb_vert);
                } else if (w == "flip-start") {
                    apply_tactic_flip_start(cand, cb_wm, cb_dir);
                } else {
                    valid_option = false;
                    break;
                }
            }
        }
        if (!valid_option) continue;
        if (out_candidates != nullptr) {
            out_candidates[count] = cand;
        }
        ++count;
    }
    return count;
}

bool gravity_css_display_is_flow_root_list_item(const GravityStyleTree* tree,
                                                GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return false;
    const auto dit = xit->second.extra_ser_props.find("display");
    if (dit == xit->second.extra_ser_props.end()) return false;
    return dit->second.find("flow-root") != std::string::npos &&
           dit->second.find("list-item") != std::string::npos;
}

bool gravity_css_display_is_inline_list_item(const GravityStyleTree* tree,
                                             GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return false;
    const auto dit = xit->second.extra_ser_props.find("display");
    if (dit == xit->second.extra_ser_props.end()) return false;
    return dit->second.rfind("inline ", 0U) == 0U &&
           dit->second.find("list-item") != std::string::npos;
}

bool gravity_css_display_is_legacy_webkit_box(const GravityStyleTree* tree,
                                              GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return false;
    const auto dit = xit->second.extra_ser_props.find("display");
    if (dit == xit->second.extra_ser_props.end()) return false;
    return dit->second == "-webkit-box" || dit->second == "-webkit-inline-box";
}

bool gravity_css_inline_border_left_em(const GravityStyleTree* tree,
                                       GravityNodeId node,
                                       float* out_em) {
    if (out_em != nullptr) *out_em = 0.0F;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return false;
    const auto bit = xit->second.extra_ser_props.find("inline-blw-em");
    if (bit == xit->second.extra_ser_props.end() || bit->second.empty()) return false;
    char* ep = nullptr;
    const double v = std::strtod(bit->second.c_str(), &ep);
    if (ep == bit->second.c_str() || !std::isfinite(v) || v < 0.0) return false;
    if (out_em != nullptr) *out_em = static_cast<float>(v);
    return true;
}

} /* extern "C" */

namespace {

constexpr uint8_t kAnchorPosVisAnchorsValid = 1U << 0;
constexpr uint8_t kAnchorPosVisAnchorsVisible = 1U << 1;
constexpr uint8_t kAnchorPosVisNoOverflow = 1U << 2;
constexpr uint8_t kAnchorPosVisExplicitAlways = 1U << 3;
constexpr uint8_t kAnchorPseudoBeforeKind = 1U;
constexpr uint8_t kAnchorPseudoAfterKind = 2U;

bool find_pseudo_winning_decl_tokens(const GravityStyleTree* tree,
                                     GravityNodeId host_node,
                                     uint8_t pseudo_kind,
                                     std::string_view prop_name,
                                     std::vector<gravity::css_internal::Token>& out_tokens) {
    out_tokens.clear();
    if (tree == nullptr || host_node == GRAVITY_NODE_INVALID) return false;
    std::string_view pfx;
    if (pseudo_kind == kAnchorPseudoBeforeKind) pfx = kDeferredBeforeDeclPrefix;
    else if (pseudo_kind == kAnchorPseudoAfterKind) pfx = kDeferredAfterDeclPrefix;
    else return false;
    const auto dit = tree->deferred_calcs.find(host_node);
    if (dit == tree->deferred_calcs.end()) return false;
    std::string key(pfx);
    key.append(prop_name);
    const auto pit = dit->second.find(key);
    if (pit == dit->second.end() || pit->second.tokens.empty()) return false;
    out_tokens = pit->second.tokens;
    return true;
}

bool comma_list_contains_ident(std::string_view list_sv, std::string_view needle) noexcept {
    size_t pos = 0U;
    while (pos < list_sv.size()) {
        const size_t comma = list_sv.find(',', pos);
        std::string_view item =
            (comma == std::string_view::npos) ? list_sv.substr(pos) : list_sv.substr(pos, comma - pos);
        pos = (comma == std::string_view::npos) ? list_sv.size() : (comma + 1U);
        while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.remove_prefix(1U);
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.remove_suffix(1U);
        if (item == needle) return true;
    }
    return false;
}

uint8_t parse_pos_vis_string(std::string_view sv) noexcept {
    uint8_t flags = 0U;
    size_t pos = 0U;
    while (pos < sv.size()) {
        while (pos < sv.size() && (sv[pos] == ' ' || sv[pos] == '\t')) ++pos;
        const size_t st = pos;
        while (pos < sv.size() && sv[pos] != ' ' && sv[pos] != '\t') ++pos;
        if (pos <= st) continue;
        const std::string lw = gravity::css_internal::ascii_lower(sv.substr(st, pos - st));
        if (lw == "always") return kAnchorPosVisExplicitAlways;
        if (lw == "anchors-valid" || lw == "anchor-valid") flags = static_cast<uint8_t>(flags | kAnchorPosVisAnchorsValid);
        else if (lw == "anchors-visible" || lw == "anchor-visible") flags = static_cast<uint8_t>(flags | kAnchorPosVisAnchorsVisible);
        else if (lw == "no-overflow") flags = static_cast<uint8_t>(flags | kAnchorPosVisNoOverflow);
    }
    return flags;
}

} /* namespace */

extern "C" {

bool gravity_css_pseudo_has_implicit_anchor(const GravityStyleTree* tree,
                                            GravityNodeId host_node,
                                            uint8_t pseudo_kind) {
    if (tree == nullptr || host_node == GRAVITY_NODE_INVALID || pseudo_kind == 0U) return false;
    std::vector<gravity::css_internal::Token> toks;
    if (!find_pseudo_winning_decl_tokens(tree, host_node, pseudo_kind, "position-anchor", toks)) {
        return true; /* initial value is auto -> implicit anchor is originating element */
    }
    return gravity::css_internal::is_keyword_token(toks, "auto") ||
           gravity::css_internal::is_keyword_token(toks, "normal");
}

bool gravity_css_box_has_anchor_name(const GravityStyleTree* tree,
                                     GravityNodeId node,
                                     uint8_t pseudo_kind,
                                     const char* name) {
    if (tree == nullptr || name == nullptr || name[0] == '\0' || node == GRAVITY_NODE_INVALID) {
        return false;
    }
    const std::string_view needle(name);
    if (pseudo_kind != 0U) {
        const GravityComputedStyleExt* pex =
            (pseudo_kind == kAnchorPseudoBeforeKind)
                ? gravity_css_before_style_ext_for_node(tree, node)
                : (pseudo_kind == kAnchorPseudoAfterKind)
                      ? gravity_css_after_style_ext_for_node(tree, node)
                      : nullptr;
        if (pex != nullptr && pex->anchor_name[0] != '\0' && std::string_view(pex->anchor_name) == needle) {
            return true;
        }
        std::vector<gravity::css_internal::Token> toks;
        if (find_pseudo_winning_decl_tokens(tree, node, pseudo_kind, "anchor-name", toks)) {
            const std::string raw = gravity::css_internal::serialize_token_slice(toks, 0U, toks.size());
            return comma_list_contains_ident(raw, needle);
        }
        return false;
    }
    if (node < tree->ext_styles.size() && tree->ext_styles[node].anchor_name[0] != '\0' &&
        std::string_view(tree->ext_styles[node].anchor_name) == needle) {
        return true;
    }
    const auto xit = tree->extra_css_values.find(node);
    if (xit != tree->extra_css_values.end()) {
        const auto ait = xit->second.extra_ser_props.find("anchor-name");
        if (ait != xit->second.extra_ser_props.end() && ait->second != "none") {
            return comma_list_contains_ident(ait->second, needle);
        }
    }
    return false;
}

bool gravity_css_box_has_anchor_scope_name(const GravityStyleTree* tree,
                                           GravityNodeId node,
                                           uint8_t pseudo_kind,
                                           const char* name,
                                           bool* out_scope_all) {
    if (out_scope_all != nullptr) *out_scope_all = false;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    if (pseudo_kind != 0U) {
        const GravityComputedStyleExt* pex =
            (pseudo_kind == kAnchorPseudoBeforeKind)
                ? gravity_css_before_style_ext_for_node(tree, node)
                : (pseudo_kind == kAnchorPseudoAfterKind)
                      ? gravity_css_after_style_ext_for_node(tree, node)
                      : nullptr;
        if (pex == nullptr) return false;
        if (pex->anchor_scope_all) {
            if (out_scope_all != nullptr) *out_scope_all = true;
            return true;
        }
        if (name == nullptr || name[0] == '\0') return false;
        return pex->anchor_scope[0] != '\0' && comma_list_contains_ident(pex->anchor_scope, name);
    }
    if (node < tree->ext_styles.size() && tree->ext_styles[node].anchor_scope_all) {
        if (out_scope_all != nullptr) *out_scope_all = true;
        return true;
    }
    if (name == nullptr || name[0] == '\0') return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit != tree->extra_css_values.end()) {
        const auto sit = xit->second.extra_ser_props.find("anchor-scope");
        if (sit != xit->second.extra_ser_props.end()) {
            if (sit->second == "all") {
                if (out_scope_all != nullptr) *out_scope_all = true;
                return true;
            }
            if (sit->second != "none") {
                return comma_list_contains_ident(sit->second, name);
            }
        }
    }
    if (node < tree->ext_styles.size() && tree->ext_styles[node].anchor_scope[0] != '\0') {
        return comma_list_contains_ident(tree->ext_styles[node].anchor_scope, name);
    }
    return false;
}

uint8_t gravity_css_position_visibility_flags(const GravityStyleTree* tree,
                                              GravityNodeId node,
                                              uint8_t pseudo_kind) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return 0U;
    if (pseudo_kind != 0U) {
        std::vector<gravity::css_internal::Token> toks;
        if (!find_pseudo_winning_decl_tokens(tree, node, pseudo_kind, "position-visibility", toks)) {
            return 0U;
        }
        const std::string raw = gravity::css_internal::serialize_token_slice(toks, 0U, toks.size());
        return parse_pos_vis_string(raw);
    }
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return 0U;
    const auto pit = xit->second.extra_ser_props.find("position-visibility");
    if (pit == xit->second.extra_ser_props.end()) return 0U;
    return parse_pos_vis_string(pit->second);
}

bool gravity_css_resolve_pseudo_position_area(const GravityStyleTree* tree,
                                              GravityNodeId host_node,
                                              uint8_t pseudo_kind,
                                              GravityCssWritingMode cb_wm,
                                              GravityCssDirection cb_dir,
                                              GravityCssPositionAreaTracks* out_tracks) {
    if (out_tracks == nullptr) return false;
    *out_tracks = GravityCssPositionAreaTracks{false, 0U, kPosAreaTrackCount, 0U, kPosAreaTrackCount};
    if (tree == nullptr || host_node == GRAVITY_NODE_INVALID || pseudo_kind == 0U) return false;
    std::vector<gravity::css_internal::Token> toks;
    if (!find_pseudo_winning_decl_tokens(tree, host_node, pseudo_kind, "position-area", toks)) {
        return false;
    }
    const std::string raw = gravity::css_internal::serialize_token_slice(toks, 0U, toks.size());
    const GravityComputedStyle* pst =
        (pseudo_kind == kAnchorPseudoBeforeKind && host_node < tree->before_styles.size())
            ? &tree->before_styles[host_node]
            : (pseudo_kind == kAnchorPseudoAfterKind && host_node < tree->after_styles.size())
                  ? &tree->after_styles[host_node]
                  : nullptr;
    const GravityComputedStyleExt* pex =
        (pseudo_kind == kAnchorPseudoBeforeKind)
            ? gravity_css_before_style_ext_for_node(tree, host_node)
            : (pseudo_kind == kAnchorPseudoAfterKind)
                  ? gravity_css_after_style_ext_for_node(tree, host_node)
                  : nullptr;
    const GravityCssWritingMode self_wm =
        (pex != nullptr) ? pex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const GravityCssDirection self_dir =
        (pst != nullptr) ? pst->direction : GRAVITY_DIRECTION_LTR;
    return resolve_position_area_str(raw, cb_wm, cb_dir, self_wm, self_dir, *out_tracks);
}

bool gravity_css_eval_anchor_math_prop(const GravityStyleTree* tree,
                                       GravityNodeId node,
                                       uint8_t pseudo_kind,
                                       const char* prop_name,
                                       float cb_basis_px,
                                       float font_px,
                                       bool (*resolve_cb)(void*, bool, const GravityCssAnchorSpec*, float*),
                                       void* user_ctx,
                                       float* out_px,
                                       bool* out_has_anchor_expr,
                                       bool* out_used_default_anchor) {
    using namespace gravity::css_internal;
    if (out_px != nullptr) *out_px = 0.0F;
    if (out_has_anchor_expr != nullptr) *out_has_anchor_expr = false;
    if (out_used_default_anchor != nullptr) *out_used_default_anchor = false;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || prop_name == nullptr ||
        resolve_cb == nullptr || out_px == nullptr) {
        return false;
    }

    const std::string_view prop_sv(prop_name);
    const bool is_inset_prop =
        (prop_sv == "top" || prop_sv == "right" || prop_sv == "bottom" || prop_sv == "left");
    const bool is_size_prop =
        (prop_sv == "width" || prop_sv == "height" || prop_sv == "min-width" ||
         prop_sv == "max-width" || prop_sv == "min-height" || prop_sv == "max-height");
    if (!is_inset_prop && !is_size_prop) return false;

    std::vector<Token> src_toks;
    GravityCssCalcContext eval_ctx{};
    CssFontMetricHint metric_hint{};

    if (pseudo_kind == 0U) {
        const auto dit = tree->deferred_calcs.find(node);
        if (dit == tree->deferred_calcs.end()) return false;
        const auto pit = dit->second.find(std::string(prop_sv));
        if (pit == dit->second.end()) return false;
        src_toks = pit->second.tokens;
        eval_ctx = pit->second.ctx;
        metric_hint = pit->second.metric_hint;
    } else {
        if (!find_pseudo_winning_decl_tokens(tree, node, pseudo_kind, prop_sv, src_toks)) {
            return false;
        }
        eval_ctx.font_px = (font_px > 0.0F) ? font_px : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        eval_ctx.root_font_px = (tree->cached_root_font_px > 0.0F)
                                    ? tree->cached_root_font_px
                                    : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        eval_ctx.viewport_width_px = (tree->cached_viewport_w > 0.0F)
                                         ? tree->cached_viewport_w
                                         : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        eval_ctx.viewport_height_px = (tree->cached_viewport_h > 0.0F)
                                          ? tree->cached_viewport_h
                                          : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        eval_ctx.zoom_scale = 1.0F;
    }

    if (!tokens_contain_anchor_fn(src_toks, is_inset_prop, is_size_prop)) {
        return false;
    }
    if (out_has_anchor_expr != nullptr) *out_has_anchor_expr = true;
    eval_ctx.percentage_basis_px = cb_basis_px;

    std::vector<Token> sub_toks;
    sub_toks.reserve(src_toks.size());
    for (size_t i = 0U; i < src_toks.size(); ++i) {
        const Token& tk = src_toks[i];
        if (tk.kind == TokenKind::Function) {
            const std::string fn = ascii_lower(tk.text);
            const bool is_anc = (fn == "anchor" && is_inset_prop);
            const bool is_asz = (fn == "anchor-size" && is_size_prop);
            if (is_anc || is_asz) {
                size_t depth = 1U;
                size_t j = i + 1U;
                while (j < src_toks.size() && depth > 0U) {
                    if (src_toks[j].kind == TokenKind::Function || src_toks[j].kind == TokenKind::LeftParen) {
                        ++depth;
                    } else if (src_toks[j].kind == TokenKind::RightParen) {
                        --depth;
                        if (depth == 0U) break;
                    }
                    ++j;
                }
                if (j >= src_toks.size() || depth != 0U) return false;
                const std::vector<Token> fn_slice(src_toks.begin() + static_cast<ptrdiff_t>(i),
                                                  src_toks.begin() + static_cast<ptrdiff_t>(j + 1U));
                GravityCssAnchorSpec spec{};
                GravityCssLength fb_len{};
                bool has_fb = false;
                if (!parse_anchor_function_tokens(fn_slice, eval_ctx, is_asz, spec, fb_len, has_fb)) {
                    return false;
                }
                if (spec.target_name[0] == '\0' && out_used_default_anchor != nullptr) {
                    *out_used_default_anchor = true;
                }
                float resolved_px = 0.0F;
                if (!resolve_cb(user_ctx, is_asz, &spec, &resolved_px)) {
                    if (!has_fb) return false;
                    if (fb_len.unit == GRAVITY_LEN_PX) {
                        resolved_px = fb_len.value;
                    } else if (fb_len.unit == GRAVITY_LEN_PERCENT) {
                        resolved_px = cb_basis_px * (fb_len.value / kCssPercentDenominator);
                    } else if (fb_len.unit == GRAVITY_LEN_CALC) {
                        resolved_px = fb_len.value + cb_basis_px * (fb_len.percent / kCssPercentDenominator);
                    } else {
                        return false;
                    }
                }
                if (!std::isfinite(resolved_px)) return false;
                sub_toks.push_back(Token{TokenKind::Dimension, {}, "px",
                                         static_cast<double>(resolved_px), false, false, '\0'});
                i = j;
                continue;
            }
        }
        sub_toks.push_back(tk);
    }

    if (sub_toks.empty()) return false;
    GravityCssLength eval_len{};
    if (!evaluate_calc_token_range(sub_toks, 0U, sub_toks.size() - 1U, eval_ctx, eval_len,
                                   &metric_hint)) {
        return false;
    }
    float final_px = 0.0F;
    if (eval_len.unit == GRAVITY_LEN_PX) {
        final_px = eval_len.value;
    } else if (eval_len.unit == GRAVITY_LEN_PERCENT) {
        final_px = cb_basis_px * (eval_len.value / kCssPercentDenominator);
    } else if (eval_len.unit == GRAVITY_LEN_CALC) {
        final_px = eval_len.value + cb_basis_px * (eval_len.percent / kCssPercentDenominator);
    } else {
        return false;
    }
    if (!std::isfinite(final_px)) return false;
    if (is_size_prop && final_px < 0.0F) final_px = 0.0F;
    *out_px = final_px;
    return true;
}

bool gravity_css_eval_pseudo_quote_content(const GravityStyleTree* tree,
                                           const GravityDocument* doc,
                                           GravityNodeId node,
                                           uint8_t pseudo_kind,
                                           int quote_depth,
                                           int* out_depth_delta,
                                           char* out_buf,
                                           size_t out_cap,
                                           size_t* out_len) {
    using namespace gravity::css_internal;
    if (out_depth_delta != nullptr) *out_depth_delta = 0;
    if (out_len != nullptr) *out_len = 0U;
    if (tree == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID) return false;
    if (pseudo_kind != kAnchorPseudoBeforeKind && pseudo_kind != kAnchorPseudoAfterKind) {
        return false;
    }

    std::vector<Token> ctoks;
    const bool has_explicit_content =
        find_pseudo_winning_decl_tokens(tree, node, pseudo_kind, "content", ctoks);
    bool is_q_default = false;
    if (!has_explicit_content) {
        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, node);
        if (tsp.data == nullptr || tsp.length != 1U ||
            (tsp.data[0] != 'q' && tsp.data[0] != 'Q')) {
            return false;
        }
        is_q_default = true;
    } else {
        bool has_quote_kw = false;
        for (const Token& tk : ctoks) {
            if (tk.kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(tk.text);
                if (lw == "open-quote" || lw == "close-quote" ||
                    lw == "no-open-quote" || lw == "no-close-quote") {
                    has_quote_kw = true;
                    break;
                }
            }
        }
        if (!has_quote_kw) return false;
    }

    /* CSS Generated Content 3 §4.1: parse inherited 'quotes' property string pairs. */
    bool quotes_none = false;
    std::vector<std::pair<std::string, std::string>> pairs;
    if (const auto xit = tree->extra_css_values.find(node); xit != tree->extra_css_values.end()) {
        if (const auto qit = xit->second.extra_inh_props.find("quotes");
            qit != xit->second.extra_inh_props.end() && !qit->second.empty()) {
            const std::string qlow = ascii_lower(qit->second);
            if (qlow == "none") {
                quotes_none = true;
            } else if (qlow != "auto") {
                std::vector<std::string> strs;
                const std::string& qs = qit->second;
                size_t p = 0U;
                while (p < qs.size()) {
                    while (p < qs.size() && (qs[p] == ' ' || qs[p] == '\t' || qs[p] == '\n' || qs[p] == '\r')) {
                        ++p;
                    }
                    if (p >= qs.size()) break;
                    const char delim = qs[p];
                    if (delim != '"' && delim != '\'') break;
                    ++p;
                    std::string val;
                    while (p < qs.size() && qs[p] != delim) {
                        if (qs[p] == '\\' && p + 1U < qs.size()) {
                            ++p;
                            val.push_back(qs[p]);
                        } else {
                            val.push_back(qs[p]);
                        }
                        ++p;
                    }
                    if (p < qs.size() && qs[p] == delim) ++p;
                    strs.push_back(std::move(val));
                }
                if (strs.size() >= 2U && (strs.size() % 2U) == 0U) {
                    for (size_t i = 0U; i < strs.size(); i += 2U) {
                        pairs.emplace_back(std::move(strs[i]), std::move(strs[i + 1U]));
                    }
                }
            }
        }
    }
    if (!quotes_none && pairs.empty()) {
        /* Default typographic double/single curly quotation marks (HTML §15.3.4). */
        pairs.emplace_back("\xE2\x80\x9C", "\xE2\x80\x9D");
        pairs.emplace_back("\xE2\x80\x98", "\xE2\x80\x99");
    }

    int cur_depth = std::max(0, quote_depth);
    std::string result;
    auto emit_open = [&](bool visible) {
        if (visible && !quotes_none && !pairs.empty()) {
            const size_t idx = std::min(static_cast<size_t>(cur_depth), pairs.size() - 1U);
            result.append(pairs[idx].first);
        }
        ++cur_depth;
    };
    auto emit_close = [&](bool visible) {
        const int use_depth = std::max(0, cur_depth - 1);
        if (visible && !quotes_none && !pairs.empty()) {
            const size_t idx = std::min(static_cast<size_t>(use_depth), pairs.size() - 1U);
            result.append(pairs[idx].second);
        }
        if (cur_depth > 0) --cur_depth;
    };

    if (is_q_default) {
        if (pseudo_kind == kAnchorPseudoBeforeKind) emit_open(true);
        else emit_close(true);
    } else {
        for (const Token& tk : ctoks) {
            if (tk.kind == TokenKind::String) {
                result.append(tk.text);
            } else if (tk.kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(tk.text);
                if (lw == "open-quote") emit_open(true);
                else if (lw == "close-quote") emit_close(true);
                else if (lw == "no-open-quote") emit_open(false);
                else if (lw == "no-close-quote") emit_close(false);
            }
        }
    }

    if (out_depth_delta != nullptr) *out_depth_delta = cur_depth - std::max(0, quote_depth);
    if (out_len != nullptr) *out_len = result.size();
    if (out_buf != nullptr && out_cap > 0U && !result.empty()) {
        const size_t ncopy = std::min(result.size(), out_cap);
        std::memcpy(out_buf, result.data(), ncopy);
    }
    return true;
}

void gravity_css_eval_scoped_counters_for_doc(
    const GravityStyleTree* tree,
    const GravityDocument* doc,
    void (*emit_cb)(void* ctx, GravityNodeId node, uint8_t pseudo_kind, const char* text, size_t len),
    void* user_ctx) {
    using namespace gravity::css_internal;
    if (tree == nullptr || doc == nullptr || emit_cb == nullptr) {
        return;
    }

    struct ScopedCounterEntry {
        int32_t value = 0;
        size_t owner_parent_depth = 0U;
        int32_t list_step = 1;
    };
    using ScopedCounterMap = std::unordered_map<std::string, std::vector<ScopedCounterEntry>>;

    static constexpr int32_t kDefaultResetVal = 0;
    static constexpr int32_t kDefaultSetVal = 0;
    static constexpr int32_t kDefaultIncrementVal = 1;
    static constexpr int32_t kDlzSingleDigitMax = 10;
    static constexpr int32_t kMaxRomanNum = 3999;
    static constexpr uint32_t kAlphaRadix = 26U;
    static constexpr size_t kRomanTableLen = 13U;
    static constexpr uint32_t kRomanVals[kRomanTableLen] = {
        1000U, 900U, 500U, 400U, 100U, 90U, 50U, 40U, 10U, 9U, 5U, 4U, 1U};
    static constexpr const char* kRomanUp[kRomanTableLen] = {
        "M", "CM", "D", "CD", "C", "XC", "L", "XL", "X", "IX", "V", "IV", "I"};
    static constexpr const char* kRomanLo[kRomanTableLen] = {
        "m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i"};
    static constexpr int64_t kMaxAttrOrdinal = 1000000000LL;
    static constexpr int64_t kDecimalRadix = 10LL;

    auto format_ctr = [&](int32_t val, std::string_view style_kw) -> std::string {
        const std::string lw = ascii_lower(style_kw);
        if (lw == "none") return {};
        if (lw == "decimal-leading-zero") {
            if (val >= 0 && val < kDlzSingleDigitMax) return "0" + std::to_string(val);
            if (val > -kDlzSingleDigitMax && val < 0) return "-0" + std::to_string(-val);
            return std::to_string(val);
        }
        if (lw == "lower-alpha" || lw == "lower-latin" || lw == "upper-alpha" || lw == "upper-latin") {
            if (val <= 0) return std::to_string(val);
            const bool up = (lw[0] == 'u');
            uint32_t num = static_cast<uint32_t>(val);
            std::string res;
            while (num > 0U) {
                --num;
                res.push_back(static_cast<char>((up ? 'A' : 'a') + (num % kAlphaRadix)));
                num /= kAlphaRadix;
            }
            std::reverse(res.begin(), res.end());
            return res;
        }
        if (lw == "lower-roman" || lw == "upper-roman") {
            if (val <= 0 || val > kMaxRomanNum) return std::to_string(val);
            const bool up = (lw[0] == 'u');
            uint32_t num = static_cast<uint32_t>(val);
            std::string res;
            for (size_t ri = 0U; ri < kRomanTableLen; ++ri) {
                while (num >= kRomanVals[ri]) {
                    res.append(up ? kRomanUp[ri] : kRomanLo[ri]);
                    num -= kRomanVals[ri];
                }
            }
            return res;
        }
        return std::to_string(val);
    };

    auto parse_ctr_pairs = [](const std::vector<Token>& toks,
                              int32_t def_val) -> std::vector<std::pair<std::string, int32_t>> {
        std::vector<std::pair<std::string, int32_t>> out;
        std::vector<Token> sig;
        for (const Token& tk : toks) {
            if (tk.kind != TokenKind::Whitespace) sig.push_back(tk);
        }
        if (sig.size() == 1U && sig[0].kind == TokenKind::Ident && ascii_lower(sig[0].text) == "none") {
            return out;
        }
        for (size_t i = 0U; i < sig.size(); ++i) {
            if (sig[i].kind != TokenKind::Ident) continue;
            std::string nm = sig[i].text;
            int32_t val = def_val;
            if (i + 1U < sig.size() && sig[i + 1U].kind == TokenKind::Number) {
                const double dv = sig[i + 1U].number_value;
                if (std::isfinite(dv) && std::fabs(dv - std::round(dv)) <= kCssIntTolerance) {
                    val = static_cast<int32_t>(std::clamp(std::round(dv), static_cast<double>(INT32_MIN),
                                                          static_cast<double>(INT32_MAX)));
                    ++i;
                }
            }
            out.emplace_back(std::move(nm), val);
        }
        return out;
    };

    auto get_elem_decl = [&](GravityNodeId node,
                             PseudoElementKind pk,
                             std::string_view prop_name,
                             std::vector<Token>& out_toks) -> bool {
        out_toks.clear();
        std::string_view pfx;
        if (pk == PseudoElementKind::None) pfx = kDeferredElemDeclPrefix;
        else if (pk == PseudoElementKind::Before) pfx = kDeferredBeforeDeclPrefix;
        else if (pk == PseudoElementKind::After) pfx = kDeferredAfterDeclPrefix;
        else return false;
        const auto dit = tree->deferred_calcs.find(node);
        if (dit == tree->deferred_calcs.end()) return false;
        std::string key(pfx);
        key.append(prop_name);
        const auto pit = dit->second.find(key);
        if (pit == dit->second.end() || pit->second.tokens.empty()) return false;
        out_toks = pit->second.tokens;
        return true;
    };

    auto apply_ctr_reset = [](ScopedCounterMap& ctrs, const std::string& nm, int32_t val,
                              size_t p_depth, int32_t step = 1) {
        auto& vec = ctrs[nm];
        if (!vec.empty() && vec.back().owner_parent_depth == p_depth) {
            vec.back().value = val;
            vec.back().list_step = step;
        } else {
            vec.push_back(ScopedCounterEntry{val, p_depth, step});
        }
    };
    auto apply_ctr_set = [](ScopedCounterMap& ctrs, const std::string& nm, int32_t val,
                            size_t p_depth, size_t barrier) {
        auto& vec = ctrs[nm];
        if (!vec.empty() && vec.back().owner_parent_depth >= barrier) {
            vec.back().value = val;
        } else {
            vec.push_back(ScopedCounterEntry{val, p_depth, 1});
        }
    };
    auto apply_ctr_inc = [](ScopedCounterMap& ctrs, const std::string& nm, int32_t inc,
                            size_t p_depth, size_t barrier) {
        auto& vec = ctrs[nm];
        if (!vec.empty() && vec.back().owner_parent_depth >= barrier) {
            const int64_t sum =
                static_cast<int64_t>(vec.back().value) + static_cast<int64_t>(inc);
            vec.back().value = static_cast<int32_t>(std::clamp(
                sum, static_cast<int64_t>(INT32_MIN), static_cast<int64_t>(INT32_MAX)));
        } else {
            vec.push_back(ScopedCounterEntry{inc, p_depth, 1});
        }
    };

    auto parse_int_attr = [](std::string_view sv, int32_t& out) noexcept -> bool {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\n' || sv.front() == '\r')) {
            sv.remove_prefix(1U);
        }
        if (sv.empty()) return false;
        bool neg = false;
        if (sv.front() == '-') { neg = true; sv.remove_prefix(1U); }
        else if (sv.front() == '+') { sv.remove_prefix(1U); }
        if (sv.empty() || sv.front() < '0' || sv.front() > '9') return false;
        int64_t acc = 0;
        for (const char c : sv) {
            if (c < '0' || c > '9') break;
            acc = acc * kDecimalRadix + static_cast<int64_t>(c - '0');
            if (acc > kMaxAttrOrdinal) { acc = kMaxAttrOrdinal; break; }
        }
        out = static_cast<int32_t>(neg ? -acc : acc);
        return true;
    };

    auto get_attr_ci = [&](GravityNodeId node, std::string_view name, std::string_view& out_v) noexcept -> bool {
        const size_t n = gravity_dom_element_attr_count(doc, node);
        for (size_t i = 0U; i < n; ++i) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, node, i, &av) && av.name_str.data != nullptr &&
                av.name_str.length == name.size() &&
                ascii_lower(std::string_view(av.name_str.data, av.name_str.length)) == name) {
                out_v = (av.value.data != nullptr) ? std::string_view(av.value.data, av.value.length)
                                                   : std::string_view{};
                return true;
            }
        }
        return false;
    };

    auto eval_pseudo_ctr_content = [&](GravityNodeId node,
                                       uint8_t pk_u8,
                                       const ScopedCounterMap& ctrs,
                                       std::string& out_text) -> bool {
        const PseudoElementKind pk = (pk_u8 == kAnchorPseudoBeforeKind)
                                         ? PseudoElementKind::Before
                                         : PseudoElementKind::After;
        std::vector<Token> ctoks;
        if (!get_elem_decl(node, pk, "content", ctoks)) return false;
        bool has_ctr_fn = false;
        for (const Token& tk : ctoks) {
            if (tk.kind == TokenKind::Function) {
                const std::string fn = ascii_lower(tk.text);
                if (fn == "counter" || fn == "counters") {
                    has_ctr_fn = true;
                    break;
                }
            }
        }
        if (!has_ctr_fn) return false;
        out_text.clear();
        for (size_t i = 0U; i < ctoks.size(); ++i) {
            const Token& tk = ctoks[i];
            if (tk.kind == TokenKind::String) {
                out_text.append(tk.text);
                continue;
            }
            if (tk.kind != TokenKind::Function) continue;
            const std::string fn = ascii_lower(tk.text);
            size_t close_i = i + 1U;
            size_t pd = 1U;
            while (close_i < ctoks.size() && pd > 0U) {
                if (ctoks[close_i].kind == TokenKind::Function ||
                    ctoks[close_i].kind == TokenKind::LeftParen) {
                    ++pd;
                } else if (ctoks[close_i].kind == TokenKind::RightParen) {
                    --pd;
                    if (pd == 0U) break;
                }
                ++close_i;
            }
            std::vector<Token> arg_toks;
            if (close_i < ctoks.size()) {
                arg_toks.assign(ctoks.begin() + static_cast<ptrdiff_t>(i + 1U),
                                ctoks.begin() + static_cast<ptrdiff_t>(close_i));
                i = close_i;
            }
            const auto args = split_tokens_by_comma(arg_toks);
            if (fn == "counter" && !args.empty()) {
                const std::string cname = serialize_token_slice(args[0], 0U, args[0].size());
                const std::string cstyle =
                    (args.size() >= 2U) ? ident_lower(args[1]) : std::string("decimal");
                int32_t cv = 0;
                if (auto cit = ctrs.find(cname); cit != ctrs.end() && !cit->second.empty()) {
                    cv = cit->second.back().value;
                }
                out_text.append(format_ctr(cv, cstyle));
            } else if (fn == "counters" && args.size() >= 2U) {
                const std::string cname = serialize_token_slice(args[0], 0U, args[0].size());
                std::string sep;
                for (const Token& st : args[1]) {
                    if (st.kind == TokenKind::String) { sep = st.text; break; }
                }
                static constexpr size_t kCountersStyleArgCount = 3U;
                const std::string cstyle =
                    (args.size() >= kCountersStyleArgCount) ? ident_lower(args[2]) : std::string("decimal");
                if (auto cit = ctrs.find(cname); cit != ctrs.end() && !cit->second.empty()) {
                    for (size_t ci = 0U; ci < cit->second.size(); ++ci) {
                        if (ci > 0U) out_text.append(sep);
                        out_text.append(format_ctr(cit->second[ci].value, cstyle));
                    }
                } else {
                    out_text.append(format_ctr(0, cstyle));
                }
            }
        }
        return true;
    };

    auto apply_node_counter_props = [&](GravityNodeId node,
                                        PseudoElementKind pk,
                                        size_t p_depth,
                                        size_t barrier,
                                        ScopedCounterMap& ctrs) {
        std::vector<Token> toks;
        if (get_elem_decl(node, pk, "counter-reset", toks)) {
            for (const auto& [nm, v] : parse_ctr_pairs(toks, kDefaultResetVal)) {
                apply_ctr_reset(ctrs, nm, v, p_depth);
            }
        }
        if (get_elem_decl(node, pk, "counter-set", toks)) {
            for (const auto& [nm, v] : parse_ctr_pairs(toks, kDefaultSetVal)) {
                apply_ctr_set(ctrs, nm, v, p_depth, barrier);
            }
        }
        if (get_elem_decl(node, pk, "counter-increment", toks)) {
            for (const auto& [nm, inc] : parse_ctr_pairs(toks, kDefaultIncrementVal)) {
                apply_ctr_inc(ctrs, nm, inc, p_depth, barrier);
            }
        }
    };

    ScopedCounterMap ctrs;
    std::vector<size_t> barrier_stack{0U};

    struct WalkFrame {
        GravityNodeId node = GRAVITY_NODE_INVALID;
        size_t depth = 0U;
        bool exiting = false;
        bool pushed_barrier = false;
    };

    const GravityNodeId root_n = gravity_document_element(doc);
    if (root_n == GRAVITY_NODE_INVALID) return;

    std::vector<WalkFrame> stk;
    stk.push_back(WalkFrame{root_n, 1U, false, false});
    while (!stk.empty()) {
        const WalkFrame fr = stk.back();
        stk.pop_back();
        if (fr.exiting) {
            /* Evaluate ::after inside element's subtree before popping subtree counters. */
            const size_t sub_bar = barrier_stack.back();
            const GravityComputedStyle* af_st = gravity_css_after_style_for_node(tree, fr.node, nullptr);
            if (af_st != nullptr && af_st->display != GRAVITY_DISPLAY_NONE) {
                apply_node_counter_props(fr.node, PseudoElementKind::After, fr.depth, sub_bar, ctrs);
                std::string af_txt;
                if (eval_pseudo_ctr_content(fr.node, kAnchorPseudoAfterKind, ctrs, af_txt)) {
                    emit_cb(user_ctx, fr.node, kAnchorPseudoAfterKind, af_txt.data(), af_txt.size());
                }
            }
            for (auto& [nm, vec] : ctrs) {
                (void)nm;
                while (!vec.empty() && vec.back().owner_parent_depth >= fr.depth) {
                    vec.pop_back();
                }
            }
            if (fr.pushed_barrier && barrier_stack.size() > 1U) {
                barrier_stack.pop_back();
            }
            continue;
        }
        if (gravity_dom_node_kind(doc, fr.node) != GRAVITY_NODE_ELEMENT) continue;
        const GravityComputedStyle* st = gravity_css_style_for_node(tree, fr.node);
        if (st == nullptr || st->display == GRAVITY_DISPLAY_NONE) continue;
        const GravityComputedStyleExt* ex = gravity_css_style_ext_for_node(tree, fr.node);
        /* CSS Contain 2 §3.3: style containment does not apply to display: contents elements. */
        const bool is_style_c = (st->display != GRAVITY_DISPLAY_CONTENTS && ex != nullptr &&
                                 (ex->contain_flags & GRAVITY_CONTAIN_STYLE) != 0U);
        const size_t p_depth = (fr.depth > 0U) ? (fr.depth - 1U) : 0U;
        const size_t cur_bar = barrier_stack.back();

        /* Implicit HTML list-item counter operations (CSS Lists 3 §4 / HTML §4.4.5). */
        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, fr.node);
        const std::string tag_l =
            (tsp.data != nullptr) ? ascii_lower(std::string_view(tsp.data, tsp.length)) : std::string{};
        if (st->display == GRAVITY_DISPLAY_LIST_ITEM) {
            std::string_view val_sv;
            int32_t expl_val = 0;
            if (tag_l == "li" && get_attr_ci(fr.node, "value", val_sv) && parse_int_attr(val_sv, expl_val)) {
                apply_ctr_set(ctrs, "list-item", expl_val, p_depth, cur_bar);
            } else {
                auto& lvec = ctrs["list-item"];
                const int32_t step =
                    (!lvec.empty() && lvec.back().owner_parent_depth >= cur_bar) ? lvec.back().list_step : 1;
                apply_ctr_inc(ctrs, "list-item", step, p_depth, cur_bar);
            }
        }
        /* Element's own counter properties execute outside its own style-containment barrier. */
        apply_node_counter_props(fr.node, PseudoElementKind::None, p_depth, cur_bar, ctrs);

        if (tag_l == "ol" || tag_l == "ul" || tag_l == "menu") {
            int32_t init_v = 0;
            int32_t step = 1;
            if (tag_l == "ol") {
                std::string_view rev_sv;
                const bool is_rev = get_attr_ci(fr.node, "reversed", rev_sv);
                step = is_rev ? -1 : 1;
                std::string_view start_sv;
                int32_t start_v = 0;
                if (get_attr_ci(fr.node, "start", start_sv) && parse_int_attr(start_sv, start_v)) {
                    init_v = start_v - step;
                } else if (is_rev) {
                    int32_t li_cnt = 0;
                    for (GravityNodeId c = gravity_dom_node_first_child(doc, fr.node);
                         c != GRAVITY_NODE_INVALID;
                         c = gravity_dom_node_next_sibling(doc, c)) {
                        if (gravity_dom_node_kind(doc, c) != GRAVITY_NODE_ELEMENT) continue;
                        const GravityComputedStyle* cst = gravity_css_style_for_node(tree, c);
                        if (cst != nullptr && cst->display == GRAVITY_DISPLAY_LIST_ITEM) ++li_cnt;
                    }
                    init_v = li_cnt + 1;
                }
            }
            /* List container instantiates list-item counter scoped to its children (owner = fr.depth). */
            apply_ctr_reset(ctrs, "list-item", init_v, fr.depth, step);
        }

        if (is_style_c) {
            barrier_stack.push_back(fr.depth);
        }
        const size_t sub_bar = barrier_stack.back();
        const GravityComputedStyle* bf_st = gravity_css_before_style_for_node(tree, fr.node, nullptr);
        if (bf_st != nullptr && bf_st->display != GRAVITY_DISPLAY_NONE) {
            apply_node_counter_props(fr.node, PseudoElementKind::Before, fr.depth, sub_bar, ctrs);
            std::string bf_txt;
            if (eval_pseudo_ctr_content(fr.node, kAnchorPseudoBeforeKind, ctrs, bf_txt)) {
                emit_cb(user_ctx, fr.node, kAnchorPseudoBeforeKind, bf_txt.data(), bf_txt.size());
            }
        }

        stk.push_back(WalkFrame{fr.node, fr.depth, true, is_style_c});
        std::vector<GravityNodeId> kids;
        for (GravityNodeId c = gravity_dom_node_first_child(doc, fr.node);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            if (gravity_dom_node_kind(doc, c) == GRAVITY_NODE_ELEMENT) {
                kids.push_back(c);
            }
        }
        for (size_t ki = kids.size(); ki > 0U; --ki) {
            stk.push_back(WalkFrame{kids[ki - 1U], fr.depth + 1U, false, false});
        }
    }
}

} /* extern "C" */
