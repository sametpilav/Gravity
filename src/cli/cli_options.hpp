#ifndef GRAVITY_CLI_OPTIONS_HPP
#define GRAVITY_CLI_OPTIONS_HPP

#include "gravity/core/spec_constants.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::cli {

inline constexpr uint32_t kDefaultWaitMsLocal = 0U;
inline constexpr uint32_t kDefaultWaitMsActive = 200U;
inline constexpr uint32_t kDefaultMaxTicks = 64U;
inline constexpr uint32_t kDefaultTickStepMs =
    static_cast<uint32_t>(GRAVITY_EVENT_LOOP_FRAME_INTERVAL_MS);
inline constexpr uint32_t kDefaultJsTimeoutMs = 2000U;
inline constexpr uint32_t kDefaultConnectTimeoutMs = 10000U;
inline constexpr uint32_t kDefaultTransferTimeoutMs = 30000U;
inline constexpr uint32_t kDefaultSubresourceBudgetMs =
    static_cast<uint32_t>(GRAVITY_PAGE_DEFAULT_SUBRESOURCE_BUDGET_MS);
inline constexpr size_t kBytesPerMiB = 1024U * 1024U;
inline constexpr size_t kDefaultMaxResponseMiB = 16U;
inline constexpr size_t kDefaultMaxFontMiB = 32U;
inline constexpr size_t kDefaultMaxHtmlMiB = 16U;
inline constexpr uint32_t kMaxViewportDim = 16384U;
inline constexpr float kMaxCliScrollPx = 1000000.0F;

enum class CliActionKind : uint8_t {
    Click = 0U,
    Type = 1U,
    ScrollY = 2U
};

struct CliAction {
    CliActionKind kind = CliActionKind::Click;
    std::string selector;
    std::string text;
    float scroll_y_px = 0.0F;
};

struct CliOptions {
    std::string html_path;
    std::string url;
    std::string query_selector;
    std::string ppm_path;
    std::string png_path;
    std::string json_report_path;
    std::string dump_a11y_json_path;
    std::string user_agent;
    std::string snapshot_dir;
    std::vector<std::string> font_paths;
    std::vector<CliAction> actions;

    uint32_t width = GRAVITY_DEFAULT_VIEWPORT_WIDTH;
    uint32_t height = GRAVITY_DEFAULT_VIEWPORT_HEIGHT;
    uint32_t wait_ms = 0U;
    bool has_explicit_wait_ms = false;
    bool has_random_seed = false;
    uint64_t random_seed = 0ULL;
    uint32_t max_ticks = kDefaultMaxTicks;
    uint32_t js_timeout_ms = kDefaultJsTimeoutMs;
    uint32_t connect_timeout_ms = kDefaultConnectTimeoutMs;
    uint32_t transfer_timeout_ms = kDefaultTransferTimeoutMs;
    uint32_t subresource_budget_ms = kDefaultSubresourceBudgetMs;
    size_t max_response_mib = kDefaultMaxResponseMiB;
    size_t max_font_mib = kDefaultMaxFontMiB;
    size_t max_html_mib = kDefaultMaxHtmlMiB;

    bool show_help = false;
    bool dump_dom = false;
    bool dump_a11y = false;
    bool enable_js = false;
    bool enable_fetch = false;
    bool enable_scrollbars = false;
    bool prefers_dark = false;
    bool system_font = false;
    bool print_console = false;
    bool profile = false;
    bool allow_insecure_tls = false;
};

inline bool parse_u32_arg(std::string_view text, uint32_t min_val, uint32_t max_val, uint32_t& out) {
    if (text.empty()) return false;
    uint64_t val = 0ULL;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return false;
        val = (val * 10ULL) + static_cast<uint64_t>(ch - '0');
        if (val > static_cast<uint64_t>(max_val)) return false;
    }
    if (val < static_cast<uint64_t>(min_val)) return false;
    out = static_cast<uint32_t>(val);
    return true;
}

inline bool parse_u64_arg(std::string_view text, uint64_t& out) noexcept {
    if (text.empty()) return false;
    constexpr uint64_t kDecRadix = 10ULL;
    constexpr uint64_t kMaxDiv10 = std::numeric_limits<uint64_t>::max() / kDecRadix;
    constexpr uint64_t kMaxMod10 = std::numeric_limits<uint64_t>::max() % kDecRadix;
    uint64_t val = 0ULL;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return false;
        const uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (val > kMaxDiv10 || (val == kMaxDiv10 && digit > kMaxMod10)) return false;
        val = (val * kDecRadix) + digit;
    }
    out = val;
    return true;
}

