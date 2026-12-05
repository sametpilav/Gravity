#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace gravity::layout_internal {
namespace {

constexpr float kPercentDiv = 100.0F;
constexpr float kBoldScaleNum = 108.0F;
constexpr float kBoldScaleDen = 100.0F;
constexpr float kMinWeightBold = 600.0F;

bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

std::string collapse_text_whitespace(std::string_view raw, GravityCssWhiteSpace ws) {
    if (ws == GRAVITY_WHITE_SPACE_PRE || ws == GRAVITY_WHITE_SPACE_PRE_WRAP) {
        return std::string(raw);
    }
    std::string out;
    bool prev_space = false;
    for (const char ch : raw) {
        if (ws == GRAVITY_WHITE_SPACE_PRE_LINE && ch == '\n') {
            out.push_back('\n');
            prev_space = true;
            continue;
        }
        if (is_ascii_space(ch)) {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
        } else {
            out.push_back(ch);
            prev_space = false;
        }
    }
    return out;
}

GravityBoxKind kind_for_display(GravityCssDisplay d) noexcept {
    switch (d) {
        case GRAVITY_DISPLAY_INLINE: return GRAVITY_BOX_INLINE;
        case GRAVITY_DISPLAY_INLINE_BLOCK: return GRAVITY_BOX_INLINE_BLOCK;
        case GRAVITY_DISPLAY_FLEX:
        case GRAVITY_DISPLAY_INLINE_FLEX: return GRAVITY_BOX_FLEX;
        case GRAVITY_DISPLAY_GRID:
        case GRAVITY_DISPLAY_INLINE_GRID: return GRAVITY_BOX_GRID;
        case GRAVITY_DISPLAY_TABLE: return GRAVITY_BOX_TABLE;
        case GRAVITY_DISPLAY_TABLE_ROW: return GRAVITY_BOX_TABLE_ROW;
        case GRAVITY_DISPLAY_TABLE_CELL: return GRAVITY_BOX_TABLE_CELL;
        case GRAVITY_DISPLAY_NONE: return GRAVITY_BOX_NONE;
        default: return GRAVITY_BOX_BLOCK;
    }
}

GravityBoxId create_box(GravityLayoutTree* tree, GravityBoxKind kind, GravityNodeId dom_node) {
    const GravityBoxId id = static_cast<GravityBoxId>(tree->boxes.size());
    BoxRecord rec;
    rec.kind = kind;
    rec.dom_node = dom_node;
    tree->boxes.push_back(std::move(rec));
    if (dom_node != GRAVITY_NODE_INVALID && dom_node < tree->node_to_box.size() &&
        tree->node_to_box[dom_node] == GRAVITY_BOX_INVALID) {
        tree->node_to_box[dom_node] = id;
    }
    return id;
}

void append_box_child(GravityLayoutTree* tree, GravityBoxId parent, GravityBoxId child) noexcept {
    if (parent == GRAVITY_BOX_INVALID || child == GRAVITY_BOX_INVALID) return;
    BoxRecord& p = tree->boxes[parent];
    BoxRecord& c = tree->boxes[child];
    c.parent = parent;
    c.next_sibling = GRAVITY_BOX_INVALID;
    if (p.last_child != GRAVITY_BOX_INVALID) {
        tree->boxes[p.last_child].next_sibling = child;
    } else {
        p.first_child = child;
    }
    p.last_child = child;
}

void append_pseudo_box(GravityLayoutTree* tree,
                       GravityBoxId parent_box,
                       const GravityComputedStyle* pstyle,
                       GravityStrSpan content) {
    if (pstyle == nullptr || pstyle->display == GRAVITY_DISPLAY_NONE) return;
    const GravityBoxKind pk = kind_for_display(pstyle->display);
    if (pk == GRAVITY_BOX_NONE) return;
    const GravityBoxId pbox = create_box(tree, pk, GRAVITY_NODE_INVALID);
    tree->boxes[pbox].style = *pstyle;
    append_box_child(tree, parent_box, pbox);
    if (content.data != nullptr && content.length > 0U) {
        const GravityBoxId tbox = create_box(tree, GRAVITY_BOX_TEXT, GRAVITY_NODE_INVALID);
        tree->boxes[tbox].style = *pstyle;
        tree->boxes[tbox].text.assign(content.data, content.length);
        append_box_child(tree, pbox, tbox);
    }
}

void build_boxes_from_dom(GravityLayoutTree* tree,
                          const GravityDocument* doc,
                          const GravityStyleTree* styles,
                          GravityNodeId dom_node,
                          GravityBoxId parent_box,
                          size_t depth) {
    if (dom_node == GRAVITY_NODE_INVALID || depth > tree->options.max_layout_depth) return;
    const GravityNodeKind kind = gravity_dom_node_kind(doc, dom_node);

    if (kind == GRAVITY_NODE_DOCUMENT) {
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, dom_node);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            build_boxes_from_dom(tree, doc, styles, ch, parent_box, depth + 1U);
        }
        return;
    }
    if (kind == GRAVITY_NODE_TEXT) {
        const GravityStrSpan sp = gravity_dom_node_text(doc, dom_node);
        if (sp.data == nullptr || sp.length == 0U) return;
        const GravityComputedStyle* st = gravity_css_style_for_node(styles, dom_node);
        std::string text = collapse_text_whitespace(std::string_view(sp.data, sp.length),
                                                    st->white_space);
        bool only_space = true;
        for (const char ch : text) {
            if (!is_ascii_space(ch)) {
                only_space = false;
                break;
            }
        }
        if (only_space && parent_box != GRAVITY_BOX_INVALID) {
            const GravityBoxKind pk = tree->boxes[parent_box].kind;
            if (pk == GRAVITY_BOX_FLEX || pk == GRAVITY_BOX_GRID || pk == GRAVITY_BOX_TABLE ||
                pk == GRAVITY_BOX_TABLE_ROW) {
                return;
            }
            if (pk == GRAVITY_BOX_BLOCK) {
                /* Collapse stray inter-block whitespace in pure block parents */
                bool has_inline_sibling = false;
                for (GravityNodeId s = gravity_dom_node_prev_sibling(doc, dom_node);
                     s != GRAVITY_NODE_INVALID;
                     s = gravity_dom_node_prev_sibling(doc, s)) {
                    if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT &&
                        gravity_css_style_for_node(styles, s)->display == GRAVITY_DISPLAY_INLINE) {
                        has_inline_sibling = true;
                        break;
                    }
                }
                if (!has_inline_sibling) return;
            }
        }
        const GravityBoxId b = create_box(tree, GRAVITY_BOX_TEXT, dom_node);
        tree->boxes[b].style = *st;
        tree->boxes[b].text = std::move(text);
        append_box_child(tree, parent_box, b);
        return;
    }
    if (kind != GRAVITY_NODE_ELEMENT) return;

    const GravityComputedStyle* st = gravity_css_style_for_node(styles, dom_node);
    GravityComputedStyle eff_st = *st;
    bool has_intr_size = false;
    float intr_w = 0.0F;
    float intr_h = 0.0F;
    if (tree->options.intrinsic_sizes != nullptr && tree->options.intrinsic_size_count > 0U) {
        for (size_t ii = 0U; ii < tree->options.intrinsic_size_count; ++ii) {
            if (tree->options.intrinsic_sizes[ii].dom_node == dom_node) {
                has_intr_size = true;
                intr_w = tree->options.intrinsic_sizes[ii].width_px;
                intr_h = tree->options.intrinsic_sizes[ii].height_px;
                break;
            }
        }
    }
    if (has_intr_size && eff_st.display != GRAVITY_DISPLAY_NONE) {
        if (eff_st.display == GRAVITY_DISPLAY_INLINE) eff_st.display = GRAVITY_DISPLAY_INLINE_BLOCK;
        if (eff_st.width.unit == GRAVITY_LEN_AUTO || eff_st.width.unit == GRAVITY_LEN_NONE) {
            eff_st.width = GravityCssLength{GRAVITY_LEN_PX, intr_w, 0.0F};
        }
        if (eff_st.height.unit == GRAVITY_LEN_AUTO || eff_st.height.unit == GRAVITY_LEN_NONE) {
            eff_st.height = GravityCssLength{GRAVITY_LEN_PX, intr_h, 0.0F};
        }
    }
    const GravityBoxKind bkind = kind_for_display(eff_st.display);
    if (bkind == GRAVITY_BOX_NONE) return;

    const GravityBoxId box = create_box(tree, bkind, dom_node);
    tree->boxes[box].style = eff_st;
    if (parent_box == GRAVITY_BOX_INVALID) {
        tree->root_box = box;
    } else {
        append_box_child(tree, parent_box, box);
    }

    GravityStrSpan before_text{};
    const GravityComputedStyle* before_style =
        gravity_css_before_style_for_node(styles, dom_node, &before_text);
    if (before_style != nullptr) {
        append_pseudo_box(tree, box, before_style, before_text);
    }

    for (GravityNodeId ch = gravity_dom_node_first_child(doc, dom_node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        build_boxes_from_dom(tree, doc, styles, ch, box, depth + 1U);
    }

    GravityStrSpan after_text{};
    const GravityComputedStyle* after_style =
        gravity_css_after_style_for_node(styles, dom_node, &after_text);
    if (after_style != nullptr) {
        append_pseudo_box(tree, box, after_style, after_text);
    }
}

