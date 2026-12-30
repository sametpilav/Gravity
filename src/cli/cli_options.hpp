#ifndef GRAVITY_CLI_OPTIONS_HPP
#define GRAVITY_CLI_OPTIONS_HPP

#include "gravity/core/spec_constants.h"

#include <cstdint>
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

struct CliOptions {
    std::string html_path;
    std::string url;
    std::string query_selector;
    std::string ppm_path;
    std::string png_path;
    std::string json_report_path;
    std::string user_agent;
    std::string snapshot_dir;
    std::vector<std::string> font_paths;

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
           "  --dump-a11y                Print WAI-ARIA accessibility tree summary\n"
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
