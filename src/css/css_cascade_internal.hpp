#ifndef GRAVITY_CSS_CASCADE_INTERNAL_HPP
#define GRAVITY_CSS_CASCADE_INTERNAL_HPP

#include "css_color.hpp"
#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gravity::css_internal {

inline constexpr double kCssIntTolerance = 1e-4;
inline constexpr float kCssPercentDenominator = 100.0F;
inline constexpr float kCssComputedInfClamp = 1.0e7F;
inline constexpr int32_t kDefaultTabSize = 8;
inline constexpr int32_t kDefaultOrphansWidows = 2;
inline constexpr double kSerRoundScale = 100000.0;
inline constexpr double kSerIntEps = 1e-5;
inline constexpr double kSerPreciseZeroEps = 1e-12;
inline constexpr size_t kNumFmtBufCap = 32U;

struct CascadeKey {
    uint8_t tier = 0U; /* 0:UA, 1:User, 2:Author, 3:Inline, 4:Author!imp, 5:Inline!imp, 6:User!imp, 7:UA!imp */
    uint32_t layer_rank = UINT32_MAX;
    uint32_t layer_uid = UINT32_MAX;
    bool is_layered = false;
    bool important = false;
    bool is_pres_hint = false;
    uint64_t specificity = 0ULL;
    uint32_t scope_proximity = UINT32_MAX;
    uint32_t sheet_index = 0U;
    uint32_t source_order = 0U;
    uint32_t decl_index = 0U;
    uint64_t rule_uid = 0ULL;
    bool from_visited = false;
    bool from_part_rule = false;
    bool from_arbitrary_subst = false;
    GravityNodeId attr_origin_elem = GRAVITY_NODE_INVALID;
};

struct GlobalLayerNode {
    std::string segment;
    uint32_t uid = 0U;
    uint32_t post_rank = UINT32_MAX;
    std::vector<size_t> children;
};

struct GlobalLayerRegistry {
    std::vector<GlobalLayerNode> nodes;
    std::vector<std::unordered_map<std::string, uint32_t>> sheet_layer_ranks;
    std::vector<std::unordered_map<std::string, uint32_t>> sheet_layer_uids;

    size_t find_or_add_child(size_t parent_idx, std::string_view seg) {
        for (size_t ch : nodes[parent_idx].children) {
            if (nodes[ch].segment == seg) return ch;
        }
        const size_t ni = nodes.size();
        GlobalLayerNode node;
        node.segment = std::string(seg);
        node.uid = static_cast<uint32_t>(ni);
        nodes.push_back(std::move(node));
        nodes[parent_idx].children.push_back(ni);
        return ni;
    }

    size_t walk_path(size_t base_idx,
                     std::string_view dotted_path,
                     size_t sheet_idx,
                     std::vector<size_t>* pushed_path = nullptr) {
        size_t cur = base_idx;
        size_t pos = 0U;
        while (pos < dotted_path.size()) {
            const size_t dot = dotted_path.find('.', pos);
            const std::string_view raw_seg =
                (dot == std::string_view::npos) ? dotted_path.substr(pos)
                                                : dotted_path.substr(pos, dot - pos);
            std::string seg(raw_seg);
            if (seg.starts_with("__anon_")) {
                seg = "__s" + std::to_string(sheet_idx) + "_" + seg;
            }
            if (!seg.empty()) {
                cur = find_or_add_child(cur, seg);
                if (pushed_path != nullptr) pushed_path->push_back(cur);
            }
            if (dot == std::string_view::npos) break;
            pos = dot + 1U;
        }
        return cur;
    }

    void assign_postorder(size_t idx, uint32_t& next_rank) {
        for (size_t ch : nodes[idx].children) {
            assign_postorder(ch, next_rank);
        }
        if (idx != 0U) {
            nodes[idx].post_rank = next_rank++;
        }
    }