void wrap_mixed_inline_runs(GravityLayoutTree* tree, GravityBoxId box) {
    if (box == GRAVITY_BOX_INVALID) return;
    for (GravityBoxId ch = tree->boxes[box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        wrap_mixed_inline_runs(tree, ch);
    }

    const GravityBoxKind pk = tree->boxes[box].kind;
    if (pk != GRAVITY_BOX_BLOCK && pk != GRAVITY_BOX_ANONYMOUS_BLOCK &&
        pk != GRAVITY_BOX_INLINE_BLOCK) {
        return;
    }
    bool has_block = false;
    bool has_inline = false;
    for (GravityBoxId ch = tree->boxes[box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const GravityBoxKind ck = tree->boxes[ch].kind;
        if (ck == GRAVITY_BOX_BLOCK || ck == GRAVITY_BOX_FLEX || ck == GRAVITY_BOX_GRID ||
            ck == GRAVITY_BOX_TABLE || ck == GRAVITY_BOX_ANONYMOUS_BLOCK) {
            has_block = true;
        } else {
            has_inline = true;
        }
    }
    if (!has_block || !has_inline) return;

    /* Detach children and re-attach contiguous inline runs inside anonymous blocks */
    std::vector<GravityBoxId> old_children;
    for (GravityBoxId ch = tree->boxes[box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        old_children.push_back(ch);
    }
    tree->boxes[box].first_child = GRAVITY_BOX_INVALID;
    tree->boxes[box].last_child = GRAVITY_BOX_INVALID;

    GravityBoxId active_anon = GRAVITY_BOX_INVALID;
    for (const GravityBoxId ch : old_children) {
        tree->boxes[ch].next_sibling = GRAVITY_BOX_INVALID;
        const GravityBoxKind ck = tree->boxes[ch].kind;
        const bool is_block_level =
            (ck == GRAVITY_BOX_BLOCK || ck == GRAVITY_BOX_FLEX || ck == GRAVITY_BOX_GRID ||
             ck == GRAVITY_BOX_TABLE || ck == GRAVITY_BOX_ANONYMOUS_BLOCK);
        if (is_block_level) {
            active_anon = GRAVITY_BOX_INVALID;
            append_box_child(tree, box, ch);
        } else {
            if (active_anon == GRAVITY_BOX_INVALID) {
                active_anon = create_box(tree, GRAVITY_BOX_ANONYMOUS_BLOCK, GRAVITY_NODE_INVALID);
                tree->boxes[active_anon].style = tree->boxes[box].style;
                tree->boxes[active_anon].style.display = GRAVITY_DISPLAY_BLOCK;
                tree->boxes[active_anon].style.margin = {};
                tree->boxes[active_anon].style.padding = {};
                tree->boxes[active_anon].style.border_width = {};
                append_box_child(tree, box, active_anon);
            }
            append_box_child(tree, active_anon, ch);
        }
    }
}

void hit_test_walk(const GravityLayoutTree* tree,
                   GravityBoxId box,
                   float x,
                   float y,
                   int32_t& best_z,
                   GravityNodeId& best_node) noexcept {
    if (box == GRAVITY_BOX_INVALID) return;
    const BoxRecord& b = tree->boxes[box];
    if (b.style.visibility == GRAVITY_VISIBILITY_VISIBLE && b.dom_node != GRAVITY_NODE_INVALID &&
        b.kind != GRAVITY_BOX_TEXT) {
        const GravityRect& r = b.border_box;
        if (x >= r.x && x <= r.x + r.width && y >= r.y && y <= r.y + r.height) {
            const int32_t z = b.style.has_z_index ? b.style.z_index : 0;
            if (best_node == GRAVITY_NODE_INVALID || z >= best_z) {
                best_z = z;
                best_node = b.dom_node;
            }
        }
    }
    for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        hit_test_walk(tree, ch, x, y, best_z, best_node);
    }
}

} /* namespace */

float resolve_length_px(GravityCssLength len, float basis_px, float fallback_px) noexcept {
    switch (len.unit) {
        case GRAVITY_LEN_PX: return len.value;
        case GRAVITY_LEN_PERCENT: return (len.value / kPercentDiv) * basis_px;
        case GRAVITY_LEN_CALC: return len.value + (len.percent / kPercentDiv) * basis_px;
        default: return fallback_px;
    }
}

float clamp_dimension(float val,
                      GravityCssLength min_l,
                      GravityCssLength max_l,
                      float basis_px) noexcept {
    if (max_l.unit == GRAVITY_LEN_PX || max_l.unit == GRAVITY_LEN_PERCENT ||
        max_l.unit == GRAVITY_LEN_CALC) {
        val = std::min(val, resolve_length_px(max_l, basis_px, val));
    }
    if (min_l.unit == GRAVITY_LEN_PX || min_l.unit == GRAVITY_LEN_PERCENT ||
        min_l.unit == GRAVITY_LEN_CALC) {
        val = std::max(val, resolve_length_px(min_l, basis_px, val));
    }
    return std::max(0.0F, val);
}

GravityEdgeSizes resolve_edges_px(const GravityCssEdges& edges, float basis_px) noexcept {
    GravityEdgeSizes out{};
    out.top = resolve_length_px(edges.top, basis_px, 0.0F);
    out.right = resolve_length_px(edges.right, basis_px, 0.0F);
    out.bottom = resolve_length_px(edges.bottom, basis_px, 0.0F);
    out.left = resolve_length_px(edges.left, basis_px, 0.0F);
    return out;
}

void update_border_box_from_content(BoxRecord& b) noexcept {
    b.border_box.x = b.content_box.x - b.padding.left - b.border.left;
    b.border_box.y = b.content_box.y - b.padding.top - b.border.top;
    b.border_box.width =
        b.content_box.width + b.padding.left + b.padding.right + b.border.left + b.border.right;
    b.border_box.height =
        b.content_box.height + b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
}

void shift_box_subtree(GravityLayoutTree* tree, GravityBoxId box, float dx, float dy) noexcept {
    if (box == GRAVITY_BOX_INVALID || (dx == 0.0F && dy == 0.0F)) return;
    BoxRecord& b = tree->boxes[box];
    b.content_box.x += dx;
    b.content_box.y += dy;
    b.border_box.x += dx;
    b.border_box.y += dy;
    for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        shift_box_subtree(tree, ch, dx, dy);
    }
}

