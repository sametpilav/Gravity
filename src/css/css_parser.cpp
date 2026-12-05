#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <cstdlib>
#include <new>

namespace gravity::css_internal {
namespace {

std::string serialize_tokens(const std::vector<Token>& tokens, size_t start, size_t end) {
    std::string out;
    for (size_t i = start; i < end; ++i) {
        const Token& t = tokens[i];
        switch (t.kind) {
            case TokenKind::Function:
                out.append(t.text);
                out.push_back('(');
                break;
            case TokenKind::Hash:
                out.push_back('#');
                out.append(t.text);
                break;
            case TokenKind::AtKeyword:
                out.push_back('@');
                out.append(t.text);
                break;
            case TokenKind::String:
                out.push_back('"');
                out.append(t.text);
                out.push_back('"');
                break;
            case TokenKind::Percentage:
                out.append(t.text);
                out.push_back('%');
                break;
            case TokenKind::Dimension:
                out.append(t.text);
                out.append(t.unit);
                break;
            case TokenKind::Whitespace:
                if (!out.empty() && out.back() != ' ') {
                    out.push_back(' ');
                }
                break;
            default:
                out.append(t.text);
                break;
        }
    }
    return trim_ascii_ws(out);
}

size_t find_matching_curly(const std::vector<Token>& tokens, size_t open_curly_idx) {
    size_t depth = 0U;
    for (size_t i = open_curly_idx; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::LeftCurly) {
            ++depth;
        } else if (tokens[i].kind == TokenKind::RightCurly) {
            if (depth <= 1U) {
                return i;
            }
            --depth;
        } else if (tokens[i].kind == TokenKind::Eof) {
            return i;
        }
    }
    return tokens.size();
}

uint32_t find_or_register_layer(std::vector<std::string>& layer_order, std::string_view name) {
    if (name.empty()) {
        return UINT32_MAX;
    }
    for (size_t i = 0U; i < layer_order.size(); ++i) {
        if (layer_order[i] == name) {
            return static_cast<uint32_t>(i);
        }
    }
    layer_order.emplace_back(name);
    return static_cast<uint32_t>(layer_order.size() - 1U);
}

void parse_keyframes_block(const std::vector<Token>& tokens,
                           size_t start,
                           size_t end,
                           std::string_view anim_name,
                           std::vector<KeyframeRule>& out_keyframes) {
    if (anim_name.empty()) return;
    KeyframeRule rule;
    rule.name = std::string(anim_name);
    size_t i = start;
    while (i < end && rule.stops.size() < GRAVITY_CSS_MAX_ANIM_KEYFRAMES) {
        while (i < end &&
               (tokens[i].kind == TokenKind::Whitespace || tokens[i].kind == TokenKind::Semicolon)) {
            ++i;
        }
        if (i >= end) break;
        size_t lcurly = i;
        while (lcurly < end && tokens[lcurly].kind != TokenKind::LeftCurly) ++lcurly;
        if (lcurly >= end) break;
        const size_t rcurly = find_matching_curly(tokens, lcurly);

        std::vector<float> offsets;
        for (size_t k = i; k < lcurly; ++k) {
            if (tokens[k].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(tokens[k].text);
                if (kw == "from") offsets.push_back(0.0F);
                else if (kw == "to") offsets.push_back(1.0F);
            } else if (tokens[k].kind == TokenKind::Percentage) {
                const float p = static_cast<float>(tokens[k].number_value / 100.0);
                offsets.push_back(p < 0.0F ? 0.0F : (p > 1.0F ? 1.0F : p));
            }
        }
        if (!offsets.empty()) {
            std::vector<Token> decl_tokens(tokens.begin() + static_cast<ptrdiff_t>(lcurly + 1U),
                                           tokens.begin() + static_cast<ptrdiff_t>(rcurly));
            decl_tokens.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
            std::vector<Declaration> decls;
            parse_declaration_tokens(decl_tokens, decls);
            for (const float off : offsets) {
                KeyframeStop ks;
                ks.offset = off;
                ks.declarations = decls;
                rule.stops.push_back(std::move(ks));
            }
        }
        i = (rcurly < end) ? (rcurly + 1U) : end;
    }
    if (!rule.stops.empty()) {
        out_keyframes.push_back(std::move(rule));
    }
}

void parse_stylesheet_range(const std::vector<Token>& tokens,
                            size_t start,
                            size_t end,
                            GravityCssOrigin origin,
                            std::string_view active_media,
                            std::string_view active_layer,
                            std::vector<std::string>& layer_order,
                            std::vector<StyleRule>& out_rules,
                            std::vector<KeyframeRule>& out_keyframes,
                            std::vector<std::string>& out_imports) {
    size_t i = start;
    while (i < end) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Cdo ||
            t.kind == TokenKind::Cdc || t.kind == TokenKind::Semicolon) {
            ++i;
            continue;
        }
        if (t.kind == TokenKind::Eof) {
            break;
        }
        if (t.kind == TokenKind::AtKeyword) {
            const std::string kw = ascii_lower(t.text);
            size_t j = i + 1U;
            size_t brace_depth = 0U;
            while (j < end && tokens[j].kind != TokenKind::Eof) {
                if (tokens[j].kind == TokenKind::LeftParen) ++brace_depth;
                else if (tokens[j].kind == TokenKind::RightParen && brace_depth > 0U) --brace_depth;
                else if (brace_depth == 0U &&
                         (tokens[j].kind == TokenKind::LeftCurly || tokens[j].kind == TokenKind::Semicolon)) {
                    break;
                }
                ++j;
            }
            if (j < end && tokens[j].kind == TokenKind::LeftCurly) {
                const size_t close_idx = find_matching_curly(tokens, j);
                const std::string prelude = serialize_tokens(tokens, i + 1U, j);
                if (kw == "media") {
                    parse_stylesheet_range(tokens, j + 1U, close_idx, origin, prelude, active_layer,
                                           layer_order, out_rules, out_keyframes, out_imports);
                } else if (kw == "layer") {
                    const uint32_t r = find_or_register_layer(layer_order, prelude);
                    (void)r;
                    parse_stylesheet_range(tokens, j + 1U, close_idx, origin, active_media,
                                           prelude.empty() ? "__anon" : prelude, layer_order,
                                           out_rules, out_keyframes, out_imports);
                } else if (kw == "supports") {
                    parse_stylesheet_range(tokens, j + 1U, close_idx, origin, active_media, active_layer,
                                           layer_order, out_rules, out_keyframes, out_imports);
                } else if (kw == "keyframes" || kw == "-webkit-keyframes") {
                    parse_keyframes_block(tokens, j + 1U, close_idx, prelude, out_keyframes);
                }
                i = (close_idx < end) ? (close_idx + 1U) : end;
            } else {
                if (kw == "layer") {
                    std::string cur;
                    for (size_t k = i + 1U; k < j; ++k) {
                        if (tokens[k].kind == TokenKind::Ident) {
                            cur = tokens[k].text;
                            find_or_register_layer(layer_order, cur);
                        }
                    }
                } else if (kw == "import") {
                    for (size_t k = i + 1U; k < j; ++k) {
                        if ((tokens[k].kind == TokenKind::String || tokens[k].kind == TokenKind::Url) &&
                            !tokens[k].text.empty()) {
                            out_imports.push_back(tokens[k].text);
                            break;
                        }
                    }
                }
                i = (j < end) ? (j + 1U) : end;
            }
            continue;
        }

