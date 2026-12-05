#include "gravity/net/net.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return out;
}

std::string trim_ws(std::string_view s) {
    size_t a = 0U;
    size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1U] == ' ' || s[b - 1U] == '\t' || s[b - 1U] == '\r' || s[b - 1U] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

bool span_eq_ci(GravityStrSpan s, std::string_view lit) noexcept {
    return gravity_str_eq_ascii_ci(s, GravityStrSpan{lit.data(), lit.size()});
}

bool match_csp_host_pattern(std::string_view pattern, std::string_view host) {
    if (pattern == "*") return true;
    if (pattern.starts_with("*.")) {
        const std::string_view suffix = pattern.substr(1U); /* .example.com */
        return host.size() > suffix.size() && host.ends_with(suffix);
    }
    return pattern == host;
}

bool match_source_expr(std::string_view expr_in,
                       const GravityOrigin* self_origin,
                       const GravityUrl* target_url) {
    const std::string expr = ascii_lower(trim_ws(expr_in));
    if (expr == "'none'") return false;
    if (expr == "*") {
        const GravityStrSpan sch = gravity_url_scheme(target_url);
        return !(span_eq_ci(sch, "data") || span_eq_ci(sch, "blob"));
    }
    if (expr == "'self'") {
        if (self_origin == nullptr) return false;
        const GravityOrigin target_orig = gravity_url_origin(target_url);
        return gravity_origin_same(self_origin, &target_orig);
    }
    if (expr.ends_with(":")) {
        const std::string_view req_scheme = std::string_view(expr).substr(0U, expr.size() - 1U);
        const GravityStrSpan sch = gravity_url_scheme(target_url);
        return gravity_str_eq_ascii_ci(sch, GravityStrSpan{req_scheme.data(), req_scheme.size()});
    }

    std::string_view pat = expr;
    const size_t scheme_sep = pat.find("://");
    if (scheme_sep != std::string_view::npos) {
        const std::string_view req_sch = pat.substr(0U, scheme_sep);
        const GravityStrSpan sch = gravity_url_scheme(target_url);
        if (!gravity_str_eq_ascii_ci(sch, GravityStrSpan{req_sch.data(), req_sch.size()})) {
            return false;
        }
        pat = pat.substr(scheme_sep + 3U);
    }
    const size_t slash = pat.find('/');
    if (slash != std::string_view::npos) {
        pat = pat.substr(0U, slash);
    }
    const GravityStrSpan th = gravity_url_hostname(target_url);
    const std::string host = ascii_lower(std::string_view(th.data, th.length));
    return match_csp_host_pattern(pat, host);
}

GravityCspDirectiveKind directive_from_name(std::string_view name_lower, bool& valid) noexcept {
    valid = true;
    if (name_lower == "default-src") return GRAVITY_CSP_DEFAULT_SRC;
    if (name_lower == "script-src") return GRAVITY_CSP_SCRIPT_SRC;
    if (name_lower == "style-src") return GRAVITY_CSP_STYLE_SRC;
    if (name_lower == "img-src") return GRAVITY_CSP_IMG_SRC;
    if (name_lower == "connect-src") return GRAVITY_CSP_CONNECT_SRC;
    if (name_lower == "font-src") return GRAVITY_CSP_FONT_SRC;
    if (name_lower == "object-src") return GRAVITY_CSP_OBJECT_SRC;
    if (name_lower == "frame-ancestors") return GRAVITY_CSP_FRAME_ANCESTORS;
    if (name_lower == "base-uri") return GRAVITY_CSP_BASE_URI;
    valid = false;
    return GRAVITY_CSP_DEFAULT_SRC;
}

} /* namespace */

struct GravityCspPolicy {
    const GravityAllocator* allocator = nullptr;
    GravityOrigin self_origin{};
    bool has_self = false;
    std::string self_scheme;
    std::string self_host;
    std::unordered_map<int, std::vector<std::string>> directives;
};

extern "C" {

GravityStatus gravity_net_validate_cors(const GravityOrigin* request_origin,
                                        const GravityUrl* target_url,
                                        GravityCredentialsMode credentials,
                                        const char* acao_value,
                                        size_t acao_len,
                                        const char* acac_value,
                                        size_t acac_len) {
    if (target_url == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityOrigin target_origin = gravity_url_origin(target_url);
    if (request_origin != nullptr && gravity_origin_same(request_origin, &target_origin)) {
        return GRAVITY_OK;
    }

    if (acao_value == nullptr || acao_len == 0U) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }
    const std::string acao = trim_ws(std::string_view(acao_value, acao_len));

    if (credentials == GRAVITY_CREDENTIALS_INCLUDE) {
        /* WHATWG Fetch §3.2.5: wildcard '*' forbidden when credentials mode is include */
        if (acao == "*") {
            return GRAVITY_ERR_SECURITY_BLOCKED;
        }
        const std::string acac =
            (acac_value != nullptr && acac_len > 0U)
                ? ascii_lower(trim_ws(std::string_view(acac_value, acac_len)))
                : std::string{};
        if (acac != "true") {
            return GRAVITY_ERR_SECURITY_BLOCKED;
        }
    }

    if (acao == "*") {
        return GRAVITY_OK;
    }
    if (request_origin == nullptr || request_origin->is_opaque) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }

    std::string expected_origin(request_origin->scheme.data, request_origin->scheme.length);
    expected_origin.append("://");
    expected_origin.append(request_origin->host.data, request_origin->host.length);

    GravityUrl* parsed_acao = nullptr;
    if (gravity_url_parse(acao.data(), acao.size(), nullptr, nullptr, &parsed_acao) != GRAVITY_OK) {
        return GRAVITY_ERR_SECURITY_BLOCKED;
    }
    const GravityOrigin acao_origin = gravity_url_origin(parsed_acao);
    const bool ok = gravity_origin_same(request_origin, &acao_origin);
    gravity_url_destroy(parsed_acao);
    return ok ? GRAVITY_OK : GRAVITY_ERR_SECURITY_BLOCKED;
}