GravityTextMetrics measure_text(const GravityLayoutOptions& opts,
                                std::string_view text,
                                float font_size_px,
                                uint16_t font_weight) noexcept {
    if (opts.text_port.measure_text != nullptr) {
        return opts.text_port.measure_text(text.data(), text.size(), font_size_px, font_weight,
                                           opts.text_port.user_ctx);
    }
    return gravity_layout_default_measure_text(text.data(), text.size(), font_size_px, font_weight);
}

IntrinsicSizes compute_intrinsic_sizes(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       const GravityLayoutOptions& opts) {
    IntrinsicSizes res{};
    if (box == GRAVITY_BOX_INVALID) return res;
    const BoxRecord& b = tree->boxes[box];

    if (b.kind == GRAVITY_BOX_TEXT) {
        const float full_w = measure_text(opts, b.text, b.style.font_size_px, b.style.font_weight).width_px;
        res.max_content_width = full_w;
        float max_word = 0.0F;
        size_t i = 0U;
        while (i < b.text.size()) {
            while (i < b.text.size() && is_ascii_space(b.text[i])) ++i;
            const size_t s = i;
            while (i < b.text.size() && !is_ascii_space(b.text[i])) ++i;
            if (i > s) {
                const float ww = measure_text(opts, std::string_view(b.text).substr(s, i - s),
                                              b.style.font_size_px, b.style.font_weight)
                                     .width_px;
                max_word = std::max(max_word, ww);
            }
        }
        res.min_content_width = max_word;
        return res;
    }

    if (b.kind == GRAVITY_BOX_TABLE) {
        return compute_table_intrinsic_sizes(tree, box, opts);
    }

    if (b.style.width.unit == GRAVITY_LEN_PX) {
        const float w = b.style.width.value;
        return IntrinsicSizes{w, w};
    }

    const GravityEdgeSizes pad = resolve_edges_px(b.style.padding, 0.0F);
    const GravityEdgeSizes brd = resolve_edges_px(b.style.border_width, 0.0F);
    const float chrome = pad.left + pad.right + brd.left + brd.right;

    if (b.kind == GRAVITY_BOX_FLEX &&
        (b.style.flex_direction == GRAVITY_FLEX_ROW ||
         b.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE)) {
        const float gap = resolve_length_px(b.style.column_gap, 0.0F, 0.0F);
        size_t count = 0U;
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const IntrinsicSizes cs = compute_intrinsic_sizes(tree, ch, opts);
            res.min_content_width = std::max(res.min_content_width, cs.min_content_width);
            res.max_content_width += cs.max_content_width;
            if (count > 0U) res.max_content_width += gap;
            ++count;
        }
    } else {
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const IntrinsicSizes cs = compute_intrinsic_sizes(tree, ch, opts);
            res.min_content_width = std::max(res.min_content_width, cs.min_content_width);
            if (b.kind == GRAVITY_BOX_INLINE || b.kind == GRAVITY_BOX_INLINE_BLOCK) {
                res.max_content_width += cs.max_content_width;
            } else {
                res.max_content_width = std::max(res.max_content_width, cs.max_content_width);
            }
        }
    }
    res.min_content_width += chrome;
    res.max_content_width += chrome;
    return res;
}

} /* namespace gravity::layout_internal */