    void build(const std::vector<const GravityCssStylesheet*>& sheets) {
        nodes.clear();
        nodes.push_back(GlobalLayerNode{"<root>", 0U, UINT32_MAX, {}});
        sheet_layer_ranks.assign(sheets.size(), {});
        sheet_layer_uids.assign(sheets.size(), {});

        std::vector<std::unordered_map<std::string, size_t>> sheet_raw_node(sheets.size());
        for (size_t si = 0U; si < sheets.size(); ++si) {
            const GravityCssStylesheet* sh = sheets[si];
            if (sh == nullptr) continue;
            std::vector<size_t> node_stack{0U};
            std::vector<std::string> raw_stack{""};
            std::vector<size_t> block_depths;
            for (const LayerOp& op : sh->layer_ops) {
                if (op.kind == LayerOp::Kind::DeclareName) {
                    const size_t target = walk_path(node_stack.back(), op.raw_name, si);
                    const std::string full_raw =
                        raw_stack.back().empty() ? op.raw_name
                                                 : (raw_stack.back() + "." + op.raw_name);
                    sheet_raw_node[si][full_raw] = target;
                } else if (op.kind == LayerOp::Kind::EnterBlock) {
                    std::vector<size_t> pushed;
                    const size_t target = walk_path(node_stack.back(), op.raw_name, si, &pushed);
                    const std::string full_raw =
                        raw_stack.back().empty() ? op.raw_name
                                                 : (raw_stack.back() + "." + op.raw_name);
                    sheet_raw_node[si][full_raw] = target;
                    block_depths.push_back(pushed.size());
                    for (size_t ni : pushed) node_stack.push_back(ni);
                    raw_stack.push_back(full_raw);
                } else if (op.kind == LayerOp::Kind::ExitBlock) {
                    const size_t pop_n = block_depths.empty() ? 0U : block_depths.back();
                    if (!block_depths.empty()) block_depths.pop_back();
                    for (size_t p = 0U; p < pop_n && node_stack.size() > 1U; ++p) {
                        node_stack.pop_back();
                    }
                    if (raw_stack.size() > 1U) raw_stack.pop_back();
                }
            }
            /* Also ensure any rule/at-rule layer_name without explicit op is registered */
            for (const StyleRule& r : sh->rules) {
                if (!r.layer_name.empty() && !sheet_raw_node[si].contains(r.layer_name)) {
                    sheet_raw_node[si][r.layer_name] = walk_path(0U, r.layer_name, si);
                }
            }
            for (const KeyframeRule& kf : sh->keyframes) {
                if (!kf.layer_name.empty() && !sheet_raw_node[si].contains(kf.layer_name)) {
                    sheet_raw_node[si][kf.layer_name] = walk_path(0U, kf.layer_name, si);
                }
            }
            for (const CounterStyleRule& cs : sh->counter_styles) {
                if (!cs.layer_name.empty() && !sheet_raw_node[si].contains(cs.layer_name)) {
                    sheet_raw_node[si][cs.layer_name] = walk_path(0U, cs.layer_name, si);
                }
            }
        }
        uint32_t next_rank = 0U;
        assign_postorder(0U, next_rank);
        for (size_t si = 0U; si < sheets.size(); ++si) {
            for (const auto& [raw_nm, ni] : sheet_raw_node[si]) {
                sheet_layer_ranks[si][raw_nm] = nodes[ni].post_rank;
                sheet_layer_uids[si][raw_nm] = nodes[ni].uid;
            }
        }
    }
};

struct CandidateDecl {
    CascadeKey key;
    std::vector<Token> tokens;
};

using PropMap = std::unordered_map<std::string, std::vector<CandidateDecl>>;
using VarMap = std::unordered_map<std::string, std::vector<Token>>;

using PropertyRuleMap = std::unordered_map<std::string, PropertyRule>;
using CustomFunctionMap = std::unordered_map<std::string, CustomFunctionRule>;

inline bool tokens_have_random_fn(const std::vector<Token>& toks) noexcept {
    for (const Token& tk : toks) {
        if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "random") {
            return true;
        }
    }
    return false;
}

struct GridAreaRect {
    int32_t row_start = 0;
    int32_t row_end = 0;
    int32_t col_start = 0;
    int32_t col_end = 0;
};
using GridAreaMap = std::unordered_map<std::string, GridAreaRect>;

struct ParsedPlacementSide {
    int32_t num = 0;
    bool is_span = false;
    bool is_auto = false;
    bool has_explicit_num = false;
    std::string ident;
};

/* Shared low-level token, color, and cascade candidate utilities (defined in core / visual_fx). */
std::vector<Token> trim_ws_token_edges(const std::vector<Token>& toks);
bool is_keyword_token(const std::vector<Token>& tokens, std::string_view expected_lower);
std::string ident_lower(const std::vector<Token>& tokens);
bool parse_int_val(const std::vector<Token>& tokens, int32_t& out);
bool parse_float_val(const std::vector<Token>& tokens, float& out);
std::string format_css_color_srgb(GravityCssColor c);

void push_candidate(PropMap& map,
                    const std::string& prop,
                    const CascadeKey& key,
                    std::vector<Token> tokens);
void push_quad_edges(PropMap& map,
                     const std::string& prefix,
                     const std::string& suffix,
                     const CascadeKey& key,
                     const std::vector<std::vector<Token>>& parts);
const CandidateDecl* select_winning_candidate(std::vector<CandidateDecl>& cands);
void compute_elem_sibling_pos(const GravityDocument* doc,
                              GravityNodeId node,
                              uint32_t& out_idx,
                              uint32_t& out_cnt);