        /* Qualified style rule: prelude '{' declarations '}' */
        size_t j = i;
        while (j < end && tokens[j].kind != TokenKind::LeftCurly &&
               tokens[j].kind != TokenKind::Eof) {
            ++j;
        }
        if (j >= end || tokens[j].kind != TokenKind::LeftCurly) {
            break;
        }
        const size_t close_idx = find_matching_curly(tokens, j);

        std::vector<Token> sel_tokens(tokens.begin() + static_cast<ptrdiff_t>(i),
                                      tokens.begin() + static_cast<ptrdiff_t>(j));
        sel_tokens.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});

        std::vector<ComplexSelector> sels;
        if (parse_selector_list_from_tokens(sel_tokens, GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH, sels) &&
            !sels.empty()) {
            std::vector<Token> decl_tokens(tokens.begin() + static_cast<ptrdiff_t>(j + 1U),
                                           tokens.begin() + static_cast<ptrdiff_t>(close_idx));
            decl_tokens.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});

            StyleRule rule;
            rule.selectors = std::move(sels);
            parse_declaration_tokens(decl_tokens, rule.declarations);
            rule.media_query = std::string(active_media);
            rule.layer_name = std::string(active_layer);
            rule.layer_rank = active_layer.empty()
                                  ? UINT32_MAX
                                  : find_or_register_layer(layer_order, active_layer);
            rule.source_order = static_cast<uint32_t>(out_rules.size());
            rule.origin = origin;
            out_rules.push_back(std::move(rule));
        }
        i = (close_idx < end) ? (close_idx + 1U) : end;
    }
}

