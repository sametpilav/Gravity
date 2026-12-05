#include "gravity/script/script.h"
#include "gravity/core/span.h"
#include "gravity/core/spec_constants.h"

#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace {

bool is_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

bool eq_ci(std::string_view a, std::string_view b) noexcept {
    return gravity_str_eq_ascii_ci(GravityStrSpan{a.data(), a.size()},
                                   GravityStrSpan{b.data(), b.size()});
}

size_t find_ci(std::string_view haystack, size_t start, std::string_view needle) noexcept {
    if (needle.empty() || start + needle.size() > haystack.size()) return std::string_view::npos;
    for (size_t i = start; i + needle.size() <= haystack.size(); ++i) {
        if (eq_ci(haystack.substr(i, needle.size()), needle)) return i;
    }
    return std::string_view::npos;
}

void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp == 0U || cp > static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT) ||
        (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MIN) &&
         cp <= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MAX))) {
        cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
    }
    if (cp < static_cast<uint32_t>(GRAVITY_UTF8_TWO_BYTE_MIN)) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < static_cast<uint32_t>(GRAVITY_UTF8_THREE_BYTE_MIN)) {
        out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp < static_cast<uint32_t>(GRAVITY_UTF8_FOUR_BYTE_MIN)) {
        out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

std::string decode_html_attr_entities(std::string_view raw) {
    if (raw.find('&') == std::string_view::npos) {
        return std::string(raw);
    }
    std::string out;
    out.reserve(raw.size());
    size_t i = 0U;
    while (i < raw.size()) {
        if (raw[i] != '&') {
            out.push_back(raw[i++]);
            continue;
        }
        const size_t semi = raw.find(';', i + 1U);
        if (semi == std::string_view::npos || semi - i > 12U) {
            out.push_back(raw[i++]);
            continue;
        }
        const std::string_view entity = raw.substr(i + 1U, semi - i - 1U);
        if (entity == "amp") { out.push_back('&'); i = semi + 1U; continue; }
        if (entity == "lt") { out.push_back('<'); i = semi + 1U; continue; }
        if (entity == "gt") { out.push_back('>'); i = semi + 1U; continue; }
        if (entity == "quot") { out.push_back('"'); i = semi + 1U; continue; }
        if (entity == "apos") { out.push_back('\''); i = semi + 1U; continue; }
        if (entity.size() >= 2U && entity[0] == '#') {
            const bool is_hex = (entity[1] == 'x' || entity[1] == 'X');
            const size_t start_d = is_hex ? 2U : 1U;
            if (start_d < entity.size()) {
                uint32_t val = 0U;
                bool valid = true;
                for (size_t k = start_d; k < entity.size(); ++k) {
                    const char c = entity[k];
                    uint32_t d = 0U;
                    if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
                    else if (is_hex && c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
                    else if (is_hex && c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A' + 10);
                    else { valid = false; break; }
                    if (val <= static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT)) {
                        val = val * (is_hex ? static_cast<uint32_t>(GRAVITY_RADIX_HEXADECIMAL)
                                            : static_cast<uint32_t>(GRAVITY_RADIX_DECIMAL)) +
                              d;
                    }
                }
                if (valid) {
                    append_utf8_cp(out, val);
                    i = semi + 1U;
                    continue;
                }
            }
        }
        out.push_back(raw[i++]);
    }
    return out;
}

void parse_srcset_candidates(std::string_view srcset, std::vector<std::string>& out_urls) {
    size_t pos = 0U;
    while (pos < srcset.size()) {
        while (pos < srcset.size() && (is_ws(srcset[pos]) || srcset[pos] == ',')) ++pos;
        if (pos >= srcset.size()) break;
        const size_t url_start = pos;
        while (pos < srcset.size() && !is_ws(srcset[pos])) ++pos;
        std::string_view url_tok = srcset.substr(url_start, pos - url_start);
        bool had_trailing_comma = false;
        if (!url_tok.empty() && url_tok.back() == ',') {
            url_tok.remove_suffix(1U);
            had_trailing_comma = true;
        }
        if (!url_tok.empty()) {
            out_urls.push_back(decode_html_attr_entities(url_tok));
        }
        if (!had_trailing_comma) {
            while (pos < srcset.size() && srcset[pos] != ',') ++pos;
        }
        if (pos < srcset.size() && srcset[pos] == ',') ++pos;
    }
}

struct ParsedAttr {
    std::string_view name;
    std::string_view value;
    bool has_value = false;
};

bool next_tag_attr(std::string_view tag_body, size_t& pos, ParsedAttr& out) noexcept {
    while (pos < tag_body.size() && (is_ws(tag_body[pos]) || tag_body[pos] == '/')) ++pos;
    if (pos >= tag_body.size()) return false;
    const size_t ns = pos;
    while (pos < tag_body.size() && !is_ws(tag_body[pos]) && tag_body[pos] != '=' &&
           tag_body[pos] != '/' && tag_body[pos] != '>') {
        ++pos;
    }
    out.name = tag_body.substr(ns, pos - ns);
    out.value = {};
    out.has_value = false;

    while (pos < tag_body.size() && is_ws(tag_body[pos])) ++pos;
    if (pos < tag_body.size() && tag_body[pos] == '=') {
        ++pos;
        while (pos < tag_body.size() && is_ws(tag_body[pos])) ++pos;
        if (pos < tag_body.size() && (tag_body[pos] == '"' || tag_body[pos] == '\'')) {
            const char q = tag_body[pos++];
            const size_t vs = pos;
            while (pos < tag_body.size() && tag_body[pos] != q) ++pos;
            out.value = tag_body.substr(vs, pos - vs);
            out.has_value = true;
            if (pos < tag_body.size()) ++pos;
        } else {
            const size_t vs = pos;
            while (pos < tag_body.size() && !is_ws(tag_body[pos]) && tag_body[pos] != '>') ++pos;
            out.value = tag_body.substr(vs, pos - vs);
            out.has_value = true;
        }
    }
    return !out.name.empty();
}

} /* namespace */

extern "C" {

GravityStatus gravity_html_speculative_scan_ex(const char* utf8_html,
                                               size_t len,
                                               bool scripting_enabled,
                                               const GravityPreloadSink* sink) {
    if (sink == nullptr || sink->emit == nullptr || (utf8_html == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (len == 0U) return GRAVITY_OK;

    const std::string_view html(utf8_html, len);
    std::string active_base_url;
    std::deque<std::string> decoded_pool;
    size_t template_depth = 0U;
    size_t i = 0U;
    while (i < html.size()) {
        if (html[i] != '<') {
            ++i;
            continue;
        }
        if (html.substr(i).starts_with("<!--")) {
            const size_t end_c = html.find("-->", i + 4U);
            i = (end_c == std::string_view::npos) ? html.size() : (end_c + 3U);
            continue;
        }
        ++i;
        if (i >= html.size() || html[i] == '!' || html[i] == '?') {
            continue;
        }
        const bool is_end_tag = (html[i] == '/');
        if (is_end_tag) ++i;

        const size_t tag_start = i;
        while (i < html.size() && !is_ws(html[i]) && html[i] != '>' && html[i] != '/') ++i;
        const std::string_view tag_name = html.substr(tag_start, i - tag_start);

        /* Scan end of opening/closing tag respecting quoted attributes */
        const size_t attrs_start = i;
        char in_quote = '\0';
        while (i < html.size()) {
            const char c = html[i];
            if (in_quote != '\0') {
                if (c == in_quote) in_quote = '\0';
            } else if (c == '"' || c == '\'') {
                in_quote = c;
            } else if (c == '>') {
                break;
            }
            ++i;
        }
        const size_t attrs_end = i;
        if (i < html.size()) ++i;

        if (eq_ci(tag_name, "template")) {
            if (is_end_tag) {
                if (template_depth > 0U) --template_depth;
            } else {
                ++template_depth;
            }
            continue;
        }
        if (is_end_tag || template_depth > 0U) {
            continue;
        }
        if (scripting_enabled && eq_ci(tag_name, "noscript")) {
            const size_t close = find_ci(html, i, "</noscript");
            if (close == std::string_view::npos) break;
            const size_t gt = html.find('>', close + 10U);
            i = (gt == std::string_view::npos) ? html.size() : (gt + 1U);
            continue;
        }

        const bool is_base = eq_ci(tag_name, "base");
        const bool is_script = eq_ci(tag_name, "script");
        const bool is_link = eq_ci(tag_name, "link");
        const bool is_img = eq_ci(tag_name, "img");
        const bool is_source = eq_ci(tag_name, "source");

        if (is_base && active_base_url.empty()) {
            const std::string_view body = html.substr(attrs_start, attrs_end - attrs_start);
            size_t ap = 0U;
            ParsedAttr attr{};
            while (next_tag_attr(body, ap, attr)) {
                if (eq_ci(attr.name, "href") && !attr.value.empty()) {
                    active_base_url = decode_html_attr_entities(attr.value);
                    break;
                }
            }
        }

        if (is_script || is_link || is_img || is_source) {
            std::string_view src_or_href;
            std::string_view srcset_val;
            std::string_view rel_val;
            std::string_view as_val;
            std::string_view crossorigin_val;
            bool is_async = false;
            bool is_defer = false;

            const std::string_view body = html.substr(attrs_start, attrs_end - attrs_start);
            size_t ap = 0U;
            ParsedAttr attr{};
            while (next_tag_attr(body, ap, attr)) {
                if ((is_script || is_img || is_source) && eq_ci(attr.name, "src")) {
                    src_or_href = attr.value;
                } else if ((is_img || is_source) && eq_ci(attr.name, "srcset")) {
                    srcset_val = attr.value;
                } else if (is_link && eq_ci(attr.name, "href")) {
                    src_or_href = attr.value;
                } else if (is_link && eq_ci(attr.name, "rel")) {
                    rel_val = attr.value;
                } else if (is_link && eq_ci(attr.name, "as")) {
                    as_val = attr.value;
                } else if (eq_ci(attr.name, "crossorigin")) {
                    crossorigin_val = attr.value;
                } else if (is_script && eq_ci(attr.name, "async")) {
                    is_async = true;
                } else if (is_script && eq_ci(attr.name, "defer")) {
                    is_defer = true;
                }
            }

            if (!src_or_href.empty() && !is_source) {
                decoded_pool.push_back(decode_html_attr_entities(src_or_href));
                const std::string& url_str = decoded_pool.back();
                GravityPreloadHint hint{};
                hint.url = GravityStrSpan{url_str.data(), url_str.size()};
                hint.base_url = active_base_url.empty()
                                    ? GravityStrSpan{}
                                    : GravityStrSpan{active_base_url.data(), active_base_url.size()};
                hint.crossorigin =
                    GravityStrSpan{crossorigin_val.data(), crossorigin_val.size()};
                hint.is_async = is_async;
                hint.is_defer = is_defer;
                bool should_emit = false;
                if (is_script) {
                    hint.kind = GRAVITY_PRELOAD_SCRIPT;
                    should_emit = true;
                } else if (is_img) {
                    hint.kind = GRAVITY_PRELOAD_IMAGE;
                    should_emit = true;
                } else if (is_link) {
                    if (eq_ci(rel_val, "stylesheet") || (eq_ci(rel_val, "preload") && eq_ci(as_val, "style"))) {
                        hint.kind = GRAVITY_PRELOAD_STYLE;
                        should_emit = true;
                    } else if (eq_ci(rel_val, "modulepreload")) {
                        hint.kind = GRAVITY_PRELOAD_MODULE;
                        should_emit = true;
                    } else if (eq_ci(rel_val, "preload") && eq_ci(as_val, "script")) {
                        hint.kind = GRAVITY_PRELOAD_SCRIPT;
                        should_emit = true;
                    } else if (eq_ci(rel_val, "preload") && eq_ci(as_val, "image")) {
                        hint.kind = GRAVITY_PRELOAD_IMAGE;
                        should_emit = true;
                    }
                }
                if (should_emit) {
                    sink->emit(&hint, sink->user_ctx);
                }
            }

            if ((is_img || is_source) && !srcset_val.empty()) {
                std::vector<std::string> candidates;
                parse_srcset_candidates(srcset_val, candidates);
                for (std::string& cand : candidates) {
                    decoded_pool.push_back(std::move(cand));
                    const std::string& cu = decoded_pool.back();
                    GravityPreloadHint hint{};
                    hint.kind = GRAVITY_PRELOAD_IMAGE;
                    hint.url = GravityStrSpan{cu.data(), cu.size()};
                    hint.base_url = active_base_url.empty()
                                        ? GravityStrSpan{}
                                        : GravityStrSpan{active_base_url.data(), active_base_url.size()};
                    hint.crossorigin =
                        GravityStrSpan{crossorigin_val.data(), crossorigin_val.size()};
                    sink->emit(&hint, sink->user_ctx);
                }
            }
        }

        /* Skip rawtext inside <script> or <style> so inline literals aren't mis-scanned */
        if (is_script) {
            const size_t close = find_ci(html, i, "</script");
            if (close == std::string_view::npos) break;
            const size_t gt = html.find('>', close + 8U);
            i = (gt == std::string_view::npos) ? html.size() : (gt + 1U);
        } else if (eq_ci(tag_name, "style")) {
            const size_t close = find_ci(html, i, "</style");
            if (close == std::string_view::npos) break;
            const size_t gt = html.find('>', close + 7U);
            i = (gt == std::string_view::npos) ? html.size() : (gt + 1U);
        }
    }
    return GRAVITY_OK;
}

GravityStatus gravity_html_speculative_scan(const char* utf8_html,
                                            size_t len,
                                            const GravityPreloadSink* sink) {
    return gravity_html_speculative_scan_ex(utf8_html, len, true, sink);
}

GravityStatus gravity_html_speculative_scan_bytes(const uint8_t* raw_bytes,
                                                  size_t len,
                                                  GravityStrSpan transport_label,
                                                  GravityEncodingId fallback_enc,
                                                  bool scripting_enabled,
                                                  const GravityPreloadSink* sink) {
    if (sink == nullptr || sink->emit == nullptr || (raw_bytes == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (len == 0U) return GRAVITY_OK;
    const GravitySniffResult sniff =
        gravity_encoding_sniff_html(raw_bytes, len, transport_label, fallback_enc);
    const size_t skip = sniff.bom_bytes_to_skip <= len ? sniff.bom_bytes_to_skip : 0U;
    if (sniff.encoding == GRAVITY_ENC_UTF8) {
        return gravity_html_speculative_scan_ex(
            reinterpret_cast<const char*>(raw_bytes + skip), len - skip, scripting_enabled, sink);
    }
    GravityOwnedBuffer utf8_buf{};
    const GravityStatus dec = gravity_decode_all_to_utf8(
        sniff.encoding, GRAVITY_DECODE_REPLACEMENT, raw_bytes + skip, len - skip, nullptr, &utf8_buf);
    if (dec != GRAVITY_OK) return dec;
    const GravityStatus st = gravity_html_speculative_scan_ex(
        reinterpret_cast<const char*>(utf8_buf.data), utf8_buf.length, scripting_enabled, sink);
    gravity_owned_buffer_free(&utf8_buf);
    return st;
}

} /* extern "C" */
