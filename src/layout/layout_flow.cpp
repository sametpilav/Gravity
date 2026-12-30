#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <vector>

namespace gravity::layout_internal {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kFlowEps = 0.01F;
constexpr uint32_t kBidiHebrewStart = 0x0590U;
constexpr uint32_t kBidiMiscEnd = 0x08FFU;
constexpr uint32_t kBidiPresAStart = 0xFB50U;
constexpr uint32_t kBidiPresAEnd = 0xFDFFU;
constexpr uint32_t kBidiPresBStart = 0xFE70U;
constexpr uint32_t kBidiPresBEnd = 0xFEFFU;
constexpr uint32_t kCjkBreakStart = 0x2E80U;
constexpr uint32_t kCjkBreakEnd = 0xFAFFU;
constexpr uint32_t kZeroWidthSpace = 0x200BU;

/* CSS Text Level 3 §5.3: line-break character classes. */
constexpr uint8_t kLineBreakNormal = 0U;
constexpr uint8_t kLineBreakStrict = 1U;
constexpr uint8_t kLineBreakLoose = 2U;
constexpr uint8_t kLineBreakAnywhere = 3U;

bool is_conditional_japanese_starter(uint32_t cp) noexcept {
    switch (cp) {
        case 0x3041U: case 0x3043U: case 0x3045U: case 0x3047U: case 0x3049U:
        case 0x3063U: case 0x3083U: case 0x3085U: case 0x3087U: case 0x308EU:
        case 0x3095U: case 0x3096U:
        case 0x30A1U: case 0x30A3U: case 0x30A5U: case 0x30A7U: case 0x30A9U:
        case 0x30C3U: case 0x30E3U: case 0x30E5U: case 0x30E7U: case 0x30EEU:
        case 0x30F5U: case 0x30F6U: case 0x30FCU:
            return true;
        default:
            return (cp >= 0x31F0U && cp <= 0x31FFU) || (cp >= 0xFF67U && cp <= 0xFF70U);
    }
}

bool is_centered_punct_cpm(uint32_t cp) noexcept {
    switch (cp) {
        case 0x30FBU: case 0xFF1AU: case 0xFF1BU: case 0xFF65U: case 0x203CU:
        case 0x2047U: case 0x2048U: case 0x2049U: case 0xFF01U: case 0xFF1FU:
            return true;
        default: return false;
    }
}

bool is_cjk_hyphen(uint32_t cp) noexcept {
    return cp == 0x301CU || cp == 0x30A0U;
}

bool is_cjk_inseparable(uint32_t cp) noexcept {
    switch (cp) {
        case 0x2024U: case 0x2025U: case 0x2026U: case 0x22EFU: case 0xFE19U:
            return true;
        default: return false;
    }
}

bool is_cjk_iteration(uint32_t cp) noexcept {
    switch (cp) {
        case 0x3005U: case 0x303BU: case 0x309DU: case 0x309EU: case 0x30FDU: case 0x30FEU:
            return true;
        default: return false;
    }
}

bool is_cjk_postfix_po(uint32_t cp) noexcept {
    switch (cp) {
        case 0x00B0U: case 0x2030U: case 0x2032U: case 0x2033U: case 0x2035U:
        case 0x2103U: case 0x2109U: case 0xFE6AU: case 0xFF05U: case 0xFFE0U:
            return true;
        default: return false;
    }
}

bool is_cjk_prefix_pr(uint32_t cp) noexcept {
    switch (cp) {
        case 0x00B1U: case 0x20ACU: case 0x2116U: case 0xFE69U:
        case 0xFF04U: case 0xFFE1U: case 0xFFE5U: case 0xFFE6U:
            return true;
        default: return false;
    }
}

bool is_cjk_line_break_class_char(uint32_t cp) noexcept {
    return is_conditional_japanese_starter(cp) || is_centered_punct_cpm(cp) ||
           is_cjk_hyphen(cp) || is_cjk_inseparable(cp) || is_cjk_iteration(cp) ||
           is_cjk_postfix_po(cp) || is_cjk_prefix_pr(cp);
}

bool is_break_before_forbidden(uint32_t cp, uint8_t lb_mode, bool is_ja_or_zh) noexcept {
    if (lb_mode == kLineBreakAnywhere) return false;
    if (is_conditional_japanese_starter(cp)) return lb_mode == kLineBreakStrict;
    if (is_centered_punct_cpm(cp)) return !is_ja_or_zh || lb_mode != kLineBreakLoose;
    if (is_cjk_hyphen(cp)) return !is_ja_or_zh || lb_mode == kLineBreakStrict;
    if (is_cjk_inseparable(cp)) return lb_mode != kLineBreakLoose;
    if (is_cjk_iteration(cp)) return lb_mode != kLineBreakLoose;
    if (is_cjk_postfix_po(cp)) return !is_ja_or_zh || lb_mode != kLineBreakLoose;
    if (is_cjk_prefix_pr(cp)) return is_ja_or_zh && lb_mode != kLineBreakLoose;
    return false;
}

bool is_lang_ja_or_zh(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr) return false;
    for (GravityNodeId cur = node; cur != GRAVITY_NODE_INVALID;
         cur = gravity_dom_node_parent(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
        const size_t ac = gravity_dom_element_attr_count(doc, cur);
        for (size_t ai = 0U; ai < ac; ++ai) {
            GravityAttrView av{};
            if (!gravity_dom_element_attr_at(doc, cur, ai, &av)) continue;
            if (av.name_str.length == 4U && av.name_str.data != nullptr) {
                const char* nm = av.name_str.data;
                const auto lo = [](char c) noexcept -> char {
                    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
                };
                if (lo(nm[0]) == 'l' && lo(nm[1]) == 'a' && lo(nm[2]) == 'n' && lo(nm[3]) == 'g') {
                    if (av.value.data == nullptr || av.value.length < 2U) return false;
                    const char c0 = lo(av.value.data[0]);
                    const char c1 = lo(av.value.data[1]);
                    const bool ok_sep = (av.value.length == 2U || av.value.data[2] == '-');
                    return ok_sep && ((c0 == 'j' && c1 == 'a') || (c0 == 'z' && c1 == 'h'));
                }
            }
        }
    }
    return false;
}

size_t utf8_decode_one(std::string_view s, size_t i, uint32_t& out_cp) noexcept {
    const uint8_t b = static_cast<uint8_t>(s[i]);
    if (b < 0x80U) {
        out_cp = b;
        return 1U;
    }
    if ((b & 0xE0U) == 0xC0U && i + 1U < s.size()) {
        out_cp = ((b & 0x1FU) << 6U) | (static_cast<uint8_t>(s[i + 1U]) & 0x3FU);
        return 2U;
    }
    if ((b & 0xF0U) == 0xE0U && i + 2U < s.size()) {
        out_cp = ((b & 0x0FU) << 12U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 2U]) & 0x3FU);
        return 3U;
    }
    if ((b & 0xF8U) == 0xF0U && i + 3U < s.size()) {
        out_cp = ((b & 0x07U) << 18U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 12U) |
                 ((static_cast<uint8_t>(s[i + 2U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 3U]) & 0x3FU);
        return 4U;
    }
    out_cp = b;
    return 1U;
}

bool is_strong_rtl_cp(uint32_t cp) noexcept {
    return (cp >= kBidiHebrewStart && cp <= kBidiMiscEnd) ||
           (cp >= kBidiPresAStart && cp <= kBidiPresAEnd) ||
           (cp >= kBidiPresBStart && cp <= kBidiPresBEnd);
}

bool is_strong_ltr_cp(uint32_t cp) noexcept {
    if (cp == 0x00D7U || cp == 0x00F7U) return false;
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
           (cp >= 0x00C0U && cp <= 0x02AFU) || (cp >= 0x0370U && cp <= 0x052FU);
}

enum class BidiClass : uint8_t {
    L = 0, R, AL, EN, ES, ET, AN, CS, NSM, BN, B, S, WS, ON,
    LRE, LRO, RLE, RLO, PDF, LRI, RLI, FSI, PDI
};

BidiClass classify_bidi_cp(uint32_t cp) noexcept {
    switch (cp) {
        case 0x202AU: return BidiClass::LRE;
        case 0x202BU: return BidiClass::RLE;
        case 0x202CU: return BidiClass::PDF;
        case 0x202DU: return BidiClass::LRO;
        case 0x202EU: return BidiClass::RLO;
        case 0x2066U: return BidiClass::LRI;
        case 0x2067U: return BidiClass::RLI;
        case 0x2068U: return BidiClass::FSI;
        case 0x2069U: return BidiClass::PDI;
        case 0x200EU: return BidiClass::L;
        case 0x200FU:
        case 0x061CU: return BidiClass::R;
        case ' ': case '\t': case '\r': case '\n': case '\f': case 0x00A0U:
            return BidiClass::WS;
        case '+': case '-': return BidiClass::ES;
        case '$': case '%': case '#': return BidiClass::ET;
        case '.': case ',': case '/': case ':': return BidiClass::CS;
        default: break;
    }
    if (cp >= '0' && cp <= '9') return BidiClass::EN;
    if ((cp >= 0x0660U && cp <= 0x0669U) || (cp >= 0x06F0U && cp <= 0x06F9U)) return BidiClass::AN;
    if ((cp >= 0x0300U && cp <= 0x036FU) || (cp >= 0x0591U && cp <= 0x05C7U) ||
        (cp >= 0x064BU && cp <= 0x065FU)) {
        return BidiClass::NSM;
    }
    if ((cp >= 0x0600U && cp <= 0x06FFU) || (cp >= 0xFB50U && cp <= 0xFDFFU) ||
        (cp >= 0xFE70U && cp <= 0xFEFFU)) {
        return BidiClass::AL;
    }
    if (is_strong_rtl_cp(cp)) return BidiClass::R;
    if (is_strong_ltr_cp(cp)) return BidiClass::L;
    return BidiClass::ON;
}

std::string mirror_rtl_brackets_utf8(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        switch (ch) {
            case '(': ch = ')'; break;
            case ')': ch = '('; break;
            case '[': ch = ']'; break;
            case ']': ch = '['; break;
            case '{': ch = '}'; break;
            case '}': ch = '{'; break;
            case '<': ch = '>'; break;
            case '>': ch = '<'; break;
            default: break;
        }
    }
    return out;
}

uint32_t first_strong_cp(std::string_view s, BidiClass& out_cls) noexcept {
    out_cls = BidiClass::ON;
    size_t i = 0U;
    while (i < s.size()) {
        uint32_t cp = 0U;
        const size_t step = utf8_decode_one(s, i, cp);
        const BidiClass bc = classify_bidi_cp(cp);
        if (bc == BidiClass::L || bc == BidiClass::R || bc == BidiClass::AL ||
            bc == BidiClass::EN || bc == BidiClass::AN || bc == BidiClass::LRI ||
            bc == BidiClass::RLI || bc == BidiClass::FSI || bc == BidiClass::LRE ||
            bc == BidiClass::RLE || bc == BidiClass::LRO || bc == BidiClass::RLO ||
            bc == BidiClass::PDF || bc == BidiClass::PDI) {
            out_cls = bc;
            return cp;
        }
        i += step;
    }
    return 0U;
}

template <typename PlacedT>
void uax9_resolve_and_reorder_line(std::vector<PlacedT>& items, GravityCssDirection base_dir) {
    if (items.empty()) return;
    const uint8_t para_lvl = (base_dir == GRAVITY_DIRECTION_RTL) ? 1U : 0U;
    struct EmbedFrame { uint8_t lvl; uint8_t ov; bool is_isolate; };
    std::vector<EmbedFrame> stk;
    stk.push_back(EmbedFrame{para_lvl, 0U, false});

    std::vector<BidiClass> types(items.size(), BidiClass::ON);
    std::vector<uint8_t> levels(items.size(), para_lvl);

    /* UAX #9 X1-X8: Explicit Embeddings, Overrides, and Directional Isolates */
    for (size_t i = 0U; i < items.size(); ++i) {
        const auto& lp = items[i].p;
        BidiClass bc = BidiClass::ON;
        if (lp.is_space || lp.is_oof_marker) {
            bc = BidiClass::WS;
        } else {
            (void)first_strong_cp(lp.fragment, bc);
            if (lp.bidi_override) {
                bc = lp.is_rtl ? BidiClass::RLO : BidiClass::LRO;
            }
        }
        const auto top = stk.back();
        auto next_even = [](uint8_t l) -> uint8_t { return static_cast<uint8_t>((l + 2U) & ~1U); };
        auto next_odd = [](uint8_t l) -> uint8_t { return static_cast<uint8_t>((l + 1U) | 1U); };

        if (bc == BidiClass::LRE || bc == BidiClass::LRO || bc == BidiClass::LRI ||
            bc == BidiClass::RLE || bc == BidiClass::RLO || bc == BidiClass::RLI ||
            bc == BidiClass::FSI) {
            uint8_t nl = para_lvl;
            const bool rtl_ctl = (bc == BidiClass::RLE || bc == BidiClass::RLO || bc == BidiClass::RLI);
            if (bc == BidiClass::FSI) {
                nl = top.lvl;
            } else {
                nl = rtl_ctl ? next_odd(top.lvl) : next_even(top.lvl);
            }
            const bool is_iso = (bc == BidiClass::LRI || bc == BidiClass::RLI || bc == BidiClass::FSI);
            const uint8_t ov = (bc == BidiClass::LRO) ? 1U : ((bc == BidiClass::RLO) ? 2U : 0U);
            if (nl <= static_cast<uint8_t>(GRAVITY_BIDI_MAX_DEPTH)) {
                stk.push_back(EmbedFrame{nl, ov, is_iso});
            }
            levels[i] = is_iso ? top.lvl : nl;
            types[i] = is_iso ? BidiClass::ON : BidiClass::BN;
            continue;
        }
        if (bc == BidiClass::PDF && stk.size() > 1U && !top.is_isolate) {
            stk.pop_back();
            levels[i] = stk.back().lvl;
            types[i] = BidiClass::BN;
            continue;
        }
        if (bc == BidiClass::PDI) {
            while (stk.size() > 1U && !stk.back().is_isolate) stk.pop_back();
            if (stk.size() > 1U && stk.back().is_isolate) stk.pop_back();
            levels[i] = stk.back().lvl;
            types[i] = BidiClass::ON;
            continue;
        }
        uint8_t eff_lvl = top.lvl;
        if (top.ov == 1U) bc = BidiClass::L;
        else if (top.ov == 2U) bc = BidiClass::R;
        else if ((eff_lvl % 2U) != lp.bidi_level % 2U && lp.bidi_level > eff_lvl) {
            eff_lvl = lp.bidi_level;
        }
        levels[i] = eff_lvl;
        types[i] = bc;
    }

    /* UAX #9 W1-W7: Weak Types (AL->R, EN/AN resolution) */
    BidiClass last_strong = (para_lvl % 2U) != 0U ? BidiClass::R : BidiClass::L;
    for (size_t i = 0U; i < items.size(); ++i) {
        if (types[i] == BidiClass::AL) types[i] = BidiClass::R;
        if (types[i] == BidiClass::EN && last_strong == BidiClass::AL) types[i] = BidiClass::AN;
        if (types[i] == BidiClass::EN && last_strong == BidiClass::L) types[i] = BidiClass::L;
        if (types[i] == BidiClass::L || types[i] == BidiClass::R || types[i] == BidiClass::AL) {
            last_strong = types[i];
        }
    }

    /* UAX #9 N0: Paired Brackets ((), [], {}) */
    struct BracketEntry { size_t idx; char close_ch; };
    std::vector<BracketEntry> br_stk;
    for (size_t i = 0U; i < items.size(); ++i) {
        if (items[i].p.fragment.size() != 1U) continue;
        const char ch = items[i].p.fragment[0];
        if (ch == '(' || ch == '[' || ch == '{') {
            if (br_stk.size() < static_cast<size_t>(GRAVITY_BIDI_MAX_PAIR_STACK)) {
                br_stk.push_back(BracketEntry{i, ch == '(' ? ')' : (ch == '[' ? ']' : '}')});
            }
        } else if (ch == ')' || ch == ']' || ch == '}') {
            for (size_t j = br_stk.size(); j > 0U; --j) {
                if (br_stk[j - 1U].close_ch == ch) {
                    const size_t open_idx = br_stk[j - 1U].idx;
                    br_stk.resize(j - 1U);
                    const BidiClass emb = (levels[open_idx] % 2U) != 0U ? BidiClass::R : BidiClass::L;
                    BidiClass pair_cls = emb;
                    for (size_t k = open_idx + 1U; k < i; ++k) {
                        if (types[k] == BidiClass::L || types[k] == BidiClass::R) {
                            pair_cls = types[k];
                            if (types[k] == emb) break;
                        }
                    }
                    types[open_idx] = pair_cls;
                    types[i] = pair_cls;
                    break;
                }
            }
        }
    }

    /* UAX #9 N1-N2 + I1-I2: Resolve neutrals and assign final embedding levels */
    for (size_t i = 0U; i < items.size();) {
        if (types[i] == BidiClass::L || types[i] == BidiClass::R ||
            types[i] == BidiClass::EN || types[i] == BidiClass::AN) {
            ++i;
            continue;
        }
        size_t j = i + 1U;
        while (j < items.size() &&
               types[j] != BidiClass::L && types[j] != BidiClass::R &&
               types[j] != BidiClass::EN && types[j] != BidiClass::AN) {
            ++j;
        }
        const BidiClass prev_dir =
            (i > 0U) ? ((types[i - 1U] == BidiClass::L) ? BidiClass::L : BidiClass::R)
                     : (((para_lvl % 2U) != 0U) ? BidiClass::R : BidiClass::L);
        const BidiClass next_dir =
            (j < items.size()) ? ((types[j] == BidiClass::L) ? BidiClass::L : BidiClass::R)
                               : (((para_lvl % 2U) != 0U) ? BidiClass::R : BidiClass::L);
        const BidiClass resolved =
            (prev_dir == next_dir) ? prev_dir : (((para_lvl % 2U) != 0U) ? BidiClass::R : BidiClass::L);
        for (size_t k = i; k < j; ++k) types[k] = resolved;
        i = j;
    }

    uint8_t max_lvl = para_lvl;
    for (size_t i = 0U; i < items.size(); ++i) {
        uint8_t l = levels[i];
        if ((l % 2U) == 0U) {
            if (types[i] == BidiClass::R) l = static_cast<uint8_t>(l + 1U);
            else if (types[i] == BidiClass::AN || types[i] == BidiClass::EN) {
                /* preserve I1 EN=L in LTR, AN=+2 */
                if (types[i] == BidiClass::AN) l = static_cast<uint8_t>(l + 2U);
            }
        } else {
            if (types[i] == BidiClass::L || types[i] == BidiClass::EN || types[i] == BidiClass::AN) {
                l = static_cast<uint8_t>(l + 1U);
            }
        }
        if ((items[i].p.bidi_level % 2U) != (l % 2U) && !items[i].p.is_space && !items[i].p.is_oof_marker) {
            /* Respect piece's explicit stronger direction level when already computed */
            l = std::max(l, items[i].p.bidi_level);
        }
        items[i].p.bidi_level = l;
        if ((l % 2U) != 0U && items[i].p.fragment.size() == 1U) {
            items[i].p.fragment = mirror_rtl_brackets_utf8(items[i].p.fragment);
        }
        max_lvl = std::max(max_lvl, l);
    }

    /* UAX #9 L2: Reverse contiguous runs from max_lvl down to lowest odd level */
    const uint8_t lowest_odd = 1U;
    for (uint8_t lvl = max_lvl; lvl >= lowest_odd; --lvl) {
        size_t start = 0U;
        while (start < items.size()) {
            if (items[start].p.bidi_level < lvl) { ++start; continue; }
            size_t end = start + 1U;
            while (end < items.size() && items[end].p.bidi_level >= lvl) ++end;
            if (end - start > 1U) {
                std::reverse(items.begin() + static_cast<std::ptrdiff_t>(start),
                             items.begin() + static_cast<std::ptrdiff_t>(end));
            }
            start = end;
        }
        if (lvl == 1U) break;
    }
}

bool contains_rtl_utf8(std::string_view s) noexcept {
    size_t i = 0U;
    while (i < s.size()) {
        uint32_t cp = 0U;
        const size_t step = utf8_decode_one(s, i, cp);
        if (is_strong_rtl_cp(cp)) return true;
        i += step;
    }
    return false;
}

std::string reverse_utf8_codepoints(std::string_view s) {
    std::vector<std::string_view> cps;
    size_t i = 0U;
    while (i < s.size()) {
        uint32_t dummy = 0U;
        const size_t step = utf8_decode_one(s, i, dummy);
        cps.push_back(s.substr(i, step));
        i += step;
    }
    std::string out;
    out.reserve(s.size());
    for (auto it = cps.rbegin(); it != cps.rend(); ++it) {
        out.append(*it);
    }
    return out;
}

struct LinePiece {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    std::string fragment;
    float width = 0.0F;
    float height = 0.0F;
    bool is_rtl = false;
    bool is_atomic = false;
    bool is_oof_marker = false;
    bool is_space = false;
    bool bidi_override = false;
    uint8_t bidi_level = 0U;
    float ascent = 0.0F;
    bool has_preceding_logical_in_flow = false;
    uint8_t vertical_align = 0U;
    bool is_ib_block = false;
    float inline_left_inset = 0.0F;
    float inline_right_inset = 0.0F;
    float vertical_align_px = 0.0F;
};

constexpr uint8_t kVaBaseline = 0U;
constexpr uint8_t kVaTop = 1U;
constexpr uint8_t kVaMiddle = 2U;
constexpr uint8_t kVaBottom = 3U;
constexpr uint8_t kVaTextTop = 4U;
constexpr uint8_t kVaTextBottom = 5U;
constexpr uint8_t kVaLength = 6U;
constexpr uint8_t kVaSub = 7U;
constexpr uint8_t kVaSuper = 8U;

float compute_parent_x_height_px(const GravityLayoutTree* tree,
                                 GravityBoxId container_box,
                                 const GravityLayoutOptions& opts) noexcept {
    if (tree == nullptr || container_box == GRAVITY_BOX_INVALID || container_box >= tree->boxes.size()) {
        return 0.0F;
    }
    const BoxRecord& cbox = tree->boxes[container_box];
    if (cbox.style.font_size_px <= 0.0F) return 0.0F;
    const GravityComputedStyleExt* pex = box_ext(tree, container_box);
    const bool p_ahem = !font_is_explicit_non_ahem(pex);
    if (p_ahem) {
        return cbox.style.font_size_px *
               static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
               static_cast<float>(GRAVITY_AHEM_ASCENT_DEN);
    }
    if (opts.text_port.ex_height_family != nullptr) {
        const char* fam = (pex != nullptr && pex->font_family[0] != '\0') ? pex->font_family : nullptr;
        const size_t flen = fam != nullptr ? std::strlen(fam) : 0U;
        const float real_ex = opts.text_port.ex_height_family(
            cbox.style.font_size_px, cbox.style.font_weight, fam, flen, false, opts.text_port.user_ctx);
        if (real_ex > 0.0F) return real_ex;
    }
    return cbox.style.font_size_px *
           static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_NUM) /
           static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_DEN);
}

float compute_valign_baseline_shift_px(const BoxRecord& item_box,
                                       const GravityComputedStyleExt* item_ex,
                                       uint8_t valign,
                                       float piece_va_px,
                                       float parent_font_size_px) noexcept {
    if (valign == kVaLength) {
        if (item_ex != nullptr && item_ex->vertical_align == kVaLength) {
            return resolve_length_px(item_ex->vertical_align_length, item_box.style.line_height_px, 0.0F);
        }
        return piece_va_px;
    }
    const float ref_fs = parent_font_size_px > 0.0F ? parent_font_size_px : item_box.style.font_size_px;
    if (valign == kVaSub) {
        return -(ref_fs * static_cast<float>(GRAVITY_CSS_VERTICAL_ALIGN_SUB_NUM) /
                 static_cast<float>(GRAVITY_CSS_VERTICAL_ALIGN_SUB_DEN));
    }
    if (valign == kVaSuper) {
        return ref_fs * static_cast<float>(GRAVITY_CSS_VERTICAL_ALIGN_SUPER_NUM) /
               static_cast<float>(GRAVITY_CSS_VERTICAL_ALIGN_SUPER_DEN);
    }
    return 0.0F;
}

float text_piece_ascent(const BoxRecord& b, float piece_h) noexcept {
    const float fs = b.style.font_size_px;
    const float half_lead = (piece_h - fs) * kHalf;
    const float raw_asc = fs * static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                          static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    return half_lead + std::round(raw_asc);
}

bool relative_cb_has_definite_height(const GravityLayoutTree* tree,
                                     GravityBoxId box,
                                     float cb_content_h) noexcept {
    if (cb_content_h > 0.0F) return true;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) return false;
    GravityBoxId anc = tree->boxes[box].parent;
    size_t guard = 0U;
    while (anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size() &&
           tree->boxes[anc].kind == GRAVITY_BOX_ANONYMOUS_BLOCK &&
           guard < tree->boxes.size()) {
        anc = tree->boxes[anc].parent;
        ++guard;
    }
    if (anc == GRAVITY_BOX_INVALID || anc >= tree->boxes.size()) return false;
    const GravityCssLength h = tree->boxes[anc].style.height;
    return h.unit == GRAVITY_LEN_PX ||
           (h.unit == GRAVITY_LEN_CALC && std::fabs(h.percent) <= kFlowEps);
}

bool is_atomic_inline_box(const BoxRecord& b) noexcept {
    if (b.kind == GRAVITY_BOX_INLINE_BLOCK) return true;
    if ((b.kind == GRAVITY_BOX_FLEX || b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_TABLE) &&
        is_inline_display(b.style.display)) {
        return true;
    }
    return false;
}

float compute_vert_box_over_offset(const GravityLayoutTree* tree,
                                   GravityBoxId box,
                                   bool use_last_line,
                                   bool over_is_left) noexcept {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) return 0.0F;
    const BoxRecord& root = tree->boxes[box];
    const float tot_w = root.border_box.width + root.margin.left + root.margin.right;
    const GravityComputedStyleExt* rex = box_ext(tree, box);
    if (rex == nullptr || !is_vertical_writing_mode(rex->writing_mode)) {
        return tot_w;
    }
    const bool vert_central =
        !over_is_left &&
        rex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
        rex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
        rex->writing_mode != GRAVITY_WM_SIDEWAYS_RL;
    auto box_clips_ov = [&](const BoxRecord& br, const GravityComputedStyleExt* bx) noexcept -> bool {
        return br.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
               br.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
               (bx != nullptr && (bx->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                                  bx->overflow_y != GRAVITY_OVERFLOW_VISIBLE));
    };
    if (root.kind == GRAVITY_BOX_INLINE_BLOCK && box_clips_ov(root, rex)) {
        return vert_central ? (tot_w * kHalf) : tot_w;
    }

    const float over_edge_x =
        over_is_left ? (root.border_box.x - root.margin.left)
                     : (root.border_box.x + root.border_box.width + root.margin.right);
    struct VertOverFrame {
        GravityBoxId id = GRAVITY_BOX_INVALID;
        bool is_fb = false;
    };
    std::vector<VertOverFrame> stack{VertOverFrame{box, false}};
    const size_t max_visits = tree->boxes.size() * 2U;
    size_t visits = 0U;
    while (!stack.empty() && visits < max_visits) {
        const VertOverFrame vf = stack.back();
        const GravityBoxId cur_id = vf.id;
        stack.pop_back();
        ++visits;
        const BoxRecord& b = tree->boxes[cur_id];
        if (vf.is_fb) {
            const float under_edge_x =
                over_is_left ? (b.border_box.x + b.border_box.width + b.margin.right)
                             : (b.border_box.x - b.margin.left);
            return over_is_left ? (under_edge_x - over_edge_x) : (over_edge_x - under_edge_x);
        }
        if (b.kind == GRAVITY_BOX_TEXT) {
            if (b.border_box.width > 0.0F && !b.text.empty()) {
                const GravityComputedStyleExt* bx = box_ext(tree, cur_id);
                const float line_w = std::min(b.border_box.width,
                                              std::max(b.style.font_size_px, b.style.line_height_px));
                const bool rl_blk = (bx != nullptr && is_vertical_rl_order(bx->writing_mode));
                const bool pick_right = (rl_blk != use_last_line);
                const float line_x = pick_right ? (b.border_box.x + b.border_box.width - line_w)
                                                : b.border_box.x;
                const bool use_alphabetic =
                    (bx == nullptr || bx->text_orientation != GRAVITY_TEXT_ORIENT_UPRIGHT);
                float base_x = line_x + line_w * kHalf;
                if (use_alphabetic) {
                    const float asc_in_run = text_piece_ascent(b, line_w);
                    const bool asc_left = (bx != nullptr && bx->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                    base_x = asc_left ? (line_x + asc_in_run)
                                      : (line_x + line_w - asc_in_run);
                }
                return over_is_left ? (base_x - over_edge_x) : (over_edge_x - base_x);
            }
            continue;
        }
        if (b.kind == GRAVITY_BOX_INLINE_BLOCK && cur_id != box) {
            const GravityComputedStyleExt* bx = box_ext(tree, cur_id);
            if (bx == nullptr || !is_vertical_writing_mode(bx->writing_mode) || box_clips_ov(b, bx)) {
                const float under_edge_x =
                    over_is_left ? (b.border_box.x + b.border_box.width + b.margin.right)
                                 : (b.border_box.x - b.margin.left);
                return over_is_left ? (under_edge_x - over_edge_x) : (over_edge_x - under_edge_x);
            }
        }
        std::vector<GravityBoxId> children;
        bool child_last = use_last_line;
        select_container_baseline_children(tree, b, true, use_last_line, children, child_last);
        if (children.empty()) continue;
        if (b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_FLEX) {
            const GravityBoxId fb_item = child_last ? children.back() : children.front();
            stack.push_back(VertOverFrame{fb_item, true});
        }
        if (child_last) {
            for (GravityBoxId ch : children) stack.push_back(VertOverFrame{ch, false});
        } else {
            for (size_t i = children.size(); i > 0U; --i) stack.push_back(VertOverFrame{children[i - 1U], false});
        }
    }
    return vert_central ? (tot_w * kHalf) : tot_w;
}