GravityStatus gravity_csp_parse(const char* header_value,
                                size_t len,
                                const GravityUrl* self_url,
                                const GravityAllocator* allocator,
                                GravityCspPolicy** out_policy) {
    if (out_policy == nullptr || (header_value == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_policy = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCspPolicy), alignof(GravityCspPolicy));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* policy = new (mem) GravityCspPolicy();
    policy->allocator = alloc;
    if (self_url != nullptr) {
        const GravityOrigin o = gravity_url_origin(self_url);
        if (!o.is_opaque) {
            policy->has_self = true;
            policy->self_scheme.assign(o.scheme.data, o.scheme.length);
            policy->self_host.assign(o.host.data, o.host.length);
            policy->self_origin.scheme = GravityStrSpan{policy->self_scheme.data(), policy->self_scheme.size()};
            policy->self_origin.host = GravityStrSpan{policy->self_host.data(), policy->self_host.size()};
            policy->self_origin.port = o.port;
            policy->self_origin.is_opaque = false;
        }
    }

    const std::string_view sv(header_value != nullptr ? header_value : "", len);
    size_t pos = 0U;
    while (pos < sv.size()) {
        const size_t semi = sv.find(';', pos);
        const std::string dir_str =
            trim_ws(sv.substr(pos, semi == std::string_view::npos ? (sv.size() - pos) : (semi - pos)));
        pos = (semi == std::string_view::npos) ? sv.size() : (semi + 1U);
        if (dir_str.empty()) continue;

        size_t sp = 0U;
        while (sp < dir_str.size() && dir_str[sp] != ' ' && dir_str[sp] != '\t') ++sp;
        const std::string dir_name = ascii_lower(std::string_view(dir_str).substr(0U, sp));
        bool valid_dir = false;
        const GravityCspDirectiveKind kind = directive_from_name(dir_name, valid_dir);
        if (!valid_dir) continue;

        /* CSP §2.2.1: first directive wins when repeated */
        if (policy->directives.contains(static_cast<int>(kind))) continue;

        std::vector<std::string> exprs;
        size_t p = sp;
        while (p < dir_str.size()) {
            while (p < dir_str.size() && (dir_str[p] == ' ' || dir_str[p] == '\t')) ++p;
            const size_t s = p;
            while (p < dir_str.size() && dir_str[p] != ' ' && dir_str[p] != '\t') ++p;
            if (p > s) exprs.emplace_back(dir_str.substr(s, p - s));
        }
        policy->directives[static_cast<int>(kind)] = std::move(exprs);
    }

    *out_policy = policy;
    return GRAVITY_OK;
}

void gravity_csp_destroy(GravityCspPolicy* policy) {
    if (policy == nullptr) return;
    const GravityAllocator* alloc = policy->allocator;
    policy->~GravityCspPolicy();
    gravity_free_aligned(alloc, policy, sizeof(GravityCspPolicy), alignof(GravityCspPolicy));
}

bool gravity_csp_allows_url(const GravityCspPolicy* policy,
                            GravityCspDirectiveKind directive,
                            const GravityUrl* target_url) {
    if (policy == nullptr || target_url == nullptr) return false;
    auto it = policy->directives.find(static_cast<int>(directive));
    if (it == policy->directives.end()) {
        if (directive != GRAVITY_CSP_BASE_URI && directive != GRAVITY_CSP_FRAME_ANCESTORS) {
            it = policy->directives.find(static_cast<int>(GRAVITY_CSP_DEFAULT_SRC));
        }
        if (it == policy->directives.end()) {
            return true; /* Unspecified directive defaults to allow */
        }
    }
    const GravityOrigin* self_orig = policy->has_self ? &policy->self_origin : nullptr;
    for (const std::string& expr : it->second) {
        if (ascii_lower(expr) == "'none'") return false;
        if (match_source_expr(expr, self_orig, target_url)) return true;
    }
    return false;
}

bool gravity_csp_allows_inline(const GravityCspPolicy* policy,
                               GravityCspDirectiveKind directive,
                               const char* nonce,
                               size_t nonce_len) {
    if (policy == nullptr) return false;
    auto it = policy->directives.find(static_cast<int>(directive));
    if (it == policy->directives.end()) {
        it = policy->directives.find(static_cast<int>(GRAVITY_CSP_DEFAULT_SRC));
        if (it == policy->directives.end()) return true;
    }
    const std::string_view nonce_sv(nonce != nullptr ? nonce : "", nonce_len);
    for (const std::string& expr : it->second) {
        const std::string lo = ascii_lower(expr);
        if (lo == "'none'") return false;
        if (lo == "'unsafe-inline'") return true;
        if (!nonce_sv.empty() && expr.starts_with("'nonce-") && expr.ends_with("'") &&
            expr.size() > 8U) {
            const std::string_view expected(expr.data() + 7U, expr.size() - 8U);
            if (expected == nonce_sv) return true;
        }
    }
    return false;
}

} /* extern "C" */