bool parse_length_condition_px(std::string_view val, float& out_px) noexcept {
    const std::string trimmed = ascii_lower(trim_ascii_ws(val));
    if (trimmed.empty()) {
        return false;
    }
    char* endptr = nullptr;
    const double v = std::strtod(trimmed.c_str(), &endptr);
    if (endptr == trimmed.c_str()) {
        return false;
    }
    const std::string_view unit(endptr);
    if (unit == "px" || unit.empty()) {
        out_px = static_cast<float>(v);
        return true;
    }
    if (unit == "em" || unit == "rem") {
        out_px = static_cast<float>(v * static_cast<double>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX));
        return true;
    }
    return false;
}

} /* namespace */

void parse_declaration_tokens(const std::vector<Token>& tokens,
                              std::vector<Declaration>& out_decls) {
    out_decls.clear();
    size_t i = 0U;
    while (i < tokens.size() && tokens[i].kind != TokenKind::Eof) {
        while (i < tokens.size() &&
               (tokens[i].kind == TokenKind::Whitespace || tokens[i].kind == TokenKind::Semicolon)) {
            ++i;
        }
        if (i >= tokens.size() || tokens[i].kind == TokenKind::Eof) {
            break;
        }
        size_t semi = i;
        size_t paren_depth = 0U;
        while (semi < tokens.size() && tokens[semi].kind != TokenKind::Eof) {
            if (tokens[semi].kind == TokenKind::LeftParen ||
                tokens[semi].kind == TokenKind::Function) {
                ++paren_depth;
            } else if (tokens[semi].kind == TokenKind::RightParen && paren_depth > 0U) {
                --paren_depth;
            } else if (paren_depth == 0U && tokens[semi].kind == TokenKind::Semicolon) {
                break;
            }
            ++semi;
        }

        if (tokens[i].kind == TokenKind::Ident) {
            const std::string prop_name =
                tokens[i].text.starts_with("--") ? tokens[i].text : ascii_lower(tokens[i].text);
            size_t k = i + 1U;
            while (k < semi && tokens[k].kind == TokenKind::Whitespace) {
                ++k;
            }
            if (k < semi && tokens[k].kind == TokenKind::Colon) {
                size_t val_start = k + 1U;
                while (val_start < semi && tokens[val_start].kind == TokenKind::Whitespace) {
                    ++val_start;
                }
                size_t val_end = semi;
                while (val_end > val_start && tokens[val_end - 1U].kind == TokenKind::Whitespace) {
                    --val_end;
                }
                bool is_important = false;
                if (val_end >= val_start + 2U &&
                    tokens[val_end - 1U].kind == TokenKind::Ident &&
                    ascii_lower(tokens[val_end - 1U].text) == "important") {
                    size_t bang_idx = val_end - 2U;
                    while (bang_idx > val_start && tokens[bang_idx].kind == TokenKind::Whitespace) {
                        --bang_idx;
                    }
                    if (tokens[bang_idx].kind == TokenKind::Delim && tokens[bang_idx].delim == '!') {
                        is_important = true;
                        val_end = bang_idx;
                        while (val_end > val_start &&
                               tokens[val_end - 1U].kind == TokenKind::Whitespace) {
                            --val_end;
                        }
                    }
                }
                if (val_start < val_end) {
                    Declaration decl;
                    decl.name_lower = prop_name;
                    decl.value_tokens.assign(tokens.begin() + static_cast<ptrdiff_t>(val_start),
                                             tokens.begin() + static_cast<ptrdiff_t>(val_end));
                    decl.raw_value = serialize_tokens(tokens, val_start, val_end);
                    decl.important = is_important;
                    out_decls.push_back(std::move(decl));
                }
            }
        }
        i = (semi < tokens.size()) ? (semi + 1U) : semi;
    }
}