void tokenize_inline_pieces(GravityLayoutTree* tree,
                            const GravityStyleTree* styles,
                            GravityBoxId box,
                            float avail_width,
                            const GravityLayoutOptions& opts,
                            size_t depth,
                            FloatTracker* inherited_floats,
                            std::vector<LinePiece>& out_pieces,
                            uint8_t inherited_valign = 0U,
                            float avail_height = 0.0F,
                            std::vector<GravityBoxId>* out_inline_floats = nullptr,
                            float inherited_valign_px = 0.0F) {
    const BoxRecord& b = tree->boxes[box];
    if (is_out_of_flow(b)) {
        if (!tree->boxes[box].oof_queued) {
            tree->boxes[box].oof_queued = true;
            tree->deferred_oof_boxes.push_back(box);
        }
        const bool parent_rtl =
            (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
             tree->boxes[b.parent].style.direction == GRAVITY_DIRECTION_RTL);
        const uint8_t marker_lvl =
            static_cast<uint8_t>(parent_rtl ? GRAVITY_BIDI_LEVEL_RTL : GRAVITY_BIDI_LEVEL_LTR);
        out_pieces.push_back(LinePiece{box, "", 0.0F, 0.0F, parent_rtl, false, true, false, false,
                                       marker_lvl});
        return;
    }
    /* CSS 2.2 §9.5: floated elements inside inline boxes are taken out of normal inline flow
       and placed against the enclosing BFC float context without adding line-box height. */
    if (b.style.float_mode != GRAVITY_FLOAT_NONE && out_inline_floats != nullptr) {
        out_inline_floats->push_back(box);
        return;
    }
    if (b.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
        gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BR) {
        out_pieces.push_back(
            LinePiece{box, "\n", 0.0F, b.style.line_height_px, false, false, false, false, false, 0U});
        return;
    }
    if (b.kind == GRAVITY_BOX_TEXT) {
        const GravityComputedStyleExt* ex = box_ext(tree, box);
        const float ls = ex != nullptr ? ex->letter_spacing_px : 0.0F;
        const float ws = ex != nullptr ? ex->word_spacing_px : 0.0F;
        const bool bidi_ov = ex != nullptr && ex->unicode_bidi_override;
        const bool non_ahem = font_is_explicit_non_ahem(ex);
        const std::string& txt = b.text;
        const bool is_vert_text = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        const bool vert_central_text =
            is_vert_text &&
            ex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
            ex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
            ex->writing_mode != GRAVITY_WM_SIDEWAYS_RL;
        const float txt_asc = vert_central_text ? (b.style.line_height_px * kHalf)
                                                : text_piece_ascent(b, b.style.line_height_px);
        const bool is_upright_text =
            is_vert_text && (ex->text_orientation == GRAVITY_TEXT_ORIENT_UPRIGHT);
        auto measure_frag = [&](std::string_view frag) -> float {
            if (is_vert_text && !frag.empty()) {
                float total_adv = 0.0F;
                size_t p = 0U;
                bool any_special = is_upright_text;
                if (!any_special) {
                    while (p < frag.size()) {
                        uint32_t cp = 0U;
                        const size_t st = utf8_decode_one(frag, p, cp);
                        if (cp >= kCjkBreakStart && cp <= kCjkBreakEnd) {
                            any_special = true;
                            break;
                        }
                        p += st;
                    }
                }
                if (any_special) {
                    p = 0U;
                    while (p < frag.size()) {
                        uint32_t cp = 0U;
                        const size_t st = utf8_decode_one(frag, p, cp);
                        const bool cp_upright =
                            is_upright_text || (cp >= kCjkBreakStart && cp <= kCjkBreakEnd);
                        if (cp_upright) {
                            total_adv += b.style.font_size_px;
                        } else {
                            const float wf_ch = (ex != nullptr) ? ex->loaded_font_ch_ratio : 0.0F;
                            total_adv += measure_text(opts, frag.substr(p, st),
                                                      b.style.font_size_px, b.style.font_weight,
                                                      0.0F, ws, non_ahem, wf_ch, ex)
                                             .width_px;
                        }
                        p += st;
                    }
                    return total_adv;
                }
            }
            float w = 0.0F;
            const float wf_ch = (ex != nullptr) ? ex->loaded_font_ch_ratio : 0.0F;
            const bool has_fam_shape = (opts.shaping_port.shape_run_family != nullptr);
            if (has_fam_shape && wf_ch < 0.95F) {
                const bool rtl_frag = (b.style.direction == GRAVITY_DIRECTION_RTL) ||
                                      contains_rtl_utf8(frag);
                const char* fam = (ex != nullptr && ex->font_family[0] != '\0') ? ex->font_family : nullptr;
                const size_t fam_len = (fam != nullptr) ? std::strlen(fam) : 0U;
                const bool ital = (ex != nullptr && ex->font_italic);
                opts.shaping_port.shape_run_family(
                    frag.data(), frag.size(), b.style.font_size_px, b.style.font_weight,
                    rtl_frag ? GRAVITY_DIRECTION_RTL : b.style.direction, fam, fam_len, ital,
                    &w, opts.shaping_port.user_ctx);
                if (ls != 0.0F && frag.size() > 1U) {
                    w += ls * static_cast<float>(frag.size() - 1U);
                }
                if (ws != 0.0F) {
                    for (char c : frag) {
                        if (c == ' ' || c == '\t') w += ws;
                    }
                }
            } else if (!non_ahem && wf_ch <= 0.0F && opts.shaping_port.shape_run != nullptr) {
                const bool rtl_frag = (b.style.direction == GRAVITY_DIRECTION_RTL) ||
                                      contains_rtl_utf8(frag);
                opts.shaping_port.shape_run(
                    frag.data(), frag.size(), b.style.font_size_px, b.style.font_weight,
                    rtl_frag ? GRAVITY_DIRECTION_RTL : b.style.direction, &w,
                    opts.shaping_port.user_ctx);
                if (ls != 0.0F && frag.size() > 1U) {
                    w += ls * static_cast<float>(frag.size() - 1U);
                }
            } else {
                w = measure_text(opts, frag, b.style.font_size_px, b.style.font_weight, ls, ws,
                                 non_ahem, wf_ch, ex)
                        .width_px;
            }
            return w;
        };

        if (b.style.white_space == GRAVITY_WHITE_SPACE_NOWRAP) {
            size_t i = 0U;
            while (i < txt.size()) {
                const size_t s = i;
                if (txt[i] == ' ' || txt[i] == '\t' || txt[i] == '\n') {
                    ++i;
                    const bool rtl_p = (b.style.direction == GRAVITY_DIRECTION_RTL);
                    out_pieces.push_back(LinePiece{box, " ", measure_frag(" "),
                                                   b.style.line_height_px, rtl_p, false, false, true,
                                                   bidi_ov, static_cast<uint8_t>(rtl_p ? 1U : 0U),
                                                   txt_asc, false, inherited_valign});
                    continue;
                }
                while (i < txt.size() && txt[i] != ' ' && txt[i] != '\t' && txt[i] != '\n') ++i;
                const std::string_view raw_frag(txt.data() + s, i - s);
                const bool rtl_piece =
                    (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(raw_frag);
                std::string frag = (bidi_ov && b.style.direction == GRAVITY_DIRECTION_RTL)
                                       ? reverse_utf8_codepoints(raw_frag)
                                       : std::string(raw_frag);
                uint32_t first_cp = 0U;
                (void)utf8_decode_one(frag, 0U, first_cp);
                uint8_t lvl = 0U;
                if (b.style.direction == GRAVITY_DIRECTION_RTL) {
                    lvl = (!bidi_ov && !contains_rtl_utf8(frag) && is_strong_ltr_cp(first_cp)) ? 2U : 1U;
                } else if (contains_rtl_utf8(frag)) {
                    lvl = 1U;
                }
                out_pieces.push_back(LinePiece{box, frag, measure_frag(frag), b.style.line_height_px,
                                               rtl_piece, false, false, false, bidi_ov, lvl, txt_asc,
                                               false, inherited_valign, false, 0.0F, 0.0F,
                                               inherited_valign_px});
            }
            return;
        }

        uint8_t lb_mode = kLineBreakNormal;
        bool is_ja_or_zh = false;
        if (styles != nullptr) {
            GravityBoxId cur_lb = box;
            while (cur_lb != GRAVITY_BOX_INVALID && cur_lb < tree->boxes.size()) {
                const GravityNodeId dn = tree->boxes[cur_lb].dom_node;
                if (dn != GRAVITY_NODE_INVALID) {
                    if (gravity_dom_node_kind(tree->document, dn) == GRAVITY_NODE_ELEMENT) {
                        lb_mode = gravity_css_line_break_mode_for_node(styles, dn);
                        is_ja_or_zh = is_lang_ja_or_zh(tree->document, dn);
                        break;
                    }
                }
                cur_lb = tree->boxes[cur_lb].parent;
            }
        }
        size_t i = 0U;
        while (i < txt.size()) {
            if (txt[i] == '\n') {
                out_pieces.push_back(
                    LinePiece{box, "\n", 0.0F, b.style.line_height_px, false, false, false, false, bidi_ov, 0U});
                ++i;
                continue;
            }
            const size_t s = i;
            if (txt[i] == ' ' || txt[i] == '\t') {
                ++i;
                const std::string_view frag(txt.data() + s, i - s);
                const bool rtl_p = (b.style.direction == GRAVITY_DIRECTION_RTL);
                out_pieces.push_back(LinePiece{box, std::string(frag), measure_frag(frag),
                                               b.style.line_height_px, rtl_p, false, false, true,
                                               bidi_ov, static_cast<uint8_t>(rtl_p ? 1U : 0U),
                                               txt_asc, false, inherited_valign, false, 0.0F, 0.0F,
                                               inherited_valign_px});
                continue;
            }

            /* UAX #14 + CSS Text 3 §5.3 break chunk with kinsoku shori rules */
            while (i < txt.size() && txt[i] != ' ' && txt[i] != '\t' && txt[i] != '\n') {
                uint32_t cp = 0U;
                const size_t step = utf8_decode_one(txt, i, cp);
                if (cp == kZeroWidthSpace) {
                    if (i == s) i += step;
                    break;
                }
                const bool is_lb_cls = is_cjk_line_break_class_char(cp);
                const bool is_cjk = (cp >= kCjkBreakStart && cp <= kCjkBreakEnd) || is_lb_cls;
                if (is_cjk) {
                    if (i > s) {
                        if (is_break_before_forbidden(cp, lb_mode, is_ja_or_zh)) {
                            i += step;
                            continue;
                        }
                        break;
                    }
                    i += step;
                    while (i < txt.size() && txt[i] != ' ' && txt[i] != '\t' && txt[i] != '\n') {
                        uint32_t ncp = 0U;
                        const size_t nstep = utf8_decode_one(txt, i, ncp);
                        if (!is_break_before_forbidden(ncp, lb_mode, is_ja_or_zh)) break;
                        i += nstep;
                    }
                    break;
                }
                if (cp == '-') {
                    i += step;
                    break;
                }
                i += step;
            }
            std::string_view raw_frag(txt.data() + s, i - s);
            if (raw_frag.size() == 3U) {
                uint32_t cp = 0U;
                utf8_decode_one(raw_frag, 0U, cp);
                if (cp == kZeroWidthSpace) continue;
            }
            const bool rtl_piece =
                (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(raw_frag);
            std::string frag = (bidi_ov && b.style.direction == GRAVITY_DIRECTION_RTL)
                                   ? reverse_utf8_codepoints(raw_frag)
                                   : std::string(raw_frag);
            uint8_t lvl = 0U;
            if (b.style.direction == GRAVITY_DIRECTION_RTL) {
                uint32_t first_cp = 0U;
                (void)utf8_decode_one(frag, 0U, first_cp);
                lvl = (!bidi_ov && !contains_rtl_utf8(frag) && is_strong_ltr_cp(first_cp))
                          ? static_cast<uint8_t>(GRAVITY_BIDI_LEVEL_EMBED_LTR)
                          : static_cast<uint8_t>(GRAVITY_BIDI_LEVEL_RTL);
            } else if (contains_rtl_utf8(frag)) {
                lvl = static_cast<uint8_t>(GRAVITY_BIDI_LEVEL_RTL);
            }
            out_pieces.push_back(LinePiece{box, frag, measure_frag(frag), b.style.line_height_px,
                                           rtl_piece, false, false, false, bidi_ov, lvl, txt_asc,
                                           false, inherited_valign, false, 0.0F, 0.0F,
                                           inherited_valign_px});
        }
        return;
    }

    if (is_atomic_inline_box(b)) {
        tree->boxes[box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        const bool has_explicit_w =
            (b.style.width.unit != GRAVITY_LEN_AUTO && b.style.width.unit != GRAVITY_LEN_NONE);
        layout_box_node(tree, styles, box, avail_width, avail_height,
                        has_explicit_w, opts, depth + 1U,
                        inherited_floats, 0.0F, nullptr);
        const BoxRecord& after = tree->boxes[box];
        const float tot_w = after.border_box.width + after.margin.left + after.margin.right;
        const float tot_h = after.border_box.height + after.margin.top + after.margin.bottom;
        const GravityComputedStyleExt* aex = box_ext(tree, box);
        const uint8_t valign = aex != nullptr ? aex->vertical_align : 0U;
        const GravityComputedStyleExt* pex =
            (after.parent != GRAVITY_BOX_INVALID) ? box_ext(tree, after.parent) : nullptr;
        const bool p_vert = (pex != nullptr && is_vertical_writing_mode(pex->writing_mode));
        float atomic_asc = 0.0F;
        if (valign == kVaBaseline || valign == kVaLength || valign == kVaSub || valign == kVaSuper) {
            const bool use_last = (after.kind == GRAVITY_BOX_INLINE_BLOCK);
            if (p_vert) {
                const bool over_is_left = (pex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                atomic_asc = compute_vert_box_over_offset(tree, box, use_last, over_is_left);
            } else {
                atomic_asc =
                    after.margin.top + compute_box_baseline_offset(tree, box, use_last, nullptr);
            }
        }
        const float atomic_va_px =
            (valign == kVaLength && aex != nullptr)
                ? resolve_length_px(aex->vertical_align_length, after.style.line_height_px, 0.0F)
                : 0.0F;
        out_pieces.push_back(LinePiece{box, "", tot_w, tot_h,
                                       after.style.direction == GRAVITY_DIRECTION_RTL, true, false,
                                       false, false,
                                       static_cast<uint8_t>(after.style.direction == GRAVITY_DIRECTION_RTL
                                                                ? GRAVITY_BIDI_LEVEL_RTL
                                                                : GRAVITY_BIDI_LEVEL_LTR),
                                       atomic_asc, false, valign, false, 0.0F, 0.0F, atomic_va_px});
        return;
    }

    const GravityComputedStyleExt* cur_ex = box_ext(tree, box);
    if (b.kind != GRAVITY_BOX_INLINE && b.kind != GRAVITY_BOX_ANONYMOUS_BLOCK &&
        !is_inline_display(b.style.display)) {
        /* CSS 2.2 §9.2.1.1: block-level child inside an inline container (IB split) */
        const BoxRecord* pbox = (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size())
                                    ? &tree->boxes[b.parent]
                                    : nullptr;
        const GravityComputedStyleExt* pex =
            (b.parent != GRAVITY_BOX_INVALID) ? box_ext(tree, b.parent) : nullptr;
        const bool p_vert = (pex != nullptr && is_vertical_writing_mode(pex->writing_mode));
        bool need_leading_nl = false;
        for (size_t k = out_pieces.size(); k > 0U; --k) {
            const LinePiece& prev = out_pieces[k - 1U];
            if (prev.is_oof_marker || prev.is_space) continue;
            need_leading_nl = (prev.fragment != "\n");
            break;
        }
        if (need_leading_nl) {
            out_pieces.push_back(LinePiece{box, "\n", 0.0F, b.style.line_height_px, false, false, false,
                                           false, false, 0U});
        }
        tree->boxes[box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        const float cw_arg = p_vert ? 0.0F : avail_width;
        const float ch_arg = p_vert ? avail_width : 0.0F;
        layout_box_node(tree, styles, box, cw_arg, ch_arg, !p_vert, opts, depth + 1U,
                        inherited_floats, 0.0F, nullptr);
        const BoxRecord& after = tree->boxes[box];
        const float tot_w = after.border_box.width + after.margin.left + after.margin.right;
        const float tot_h = after.border_box.height + after.margin.top + after.margin.bottom;
        const bool ib_rtl = (pbox != nullptr) ? (pbox->style.direction == GRAVITY_DIRECTION_RTL)
                                              : (after.style.direction == GRAVITY_DIRECTION_RTL);
        LinePiece ibp{box, "", tot_w, tot_h, ib_rtl, true, false, false, false,
                      static_cast<uint8_t>(ib_rtl ? GRAVITY_BIDI_LEVEL_RTL : GRAVITY_BIDI_LEVEL_LTR),
                      tot_h, false, 0U, true};
        out_pieces.push_back(std::move(ibp));
        out_pieces.push_back(LinePiece{box, "\n", 0.0F, b.style.line_height_px, false, false, false,
                                       false, false, 0U});
        return;
    }
    const bool has_own_valign =
        (b.kind == GRAVITY_BOX_INLINE && cur_ex != nullptr && cur_ex->vertical_align != kVaBaseline);
    const uint8_t next_valign = has_own_valign ? cur_ex->vertical_align : inherited_valign;
    const float next_valign_px =
        has_own_valign
            ? ((cur_ex->vertical_align == kVaLength)
                   ? resolve_length_px(cur_ex->vertical_align_length, b.style.line_height_px, 0.0F)
                   : 0.0F)
            : inherited_valign_px;
    float edge_start = 0.0F;
    float edge_end = 0.0F;
    bool inl_vert = false;
    bool rtl_i = false;
    if (b.kind == GRAVITY_BOX_INLINE) {
        inl_vert = (cur_ex != nullptr && is_vertical_writing_mode(cur_ex->writing_mode));
        const GravityEdgeSizes ep = resolve_box_edges_px(tree, box, false, avail_width);
        const GravityEdgeSizes eb = resolve_edges_px(b.style.border_width, avail_width);
        const GravityEdgeSizes em = resolve_box_edges_px(tree, box, true, avail_width);
        tree->boxes[box].padding = ep;
        tree->boxes[box].border = eb;
        if (inl_vert) {
            edge_start = em.top + eb.top + ep.top;
            edge_end = ep.bottom + eb.bottom + em.bottom;
        } else {
            rtl_i = (b.style.direction == GRAVITY_DIRECTION_RTL);
            edge_start = rtl_i ? (em.right + eb.right + ep.right) : (em.left + eb.left + ep.left);
            edge_end = rtl_i ? (ep.left + eb.left + em.left) : (ep.right + eb.right + em.right);
        }
    }
    const size_t start_idx = out_pieces.size();
    for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        tokenize_inline_pieces(tree, styles, ch, avail_width, opts, depth, inherited_floats,
                               out_pieces, next_valign, avail_height, out_inline_floats, next_valign_px);
    }
    if (b.kind == GRAVITY_BOX_INLINE && (edge_start != 0.0F || edge_end != 0.0F)) {
        size_t first_in_flow = SIZE_MAX;
        size_t last_in_flow = SIZE_MAX;
        for (size_t pi = start_idx; pi < out_pieces.size(); ++pi) {
            if (out_pieces[pi].is_oof_marker || out_pieces[pi].fragment == "\n") continue;
            if (first_in_flow == SIZE_MAX) first_in_flow = pi;
            last_in_flow = pi;
        }
        if (first_in_flow != SIZE_MAX) {
            out_pieces[first_in_flow].width = std::max(0.0F, out_pieces[first_in_flow].width + edge_start);
            out_pieces[last_in_flow].width = std::max(0.0F, out_pieces[last_in_flow].width + edge_end);
            if (!inl_vert) {
                if (rtl_i) {
                    out_pieces[first_in_flow].inline_right_inset += edge_start;
                    out_pieces[last_in_flow].inline_left_inset += edge_end;
                } else {
                    out_pieces[first_in_flow].inline_left_inset += edge_start;
                    out_pieces[last_in_flow].inline_right_inset += edge_end;
                }
            }
        }
    }
}

void resolve_horizontal_block_constraints(GravityLayoutTree* tree,
                                          GravityBoxId box_id,
                                          float container_content_width,
                                          bool has_definite_width,
                                          float definite_content_height = -1.0F,
                                          float parent_content_height = -1.0F) noexcept {
    BoxRecord& b = tree->boxes[box_id];
    const GravityComputedStyleExt* pex =
        (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size())
            ? box_ext(tree, b.parent)
            : nullptr;
    const bool par_vert = (pex != nullptr && is_vertical_writing_mode(pex->writing_mode));
    const float par_vert_basis =
        (parent_content_height >= 0.0F)
            ? parent_content_height
            : (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
                       tree->boxes[b.parent].content_box.height > 0.0F
                   ? tree->boxes[b.parent].content_box.height
                   : container_content_width);
    const float pct_edge_basis = par_vert ? par_vert_basis : container_content_width;
    const GravityEdgeSizes eff_pad = b.oof_width_pre_resolved ? b.padding : resolve_box_edges_px(tree, box_id, false, pct_edge_basis);
    b.padding = eff_pad;
    if (b.kind == GRAVITY_BOX_TABLE && b.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE) {
        b.padding = GravityEdgeSizes{};
    }
    b.border = b.oof_width_pre_resolved ? b.border : resolve_edges_px(b.style.border_width, pct_edge_basis);
    b.margin = resolve_box_edges_px(tree, box_id, true, pct_edge_basis);

    const GravityComputedStyleExt* ex = box_ext(tree, box_id);
    const GravityEdgeSizes intr_pad =
        (b.kind == GRAVITY_BOX_TABLE && b.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE)
            ? GravityEdgeSizes{}
            : resolve_box_edges_px(tree, box_id, false, 0.0F);
    const float h_chrome = b.padding.left + b.padding.right + b.border.left + b.border.right;
    const float intr_h_chrome = intr_pad.left + intr_pad.right + b.border.left + b.border.right;
    const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
    const bool width_auto = (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
    const bool is_button_el =
        (tree->document != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
         gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BUTTON);
    const bool shrink_table =
        (width_auto && !b.is_stretched_grid_item &&
         (b.kind == GRAVITY_BOX_TABLE || is_button_el));
    const float intr_ratio =
        (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
            ? ex->aspect_ratio
            : ((b.has_intrinsic_ratio && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                   ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                   : 0.0F);
    const bool use_ratio_for_width =
        width_auto && definite_content_height >= 0.0F && (!has_definite_width || b.has_intrinsic_hint) &&
        intr_ratio > 0.0F;
    const bool is_intr_kw =
        (b.style.width.unit == GRAVITY_LEN_MIN_CONTENT ||
         b.style.width.unit == GRAVITY_LEN_MAX_CONTENT ||
         b.style.width.unit == GRAVITY_LEN_FIT_CONTENT);
    const GravityComputedStyleExt* wex = box_ext(tree, box_id);
    const bool has_cs_width =
        (wex != nullptr &&
         (wex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) != 0U &&
         tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID);
    const bool has_cs_minmax_w =
        (wex != nullptr &&
         (wex->calc_size_mask &
          static_cast<uint8_t>((1U << GRAVITY_CALCSIZE_SLOT_MIN_WIDTH) |
                               (1U << GRAVITY_CALCSIZE_SLOT_MAX_WIDTH))) != 0U);
    const IntrinsicSizes intr =
        (is_intr_kw || shrink_table || has_cs_width || has_cs_minmax_w ||
         (!has_definite_width && width_auto && !use_ratio_for_width && !b.has_intrinsic_hint) ||
         b.style.min_width.unit == GRAVITY_LEN_MIN_CONTENT ||
         b.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT ||
         b.style.min_width.unit == GRAVITY_LEN_FIT_CONTENT ||
         b.style.min_width.unit == GRAVITY_LEN_STRETCH ||
         b.style.max_width.unit == GRAVITY_LEN_MIN_CONTENT ||
         b.style.max_width.unit == GRAVITY_LEN_MAX_CONTENT ||
         b.style.max_width.unit == GRAVITY_LEN_FIT_CONTENT ||
         b.style.max_width.unit == GRAVITY_LEN_STRETCH)
            ? compute_intrinsic_sizes(tree, box_id, tree->options, true, false)
            : IntrinsicSizes{};

    float content_w = 0.0F;
    if (b.style.width.unit == GRAVITY_LEN_MIN_CONTENT) {
        const float target_b = std::max(0.0F, intr.min_content_width - intr_h_chrome);
        content_w = clamp_dimension_box(tree, box_id, true, target_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.style.width.unit == GRAVITY_LEN_MAX_CONTENT) {
        const float target_b = std::max(0.0F, intr.max_content_width - intr_h_chrome);
        content_w = clamp_dimension_box(tree, box_id, true, target_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.style.width.unit == GRAVITY_LEN_FIT_CONTENT) {
        const float min_b = std::max(0.0F, intr.min_content_width - intr_h_chrome);
        const float max_b = std::max(min_b, intr.max_content_width - intr_h_chrome);
        const bool par_def_fit_w =
            (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
             ((tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_AUTO &&
               tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_NONE &&
               tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_MAX_CONTENT) ||
              tree->boxes[b.parent].style.max_width.unit == GRAVITY_LEN_PX ||
              tree->boxes[b.parent].oof_width_pre_resolved));
        float avail_b =
            (has_definite_width && (container_content_width > 0.0F || par_def_fit_w))
                ? std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right)
                : max_b;
        GravityCssLength fc_lim{};
        if (tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
            gravity_css_fit_content_limit(tree->styles, b.dom_node,
                                          static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_WIDTH), &fc_lim)) {
            float lim_px =
                resolve_box_prop_px(tree, box_id, "width", fc_lim, container_content_width, max_b);
            if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                lim_px = std::max(0.0F, lim_px - h_chrome);
            }
            avail_b = std::max(0.0F, lim_px);
        }
        const float fit_b = std::max(min_b, std::min(max_b, avail_b));
        content_w = clamp_dimension_box(tree, box_id, true, fit_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.style.width.unit == GRAVITY_LEN_STRETCH) {
        float eff_ml = b.margin.left;
        float eff_mr = b.margin.right;
        compute_stretch_effective_margins(tree, box_id, true, eff_ml, eff_mr, eff_ml, eff_mr);
        const float stretch_avail =
            std::max(0.0F, container_content_width - h_chrome - eff_ml - eff_mr);
        content_w = clamp_dimension_box(tree, box_id, true, stretch_avail, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (!width_auto) {
        float specified = resolve_box_prop_px(tree, box_id, "width", b.style.width,
                                              container_content_width, container_content_width);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            specified = std::max(0.0F, specified - h_chrome);
        }
        content_w = clamp_dimension_box(tree, box_id, true, specified, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (use_ratio_for_width) {
        const float ref_h = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                ? (definite_content_height + v_chrome)
                                : definite_content_height;
        float ratio_w = ref_h * intr_ratio;
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            ratio_w = std::max(0.0F, ratio_w - h_chrome);
        }
        content_w = clamp_dimension_box(tree, box_id, true, ratio_w, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.has_intrinsic_hint) {
        float intr_def_w = std::max(0.0F, b.intrinsic_hint_w);
        if (b.has_intrinsic_ratio_only && !has_definite_width && container_content_width > 0.0F &&
            b.style.float_mode == GRAVITY_FLOAT_NONE && b.parent != GRAVITY_BOX_INVALID &&
            b.parent < tree->boxes.size() && tree->boxes[b.parent].kind != GRAVITY_BOX_FLEX &&
            tree->boxes[b.parent].kind != GRAVITY_BOX_GRID) {
            intr_def_w = std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right);
        }
        content_w = clamp_dimension_box(tree, box_id, true, intr_def_w, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (!has_definite_width || shrink_table) {
        const float min_b = std::max(0.0F, intr.min_content_width - intr_h_chrome);
        const float max_b = std::max(min_b, intr.max_content_width - intr_h_chrome);
        const bool par_def_shrink_w =
            (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
             ((tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_AUTO &&
               tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_NONE &&
               tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_MAX_CONTENT) ||
              tree->boxes[b.parent].style.max_width.unit == GRAVITY_LEN_PX ||
              tree->boxes[b.parent].oof_width_pre_resolved));
        const float avail_b =
            (container_content_width > 0.0F || (container_content_width >= 0.0F && par_def_shrink_w))
                ? std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right)
                : max_b;
        const float shrink_b = std::max(min_b, std::min(max_b, avail_b));
        content_w = clamp_dimension_box(tree, box_id, true, shrink_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
        if (b.kind == GRAVITY_BOX_TABLE) {
            content_w = std::max(min_b, content_w);
        }
    } else {
        const float auto_avail =
            std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right);
        content_w = clamp_dimension_box(tree, box_id, true, auto_avail, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    }

    if (has_cs_width && !b.oof_width_pre_resolved) {
        const bool is_bb_w = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
        float cs_basis_w = is_bb_w ? (content_w + h_chrome) : content_w;
        GravityCssLength raw_cs_bw{};
        bool raw_cs_any_w = false;
        if (gravity_css_calc_size_basis(tree->styles, b.dom_node, GRAVITY_CALCSIZE_SLOT_WIDTH,
                                        &raw_cs_bw, &raw_cs_any_w) &&
            !raw_cs_any_w &&
            (raw_cs_bw.unit == GRAVITY_LEN_PX || raw_cs_bw.unit == GRAVITY_LEN_PERCENT ||
             raw_cs_bw.unit == GRAVITY_LEN_CALC)) {
            constexpr float kPctEps = 1e-4F;
            const bool pct_unresolvable =
                (!has_definite_width || container_content_width < 0.0F) &&
                (raw_cs_bw.unit == GRAVITY_LEN_PERCENT ||
                 (raw_cs_bw.unit == GRAVITY_LEN_CALC && std::fabs(raw_cs_bw.percent) > kPctEps));
            if (!pct_unresolvable) {
                cs_basis_w = resolve_box_prop_px(tree, box_id, "width", raw_cs_bw,
                                                 container_content_width, cs_basis_w);
            }
        }
        float cs_w = cs_basis_w;
        if (gravity_css_eval_calc_size_slot(tree->styles, b.dom_node, GRAVITY_CALCSIZE_SLOT_WIDTH,
                                            cs_basis_w, container_content_width, &cs_w)) {
            if (is_bb_w) {
                cs_w = std::max(0.0F, cs_w - h_chrome);
            }
            content_w = clamp_dimension_box(tree, box_id, true, cs_w, b.style.min_width,
                                            b.style.max_width, container_content_width, &intr);
        }
    }

    const bool ml_auto = (b.style.margin.left.unit == GRAVITY_LEN_AUTO);
    const bool mr_auto = (b.style.margin.right.unit == GRAVITY_LEN_AUTO);
    const GravityBoxId par = b.parent;
    const GravityComputedStyleExt* par_ex = (par != GRAVITY_BOX_INVALID) ? box_ext(tree, par) : nullptr;
    const bool par_horiz = (par_ex == nullptr || !is_vertical_writing_mode(par_ex->writing_mode));
    const bool par_rtl = (par != GRAVITY_BOX_INVALID && tree->boxes[par].style.direction == GRAVITY_DIRECTION_RTL);
    const bool has_explicit_max_w =
        (b.style.max_width.unit != GRAVITY_LEN_NONE && b.style.max_width.unit != GRAVITY_LEN_AUTO);
    const bool has_explicit_min_w =
        (b.style.min_width.unit != GRAVITY_LEN_AUTO &&
         !(b.style.min_width.unit == GRAVITY_LEN_PX && b.style.min_width.value == 0.0F));
    const bool auto_clamped_by_minmax =
        width_auto && has_definite_width && b.kind != GRAVITY_BOX_TABLE &&
        b.style.float_mode == GRAVITY_FLOAT_NONE && !is_out_of_flow(b) && (ml_auto || mr_auto) &&
        (has_explicit_max_w || has_explicit_min_w) &&
        (content_w + h_chrome + b.margin.left + b.margin.right < container_content_width - kFlowEps);
    /* CSS Box Model 3 / HTML §15.5.3: block-level shrink-wrapped <button> with margin: auto centers cleanly. */
    const bool shrink_button_auto_margin =
        is_button_el && shrink_table && has_definite_width &&
        b.style.float_mode == GRAVITY_FLOAT_NONE && !is_out_of_flow(b) && (ml_auto || mr_auto);
    if ((!width_auto || auto_clamped_by_minmax || shrink_button_auto_margin) &&
        b.kind != GRAVITY_BOX_INLINE_BLOCK) {
        const float free_space =
            container_content_width - (content_w + h_chrome + b.margin.left + b.margin.right);
        if (ml_auto && mr_auto) {
            const float half = std::max(0.0F, free_space * kHalf);
            b.margin.left = half;
            b.margin.right = half;
        } else if (ml_auto) {
            b.margin.left = std::max(0.0F, free_space);
        } else if (mr_auto) {
            b.margin.right = std::max(0.0F, free_space);
        } else if (par_horiz && par_rtl && b.style.float_mode == GRAVITY_FLOAT_NONE && !is_out_of_flow(b) &&
                   par != GRAVITY_BOX_INVALID && tree->boxes[par].kind == GRAVITY_BOX_BLOCK) {
            /* CSS 2.1 §10.3.3: in RTL blocks, over-constrained horizontal margins absorb into margin-left */
            b.margin.left += free_space;
        }
    }
    b.content_box.width = content_w;
}

float collapse_margin_pair(float m1, float m2) noexcept {
    const float pos = std::max({0.0F, m1, m2});
    const float neg = std::min({0.0F, m1, m2});
    return pos + neg;
}

float solve_oof_axis(const GravityLayoutTree* tree,
                     GravityBoxId box,
                     bool is_width,
                     const char* start_prop,
                     const char* end_prop,
                     const char* size_prop,
                     const char* ms_prop,
                     const char* me_prop,
                     float cb_origin,
                     float cb_span,
                     GravityCssLength start_l,
                     GravityCssLength end_l,
                     GravityCssLength size_l,
                     GravityCssLength min_l,
                     GravityCssLength max_l,
                     GravityCssLength margin_s_l,
                     GravityCssLength margin_e_l,
                     bool is_border_box,
                     float padding_sum,
                     float border_sum,
                     float intr_min,
                     float intr_max,
                     float static_pos,
                     const IntrinsicSizes* intr_opt,
                     float& out_margin_start,
                     float& out_margin_end,
                     float& out_content_span) noexcept {
    const bool has_start = (start_l.unit != GRAVITY_LEN_AUTO && start_l.unit != GRAVITY_LEN_NONE);
    const bool has_end = (end_l.unit != GRAVITY_LEN_AUTO && end_l.unit != GRAVITY_LEN_NONE);
    const bool size_auto = (size_l.unit == GRAVITY_LEN_AUTO || size_l.unit == GRAVITY_LEN_NONE);
    const bool ms_auto = (margin_s_l.unit == GRAVITY_LEN_AUTO);
    const bool me_auto = (margin_e_l.unit == GRAVITY_LEN_AUTO);

    out_margin_start = ms_auto ? 0.0F : resolve_box_prop_px(tree, box, ms_prop, margin_s_l, cb_span, 0.0F);
    out_margin_end = me_auto ? 0.0F : resolve_box_prop_px(tree, box, me_prop, margin_e_l, cb_span, 0.0F);
    const float chrome = padding_sum + border_sum;
    const float s_off = has_start ? resolve_box_prop_px(tree, box, start_prop, start_l, cb_span, 0.0F) : 0.0F;
    const float e_off = has_end ? resolve_box_prop_px(tree, box, end_prop, end_l, cb_span, 0.0F) : 0.0F;

    bool has_explicit_oof_align = false;
    GravityCssAlign oof_align = GRAVITY_ALIGN_STRETCH;
    uint8_t oof_align_flags = 0U;
    bool oof_axis_rev = false;
    bool cb_is_inline_axis = is_width;
    bool cb_axis_rev = false;
    if (has_start && has_end && tree != nullptr && box != GRAVITY_BOX_INVALID) {
        const BoxRecord& b = tree->boxes[box];
        const GravityComputedStyleExt* bex = box_ext(tree, box);
        GravityCssWritingMode cb_wm = GRAVITY_WM_HORIZONTAL_TB;
        GravityCssDirection cb_dir = GRAVITY_DIRECTION_LTR;
        for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID; anc = tree->boxes[anc].parent) {
            const BoxRecord& ab = tree->boxes[anc];
            const GravityComputedStyleExt* aex = box_ext(tree, anc);
            const bool is_cb_ext =
                (aex != nullptr &&
                 (aex->transform_3d.has_3d || aex->transform_3d.has_pct_translate ||
                  aex->has_scale || aex->has_rotate || aex->will_change_cb || aex->has_filter_effect ||
                  (aex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
            if (ab.style.position == GRAVITY_POSITION_STATIC && !ab.style.transform.has_transform &&
                !is_cb_ext && anc != 0U && ab.parent != GRAVITY_BOX_INVALID) {
                continue;
            }
            cb_wm = (aex != nullptr) ? aex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            cb_dir = ab.style.direction;
            break;
        }
        const bool cb_vert = is_vertical_writing_mode(cb_wm);
        cb_is_inline_axis = cb_vert ? !is_width : is_width;
        if (is_width) {
            cb_axis_rev = cb_vert ? is_vertical_rl_order(cb_wm) : (cb_dir == GRAVITY_DIRECTION_RTL);
        } else if (cb_vert) {
            const bool rtl = (cb_dir == GRAVITY_DIRECTION_RTL);
            cb_axis_rev = (cb_wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl;
        }
        if (!tree->boxes[box].has_intrinsic_hint) {
            const bool use_align_self = is_width ? cb_vert : !cb_vert;
            if (use_align_self) {
                if (b.style.has_align_self) {
                    const uint8_t fl = (bex != nullptr) ? bex->align_self_flags : 0U;
                    if ((fl & GRAVITY_ALIGN_FLAG_NORMAL) == 0U &&
                        b.style.align_self != GRAVITY_ALIGN_STRETCH) {
                        has_explicit_oof_align = true;
                        oof_align = b.style.align_self;
                        oof_align_flags = fl;
                    }
                }
            } else if (bex != nullptr && bex->has_justify_self) {
                const uint8_t fl = bex->justify_self_flags;
                if ((fl & GRAVITY_ALIGN_FLAG_NORMAL) == 0U &&
                    bex->justify_self != GRAVITY_ALIGN_STRETCH &&
                    bex->justify_self != GRAVITY_ALIGN_BASELINE) {
                    has_explicit_oof_align = true;
                    oof_align = bex->justify_self;
                    oof_align_flags = fl;
                }
            }
            if (has_explicit_oof_align) {
                const GravityCssWritingMode use_wm =
                    ((oof_align_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U && bex != nullptr) ? bex->writing_mode
                                                                                             : cb_wm;
                const GravityCssDirection use_dir =
                    ((oof_align_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) ? b.style.direction : cb_dir;
                if ((oof_align_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) == 0U) {
                    if (is_width) {
                        oof_axis_rev = is_vertical_writing_mode(use_wm) ? is_vertical_rl_order(use_wm)
                                                                       : (use_dir == GRAVITY_DIRECTION_RTL);
                    } else if (is_vertical_writing_mode(use_wm)) {
                        const bool rtl = (use_dir == GRAVITY_DIRECTION_RTL);
                        oof_axis_rev = (use_wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl;
                    }
                }
            }
        }
    }

    float imcb_origin = cb_origin + s_off;
    float imcb_span = std::max(0.0F, cb_span - s_off - e_off);
    if (has_start && has_end) {
        const float raw_imcb = cb_span - s_off - e_off;
        if (raw_imcb < 0.0F) {
            imcb_span = 0.0F;
            imcb_origin = cb_axis_rev ? (cb_origin + cb_span - e_off) : (cb_origin + s_off);
        }
    }

    const GravityComputedStyleExt* oof_ex =
        (tree != nullptr && box != GRAVITY_BOX_INVALID) ? box_ext(tree, box) : nullptr;
    const uint8_t axis_slot = is_width ? static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_WIDTH)
                                       : static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_HEIGHT);
    const bool has_cs_axis =
        (oof_ex != nullptr && tree->styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
         (oof_ex->calc_size_mask & static_cast<uint8_t>(1U << axis_slot)) != 0U);
    if (has_cs_axis || !size_auto) {
        float content_span = 0.0F;
        if (size_l.unit == GRAVITY_LEN_MIN_CONTENT) {
            content_span = std::max(0.0F, intr_min - chrome);
        } else if (size_l.unit == GRAVITY_LEN_MAX_CONTENT) {
            content_span = std::max(0.0F, intr_max - chrome);
        } else if (size_l.unit == GRAVITY_LEN_FIT_CONTENT) {
            const float min_b = std::max(0.0F, intr_min - chrome);
            const float max_b = std::max(min_b, intr_max - chrome);
            float avail_b =
                std::max(0.0F, imcb_span - chrome - out_margin_start - out_margin_end);
            GravityCssLength fc_lim{};
            if (tree != nullptr && tree->styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
                gravity_css_fit_content_limit(tree->styles, tree->boxes[box].dom_node, axis_slot, &fc_lim)) {
                float lim_px = resolve_box_prop_px(tree, box, size_prop, fc_lim, cb_span, max_b);
                if (is_border_box) lim_px = std::max(0.0F, lim_px - chrome);
                avail_b = std::max(0.0F, lim_px);
            }
            content_span = std::max(min_b, std::min(max_b, avail_b));
        } else if (size_l.unit == GRAVITY_LEN_STRETCH) {
            content_span =
                std::max(0.0F, imcb_span - chrome - out_margin_start - out_margin_end);
        } else if (has_cs_axis && size_auto) {
            if (has_start && has_end && !has_explicit_oof_align) {
                content_span = std::max(
                    0.0F, imcb_span - chrome - out_margin_start - out_margin_end);
            } else {
                const float avail_b =
                    has_explicit_oof_align
                        ? std::max(0.0F, imcb_span - out_margin_start - out_margin_end)
                        : cb_span;
                const float shrink = std::clamp(intr_max, intr_min, std::max(intr_min, avail_b));
                content_span = std::max(0.0F, shrink - chrome);
            }
        } else {
            float spec = resolve_box_prop_px(tree, box, size_prop, size_l, cb_span, 0.0F);
            if (is_border_box) spec = std::max(0.0F, spec - chrome);
            content_span = spec;
        }
        if (has_cs_axis) {
            const float basis_in = is_border_box ? (content_span + chrome) : content_span;
            float cs_out = basis_in;
            if (gravity_css_eval_calc_size_slot(tree->styles, tree->boxes[box].dom_node, axis_slot,
                                                basis_in, cb_span, &cs_out)) {
                content_span = is_border_box ? std::max(0.0F, cs_out - chrome) : cs_out;
            }
        }
        if (tree != nullptr && box != GRAVITY_BOX_INVALID &&
            tree->boxes[box].kind == GRAVITY_BOX_TABLE) {
            content_span = std::max(content_span, std::max(0.0F, intr_min - chrome));
        }
        out_content_span = content_span;
    } else if (has_start && has_end && !has_explicit_oof_align &&
               !(tree != nullptr && box != GRAVITY_BOX_INVALID &&
                 tree->boxes[box].kind == GRAVITY_BOX_TABLE)) {
        out_content_span = std::max(0.0F, imcb_span - chrome - out_margin_start - out_margin_end);
    } else {
        const bool oof_table_shrink =
            (tree != nullptr && box != GRAVITY_BOX_INVALID &&
             tree->boxes[box].kind == GRAVITY_BOX_TABLE);
        float avail_shrink = (has_explicit_oof_align || (oof_table_shrink && has_start && has_end))
                                 ? std::max(0.0F, imcb_span - out_margin_start - out_margin_end)
                                 : cb_span;
        if (!has_explicit_oof_align && !oof_table_shrink && tree != nullptr &&
            box != GRAVITY_BOX_INVALID &&
            tree->boxes[box].has_oof_cb_override) {
            const bool rtl_static = is_width ? tree->boxes[box].static_pos_from_right
                                             : tree->boxes[box].static_pos_from_bottom;
            const float dist_to_end =
                rtl_static ? (static_pos - cb_origin) : ((cb_origin + cb_span) - static_pos);
            if (dist_to_end > cb_span) avail_shrink = dist_to_end;
        }
        const float shrink = std::clamp(intr_max, intr_min, std::max(intr_min, avail_shrink));
        out_content_span = std::max(0.0F, shrink - chrome);
    }
    out_content_span = clamp_dimension_box(tree, box, is_width, out_content_span, min_l, max_l, cb_span, intr_opt);

    const float border_span = out_content_span + chrome;
    if (has_start && has_end && (!size_auto || ms_auto || me_auto || has_explicit_oof_align)) {
        const float free_m = imcb_span - border_span -
                             (ms_auto ? 0.0F : out_margin_start) -
                             (me_auto ? 0.0F : out_margin_end);
        if (ms_auto && me_auto) {
            if (!cb_is_inline_axis) {
                const float half = free_m * kHalf;
                out_margin_start = half;
                out_margin_end = half;
            } else if (free_m >= 0.0F) {
                const float half = free_m * kHalf;
                out_margin_start = half;
                out_margin_end = half;
            } else if (cb_axis_rev) {
                out_margin_start = free_m;
                out_margin_end = 0.0F;
                return imcb_origin + imcb_span - border_span;
            } else {
                out_margin_start = 0.0F;
                out_margin_end = free_m;
                return imcb_origin;
            }
        } else if (ms_auto) {
            out_margin_start = std::max(0.0F, free_m);
        } else if (me_auto) {
            out_margin_end = std::max(0.0F, free_m);
        } else if (has_explicit_oof_align) {
            GravityCssAlign eff = oof_align;
            if (eff == GRAVITY_ALIGN_SPACE_BETWEEN) eff = GRAVITY_ALIGN_FLEX_START;
            else if (eff == GRAVITY_ALIGN_SPACE_AROUND || eff == GRAVITY_ALIGN_SPACE_EVENLY) eff = GRAVITY_ALIGN_CENTER;
            else if (eff == GRAVITY_ALIGN_BASELINE) {
                eff = ((oof_align_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U) ? GRAVITY_ALIGN_FLEX_END
                                                                                   : GRAVITY_ALIGN_FLEX_START;
            }
            if (oof_axis_rev) {
                if (eff == GRAVITY_ALIGN_FLEX_START) eff = GRAVITY_ALIGN_FLEX_END;
                else if (eff == GRAVITY_ALIGN_FLEX_END) eff = GRAVITY_ALIGN_FLEX_START;
            }
            float shift = 0.0F;
            if (eff == GRAVITY_ALIGN_CENTER) shift = free_m * kHalf;
            else if (eff == GRAVITY_ALIGN_FLEX_END) shift = free_m;
            if ((oof_align_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U && free_m < 0.0F) {
                shift = oof_axis_rev ? free_m : 0.0F;
            }
            return imcb_origin + out_margin_start + shift;
        } else if (cb_axis_rev) {
            return imcb_origin + imcb_span - border_span - out_margin_end;
        }
        return imcb_origin + out_margin_start;
    }
    if (has_start && has_end && cb_axis_rev) {
        return imcb_origin + imcb_span - border_span - out_margin_end;
    }
    if (has_start) {
        return cb_origin + s_off + out_margin_start;
    }
    if (has_end) {
        return cb_origin + cb_span - e_off - border_span - out_margin_end;
    }
    if (tree != nullptr && box != GRAVITY_BOX_INVALID &&
        (is_width ? tree->boxes[box].static_pos_from_right
                  : tree->boxes[box].static_pos_from_bottom)) {
        return static_pos - border_span - out_margin_end;
    }
    return static_pos + out_margin_start;
}

void find_containing_block(const GravityLayoutTree* tree,
                           GravityBoxId child,
                           const GravityLayoutOptions& opts,
                           GravityRect& out_cb) noexcept {
    const BoxRecord& cb_child = tree->boxes[child];
    if (cb_child.has_oof_cb_override) {
        out_cb = cb_child.oof_cb_rect;
        return;
    }
    const bool is_fixed = (cb_child.style.position == GRAVITY_POSITION_FIXED);
    for (GravityBoxId p = cb_child.parent; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
        const BoxRecord& pb = tree->boxes[p];
        const GravityComputedStyleExt* pex = box_ext(tree, p);
        const bool is_transform_cb =
            pb.style.transform.has_transform ||
            (pex != nullptr &&
             (pex->transform_3d.has_3d || pex->transform_3d.has_pct_translate ||
              pex->has_scale || pex->has_rotate || pex->will_change_cb || pex->has_filter_effect ||
              (pex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
        const bool is_pos_cb = !is_fixed && (pb.style.position != GRAVITY_POSITION_STATIC);
        if (is_transform_cb || is_pos_cb) {
            if (pb.kind == GRAVITY_BOX_INLINE && pb.has_inline_frags) {
                const GravityComputedStyleExt* pb_ex = box_ext(tree, p);
                const GravityCssWritingMode pb_wm =
                    (pb_ex != nullptr) ? pb_ex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
                const bool pb_vert = is_vertical_writing_mode(pb_wm);
                const bool pb_vrl = is_vertical_rl_order(pb_wm);
                GravityCssDirection fc_dir = pb.style.direction;
                for (GravityBoxId fc = pb.parent; fc != GRAVITY_BOX_INVALID && fc < tree->boxes.size();
                     fc = tree->boxes[fc].parent) {
                    const BoxRecord& fb = tree->boxes[fc];
                    if (fb.kind != GRAVITY_BOX_INLINE && fb.kind != GRAVITY_BOX_ANONYMOUS_BLOCK) {
                        fc_dir = fb.style.direction;
                        break;
                    }
                }
                float cb_left = 0.0F;
                float cb_right = 0.0F;
                float cb_top = 0.0F;
                float cb_bottom = 0.0F;
                if (pb_vert) {
                    if (fc_dir == GRAVITY_DIRECTION_RTL) {
                        cb_bottom = pb.inline_first_frag.y + pb.inline_first_frag.height - pb.border.bottom;
                        const bool bidi_ltr_child = (cb_child.style.direction == GRAVITY_DIRECTION_LTR);
                        const float rtl_top = bidi_ltr_child
                                                  ? std::min(pb.inline_first_frag.y, pb.inline_last_frag.y)
                                                  : pb.inline_last_frag.y;
                        cb_top = rtl_top + pb.border.top;
                    } else {
                        cb_top = pb.inline_first_frag.y + pb.border.top;
                        cb_bottom = pb.inline_last_frag.y + pb.inline_last_frag.height - pb.border.bottom;
                    }
                    if (pb_vrl) {
                        cb_right = pb.inline_first_frag.x + pb.inline_first_frag.width - pb.border.right;
                        cb_left = pb.inline_last_frag.x + pb.border.left;
                    } else {
                        cb_left = pb.inline_first_frag.x + pb.border.left;
                        cb_right = pb.inline_last_frag.x + pb.inline_last_frag.width - pb.border.right;
                    }
                } else {
                    cb_top = pb.inline_first_frag.y + pb.border.top;
                    cb_bottom = pb.inline_last_frag.y + pb.inline_last_frag.height - pb.border.bottom;
                    if (fc_dir == GRAVITY_DIRECTION_RTL) {
                        cb_right = pb.inline_first_frag.x + pb.inline_first_frag.width - pb.border.right;
                        cb_left = pb.inline_last_frag.x + pb.border.left;
                    } else {
                        cb_left = pb.inline_first_frag.x + pb.border.left;
                        cb_right = pb.inline_last_frag.x + pb.inline_last_frag.width - pb.border.right;
                    }
                }
                out_cb = GravityRect{cb_left, cb_top, std::max(0.0F, cb_right - cb_left),
                                     std::max(0.0F, cb_bottom - cb_top)};
                return;
            }
            out_cb = GravityRect{
                pb.content_box.x - pb.padding.left,
                pb.content_box.y - pb.padding.top,
                pb.content_box.width + pb.padding.left + pb.padding.right,
                pb.content_box.height + pb.padding.top + pb.padding.bottom};
            return;
        }
    }
    out_cb = GravityRect{0.0F, 0.0F, opts.viewport_width_px, opts.viewport_height_px};
}

} /* namespace */

void layout_inline_run_boxes(GravityLayoutTree* tree,
                             const GravityStyleTree* styles,
                             const std::vector<GravityBoxId>& inline_boxes,
                             FloatTracker& floats,
                             float content_x,
                             float& cur_y,
                             float content_width,
                             GravityCssTextAlign text_align,
                             GravityCssDirection base_dir,
                             const GravityLayoutOptions& opts,
                             size_t depth,
                             GravityBoxId container_box,
                             float content_height,
                             bool has_definite_height,
                             float* out_block_used_w) {
    if (out_block_used_w != nullptr) *out_block_used_w = 0.0F;
    if (inline_boxes.empty()) return;

    const bool cont_nowrap =
        (container_box != GRAVITY_BOX_INVALID &&
         tree->boxes[container_box].style.white_space == GRAVITY_WHITE_SPACE_NOWRAP);
    const GravityComputedStyleExt* cont_ext =
        (container_box != GRAVITY_BOX_INVALID) ? box_ext(tree, container_box) : nullptr;
    const GravityCssWritingMode cont_wm =
        (cont_ext != nullptr) ? cont_ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const bool is_vert_wm = is_vertical_writing_mode(cont_wm);
    const bool vert_rl = is_vertical_rl_order(cont_wm);
    const float vert_inline_budget =
        is_vert_wm
            ? (has_definite_height
                   ? std::max(0.0F, content_height)
                   : (opts.viewport_height_px > 0.0F
                          ? opts.viewport_height_px
                          : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT)))
            : content_width;
    const bool ellipsis_active =
        (container_box != GRAVITY_BOX_INVALID && cont_ext != nullptr &&
         cont_ext->text_overflow == GRAVITY_TEXT_OVERFLOW_ELLIPSIS &&
         (cont_ext->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
          tree->boxes[container_box].style.overflow_x != GRAVITY_OVERFLOW_VISIBLE));

    std::vector<LinePiece> pieces;
    std::vector<GravityBoxId> inline_floats;
    for (const GravityBoxId b : inline_boxes) {
        tokenize_inline_pieces(tree, styles, b, is_vert_wm ? vert_inline_budget : content_width,
                               opts, depth, nullptr, pieces, 0U,
                               has_definite_height ? std::max(0.0F, content_height) : 0.0F,
                               is_vert_wm ? nullptr : &inline_floats);
    }
    /* Place floats encountered inside inline containers into the enclosing BFC float context. */
    for (const GravityBoxId fch : inline_floats) {
        const BoxRecord& fcb = tree->boxes[fch];
        FloatTracker float_inner;
        layout_box_node(tree, styles, fch, content_width, content_height,
                        fcb.style.width.unit != GRAVITY_LEN_AUTO, opts, depth + 1U,
                        &float_inner, 0.0F, nullptr);
        BoxRecord& fb = tree->boxes[fch];
        const float fw = fb.border_box.width + fb.margin.left + fb.margin.right;
        const float fh = fb.border_box.height + fb.margin.top + fb.margin.bottom;
        const float pre_clear_fy = cur_y;
        float fy = std::max(
            pre_clear_fy,
            floats.lowest_y_for_clear(fb.style.clear_mode, pre_clear_fy));
        for (const FloatRect& af : floats.floats) {
            fy = std::max(fy, af.y);
        }
        float avail_x = content_x;
        float avail_w = content_width;
        floats.available_band(fy, fh, content_x, content_width, avail_x, avail_w);
        auto has_band_float = [&](float y_pos) noexcept -> bool {
            for (const FloatRect& af : floats.floats) {
                if (af.y < y_pos + fh - kFlowEps && (af.y + af.height) > y_pos + kFlowEps) {
                    return true;
                }
            }
            return false;
        };
        while (fw > avail_w && (avail_w < content_width || has_band_float(fy))) {
            float next_y = std::numeric_limits<float>::infinity();
            for (const FloatRect& af : floats.floats) {
                const float abot = af.y + af.height;
                if (abot > fy + kFlowEps && af.y < fy + fh - kFlowEps) {
                    next_y = std::min(next_y, abot);
                }
            }
            fy = std::isfinite(next_y) ? std::max(fy + kFlowEps, next_y) : (fy + fh);
            floats.available_band(fy, fh, content_x, content_width, avail_x, avail_w);
        }
        const float fx = (fb.style.float_mode == GRAVITY_FLOAT_LEFT)
                             ? avail_x
                             : (avail_x + avail_w - fw);
        shift_box_subtree(tree, fch, (fx + fb.margin.left) - fb.border_box.x,
                          (fy + fb.margin.top) - fb.border_box.y);
        floats.floats.push_back(
            FloatRect{fx, fy, fw, fh, fb.style.float_mode, fch, pre_clear_fy});
    }
    if (pieces.empty()) return;

    struct PlacedPiece {
        LinePiece p;
        float rel_x = 0.0F;
    };
    struct Line {
        float y = 0.0F;
        float x_start = 0.0F;
        float avail_w = 0.0F;
        float used_w = 0.0F;
        float height = 0.0F;
        float max_ascent = 0.0F;
        float max_descent = 0.0F;
        bool hard_break = false;
        std::vector<PlacedPiece> items;
    };

    const float first_line_indent_px =
        (cont_ext != nullptr && cont_ext->text_indent.unit != GRAVITY_LEN_NONE &&
         cont_ext->text_indent.unit != GRAVITY_LEN_AUTO)
            ? resolve_box_prop_px(tree, container_box, "text-indent", cont_ext->text_indent,
                                  is_vert_wm ? vert_inline_budget : content_width, 0.0F)
            : 0.0F;
    const bool collapse_ws =
        (container_box == GRAVITY_BOX_INVALID ||
         (tree->boxes[container_box].style.white_space != GRAVITY_WHITE_SPACE_PRE &&
          tree->boxes[container_box].style.white_space != GRAVITY_WHITE_SPACE_PRE_WRAP));
    auto has_in_flow_items = [](const std::vector<PlacedPiece>& items) noexcept -> bool {
        for (const PlacedPiece& it : items) {
            if (!it.p.is_oof_marker) return true;
        }
        return false;
    };
    auto last_in_flow_is_space = [](const std::vector<PlacedPiece>& items) noexcept -> bool {
        for (size_t i = items.size(); i > 0U; --i) {
            if (items[i - 1U].p.is_oof_marker) continue;
            return items[i - 1U].p.is_space;
        }
        return false;
    };
    auto pop_trailing_in_flow_space = [&](std::vector<PlacedPiece>& items, float& used_w) {
        if (!collapse_ws) return;
        for (size_t i = items.size(); i > 0U; --i) {
            if (items[i - 1U].p.is_oof_marker) continue;
            if (!items[i - 1U].p.is_space) break;
            used_w = std::max(0.0F, used_w - items[i - 1U].p.width);
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(i - 1U));
        }
    };

    auto pack_lines_with_budget = [&](float budget_span, bool use_floats, float start_cross_y,
                                      std::vector<Line>& out_lines, float& out_end_cross_y) {
        out_lines.clear();
        float line_cross = start_cross_y;
        auto init_line = [&](Line& ln) {
            ln = Line{};
            ln.y = line_cross;
            if (use_floats && !is_vert_wm) {
                floats.available_band(ln.y, 1.0F, content_x, budget_span, ln.x_start, ln.avail_w);
            } else {
                ln.x_start = is_vert_wm ? cur_y : content_x;
                ln.avail_w = budget_span;
            }
            if (out_lines.empty() && first_line_indent_px != 0.0F) {
                if (base_dir != GRAVITY_DIRECTION_RTL) ln.x_start += first_line_indent_px;
                ln.avail_w = std::max(0.0F, ln.avail_w - first_line_indent_px);
            }
        };

        Line cur_line;
        init_line(cur_line);

        auto commit_line = [&](bool hard_break) {
            pop_trailing_in_flow_space(cur_line.items, cur_line.used_w);
            if (cur_line.items.empty()) return;
            cur_line.hard_break = hard_break;
            float strut_ascent = 0.0F;
            float strut_descent = 0.0F;
            bool has_baseline_bounds = false;
            if (has_in_flow_items(cur_line.items) && container_box != GRAVITY_BOX_INVALID) {
                const BoxRecord& cbox = tree->boxes[container_box];
                if (cbox.style.font_size_px > 0.0F && cbox.style.line_height_px > 0.0F) {
                    const GravityComputedStyleExt* cb_ex = box_ext(tree, container_box);
                    const bool vert_central =
                        is_vert_wm && cb_ex != nullptr &&
                        cb_ex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                        cb_ex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                        cb_ex->writing_mode != GRAVITY_WM_SIDEWAYS_RL;
                    strut_ascent = vert_central ? (cbox.style.line_height_px * kHalf)
                                                : text_piece_ascent(cbox, cbox.style.line_height_px);
                    strut_descent = cbox.style.line_height_px - strut_ascent;
                    has_baseline_bounds = true;
                }
            }
            cur_line.max_ascent = strut_ascent;
            cur_line.max_descent = strut_descent;
            float non_base_h = 0.0F;
            bool seen_logical_in_flow = false;
            bool has_only_ib_block = false;
            for (PlacedPiece& it : cur_line.items) {
                if (it.p.is_oof_marker) {
                    it.p.has_preceding_logical_in_flow = seen_logical_in_flow;
                    continue;
                }
                if (it.p.is_ib_block && !seen_logical_in_flow) {
                    has_only_ib_block = true;
                    non_base_h = std::max(non_base_h, it.p.height);
                    seen_logical_in_flow = true;
                    continue;
                }
                has_only_ib_block = false;
                seen_logical_in_flow = true;
                const GravityComputedStyleExt* aex = it.p.is_atomic ? box_ext(tree, it.p.box) : nullptr;
                const uint8_t valign =
                    it.p.is_atomic ? (aex != nullptr ? aex->vertical_align : kVaBaseline) : it.p.vertical_align;
                const float item_cross =
                    (is_vert_wm && it.p.is_atomic)
                        ? (tree->boxes[it.p.box].border_box.width +
                           tree->boxes[it.p.box].margin.left +
                           tree->boxes[it.p.box].margin.right)
                        : it.p.height;
                const float parent_fs =
                    (container_box != GRAVITY_BOX_INVALID && container_box < tree->boxes.size())
                        ? tree->boxes[container_box].style.font_size_px
                        : 0.0F;
                auto update_baseline_bounds = [&](float asc, float desc) noexcept {
                    if (!has_baseline_bounds) {
                        cur_line.max_ascent = asc;
                        cur_line.max_descent = desc;
                        has_baseline_bounds = true;
                    } else {
                        cur_line.max_ascent = std::max(cur_line.max_ascent, asc);
                        cur_line.max_descent = std::max(cur_line.max_descent, desc);
                    }
                };
                if (valign == kVaBaseline) {
                    update_baseline_bounds(it.p.ascent, item_cross - it.p.ascent);
                } else if (!is_vert_wm &&
                           (valign == kVaLength || valign == kVaSub || valign == kVaSuper)) {
                    /* CSS 2.1 §10.8.1: baseline-relative vertical-align shifts both ascent and descent. */
                    const float va_shift = compute_valign_baseline_shift_px(
                        tree->boxes[it.p.box], aex, valign, it.p.vertical_align_px, parent_fs);
                    update_baseline_bounds(it.p.ascent + va_shift, (item_cross - it.p.ascent) - va_shift);
                } else if (!is_vert_wm && valign == kVaMiddle && parent_fs > 0.0F) {
                    /* CSS 2.1 §10.8.1: vertical-align: middle centers box on baseline + x-height / 2. */
                    const float x_h = compute_parent_x_height_px(tree, container_box, opts);
                    const float half_x = x_h * kHalf;
                    const float half_h = item_cross * kHalf;
                    update_baseline_bounds(half_h + half_x, half_h - half_x);
                } else {
                    non_base_h = std::max(non_base_h, it.p.height);
                }
            }
            if (has_only_ib_block) {
                cur_line.max_ascent = non_base_h;
                cur_line.max_descent = 0.0F;
                cur_line.height = non_base_h;
            } else {
                const float base_h =
                    has_baseline_bounds ? std::max(0.0F, cur_line.max_ascent + cur_line.max_descent) : 0.0F;
                cur_line.height = std::max(non_base_h, base_h);
            }
            uax9_resolve_and_reorder_line(cur_line.items, base_dir);
            out_lines.push_back(cur_line);
            line_cross = cur_line.y + cur_line.height;
            init_line(cur_line);
        };

        for (const LinePiece& lp : pieces) {
            const float adv = (is_vert_wm && lp.is_atomic)
                                  ? (tree->boxes[lp.box].border_box.height +
                                     tree->boxes[lp.box].margin.top +
                                     tree->boxes[lp.box].margin.bottom)
                                  : lp.width;
            const float cross_th = (is_vert_wm && lp.is_atomic)
                                       ? (tree->boxes[lp.box].border_box.width +
                                          tree->boxes[lp.box].margin.left +
                                          tree->boxes[lp.box].margin.right)
                                       : lp.height;
            if (lp.is_oof_marker) {
                cur_line.items.push_back(PlacedPiece{lp, cur_line.used_w});
                continue;
            }
            if (lp.fragment == "\n") {
                const GravityCssClear br_clr =
                    (lp.box != GRAVITY_BOX_INVALID && lp.box < tree->boxes.size())
                        ? tree->boxes[lp.box].style.clear_mode
                        : GRAVITY_CLEAR_NONE;
                if (cur_line.items.empty()) {
                    cur_line.height = std::max(cur_line.height, cross_th);
                    cur_line.hard_break = true;
                    out_lines.push_back(cur_line);
                    line_cross = cur_line.y + cur_line.height;
                    if (!is_vert_wm && use_floats && br_clr != GRAVITY_CLEAR_NONE) {
                        line_cross =
                            std::max(line_cross, floats.lowest_y_for_clear(br_clr, line_cross));
                    }
                    init_line(cur_line);
                } else {
                    cur_line.height = std::max(cur_line.height, cross_th);
                    commit_line(true);
                    if (!is_vert_wm && use_floats && br_clr != GRAVITY_CLEAR_NONE) {
                        line_cross =
                            std::max(line_cross, floats.lowest_y_for_clear(br_clr, line_cross));
                        init_line(cur_line);
                    }
                }
                continue;
            }
            if (collapse_ws && lp.is_space &&
                (!has_in_flow_items(cur_line.items) || last_in_flow_is_space(cur_line.items))) {
                continue;
            }
            if (!cont_nowrap && has_in_flow_items(cur_line.items) &&
                cur_line.used_w + adv > cur_line.avail_w + kFlowEps && !lp.is_space) {
                pop_trailing_in_flow_space(cur_line.items, cur_line.used_w);
                commit_line(false);
                if (lp.is_space) continue;
            }
            LinePiece copy_lp = lp;
            copy_lp.width = adv;
            copy_lp.height = cross_th;
            PlacedPiece pp{copy_lp, cur_line.used_w};
            cur_line.used_w += adv;
            cur_line.height = std::max(cur_line.height, cross_th);
            cur_line.items.push_back(pp);
        }
        commit_line(true);
        out_end_cross_y = line_cross;
    };

    const float inline_budget = is_vert_wm ? vert_inline_budget : content_width;
    std::vector<Line> lines;
    float packed_end_cross = is_vert_wm ? 0.0F : cur_y;
    pack_lines_with_budget(inline_budget, !is_vert_wm, is_vert_wm ? 0.0F : cur_y, lines,
                           packed_end_cross);

    /* CSS Text Level 4 §5.2 text-wrap: balance binary search minimizing max line raggedness */
    const bool can_balance =
        (cont_ext != nullptr && cont_ext->text_wrap == GRAVITY_TEXT_WRAP_BALANCE && !cont_nowrap &&
         (is_vert_wm || floats.floats.empty()) && lines.size() > 1U &&
         lines.size() <= static_cast<size_t>(GRAVITY_CSS_TEXT_WRAP_BALANCE_MAX_LINES));
    if (can_balance) {
        bool has_internal_hard_break = false;
        for (size_t li = 0U; li + 1U < lines.size(); ++li) {
            if (lines[li].hard_break) {
                has_internal_hard_break = true;
                break;
            }
        }
        if (!has_internal_hard_break) {
            constexpr size_t kBalanceSearchIters = 16U;
            const size_t target_lines = lines.size();
            float lo = 0.0F;
            for (const Line& ln : lines) {
                for (const PlacedPiece& pp : ln.items) {
                    if (!pp.p.is_oof_marker && !pp.p.is_space) lo = std::max(lo, pp.p.width);
                }
            }
            float hi = inline_budget;
            if (lo > 0.0F && lo < hi) {
                float best_w = hi;
                std::vector<Line> probe_lines;
                float dummy_cross = 0.0F;
                for (size_t iter = 0U; iter < kBalanceSearchIters; ++iter) {
                    const float mid = lo + (hi - lo) * kHalf;
                    pack_lines_with_budget(mid, false, is_vert_wm ? 0.0F : cur_y, probe_lines,
                                           dummy_cross);
                    if (probe_lines.size() <= target_lines) {
                        best_w = mid;
                        hi = mid;
                    } else {
                        lo = mid;
                    }
                }
                if (best_w < inline_budget) {
                    pack_lines_with_budget(best_w, false, is_vert_wm ? 0.0F : cur_y, lines,
                                           packed_end_cross);
                    for (Line& ln : lines) {
                        ln.avail_w = inline_budget - (ln.x_start - (is_vert_wm ? cur_y : content_x));
                    }
                }
            }
        }
    }

    if (is_vert_wm) {
        auto union_rect_v = [](const GravityRect& a, const GravityRect& b) noexcept -> GravityRect {
            const float x0 = std::min(a.x, b.x);
            const float y0 = std::min(a.y, b.y);
            const float x1 = std::max(a.x + a.width, b.x + b.width);
            const float y1 = std::max(a.y + a.height, b.y + b.height);
            return GravityRect{x0, y0, x1 - x0, y1 - y0};
        };
        std::vector<size_t> v_anc_first_line(tree->boxes.size(), SIZE_MAX);
        std::vector<size_t> v_anc_last_line(tree->boxes.size(), 0U);
        std::vector<std::string> v_text_rebuilt(tree->boxes.size());
        std::vector<size_t> v_text_last_line(tree->boxes.size(), SIZE_MAX);
        std::vector<bool> v_text_has_kept(tree->boxes.size(), false);
        std::vector<bool> v_initialized(tree->boxes.size(), false);
        std::vector<GravityBoxId> v_touched_text;

        float total_cols_w = 0.0F;
        float actual_max_il = 0.0F;
        for (const Line& ln : lines) {
            total_cols_w += ln.height;
            actual_max_il = std::max(actual_max_il, (ln.x_start - cur_y) + ln.used_w);
        }
        if (out_block_used_w != nullptr) *out_block_used_w = total_cols_w;
        float max_inline_end = cur_y;
        float cur_col_right = content_x + content_width;
        float cur_col_left = content_x;
        const bool cont_shrink_il = !has_definite_height;
        for (size_t li = 0U; li < lines.size(); ++li) {
            const Line& ln = lines[li];
            const float col_w = ln.height;
            const float col_x = vert_rl ? (cur_col_right - col_w) : cur_col_left;
            if (vert_rl) cur_col_right -= col_w;
            else cur_col_left += col_w;

            const float eff_line_avail =
                cont_shrink_il ? std::max(ln.used_w, actual_max_il - (ln.x_start - cur_y))
                               : ln.avail_w;
            const float free_il = eff_line_avail - ln.used_w;
            float offset = 0.0F;
            if (text_align == GRAVITY_TEXT_ALIGN_CENTER) offset = std::max(0.0F, free_il) * kHalf;
            else if (text_align == GRAVITY_TEXT_ALIGN_RIGHT ||
                     (base_dir == GRAVITY_DIRECTION_RTL && text_align == GRAVITY_TEXT_ALIGN_LEFT)) {
                offset = free_il;
            }
            float y_cursor = ln.x_start + offset;
            for (const PlacedPiece& pp : ln.items) {
                if (pp.p.is_oof_marker) {
                    BoxRecord& ob = tree->boxes[pp.p.box];
                    const GravityComputedStyleExt* oex = box_ext(tree, pp.p.box);
                    const bool hyp_inline = (oex != nullptr && oex->was_inline_display);
                    if (hyp_inline) {
                        ob.static_pos_x = vert_rl ? (col_x + col_w) : col_x;
                        ob.static_pos_y = y_cursor;
                        ob.static_pos_from_right = vert_rl;
                        ob.static_pos_from_bottom =
                            (cont_wm == GRAVITY_WM_SIDEWAYS_LR) ? ((pp.p.bidi_level % 2U) == 0U)
                                                                : ((pp.p.bidi_level % 2U) != 0U);
                    } else {
                        const bool cont_rtl = (cont_wm == GRAVITY_WM_SIDEWAYS_LR)
                                                  ? (base_dir != GRAVITY_DIRECTION_RTL)
                                                  : (base_dir == GRAVITY_DIRECTION_RTL);
                        if (pp.p.has_preceding_logical_in_flow) {
                            ob.static_pos_x = vert_rl ? col_x : (col_x + col_w);
                        } else {
                            ob.static_pos_x = vert_rl ? (col_x + col_w) : col_x;
                        }
                        ob.static_pos_y =
                            cont_rtl ? (cur_y + vert_inline_budget) : cur_y;
                        ob.static_pos_from_right = vert_rl;
                        ob.static_pos_from_bottom = cont_rtl;
                    }
                    ob.has_static_pos = true;
                    continue;
                }
                BoxRecord& b = tree->boxes[pp.p.box];
                GravityRect frag_r{};
                if (pp.p.is_atomic) {
                    const float tot_w = b.border_box.width + b.margin.left + b.margin.right;
                    const GravityComputedStyleExt* aex = box_ext(tree, pp.p.box);
                    const uint8_t valign = aex != nullptr ? aex->vertical_align : 0U;
                    const bool over_is_left = (cont_wm == GRAVITY_WM_SIDEWAYS_LR);
                    float tx_outer = col_x;
                    if (valign == 1U) {
                        tx_outer = over_is_left ? col_x : (col_x + (col_w - tot_w));
                    } else if (valign == 2U) {
                        tx_outer = col_x + (col_w - tot_w) * kHalf;
                    } else if (valign == 3U) {
                        tx_outer = over_is_left ? (col_x + (col_w - tot_w)) : col_x;
                    } else {
                        if (over_is_left) {
                            tx_outer = col_x + (ln.max_ascent - pp.p.ascent);
                        } else {
                            const float item_under = std::max(0.0F, tot_w - pp.p.ascent);
                            const float line_base_from_left =
                                std::max(ln.max_descent, col_w - ln.max_ascent);
                            tx_outer = col_x + (line_base_from_left - item_under);
                        }
                    }
                    const float tx = tx_outer + b.margin.left;
                    const float ty = y_cursor + b.margin.top;
                    shift_box_subtree(tree, pp.p.box, tx - b.border_box.x, ty - b.border_box.y);
                    frag_r = tree->boxes[pp.p.box].border_box;
                } else {
                    const bool over_is_left = (cont_wm == GRAVITY_WM_SIDEWAYS_LR);
                    float fx = col_x;
                    float fw = col_w;
                    if (pp.p.height < col_w - kFlowEps) {
                        if (pp.p.vertical_align == 1U) {
                            fx = over_is_left ? col_x : (col_x + (col_w - pp.p.height));
                            fw = pp.p.height;
                        } else if (pp.p.vertical_align == 2U) {
                            fx = col_x + (col_w - pp.p.height) * kHalf;
                            fw = pp.p.height;
                        } else if (pp.p.vertical_align == 3U) {
                            fx = over_is_left ? (col_x + (col_w - pp.p.height)) : col_x;
                            fw = pp.p.height;
                        }
                    }
                    frag_r = GravityRect{fx, y_cursor, fw, pp.p.width};
                    if (b.kind == GRAVITY_BOX_TEXT) {
                        if (!v_text_has_kept[pp.p.box]) {
                            v_text_has_kept[pp.p.box] = true;
                            v_touched_text.push_back(pp.p.box);
                        }
                        if (v_text_last_line[pp.p.box] != SIZE_MAX && v_text_last_line[pp.p.box] != li &&
                            !v_text_rebuilt[pp.p.box].empty() && v_text_rebuilt[pp.p.box].back() != ' ' &&
                            !pp.p.is_space) {
                            v_text_rebuilt[pp.p.box].push_back(' ');
                        }
                        v_text_rebuilt[pp.p.box].append(pp.p.fragment);
                        v_text_last_line[pp.p.box] = li;
                    }
                    if (!v_initialized[pp.p.box]) {
                        b.content_box = frag_r;
                        v_initialized[pp.p.box] = true;
                    } else {
                        b.content_box = union_rect_v(b.content_box, frag_r);
                    }
                    update_border_box_from_content(b);
                }
                for (GravityBoxId anc = tree->boxes[pp.p.box].parent;
                     anc != GRAVITY_BOX_INVALID && tree->boxes[anc].kind == GRAVITY_BOX_INLINE;
                     anc = tree->boxes[anc].parent) {
                    BoxRecord& ab = tree->boxes[anc];
                    const GravityRect ab_frag{
                        frag_r.x - ab.padding.left - ab.border.left,
                        frag_r.y,
                        frag_r.width + ab.padding.left + ab.border.left + ab.padding.right +
                            ab.border.right,
                        frag_r.height};
                    if (v_anc_first_line[anc] == SIZE_MAX) {
                        v_anc_first_line[anc] = li;
                        v_anc_last_line[anc] = li;
                        ab.inline_first_frag = ab_frag;
                        ab.inline_last_frag = ab_frag;
                        ab.has_inline_frags = true;
                        ab.inline_line_frags.push_back(ab_frag);
                    } else {
                        if (li == v_anc_first_line[anc]) {
                            ab.inline_first_frag = union_rect_v(ab.inline_first_frag, ab_frag);
                        }
                        if (li > v_anc_last_line[anc]) {
                            v_anc_last_line[anc] = li;
                            ab.inline_last_frag = ab_frag;
                            ab.inline_line_frags.push_back(ab_frag);
                        } else if (li == v_anc_last_line[anc]) {
                            ab.inline_last_frag = union_rect_v(ab.inline_last_frag, ab_frag);
                            if (!ab.inline_line_frags.empty()) {
                                ab.inline_line_frags.back() =
                                    union_rect_v(ab.inline_line_frags.back(), ab_frag);
                            }
                        }
                    }
                }
                y_cursor += pp.p.width;
            }
            max_inline_end = std::max(max_inline_end, y_cursor);
        }
        for (const GravityBoxId tbid : v_touched_text) {
            tree->boxes[tbid].text = std::move(v_text_rebuilt[tbid]);
        }
        std::vector<GravityBoxId> v_inline_nodes;
        for (const GravityBoxId ib : inline_boxes) {
            if (tree->boxes[ib].kind == GRAVITY_BOX_INLINE) {
                std::vector<GravityBoxId> sub{ib};
                for (size_t idx = 0U; idx < sub.size(); ++idx) {
                    for (GravityBoxId ch = tree->boxes[sub[idx]].first_child;
                         ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        if (tree->boxes[ch].kind == GRAVITY_BOX_INLINE &&
                            !is_out_of_flow(tree->boxes[ch])) {
                            sub.push_back(ch);
                        }
                    }
                }
                for (auto rit = sub.rbegin(); rit != sub.rend(); ++rit) v_inline_nodes.push_back(*rit);
            }
        }
        for (const GravityBoxId ib : v_inline_nodes) {
            BoxRecord& b = tree->boxes[ib];
            bool first = true;
            float fallback_x = vert_rl ? (content_x + content_width) : content_x;
            float fallback_y = cur_y;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cb = tree->boxes[ch];
                if (is_out_of_flow(cb)) {
                    if (cb.has_static_pos) {
                        fallback_x = cb.static_pos_x;
                        fallback_y = cb.static_pos_y;
                    }
                    continue;
                }
                if (cb.kind == GRAVITY_BOX_TEXT && !v_initialized[ch]) continue;
                if (cb.kind == GRAVITY_BOX_INLINE && !v_initialized[ch]) continue;
                const GravityRect& r = cb.border_box;
                if (first) {
                    b.content_box = r;
                    first = false;
                } else {
                    b.content_box = union_rect_v(b.content_box, r);
                }
            }
            if (first) b.content_box = GravityRect{fallback_x, fallback_y, 0.0F, 0.0F};
            else v_initialized[ib] = true;
            update_border_box_from_content(b);
            if (b.style.position == GRAVITY_POSITION_RELATIVE) {
                float rdx = 0.0F;
                float rdy = 0.0F;
                compute_relative_inset_offset(
                    tree, ib, content_width, has_definite_height ? content_height : 0.0F,
                    base_dir == GRAVITY_DIRECTION_RTL, rdx, rdy);
                shift_box_subtree(tree, ib, rdx, rdy);
            }
        }
        cur_y = max_inline_end;
        return;
    }

    cur_y = packed_end_cross;

    /* Horizontal placement with justify / align + CSS UI 3 text-overflow: ellipsis clipping */
    if (ellipsis_active) {
        const uint32_t ecp = static_cast<uint32_t>(GRAVITY_LAYOUT_ELLIPSIS_CODEPOINT);
        std::string ell_utf8;
        ell_utf8.push_back(static_cast<char>(0xE0U | ((ecp >> 12U) & 0x0FU)));
        ell_utf8.push_back(static_cast<char>(0x80U | ((ecp >> 6U) & 0x3FU)));
        ell_utf8.push_back(static_cast<char>(0x80U | (ecp & 0x3FU)));

        for (Line& ln : lines) {
            if (ln.used_w <= ln.avail_w + kFlowEps || ln.items.empty()) continue;
            const BoxRecord& cb = tree->boxes[container_box];
            const float ell_w =
                measure_text(opts, ell_utf8, cb.style.font_size_px, cb.style.font_weight,
                             cont_ext->letter_spacing_px, cont_ext->word_spacing_px, false, 0.0F, cont_ext)
                    .width_px;
            const float budget = std::max(0.0F, ln.avail_w - ell_w);
            float acc_w = 0.0F;
            size_t cut_idx = ln.items.size();
            for (size_t k = 0U; k < ln.items.size(); ++k) {
                PlacedPiece& it = ln.items[k];
                if (it.p.is_oof_marker) continue;
                if (acc_w + it.p.width <= budget + kFlowEps) {
                    acc_w += it.p.width;
                    continue;
                }
                if (!it.p.is_atomic && !it.p.fragment.empty()) {
                    const BoxRecord& tb = tree->boxes[it.p.box];
                    const GravityComputedStyleExt* tex = box_ext(tree, it.p.box);
                    const float ls = tex != nullptr ? tex->letter_spacing_px : 0.0F;
                    const float ws = tex != nullptr ? tex->word_spacing_px : 0.0F;
                    size_t best_byte = 0U;
                    size_t pos = 0U;
                    while (pos < it.p.fragment.size()) {
                        uint32_t cp = 0U;
                        const size_t step = utf8_decode_one(it.p.fragment, pos, cp);
                        const float pre_w =
                            measure_text(opts, std::string_view(it.p.fragment.data(), pos + step),
                                         tb.style.font_size_px, tb.style.font_weight, ls, ws, false, 0.0F, tex)
                                .width_px;
                        if (acc_w + pre_w > budget + kFlowEps) break;
                        pos += step;
                        best_byte = pos;
                    }
                    it.p.fragment.resize(best_byte);
                    it.p.fragment += ell_utf8;
                    it.p.width = measure_text(opts, it.p.fragment, tb.style.font_size_px,
                                              tb.style.font_weight, ls, ws, false, 0.0F, tex)
                                     .width_px;
                    if (tb.kind == GRAVITY_BOX_TEXT) {
                        tree->boxes[it.p.box].text = it.p.fragment;
                    }
                    acc_w += it.p.width;
                    cut_idx = k + 1U;
                } else {
                    cut_idx = k;
                }
                break;
            }
            if (cut_idx < ln.items.size()) ln.items.resize(cut_idx);
            ln.used_w = acc_w;
        }
    }

    for (size_t li = 0U; li < lines.size(); ++li) {
        Line& ln = lines[li];
        const float raw_free_w = ln.avail_w - ln.used_w;
        const float free_w = std::max(0.0F, raw_free_w);
        const bool do_justify =
            (text_align == GRAVITY_TEXT_ALIGN_JUSTIFY) && !ln.hard_break && (li + 1U < lines.size());
        float extra_per_space = 0.0F;
        if (do_justify && free_w > 0.0F) {
            size_t sp_cnt = 0U;
            for (const PlacedPiece& pp : ln.items) {
                if (pp.p.is_space) ++sp_cnt;
            }
            if (sp_cnt > 0U) extra_per_space = free_w / static_cast<float>(sp_cnt);
        }

        const bool line_rtl = (base_dir == GRAVITY_DIRECTION_RTL);
        float offset = 0.0F;
        if (!do_justify) {
            if (text_align == GRAVITY_TEXT_ALIGN_CENTER) offset = free_w * kHalf;
            else if (text_align == GRAVITY_TEXT_ALIGN_RIGHT ||
                     (line_rtl && text_align == GRAVITY_TEXT_ALIGN_LEFT)) {
                offset = raw_free_w;
            }
        }

        float x_cursor = ln.x_start + offset;
        for (PlacedPiece& it : ln.items) {
            it.rel_x = x_cursor;
            if (it.p.is_oof_marker) {
                BoxRecord& ob = tree->boxes[it.p.box];
                const GravityComputedStyleExt* oex = box_ext(tree, it.p.box);
                const bool hyp_inline = (oex != nullptr && oex->was_inline_display);
                if (hyp_inline) {
                    ob.static_pos_x = x_cursor;
                    ob.static_pos_y = ln.y;
                    ob.static_pos_from_right = ((it.p.bidi_level % 2U) != 0U);
                } else {
                    ob.static_pos_x = line_rtl ? (content_x + content_width) : content_x;
                    ob.static_pos_y =
                        it.p.has_preceding_logical_in_flow ? (ln.y + ln.height) : ln.y;
                    ob.static_pos_from_right = line_rtl;
                }
                ob.has_static_pos = true;
                continue;
            }
            x_cursor += it.p.width + (it.p.is_space ? extra_per_space : 0.0F);
        }
    }

    const GravityComputedStyle* first_line_style = nullptr;
    GravityComputedStyle first_line_base{};
    if (container_box != GRAVITY_BOX_INVALID && !lines.empty() && styles != nullptr) {
        const BoxRecord& cb = tree->boxes[container_box];
        const bool can_have_fl =
            (cb.kind == GRAVITY_BOX_BLOCK || cb.kind == GRAVITY_BOX_ANONYMOUS_BLOCK ||
             cb.kind == GRAVITY_BOX_INLINE_BLOCK || cb.kind == GRAVITY_BOX_TABLE_CELL);
        if (can_have_fl) {
            if (cb.dom_node != GRAVITY_NODE_INVALID) {
                first_line_style = gravity_css_first_line_style_for_node(styles, cb.dom_node);
                first_line_base = cb.style;
            } else if (cb.kind == GRAVITY_BOX_ANONYMOUS_BLOCK &&
                       cb.parent != GRAVITY_BOX_INVALID &&
                       tree->boxes[cb.parent].first_child == container_box &&
                       tree->boxes[cb.parent].dom_node != GRAVITY_NODE_INVALID) {
                const BoxRecord& pb = tree->boxes[cb.parent];
                if (pb.kind == GRAVITY_BOX_BLOCK || pb.kind == GRAVITY_BOX_INLINE_BLOCK ||
                    pb.kind == GRAVITY_BOX_TABLE_CELL) {
                    first_line_style = gravity_css_first_line_style_for_node(styles, pb.dom_node);
                    first_line_base = pb.style;
                }
            }
        }
    }
    if (first_line_style != nullptr && !is_vert_wm && !lines.empty()) {
        const float fl_lh = first_line_style->line_height_px;
        const float base_lh = first_line_base.line_height_px;
        constexpr float kFlLhEps = 1e-3F;
        if (fl_lh > 0.0F && std::fabs(fl_lh - base_lh) > kFlLhEps && fl_lh > lines[0].height) {
            const float delta = fl_lh - lines[0].height;
            lines[0].height = fl_lh;
            for (size_t li = 1U; li < lines.size(); ++li) {
                lines[li].y += delta;
            }
            cur_y += delta;
        }
    }

    const bool has_multicol = [&]() noexcept -> bool {
        if (tree->boxes[container_box].kind == GRAVITY_BOX_GRID ||
            tree->boxes[container_box].kind == GRAVITY_BOX_FLEX) {
            return false;
        }
        for (GravityBoxId cur = container_box; cur != GRAVITY_BOX_INVALID; cur = tree->boxes[cur].parent) {
            const GravityBoxKind cur_k = tree->boxes[cur].kind;
            if (cur_k == GRAVITY_BOX_GRID || cur_k == GRAVITY_BOX_FLEX) return false;
            const GravityComputedStyleExt* cex = box_ext(tree, cur);
            if (cex != nullptr &&
                (cex->column_count > 1U ||
                 (cex->column_width.unit == GRAVITY_LEN_PX && cex->column_width.value > 0.0F))) {
                return true;
            }
        }
        return false;
    }();
    const bool split_mc_lines = (has_multicol && first_line_style == nullptr && lines.size() > 1U);
    const bool track_line_frags = split_mc_lines || (!is_vert_wm && first_line_style == nullptr && lines.size() > 1U);
    struct PerLineTextFrag {
        GravityBoxId bid = GRAVITY_BOX_INVALID;
        size_t line_idx = 0U;
        GravityRect rect{};
        std::string text;
    };
    std::vector<PerLineTextFrag> mc_frags;

    /* Commit bounding rects onto inline/text/atomic boxes and per-line inline fragment CBs */
    std::vector<bool> initialized(tree->boxes.size(), false);
    std::vector<std::string> text_rebuilt(tree->boxes.size());
    std::vector<size_t> text_last_line(tree->boxes.size(), SIZE_MAX);
    std::vector<bool> text_has_kept(tree->boxes.size(), false);
    std::vector<GravityBoxId> touched_text_boxes;
    std::vector<std::string> line0_text;
    std::vector<GravityRect> line0_rect;
    std::vector<bool> line0_seen;
    std::vector<bool> later_seen;
    std::vector<GravityBoxId> line0_boxes;
    if (first_line_style != nullptr) {
        const size_t nboxes = tree->boxes.size();
        line0_text.resize(nboxes);
        line0_rect.resize(nboxes);
        line0_seen.assign(nboxes, false);
        later_seen.assign(nboxes, false);
    }
    std::vector<size_t> anc_first_line(tree->boxes.size(), SIZE_MAX);
    std::vector<size_t> anc_last_line(tree->boxes.size(), 0U);
    auto union_rect = [](const GravityRect& a, const GravityRect& b) noexcept -> GravityRect {
        const float x0 = std::min(a.x, b.x);
        const float y0 = std::min(a.y, b.y);
        const float x1 = std::max(a.x + a.width, b.x + b.width);
        const float y1 = std::max(a.y + a.height, b.y + b.height);
        return GravityRect{x0, y0, x1 - x0, y1 - y0};
    };
    for (size_t li = 0U; li < lines.size(); ++li) {
        const Line& ln = lines[li];
        for (const PlacedPiece& pp : ln.items) {
            if (pp.p.is_oof_marker) continue;
            BoxRecord& b = tree->boxes[pp.p.box];
            GravityRect frag_r{};
            if (pp.p.is_atomic) {
                const float target_bx = pp.rel_x + b.margin.left;
                const GravityComputedStyleExt* aex = box_ext(tree, pp.p.box);
                const uint8_t valign = aex != nullptr ? aex->vertical_align : kVaBaseline;
                const float box_h = b.border_box.height + b.margin.top + b.margin.bottom;
                const float parent_fs =
                    (container_box != GRAVITY_BOX_INVALID && container_box < tree->boxes.size())
                        ? tree->boxes[container_box].style.font_size_px
                        : 0.0F;
                float target_by = ln.y + (ln.max_ascent - pp.p.ascent) + b.margin.top;
                if (valign == kVaTop || valign == kVaTextTop) {
                    target_by = ln.y + b.margin.top;
                } else if (valign == kVaMiddle) {
                    if (ln.max_ascent > 0.0F && parent_fs > 0.0F) {
                        const float x_h = compute_parent_x_height_px(tree, container_box, opts);
                        target_by = std::clamp(
                            ln.y + ln.max_ascent - (x_h * kHalf) - (box_h * kHalf) + b.margin.top,
                            ln.y + b.margin.top,
                            ln.y + std::max(0.0F, ln.height - box_h) + b.margin.top);
                    } else {
                        target_by = ln.y + std::max(0.0F, (ln.height - box_h) * kHalf) + b.margin.top;
                    }
                } else if (valign == kVaBottom || valign == kVaTextBottom) {
                    target_by = ln.y + (ln.height - box_h) + b.margin.top;
                } else if (valign == kVaLength || valign == kVaSub || valign == kVaSuper) {
                    const float va_shift = compute_valign_baseline_shift_px(
                        b, aex, valign, pp.p.vertical_align_px, parent_fs);
                    target_by = ln.y + (ln.max_ascent - pp.p.ascent - va_shift) + b.margin.top;
                }
                shift_box_subtree(tree, pp.p.box, target_bx - b.border_box.x, target_by - b.border_box.y);
                frag_r = tree->boxes[pp.p.box].border_box;
            } else {
                const float px0 = pp.rel_x + pp.p.inline_left_inset;
                const float pw0 = std::max(0.0F, pp.p.width - pp.p.inline_left_inset - pp.p.inline_right_inset);
                const float parent_fs =
                    (container_box != GRAVITY_BOX_INVALID && container_box < tree->boxes.size())
                        ? tree->boxes[container_box].style.font_size_px
                        : 0.0F;
                float py0 = (ln.max_ascent > pp.p.ascent && pp.p.ascent > 0.0F)
                                ? (ln.y + (ln.max_ascent - pp.p.ascent))
                                : ln.y;
                if (pp.p.vertical_align == kVaTop || pp.p.vertical_align == kVaTextTop) {
                    py0 = ln.y;
                } else if (pp.p.vertical_align == kVaMiddle) {
                    if (ln.max_ascent > 0.0F && parent_fs > 0.0F) {
                        const float x_h = compute_parent_x_height_px(tree, container_box, opts);
                        py0 = std::clamp(
                            ln.y + ln.max_ascent - (x_h * kHalf) - (pp.p.height * kHalf),
                            ln.y, ln.y + std::max(0.0F, ln.height - pp.p.height));
                    } else {
                        py0 = ln.y + std::max(0.0F, (ln.height - pp.p.height) * kHalf);
                    }
                } else if (pp.p.vertical_align == kVaBottom || pp.p.vertical_align == kVaTextBottom) {
                    py0 = ln.y + std::max(0.0F, ln.height - pp.p.height);
                } else if (pp.p.vertical_align == kVaLength || pp.p.vertical_align == kVaSub ||
                           pp.p.vertical_align == kVaSuper) {
                    const float va_shift = compute_valign_baseline_shift_px(
                        b, nullptr, pp.p.vertical_align, pp.p.vertical_align_px, parent_fs);
                    py0 = ln.y + (ln.max_ascent - pp.p.ascent - va_shift);
                }
                frag_r = GravityRect{px0, py0, pw0, pp.p.height};
                if (first_line_style != nullptr && li == 0U && b.kind == GRAVITY_BOX_TEXT) {
                    if (!line0_seen[pp.p.box]) {
                        line0_seen[pp.p.box] = true;
                        line0_rect[pp.p.box] = frag_r;
                        line0_boxes.push_back(pp.p.box);
                    } else {
                        line0_rect[pp.p.box] = union_rect(line0_rect[pp.p.box], frag_r);
                    }
                    line0_text[pp.p.box].append(pp.p.fragment);
                } else {
                    if (b.kind == GRAVITY_BOX_TEXT) {
                        if (track_line_frags) {
                            if (!mc_frags.empty() && mc_frags.back().bid == pp.p.box &&
                                mc_frags.back().line_idx == li) {
                                mc_frags.back().rect = union_rect(mc_frags.back().rect, frag_r);
                                mc_frags.back().text.append(pp.p.fragment);
                            } else {
                                mc_frags.push_back(PerLineTextFrag{pp.p.box, li, frag_r, pp.p.fragment});
                            }
                        }
                        if (first_line_style != nullptr) later_seen[pp.p.box] = true;
                        if (!text_has_kept[pp.p.box]) {
                            text_has_kept[pp.p.box] = true;
                            touched_text_boxes.push_back(pp.p.box);
                        }
                        if (text_last_line[pp.p.box] != SIZE_MAX && text_last_line[pp.p.box] != li &&
                            !text_rebuilt[pp.p.box].empty() && text_rebuilt[pp.p.box].back() != ' ' &&
                            !pp.p.is_space) {
                            text_rebuilt[pp.p.box].push_back(' ');
                        }
                        text_rebuilt[pp.p.box].append(pp.p.fragment);
                        text_last_line[pp.p.box] = li;
                    }
                    if (!initialized[pp.p.box]) {
                        b.content_box = frag_r;
                        initialized[pp.p.box] = true;
                    } else {
                        b.content_box = union_rect(b.content_box, frag_r);
                    }
                    update_border_box_from_content(b);
                }
            }
            for (GravityBoxId anc = tree->boxes[pp.p.box].parent;
                 anc != GRAVITY_BOX_INVALID && tree->boxes[anc].kind == GRAVITY_BOX_INLINE;
                 anc = tree->boxes[anc].parent) {
                BoxRecord& ab = tree->boxes[anc];
                const GravityRect ab_frag{
                    frag_r.x - ab.padding.left - ab.border.left,
                    frag_r.y - ab.padding.top - ab.border.top,
                    frag_r.width + ab.padding.left + ab.border.left + ab.padding.right + ab.border.right,
                    frag_r.height + ab.padding.top + ab.border.top + ab.padding.bottom +
                        ab.border.bottom};
                if (anc_first_line[anc] == SIZE_MAX) {
                    anc_first_line[anc] = li;
                    anc_last_line[anc] = li;
                    ab.inline_first_frag = ab_frag;
                    ab.inline_last_frag = ab_frag;
                    ab.has_inline_frags = true;
                    ab.inline_line_frags.push_back(ab_frag);
                } else {
                    if (li == anc_first_line[anc]) {
                        ab.inline_first_frag = union_rect(ab.inline_first_frag, ab_frag);
                    }
                    if (li > anc_last_line[anc]) {
                        anc_last_line[anc] = li;
                        ab.inline_last_frag = ab_frag;
                        ab.inline_line_frags.push_back(ab_frag);
                    } else if (li == anc_last_line[anc]) {
                        ab.inline_last_frag = union_rect(ab.inline_last_frag, ab_frag);
                        if (!ab.inline_line_frags.empty()) {
                            ab.inline_line_frags.back() = union_rect(ab.inline_line_frags.back(), ab_frag);
                        }
                    }
                }
            }
        }
    }
    for (const GravityBoxId tbid : touched_text_boxes) {
        tree->boxes[tbid].text = std::move(text_rebuilt[tbid]);
        tree->boxes[tbid].text_line_frags.clear();
    }
    if (track_line_frags && !mc_frags.empty()) {
        std::unordered_map<GravityBoxId, std::vector<PerLineTextFrag>> by_box;
        std::vector<GravityBoxId> order_bids;
        for (auto& fr : mc_frags) {
            if (!by_box.contains(fr.bid)) order_bids.push_back(fr.bid);
            by_box[fr.bid].push_back(std::move(fr));
        }
        for (const GravityBoxId bid : order_bids) {
            auto& flist = by_box[bid];
            if (flist.size() <= 1U) continue;
            if (split_mc_lines) {
                BoxRecord& orig = tree->boxes[bid];
                const GravityComputedStyle orig_style = orig.style;
                const GravityBoxId parent = orig.parent;
                const GravityBoxId orig_after = orig.next_sibling;
                orig.text = std::move(flist[0].text);
                orig.content_box = flist[0].rect;
                update_border_box_from_content(orig);
                for (size_t fi = 1U; fi < flist.size(); ++fi) {
                    const GravityBoxId sb = create_synthetic_box(tree, GRAVITY_BOX_TEXT, orig_style);
                    BoxRecord& srec = tree->boxes[sb];
                    srec.text = std::move(flist[fi].text);
                    srec.content_box = flist[fi].rect;
                    update_border_box_from_content(srec);
                    insert_box_before(tree, parent, orig_after, sb);
                }
            } else {
                auto& dst = tree->boxes[bid].text_line_frags;
                dst.reserve(flist.size());
                for (auto& fr : flist) {
                    dst.push_back(BoxRecord::TextLineFragment{fr.rect, std::move(fr.text)});
                }
            }
        }
    }
    if (first_line_style != nullptr && !line0_boxes.empty()) {
        auto color_eq = [](GravityCssColor a, GravityCssColor b) noexcept {
            return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
        };
        auto apply_fl_style = [&](GravityComputedStyle& dst) noexcept {
            if (!color_eq(first_line_style->color, first_line_base.color)) {
                dst.color = first_line_style->color;
            }
            if (first_line_style->font_weight != first_line_base.font_weight) {
                dst.font_weight = first_line_style->font_weight;
            }
            if (!color_eq(first_line_style->background_color, first_line_base.background_color)) {
                dst.background_color = first_line_style->background_color;
            }
        };
        for (const GravityBoxId bid : line0_boxes) {
            if (!later_seen[bid]) {
                BoxRecord& tb = tree->boxes[bid];
                tb.text = std::move(line0_text[bid]);
                tb.content_box = line0_rect[bid];
                update_border_box_from_content(tb);
                apply_fl_style(tb.style);
                initialized[bid] = true;
            } else {
                const GravityComputedStyle orig_style = tree->boxes[bid].style;
                const GravityBoxId parent = tree->boxes[bid].parent;
                const GravityBoxId l0 = create_synthetic_box(tree, GRAVITY_BOX_TEXT, orig_style);
                BoxRecord& lb = tree->boxes[l0];
                lb.text = std::move(line0_text[bid]);
                lb.content_box = line0_rect[bid];
                update_border_box_from_content(lb);
                apply_fl_style(lb.style);
                insert_box_before(tree, parent, bid, l0);
                if (l0 < initialized.size()) initialized[l0] = true;
            }
        }
    }

    /* Bounding boxes for inline elements (recursive post-order for nested spans!) */
    std::vector<GravityBoxId> inline_nodes;
    for (const GravityBoxId ib : inline_boxes) {
        if (tree->boxes[ib].kind == GRAVITY_BOX_INLINE) {
            std::vector<GravityBoxId> sub{ib};
            for (size_t idx = 0U; idx < sub.size(); ++idx) {
                for (GravityBoxId ch = tree->boxes[sub[idx]].first_child;
                     ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    if (tree->boxes[ch].kind == GRAVITY_BOX_INLINE && !is_out_of_flow(tree->boxes[ch])) {
                        sub.push_back(ch);
                    }
                }
            }
            for (auto rit = sub.rbegin(); rit != sub.rend(); ++rit) inline_nodes.push_back(*rit);
        }
    }
    for (const GravityBoxId ib : inline_nodes) {
        BoxRecord& b = tree->boxes[ib];
        bool first = true;
        float fallback_x = content_x;
        float fallback_y = lines.empty() ? cur_y : lines.front().y;
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb)) {
                if (cb.has_static_pos) {
                    fallback_x = cb.static_pos_x;
                    fallback_y = cb.static_pos_y;
                }
                continue;
            }
            if ((cb.kind == GRAVITY_BOX_TEXT || cb.kind == GRAVITY_BOX_INLINE) &&
                ch < initialized.size() && !initialized[ch]) {
                continue;
            }
            const GravityRect& r = cb.border_box;
            if (first) {
                b.content_box = r;
                first = false;
            } else {
                const float x0 = std::min(b.content_box.x, r.x);
                const float y0 = std::min(b.content_box.y, r.y);
                const float x1 = std::max(b.content_box.x + b.content_box.width, r.x + r.width);
                const float y1 = std::max(b.content_box.y + b.content_box.height, r.y + r.height);
                b.content_box = GravityRect{x0, y0, x1 - x0, y1 - y0};
            }
        }
        if (first) {
            b.content_box = GravityRect{fallback_x, fallback_y, 0.0F, 0.0F};
        } else if (ib < initialized.size()) {
            initialized[ib] = true;
        }
        update_border_box_from_content(b);
        if (b.style.position == GRAVITY_POSITION_RELATIVE) {
            float rdx = 0.0F;
            float rdy = 0.0F;
            compute_relative_inset_offset(
                tree, ib, content_width, has_definite_height ? content_height : 0.0F,
                base_dir == GRAVITY_DIRECTION_RTL, rdx, rdy);
            shift_box_subtree(tree, ib, rdx, rdy);
        }
    }
}

void position_all_out_of_flow(GravityLayoutTree* tree,
                              const GravityStyleTree* styles,
                              const GravityLayoutOptions& opts,
                              size_t depth) {
    /* CSS Anchor Positioning Level 1: collect --anchor-name border boxes in tree order */
    std::unordered_map<std::string, GravityRect> anchor_boxes;
    for (GravityBoxId ab_id = 1U; ab_id < tree->boxes.size(); ++ab_id) {
        const BoxRecord& ab = tree->boxes[ab_id];
        if (is_out_of_flow(ab) || ab.style.display == GRAVITY_DISPLAY_NONE) continue;
        const GravityComputedStyleExt* aex = box_ext(tree, ab_id);
        if (aex != nullptr && aex->anchor_name[0] != '\0') {
            anchor_boxes[aex->anchor_name] = ab.border_box;
        }
    }

    auto resolve_anchor_target = [&](const char* pos_anchor_name,
                                     const GravityCssAnchorSpec& spec,
                                     GravityRect& out_r) -> bool {
        const char* nm = (spec.target_name[0] != '\0')
                             ? spec.target_name
                             : (pos_anchor_name != nullptr ? pos_anchor_name : "");
        if (nm == nullptr || nm[0] == '\0') return false;
        auto ait = anchor_boxes.find(nm);
        if (ait == anchor_boxes.end()) return false;
        out_r = ait->second;
        return true;
    };

    auto resolve_cb_writing_dir = [&](GravityBoxId child_id,
                                      GravityCssWritingMode& out_wm,
                                      GravityCssDirection& out_dir) noexcept {
        out_wm = GRAVITY_WM_HORIZONTAL_TB;
        out_dir = GRAVITY_DIRECTION_LTR;
        const BoxRecord& cb_child = tree->boxes[child_id];
        const bool is_fixed = (cb_child.style.position == GRAVITY_POSITION_FIXED);
        for (GravityBoxId p = cb_child.parent; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
            const BoxRecord& pb = tree->boxes[p];
            const GravityComputedStyleExt* pex = box_ext(tree, p);
            const bool is_transform_cb =
                pb.style.transform.has_transform ||
                (pex != nullptr &&
                 (pex->transform_3d.has_3d || pex->transform_3d.has_pct_translate ||
                  pex->has_scale || pex->has_rotate || pex->will_change_cb || pex->has_filter_effect ||
                  (pex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
            const bool is_pos_cb = !is_fixed && (pb.style.position != GRAVITY_POSITION_STATIC);
            if (is_transform_cb || is_pos_cb) {
                out_wm = (pex != nullptr) ? pex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
                out_dir = pb.style.direction;
                return;
            }
        }
        if (tree->root_box != GRAVITY_BOX_INVALID && tree->root_box < tree->boxes.size()) {
            const GravityComputedStyleExt* rex = box_ext(tree, tree->root_box);
            out_wm = (rex != nullptr) ? rex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            out_dir = tree->boxes[tree->root_box].style.direction;
        }
    };

    struct OofEvalResult {
        float nx = 0.0F;
        float ny = 0.0F;
        float cw = 0.0F;
        float ch = 0.0F;
        float ml = 0.0F;
        float mr = 0.0F;
        float mt = 0.0F;
        float mb = 0.0F;
        float imcb_w = 0.0F;
        float imcb_h = 0.0F;
        bool fits_cb = true;
    };

    /* Index loop allows arbitrarily nested abspos children discovered during OOF layout! */
    for (size_t i = 0U; i < tree->deferred_oof_boxes.size(); ++i) {
        const GravityBoxId child = tree->deferred_oof_boxes[i];
        GravityRect cb{};
        find_containing_block(tree, child, opts, cb);
        GravityCssWritingMode oof_cb_wm = GRAVITY_WM_HORIZONTAL_TB;
        GravityCssDirection oof_cb_dir = GRAVITY_DIRECTION_LTR;
        resolve_cb_writing_dir(child, oof_cb_wm, oof_cb_dir);

        BoxRecord& b_init = tree->boxes[child];
        const GravityComputedStyleExt* child_ext = box_ext(tree, child);
        const GravityCssEdges saved_inset = b_init.style.inset;
        const GravityCssEdges saved_margin = b_init.style.margin;
        const GravityCssLength saved_w = b_init.style.width;
        const GravityCssLength saved_h = b_init.style.height;
        const GravityCssLength saved_min_w = b_init.style.min_width;
        const GravityCssLength saved_max_w = b_init.style.max_width;
        const GravityCssLength saved_min_h = b_init.style.min_height;
        const GravityCssLength saved_max_h = b_init.style.max_height;
        const bool saved_has_align_self = b_init.style.has_align_self;
        const GravityCssAlign saved_align_self = b_init.style.align_self;

        auto make_base_candidate = [&]() -> GravityCssPositionTryCandidate {
            GravityCssPositionTryCandidate c{};
            c.inset = saved_inset;
            c.margin = saved_margin;
            c.width = saved_w;
            c.height = saved_h;
            c.min_width = saved_min_w;
            c.max_width = saved_max_w;
            c.min_height = saved_min_h;
            c.max_height = saved_max_h;
            c.has_align_self = saved_has_align_self;
            c.align_self = saved_align_self;
            c.align_self_flags = (child_ext != nullptr) ? child_ext->align_self_flags
                                                        : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL);
            c.has_justify_self = (child_ext != nullptr) ? child_ext->has_justify_self : false;
            c.justify_self = (child_ext != nullptr) ? child_ext->justify_self : GRAVITY_ALIGN_STRETCH;
            c.justify_self_flags = (child_ext != nullptr) ? child_ext->justify_self_flags
                                                          : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL);
            if (child_ext != nullptr) {
                std::memcpy(c.position_anchor, child_ext->position_anchor, sizeof(c.position_anchor));
                for (size_t k = 0U; k < 4U; ++k) c.anchor_insets[k] = child_ext->anchor_insets[k];
                for (size_t k = 0U; k < 2U; ++k) c.anchor_sizes[k] = child_ext->anchor_sizes[k];
            }
            if (styles != nullptr && b_init.dom_node != GRAVITY_NODE_INVALID) {
                (void)gravity_css_resolve_position_area(styles, b_init.dom_node, oof_cb_wm, oof_cb_dir, &c.area);
            }
            return c;
        };

        auto evaluate_candidate = [&](const GravityCssPositionTryCandidate& cand,
                                      bool commit_layout) -> OofEvalResult {
            OofEvalResult res{};
            BoxRecord& b = tree->boxes[child];
            b.style.inset = cand.inset;
            b.style.margin = cand.margin;
            b.style.width = cand.width;
            b.style.height = cand.height;
            b.style.min_width = cand.min_width;
            b.style.max_width = cand.max_width;
            b.style.min_height = cand.min_height;
            b.style.max_height = cand.max_height;
            b.style.has_align_self = cand.has_align_self;
            b.style.align_self = cand.align_self;

            GravityRect eff_cb = cb;
            GravityRect default_anchor{};
            bool has_default_anchor = false;
            if (cand.position_anchor[0] != '\0') {
                auto ait = anchor_boxes.find(cand.position_anchor);
                if (ait != anchor_boxes.end()) {
                    default_anchor = ait->second;
                    has_default_anchor = true;
                }
            }

            const bool use_pos_area = (cand.area.active && has_default_anchor);
            if (use_pos_area) {
                /* CSS Anchor Positioning §3.1: 3x3 grid lines extend past CB when anchor is outside CB. */
                const float xs[4] = {
                    std::min(cb.x, default_anchor.x),
                    default_anchor.x,
                    default_anchor.x + default_anchor.width,
                    std::max(cb.x + cb.width, default_anchor.x + default_anchor.width)
                };
                const float ys[4] = {
                    std::min(cb.y, default_anchor.y),
                    default_anchor.y,
                    default_anchor.y + default_anchor.height,
                    std::max(cb.y + cb.height, default_anchor.y + default_anchor.height)
                };
                const uint8_t x0 = std::min<uint8_t>(cand.area.x0, 3U);
                const uint8_t x1 = std::clamp<uint8_t>(cand.area.x1, x0, 3U);
                const uint8_t y0 = std::min<uint8_t>(cand.area.y0, 3U);
                const uint8_t y1 = std::clamp<uint8_t>(cand.area.y1, y0, 3U);
                eff_cb = GravityRect{xs[x0], ys[y0], std::max(0.0F, xs[x1] - xs[x0]),
                                     std::max(0.0F, ys[y1] - ys[y0])};
                /* CSS Anchor Positioning §3.2: auto insets resolve to 0px inside position-area IMCB. */
                auto zero_if_auto = [](GravityCssLength& l, const GravityCssAnchorSpec& sp) noexcept {
                    if (!sp.has_anchor && (l.unit == GRAVITY_LEN_AUTO || l.unit == GRAVITY_LEN_NONE)) {
                        l = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
                    }
                };
                zero_if_auto(b.style.inset.top, cand.anchor_insets[0]);
                zero_if_auto(b.style.inset.right, cand.anchor_insets[1]);
                zero_if_auto(b.style.inset.bottom, cand.anchor_insets[2]);
                zero_if_auto(b.style.inset.left, cand.anchor_insets[3]);
            }
            res.imcb_w = eff_cb.width;
            res.imcb_h = eff_cb.height;

            auto apply_anchor_inset = [&](size_t edge_idx, GravityCssLength& dst_len, bool is_vert,
                                          bool is_end) {
                const GravityCssAnchorSpec& sp = cand.anchor_insets[edge_idx];
                if (!sp.has_anchor) return;
                GravityRect ar{};
                if (!resolve_anchor_target(cand.position_anchor, sp, ar)) return;
                float coord = 0.0F;
                switch (sp.edge) {
                    case GRAVITY_ANCHOR_TOP: coord = ar.y; break;
                    case GRAVITY_ANCHOR_BOTTOM: coord = ar.y + ar.height; break;
                    case GRAVITY_ANCHOR_LEFT: coord = ar.x; break;
                    case GRAVITY_ANCHOR_RIGHT: coord = ar.x + ar.width; break;
                    case GRAVITY_ANCHOR_CENTER:
                        coord = is_vert ? (ar.y + ar.height * kHalf) : (ar.x + ar.width * kHalf);
                        break;
                    case GRAVITY_ANCHOR_START:
                        coord = (is_vert ? ar.y : ar.x) + (is_vert ? ar.height : ar.width) * sp.ratio;
                        break;
                    case GRAVITY_ANCHOR_END:
                        coord = (sp.ratio > 0.0F)
                                    ? ((is_vert ? ar.y : ar.x) + (is_vert ? ar.height : ar.width) * sp.ratio)
                                    : (is_vert ? (ar.y + ar.height) : (ar.x + ar.width));
                        break;
                    case GRAVITY_ANCHOR_INSIDE:
                        coord = is_vert ? (is_end ? (ar.y + ar.height) : ar.y)
                                        : (is_end ? (ar.x + ar.width) : ar.x);
                        break;
                    case GRAVITY_ANCHOR_OUTSIDE:
                        coord = is_vert ? (is_end ? ar.y : (ar.y + ar.height))
                                        : (is_end ? ar.x : (ar.x + ar.width));
                        break;
                    default:
                        return;
                }
                const float inset_px =
                    is_vert ? (is_end ? ((eff_cb.y + eff_cb.height) - coord) : (coord - eff_cb.y))
                            : (is_end ? ((eff_cb.x + eff_cb.width) - coord) : (coord - eff_cb.x));
                dst_len = GravityCssLength{GRAVITY_LEN_PX, inset_px, 0.0F};
            };
            apply_anchor_inset(0U, b.style.inset.top, true, false);
            apply_anchor_inset(1U, b.style.inset.right, false, true);
            apply_anchor_inset(2U, b.style.inset.bottom, true, true);
            apply_anchor_inset(3U, b.style.inset.left, false, false);

            auto apply_anchor_size = [&](size_t dim_idx, GravityCssLength& dst_len, bool is_width_dim) {
                const GravityCssAnchorSpec& sp = cand.anchor_sizes[dim_idx];
                if (!sp.has_anchor) return;
                GravityRect ar{};
                if (!resolve_anchor_target(cand.position_anchor, sp, ar)) return;
                float val_px = 0.0F;
                if (sp.edge == GRAVITY_ANCHOR_SIZE_WIDTH || sp.edge == GRAVITY_ANCHOR_SIZE_INLINE) {
                    val_px = (sp.edge == GRAVITY_ANCHOR_SIZE_INLINE && child_ext != nullptr &&
                              is_vertical_writing_mode(child_ext->writing_mode))
                                 ? ar.height
                                 : ar.width;
                } else if (sp.edge == GRAVITY_ANCHOR_SIZE_HEIGHT ||
                           sp.edge == GRAVITY_ANCHOR_SIZE_BLOCK) {
                    val_px = (sp.edge == GRAVITY_ANCHOR_SIZE_BLOCK && child_ext != nullptr &&
                              is_vertical_writing_mode(child_ext->writing_mode))
                                 ? ar.width
                                 : ar.height;
                } else {
                    val_px = is_width_dim ? ar.width : ar.height;
                }
                dst_len = GravityCssLength{GRAVITY_LEN_PX, val_px, 0.0F};
            };
            apply_anchor_size(0U, b.style.width, true);
            apply_anchor_size(1U, b.style.height, false);

            b.padding = resolve_edges_px(b.style.padding, eff_cb.width);
            b.border = resolve_edges_px(b.style.border_width, eff_cb.width);

            const float h_chrome = b.padding.left + b.padding.right + b.border.left + b.border.right;
            const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
            const bool is_bb = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
            const GravityCssLength saved_w_oof = b.style.width;
            const GravityCssLength saved_h_oof = b.style.height;
            const bool h_shrink_oof =
                (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE) &&
                (b.style.inset.left.unit == GRAVITY_LEN_AUTO || b.style.inset.left.unit == GRAVITY_LEN_NONE) &&
                (b.style.inset.right.unit == GRAVITY_LEN_AUTO || b.style.inset.right.unit == GRAVITY_LEN_NONE);
            const bool v_def_oof =
                ((b.style.height.unit != GRAVITY_LEN_AUTO && b.style.height.unit != GRAVITY_LEN_NONE) ||
                 ((b.style.inset.top.unit != GRAVITY_LEN_AUTO && b.style.inset.top.unit != GRAVITY_LEN_NONE) &&
                  (b.style.inset.bottom.unit != GRAVITY_LEN_AUTO &&
                   b.style.inset.bottom.unit != GRAVITY_LEN_NONE)));
            const bool saved_oof_pre_h = b.oof_height_pre_resolved;
            if (h_shrink_oof && v_def_oof) {
                float p_mt = 0.0F, p_mb = 0.0F, p_ch = 0.0F;
                (void)solve_oof_axis(
                    tree, child, false, "top", "bottom", "height", "margin-top", "margin-bottom",
                    eff_cb.y, eff_cb.height, b.style.inset.top, b.style.inset.bottom,
                    b.style.height, b.style.min_height, b.style.max_height,
                    b.style.margin.top, b.style.margin.bottom, is_bb,
                    b.padding.top + b.padding.bottom, b.border.top + b.border.bottom,
                    0.0F, 0.0F, b.has_static_pos ? b.static_pos_y : eff_cb.y, nullptr, p_mt, p_mb, p_ch);
                b.style.height = GravityCssLength{GRAVITY_LEN_PX, is_bb ? (p_ch + v_chrome) : p_ch, 0.0F};
                b.oof_height_pre_resolved = true;
            }
            const IntrinsicSizes intr = compute_intrinsic_sizes(tree, child, opts, true, false);
            if (h_shrink_oof && v_def_oof) {
                b.style.height = saved_h_oof;
                b.oof_height_pre_resolved = saved_oof_pre_h;
            }

            /* For position-area with non-stretch normal alignment and auto size, size fits content
               rather than stretching to fill IMCB (CSS Anchor Positioning §3.2). */
            const bool cb_vert_loc = is_vertical_writing_mode(oof_cb_wm);
            const bool h_explicit_stretch =
                cb_vert_loc ? (cand.has_align_self && cand.align_self == GRAVITY_ALIGN_STRETCH &&
                               (cand.align_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U)
                            : (cand.has_justify_self && cand.justify_self == GRAVITY_ALIGN_STRETCH &&
                               (cand.justify_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
            const bool v_explicit_stretch =
                cb_vert_loc ? (cand.has_justify_self && cand.justify_self == GRAVITY_ALIGN_STRETCH &&
                               (cand.justify_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U)
                            : (cand.has_align_self && cand.align_self == GRAVITY_ALIGN_STRETCH &&
                               (cand.align_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
            GravityCssLength solve_w_len = saved_w_oof;
            if (use_pos_area && !h_explicit_stretch &&
                (solve_w_len.unit == GRAVITY_LEN_AUTO || solve_w_len.unit == GRAVITY_LEN_NONE)) {
                solve_w_len = GravityCssLength{GRAVITY_LEN_FIT_CONTENT, 0.0F, 0.0F};
            }

            float ml = 0.0F, mr = 0.0F, cw = 0.0F;
            float nx = solve_oof_axis(
                tree, child, true, "left", "right", "width", "margin-left", "margin-right",
                eff_cb.x, eff_cb.width, b.style.inset.left, b.style.inset.right, solve_w_len,
                b.style.min_width, b.style.max_width, b.style.margin.left, b.style.margin.right, is_bb,
                b.padding.left + b.padding.right, b.border.left + b.border.right,
                intr.min_content_width, intr.max_content_width, b.has_static_pos ? b.static_pos_x : eff_cb.x,
                &intr, ml, mr, cw);
            b.margin.left = ml;
            b.margin.right = mr;

            b.style.width = GravityCssLength{GRAVITY_LEN_PX, is_bb ? (cw + h_chrome) : cw, 0.0F};
            b.oof_width_pre_resolved = true;
            b.content_box = GravityRect{nx + b.padding.left + b.border.left, eff_cb.y, cw, 0.0F};

            FloatTracker oof_floats;
            const GravityCssLength oof_saved_h = tree->boxes[child].style.height;
            const bool oof_has_cs_h =
                (child_ext != nullptr &&
                 (child_ext->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_HEIGHT)) != 0U);
            const bool oof_intr_h =
                (oof_saved_h.unit == GRAVITY_LEN_MIN_CONTENT ||
                 oof_saved_h.unit == GRAVITY_LEN_MAX_CONTENT ||
                 oof_saved_h.unit == GRAVITY_LEN_FIT_CONTENT ||
                 oof_saved_h.unit == GRAVITY_LEN_STRETCH || oof_has_cs_h);
            if (oof_intr_h) tree->boxes[child].style.height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
            layout_box_node(tree, styles, child, cw, eff_cb.height, true, opts, depth + 1U, &oof_floats, 0.0F, nullptr);
            if (oof_intr_h) tree->boxes[child].style.height = oof_saved_h;
            BoxRecord& after_measure = tree->boxes[child];
            const float intr_h = after_measure.content_box.height + v_chrome;
            const IntrinsicSizes oof_intr_h_sz{intr_h, intr_h};

            const bool oof_h_auto = (after_measure.style.height.unit == GRAVITY_LEN_AUTO ||
                                     after_measure.style.height.unit == GRAVITY_LEN_NONE);
            GravityCssLength oof_eff_h =
                (after_measure.has_intrinsic_ratio_only && oof_h_auto && cw > 0.0F &&
                 after_measure.intrinsic_hint_w > 0.0F && after_measure.intrinsic_hint_h > 0.0F)
                    ? GravityCssLength{GRAVITY_LEN_PX,
                                       is_bb ? ((cw * (after_measure.intrinsic_hint_h / after_measure.intrinsic_hint_w)) + v_chrome)
                                             : (cw * (after_measure.intrinsic_hint_h / after_measure.intrinsic_hint_w)),
                                       0.0F}
                    : after_measure.style.height;
            if (use_pos_area && !v_explicit_stretch &&
                (oof_eff_h.unit == GRAVITY_LEN_AUTO || oof_eff_h.unit == GRAVITY_LEN_NONE)) {
                oof_eff_h = GravityCssLength{GRAVITY_LEN_FIT_CONTENT, 0.0F, 0.0F};
            }
            float mt = 0.0F, mb = 0.0F, ch = 0.0F;
            float ny = solve_oof_axis(
                tree, child, false, "top", "bottom", "height", "margin-top", "margin-bottom",
                eff_cb.y, eff_cb.height, after_measure.style.inset.top, after_measure.style.inset.bottom,
                oof_eff_h, after_measure.style.min_height, after_measure.style.max_height,
                after_measure.style.margin.top, after_measure.style.margin.bottom, is_bb,
                after_measure.padding.top + after_measure.padding.bottom,
                after_measure.border.top + after_measure.border.bottom, intr_h, intr_h,
                after_measure.has_static_pos ? after_measure.static_pos_y : eff_cb.y, &oof_intr_h_sz, mt, mb, ch);
            after_measure.margin.top = mt;
            after_measure.margin.bottom = mb;

            /* CSS Anchor Positioning §3.2: default & explicit self-alignment inside position-area IMCB
               and standalone anchor-center alignment. */
            if (use_pos_area ||
                (has_default_anchor &&
                 (((cand.align_self_flags & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U) ||
                  ((cand.justify_self_flags & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U)))) {
                const float ins_l = resolve_length_px(after_measure.style.inset.left, eff_cb.width, 0.0F);
                const float ins_r = resolve_length_px(after_measure.style.inset.right, eff_cb.width, 0.0F);
                const float ins_t = resolve_length_px(after_measure.style.inset.top, eff_cb.height, 0.0F);
                const float ins_b = resolve_length_px(after_measure.style.inset.bottom, eff_cb.height, 0.0F);
                const float imx0 = eff_cb.x + ins_l;
                const float imx1 = eff_cb.x + eff_cb.width - ins_r;
                const float imy0 = eff_cb.y + ins_t;
                const float imy1 = eff_cb.y + eff_cb.height - ins_b;
                const float box_w_margin = cw + h_chrome + ml + mr;
                const float box_h_margin = ch + v_chrome + mt + mb;
                const bool m_l_auto = (cand.margin.left.unit == GRAVITY_LEN_AUTO);
                const bool m_r_auto = (cand.margin.right.unit == GRAVITY_LEN_AUTO);
                const bool m_t_auto = (cand.margin.top.unit == GRAVITY_LEN_AUTO);
                const bool m_b_auto = (cand.margin.bottom.unit == GRAVITY_LEN_AUTO);

                auto align_in_imcb = [&](float s0, float s1, float span, float m_start,
                                         float anc_mid, uint8_t t0, uint8_t t1,
                                         bool has_explicit_align, GravityCssAlign al, uint8_t fl,
                                         bool ax_rev, bool self_rev) noexcept -> float {
                    if ((fl & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U) {
                        return anc_mid - span * kHalf + m_start;
                    }
                    if (!has_explicit_align || (fl & GRAVITY_ALIGN_FLAG_NORMAL) != 0U) {
                        /* CSS Anchor Positioning §3.2 default track alignment toward anchor center. */
                        if (t0 == 0U && t1 == 3U) {
                            return anc_mid - span * kHalf + m_start;
                        }
                        if (t0 == 0U && t1 < 3U) {
                            return s1 - span + m_start;
                        }
                        if (t0 > 0U && t1 == 3U) {
                            return s0 + m_start;
                        }
                        return s0 + ((s1 - s0) - span) * kHalf + m_start;
                    }
                    if (al == GRAVITY_ALIGN_CENTER) {
                        return s0 + ((s1 - s0) - span) * kHalf + m_start;
                    }
                    const bool rev = ((fl & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U)
                                         ? false
                                         : (((fl & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) ? self_rev : ax_rev);
                    GravityCssAlign phys = al;
                    if (phys == GRAVITY_ALIGN_STRETCH) phys = GRAVITY_ALIGN_FLEX_START;
                    if (rev) {
                        if (phys == GRAVITY_ALIGN_FLEX_START) phys = GRAVITY_ALIGN_FLEX_END;
                        else if (phys == GRAVITY_ALIGN_FLEX_END) phys = GRAVITY_ALIGN_FLEX_START;
                    }
                    return (phys == GRAVITY_ALIGN_FLEX_END) ? (s1 - span + m_start) : (s0 + m_start);
                };

                const GravityCssWritingMode c_wm =
                    (child_ext != nullptr) ? child_ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
                const GravityCssDirection c_dir = after_measure.style.direction;
                auto ax_rev_fn = [](GravityCssWritingMode wm, GravityCssDirection dir,
                                    bool horiz) noexcept -> bool {
                    const bool vert = is_vertical_writing_mode(wm);
                    const bool rtl = (dir == GRAVITY_DIRECTION_RTL);
                    if (horiz) return vert ? is_vertical_rl_order(wm) : rtl;
                    return vert ? ((wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl) : false;
                };
                const bool hx_has = cb_vert_loc ? cand.has_align_self : cand.has_justify_self;
                const GravityCssAlign hx_al = cb_vert_loc ? cand.align_self : cand.justify_self;
                const uint8_t hx_fl = cb_vert_loc ? cand.align_self_flags : cand.justify_self_flags;
                const bool vy_has = cb_vert_loc ? cand.has_justify_self : cand.has_align_self;
                const GravityCssAlign vy_al = cb_vert_loc ? cand.justify_self : cand.align_self;
                const uint8_t vy_fl = cb_vert_loc ? cand.justify_self_flags : cand.align_self_flags;

                if (!m_l_auto && !m_r_auto &&
                    (use_pos_area || (hx_fl & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U)) {
                    nx = align_in_imcb(imx0, imx1, box_w_margin, ml,
                                       default_anchor.x + default_anchor.width * kHalf,
                                       cand.area.x0, cand.area.x1, hx_has, hx_al, hx_fl,
                                       ax_rev_fn(oof_cb_wm, oof_cb_dir, true), ax_rev_fn(c_wm, c_dir, true));
                }
                if (!m_t_auto && !m_b_auto &&
                    (use_pos_area || (vy_fl & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U)) {
                    ny = align_in_imcb(imy0, imy1, box_h_margin, mt,
                                       default_anchor.y + default_anchor.height * kHalf,
                                       cand.area.y0, cand.area.y1, vy_has, vy_al, vy_fl,
                                       ax_rev_fn(oof_cb_wm, oof_cb_dir, false), ax_rev_fn(c_wm, c_dir, false));
                }
            }

            /* CSS Grid §10.1 / CSS Flexbox §4.1: static-pos box alignment when both axis insets are auto */
            if (!use_pos_area && after_measure.has_oof_align_rect &&
                after_measure.style.position == GRAVITY_POSITION_ABSOLUTE &&
                after_measure.parent != GRAVITY_BOX_INVALID) {
            const BoxRecord& pbox = tree->boxes[after_measure.parent];
            const GravityComputedStyleExt* pex = box_ext(tree, after_measure.parent);
            const GravityComputedStyleExt* bex = box_ext(tree, child);
            GravityCssWritingMode cb_wm = GRAVITY_WM_HORIZONTAL_TB;
            GravityCssDirection cb_dir = GRAVITY_DIRECTION_LTR;
            GravityRect safe_cb = cb;
            for (GravityBoxId anc = after_measure.parent; anc != GRAVITY_BOX_INVALID;
                 anc = tree->boxes[anc].parent) {
                const BoxRecord& ab = tree->boxes[anc];
                if (ab.style.position == GRAVITY_POSITION_STATIC &&
                    anc != 0U && tree->boxes[anc].parent != GRAVITY_BOX_INVALID) {
                    continue;
                }
                const float apx = ab.content_box.x - ab.padding.left;
                const float apy = ab.content_box.y - ab.padding.top;
                const float apw = ab.content_box.width + ab.padding.left + ab.padding.right;
                const float aph = ab.content_box.height + ab.padding.top + ab.padding.bottom;
                const GravityComputedStyleExt* aex = box_ext(tree, anc);
                cb_wm = (aex != nullptr) ? aex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
                cb_dir = ab.style.direction;
                if (ab.style.position != GRAVITY_POSITION_STATIC) {
                    safe_cb = GravityRect{apx, apy, apw, aph};
                }
                break;
            }
            auto axis_rev = [](GravityCssWritingMode wm, GravityCssDirection dir,
                               bool horiz_axis) noexcept -> bool {
                const bool rtl = (dir == GRAVITY_DIRECTION_RTL);
                const bool vert = is_vertical_writing_mode(wm);
                if (horiz_axis) return vert ? is_vertical_rl_order(wm) : rtl;
                return vert ? ((wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl) : false;
            };
            const GravityRect& ar = after_measure.oof_align_rect;
            const bool h_auto_insets =
                (after_measure.style.inset.left.unit == GRAVITY_LEN_AUTO ||
                 after_measure.style.inset.left.unit == GRAVITY_LEN_NONE) &&
                (after_measure.style.inset.right.unit == GRAVITY_LEN_AUTO ||
                 after_measure.style.inset.right.unit == GRAVITY_LEN_NONE);
            const bool v_auto_insets =
                (after_measure.style.inset.top.unit == GRAVITY_LEN_AUTO ||
                 after_measure.style.inset.top.unit == GRAVITY_LEN_NONE) &&
                (after_measure.style.inset.bottom.unit == GRAVITY_LEN_AUTO ||
                 after_measure.style.inset.bottom.unit == GRAVITY_LEN_NONE);
            const float box_tot_w =
                cw + after_measure.padding.left + after_measure.padding.right +
                after_measure.border.left + after_measure.border.right + ml + mr;
            const float box_tot_h =
                ch + after_measure.padding.top + after_measure.padding.bottom +
                after_measure.border.top + after_measure.border.bottom + mt + mb;
            auto align_axis = [](float ar_start, float ar_span, float item_span, float start_m,
                                 float cb_min, float cb_max, bool cb_axis_rev, bool align_axis_rev,
                                 GravityCssAlign align, uint8_t flags,
                                 bool lr_axis_supported) noexcept -> float {
                GravityCssAlign eff = align;
                if ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U && !lr_axis_supported) {
                    /* CSS Box Alignment: left/right fall back to start when unsupported on axis */
                    eff = GRAVITY_ALIGN_FLEX_START;
                }
                if (eff == GRAVITY_ALIGN_SPACE_BETWEEN) eff = GRAVITY_ALIGN_FLEX_START;
                else if (eff == GRAVITY_ALIGN_SPACE_AROUND || eff == GRAVITY_ALIGN_SPACE_EVENLY) {
                    eff = GRAVITY_ALIGN_CENTER;
                } else if (eff == GRAVITY_ALIGN_BASELINE) {
                    eff = (flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) ? GRAVITY_ALIGN_FLEX_END
                                                                     : GRAVITY_ALIGN_FLEX_START;
                } else if (eff == GRAVITY_ALIGN_STRETCH) {
                    eff = GRAVITY_ALIGN_FLEX_START;
                }
                const bool use_rev = ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U)
                                         ? (lr_axis_supported ? false : cb_axis_rev)
                                         : align_axis_rev;
                const bool is_safe = ((flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
                if (is_safe && eff == GRAVITY_ALIGN_CENTER) {
                    const float ar_mid = ar_start + ar_span * kHalf;
                    const float room = std::min(std::max(0.0F, ar_mid - cb_min),
                                                std::max(0.0F, cb_max - ar_mid));
                    const float h = std::min(item_span * kHalf, room);
                    const float w0 = ar_mid - h;
                    const float w1 = ar_mid + h;
                    float pos = w0;
                    if (item_span > (w1 - w0) + kFlowEps) {
                        pos = use_rev ? (w1 - item_span) : w0;
                        if (cb_axis_rev) pos = std::min(pos, cb_max - item_span);
                        else pos = std::max(pos, cb_min);
                    }
                    return pos + start_m;
                }
                float free_sp = ar_span - item_span;
                GravityCssAlign phys_eff = eff;
                if (use_rev) {
                    if (phys_eff == GRAVITY_ALIGN_FLEX_START) phys_eff = GRAVITY_ALIGN_FLEX_END;
                    else if (phys_eff == GRAVITY_ALIGN_FLEX_END) phys_eff = GRAVITY_ALIGN_FLEX_START;
                }
                float pos = ar_start;
                if (phys_eff == GRAVITY_ALIGN_CENTER) pos = ar_start + free_sp * kHalf;
                else if (phys_eff == GRAVITY_ALIGN_FLEX_END) pos = ar_start + free_sp;
                if (is_safe) {
                    /* CSS Box Alignment §4.4: 'safe' prevents overflowing the overflow-safe (start)
                     * edge without shifting start-aligned items past cb_start when overflowing end. */
                    if (use_rev) {
                        if (pos + item_span > cb_max) pos = cb_max - item_span;
                    } else {
                        if (pos < cb_min) pos = cb_min;
                    }
                }
                return pos + start_m;
            };
            const GravityCssWritingMode p_wm = (pex != nullptr) ? pex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            const GravityCssWritingMode c_wm = (bex != nullptr) ? bex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            const bool p_vert = is_vertical_writing_mode(p_wm);
            const GravityCssDirection p_dir = pbox.style.direction;
            const GravityCssDirection c_dir = after_measure.style.direction;
            const bool cb_h_rev = axis_rev(cb_wm, cb_dir, true);
            const bool cb_v_rev = axis_rev(cb_wm, cb_dir, false);
            if (pbox.kind == GRAVITY_BOX_GRID) {
                const GravityCssAlign j_a =
                    (bex != nullptr && bex->has_justify_self)
                        ? bex->justify_self
                        : (pex != nullptr ? pex->justify_items : GRAVITY_ALIGN_STRETCH);
                const uint8_t j_f =
                    (bex != nullptr && bex->has_justify_self)
                        ? bex->justify_self_flags
                        : (pex != nullptr ? pex->justify_items_flags
                                          : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL));
                const GravityCssAlign a_a =
                    after_measure.style.has_align_self ? after_measure.style.align_self
                                                       : pbox.style.align_items;
                const uint8_t a_f =
                    after_measure.style.has_align_self
                        ? (bex != nullptr ? bex->align_self_flags : 0U)
                        : (pex != nullptr ? pex->align_items_flags
                                          : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL));
                const GravityCssAlign hx_a = p_vert ? a_a : j_a;
                const uint8_t hx_f = p_vert ? a_f : j_f;
                const GravityCssAlign vy_a = p_vert ? j_a : a_a;
                const uint8_t vy_f = p_vert ? j_f : a_f;
                if (h_auto_insets) {
                    const bool ax_rev =
                        (hx_f & GRAVITY_ALIGN_FLAG_SELF_DIR) ? axis_rev(c_wm, c_dir, true)
                                                             : axis_rev(p_wm, p_dir, true);
                    nx = align_axis(ar.x, ar.width, box_tot_w, ml, safe_cb.x,
                                    safe_cb.x + safe_cb.width, cb_h_rev, ax_rev, hx_a, hx_f, true);
                }
                if (v_auto_insets) {
                    const bool ax_rev =
                        (vy_f & GRAVITY_ALIGN_FLAG_SELF_DIR) ? axis_rev(c_wm, c_dir, false)
                                                             : axis_rev(p_wm, p_dir, false);
                    ny = align_axis(ar.y, ar.height, box_tot_h, mt, safe_cb.y,
                                    safe_cb.y + safe_cb.height, cb_v_rev, ax_rev, vy_a, vy_f, p_vert);
                }
            } else if (pbox.kind == GRAVITY_BOX_FLEX) {
                const bool raw_is_row = (pbox.style.flex_direction == GRAVITY_FLEX_ROW ||
                                         pbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
                const bool raw_is_rev = (pbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE ||
                                         pbox.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE);
                const bool is_row_flex = (p_vert != raw_is_row);
                const bool base_main_rev = axis_rev(p_wm, p_dir, is_row_flex);
                const bool base_cross_rev = axis_rev(p_wm, p_dir, !is_row_flex);
                const bool phys_main_rev = (base_main_rev != raw_is_rev);
                const bool phys_cross_rev = (base_cross_rev != is_flex_wrap_reverse(pbox.style.flex_wrap));
                const uint8_t j_f = (pex != nullptr) ? pex->justify_content_flags : 0U;
                const GravityCssAlign cross_a =
                    after_measure.style.has_align_self ? after_measure.style.align_self
                                                       : pbox.style.align_items;
                const uint8_t a_f =
                    after_measure.style.has_align_self
                        ? (bex != nullptr ? bex->align_self_flags : 0U)
                        : (pex != nullptr ? pex->align_items_flags : 0U);
                const bool cb_vert_flex = is_vertical_writing_mode(cb_wm);
                const bool p_vert_flex = is_vertical_writing_mode(p_wm);
                const bool ortho_outer_cb = (cb_vert_flex != p_vert_flex) &&
                                            (std::fabs(ar.x - cb.x) > kFlowEps ||
                                             std::fabs(ar.width - cb.width) > kFlowEps);
                if (h_auto_insets) {
                    const bool h_is_main = is_row_flex;
                    const GravityCssAlign ha = h_is_main ? pbox.style.justify_content : cross_a;
                    uint8_t hf = h_is_main ? j_f : a_f;
                    if (ortho_outer_cb && !h_is_main) {
                        hf = static_cast<uint8_t>(hf & ~GRAVITY_ALIGN_FLAG_SAFE);
                    }
                    const bool ax_rev =
                        (hf & GRAVITY_ALIGN_FLAG_SELF_DIR)
                            ? axis_rev(c_wm, c_dir, true)
                            : (((hf & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U ||
                                ha == GRAVITY_ALIGN_BASELINE)
                                   ? (h_is_main ? base_main_rev : base_cross_rev)
                                   : (h_is_main ? phys_main_rev : phys_cross_rev));
                    nx = align_axis(ar.x, ar.width, box_tot_w, ml, cb.x, cb.x + cb.width, cb_h_rev, ax_rev,
                                    ha, hf, true);
                    if (ortho_outer_cb && h_is_main && ax_rev != cb_h_rev && !cb_h_rev &&
                        nx < cb.x + ml) {
                        nx = cb.x + ml;
                    }
                }
                if (v_auto_insets) {
                    const bool v_is_main = !is_row_flex;
                    const GravityCssAlign va = v_is_main ? pbox.style.justify_content : cross_a;
                    uint8_t vf = v_is_main ? j_f : a_f;
                    if (ortho_outer_cb && !v_is_main) {
                        vf = static_cast<uint8_t>(vf & ~GRAVITY_ALIGN_FLAG_SAFE);
                    }
                    const bool ax_rev =
                        (vf & GRAVITY_ALIGN_FLAG_SELF_DIR)
                            ? axis_rev(c_wm, c_dir, false)
                            : (((vf & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U ||
                                va == GRAVITY_ALIGN_BASELINE)
                                   ? (v_is_main ? base_main_rev : base_cross_rev)
                                   : (v_is_main ? phys_main_rev : phys_cross_rev));
                    const bool v_lr_sup = (p_vert && (v_is_main == raw_is_row));
                    ny = align_axis(ar.y, ar.height, box_tot_h, mt, cb.y, cb.y + cb.height, cb_v_rev, ax_rev,
                                    va, vf, v_lr_sup);
                }
            }
        }

            if (commit_layout && std::fabs(ch - after_measure.content_box.height) > 0.1F) {
                after_measure.style.height = GravityCssLength{GRAVITY_LEN_PX, is_bb ? (ch + v_chrome) : ch, 0.0F};
                after_measure.content_box.x = nx + after_measure.padding.left + after_measure.border.left;
                after_measure.content_box.y = ny + after_measure.padding.top + after_measure.border.top;
                FloatTracker oof_floats_relayout;
                layout_box_node(tree, styles, child, cw, ch, true, opts, depth + 1U, &oof_floats_relayout, 0.0F, nullptr);
                tree->boxes[child].content_box.height = ch;
                update_border_box_from_content(tree->boxes[child]);
            }
            const float border_w = cw + h_chrome;
            const float border_h = ch + v_chrome;
            const float m_left = nx - ml;
            const float m_right = nx + border_w + mr;
            const float m_top = ny - mt;
            const float m_bottom = ny + border_h + mb;
            constexpr float kFitEps = 0.05F;
            res.nx = nx;
            res.ny = ny;
            res.cw = cw;
            res.ch = ch;
            res.ml = ml;
            res.mr = mr;
            res.mt = mt;
            res.mb = mb;
            res.fits_cb = (m_left >= cb.x - kFitEps) &&
                          (m_right <= cb.x + cb.width + kFitEps) &&
                          (m_top >= cb.y - kFitEps) &&
                          (m_bottom <= cb.y + cb.height + kFitEps);
            if (commit_layout) {
                BoxRecord& final_b = tree->boxes[child];
                final_b.style.inset = saved_inset;
                final_b.style.margin = saved_margin;
                final_b.style.width = saved_w;
                final_b.style.height = saved_h;
                final_b.style.min_width = saved_min_w;
                final_b.style.max_width = saved_max_w;
                final_b.style.min_height = saved_min_h;
                final_b.style.max_height = saved_max_h;
                final_b.style.has_align_self = saved_has_align_self;
                final_b.style.align_self = saved_align_self;
                shift_box_subtree(tree, child, nx - final_b.border_box.x, ny - final_b.border_box.y);
            }
            return res;
        };

        const GravityCssPositionTryCandidate base_cand = make_base_candidate();
        constexpr size_t kMaxPosTryCandidates = 32U;
        GravityCssPositionTryCandidate fallbacks[kMaxPosTryCandidates]{};
        GravityCssPositionTryOrder try_order = GRAVITY_POS_TRY_ORDER_NORMAL;
        const size_t fb_count =
            (styles != nullptr && b_init.dom_node != GRAVITY_NODE_INVALID)
                ? gravity_css_build_position_try_candidates(styles, b_init.dom_node, oof_cb_wm, oof_cb_dir,
                                                            fallbacks, kMaxPosTryCandidates, &try_order)
                : 0U;

        const OofEvalResult base_res = evaluate_candidate(base_cand, fb_count == 0U);
        if (fb_count > 0U) {
            if (try_order == GRAVITY_POS_TRY_ORDER_NORMAL) {
                size_t chosen_idx = fb_count; /* fb_count => base */
                if (!base_res.fits_cb) {
                    for (size_t fi = 0U; fi < fb_count; ++fi) {
                        const OofEvalResult r = evaluate_candidate(fallbacks[fi], false);
                        if (r.fits_cb) {
                            chosen_idx = fi;
                            break;
                        }
                    }
                }
                if (chosen_idx < fb_count) {
                    (void)evaluate_candidate(fallbacks[chosen_idx], true);
                } else {
                    (void)evaluate_candidate(base_cand, true);
                }
            } else {
                const bool cb_vert_ord = is_vertical_writing_mode(oof_cb_wm);
                auto order_metric = [&](const OofEvalResult& r) noexcept -> float {
                    if (try_order == GRAVITY_POS_TRY_ORDER_MOST_WIDTH) return r.imcb_w;
                    if (try_order == GRAVITY_POS_TRY_ORDER_MOST_HEIGHT) return r.imcb_h;
                    if (try_order == GRAVITY_POS_TRY_ORDER_MOST_BLOCK_SIZE) {
                        return cb_vert_ord ? r.imcb_w : r.imcb_h;
                    }
                    return cb_vert_ord ? r.imcb_h : r.imcb_w;
                };
                size_t best_idx = fb_count;
                float best_metric = base_res.fits_cb ? order_metric(base_res) : -1.0F;
                bool any_fit = base_res.fits_cb;
                for (size_t fi = 0U; fi < fb_count; ++fi) {
                    const OofEvalResult r = evaluate_candidate(fallbacks[fi], false);
                    if (r.fits_cb) {
                        const float m = order_metric(r);
                        if (!any_fit || m > best_metric) {
                            any_fit = true;
                            best_metric = m;
                            best_idx = fi;
                        }
                    }
                }
                if (best_idx < fb_count) {
                    (void)evaluate_candidate(fallbacks[best_idx], true);
                } else {
                    (void)evaluate_candidate(base_cand, true);
                }
            }
        }
        if (child_ext != nullptr && child_ext->anchor_name[0] != '\0') {
            anchor_boxes[child_ext->anchor_name] = tree->boxes[child].border_box;
        }
        /* Refresh in-flow anchors inside this newly positioned OOF container so subsequent
           OOF descendants see their real final border_box rather than pre-layout zeroes. */
        std::vector<GravityBoxId> anc_stk;
        for (GravityBoxId ch = tree->boxes[child].first_child; ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            anc_stk.push_back(ch);
        }
        while (!anc_stk.empty()) {
            const GravityBoxId cur_id = anc_stk.back();
            anc_stk.pop_back();
            const BoxRecord& cur_b = tree->boxes[cur_id];
            if (is_out_of_flow(cur_b) || cur_b.style.display == GRAVITY_DISPLAY_NONE) continue;
            const GravityComputedStyleExt* cur_ex = box_ext(tree, cur_id);
            if (cur_ex != nullptr && cur_ex->anchor_name[0] != '\0') {
                anchor_boxes[cur_ex->anchor_name] = cur_b.border_box;
            }
            for (GravityBoxId gch = cur_b.first_child; gch != GRAVITY_BOX_INVALID;
                 gch = tree->boxes[gch].next_sibling) {
                anc_stk.push_back(gch);
            }
        }
    }
}

void apply_sticky_offsets(GravityLayoutTree* tree,
                          GravityBoxId container,
                          float content_x,
                          float content_y,
                          float content_width,
                          float content_height,
                          float out_used_height,
                          const GravityLayoutOptions& opts) noexcept;

void layout_block_children(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_x,
                           float content_y,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           FloatTracker* bfc_floats,
                           float& out_used_height,
                           CollapsedBlockOutcome* out_outcome,
                           float* out_used_width) {
    FloatTracker local_floats;
    FloatTracker* active_floats = bfc_floats != nullptr ? bfc_floats : &local_floats;
    const GravityCssDirection cont_dir = tree->boxes[container].style.direction;
    const GravityNodeId cont_dom_node = tree->boxes[container].dom_node;
    const bool cont_bfc = establishes_bfc(tree, tree->boxes[container]);
    const float cont_pad_top = tree->boxes[container].padding.top;
    const float cont_brd_top = tree->boxes[container].border.top;
    const float cont_pad_bottom = tree->boxes[container].padding.bottom;
    const float cont_brd_bottom = tree->boxes[container].border.bottom;
    const GravityComputedStyleExt* cont_ext = box_ext(tree, container);
    const GravityCssWritingMode cont_wm =
        (cont_ext != nullptr) ? cont_ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    if (is_vertical_writing_mode(cont_wm)) {
        const bool vert_rl = is_vertical_rl_order(cont_wm);
        const float eff_il_h = (has_definite_height && content_height >= 0.0F)
                                   ? content_height
                                   : (opts.viewport_height_px > 0.0F
                                          ? opts.viewport_height_px
                                          : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT));
        float cur_bx = vert_rl ? (content_x + content_width) : content_x;
        float used_block_w = 0.0F;
        float max_il_h = 0.0F;
        float pending_mb = 0.0F;
        bool has_prev = false;
        std::vector<GravityBoxId> pending_il;
        auto flush_vert_inline = [&]() {
            if (pending_il.empty()) return;
            const float step = pending_mb;
            pending_mb = 0.0F;
            has_prev = false;
            cur_bx += vert_rl ? -step : step;
            used_block_w += step;
            float run_y = content_y;
            float run_w = 0.0F;
            const float run_avail_w =
                vert_rl ? std::max(0.0F, cur_bx - content_x)
                        : std::max(0.0F, (content_x + content_width) - cur_bx);
            const float run_x = vert_rl ? (cur_bx - run_avail_w) : cur_bx;
            layout_inline_run_boxes(tree, styles, pending_il, *active_floats, run_x, run_y,
                                    run_avail_w, tree->boxes[container].style.text_align,
                                    tree->boxes[container].style.direction, opts, depth, container,
                                    eff_il_h, has_definite_height, &run_w);
            cur_bx += vert_rl ? -run_w : run_w;
            used_block_w += run_w;
            max_il_h = std::max(max_il_h, std::max(0.0F, run_y - content_y));
            pending_il.clear();
        };
        for (GravityBoxId ch = tree->boxes[container].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb)) {
                const GravityComputedStyleExt* oex = box_ext(tree, ch);
                const bool hyp_inline = (oex != nullptr && oex->was_inline_display);
                if (!pending_il.empty() || hyp_inline) {
                    pending_il.push_back(ch);
                    if (!tree->boxes[ch].oof_queued) {
                        tree->boxes[ch].oof_queued = true;
                        tree->deferred_oof_boxes.push_back(ch);
                    }
                    continue;
                }
                flush_vert_inline();
                const bool cont_rtl = (cont_dir == GRAVITY_DIRECTION_RTL);
                tree->boxes[ch].static_pos_x = cur_bx;
                tree->boxes[ch].static_pos_y = cont_rtl ? (content_y + eff_il_h) : content_y;
                tree->boxes[ch].static_pos_from_right = vert_rl;
                tree->boxes[ch].static_pos_from_bottom = cont_rtl;
                tree->boxes[ch].has_static_pos = true;
                if (!tree->boxes[ch].oof_queued) {
                    tree->boxes[ch].oof_queued = true;
                    tree->deferred_oof_boxes.push_back(ch);
                }
                continue;
            }
            const bool is_blk = !is_inline_display(cb.style.display) && cb.kind != GRAVITY_BOX_TEXT;
            if (!is_blk && cb.style.float_mode == GRAVITY_FLOAT_NONE) {
                pending_il.push_back(ch);
                continue;
            }
            flush_vert_inline();
            const BoxRecord& cb_post = tree->boxes[ch];
            const bool child_def_w =
                (cb_post.style.width.unit != GRAVITY_LEN_AUTO && cb_post.style.width.unit != GRAVITY_LEN_NONE);
            const float vert_child_pct_h = has_definite_height ? content_height : -1.0F;
            layout_box_node(tree, styles, ch, content_width, vert_child_pct_h, child_def_w, opts,
                            depth + 1U, active_floats, 0.0F, nullptr);
            const BoxRecord& updated = tree->boxes[ch];
            if (updated.style.float_mode != GRAVITY_FLOAT_NONE) {
                const float fw = updated.border_box.width + updated.margin.left + updated.margin.right;
                const float fh = updated.border_box.height + updated.margin.top + updated.margin.bottom;
                const bool float_bottom =
                    (cont_wm == GRAVITY_WM_SIDEWAYS_LR)
                        ? (updated.style.float_mode == GRAVITY_FLOAT_LEFT)
                        : (updated.style.float_mode == GRAVITY_FLOAT_RIGHT);
                float col_anchor = has_prev ? (vert_rl ? (cur_bx - pending_mb) : (cur_bx + pending_mb)) : cur_bx;
                auto find_vband = [&](float cx_anchor, float& out_lo, float& out_hi) {
                    out_lo = content_y;
                    out_hi = content_y + eff_il_h;
                    if (active_floats == nullptr) return;
                    const float x0 = vert_rl ? (cx_anchor - fw) : cx_anchor;
                    const float x1 = x0 + fw;
                    for (const FloatRect& af : active_floats->floats) {
                        if (af.box_id == GRAVITY_BOX_INVALID ||
                            tree->boxes[af.box_id].parent != container) {
                            continue;
                        }
                        if (af.x + af.width <= x0 + kFlowEps || af.x >= x1 - kFlowEps) continue;
                        const bool af_bot =
                            (cont_wm == GRAVITY_WM_SIDEWAYS_LR)
                                ? (af.side == GRAVITY_FLOAT_LEFT)
                                : (af.side == GRAVITY_FLOAT_RIGHT);
                        if (af_bot) out_hi = std::min(out_hi, af.y);
                        else out_lo = std::max(out_lo, af.y + af.height);
                    }
                };
                float lo_y = content_y;
                float hi_y = content_y + eff_il_h;
                find_vband(col_anchor, lo_y, hi_y);
                while (active_floats != nullptr && fh > (hi_y - lo_y) + kFlowEps &&
                       (hi_y - lo_y) < eff_il_h - kFlowEps) {
                    float next_x = vert_rl ? -std::numeric_limits<float>::infinity()
                                           : std::numeric_limits<float>::infinity();
                    const float x0 = vert_rl ? (col_anchor - fw) : col_anchor;
                    const float x1 = x0 + fw;
                    for (const FloatRect& af : active_floats->floats) {
                        if (af.box_id == GRAVITY_BOX_INVALID ||
                            tree->boxes[af.box_id].parent != container) {
                            continue;
                        }
                        if (af.x + af.width <= x0 + kFlowEps || af.x >= x1 - kFlowEps) continue;
                        if (vert_rl) next_x = std::max(next_x, af.x);
                        else next_x = std::min(next_x, af.x + af.width);
                    }
                    if (!std::isfinite(next_x) ||
                        (vert_rl ? (next_x >= col_anchor - kFlowEps) : (next_x <= col_anchor + kFlowEps))) {
                        break;
                    }
                    col_anchor = next_x;
                    find_vband(col_anchor, lo_y, hi_y);
                }
                const float fy = float_bottom ? (hi_y - fh) : lo_y;
                const float fx = vert_rl ? (col_anchor - fw) : col_anchor;
                shift_box_subtree(tree, ch, (fx + updated.margin.left) - updated.border_box.x,
                                  (fy + updated.margin.top) - updated.border_box.y);
                if (active_floats != nullptr) {
                    active_floats->floats.push_back(
                        FloatRect{fx, fy, fw, fh, updated.style.float_mode, ch, cur_bx});
                }
                if (cont_bfc) {
                    const float float_il_h =
                        float_bottom ? fh : std::max(0.0F, (fy + fh) - content_y);
                    max_il_h = std::max(max_il_h, float_il_h);
                }
                const float float_blk_w = vert_rl ? ((content_x + content_width) - fx) : ((fx + fw) - content_x);
                used_block_w = std::max(used_block_w, float_blk_w);
                continue;
            }
            const float m_start = vert_rl ? updated.margin.right : updated.margin.left;
            const float m_end = vert_rl ? updated.margin.left : updated.margin.right;
            const float step_x = has_prev ? collapse_margin_pair(pending_mb, m_start) : m_start;
            const float bw = updated.border_box.width;
            const float target_bx = vert_rl ? (cur_bx - step_x - bw) : (cur_bx + step_x);
            const bool cont_rtl_blk = (cont_dir == GRAVITY_DIRECTION_RTL);
            const bool inline_rev = (cont_wm == GRAVITY_WM_SIDEWAYS_LR) ? !cont_rtl_blk : cont_rtl_blk;
            float target_by = content_y + updated.margin.top;
            const bool mt_auto = (updated.style.margin.top.unit == GRAVITY_LEN_AUTO);
            const bool mb_auto = (updated.style.margin.bottom.unit == GRAVITY_LEN_AUTO);
            if (mt_auto && mb_auto) {
                target_by = content_y + std::max(0.0F, eff_il_h - updated.border_box.height) * kHalf;
            } else if (mt_auto) {
                target_by = content_y + eff_il_h - updated.border_box.height - updated.margin.bottom;
            } else if (has_definite_height && !mb_auto && inline_rev &&
                       updated.style.height.unit != GRAVITY_LEN_AUTO &&
                       updated.style.height.unit != GRAVITY_LEN_NONE) {
                target_by = content_y + eff_il_h - updated.border_box.height - updated.margin.bottom;
            }
            shift_box_subtree(tree, ch, target_bx - updated.border_box.x, target_by - updated.border_box.y);
            cur_bx = vert_rl ? target_bx : (target_bx + bw);
            used_block_w += step_x + bw;
            pending_mb = m_end;
            has_prev = true;
            max_il_h = std::max(max_il_h, updated.border_box.height + updated.margin.top +
                                              updated.margin.bottom);
        }
        flush_vert_inline();
        used_block_w += pending_mb;
        out_used_height = max_il_h;
        if (out_used_width != nullptr) *out_used_width = used_block_w;
        tree->boxes[container].scroll_width = std::max(content_width, used_block_w);
        tree->boxes[container].scroll_height = max_il_h;
        apply_transformed_scrollable_overflow(tree, container, content_width,
                                              has_definite_height ? content_height : max_il_h, false);
        return;
    }

    const bool allow_top_parent_collapse =
        !cont_bfc && cont_pad_top == 0.0F && cont_brd_top == 0.0F;
    const bool allow_bottom_parent_collapse =
        !cont_bfc && cont_pad_bottom == 0.0F && cont_brd_bottom == 0.0F &&
        !has_definite_height;

    float cur_y = content_y;
    float pending_margin_bottom = 0.0F;
    bool has_previous_block = false;
    bool saw_inline = false;
    float first_child_top_margin = 0.0F;
    bool collapsed_with_first = false;
    float max_child_right = content_x + content_width;

    std::vector<GravityBoxId> pending_inline;

    auto flush_inline = [&]() {
        if (pending_inline.empty()) return;
        saw_inline = true;
        cur_y += pending_margin_bottom;
        pending_margin_bottom = 0.0F;
        has_previous_block = false;
        layout_inline_run_boxes(tree, styles, pending_inline, *active_floats, content_x, cur_y,
                                content_width, tree->boxes[container].style.text_align,
                                tree->boxes[container].style.direction, opts, depth, container,
                                content_height, has_definite_height, nullptr);
        for (const GravityBoxId ib : pending_inline) {
            const BoxRecord& r = tree->boxes[ib];
            max_child_right = std::max(max_child_right, r.border_box.x + r.border_box.width);
        }
        pending_inline.clear();
    };

    for (GravityBoxId ch = tree->boxes[container].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (is_out_of_flow(cb)) {
            const GravityComputedStyleExt* oex = box_ext(tree, ch);
            const bool hyp_inline = (oex != nullptr && oex->was_inline_display);
            if (!pending_inline.empty() || hyp_inline) {
                pending_inline.push_back(ch);
                if (!tree->boxes[ch].oof_queued) {
                    tree->boxes[ch].oof_queued = true;
                    tree->deferred_oof_boxes.push_back(ch);
                }
                continue;
            }
            flush_inline();
            const bool cont_rtl = (cont_dir == GRAVITY_DIRECTION_RTL);
            tree->boxes[ch].static_pos_x = cont_rtl ? (content_x + content_width) : content_x;
            tree->boxes[ch].static_pos_y = cur_y + pending_margin_bottom;
            tree->boxes[ch].static_pos_from_right = cont_rtl;
            tree->boxes[ch].has_static_pos = true;
            if (!tree->boxes[ch].oof_queued) {
                tree->boxes[ch].oof_queued = true;
                tree->deferred_oof_boxes.push_back(ch);
            }
            continue;
        }
        if (cb.style.float_mode != GRAVITY_FLOAT_NONE) {
            /* CSS 2.1 §9.5.1: if an inline run precedes a non-cleared float and both fit on the same line,
               place the float first at cur_y so the inline line shortens around the float instead of overlapping. */
            bool defer_inline_flush = false;
            if (!pending_inline.empty() && cb.style.clear_mode == GRAVITY_CLEAR_NONE) {
                auto is_collapsible_ws_box = [&](GravityBoxId bid) noexcept -> bool {
                    const BoxRecord& br = tree->boxes[bid];
                    if (br.kind != GRAVITY_BOX_TEXT) return false;
                    if (br.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
                        br.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP) {
                        return false;
                    }
                    for (const char c : br.text) {
                        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') return false;
                    }
                    return true;
                };
                size_t ib_lo = 0U;
                size_t ib_hi = pending_inline.size();
                while (ib_lo < ib_hi && is_collapsible_ws_box(pending_inline[ib_lo])) ++ib_lo;
                while (ib_hi > ib_lo && is_collapsible_ws_box(pending_inline[ib_hi - 1U])) --ib_hi;
                float inline_max_w = 0.0F;
                bool has_br = false;
                for (size_t idx = ib_lo; idx < ib_hi; ++idx) {
                    const GravityBoxId ib = pending_inline[idx];
                    const BoxRecord& ibr = tree->boxes[ib];
                    if (ibr.dom_node != GRAVITY_NODE_INVALID &&
                        gravity_dom_node_local_name(tree->document, ibr.dom_node) == GRAVITY_ATOM_BR) {
                        has_br = true;
                        break;
                    }
                    if (!is_out_of_flow(ibr)) {
                        const IntrinsicSizes isz = compute_intrinsic_sizes(tree, ib, opts);
                        const GravityEdgeSizes im = resolve_box_edges_px(tree, ib, true, content_width);
                        inline_max_w += isz.max_content_width + im.left + im.right;
                    }
                }
                const IntrinsicSizes fsz = compute_intrinsic_sizes(tree, ch, opts);
                const GravityEdgeSizes fm = resolve_box_edges_px(tree, ch, true, content_width);
                const float est_fw = fsz.max_content_width + fm.left + fm.right;
                float band_x = content_x;
                float band_w = content_width;
                const float probe_h = std::max(kFlowEps, cb.style.font_size_px);
                active_floats->available_band(cur_y + pending_margin_bottom, probe_h,
                                              content_x, content_width, band_x, band_w);
                if (!has_br && inline_max_w + est_fw <= band_w + kFlowEps) {
                    defer_inline_flush = true;
                }
            }
            if (!defer_inline_flush) {
                flush_inline();
            }
            FloatTracker float_inner;
            const bool float_def_w = (tree->boxes[ch].style.width.unit != GRAVITY_LEN_AUTO);
            layout_box_node(tree, styles, ch, content_width, content_height,
                            float_def_w, opts, depth + 1U,
                            &float_inner, 0.0F, nullptr);
            BoxRecord& fb = tree->boxes[ch];
            const float fw = fb.border_box.width + fb.margin.left + fb.margin.right;
            const float fh = fb.border_box.height + fb.margin.top + fb.margin.bottom;
            const float pre_clear_fy = cur_y + pending_margin_bottom;
            float fy = std::max(
                pre_clear_fy,
                active_floats->lowest_y_for_clear(fb.style.clear_mode, pre_clear_fy));
            for (const FloatRect& af : active_floats->floats) {
                fy = std::max(fy, af.y);
            }
            float avail_x = content_x;
            float avail_w = content_width;
            active_floats->available_band(fy, fh, content_x, content_width, avail_x, avail_w);
            /* CSS 2.2 §9.5.1 Rule 7: push below overlapping floats whenever the float cannot fit,
             * including when content_width == 0 (where avail_w == content_width == 0). */
            auto has_band_float = [&](float y_pos) noexcept -> bool {
                for (const FloatRect& af : active_floats->floats) {
                    if (af.y < y_pos + fh - kFlowEps && (af.y + af.height) > y_pos + kFlowEps) {
                        return true;
                    }
                }
                return false;
            };
            while (fw > avail_w && (avail_w < content_width || has_band_float(fy))) {
                float next_y = std::numeric_limits<float>::infinity();
                for (const FloatRect& af : active_floats->floats) {
                    const float abot = af.y + af.height;
                    if (abot > fy + kFlowEps && af.y < fy + fh - kFlowEps) {
                        next_y = std::min(next_y, abot);
                    }
                }
                fy = std::isfinite(next_y) ? std::max(fy + kFlowEps, next_y) : (fy + fh);
                active_floats->available_band(fy, fh, content_x, content_width, avail_x, avail_w);
            }
            const float fx = (fb.style.float_mode == GRAVITY_FLOAT_LEFT)
                                 ? avail_x
                                 : (avail_x + avail_w - fw);
            shift_box_subtree(tree, ch, (fx + fb.margin.left) - fb.border_box.x,
                              (fy + fb.margin.top) - fb.border_box.y);
            active_floats->floats.push_back(
                FloatRect{fx, fy, fw, fh, fb.style.float_mode, ch, pre_clear_fy});
            continue;
        }

        const bool is_block =
            !is_inline_display(cb.style.display) && cb.kind != GRAVITY_BOX_TEXT;
        if (!is_block) {
            pending_inline.push_back(ch);
            continue;
        }

        flush_inline();

        const GravityCssClear ch_clear_mode = tree->boxes[ch].style.clear_mode;
        if (ch_clear_mode != GRAVITY_CLEAR_NONE) {
            const float clr_y = active_floats->lowest_y_for_clear(ch_clear_mode, cur_y);
            if (clr_y > cur_y) {
                cur_y = clr_y;
                pending_margin_bottom = 0.0F;
            }
        }

        const size_t float_start = active_floats->floats.size();
        const bool is_first_flow = !has_previous_block && !saw_inline;
        tree->boxes[ch].content_box.x = content_x;
        tree->boxes[ch].content_box.y = cur_y;
        CollapsedBlockOutcome child_out{};
        layout_box_node(tree, styles, ch, content_width, content_height, true, opts, depth + 1U,
                        active_floats, 0.0F, &child_out);

        auto reconcile_child_floats = [&](float shift_dx, float shift_dy) noexcept {
            for (size_t fi = float_start; fi < active_floats->floats.size(); ++fi) {
                FloatRect& fr = active_floats->floats[fi];
                const GravityCssClear clr =
                    (fr.box_id != GRAVITY_BOX_INVALID && fr.box_id < tree->boxes.size())
                        ? tree->boxes[fr.box_id].style.clear_mode
                        : GRAVITY_CLEAR_NONE;
                float target_fy = fr.y + shift_dy;
                if (clr != GRAVITY_CLEAR_NONE) {
                    const float ext_clear =
                        active_floats->lowest_y_for_clear_range(0U, float_start, clr, 0.0F);
                    const float prev_int =
                        active_floats->lowest_y_for_clear_range(float_start, fi, clr, 0.0F);
                    target_fy = std::max({ext_clear, prev_int, fr.pre_clear_y + shift_dy});
                }
                const float corr_dy = (target_fy - fr.y) - shift_dy;
                if (fr.box_id != GRAVITY_BOX_INVALID && std::fabs(corr_dy) > kFlowEps) {
                    shift_box_subtree(tree, fr.box_id, 0.0F, corr_dy);
                }
                fr.x += shift_dx;
                fr.y = target_fy;
                fr.pre_clear_y += shift_dy;
            }
        };

        BoxRecord& updated = tree->boxes[ch];
        const float mt = child_out.collapsed_top_with_first_child
                             ? collapse_margin_pair(updated.margin.top, child_out.top_collapsed_margin)
                             : updated.margin.top;
        const float mb = child_out.collapsed_bottom_with_last_child
                             ? collapse_margin_pair(updated.margin.bottom, child_out.bottom_collapsed_margin)
                             : updated.margin.bottom;

        if (child_out.is_self_collapsing) {
            const float m_self = collapse_margin_pair(mt, mb);
            const float hyp_y =
                cur_y + (has_previous_block ? collapse_margin_pair(pending_margin_bottom, m_self) : m_self);
            const float final_border_x = content_x + updated.margin.left;
            float rel_dx = 0.0F;
            float rel_dy = 0.0F;
            if (updated.style.position == GRAVITY_POSITION_RELATIVE) {
                compute_relative_inset_offset(
                    tree, ch, content_width, has_definite_height ? content_height : 0.0F,
                    cont_dir == GRAVITY_DIRECTION_RTL, rel_dx, rel_dy);
            }
            const float s_dx = (final_border_x + rel_dx) - updated.border_box.x;
            const float s_dy = (hyp_y + rel_dy) - updated.border_box.y;
            shift_box_subtree(tree, ch, s_dx, s_dy);
            reconcile_child_floats(s_dx, s_dy);
            if (is_first_flow && allow_top_parent_collapse) {
                first_child_top_margin =
                    collapsed_with_first ? collapse_margin_pair(first_child_top_margin, m_self) : m_self;
                collapsed_with_first = true;
            } else if (has_previous_block) {
                pending_margin_bottom = collapse_margin_pair(pending_margin_bottom, m_self);
            } else {
                pending_margin_bottom = m_self;
                has_previous_block = true;
            }
            continue;
        }

        float step_y = mt;
        if (is_first_flow && allow_top_parent_collapse) {
            first_child_top_margin =
                collapsed_with_first ? collapse_margin_pair(first_child_top_margin, mt) : mt;
            collapsed_with_first = true;
            step_y = 0.0F; /* Parent will absorb combined margin! */
        } else if (has_previous_block) {
            step_y = collapse_margin_pair(pending_margin_bottom, mt);
        }

        float final_border_y = cur_y + step_y;
        float block_avail_x = content_x;
        float block_avail_w = content_width;
        if (establishes_bfc(tree, updated) && active_floats != nullptr &&
            !active_floats->floats.empty()) {
            const float box_h = std::max(1.0F, updated.border_box.height);
            const float outer_w =
                updated.border_box.width + updated.margin.left + updated.margin.right;
            active_floats->available_band(final_border_y, box_h, content_x, content_width,
                                          block_avail_x, block_avail_w);
            while (updated.style.width.unit != GRAVITY_LEN_AUTO && block_avail_w < content_width &&
                   outer_w > block_avail_w + kFlowEps) {
                float next_y = std::numeric_limits<float>::infinity();
                for (const FloatRect& f : active_floats->floats) {
                    const float fb = f.y + f.height;
                    if (f.y < final_border_y + box_h && fb > final_border_y + kFlowEps) {
                        next_y = std::min(next_y, fb);
                    }
                }
                if (!std::isfinite(next_y) || next_y <= final_border_y + kFlowEps) break;
                final_border_y = next_y;
                active_floats->available_band(final_border_y, box_h, content_x, content_width,
                                              block_avail_x, block_avail_w);
            }
        }
        float final_border_x = block_avail_x + updated.margin.left;
        if (cont_dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
            gravity_dom_node_local_name(tree->document, cont_dom_node) == GRAVITY_ATOM_CENTER &&
            updated.style.margin.left.unit != GRAVITY_LEN_AUTO &&
            updated.style.margin.right.unit != GRAVITY_LEN_AUTO &&
            updated.style.margin.left.value == 0.0F && updated.style.margin.right.value == 0.0F) {
            const float free_center = block_avail_w - updated.border_box.width;
            if (free_center > kFlowEps) {
                final_border_x = block_avail_x + free_center * kHalf;
            }
        }
        float rel_dx = 0.0F;
        float rel_dy = 0.0F;
        if (updated.style.position == GRAVITY_POSITION_RELATIVE) {
            compute_relative_inset_offset(
                tree, ch, content_width, has_definite_height ? content_height : 0.0F,
                cont_dir == GRAVITY_DIRECTION_RTL, rel_dx, rel_dy);
        }
        const float s_dx = (final_border_x + rel_dx) - updated.border_box.x;
        const float s_dy = (final_border_y + rel_dy) - updated.border_box.y;
        shift_box_subtree(tree, ch, s_dx, s_dy);
        reconcile_child_floats(s_dx, s_dy);

        max_child_right = std::max(max_child_right, updated.border_box.x + updated.border_box.width);
        cur_y = final_border_y + updated.border_box.height;
        pending_margin_bottom = mb;
        has_previous_block = true;
    }

    flush_inline();
    float bottom_margin_absorbed = 0.0F;
    if (allow_bottom_parent_collapse && has_previous_block) {
        bottom_margin_absorbed = pending_margin_bottom;
    } else {
        cur_y += pending_margin_bottom;
    }

    float raw_used = std::max(0.0F, cur_y - content_y);
    if (cont_bfc) {
        raw_used = std::max(raw_used, active_floats->max_bottom() - content_y);
    }
    out_used_height = raw_used;
    tree->boxes[container].scroll_width = std::max(content_width, max_child_right - content_x);
    tree->boxes[container].scroll_height = raw_used;
    apply_transformed_scrollable_overflow(tree, container, content_width,
                                          has_definite_height ? content_height : raw_used, false);

    if (out_outcome != nullptr) {
        out_outcome->used_height = raw_used;
        out_outcome->collapsed_top_with_first_child = collapsed_with_first;
        out_outcome->top_collapsed_margin = first_child_top_margin;
        out_outcome->collapsed_bottom_with_last_child = allow_bottom_parent_collapse && has_previous_block;
        out_outcome->bottom_collapsed_margin = bottom_margin_absorbed;
        out_outcome->is_self_collapsing =
            allow_top_parent_collapse && allow_bottom_parent_collapse && !saw_inline &&
            raw_used <= 0.0F;
    }
}

void apply_sticky_offsets(GravityLayoutTree* tree,
                          GravityBoxId container,
                          float content_x,
                          float content_y,
                          float content_width,
                          float content_height,
                          float out_used_height,
                          const GravityLayoutOptions& opts) noexcept {
    /* CSS Positioned Layout Level 3: position: sticky clamping against scrollport & container */
        auto find_sticky_scrollport = [&](GravityBoxId start_anc,
                                          bool is_vert,
                                          float& out_sp_x,
                                          float& out_sp_y,
                                          float& out_sp_w,
                                          float& out_sp_h) noexcept {
            out_sp_x = opts.scroll_x_px;
            out_sp_y = opts.scroll_y_px;
            out_sp_w = opts.viewport_width_px;
            out_sp_h = opts.viewport_height_px;
            for (GravityBoxId anc = start_anc; anc != GRAVITY_BOX_INVALID; anc = tree->boxes[anc].parent) {
                const BoxRecord& ab = tree->boxes[anc];
                if (anc == tree->root_box || ab.parent == GRAVITY_BOX_INVALID) break;
                const GravityComputedStyleExt* aex = box_ext(tree, anc);
                const bool axis_scrolls =
                    is_vert
                        ? ((ab.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                            ab.style.overflow_y != GRAVITY_OVERFLOW_CLIP) ||
                           (aex != nullptr &&
                            aex->overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                            aex->overflow_y != GRAVITY_OVERFLOW_CLIP))
                        : ((ab.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE &&
                            ab.style.overflow_x != GRAVITY_OVERFLOW_CLIP) ||
                           (aex != nullptr &&
                            aex->overflow_x != GRAVITY_OVERFLOW_VISIBLE &&
                            aex->overflow_x != GRAVITY_OVERFLOW_CLIP));
                if (!axis_scrolls) continue;
                float sx = 0.0F;
                float sy = 0.0F;
                if (opts.scroll_offsets != nullptr && opts.scroll_offset_count > 0U &&
                    ab.dom_node != GRAVITY_NODE_INVALID) {
                    for (size_t si = 0U; si < opts.scroll_offset_count; ++si) {
                        if (opts.scroll_offsets[si].scroll_container == ab.dom_node) {
                            sx = opts.scroll_offsets[si].scroll_x_px;
                            sy = opts.scroll_offsets[si].scroll_y_px;
                            break;
                        }
                    }
                }
                float cw_use = ab.content_box.width;
                cw_use = clamp_dimension_box(tree, anc, true, cw_use, ab.style.min_width,
                                             ab.style.max_width, 0.0F, nullptr);
                float ch_use = ab.content_box.height;
                if (ab.style.height.unit == GRAVITY_LEN_AUTO || ch_use <= 0.0F) {
                    const float raw_est =
                        (anc == container) ? std::max(out_used_height, content_height) : ch_use;
                    ch_use = clamp_dimension_box(tree, anc, false, raw_est, ab.style.min_height,
                                                 ab.style.max_height, 0.0F, nullptr);
                }
                out_sp_x = ab.content_box.x + sx;
                out_sp_y = ab.content_box.y + sy;
                out_sp_w = cw_use;
                out_sp_h = ch_use;
                break;
            }
        };
        /* CSS Position 3 §3.5 / CSS Tables 3: non-atomic inline boxes and internal table rows/groups
           defer to the nearest block/table box as the sticky containing block. */
        GravityBoxId eff_cb = container;
        float eff_cx = content_x;
        float eff_cy = content_y;
        float eff_cw = content_width;
        float eff_span_h = std::max(out_used_height, content_height);
        const auto is_table_part_cb = [](const BoxRecord& r) noexcept {
            return r.kind == GRAVITY_BOX_TABLE_ROW ||
                   r.style.display == GRAVITY_DISPLAY_TABLE_ROW ||
                   r.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                   r.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
                   r.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP;
        };
        if (tree->boxes[container].kind == GRAVITY_BOX_INLINE ||
            is_table_part_cb(tree->boxes[container])) {
            const bool want_table = (tree->boxes[container].kind != GRAVITY_BOX_INLINE);
            for (GravityBoxId anc = tree->boxes[container].parent;
                 anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
                 anc = tree->boxes[anc].parent) {
                const bool match = want_table ? (tree->boxes[anc].kind == GRAVITY_BOX_TABLE)
                                              : (tree->boxes[anc].kind != GRAVITY_BOX_INLINE);
                if (match) {
                    eff_cb = anc;
                    const BoxRecord& cbb = tree->boxes[eff_cb];
                    const bool is_sc =
                        (cbb.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                         cbb.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
                    eff_cx = cbb.content_box.x;
                    eff_cy = cbb.content_box.y;
                    eff_cw = is_sc ? std::max(cbb.content_box.width, cbb.scroll_width)
                                   : cbb.content_box.width;
                    eff_span_h = is_sc ? std::max(cbb.content_box.height, cbb.scroll_height)
                                       : cbb.content_box.height;
                    break;
                }
            }
        }
        float v_sp_x = 0.0F, v_sp_y = 0.0F, v_sp_w = 0.0F, v_sp_h = 0.0F;
        float h_sp_x = 0.0F, h_sp_y = 0.0F, h_sp_w = 0.0F, h_sp_h = 0.0F;
        find_sticky_scrollport(eff_cb, true, v_sp_x, v_sp_y, v_sp_w, v_sp_h);
        find_sticky_scrollport(eff_cb, false, h_sp_x, h_sp_y, h_sp_w, h_sp_h);
        const float container_span_h = eff_span_h;
        for (GravityBoxId ch = tree->boxes[container].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& sb = tree->boxes[ch];
            if (sb.style.position != GRAVITY_POSITION_STICKY) continue;
            tree->boxes[ch].sticky_sp_w = h_sp_w;
            tree->boxes[ch].sticky_sp_h = v_sp_h;
            tree->boxes[ch].has_sticky_sp = true;
            float dx = 0.0F;
            float dy = 0.0F;
            const bool has_top = (sb.style.inset.top.unit != GRAVITY_LEN_AUTO);
            const bool has_bot = (sb.style.inset.bottom.unit != GRAVITY_LEN_AUTO);
            if (has_top || has_bot) {
                const float static_y = sb.border_box.y;
                const float min_y = std::min(static_y, eff_cy + sb.margin.top);
                const float max_y = std::max(
                    static_y, eff_cy + container_span_h - sb.border_box.height - sb.margin.bottom);
                const float top_off =
                    has_top ? resolve_box_prop_px(tree, ch, "top", sb.style.inset.top, v_sp_h, 0.0F)
                            : 0.0F;
                const float bot_off =
                    has_bot ? resolve_box_prop_px(tree, ch, "bottom", sb.style.inset.bottom, v_sp_h, 0.0F)
                            : 0.0F;
                const float sticky_min_y = v_sp_y + top_off;
                const float sticky_max_y =
                    (v_sp_y + v_sp_h) - bot_off - sb.border_box.height - sb.margin.bottom;
                float target_y = static_y;
                if (has_top && has_bot) {
                    target_y = (sticky_min_y <= sticky_max_y)
                                   ? std::clamp(static_y, sticky_min_y, sticky_max_y)
                                   : sticky_min_y;
                    target_y = std::clamp(target_y, min_y, max_y);
                } else if (has_top) {
                    target_y = std::clamp(std::max(static_y, sticky_min_y), static_y, max_y);
                } else {
                    target_y = std::clamp(std::min(static_y, sticky_max_y), min_y, static_y);
                }
                dy = target_y - static_y;
            }
            const bool has_left = (sb.style.inset.left.unit != GRAVITY_LEN_AUTO);
            const bool has_right = (sb.style.inset.right.unit != GRAVITY_LEN_AUTO);
            if (has_left || has_right) {
                const float static_x = sb.border_box.x;
                const float min_x = std::min(static_x, eff_cx + sb.margin.left);
                const float max_x = std::max(
                    static_x, eff_cx + eff_cw - sb.border_box.width - sb.margin.right);
                const float left_off =
                    has_left ? resolve_box_prop_px(tree, ch, "left", sb.style.inset.left, h_sp_w, 0.0F)
                             : 0.0F;
                const float right_off =
                    has_right ? resolve_box_prop_px(tree, ch, "right", sb.style.inset.right, h_sp_w, 0.0F)
                              : 0.0F;
                const float sticky_min_x = h_sp_x + left_off;
                const float sticky_max_x =
                    (h_sp_x + h_sp_w) - right_off - sb.border_box.width - sb.margin.right;
                float target_x = static_x;
                if (has_left && has_right) {
                    if (sticky_min_x <= sticky_max_x) {
                        target_x = std::clamp(static_x, sticky_min_x, sticky_max_x);
                    } else {
                        const bool rtl = (tree->boxes[eff_cb].style.direction == GRAVITY_DIRECTION_RTL);
                        target_x = rtl ? sticky_max_x : sticky_min_x;
                    }
                    target_x = std::clamp(target_x, min_x, max_x);
                } else if (has_left) {
                    target_x = std::clamp(std::max(static_x, sticky_min_x), static_x, max_x);
                } else {
                    target_x = std::clamp(std::min(static_x, sticky_max_x), min_x, static_x);
                }
                dx = target_x - static_x;
            }
            tree->boxes[ch].sticky_shift_x += dx;
            tree->boxes[ch].sticky_shift_y += dy;
            shift_box_subtree(tree, ch, dx, dy);
        }
}

void apply_sticky_offsets_pass(GravityLayoutTree* tree,
                               const GravityLayoutOptions& opts) noexcept {
    if (tree == nullptr || tree->root_box == GRAVITY_BOX_INVALID) return;
    std::vector<GravityBoxId> stack{tree->root_box};
    while (!stack.empty()) {
        const GravityBoxId bid = stack.back();
        stack.pop_back();
        if (bid == GRAVITY_BOX_INVALID || bid >= tree->boxes.size()) continue;
        const BoxRecord& b = tree->boxes[bid];
        bool has_sticky_child = false;
        std::vector<GravityBoxId> children;
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            if (tree->boxes[ch].style.position == GRAVITY_POSITION_STICKY) has_sticky_child = true;
            children.push_back(ch);
        }
        if (has_sticky_child) {
            const bool is_scroller =
                (b.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                 b.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
            const float span_w = is_scroller ? std::max(b.content_box.width, b.scroll_width)
                                             : b.content_box.width;
            const float span_h = is_scroller ? std::max(b.content_box.height, b.scroll_height)
                                             : b.content_box.height;
            apply_sticky_offsets(tree, bid, b.content_box.x, b.content_box.y, span_w,
                                 b.content_box.height, span_h, opts);
        }
        for (size_t i = children.size(); i-- > 0U;) {
            stack.push_back(children[i]);
        }
    }
}

void layout_box_node(GravityLayoutTree* tree,
                     const GravityStyleTree* styles,
                     GravityBoxId box,
                     float container_content_width,
                     float container_content_height,
                     bool has_definite_width,
                     const GravityLayoutOptions& opts,
                     size_t depth,
                     FloatTracker* inherited_bfc_floats,
                     float parent_collapsed_top_margin,
                     CollapsedBlockOutcome* out_outcome) {
    (void)parent_collapsed_top_margin;
    if (box == GRAVITY_BOX_INVALID || depth > opts.max_layout_depth) return;
    BoxRecord& b = tree->boxes[box];

    if (b.kind == GRAVITY_BOX_TEXT) {
        const GravityComputedStyleExt* ex = box_ext(tree, box);
        const float ls = ex != nullptr ? ex->letter_spacing_px : 0.0F;
        const float ws = ex != nullptr ? ex->word_spacing_px : 0.0F;
        const bool non_ahem = font_is_explicit_non_ahem(ex);
        const float wf_ch = (ex != nullptr) ? ex->loaded_font_ch_ratio : 0.0F;
        const GravityTextMetrics tm =
            measure_text(opts, b.text, b.style.font_size_px, b.style.font_weight, ls, ws, non_ahem, wf_ch, ex);
        b.content_box.width = tm.width_px;
        b.content_box.height = b.style.line_height_px;
        update_border_box_from_content(b);
        return;
    }

    const GravityComputedStyleExt* ex = box_ext(tree, box);
    const GravityComputedStyleExt* pex_v =
        (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size())
            ? box_ext(tree, b.parent)
            : nullptr;
    const bool par_vert_v = (pex_v != nullptr && is_vertical_writing_mode(pex_v->writing_mode));
    const float pct_edge_basis_v =
        (par_vert_v && container_content_height >= 0.0F)
            ? container_content_height
            : container_content_width;
    const GravityEdgeSizes v_pad =
        (b.kind == GRAVITY_BOX_TABLE && b.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE)
            ? GravityEdgeSizes{}
            : (b.oof_width_pre_resolved ? b.padding
                                        : resolve_box_edges_px(tree, box, false, pct_edge_basis_v));
    const GravityEdgeSizes v_brd =
        b.oof_width_pre_resolved ? b.border : resolve_edges_px(b.style.border_width, pct_edge_basis_v);
    const float v_chrome = v_pad.top + v_pad.bottom + v_brd.top + v_brd.bottom;
    /* Populate padding/border before clamp_dimension_box runs for border-box height/min/max-height. */
    if (!b.oof_width_pre_resolved) {
        b.padding = v_pad;
        b.border = v_brd;
    }
    const GravityCssLength eff_min_h =
        (b.kind == GRAVITY_BOX_TABLE_CELL)
            ? GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F}
            : b.style.min_height;
    const GravityCssLength eff_max_h =
        (b.kind == GRAVITY_BOX_TABLE_CELL)
            ? GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F}
            : b.style.max_height;
    float eff_pct_h_basis = container_content_height;
    if (eff_pct_h_basis <= 0.0F && tree->document != nullptr &&
        !is_out_of_flow(b) &&
        gravity_document_quirks_mode(tree->document) == GRAVITY_QUIRKS_YES &&
        (b.style.height.unit == GRAVITY_LEN_PERCENT || b.style.height.unit == GRAVITY_LEN_CALC)) {
        bool all_auto_anc = true;
        float quirks_h = opts.viewport_height_px;
        float child_v_trim = 0.0F;
        for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
             anc = tree->boxes[anc].parent) {
            const BoxRecord& ab = tree->boxes[anc];
            if (ab.style.height.unit == GRAVITY_LEN_PX) {
                const GravityEdgeSizes ap = resolve_edges_px(ab.style.padding, container_content_width);
                const GravityEdgeSizes abr = resolve_edges_px(ab.style.border_width, container_content_width);
                const float ab_ch =
                    (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                        ? std::max(0.0F, ab.style.height.value - ap.top - ap.bottom - abr.top - abr.bottom)
                        : std::max(0.0F, ab.style.height.value);
                quirks_h = std::max(0.0F, ab_ch - child_v_trim);
                break;
            }
            if (ab.style.height.unit != GRAVITY_LEN_AUTO && ab.style.height.unit != GRAVITY_LEN_NONE) {
                all_auto_anc = false;
                break;
            }
            if (ab.kind == GRAVITY_BOX_FLEX || ab.kind == GRAVITY_BOX_GRID) {
                all_auto_anc = false;
                break;
            }
            const GravityEdgeSizes ap = resolve_edges_px(ab.style.padding, container_content_width);
            const GravityEdgeSizes abr = resolve_edges_px(ab.style.border_width, container_content_width);
            const GravityEdgeSizes am = resolve_edges_px(ab.style.margin, container_content_width);
            const float trim_e = ap.top + ap.bottom + abr.top + abr.bottom + am.top + am.bottom;
            child_v_trim += trim_e;
            quirks_h = std::max(0.0F, quirks_h - trim_e);
        }
        if (all_auto_anc && quirks_h > 0.0F) {
            eff_pct_h_basis = quirks_h;
        }
    }
    bool stretch_explicit_h = false;
    bool has_def_h =
        (b.style.height.unit == GRAVITY_LEN_PX ||
         (b.style.height.unit == GRAVITY_LEN_PERCENT && eff_pct_h_basis > 0.0F) ||
         (b.style.height.unit == GRAVITY_LEN_CALC && eff_pct_h_basis > 0.0F));
    const bool vert_intr_h =
        (!has_def_h && b.kind != GRAVITY_BOX_GRID && ex != nullptr &&
         is_vertical_writing_mode(ex->writing_mode) &&
         (b.style.height.unit == GRAVITY_LEN_MIN_CONTENT ||
          b.style.height.unit == GRAVITY_LEN_MAX_CONTENT));
    if (vert_intr_h) {
        has_def_h = true;
    } else if (!has_def_h && b.style.height.unit == GRAVITY_LEN_STRETCH &&
               relative_cb_has_definite_height(tree, box, eff_pct_h_basis)) {
        has_def_h = true;
        stretch_explicit_h = true;
    }
    bool stretch_vert_auto_h = false;
    if (!has_def_h && ex != nullptr && is_vertical_writing_mode(ex->writing_mode) &&
        b.kind == GRAVITY_BOX_BLOCK && b.style.float_mode == GRAVITY_FLOAT_NONE &&
        !is_inline_display(b.style.display) && !is_out_of_flow(b) &&
        container_content_height > 0.0F && b.parent != GRAVITY_BOX_INVALID &&
        b.parent < tree->boxes.size() && tree->boxes[b.parent].kind == GRAVITY_BOX_BLOCK) {
        for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
             anc = tree->boxes[anc].parent) {
            const BoxRecord& ab = tree->boxes[anc];
            const GravityComputedStyleExt* aex = box_ext(tree, anc);
            if (aex == nullptr || !is_vertical_writing_mode(aex->writing_mode)) break;
            if (ab.style.height.unit == GRAVITY_LEN_PX ||
                ab.style.height.unit == GRAVITY_LEN_PERCENT ||
                ab.style.height.unit == GRAVITY_LEN_CALC) {
                stretch_vert_auto_h = true;
                break;
            }
            if (ab.kind != GRAVITY_BOX_BLOCK || ab.style.float_mode != GRAVITY_FLOAT_NONE) break;
        }
    }
    float spec_ch = 0.0F;
    if (vert_intr_h) {
        const bool want_min_v = (b.style.height.unit == GRAVITY_LEN_MIN_CONTENT);
        float max_v = 0.0F;
        float sum_v = 0.0F;
        auto is_sp = [](char ch) noexcept -> bool {
            return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
        };
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb)) continue;
            if (cb.kind == GRAVITY_BOX_TEXT) {
                const GravityComputedStyleExt* tex = box_ext(tree, ch);
                const float tls = tex != nullptr ? tex->letter_spacing_px : 0.0F;
                const float tws = tex != nullptr ? tex->word_spacing_px : 0.0F;
                const bool tna = font_is_explicit_non_ahem(tex);
                const float twf_ch = (tex != nullptr) ? tex->loaded_font_ch_ratio : 0.0F;
                const float full_v =
                    measure_text(opts, cb.text, cb.style.font_size_px, cb.style.font_weight, tls, tws, tna, twf_ch, tex).width_px;
                sum_v += full_v;
                size_t wi = 0U;
                while (wi < cb.text.size()) {
                    while (wi < cb.text.size() && is_sp(cb.text[wi])) ++wi;
                    const size_t ws = wi;
                    while (wi < cb.text.size() && !is_sp(cb.text[wi])) ++wi;
                    if (wi > ws) {
                        const float ww = measure_text(opts, std::string_view(cb.text.data() + ws, wi - ws),
                                                      cb.style.font_size_px, cb.style.font_weight, tls, tws, tna, twf_ch, tex)
                                             .width_px;
                        max_v = std::max(max_v, ww);
                    }
                }
            } else {
                const float ch_h = resolve_box_prop_px(tree, ch, "height", cb.style.height, 0.0F, 0.0F);
                max_v = std::max(max_v, ch_h);
                sum_v += ch_h;
            }
        }
        const float target_vh = want_min_v ? max_v : sum_v;
        spec_ch = clamp_dimension_box(tree, box, false, target_vh, eff_min_h, eff_max_h, eff_pct_h_basis,
                                      nullptr);
    } else if (stretch_vert_auto_h || stretch_explicit_h) {
        const GravityEdgeSizes v_mar = resolve_box_edges_px(tree, box, true, pct_edge_basis_v);
        float eff_mt = v_mar.top;
        float eff_mb = v_mar.bottom;
        if (stretch_explicit_h) {
            compute_stretch_effective_margins(tree, box, false, eff_mt, eff_mb, eff_mt, eff_mb);
        }
        const float raw_stretch =
            std::max(0.0F, eff_pct_h_basis - v_chrome - eff_mt - eff_mb);
        spec_ch = clamp_dimension_box(tree, box, false, raw_stretch, eff_min_h,
                                      eff_max_h, eff_pct_h_basis, nullptr);
        has_def_h = true;
    } else if (has_def_h) {
        spec_ch = resolve_box_prop_px(tree, box, "height", b.style.height, eff_pct_h_basis, 0.0F);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            spec_ch = std::max(0.0F, spec_ch - v_chrome);
        }
        spec_ch = clamp_dimension_box(tree, box, false, spec_ch, eff_min_h,
                                      eff_max_h, eff_pct_h_basis, nullptr);
    }

    resolve_horizontal_block_constraints(tree, box, container_content_width, has_definite_width,
                                         has_def_h ? spec_ch : -1.0F, eff_pct_h_basis);
    const float cw = b.content_box.width;

    const float eff_ratio =
        (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
            ? ex->aspect_ratio
            : ((b.has_intrinsic_ratio && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                   ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                   : 0.0F);
    bool eff_def_h = has_def_h;
    if (!has_def_h && eff_ratio > 0.0F) {
        const float raw_ar_h = cw / eff_ratio;
        spec_ch = clamp_dimension_box(tree, box, false, raw_ar_h, eff_min_h,
                                      eff_max_h, container_content_height, nullptr);
        /* CSS 2.2 §10.4 / CSS Sizing L3 §5: when an auto-sized replaced element's
         * derived height is clamped by min-height/max-height, transfer the clamp back
         * onto auto width through the intrinsic aspect ratio. */
        const bool w_auto =
            (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
        if (b.has_intrinsic_hint && w_auto && std::fabs(spec_ch - raw_ar_h) > 1e-3F) {
            b.content_box.width = clamp_dimension_box(
                tree, box, true, spec_ch * eff_ratio, b.style.min_width, b.style.max_width,
                container_content_width, nullptr);
            update_border_box_from_content(b);
        }
        eff_def_h = true;
    } else if (!has_def_h && b.has_intrinsic_hint && b.intrinsic_hint_h > 0.0F) {
        spec_ch = b.intrinsic_hint_h;
    }

    b.content_box.x += b.padding.left + b.border.left;
    b.content_box.y += b.padding.top + b.border.top;
    float cx = b.content_box.x;
    float cy = b.content_box.y;

    GravityBoxId fs_legend_box = find_fieldset_rendered_legend(tree, box);
    GravityBoxId fs_legend_prev = GRAVITY_BOX_INVALID;
    GravityBoxId fs_legend_next = GRAVITY_BOX_INVALID;
    float fs_legend_extra_blk = 0.0F;
    bool fs_legend_vert = false;
    bool fs_legend_vert_rl = false;
    if (fs_legend_box != GRAVITY_BOX_INVALID) {
        fs_legend_next = tree->boxes[fs_legend_box].next_sibling;
        if (tree->boxes[box].first_child == fs_legend_box) {
            tree->boxes[box].first_child = fs_legend_next;
        } else {
            for (GravityBoxId p = tree->boxes[box].first_child; p != GRAVITY_BOX_INVALID;
                 p = tree->boxes[p].next_sibling) {
                if (tree->boxes[p].next_sibling == fs_legend_box) {
                    fs_legend_prev = p;
                    tree->boxes[p].next_sibling = fs_legend_next;
                    break;
                }
            }
        }
        if (tree->boxes[box].last_child == fs_legend_box) {
            tree->boxes[box].last_child = fs_legend_prev;
        }
        tree->boxes[fs_legend_box].next_sibling = GRAVITY_BOX_INVALID;

        const IntrinsicSizes leg_intr = compute_intrinsic_sizes(tree, fs_legend_box, opts);
        const GravityEdgeSizes leg_m = resolve_box_edges_px(tree, fs_legend_box, true, cw);
        const bool leg_auto_w = (tree->boxes[fs_legend_box].style.width.unit == GRAVITY_LEN_AUTO ||
                                 tree->boxes[fs_legend_box].style.width.unit == GRAVITY_LEN_NONE);
        const float leg_w = leg_auto_w ? std::min(cw, leg_intr.max_content_width) : cw;
        FloatTracker leg_fl;
        layout_box_node(tree, styles, fs_legend_box, leg_w, spec_ch, false, opts, depth + 1U,
                        &leg_fl, 0.0F, nullptr);
        const BoxRecord& leg_b = tree->boxes[fs_legend_box];
        const GravityEdgeSizes clean_fs_pad = resolve_box_edges_px(tree, box, false, pct_edge_basis_v);
        const GravityEdgeSizes clean_fs_brd = resolve_edges_px(tree->boxes[box].style.border_width, pct_edge_basis_v);
        fs_legend_vert = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        fs_legend_vert_rl = (ex != nullptr && is_vertical_rl_order(ex->writing_mode));
        if (!fs_legend_vert) {
            const float leg_outer_h = leg_b.border_box.height + leg_b.margin.top + leg_b.margin.bottom;
            fs_legend_extra_blk = std::max(0.0F, leg_outer_h - clean_fs_brd.top);
            const float old_pt = tree->boxes[box].padding.top;
            const float new_pt = clean_fs_pad.top + fs_legend_extra_blk;
            tree->boxes[box].padding.top = new_pt;
            cy += (new_pt - old_pt);
            tree->boxes[box].content_box.y = cy;
        } else if (fs_legend_vert_rl) {
            const float leg_outer_w = leg_b.border_box.width + leg_b.margin.left + leg_b.margin.right;
            fs_legend_extra_blk = std::max(0.0F, leg_outer_w - clean_fs_brd.right);
            tree->boxes[box].padding.right = clean_fs_pad.right + fs_legend_extra_blk;
        } else {
            const float leg_outer_w = leg_b.border_box.width + leg_b.margin.left + leg_b.margin.right;
            fs_legend_extra_blk = std::max(0.0F, leg_outer_w - clean_fs_brd.left);
            const float old_pl = tree->boxes[box].padding.left;
            const float new_pl = clean_fs_pad.left + fs_legend_extra_blk;
            tree->boxes[box].padding.left = new_pl;
            cx += (new_pl - old_pl);
            tree->boxes[box].content_box.x = cx;
        }
        (void)leg_m;
    }

    FloatTracker own_bfc_floats;
    /* Re-index tree->boxes[box] because legend layout or descendant inline splits may reallocate tree->boxes. */
    FloatTracker* float_ctx =
        establishes_bfc(tree, tree->boxes[box])
            ? &own_bfc_floats
            : (inherited_bfc_floats != nullptr ? inherited_bfc_floats : &own_bfc_floats);

    float used_h = 0.0F;
    const GravityBoxKind self_kind = tree->boxes[box].kind;
    if (self_kind == GRAVITY_BOX_FLEX) {
        const BoxRecord& bf = tree->boxes[box];
        const bool is_col_wrap =
            ((bf.style.flex_direction == GRAVITY_FLEX_COLUMN ||
              bf.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE) &&
             bf.style.flex_wrap != GRAVITY_FLEX_NOWRAP);
        const bool flex_intr_h_bound =
            bf.style.height.unit == GRAVITY_LEN_PX && !bf.oof_height_pre_resolved &&
            !stretch_vert_auto_h && !stretch_explicit_h && !is_col_wrap &&
            (eff_min_h.unit == GRAVITY_LEN_MIN_CONTENT || eff_min_h.unit == GRAVITY_LEN_MAX_CONTENT ||
             eff_min_h.unit == GRAVITY_LEN_FIT_CONTENT ||
             eff_max_h.unit == GRAVITY_LEN_MIN_CONTENT || eff_max_h.unit == GRAVITY_LEN_MAX_CONTENT ||
             eff_max_h.unit == GRAVITY_LEN_FIT_CONTENT);
        layout_flex_container(tree, styles, box, cw, spec_ch, eff_def_h && !flex_intr_h_bound,
                              opts, depth, used_h, eff_pct_h_basis);
    } else if (self_kind == GRAVITY_BOX_GRID) {
        const BoxRecord& bg = tree->boxes[box];
        float grid_min_h = 0.0F;
        if (!eff_def_h && bg.style.min_height.unit != GRAVITY_LEN_NONE &&
            bg.style.min_height.unit != GRAVITY_LEN_AUTO) {
            constexpr float kPctEps = 1e-4F;
            const bool pct_ok = (container_content_height >= 0.0F) ||
                                (bg.style.min_height.unit != GRAVITY_LEN_PERCENT &&
                                 !(bg.style.min_height.unit == GRAVITY_LEN_CALC &&
                                   std::fabs(bg.style.min_height.percent) > kPctEps));
            if (pct_ok) {
                grid_min_h = clamp_dimension_box(tree, box, false, 0.0F, bg.style.min_height,
                                                 eff_max_h, std::max(0.0F, container_content_height),
                                                 nullptr);
            }
        }
        layout_grid_container(tree, styles, box, cw, spec_ch, eff_def_h, opts, depth, used_h,
                              grid_min_h);
    } else if (self_kind == GRAVITY_BOX_TABLE) {
        const BoxRecord& bt = tree->boxes[box];
        const bool tbl_has_cs_w =
            (ex != nullptr &&
             (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) != 0U);
        const bool table_def_w =
            (bt.style.width.unit != GRAVITY_LEN_AUTO && bt.style.width.unit != GRAVITY_LEN_NONE) ||
            bt.is_stretched_grid_item || tbl_has_cs_w || (eff_ratio > 0.0F && has_def_h);
        const float max_tbl_outer_w =
            (has_definite_width || container_content_width > 0.0F)
                ? clamp_dimension_box(
                      tree, box, true,
                      std::max(0.0F, container_content_width - bt.margin.left - bt.margin.right),
                      bt.style.min_width, bt.style.max_width, container_content_width, nullptr)
                : -1.0F;
        layout_table_container(tree, styles, box, cw, spec_ch, container_content_height,
                               table_def_w, has_def_h, opts, depth, used_h, max_tbl_outer_w);
        BoxRecord& tb = tree->boxes[box];
        const bool ml_a = (tb.style.margin.left.unit == GRAVITY_LEN_AUTO);
        const bool mr_a = (tb.style.margin.right.unit == GRAVITY_LEN_AUTO);
        if (has_definite_width && (ml_a || mr_a)) {
            const float old_ml = tb.margin.left;
            const float tbl_chrome = tb.padding.left + tb.padding.right + tb.border.left + tb.border.right;
            const float fixed_ml = ml_a ? 0.0F : tb.margin.left;
            const float fixed_mr = mr_a ? 0.0F : tb.margin.right;
            const float free_s = container_content_width -
                                 (tb.content_box.width + tbl_chrome + fixed_ml + fixed_mr);
            if (ml_a && mr_a) {
                const float h_m = std::max(0.0F, free_s * kHalf);
                tb.margin.left = h_m;
                tb.margin.right = h_m;
            } else if (ml_a) {
                tb.margin.left = std::max(0.0F, free_s);
            } else {
                tb.margin.right = std::max(0.0F, free_s);
            }
            const float ml_shift = tb.margin.left - old_ml;
            if (std::fabs(ml_shift) > kFlowEps) {
                shift_box_subtree(tree, box, ml_shift, 0.0F);
            }
        }
    } else {
        const bool is_vert_mc = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        const bool vert_rl_mc = (ex != nullptr && is_vertical_rl_order(ex->writing_mode));
        const float mc_avail_il =
            is_vert_mc ? (has_def_h ? spec_ch : 0.0F) : cw;
        uint32_t mc_n = 1U;
        float mc_col_il = mc_avail_il;
        float mc_gap = 0.0F;
        const bool mc_count_only =
            (ex != nullptr && ex->column_count > 1U &&
             (ex->column_width.unit != GRAVITY_LEN_PX || ex->column_width.value <= 0.0F));
        if (ex != nullptr &&
            self_kind != GRAVITY_BOX_GRID && self_kind != GRAVITY_BOX_FLEX &&
            (ex->column_count > 0U ||
             (ex->column_width.unit == GRAVITY_LEN_PX && ex->column_width.value > 0.0F)) &&
            (mc_avail_il > 0.0F || (is_vert_mc && mc_count_only))) {
            const GravityCssLength eff_cgap = tree->boxes[box].style.column_gap;
            const float mc_font_px = tree->boxes[box].style.font_size_px;
            mc_gap = (eff_cgap.unit == GRAVITY_LEN_AUTO || eff_cgap.unit == GRAVITY_LEN_NONE)
                         ? (mc_font_px * static_cast<float>(GRAVITY_CSS_MULTICOL_GAP_DEFAULT_EM))
                         : resolve_box_prop_px(tree, box, "column-gap", eff_cgap, mc_avail_il, 0.0F);
            mc_gap = std::max(0.0F, mc_gap);
            const float req_cw =
                (ex->column_width.unit == GRAVITY_LEN_PX && ex->column_width.value > 0.0F)
                    ? ex->column_width.value
                    : 0.0F;
            if (req_cw <= 0.0F) {
                mc_n = std::clamp(ex->column_count, 1U,
                                  static_cast<uint32_t>(GRAVITY_LAYOUT_MAX_COLUMNS));
            } else if (ex->column_count == 0U) {
                mc_n = static_cast<uint32_t>(
                    std::max(1.0F, std::floor((mc_avail_il + mc_gap) / (req_cw + mc_gap))));
                mc_n = std::min(mc_n, static_cast<uint32_t>(GRAVITY_LAYOUT_MAX_COLUMNS));
            } else {
                const uint32_t fit_n = static_cast<uint32_t>(
                    std::max(1.0F, std::floor((mc_avail_il + mc_gap) / (req_cw + mc_gap))));
                mc_n = std::max(1U, std::min({ex->column_count, fit_n,
                                              static_cast<uint32_t>(GRAVITY_LAYOUT_MAX_COLUMNS)}));
            }
            mc_col_il = std::max(
                0.0F, (mc_avail_il - static_cast<float>(mc_n - 1U) * mc_gap) / static_cast<float>(mc_n));
        }

        if (mc_n > 1U) {
            std::vector<GravityBoxId> mc_orig_order;
            for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                mc_orig_order.push_back(ch);
            }
            auto is_spanner_child = [&](GravityBoxId cid) noexcept -> bool {
                const BoxRecord& r = tree->boxes[cid];
                if (is_out_of_flow(r)) return false;
                const GravityComputedStyleExt* rex_mc = box_ext(tree, cid);
                return rex_mc != nullptr && rex_mc->column_span_all;
            };
            size_t first_col_idx = 0U;
            while (first_col_idx < mc_orig_order.size() && is_spanner_child(mc_orig_order[first_col_idx])) {
                ++first_col_idx;
            }
            size_t last_col_end = mc_orig_order.size();
            while (last_col_end > first_col_idx && is_spanner_child(mc_orig_order[last_col_end - 1U])) {
                --last_col_end;
            }
            std::vector<GravityBoxId> lead_spans(mc_orig_order.begin(),
                                                 mc_orig_order.begin() + static_cast<ptrdiff_t>(first_col_idx));
            std::vector<GravityBoxId> trail_spans(mc_orig_order.begin() + static_cast<ptrdiff_t>(last_col_end),
                                                  mc_orig_order.end());
            auto set_box_children_seq = [&](const std::vector<GravityBoxId>& seq) {
                tree->boxes[box].first_child = seq.empty() ? GRAVITY_BOX_INVALID : seq.front();
                tree->boxes[box].last_child = seq.empty() ? GRAVITY_BOX_INVALID : seq.back();
                for (size_t si = 0U; si < seq.size(); ++si) {
                    tree->boxes[seq[si]].next_sibling = (si + 1U < seq.size()) ? seq[si + 1U] : GRAVITY_BOX_INVALID;
                }
            };
            float lead_span_b = 0.0F;
            if (!lead_spans.empty()) {
                set_box_children_seq(lead_spans);
                if (is_vert_mc) {
                    float dummy_lh = 0.0F;
                    layout_block_children(tree, styles, box, cx, cy, cw, mc_avail_il, true, opts, depth,
                                          float_ctx, dummy_lh, out_outcome, &lead_span_b);
                } else {
                    layout_block_children(tree, styles, box, cx, cy, cw, spec_ch, false, opts, depth,
                                          float_ctx, lead_span_b, out_outcome, nullptr);
                }
            }
            std::vector<GravityBoxId> mid_cols(mc_orig_order.begin() + static_cast<ptrdiff_t>(first_col_idx),
                                               mc_orig_order.begin() + static_cast<ptrdiff_t>(last_col_end));
            set_box_children_seq(mid_cols);

            float total_strip_b = 0.0F;
            const float strip_origin_b =
                is_vert_mc ? (vert_rl_mc ? (cx + cw - lead_span_b) : (cx + lead_span_b))
                           : (cy + lead_span_b);
            if (is_vert_mc) {
                float dummy_h = 0.0F;
                const float col_cx = vert_rl_mc ? cx : (cx + lead_span_b);
                const float col_cw = std::max(0.0F, cw - lead_span_b);
                layout_block_children(tree, styles, box, col_cx, cy, col_cw, mc_col_il, true, opts, depth,
                                      float_ctx, dummy_h, out_outcome, &total_strip_b);
            } else {
                layout_block_children(tree, styles, box, cx, cy + lead_span_b, mc_col_il, spec_ch, false, opts,
                                      depth, float_ctx, total_strip_b, out_outcome, nullptr);
            }

            /* Collect indivisible strip leaf intervals for balanced page-height calculation */
            struct Span {
                float a = 0.0F;
                float b = 0.0F;
            };
            std::vector<float> forced_breaks;
            auto collect_fragment_spans = [&](float atomic_cap_b) -> std::vector<Span> {
                std::vector<Span> spans;
                std::vector<std::pair<GravityBoxId, GravityBoxKind>> stk;
                for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    stk.emplace_back(ch, tree->boxes[box].kind);
                }
                while (!stk.empty()) {
                    const GravityBoxId bid = stk.back().first;
                    const GravityBoxKind parent_kind = stk.back().second;
                    stk.pop_back();
                    const BoxRecord& rec = tree->boxes[bid];
                    if (is_out_of_flow(rec)) continue;
                    float s = 0.0F;
                    float e = 0.0F;
                    if (is_vert_mc) {
                        const float rx0 = rec.border_box.x - rec.margin.left;
                        const float rx1 = rec.border_box.x + rec.border_box.width + rec.margin.right;
                        s = vert_rl_mc ? (strip_origin_b - rx1) : (rx0 - strip_origin_b);
                        e = vert_rl_mc ? (strip_origin_b - rx0) : (rx1 - strip_origin_b);
                    } else {
                        s = (rec.border_box.y - rec.margin.top) - strip_origin_b;
                        e = (rec.border_box.y + rec.border_box.height + rec.margin.bottom) - strip_origin_b;
                    }
                    const GravityComputedStyleExt* rec_ex = box_ext(tree, bid);
                    const uint8_t bf = (rec_ex != nullptr) ? rec_ex->break_flags : 0U;
                    if ((bf & 2U) != 0U && s > kFlowEps) forced_breaks.push_back(s);
                    if ((bf & 4U) != 0U && e > kFlowEps) forced_breaks.push_back(e);
                    const bool is_atomic_item =
                        ((bf & 1U) != 0U) ||
                        ((parent_kind == GRAVITY_BOX_GRID || parent_kind == GRAVITY_BOX_FLEX) &&
                         rec.kind != GRAVITY_BOX_GRID && rec.kind != GRAVITY_BOX_FLEX &&
                         (atomic_cap_b <= 0.0F || (e - s) <= atomic_cap_b + kFlowEps));
                    const bool is_leaf_unit =
                        is_atomic_item || (rec.kind == GRAVITY_BOX_TEXT || rec.first_child == GRAVITY_BOX_INVALID);
                    if (is_leaf_unit) {
                        if (rec.style.visibility == GRAVITY_VISIBILITY_VISIBLE &&
                            e > s + kFlowEps && e > 0.0F) {
                            spans.push_back(Span{std::max(0.0F, s), e});
                        }
                    } else {
                        for (GravityBoxId ch = rec.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            stk.emplace_back(ch, rec.kind);
                        }
                    }
                }
                std::sort(spans.begin(), spans.end(),
                          [](const Span& u, const Span& v) noexcept { return u.a < v.a; });
                std::sort(forced_breaks.begin(), forced_breaks.end());
                forced_breaks.erase(
                    std::unique(forced_breaks.begin(), forced_breaks.end(),
                                [](float a, float b) noexcept { return std::fabs(a - b) <= kFlowEps; }),
                    forced_breaks.end());
                return spans;
            };

            const bool has_def_b = is_vert_mc ? has_definite_width : has_def_h;
            const BoxRecord& mc_b = tree->boxes[box];
            const bool has_spec_mc_b = is_vert_mc
                ? (mc_b.style.width.unit != GRAVITY_LEN_AUTO && mc_b.style.width.unit != GRAVITY_LEN_NONE)
                : (mc_b.style.height.unit != GRAVITY_LEN_AUTO && mc_b.style.height.unit != GRAVITY_LEN_NONE);
            const float cap_b = is_vert_mc ? cw : spec_ch;
            const std::vector<Span> frag_spans =
                collect_fragment_spans((has_def_b && cap_b > 0.0F) ? cap_b : 0.0F);
            auto compute_balanced_page_span = [&](float cap_lim, bool has_cap) noexcept -> float {
                if (total_strip_b <= kFlowEps) return has_cap ? cap_lim : 0.0F;
                if (ex->column_fill_auto && has_spec_mc_b && has_cap && cap_lim > 0.0F) return cap_lim;
                if (has_cap && cap_lim > 0.0F && total_strip_b > static_cast<float>(mc_n) * cap_lim + kFlowEps) {
                    return cap_lim;
                }
                if (frag_spans.empty()) {
                    const float eq_s = total_strip_b / static_cast<float>(mc_n);
                    return (has_cap && cap_lim > 0.0F) ? std::min(cap_lim, eq_s) : eq_s;
                }
                float lo = std::max(1.0F, total_strip_b / static_cast<float>(mc_n));
                for (const Span& sp : frag_spans) lo = std::max(lo, sp.b - sp.a);
                float hi = std::max(lo, total_strip_b);
                auto cols_for_cap = [&](float cap) -> uint32_t {
                    uint32_t cnt = 1U;
                    float page_start = 0.0F;
                    size_t fbi = 0U;
                    for (const Span& sp : frag_spans) {
                        while (fbi < forced_breaks.size() && forced_breaks[fbi] <= sp.a + kFlowEps) {
                            if (forced_breaks[fbi] > page_start + kFlowEps) {
                                ++cnt;
                                page_start = forced_breaks[fbi];
                            }
                            ++fbi;
                        }
                        if (sp.b - page_start > cap + kFlowEps && sp.a > page_start + kFlowEps) {
                            ++cnt;
                            page_start = sp.a;
                        }
                    }
                    return cnt;
                };
                constexpr size_t kMulticolIters = 16U;
                float best = hi;
                for (size_t iter = 0U; iter < kMulticolIters; ++iter) {
                    const float mid = lo + (hi - lo) * kHalf;
                    if (cols_for_cap(mid) <= mc_n) {
                        best = mid;
                        hi = mid;
                    } else {
                        lo = mid;
                    }
                }
                return (has_cap && cap_lim > 0.0F) ? std::min(cap_lim, best) : best;
            };

            const float page_b =
                mid_cols.empty() ? 0.0F : std::max(1.0F, compute_balanced_page_span(cap_b, has_def_b));
            gravity::layout_internal::MulticolProjection mp{};
            if (!mid_cols.empty() && (!frag_spans.empty() || !forced_breaks.empty()) &&
                (total_strip_b > page_b + kFlowEps || !forced_breaks.empty())) {
                float p_start = 0.0F;
                constexpr uint32_t kMaxFragPages = 256U;
                while (mp.page_starts.size() < kMaxFragPages) {
                    float next_break = -1.0F;
                    for (const float fb : forced_breaks) {
                        if (fb > p_start + kFlowEps && fb <= p_start + page_b + kFlowEps) {
                            next_break = fb;
                            break;
                        }
                    }
                    if (next_break < 0.0F) {
                        for (const Span& sp : frag_spans) {
                            if ((sp.b - sp.a) <= page_b + kFlowEps &&
                                sp.b > p_start + page_b + kFlowEps &&
                                sp.a > p_start + kFlowEps) {
                                next_break = sp.a;
                                break;
                            }
                        }
                    }
                    const float p_end = (next_break > p_start + kFlowEps)
                                            ? std::min(next_break, p_start + page_b)
                                            : (p_start + page_b);
                    mp.page_starts.push_back(p_start);
                    mp.page_ends.push_back(p_end);
                    p_start = p_end;
                    if (p_start >= total_strip_b - kFlowEps && mp.page_starts.size() >= mc_n) {
                        break;
                    }
                }
            } else if (!mid_cols.empty() && total_strip_b > kFlowEps) {
                const uint32_t seg_n =
                    std::max(1U, static_cast<uint32_t>(std::ceil((total_strip_b - kFlowEps) / page_b)));
                for (uint32_t pi = 0U; pi < seg_n; ++pi) {
                    const float s_b = static_cast<float>(pi) * page_b;
                    mp.page_starts.push_back(s_b);
                    mp.page_ends.push_back(s_b + page_b);
                }
            }
            const uint32_t calc_pages = std::max(
                mc_n, mp.page_starts.empty()
                          ? (mid_cols.empty() ? 0U
                                              : static_cast<uint32_t>(
                                                    std::max(1.0F, std::ceil((total_strip_b - kFlowEps) / page_b))))
                          : static_cast<uint32_t>(mp.page_starts.size()));

            float trail_span_b = 0.0F;
            if (!trail_spans.empty()) {
                set_box_children_seq(trail_spans);
                if (is_vert_mc) {
                    float dummy_th = 0.0F;
                    if (vert_rl_mc) {
                        const float layout_w = std::max(cw, mc_avail_il);
                        layout_block_children(tree, styles, box, cx, cy, layout_w, mc_avail_il, true, opts,
                                              depth, float_ctx, dummy_th, out_outcome, &trail_span_b);
                        const float pre_dx = (cx + cw - lead_span_b - page_b) - (cx + layout_w);
                        for (GravityBoxId sp : trail_spans) shift_box_subtree(tree, sp, pre_dx, 0.0F);
                    } else {
                        const float t_cx = cx + lead_span_b + page_b;
                        const float t_cw = std::max(0.0F, cw - lead_span_b - page_b);
                        layout_block_children(tree, styles, box, t_cx, cy, t_cw, mc_avail_il, true, opts,
                                              depth, float_ctx, dummy_th, out_outcome, &trail_span_b);
                    }
                } else {
                    layout_block_children(tree, styles, box, cx, cy + lead_span_b + page_b, cw, spec_ch, false,
                                          opts, depth, float_ctx, trail_span_b, out_outcome, nullptr);
                }
            }
            set_box_children_seq(mc_orig_order);
            const float total_mc_b = lead_span_b + page_b + trail_span_b;
            float col_start_b = is_vert_mc ? (vert_rl_mc ? (cx + cw - lead_span_b) : (cx + lead_span_b))
                                           : (cy + lead_span_b);
            if (is_vert_mc && !has_definite_width &&
                (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
                 tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE)) {
                tree->boxes[box].content_box.width = total_mc_b;
                if (vert_rl_mc) {
                    const float shift_dx = total_mc_b - cw;
                    for (GravityBoxId sp : lead_spans) shift_box_subtree(tree, sp, shift_dx, 0.0F);
                    for (GravityBoxId sp : trail_spans) shift_box_subtree(tree, sp, shift_dx, 0.0F);
                    col_start_b += shift_dx;
                }
            }

            mp.active = true;
            mp.is_vert = is_vert_mc;
            mp.vert_rl = vert_rl_mc;
            mp.rtl = (tree->boxes[box].style.direction == GRAVITY_DIRECTION_RTL);
            mp.col_count = mc_n;
            mp.page_count = calc_pages;
            mp.col_inline_size = mc_col_il;
            mp.col_gap = mc_gap;
            mp.page_block_size = page_b;
            mp.strip_origin_b = strip_origin_b;
            mp.col_start_b = col_start_b;
            mp.leading_spanners = std::move(lead_spans);
            mp.trailing_spanners = std::move(trail_spans);
            mp.content_rect = GravityRect{cx, cy, is_vert_mc ? (has_definite_width ? cw : total_mc_b) : cw,
                                          is_vert_mc ? mc_avail_il : (has_def_h ? spec_ch : total_mc_b)};
            tree->multicol_projections[box] = std::move(mp);

            tree->boxes[box].multicol_count = mc_n;
            tree->boxes[box].multicol_col_w = mc_col_il;
            tree->boxes[box].multicol_gap = mc_gap;
            if (is_vert_mc) {
                used_h = mc_avail_il;
            } else {
                used_h = total_mc_b;
            }
        } else {
            float used_vert_w = 0.0F;
            float vert_budget_h = spec_ch;
            bool has_vert_budget = eff_def_h;
            if (!has_vert_budget && ex != nullptr && is_vertical_writing_mode(ex->writing_mode)) {
                if (eff_max_h.unit == GRAVITY_LEN_PX ||
                    ((eff_max_h.unit == GRAVITY_LEN_PERCENT || eff_max_h.unit == GRAVITY_LEN_CALC) &&
                     container_content_height > 0.0F)) {
                    float mhv = resolve_box_prop_px(tree, box, "max-height", eff_max_h,
                                                    container_content_height, 0.0F);
                    if (tree->boxes[box].style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                        mhv = std::max(0.0F, mhv - v_chrome);
                    }
                    vert_budget_h = std::max(0.0F, mhv);
                    has_vert_budget = true;
                } else if ((container_content_height > 0.0F ||
                            (container_content_height == 0.0F && tree->boxes[box].oof_height_pre_resolved)) &&
                           tree->boxes[box].parent != GRAVITY_BOX_INVALID &&
                           tree->boxes[tree->boxes[box].parent].kind == GRAVITY_BOX_FLEX) {
                    const BoxRecord& v_cur = tree->boxes[box];
                    vert_budget_h = std::max(
                        0.0F, container_content_height - v_chrome - v_cur.margin.top - v_cur.margin.bottom);
                    has_vert_budget = true;
                }
            }
            layout_block_children(tree, styles, box, cx, cy, cw, vert_budget_h, has_vert_budget, opts,
                                  depth, float_ctx, used_h, out_outcome, &used_vert_w);
            const GravityBoxId cur_par = tree->boxes[box].parent;
            const GravityComputedStyleExt* b_pex =
                (cur_par != GRAVITY_BOX_INVALID && cur_par < tree->boxes.size())
                    ? box_ext(tree, cur_par)
                    : nullptr;
            const bool orth_vert_blk =
                (ex != nullptr && is_vertical_writing_mode(ex->writing_mode) &&
                 (b_pex == nullptr || !is_vertical_writing_mode(b_pex->writing_mode)) &&
                 cur_par != GRAVITY_BOX_INVALID && cur_par < tree->boxes.size() &&
                 tree->boxes[cur_par].kind != GRAVITY_BOX_FLEX &&
                 tree->boxes[cur_par].kind != GRAVITY_BOX_GRID);
            if (ex != nullptr && is_vertical_writing_mode(ex->writing_mode) &&
                !tree->boxes[box].has_intrinsic_hint && eff_ratio <= 0.0F &&
                (!has_definite_width || orth_vert_blk) && !tree->boxes[box].is_stretched_grid_item &&
                (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
                 tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE)) {
                const float clamped_w = clamp_dimension_box(
                    tree, box, true, used_vert_w, tree->boxes[box].style.min_width,
                    tree->boxes[box].style.max_width, container_content_width, nullptr);
                if (is_vertical_rl_order(ex->writing_mode) && std::fabs(clamped_w - cw) > kFlowEps) {
                    const float shift_left = clamped_w - cw;
                    for (GravityBoxId ch = tree->boxes[box].first_child;
                         ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        if (!is_out_of_flow(tree->boxes[ch])) {
                            shift_box_subtree(tree, ch, shift_left, 0.0F);
                        }
                    }
                }
                tree->boxes[box].content_box.width = clamped_w;
            }
        }
    }

    if (fs_legend_box != GRAVITY_BOX_INVALID) {
        if (fs_legend_prev == GRAVITY_BOX_INVALID) {
            tree->boxes[fs_legend_box].next_sibling = tree->boxes[box].first_child;
            tree->boxes[box].first_child = fs_legend_box;
            if (tree->boxes[box].last_child == GRAVITY_BOX_INVALID) {
                tree->boxes[box].last_child = fs_legend_box;
            }
        } else {
            tree->boxes[fs_legend_box].next_sibling = tree->boxes[fs_legend_prev].next_sibling;
            tree->boxes[fs_legend_prev].next_sibling = fs_legend_box;
            if (tree->boxes[fs_legend_box].next_sibling == GRAVITY_BOX_INVALID) {
                tree->boxes[box].last_child = fs_legend_box;
            }
        }
        const BoxRecord& fcur = tree->boxes[box];
        BoxRecord& leg_mut = tree->boxes[fs_legend_box];
        if (!fs_legend_vert) {
            const float f_top = fcur.content_box.y - fcur.padding.top - fcur.border.top;
            const float leg_oh = leg_mut.border_box.height + leg_mut.margin.top + leg_mut.margin.bottom;
            const float top_band = std::max(fcur.border.top, leg_oh);
            const float dst_x = fcur.content_box.x + leg_mut.margin.left;
            const float dst_y = f_top + std::max(0.0F, (top_band - leg_oh) * kHalf) + leg_mut.margin.top;
            shift_box_subtree(tree, fs_legend_box, dst_x - leg_mut.border_box.x, dst_y - leg_mut.border_box.y);
        } else if (fs_legend_vert_rl) {
            const float f_right = fcur.content_box.x + fcur.content_box.width + fcur.padding.right + fcur.border.right;
            const float leg_ow = leg_mut.border_box.width + leg_mut.margin.left + leg_mut.margin.right;
            const float r_band = std::max(fcur.border.right, leg_ow);
            const float dst_x =
                f_right - std::max(0.0F, (r_band - leg_ow) * kHalf) - leg_mut.margin.right - leg_mut.border_box.width;
            const float dst_y = fcur.content_box.y + leg_mut.margin.top;
            shift_box_subtree(tree, fs_legend_box, dst_x - leg_mut.border_box.x, dst_y - leg_mut.border_box.y);
        } else {
            const float f_left = fcur.content_box.x - fcur.padding.left - fcur.border.left;
            const float leg_ow = leg_mut.border_box.width + leg_mut.margin.left + leg_mut.margin.right;
            const float l_band = std::max(fcur.border.left, leg_ow);
            const float dst_x = f_left + std::max(0.0F, (l_band - leg_ow) * kHalf) + leg_mut.margin.left;
            const float dst_y = fcur.content_box.y + leg_mut.margin.top;
            shift_box_subtree(tree, fs_legend_box, dst_x - leg_mut.border_box.x, dst_y - leg_mut.border_box.y);
        }
    }

    if (tree->boxes[box].kind == GRAVITY_BOX_TABLE) {
        tree->boxes[box].content_box.height = used_h;
    } else {
        float raw_h = has_def_h
                          ? ((tree->boxes[box].kind == GRAVITY_BOX_TABLE_CELL) ? std::max(spec_ch, used_h)
                                                                               : spec_ch)
                          : used_h;
        if (!has_def_h && ex != nullptr) {
            const bool v_box = is_vertical_writing_mode(ex->writing_mode);
            const bool blk_size_c =
                v_box ? ((ex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U)
                      : ((ex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U);
            if (blk_size_c) raw_h = 0.0F;
        }
        const float box_ratio =
            (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
                ? ex->aspect_ratio
                : ((tree->boxes[box].has_intrinsic_ratio && tree->boxes[box].intrinsic_hint_w > 0.0F &&
                    tree->boxes[box].intrinsic_hint_h > 0.0F)
                       ? (tree->boxes[box].intrinsic_hint_w / tree->boxes[box].intrinsic_hint_h)
                       : 0.0F);
        if (!has_def_h && box_ratio > 0.0F) {
            raw_h = std::max(raw_h, cw / box_ratio);
        } else if (!has_def_h && tree->boxes[box].has_intrinsic_hint &&
                   tree->boxes[box].intrinsic_hint_h > 0.0F) {
            raw_h = std::max(raw_h, tree->boxes[box].intrinsic_hint_h);
        }
        const bool is_bb_h = (tree->boxes[box].style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
        const float vc_h = tree->boxes[box].padding.top + tree->boxes[box].padding.bottom +
                           tree->boxes[box].border.top + tree->boxes[box].border.bottom;
        const float intr_border_h = used_h + vc_h;
        if (ex != nullptr &&
            (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_HEIGHT)) != 0U &&
            !tree->boxes[box].oof_height_pre_resolved &&
            tree->styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
            tree->boxes[box].style.height.unit != GRAVITY_LEN_NONE) {
            float basis_in_h = is_bb_h ? (raw_h + vc_h) : raw_h;
            const float pct_basis_h =
                (container_content_height >= 0.0F) ? container_content_height : 0.0F;
            GravityCssLength raw_cs_bh{};
            bool raw_cs_any_h = false;
            if (gravity_css_calc_size_basis(tree->styles, tree->boxes[box].dom_node,
                                            GRAVITY_CALCSIZE_SLOT_HEIGHT, &raw_cs_bh, &raw_cs_any_h) &&
                !raw_cs_any_h &&
                (raw_cs_bh.unit == GRAVITY_LEN_PX || raw_cs_bh.unit == GRAVITY_LEN_PERCENT ||
                 raw_cs_bh.unit == GRAVITY_LEN_CALC)) {
                const GravityBoxId par_b = tree->boxes[box].parent;
                const bool par_fixed_zero_h =
                    (container_content_height == 0.0F && par_b != GRAVITY_BOX_INVALID &&
                     par_b < tree->boxes.size() &&
                     tree->boxes[par_b].style.height.unit == GRAVITY_LEN_PX);
                const bool parent_indef_h =
                    (container_content_height < 0.0F) ||
                    (container_content_height == 0.0F && !has_def_h && !par_fixed_zero_h);
                constexpr float kPctEps = 1e-4F;
                const bool pct_unresolvable =
                    parent_indef_h &&
                    (raw_cs_bh.unit == GRAVITY_LEN_PERCENT ||
                     (raw_cs_bh.unit == GRAVITY_LEN_CALC &&
                      std::fabs(raw_cs_bh.percent) > kPctEps));
                if (!pct_unresolvable) {
                    basis_in_h =
                        resolve_box_prop_px(tree, box, "height", raw_cs_bh, pct_basis_h, basis_in_h);
                }
            }
            float cs_h = basis_in_h;
            if (gravity_css_eval_calc_size_slot(tree->styles, tree->boxes[box].dom_node,
                                                GRAVITY_CALCSIZE_SLOT_HEIGHT, basis_in_h,
                                                pct_basis_h, &cs_h)) {
                if (is_bb_h) cs_h = std::max(0.0F, cs_h - vc_h);
                raw_h = cs_h;
            }
        }
        const IntrinsicSizes block_intr_h{intr_border_h, intr_border_h};
        tree->boxes[box].content_box.height =
            clamp_dimension_box(tree, box, false, raw_h, eff_min_h,
                                eff_max_h, container_content_height, &block_intr_h);
        if (tree->boxes[box].has_intrinsic_hint && box_ratio > 0.0F &&
            !has_def_h && !has_definite_width && !tree->boxes[box].oof_width_pre_resolved &&
            (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
             tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE) &&
            std::fabs(tree->boxes[box].content_box.height - (cw / box_ratio)) > kFlowEps) {
            const float h_c = tree->boxes[box].content_box.height;
            const float h_ref = is_bb_h ? (h_c + vc_h) : h_c;
            float w_c = h_ref * box_ratio;
            const float hc_w = tree->boxes[box].padding.left + tree->boxes[box].padding.right +
                               tree->boxes[box].border.left + tree->boxes[box].border.right;
            if (is_bb_h) w_c = std::max(0.0F, w_c - hc_w);
            tree->boxes[box].content_box.width =
                clamp_dimension_box(tree, box, true, w_c, tree->boxes[box].style.min_width,
                                    tree->boxes[box].style.max_width, container_content_width, nullptr);
        }
        if (ex != nullptr &&
            (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_HEIGHT)) != 0U &&
            !tree->boxes[box].oof_height_pre_resolved &&
            (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) == 0U &&
            (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
             tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE) &&
            box_ratio > 0.0F) {
            const float h_c = tree->boxes[box].content_box.height;
            const float h_ref = is_bb_h ? (h_c + vc_h) : h_c;
            float w_c = h_ref * box_ratio;
            const float hc_w = tree->boxes[box].padding.left + tree->boxes[box].padding.right +
                               tree->boxes[box].border.left + tree->boxes[box].border.right;
            if (is_bb_h) w_c = std::max(0.0F, w_c - hc_w);
            tree->boxes[box].content_box.width =
                clamp_dimension_box(tree, box, true, w_c, tree->boxes[box].style.min_width,
                                    tree->boxes[box].style.max_width, container_content_width, nullptr);
        }
    }

    /* CSS Overflow 4 line-clamp / -webkit-line-clamp: collect in-flow visual line boxes
     * iteratively, clamp the container block size to line N, and record first/last baselines. */
    if (ex != nullptr && ex->line_clamp > 0U && !is_out_of_flow(tree->boxes[box])) {
        static constexpr float kLineMergeEpsPx = 0.5F;
        static constexpr float kTextAscentRatio = 0.8F;
        static constexpr float kCenterFactor = 0.5F;
        struct ClampLine {
            float start = 0.0F;
            float end = 0.0F;
            float baseline = 0.0F;
        };
        const bool is_vert_lc = is_vertical_writing_mode(ex->writing_mode);
        const bool is_vert_rl_lc = is_vertical_rl_order(ex->writing_mode);
        std::vector<ClampLine> leaf_spans;
        std::vector<GravityBoxId> stack;
        stack.reserve(16U);
        for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            stack.push_back(ch);
        }
        while (!stack.empty()) {
            const GravityBoxId cur = stack.back();
            stack.pop_back();
            if (cur == GRAVITY_BOX_INVALID || cur >= tree->boxes.size()) continue;
            const BoxRecord& cb = tree->boxes[cur];
            if (is_out_of_flow(cb) || cb.style.display == GRAVITY_DISPLAY_NONE) continue;
            const bool is_leaf_ib =
                (cb.kind == GRAVITY_BOX_INLINE_BLOCK ||
                 (cb.kind == GRAVITY_BOX_BLOCK && cb.first_child == GRAVITY_BOX_INVALID));
            const bool is_leaf_txt = (cb.kind == GRAVITY_BOX_TEXT && !cb.text.empty());
            if ((is_leaf_ib || is_leaf_txt) && cb.border_box.width > 0.0F && cb.border_box.height > 0.0F) {
                if (is_vert_lc) {
                    const float s = cb.border_box.x;
                    const float e = cb.border_box.x + cb.border_box.width;
                    leaf_spans.push_back(ClampLine{s, e, (s + e) * kCenterFactor});
                } else {
                    const float s = cb.border_box.y;
                    const float e = cb.border_box.y + cb.border_box.height;
                    const float bl = is_leaf_ib ? e : (s + cb.border_box.height * kTextAscentRatio);
                    leaf_spans.push_back(ClampLine{s, e, bl});
                }
                continue;
            }
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                stack.push_back(ch);
            }
        }
        if (!leaf_spans.empty()) {
            if (is_vert_rl_lc) {
                std::sort(leaf_spans.begin(), leaf_spans.end(),
                          [](const ClampLine& a, const ClampLine& b) noexcept {
                              return a.end > b.end;
                          });
            } else {
                std::sort(leaf_spans.begin(), leaf_spans.end(),
                          [](const ClampLine& a, const ClampLine& b) noexcept {
                              return a.start < b.start;
                          });
            }
            std::vector<ClampLine> merged;
            for (const ClampLine& lf : leaf_spans) {
                if (merged.empty()) {
                    merged.push_back(lf);
                    continue;
                }
                ClampLine& prev = merged.back();
                const bool overlaps = is_vert_rl_lc ? (lf.end > prev.start + kLineMergeEpsPx)
                                                    : (lf.start < prev.end - kLineMergeEpsPx);
                if (overlaps) {
                    prev.start = std::min(prev.start, lf.start);
                    prev.end = std::max(prev.end, lf.end);
                    prev.baseline = is_vert_lc ? ((prev.start + prev.end) * kCenterFactor)
                                               : std::max(prev.baseline, lf.baseline);
                } else {
                    merged.push_back(lf);
                }
            }
            const size_t n_clamp = static_cast<size_t>(ex->line_clamp);
            const size_t last_idx = std::min<size_t>(merged.size(), n_clamp) - 1U;
            BoxRecord& lcb = tree->boxes[box];
            float shift_x = 0.0F;
            if (merged.size() > n_clamp) {
                if (is_vert_lc) {
                    if (is_vert_rl_lc) {
                        const float old_right = lcb.content_box.x + lcb.content_box.width;
                        const float keep_w = std::max(0.0F, old_right - merged[last_idx].start);
                        shift_x = lcb.content_box.x - merged[last_idx].start;
                        if (std::fabs(shift_x) > kFlowEps) {
                            for (GravityBoxId ch = lcb.first_child; ch != GRAVITY_BOX_INVALID;
                                 ch = tree->boxes[ch].next_sibling) {
                                shift_box_subtree(tree, ch, shift_x, 0.0F);
                            }
                        }
                        lcb.content_box.width = keep_w;
                    } else {
                        lcb.content_box.width =
                            std::max(0.0F, merged[last_idx].end - lcb.content_box.x);
                    }
                } else {
                    lcb.content_box.height =
                        std::max(0.0F, merged[last_idx].end - lcb.content_box.y);
                }
            }
            lcb.border_box = GravityRect{
                lcb.content_box.x - lcb.padding.left - lcb.border.left,
                lcb.content_box.y - lcb.padding.top - lcb.border.top,
                lcb.content_box.width + lcb.padding.left + lcb.padding.right +
                    lcb.border.left + lcb.border.right,
                lcb.content_box.height + lcb.padding.top + lcb.padding.bottom +
                    lcb.border.top + lcb.border.bottom};
            lcb.line_clamp_has_baseline = true;
            if (is_vert_lc) {
                lcb.line_clamp_first_bl_offset =
                    (merged[0].baseline + shift_x) - lcb.border_box.x;
                lcb.line_clamp_last_bl_offset =
                    (merged[last_idx].baseline + shift_x) - lcb.border_box.x;
            } else {
                lcb.line_clamp_first_bl_offset = merged[0].baseline - lcb.border_box.y;
                lcb.line_clamp_last_bl_offset = merged[last_idx].baseline - lcb.border_box.y;
            }
        }
    }

    /* Apply position: relative visual offset after sizing children */
    BoxRecord& finalized = tree->boxes[box];
    if (finalized.style.position == GRAVITY_POSITION_RELATIVE) {
        float dx = 0.0F;
        float dy = 0.0F;
        const bool rtl = (finalized.style.direction == GRAVITY_DIRECTION_RTL);
        compute_relative_inset_offset(tree, box, container_content_width, container_content_height,
                                      rtl, dx, dy);
        shift_box_subtree(tree, box, dx, dy);
    }

    update_border_box_from_content(tree->boxes[box]);
    if (out_outcome != nullptr && tree->boxes[box].content_box.height > kFlowEps) {
        out_outcome->is_self_collapsing = false;
    }
    if (styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID) {
        (void)gravity_css_resolve_border_radius_px(styles, tree->boxes[box].dom_node,
                                                   tree->boxes[box].border_box.width,
                                                   &tree->boxes[box].style.border_radius);
    }
}

bool is_fieldset_element(const GravityLayoutTree* tree, GravityBoxId box) noexcept {
    if (tree == nullptr || tree->document == nullptr || box == GRAVITY_BOX_INVALID ||
        box >= tree->boxes.size()) {
        return false;
    }
    const GravityNodeId dn = tree->boxes[box].dom_node;
    if (dn == GRAVITY_NODE_INVALID) return false;
    static constexpr std::string_view kTagFieldset = "fieldset";
    const GravityAtomTable* doc_atoms = gravity_document_atoms_const(tree->document);
    if (doc_atoms == nullptr) return false;
    const GravityAtom fa = gravity_atom_lookup(doc_atoms, kTagFieldset.data(), kTagFieldset.size());
    return fa != GRAVITY_ATOM_INVALID && gravity_dom_node_local_name(tree->document, dn) == fa;
}

GravityBoxId find_fieldset_rendered_legend(const GravityLayoutTree* tree,
                                           GravityBoxId fieldset_box) noexcept {
    if (!is_fieldset_element(tree, fieldset_box)) return GRAVITY_BOX_INVALID;
    static constexpr std::string_view kTagLegend = "legend";
    const GravityAtomTable* doc_atoms = gravity_document_atoms_const(tree->document);
    if (doc_atoms == nullptr) return GRAVITY_BOX_INVALID;
    const GravityAtom la = gravity_atom_lookup(doc_atoms, kTagLegend.data(), kTagLegend.size());
    if (la == GRAVITY_ATOM_INVALID) return GRAVITY_BOX_INVALID;
    for (GravityBoxId ch = tree->boxes[fieldset_box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.dom_node != GRAVITY_NODE_INVALID &&
            gravity_dom_node_local_name(tree->document, cb.dom_node) == la &&
            !is_out_of_flow(cb) && cb.style.float_mode == GRAVITY_FLOAT_NONE) {
            return ch;
        }
    }
    return GRAVITY_BOX_INVALID;
}

bool resolve_multicol_baseline_offset(const GravityLayoutTree* tree,
                                      GravityBoxId mc_box,
                                      bool use_last,
                                      bool is_vert,
                                      bool /*from_right*/,
                                      bool mixed_uses_central,
                                      float& out_abs_pos) noexcept {
    if (tree == nullptr || mc_box == GRAVITY_BOX_INVALID || mc_box >= tree->boxes.size()) {
        return false;
    }
    auto mit = tree->multicol_projections.find(mc_box);
    if (mit == tree->multicol_projections.end() || !mit->second.active) {
        return false;
    }
    const MulticolProjection& mp = mit->second;
    if (mp.is_vert != is_vert) return false;

    auto is_spanner_id = [&](GravityBoxId id) noexcept -> bool {
        for (const GravityBoxId sp : mp.leading_spanners) {
            if (sp == id) return true;
        }
        for (const GravityBoxId sp : mp.trailing_spanners) {
            if (sp == id) return true;
        }
        return false;
    };

    auto eval_subtree_base = [&](GravityBoxId sub_id, bool want_last, bool project_cols,
                                 bool& out_ok, float& out_coord) {
        out_ok = false;
        out_coord = 0.0F;
        auto project_coord = [&](float raw_c) noexcept -> float {
            if (!project_cols) return raw_c;
            const float strip_pos = mp.is_vert
                                        ? (mp.vert_rl ? (mp.strip_origin_b - raw_c)
                                                      : (raw_c - mp.strip_origin_b))
                                        : (raw_c - mp.strip_origin_b);
            size_t page_idx = 0U;
            if (!mp.page_starts.empty()) {
                for (size_t pi = mp.page_starts.size(); pi > 0U; --pi) {
                    if (strip_pos > mp.page_starts[pi - 1U] + kFlowEps) {
                        page_idx = pi - 1U;
                        break;
                    }
                }
                const float local_b = std::max(0.0F, strip_pos - mp.page_starts[page_idx]);
                return mp.is_vert ? (mp.vert_rl ? (mp.col_start_b - local_b) : (mp.col_start_b + local_b))
                                  : (mp.col_start_b + local_b);
            }
            const float pbs = std::max(1.0F, mp.page_block_size);
            if (strip_pos > 0.0F) {
                page_idx = static_cast<size_t>(std::floor((strip_pos + kFlowEps) / pbs));
            }
            const float local_b = std::max(0.0F, strip_pos - static_cast<float>(page_idx) * pbs);
            return mp.is_vert ? (mp.vert_rl ? (mp.col_start_b - local_b) : (mp.col_start_b + local_b))
                              : (mp.col_start_b + local_b);
        };
        auto is_better = [&](float cand) noexcept -> bool {
            if (!out_ok) return true;
            return (mp.is_vert && mp.vert_rl) ? (cand < out_coord) : (cand > out_coord);
        };
        struct MCFrame {
            GravityBoxId id = GRAVITY_BOX_INVALID;
            bool ib_fb = false;
        };
        std::vector<MCFrame> stk{MCFrame{sub_id, false}};
        const size_t max_v = tree->boxes.size() * 2U;
        size_t visits = 0U;
        while (!stk.empty() && visits < max_v) {
            const MCFrame cf = stk.back();
            stk.pop_back();
            ++visits;
            const BoxRecord& cb = tree->boxes[cf.id];
            if (cf.ib_fb) {
                float raw_c = 0.0F;
                if (!mp.is_vert) {
                    raw_c = cb.border_box.y + cb.border_box.height + cb.margin.bottom;
                } else {
                    const GravityComputedStyleExt* ibx = box_ext(tree, cf.id);
                    const bool ib_cen =
                        (ibx == nullptr) ||
                        (ibx->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                         ibx->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                         ibx->writing_mode != GRAVITY_WM_SIDEWAYS_RL);
                    raw_c = ib_cen ? (cb.border_box.x + cb.border_box.width * kHalf)
                                   : ((ibx->writing_mode == GRAVITY_WM_SIDEWAYS_LR)
                                          ? (cb.border_box.x + cb.border_box.width)
                                          : cb.border_box.x);
                }
                const float proj_c = project_coord(raw_c);
                if (!want_last) {
                    out_ok = true;
                    out_coord = proj_c;
                    return;
                }
                if (is_better(proj_c)) {
                    out_ok = true;
                    out_coord = proj_c;
                }
                continue;
            }
            if (cb.kind == GRAVITY_BOX_TEXT && !cb.text.empty()) {
                if (!mp.is_vert && cb.border_box.height > 0.0F) {
                    const float line_h = std::min(cb.border_box.height,
                                                  std::max(cb.style.font_size_px, cb.style.line_height_px));
                    const float line_y = want_last ? (cb.border_box.y + cb.border_box.height - line_h)
                                                   : cb.border_box.y;
                    const float proj_c = project_coord(line_y + text_piece_ascent(cb, line_h));
                    if (!want_last) {
                        out_ok = true;
                        out_coord = proj_c;
                        return;
                    }
                    if (is_better(proj_c)) {
                        out_ok = true;
                        out_coord = proj_c;
                    }
                    continue;
                }
                if (mp.is_vert && cb.border_box.width > 0.0F) {
                    const GravityComputedStyleExt* bex = box_ext(tree, cf.id);
                    const float line_w = std::min(cb.border_box.width,
                                                  std::max(cb.style.font_size_px, cb.style.line_height_px));
                    const bool rl_blk = (bex != nullptr && is_vertical_rl_order(bex->writing_mode));
                    const bool pick_r = (rl_blk != want_last);
                    const float line_x = pick_r ? (cb.border_box.x + cb.border_box.width - line_w)
                                                : cb.border_box.x;
                    float base_x = line_x + line_w * kHalf;
                    if (bex != nullptr &&
                        (bex->text_orientation == GRAVITY_TEXT_ORIENT_SIDEWAYS ||
                         bex->writing_mode == GRAVITY_WM_SIDEWAYS_LR ||
                         bex->writing_mode == GRAVITY_WM_SIDEWAYS_RL ||
                         (!mixed_uses_central && bex->text_orientation != GRAVITY_TEXT_ORIENT_UPRIGHT))) {
                        const float half_lead = (line_w - cb.style.font_size_px) * kHalf;
                        const float raw_asc = cb.style.font_size_px *
                                              (static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                                               static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN));
                        const float asc = half_lead + std::round(raw_asc);
                        base_x = (bex->writing_mode == GRAVITY_WM_SIDEWAYS_LR) ? (line_x + asc)
                                                                               : (line_x + line_w - asc);
                    }
                    const float proj_c = project_coord(base_x);
                    if (!want_last) {
                        out_ok = true;
                        out_coord = proj_c;
                        return;
                    }
                    if (is_better(proj_c)) {
                        out_ok = true;
                        out_coord = proj_c;
                    }
                    continue;
                }
            }
            if (cb.kind == GRAVITY_BOX_INLINE_BLOCK && cf.id != sub_id) {
                const bool is_br_el = (cb.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
                                       gravity_dom_node_local_name(tree->document, cb.dom_node) == GRAVITY_ATOM_BR);
                if (!is_br_el) {
                    const float proj_fb_c = [&]() noexcept -> float {
                        if (!mp.is_vert) {
                            return project_coord(cb.border_box.y + cb.border_box.height + cb.margin.bottom);
                        }
                        return project_coord(cb.border_box.x + cb.border_box.width * kHalf);
                    }();
                    if (cb.first_child == GRAVITY_BOX_INVALID) {
                        if (!want_last) {
                            out_ok = true;
                            out_coord = proj_fb_c;
                            return;
                        }
                        if (is_better(proj_fb_c)) {
                            out_ok = true;
                            out_coord = proj_fb_c;
                        }
                        continue;
                    }
                    stk.push_back(MCFrame{cf.id, true});
                }
            }
            std::vector<GravityBoxId> chs;
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cch = tree->boxes[ch];
                if (is_out_of_flow(cch) || cch.style.float_mode != GRAVITY_FLOAT_NONE) continue;
                if (cf.id == mc_box && is_spanner_id(ch)) continue;
                chs.push_back(ch);
            }
            for (size_t i = chs.size(); i > 0U; --i) {
                stk.push_back(MCFrame{chs[i - 1U], false});
            }
        }
    };

    if (!use_last) {
        for (const GravityBoxId sp : mp.leading_spanners) {
            bool ok = false;
            float c = 0.0F;
            eval_subtree_base(sp, false, false, ok, c);
            if (ok) {
                out_abs_pos = c;
                return true;
            }
        }
        bool cok = false;
        float cc = 0.0F;
        eval_subtree_base(mc_box, false, true, cok, cc);
        if (cok) {
            out_abs_pos = cc;
            return true;
        }
        for (const GravityBoxId sp : mp.trailing_spanners) {
            bool ok = false;
            float c = 0.0F;
            eval_subtree_base(sp, false, false, ok, c);
            if (ok) {
                out_abs_pos = c;
                return true;
            }
        }
    } else {
        for (size_t i = mp.trailing_spanners.size(); i > 0U; --i) {
            bool ok = false;
            float c = 0.0F;
            eval_subtree_base(mp.trailing_spanners[i - 1U], true, false, ok, c);
            if (ok) {
                out_abs_pos = c;
                return true;
            }
        }
        bool cok = false;
        float cc = 0.0F;
        eval_subtree_base(mc_box, true, true, cok, cc);
        if (cok) {
            out_abs_pos = cc;
            return true;
        }
        for (size_t i = mp.leading_spanners.size(); i > 0U; --i) {
            bool ok = false;
            float c = 0.0F;
            eval_subtree_base(mp.leading_spanners[i - 1U], true, false, ok, c);
            if (ok) {
                out_abs_pos = c;
                return true;
            }
        }
    }
    return false;
}

void select_container_baseline_children(const GravityLayoutTree* tree,
                                        const BoxRecord& b,
                                        bool vertical_cross_axis,
                                        bool want_last,
                                        std::vector<GravityBoxId>& out_children,
                                        bool& out_child_last) noexcept {
    out_children.clear();
    out_child_last = want_last;
    static constexpr std::string_view kTagFieldset = "fieldset";
    static constexpr std::string_view kTagLegend = "legend";
    const GravityAtomTable* doc_atoms =
        (tree->document != nullptr) ? gravity_document_atoms_const(tree->document) : nullptr;
    const GravityAtom fieldset_atom =
        (doc_atoms != nullptr) ? gravity_atom_lookup(doc_atoms, kTagFieldset.data(), kTagFieldset.size())
                               : GRAVITY_ATOM_INVALID;
    const GravityAtom legend_atom =
        (doc_atoms != nullptr) ? gravity_atom_lookup(doc_atoms, kTagLegend.data(), kTagLegend.size())
                               : GRAVITY_ATOM_INVALID;
    const bool is_table_box = (b.kind == GRAVITY_BOX_TABLE);
    const bool is_fieldset_el =
        (b.dom_node != GRAVITY_NODE_INVALID && fieldset_atom != GRAVITY_ATOM_INVALID &&
         gravity_dom_node_local_name(tree->document, b.dom_node) == fieldset_atom);
    for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (is_out_of_flow(cb) || cb.style.float_mode != GRAVITY_FLOAT_NONE) continue;
        if (is_table_box && cb.style.display == GRAVITY_DISPLAY_TABLE_CAPTION) continue;
        if (is_fieldset_el && cb.dom_node != GRAVITY_NODE_INVALID && legend_atom != GRAVITY_ATOM_INVALID &&
            gravity_dom_node_local_name(tree->document, cb.dom_node) == legend_atom) {
            continue;
        }
        out_children.push_back(ch);
    }
    if (out_children.empty()) return;

    auto prioritize_baseline = [&](bool want_end_pop) {
        const GravityBoxId b_id = static_cast<GravityBoxId>(&b - tree->boxes.data());
        const GravityComputedStyleExt* bex = box_ext(tree, b_id);
        std::vector<GravityBoxId> baseline_ch;
        std::vector<GravityBoxId> other_ch;
        for (const GravityBoxId ch : out_children) {
            const BoxRecord& cb = tree->boxes[ch];
            const GravityComputedStyleExt* cex = box_ext(tree, ch);
            const GravityCssAlign ca = cb.style.has_align_self ? cb.style.align_self : b.style.align_items;
            const uint8_t cfl = cb.style.has_align_self
                                    ? (cex != nullptr ? cex->align_self_flags : 0U)
                                    : (bex != nullptr ? bex->align_items_flags : 0U);
            const bool item_is_last = ((cfl & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
            /* CSS Grid L1 §10.6 / Flexbox L1 §9.2: flex containers prioritize all baseline-aligned
             * items; in grid containers, first-baseline search skips items that explicitly override
             * `align-self: last baseline` while spanning past the first row (they belong to their
             * ending row's baseline). Single-row items and container-level `align-items` stay eligible. */
            const bool grid_mismatch =
                (b.kind == GRAVITY_BOX_GRID) && !want_end_pop && item_is_last &&
                cb.style.has_align_self && cb.is_visual_last_flex_line;
            if (ca == GRAVITY_ALIGN_BASELINE && !grid_mismatch) {
                baseline_ch.push_back(ch);
            } else {
                other_ch.push_back(ch);
            }
        }
        if (baseline_ch.empty()) return;
        out_children.clear();
        if (want_end_pop) {
            out_children.insert(out_children.end(), other_ch.begin(), other_ch.end());
            out_children.insert(out_children.end(), baseline_ch.begin(), baseline_ch.end());
        } else {
            out_children.insert(out_children.end(), baseline_ch.begin(), baseline_ch.end());
            out_children.insert(out_children.end(), other_ch.begin(), other_ch.end());
        }
    };

    if (b.kind == GRAVITY_BOX_GRID) {
        std::vector<GravityBoxId> row_children;
        for (const GravityBoxId ch : out_children) {
            const BoxRecord& cb = tree->boxes[ch];
            if (want_last ? cb.is_visual_last_flex_line : cb.is_visual_first_flex_line) {
                row_children.push_back(ch);
            }
        }
        if (!row_children.empty()) out_children.swap(row_children);
        std::stable_sort(out_children.begin(), out_children.end(), [&](GravityBoxId ca, GravityBoxId cb) {
            const BoxRecord& ba = tree->boxes[ca];
            const BoxRecord& bb = tree->boxes[cb];
            return vertical_cross_axis ? (ba.border_box.y < bb.border_box.y)
                                       : (ba.border_box.x < bb.border_box.x);
        });
        prioritize_baseline(out_child_last);
        return;
    }

    if (b.kind == GRAVITY_BOX_FLEX) {
        const GravityBoxId b_id = static_cast<GravityBoxId>(&b - tree->boxes.data());
        const GravityComputedStyleExt* bex = box_ext(tree, b_id);
        const bool b_vert = (bex != nullptr && is_vertical_writing_mode(bex->writing_mode));
        const bool raw_row = (b.style.flex_direction == GRAVITY_FLEX_ROW ||
                              b.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
        const bool items_inline_horiz = (raw_row != b_vert);
        std::vector<GravityBoxId> line_children;
        line_children.reserve(out_children.size());
        for (const GravityBoxId ch : out_children) {
            const BoxRecord& cb = tree->boxes[ch];
            if (want_last ? cb.is_visual_last_flex_line : cb.is_visual_first_flex_line) {
                line_children.push_back(ch);
            }
        }
        if (!line_children.empty()) out_children.swap(line_children);
        std::stable_sort(out_children.begin(), out_children.end(), [&](GravityBoxId ca, GravityBoxId cb) noexcept {
            return tree->boxes[ca].style.order < tree->boxes[cb].style.order;
        });
        if (b.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE ||
            b.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE) {
            std::reverse(out_children.begin(), out_children.end());
        }
        if (items_inline_horiz == !vertical_cross_axis) {
            prioritize_baseline(out_child_last);
        }
        return;
    }

    auto has_non_base_va = [&](GravityBoxId id) noexcept -> bool {
        const GravityComputedStyleExt* ex = box_ext(tree, id);
        return ex != nullptr && (ex->vertical_align == 1U || ex->vertical_align == 2U || ex->vertical_align == 3U);
    };
    if (is_table_box) {
        std::vector<GravityBoxId> thead_rows;
        std::vector<GravityBoxId> tbody_rows;
        std::vector<GravityBoxId> tfoot_rows;
        auto push_row_box = [&](GravityBoxId r_id, std::vector<GravityBoxId>& dst) {
            if (r_id != GRAVITY_BOX_INVALID && tree->boxes[r_id].style.visibility != GRAVITY_VISIBILITY_COLLAPSE) {
                dst.push_back(r_id);
            }
        };
        for (const GravityBoxId ch : out_children) {
            const BoxRecord& cb = tree->boxes[ch];
            if (cb.style.visibility == GRAVITY_VISIBILITY_COLLAPSE) continue;
            if (cb.style.display == GRAVITY_DISPLAY_TABLE_ROW) {
                push_row_box(ch, tbody_rows);
            } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
                       cb.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                       cb.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP) {
                std::vector<GravityBoxId>& target_vec =
                    (cb.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP)
                        ? thead_rows
                        : ((cb.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP) ? tfoot_rows : tbody_rows);
                for (GravityBoxId gc = cb.first_child; gc != GRAVITY_BOX_INVALID;
                     gc = tree->boxes[gc].next_sibling) {
                    const BoxRecord& gcb = tree->boxes[gc];
                    if (gcb.style.display == GRAVITY_DISPLAY_TABLE_ROW) {
                        push_row_box(gc, target_vec);
                    }
                }
            }
        }
        out_children.clear();
        out_child_last = false;
        if (want_last) {
            if (!tfoot_rows.empty()) out_children.push_back(tfoot_rows.back());
            else if (!tbody_rows.empty()) out_children.push_back(tbody_rows.back());
            else if (!thead_rows.empty()) out_children.push_back(thead_rows.back());
        } else {
            if (!thead_rows.empty()) out_children.push_back(thead_rows.front());
            else if (!tbody_rows.empty()) out_children.push_back(tbody_rows.front());
            else if (!tfoot_rows.empty()) out_children.push_back(tfoot_rows.front());
        }
        return;
    }
    if (b.kind == GRAVITY_BOX_TABLE_ROW) {
        std::vector<GravityBoxId> base_cells;
        for (const GravityBoxId ch : out_children) {
            if (!has_non_base_va(ch)) base_cells.push_back(ch);
        }
        out_children.swap(base_cells);
        return;
    }
    std::stable_sort(out_children.begin(), out_children.end(), [&](GravityBoxId ca, GravityBoxId cb) noexcept {
        const bool a_nb = has_non_base_va(ca);
        const bool b_nb = has_non_base_va(cb);
        if (a_nb == b_nb) return false;
        return out_child_last ? (a_nb && !b_nb) : (!a_nb && b_nb);
    });
}

float compute_box_baseline_offset(const GravityLayoutTree* tree,
                                  GravityBoxId box,
                                  bool use_last_line,
                                  bool* out_has_baseline,
                                  bool use_central_baseline,
                                  bool margin_bottom_fallback) noexcept {
    if (out_has_baseline != nullptr) *out_has_baseline = false;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) return 0.0F;
    const BoxRecord& root = tree->boxes[box];
    const float root_y = root.border_box.y;
    const float border_bottom = root.border_box.height;
    const float fallback_bottom = margin_bottom_fallback ? (border_bottom + root.margin.bottom) : border_bottom;
    const float syn_fallback = use_central_baseline ? (border_bottom * 0.5F) : fallback_bottom;
    if (root.line_clamp_has_baseline && !use_central_baseline) {
        if (out_has_baseline != nullptr) *out_has_baseline = true;
        return use_last_line ? root.line_clamp_last_bl_offset : root.line_clamp_first_bl_offset;
    }
    const GravityComputedStyleExt* rex = box_ext(tree, box);
    if (rex != nullptr && is_vertical_writing_mode(rex->writing_mode)) {
        const GravityComputedStyleExt* pex =
            (root.parent != GRAVITY_BOX_INVALID) ? box_ext(tree, root.parent) : nullptr;
        if (pex == nullptr || !is_vertical_writing_mode(pex->writing_mode) || use_central_baseline) {
            return syn_fallback;
        }
    }
    if (margin_bottom_fallback && root.kind == GRAVITY_BOX_INLINE_BLOCK &&
        (root.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
         (rex != nullptr && rex->overflow_y != GRAVITY_OVERFLOW_VISIBLE))) {
        return fallback_bottom;
    }

    auto is_y_scroll_container = [&](const BoxRecord& bx, GravityBoxId id) noexcept -> bool {
        const GravityComputedStyleExt* ex = box_ext(tree, id);
        const GravityCssOverflow oy = (ex != nullptr && ex->overflow_y != GRAVITY_OVERFLOW_VISIBLE)
                                          ? ex->overflow_y
                                          : bx.style.overflow_y;
        return oy != GRAVITY_OVERFLOW_VISIBLE && oy != GRAVITY_OVERFLOW_CLIP;
    };

    static constexpr float kUnboundedBaselineLimit = 1e20F;
    struct Frame {
        GravityBoxId id = GRAVITY_BOX_INVALID;
        bool last_mode = false;
        bool is_ib_fallback = false;
        bool is_row_fallback = false;
        float clamp_min_abs = -kUnboundedBaselineLimit;
        float clamp_max_abs = kUnboundedBaselineLimit;
    };
    float init_min = -kUnboundedBaselineLimit;
    float init_max = kUnboundedBaselineLimit;
    if (is_y_scroll_container(root, box)) {
        init_min = root_y;
        init_max = root_y + border_bottom;
    }
    std::vector<Frame> stack;
    stack.push_back(Frame{box, use_last_line, false, false, init_min, init_max});
    const size_t max_visits = tree->boxes.size() * 2U;
    size_t visits = 0U;
    while (!stack.empty() && visits < max_visits) {
        const Frame cur = stack.back();
        stack.pop_back();
        ++visits;
        const BoxRecord& b = tree->boxes[cur.id];
        if (cur.is_row_fallback) {
            bool any_base_cell = false;
            bool any_cell_cb = false;
            float max_base_bot = b.border_box.y;
            float max_all_bot = b.border_box.y;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cell = tree->boxes[ch];
                if (is_out_of_flow(cell)) continue;
                const float raw_c_bot = cell.content_box.y + cell.content_box.height;
                static constexpr float kRowSpanOverflowTol = 0.5F;
                const float row_bot_lim =
                    b.border_box.y + b.border_box.height - cell.border.bottom - cell.padding.bottom;
                const float c_bot =
                    (cell.border_box.y + cell.border_box.height >
                         b.border_box.y + b.border_box.height + kRowSpanOverflowTol &&
                     row_bot_lim >= cell.content_box.y)
                        ? std::min(raw_c_bot, row_bot_lim)
                        : raw_c_bot;
                any_cell_cb = true;
                max_all_bot = std::max(max_all_bot, c_bot);
                const GravityComputedStyleExt* cex = box_ext(tree, ch);
                if (cex != nullptr && (cex->vertical_align == 1U || cex->vertical_align == 2U || cex->vertical_align == 3U)) {
                    continue;
                }
                any_base_cell = true;
                max_base_bot = std::max(max_base_bot, c_bot);
            }
            if (any_base_cell || any_cell_cb) {
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return std::max(0.0F, (any_base_cell ? max_base_bot : max_all_bot) - root_y);
            }
            continue;
        }
        if (cur.id != box && b.kind == GRAVITY_BOX_TABLE) {
            if ((b.dom_node == GRAVITY_NODE_INVALID || b.style.display == GRAVITY_DISPLAY_TABLE) &&
                !(root.kind == GRAVITY_BOX_TABLE_CELL && root.dom_node == GRAVITY_NODE_INVALID &&
                  b.dom_node == GRAVITY_NODE_INVALID)) {
                continue;
            }
        }
        if (cur.id != box && b.kind == GRAVITY_BOX_TABLE_ROW) {
            bool has_any_cell = false;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                if (!is_out_of_flow(tree->boxes[ch])) {
                    has_any_cell = true;
                    break;
                }
            }
            if (!has_any_cell) {
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return b.border_box.y - root_y;
            }
        }
        const float eff_min = is_y_scroll_container(b, cur.id)
                                  ? std::max(cur.clamp_min_abs, b.border_box.y)
                                  : cur.clamp_min_abs;
        const float eff_max = is_y_scroll_container(b, cur.id)
                                  ? std::min(cur.clamp_max_abs, b.border_box.y + b.border_box.height)
                                  : cur.clamp_max_abs;
        if (cur.is_ib_fallback) {
            /* CSS 2.2 §10.8.1: inline-block with no in-flow line boxes uses bottom margin edge;
             * CSS Grid L1 §10.6 / Flexbox L1 §9.2 / CSS Align L3 §9.2: synthesized grid/flex-item
             * baseline uses border box. */
            const bool is_grid_or_flex_item =
                (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
                 (tree->boxes[b.parent].kind == GRAVITY_BOX_GRID ||
                  tree->boxes[b.parent].kind == GRAVITY_BOX_FLEX) &&
                 b.kind != GRAVITY_BOX_INLINE_BLOCK);
            const float mb = is_grid_or_flex_item ? 0.0F : b.margin.bottom;
            const float abs_y = std::clamp(b.border_box.y + b.border_box.height + mb,
                                           cur.clamp_min_abs, cur.clamp_max_abs);
            if (out_has_baseline != nullptr) *out_has_baseline = true;
            return abs_y - root_y;
        }
        {
            float mc_abs_y = 0.0F;
            if (resolve_multicol_baseline_offset(tree, cur.id, cur.last_mode, false, false, true,
                                                 mc_abs_y)) {
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return std::clamp(mc_abs_y, eff_min, eff_max) - root_y;
            }
        }
        if (b.kind == GRAVITY_BOX_TEXT) {
            if (b.border_box.height > 0.0F && !b.text.empty()) {
                const float line_h = std::min(b.border_box.height,
                                              std::max(b.style.font_size_px, b.style.line_height_px));
                const float line_y = cur.last_mode ? (b.border_box.y + b.border_box.height - line_h)
                                                   : b.border_box.y;
                const float abs_base = std::clamp(line_y + text_piece_ascent(b, line_h), eff_min, eff_max);
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return abs_base - root_y;
            }
            continue;
        }
        if (cur.id != box && b.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
            gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BR) {
            /* CSS 2.2 §10.8.1 / CSS Inline L3: a leading <br> establishes an empty
             * first line box whose baseline contributes to first-baseline alignment. */
            if (!cur.last_mode && b.parent != GRAVITY_BOX_INVALID &&
                b.parent < tree->boxes.size() && tree->boxes[b.parent].first_child == cur.id) {
                const BoxRecord& pb = tree->boxes[b.parent];
                const float br_lh = std::max(b.style.font_size_px, b.style.line_height_px);
                const float line_y = (b.border_box.y > pb.content_box.y) ? b.border_box.y : pb.content_box.y;
                const float abs_y = std::clamp(line_y + text_piece_ascent(b, br_lh), eff_min, eff_max);
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return abs_y - root_y;
            }
            continue;
        }
        if (b.kind == GRAVITY_BOX_INLINE_BLOCK && cur.id != box) {
            const bool is_br_el = (b.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
                                   gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BR);
            if (!is_br_el) {
                const GravityComputedStyleExt* ex = box_ext(tree, cur.id);
                const uint8_t valign = (ex != nullptr) ? ex->vertical_align : 0U;
                const BoxRecord* par_b =
                    (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size())
                        ? &tree->boxes[b.parent]
                        : nullptr;
                if ((valign == 1U || valign == 4U) && par_b != nullptr &&
                    par_b->style.font_size_px <= kFlowEps &&
                    b.first_child == GRAVITY_BOX_INVALID) {
                    const float abs_y = std::clamp(b.border_box.y - b.margin.top, eff_min, eff_max);
                    if (out_has_baseline != nullptr) *out_has_baseline = true;
                    return abs_y - root_y;
                }
                if (b.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
                    (ex != nullptr && ex->overflow_y != GRAVITY_OVERFLOW_VISIBLE)) {
                    const float abs_y =
                        std::clamp(b.border_box.y + b.border_box.height + b.margin.bottom, eff_min, eff_max);
                    if (out_has_baseline != nullptr) *out_has_baseline = true;
                    return abs_y - root_y;
                }
                stack.push_back(Frame{cur.id, true, true, false, eff_min, eff_max});
            }
        }
        std::vector<GravityBoxId> children;
        bool child_last = cur.last_mode;
        select_container_baseline_children(tree, b, false, cur.last_mode, children, child_last);
        if (cur.id != box && b.kind == GRAVITY_BOX_TABLE_ROW) {
            stack.push_back(Frame{cur.id, cur.last_mode, false, true, eff_min, eff_max});
        }
        if (children.empty()) continue;
        if (b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_FLEX) {
            const GravityBoxId fb_item = child_last ? children.back() : children.front();
            stack.push_back(Frame{fb_item, child_last, true, false, eff_min, eff_max});
        }
        if (child_last) {
            for (const GravityBoxId ch : children) stack.push_back(Frame{ch, true, false, false, eff_min, eff_max});
        } else {
            for (size_t ci = children.size(); ci > 0U; --ci) {
                stack.push_back(Frame{children[ci - 1U], false, false, false, eff_min, eff_max});
            }
        }
    }
    if (is_y_scroll_container(root, box)) {
        return std::clamp(syn_fallback, 0.0F, border_bottom);
    }
    return syn_fallback;
}

void compute_relative_inset_offset(const GravityLayoutTree* tree,
                                   GravityBoxId box,
                                   float container_content_width,
                                   float container_content_height,
                                   bool container_is_rtl,
                                   float& out_dx,
                                   float& out_dy) noexcept {
    out_dx = 0.0F;
    out_dy = 0.0F;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID) return;
    const BoxRecord& b = tree->boxes[box];
    if (b.style.position != GRAVITY_POSITION_RELATIVE) return;
    const bool has_left = (b.style.inset.left.unit != GRAVITY_LEN_AUTO);
    const bool has_right = (b.style.inset.right.unit != GRAVITY_LEN_AUTO);
    if (has_left && has_right) {
        if (container_is_rtl) {
            out_dx = -resolve_box_prop_px(tree, box, "right", b.style.inset.right,
                                          container_content_width, 0.0F);
        } else {
            out_dx = resolve_box_prop_px(tree, box, "left", b.style.inset.left,
                                         container_content_width, 0.0F);
        }
    } else if (has_left) {
        out_dx = resolve_box_prop_px(tree, box, "left", b.style.inset.left,
                                     container_content_width, 0.0F);
    } else if (has_right) {
        out_dx = -resolve_box_prop_px(tree, box, "right", b.style.inset.right,
                                      container_content_width, 0.0F);
    }
    const bool definite_cb_h = relative_cb_has_definite_height(tree, box, container_content_height);
    auto inset_has_pct = [](GravityCssLength l) noexcept -> bool {
        return l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC;
    };
    if (b.style.inset.top.unit != GRAVITY_LEN_AUTO) {
        out_dy = (!definite_cb_h && inset_has_pct(b.style.inset.top))
                     ? 0.0F
                     : resolve_box_prop_px(tree, box, "top", b.style.inset.top,
                                           container_content_height, 0.0F);
    } else if (b.style.inset.bottom.unit != GRAVITY_LEN_AUTO) {
        out_dy = (!definite_cb_h && inset_has_pct(b.style.inset.bottom))
                     ? 0.0F
                     : -resolve_box_prop_px(tree, box, "bottom", b.style.inset.bottom,
                                            container_content_height, 0.0F);
    }
}

} /* namespace gravity::layout_internal */