extern "C" {

GravityLayoutOptions gravity_layout_default_options(void) {
    GravityLayoutOptions opts{};
    opts.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    opts.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    opts.max_layout_depth = GRAVITY_DEFAULT_LAYOUT_MAX_DEPTH;
    return opts;
}

GravityTextMetrics gravity_layout_default_measure_text(const char* utf8,
                                                       size_t len,
                                                       float font_size_px,
                                                       uint16_t font_weight) {
    GravityTextMetrics m{};
    const float fs = font_size_px > 0.0F ? font_size_px
                                         : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const float asc = fs * static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                      static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    m.ascent_px = asc;
    m.descent_px = fs - asc;
    if (utf8 == nullptr || len == 0U) return m;

    const float base_adv = fs * static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
                           static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
    const float space_adv = fs * static_cast<float>(GRAVITY_LAYOUT_SPACE_ADVANCE_NUM) /
                            static_cast<float>(GRAVITY_LAYOUT_SPACE_ADVANCE_DEN);
    const float bold_mult = (static_cast<float>(font_weight) >= gravity::layout_internal::kMinWeightBold)
                                ? (gravity::layout_internal::kBoldScaleNum /
                                   gravity::layout_internal::kBoldScaleDen)
                                : 1.0F;

    float w = 0.0F;
    size_t i = 0U;
    while (i < len) {
        const uint8_t b = static_cast<uint8_t>(utf8[i]);
        if (b < 0x80U) {
            w += (b == ' ' || b == '\t') ? space_adv : base_adv;
            ++i;
        } else if ((b & 0xE0U) == 0xC0U) {
            w += base_adv;
            i += 2U;
        } else if ((b & 0xF0U) == 0xE0U) {
            w += fs; /* Wide / CJK / symbol glyph approximation */
            i += 3U;
        } else {
            w += fs;
            i += ((b & 0xF8U) == 0xF0U) ? 4U : 1U;
        }
    }
    m.width_px = w * bold_mult;
    return m;
}

GravityStatus gravity_layout_compute(const GravityDocument* doc,
                                     const GravityStyleTree* styles,
                                     const GravityLayoutOptions* options,
                                     const GravityAllocator* allocator,
                                     GravityLayoutTree** out_layout) {
    if (doc == nullptr || styles == nullptr || out_layout == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_layout = nullptr;

    const GravityLayoutOptions opts =
        options != nullptr ? *options : gravity_layout_default_options();
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityLayoutTree), alignof(GravityLayoutTree));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* tree = new (mem) GravityLayoutTree();
    tree->allocator = alloc;
    tree->options = opts;
    tree->document = doc;
    tree->boxes.emplace_back(); /* Index 0 reserved for GRAVITY_BOX_INVALID */
    tree->node_to_box.assign(gravity_document_node_count(doc) + 1U, GRAVITY_BOX_INVALID);

    const GravityNodeId doc_elem = gravity_document_element(doc);
    const GravityNodeId root_dom = (doc_elem != GRAVITY_NODE_INVALID) ? doc_elem : gravity_document_root(doc);
    gravity::layout_internal::build_boxes_from_dom(tree, doc, styles, root_dom, GRAVITY_BOX_INVALID, 0U);
    if (tree->root_box != GRAVITY_BOX_INVALID) {
        gravity::layout_internal::wrap_mixed_inline_runs(tree, tree->root_box);
        gravity::layout_internal::layout_box_node(tree, styles, tree->root_box,
                                                  opts.viewport_width_px,
                                                  opts.viewport_height_px, true, opts, 0U);
    }

    *out_layout = tree;
    return GRAVITY_OK;
}