inline bool parse_size_arg(std::string_view text, size_t min_val, size_t max_val, size_t& out) {
    uint32_t tmp = 0U;
    const uint32_t cap = (max_val > static_cast<size_t>(std::numeric_limits<uint32_t>::max()))
                             ? std::numeric_limits<uint32_t>::max()
                             : static_cast<uint32_t>(max_val);
    if (!parse_u32_arg(text, static_cast<uint32_t>(min_val), cap, tmp)) return false;
    out = static_cast<size_t>(tmp);
    return true;
}

inline bool parse_f32_arg(std::string_view text, float min_val, float max_val, float& out) {
    if (text.empty()) return false;
    const std::string buf(text);
    char* end_ptr = nullptr;
    const float val = std::strtof(buf.c_str(), &end_ptr);
    if (end_ptr == buf.c_str() || *end_ptr != '\0' || !std::isfinite(val)) return false;
    if (val < min_val || val > max_val) return false;
    out = val;
    return true;
}

/* Parse `<css-selector=text>` respecting attribute selector brackets `[name=val]` and quotes. */
inline bool parse_type_action_spec(std::string_view spec,
                                   std::string& out_selector,
                                   std::string& out_text) {
    size_t bracket_depth = 0U;
    bool in_single_quote = false;
    bool in_double_quote = false;
    bool escaped = false;
    size_t split_pos = std::string_view::npos;

    for (size_t i = 0U; i < spec.size(); ++i) {
        const char ch = spec[i];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (ch == '\\' && (in_single_quote || in_double_quote)) {
            escaped = true;
            continue;
        }
        if (in_single_quote) {
            if (ch == '\'') in_single_quote = false;
            continue;
        }
        if (in_double_quote) {
            if (ch == '"') in_double_quote = false;
            continue;
        }
        if (ch == '\'') {
            in_single_quote = true;
        } else if (ch == '"') {
            in_double_quote = true;
        } else if (ch == '[') {
            ++bracket_depth;
        } else if (ch == ']' && bracket_depth > 0U) {
            --bracket_depth;
        } else if (ch == '=' && bracket_depth == 0U) {
            split_pos = i;
            break;
        }
    }
    if (split_pos == std::string_view::npos || split_pos == 0U) return false;
    const std::string_view sel_sv = spec.substr(0U, split_pos);
    bool all_ws = true;
    for (const char ch : sel_sv) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            all_ws = false;
            break;
        }
    }
    if (all_ws) return false;
    out_selector.assign(sel_sv.data(), sel_sv.size());
    const std::string_view txt_sv = spec.substr(split_pos + 1U);
    out_text.assign(txt_sv.data(), txt_sv.size());
    return true;
}

