#include "gravity/script/script.h"
#include "gravity/core/span.h"

#include <string>
#include <string_view>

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

GravityStatus gravity_html_speculative_scan(const char* utf8_html,
                                            size_t len,
                                            const GravityPreloadSink* sink) {
    if (sink == nullptr || sink->emit == nullptr || (utf8_html == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (len == 0U) return GRAVITY_OK;

    const std::string_view html(utf8_html, len);
    std::string active_base_url;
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
        if (i >= html.size() || html[i] == '/' || html[i] == '!' || html[i] == '?') {
            continue;
        }
        const size_t tag_start = i;
        while (i < html.size() && !is_ws(html[i]) && html[i] != '>' && html[i] != '/') ++i;
        const std::string_view tag_name = html.substr(tag_start, i - tag_start);

        /* Scan end of opening tag respecting quoted attributes */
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

        const bool is_base = eq_ci(tag_name, "base");
        const bool is_script = eq_ci(tag_name, "script");
        const bool is_link = eq_ci(tag_name, "link");
        const bool is_img = eq_ci(tag_name, "img");

        if (is_base && active_base_url.empty()) {
            const std::string_view body = html.substr(attrs_start, attrs_end - attrs_start);
            size_t ap = 0U;
            ParsedAttr attr{};
            while (next_tag_attr(body, ap, attr)) {
                if (eq_ci(attr.name, "href") && !attr.value.empty()) {
                    active_base_url.assign(attr.value);
                    break;
                }
            }
        }

        if (is_script || is_link || is_img) {
            std::string_view src_or_href;
            std::string_view rel_val;
            std::string_view as_val;
            std::string_view crossorigin_val;
            bool is_async = false;
            bool is_defer = false;

            const std::string_view body = html.substr(attrs_start, attrs_end - attrs_start);
            size_t ap = 0U;
            ParsedAttr attr{};
            while (next_tag_attr(body, ap, attr)) {
                if ((is_script || is_img) && eq_ci(attr.name, "src")) {
                    src_or_href = attr.value;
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

            if (!src_or_href.empty()) {
                GravityPreloadHint hint{};
                hint.url = GravityStrSpan{src_or_href.data(), src_or_href.size()};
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

} /* extern "C" */