void gravity_layout_destroy(GravityLayoutTree* tree) {
    if (tree == nullptr) return;
    const GravityAllocator* alloc = tree->allocator;
    tree->~GravityLayoutTree();
    gravity_free_aligned(alloc, tree, sizeof(GravityLayoutTree), alignof(GravityLayoutTree));
}

size_t gravity_layout_box_count(const GravityLayoutTree* tree) {
    return tree != nullptr && tree->boxes.size() > 1U ? tree->boxes.size() - 1U : 0U;
}

GravityBoxId gravity_layout_root_box(const GravityLayoutTree* tree) {
    return tree != nullptr ? tree->root_box : GRAVITY_BOX_INVALID;
}

bool gravity_layout_get_box(const GravityLayoutTree* tree,
                            GravityBoxId box,
                            GravityLayoutBoxView* out_view) {
    if (tree == nullptr || out_view == nullptr || box == GRAVITY_BOX_INVALID ||
        box >= tree->boxes.size()) {
        return false;
    }
    const auto& b = tree->boxes[box];
    out_view->id = box;
    out_view->kind = b.kind;
    out_view->dom_node = b.dom_node;
    out_view->parent = b.parent;
    out_view->first_child = b.first_child;
    out_view->next_sibling = b.next_sibling;
    out_view->border_box = b.border_box;
    out_view->content_box = b.content_box;
    out_view->margin = b.margin;
    out_view->padding = b.padding;
    out_view->border = b.border;
    out_view->style = b.style;
    out_view->text = GravityStrSpan{b.text.data(), b.text.size()};
    return true;
}

GravityBoxId gravity_layout_box_for_node(const GravityLayoutTree* tree, GravityNodeId node) {
    if (tree == nullptr || node >= tree->node_to_box.size()) return GRAVITY_BOX_INVALID;
    return tree->node_to_box[node];
}

GravityNodeId gravity_layout_hit_test(const GravityLayoutTree* tree, float x_px, float y_px) {
    if (tree == nullptr || tree->root_box == GRAVITY_BOX_INVALID) return GRAVITY_NODE_INVALID;
    int32_t best_z = INT32_MIN;
    GravityNodeId best = GRAVITY_NODE_INVALID;
    gravity::layout_internal::hit_test_walk(tree, tree->root_box, x_px, y_px, best_z, best);
    return best;
}

} /* extern "C" */