inline bool parse_cli_options(int argc, char** argv, CliOptions& opts, std::string& out_error) {
    out_error.clear();
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto need_val = [&](std::string_view flag) -> const char* {
            if (i + 1 >= argc) {
                out_error = "Missing value for option: " + std::string(flag);
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "--help" || arg == "-h") {
            opts.show_help = true;
            return true;
        } else if (arg == "--html") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.html_path = v;
        } else if (arg == "--url") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.url = v;
        } else if (arg == "--width") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u32_arg(v, 1U, kMaxViewportDim, opts.width)) {
                if (out_error.empty()) out_error = "Invalid --width value";
                return false;
            }
        } else if (arg == "--height") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u32_arg(v, 1U, kMaxViewportDim, opts.height)) {
                if (out_error.empty()) out_error = "Invalid --height value";
                return false;
            }
        } else if (arg == "--query") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.query_selector = v;
        } else if (arg == "--ppm") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.ppm_path = v;
        } else if (arg == "--png") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.png_path = v;
        } else if (arg == "--json-report") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.json_report_path = v;
        } else if (arg == "--font") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.font_paths.emplace_back(v);
        } else if (arg == "--user-agent") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.user_agent = v;
        } else if (arg == "--snapshot-dir") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            opts.snapshot_dir = v;
        } else if (arg == "--seed-random") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u64_arg(v, opts.random_seed)) {
                if (out_error.empty()) out_error = "Invalid --seed-random value (uint64)";
                return false;
            }
            opts.has_random_seed = true;
        } else if (arg == "--wait-ms") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u32_arg(v, 0U, 60000U, opts.wait_ms)) {
                if (out_error.empty()) out_error = "Invalid --wait-ms value (0..60000)";
                return false;
            }
            opts.has_explicit_wait_ms = true;
        } else if (arg == "--max-ticks") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u32_arg(v, 0U, 4096U, opts.max_ticks)) {
                if (out_error.empty()) out_error = "Invalid --max-ticks value (0..4096)";
                return false;
            }
        } else if (arg == "--js-timeout-ms") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u32_arg(v, 50U, 60000U, opts.js_timeout_ms)) {
                if (out_error.empty()) out_error = "Invalid --js-timeout-ms value (50..60000)";
                return false;
            }
        } else if (arg == "--connect-timeout-ms") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u32_arg(v, 100U, 120000U, opts.connect_timeout_ms)) {
                if (out_error.empty()) out_error = "Invalid --connect-timeout-ms value";
                return false;
            }
        } else if (arg == "--transfer-timeout-ms") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u32_arg(v, 100U, 300000U, opts.transfer_timeout_ms)) {
                if (out_error.empty()) out_error = "Invalid --transfer-timeout-ms value";
                return false;
            }
        } else if (arg == "--subresource-budget-ms") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_u32_arg(v, 0U, 300000U, opts.subresource_budget_ms)) {
                if (out_error.empty()) out_error = "Invalid --subresource-budget-ms value";
                return false;
            }
        } else if (arg == "--max-response-mb") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_size_arg(v, 1U, 256U, opts.max_response_mib)) {
                if (out_error.empty()) out_error = "Invalid --max-response-mb value (1..256)";
                return false;
            }
        } else if (arg == "--max-font-mb") {
            const char* v = need_val(arg);
            if (v == nullptr || !parse_size_arg(v, 1U, 128U, opts.max_font_mib)) {
                if (out_error.empty()) out_error = "Invalid --max-font-mb value (1..128)";
                return false;
            }
        } else if (arg == "--dump-dom") {
            opts.dump_dom = true;
        } else if (arg == "--dump-a11y") {
            opts.dump_a11y = true;
            if (i + 1 < argc) {
                const std::string_view next_arg(argv[i + 1]);
                if (next_arg == "-") {
                    ++i;
                    opts.dump_a11y_json_path.clear();
                } else if (!next_arg.empty() && next_arg.front() != '-') {
                    ++i;
                    opts.dump_a11y_json_path.assign(next_arg.data(), next_arg.size());
                }
            }
        } else if (arg.starts_with("--dump-a11y=")) {
            constexpr std::string_view kDumpA11yEqPrefix = "--dump-a11y=";
            const std::string_view path_sv = arg.substr(kDumpA11yEqPrefix.size());
            if (path_sv.empty()) {
                out_error = "Missing value for option: --dump-a11y=";
                return false;
            }
            opts.dump_a11y = true;
            if (path_sv == "-") {
                opts.dump_a11y_json_path.clear();
            } else {
                opts.dump_a11y_json_path.assign(path_sv.data(), path_sv.size());
            }
        } else if (arg == "--click") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            const std::string_view sel(v);
            bool all_ws = true;
            for (const char ch : sel) {
                if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
                    all_ws = false;
                    break;
                }
            }
            if (sel.empty() || all_ws) {
                out_error = "Invalid --click selector (empty)";
                return false;
            }
            opts.actions.push_back(CliAction{CliActionKind::Click, std::string(sel), {}, 0.0F});
        } else if (arg == "--type") {
            const char* v = need_val(arg);
            if (v == nullptr) return false;
            std::string sel;
            std::string txt;
            if (!parse_type_action_spec(v, sel, txt)) {
                out_error = "Invalid --type value (expected <css-selector=text>)";
                return false;
            }
            opts.actions.push_back(CliAction{CliActionKind::Type, std::move(sel), std::move(txt), 0.0F});
        } else if (arg == "--scroll-y") {
            const char* v = need_val(arg);
            float dy = 0.0F;
            if (v == nullptr || !parse_f32_arg(v, -kMaxCliScrollPx, kMaxCliScrollPx, dy)) {
                if (out_error.empty()) out_error = "Invalid --scroll-y value (finite px)";
                return false;
            }
            opts.actions.push_back(CliAction{CliActionKind::ScrollY, {}, {}, dy});
        } else if (arg == "--enable-js") {
            opts.enable_js = true;
        } else if (arg == "--fetch") {
            opts.enable_fetch = true;
        } else if (arg == "--scrollbars") {
            opts.enable_scrollbars = true;
        } else if (arg == "--dark") {
            opts.prefers_dark = true;
        } else if (arg == "--system-font") {
            opts.system_font = true;
        } else if (arg == "--console") {
            opts.print_console = true;
        } else if (arg == "--profile") {
            opts.profile = true;
        } else if (arg == "--no-tls-verify") {
            opts.allow_insecure_tls = true;
        } else {
            out_error = "Unknown option: " + std::string(arg);
            return false;
        }
    }

    if (opts.html_path.empty() && opts.url.empty()) {
        out_error = "Specify either --html <file> or --url <http(s)://...>";
        return false;
    }
    if (!opts.html_path.empty() && !opts.url.empty()) {
        out_error = "Specify only one of --html or --url, not both";
        return false;
    }
    if (!opts.has_explicit_wait_ms) {
        opts.wait_ms = (opts.enable_js || !opts.url.empty() || opts.enable_fetch)
                           ? kDefaultWaitMsActive
                           : kDefaultWaitMsLocal;
    }
    return true;
}