void extract_line_box_parts(const std::vector<Token>& toks,
                            std::vector<Token>& width_toks,
                            std::vector<Token>& style_toks,
                            std::vector<Token>& color_toks,
                            bool allow_auto_style);
bool is_css_wide_kw_toks(const std::vector<Token>& toks);
std::vector<Token> make_ident_toks(std::string kw);

inline int eval_keyword(const std::string& name,
                        bool inherited,
                        const CandidateDecl* winner) {
    if (winner == nullptr) {
        return inherited ? 1 : 2; /* 1=inherit, 2=initial, 0=value */
    }
    if (is_keyword_token(winner->tokens, "inherit")) return 1;
    if (is_keyword_token(winner->tokens, "initial")) return 2;
    if (is_keyword_token(winner->tokens, "unset")) return inherited ? 1 : 2;
    (void)name;
    return 0;
}

inline float clamp_css_float(float v, bool clamp_nonneg) noexcept {
    if (std::isnan(v)) return 0.0F;
    if (std::isinf(v)) {
        return (v > 0.0F) ? kCssComputedInfClamp : (clamp_nonneg ? 0.0F : -kCssComputedInfClamp);
    }
    return (clamp_nonneg && v < 0.0F) ? 0.0F : v;
}

/* Shared context threaded through apply_resolved_properties phases across CSS cascade TUs. */
struct CascadeApplyContext {
    PropMap& prop_map;
    GravityNodeId node;
    const GravityComputedStyle& parent_style;
    const GravityComputedStyleExt& parent_ext;
    const GravityComputedStyle& initial_style;
    const GravityComputedStyleExt& initial_ext;
    GravityCssResolveOptions opts;
    const GridAreaMap& parent_grid_areas;
    const std::vector<const GravityCssStylesheet*>& sheets;
    GravityStyleTree* out_tree;
    GridAreaMap* out_own_grid_areas;
    GravityComputedStyle& style;
    GravityComputedStyleExt& ext;
    float resolved_root_font_px;
    bool is_root_element;
    bool is_th_element;
    const GravityDocument* doc;
    bool in_display_none;
    bool in_flex_or_grid_fc;
    float resolved_root_lh_px;
    const GlobalLayerRegistry* layer_reg;
    const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>* container_sizes;
    uint32_t pre_sib_idx;
    uint32_t pre_sib_cnt;
    GravityStyleTree::ExtraCssValues* out_extra_vals;

    /* Computed phase-shared state */
    float fallback_root_font = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    float incoming_root_font = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    uint8_t wm_is_vert_flag = 0U;
    uint8_t upright_flag = 0U;
    uint32_t sib_idx = 1U;
    uint32_t sib_cnt = 1U;
    bool quirks_table_reset = false;
    float root_effective_zoom = 1.0F;
    float own_zoom = 1.0F;
    float eff_zoom = 1.0F;
    float root_zoom_rel = 1.0F;
    float elem_root_font = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    float elem_cq_w = -1.0F;
    float elem_cq_h = -1.0F;
    GravityCssCalcContext elem_ctx{};
    GravityCssCalcContext font_prop_ctx{};
    GravityStyleTree::ExtraCssValues parent_extra_vals{};
    GravityStyleTree::ExtraCssValues extra_vals{};
    bool elem_prefers_dark = false;
    CssColorValue resolved_color_val{};
    CssFontMetricHint font_metric_hint{};

    GravityCssCalcContext ctx_for_cand(const CandidateDecl* cd) const noexcept {
        GravityCssCalcContext c = elem_ctx;
        if (cd != nullptr && cd->key.from_part_rule) {
            c.sibling_index = 1U;
            c.sibling_count = 1U;
        }
        return c;
    }

    bool parse_float_ctx(const std::vector<Token>& tokens,
                         float& out,
                         const GravityCssCalcContext* custom_ctx = nullptr) const;
    bool parse_int_ctx(const std::vector<Token>& tokens,
                       int32_t& out,
                       const GravityCssCalcContext* custom_ctx = nullptr) const;
};