bool eval_media_query(std::string_view media, const GravityCssResolveOptions& opts) noexcept {
    const std::string m = ascii_lower(trim_ascii_ws(media));
    if (m.empty() || m == "all" || m == "screen") {
        return true;
    }
    if (m == "print") {
        return false;
    }
    size_t pos = 0U;
    while (pos < m.size()) {
        const size_t open = m.find('(', pos);
        if (open == std::string::npos) {
            break;
        }
        const size_t close = m.find(')', open + 1U);
        if (close == std::string::npos) {
            break;
        }
        const std::string_view feature = std::string_view(m).substr(open + 1U, close - open - 1U);
        const size_t colon = feature.find(':');
        if (colon != std::string_view::npos) {
            const std::string key = trim_ascii_ws(feature.substr(0U, colon));
            const std::string val = trim_ascii_ws(feature.substr(colon + 1U));
            float px = 0.0F;
            if (key == "min-width" && parse_length_condition_px(val, px)) {
                if (opts.viewport_width_px < px) return false;
            } else if (key == "max-width" && parse_length_condition_px(val, px)) {
                if (opts.viewport_width_px > px) return false;
            } else if (key == "min-height" && parse_length_condition_px(val, px)) {
                if (opts.viewport_height_px < px) return false;
            } else if (key == "max-height" && parse_length_condition_px(val, px)) {
                if (opts.viewport_height_px > px) return false;
            } else if (key == "prefers-color-scheme") {
                const bool want_dark = (val == "dark");
                if (want_dark != opts.prefers_dark_color_scheme) return false;
            }
        }
        pos = close + 1U;
    }
    return true;
}

} /* namespace gravity::css_internal */

extern "C" {

GravityStatus gravity_css_parse_stylesheet(const char* css,
                                           size_t len,
                                           GravityCssOrigin origin,
                                           const GravityAllocator* allocator,
                                           GravityCssStylesheet** out_sheet) {
    if (out_sheet == nullptr || (css == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_sheet = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCssStylesheet), alignof(GravityCssStylesheet));
    if (mem == nullptr) {
        return GRAVITY_ERR_OOM;
    }
    GravityCssStylesheet* sheet = new (mem) GravityCssStylesheet();
    sheet->allocator = alloc;
    sheet->origin = origin;

    if (len > 0U) {
        std::vector<gravity::css_internal::Token> tokens;
        gravity::css_internal::tokenize_css(std::string_view(css, len), tokens);
        gravity::css_internal::parse_stylesheet_range(
            tokens, 0U, tokens.size(), origin, "", "", sheet->layer_order, sheet->rules,
            sheet->keyframes, sheet->imports);
    }

    *out_sheet = sheet;
    return GRAVITY_OK;
}

void gravity_css_stylesheet_destroy(GravityCssStylesheet* sheet) {
    if (sheet == nullptr) {
        return;
    }
    const GravityAllocator* alloc = sheet->allocator;
    sheet->~GravityCssStylesheet();
    gravity_free_aligned(alloc, sheet, sizeof(GravityCssStylesheet), alignof(GravityCssStylesheet));
}

size_t gravity_css_stylesheet_rule_count(const GravityCssStylesheet* sheet) {
    return sheet != nullptr ? sheet->rules.size() : 0U;
}

size_t gravity_css_stylesheet_import_count(const GravityCssStylesheet* sheet) {
    return sheet != nullptr ? sheet->imports.size() : 0U;
}

GravityStrSpan gravity_css_stylesheet_import_at(const GravityCssStylesheet* sheet, size_t index) {
    if (sheet == nullptr || index >= sheet->imports.size()) {
        return GravityStrSpan{nullptr, 0U};
    }
    return GravityStrSpan{sheet->imports[index].data(), sheet->imports[index].size()};
}

} /* extern "C" */