inline std::string_view usage_text() noexcept {
    return "Usage: gravity_cli (--html <file> | --url <http(s)://...>) [options]\n"
           "  --width <N>                Viewport width (default: 1280)\n"
           "  --height <N>               Viewport height (default: 720)\n"
           "  --png <out.png>            Write lossless RGBA8 PNG output\n"
           "  --ppm <out.ppm>            Write binary P6 PPM output\n"
           "  --dump-dom                 Print serialized DOM tree\n"
           "  --dump-a11y [out.json]     Write WAI-ARIA tree JSON (or print stdout summary)\n"
           "  --click <selector>         Click center of matching element (repeatable, ordered)\n"
           "  --type <selector=text>     Focus matching element and type UTF-8 text (ordered)\n"
           "  --scroll-y <px>            Dispatch vertical scroll delta in CSS pixels (ordered)\n"
           "  --query <selector>         Query CSS selector and print layout box\n"
           "  --enable-js                Enable QuickJS runtime and script execution\n"
           "  --fetch                    Enable HTTP/HTTPS subresource fetching\n"
           "  --wait-ms <N>              Event loop drain budget in ms\n"
           "  --max-ticks <N>            Max event loop tick iterations (default: 64)\n"
           "  --js-timeout-ms <N>        Per-eval QuickJS timeout (default: 2000)\n"
           "  --font <path>              Load TTF/OTF/WOFF/WOFF2 font (repeatable)\n"
           "  --system-font              Load OS fallback font when available\n"
           "  --scrollbars               Enable overflow scrollbar chrome\n"
           "  --dark                     Set prefers-color-scheme: dark\n"
           "  --console                  Print captured JS console output and errors\n"
           "  --profile                  Print stage timing and render counters\n"
           "  --json-report <out.json>   Write structured JSON render report\n"
           "  --connect-timeout-ms <N>   Network connect timeout (default: 10000)\n"
           "  --transfer-timeout-ms <N>  Network transfer timeout (default: 30000)\n"
           "  --subresource-budget-ms <N> Total subresource budget in ms (0=unlimited, default: 12000)\n"
           "  --max-response-mb <N>      Max HTTP response size in MiB (default: 16)\n"
           "  --max-font-mb <N>          Max font file size in MiB (default: 16)\n"
           "  --user-agent <str>         Custom HTTP User-Agent header\n"
           "  --snapshot-dir <dir>       Record/replay HTTP subresources in directory\n"
           "  --seed-random <u64>        Deterministic Math.random() PRNG seed\n"
           "  --no-tls-verify            Disable TLS certificate verification\n";
}

} /* namespace gravity::cli */

#endif /* GRAVITY_CLI_OPTIONS_HPP */