/* Shared context for computed-style serialization across CSS cascade TUs. */
struct ComputedStyleSerializeContext {
    const GravityStyleTree* tree = nullptr;
    GravityNodeId node = GRAVITY_NODE_INVALID;
    const GravityComputedStyle* style = nullptr;
    const GravityComputedStyleExt* ext = nullptr;
    const GravityStyleTree::ExtraCssValues* xtra = nullptr;
    const float* resolved_cols_px = nullptr;
    size_t resolved_col_count = 0U;
    const float* resolved_rows_px = nullptr;
    size_t resolved_row_count = 0U;
    float used_width_px = 0.0F;
    float used_height_px = 0.0F;
    bool has_used_width = false;
    bool has_used_height = false;
    float inset_basis_w_px = 0.0F;
    float inset_basis_h_px = 0.0F;
    bool has_inset_basis = false;
    const std::string* override_content = nullptr;
    const float* used_margin_trbl_px = nullptr;
    const float* used_padding_trbl_px = nullptr;
    size_t col_explicit_offset = 0U;
    size_t col_explicit_count = 0U;
    size_t row_explicit_offset = 0U;
    size_t row_explicit_count = 0U;

    static void append_num(std::string& dst, double v);
    static void append_precise_num(std::string& dst, double v);
    static std::string format_color_str(GravityCssColor c);
    static void append_color(std::string& dst, const char* name, GravityCssColor c);
    static void append_kv(std::string& dst, const char* k, std::string_view v);
    static const char* border_style_str(GravityCssBorderStyle bs) noexcept;

    std::string format_len_str(GravityCssLength l, const char* none_str) const;
    std::string format_prop_len_str(const char* prop_name,
                                    GravityCssLength l,
                                    const char* none_str) const;
};

/* Shorthand expansion domain dispatchers (return true if handled / rejected). */
bool expand_box_layout_shorthand(PropMap& map,
                                 const std::string& name_lower,
                                 const std::vector<Token>& resolved_tokens,
                                 const CascadeKey& key);
bool expand_visual_fx_shorthand(PropMap& map,
                                const std::string& name_lower,
                                const std::vector<Token>& resolved_tokens,
                                const CascadeKey& key);
bool expand_text_writing_shorthand(PropMap& map,
                                   const std::string& name_lower,
                                   const std::vector<Token>& resolved_tokens,
                                   const CascadeKey& key);

/* apply_resolved_properties domain phases (exact specification DAG order). */
void apply_text_writing_early(CascadeApplyContext& ctx);
void apply_box_layout_root_and_zoom(CascadeApplyContext& ctx);
void apply_text_writing_font_size(CascadeApplyContext& ctx);
void apply_visual_fx_color_scheme_and_color(CascadeApplyContext& ctx);
void apply_text_writing_inherited_and_logical(CascadeApplyContext& ctx);
void apply_box_layout_sizing_and_edges(CascadeApplyContext& ctx);
void apply_visual_fx_properties(CascadeApplyContext& ctx);
void apply_text_writing_multicol_and_overflow(CascadeApplyContext& ctx);
void apply_box_layout_display_position_flex_grid(CascadeApplyContext& ctx);
void apply_box_layout_position_area(CascadeApplyContext& ctx);

/* Computed-style serialization domain sections (exact byte-for-byte property order). */
void serialize_box_layout_display_and_flow(const ComputedStyleSerializeContext& sctx,
                                           std::string& ser);
void serialize_text_writing_overflow(const ComputedStyleSerializeContext& sctx,
                                     std::string& ser);
void serialize_visual_fx_color_and_bg(const ComputedStyleSerializeContext& sctx,
                                      std::string& ser);
void serialize_box_layout_position_area(const ComputedStyleSerializeContext& sctx,
                                        std::string& ser);
void serialize_visual_fx_bg_image(const ComputedStyleSerializeContext& sctx,
                                  std::string& ser);
void serialize_text_writing_typography(const ComputedStyleSerializeContext& sctx,
                                       std::string& ser);
void serialize_box_layout_table_flex_sizing(const ComputedStyleSerializeContext& sctx,
                                            std::string& ser);
void serialize_visual_fx_borders_and_outline(const ComputedStyleSerializeContext& sctx,
                                             std::string& ser);
void serialize_box_layout_grid(const ComputedStyleSerializeContext& sctx,
                               std::string& ser);
void serialize_visual_fx_transforms_and_shadows(const ComputedStyleSerializeContext& sctx,
                                                std::string& ser);
void serialize_text_writing_font_shorthand(const ComputedStyleSerializeContext& sctx,
                                           std::string& ser);
void serialize_visual_fx_bg_pos_and_translate(const ComputedStyleSerializeContext& sctx,
                                              std::string& ser);
void serialize_text_writing_spacing_and_multicol(const ComputedStyleSerializeContext& sctx,
                                                 std::string& ser);
void serialize_text_writing_column_rule(const ComputedStyleSerializeContext& sctx,
                                        std::string& ser);
void serialize_visual_fx_transform_origin(const ComputedStyleSerializeContext& sctx,
                                          std::string& ser);

} /* namespace gravity::css_internal */

#endif /* GRAVITY_CSS_CASCADE_INTERNAL_HPP */
