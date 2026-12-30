#include "cli_font_resolver.hpp"
#include "cli_options.hpp"
#include "cli_report.hpp"
#include "gravity/gravity.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using SteadyClock = std::chrono::steady_clock;

double elapsed_ms(SteadyClock::time_point start, SteadyClock::time_point end) noexcept {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

std::string path_to_file_url(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(path, ec);
    std::string s = ec ? path : abs.generic_string();
    if (!s.empty() && s.front() != '/') {
        return "file:///" + s;
    }
    return "file://" + s;
}

bool write_buffer_file(const std::string& path, const GravityOwnedBuffer& buf) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(buf.data), static_cast<std::streamsize>(buf.length));
    return static_cast<bool>(ofs);
}

const char* aria_role_name(GravityAriaRole role) noexcept {
    switch (role) {
        case GRAVITY_ARIA_DOCUMENT: return "document";
        case GRAVITY_ARIA_HEADING: return "heading";
        case GRAVITY_ARIA_REGION: return "region";
        case GRAVITY_ARIA_BANNER: return "banner";
        case GRAVITY_ARIA_NAVIGATION: return "navigation";
        case GRAVITY_ARIA_MAIN: return "main";
        case GRAVITY_ARIA_CONTENTINFO: return "contentinfo";
        case GRAVITY_ARIA_ARTICLE: return "article";
        case GRAVITY_ARIA_LIST: return "list";
        case GRAVITY_ARIA_LIST_ITEM: return "listitem";
        case GRAVITY_ARIA_LINK: return "link";
        case GRAVITY_ARIA_BUTTON: return "button";
        case GRAVITY_ARIA_CHECKBOX: return "checkbox";
        case GRAVITY_ARIA_RADIO: return "radio";
        case GRAVITY_ARIA_TEXTBOX: return "textbox";
        case GRAVITY_ARIA_COMBOBOX: return "combobox";
        case GRAVITY_ARIA_IMG: return "img";
        case GRAVITY_ARIA_TABLE: return "table";
        case GRAVITY_ARIA_ROW: return "row";
        case GRAVITY_ARIA_CELL: return "cell";
        case GRAVITY_ARIA_STATIC_TEXT: return "text";
        default: return "none";
    }
}

} /* namespace */

int main(int argc, char** argv) {
    using namespace gravity::cli;
    const SteadyClock::time_point t_start = SteadyClock::now();

    CliOptions opts{};
    std::string err;
    if (!parse_cli_options(argc, argv, opts, err)) {
        if (opts.show_help) {
            std::cout << "Gravity Standalone Web Engine v" << gravity::version() << "\n"
                      << usage_text();
            return 0;
        }
        std::cerr << err << "\n" << usage_text();
        return 1;
    }
    if (opts.show_help) {
        std::cout << "Gravity Standalone Web Engine v" << gravity::version() << "\n"
                  << usage_text();
        return 0;
    }

    CliRenderReport report{};
    report.input = !opts.url.empty() ? opts.url : opts.html_path;
    report.width = opts.width;
    report.height = opts.height;
    report.js_enabled = opts.enable_js;
    report.fetch_enabled = opts.enable_fetch || !opts.url.empty();

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = opts.width;
    cfg.viewport_height = opts.height;
    cfg.enable_scripting = opts.enable_js;
    cfg.enable_scrollbar_chrome = opts.enable_scrollbars;
    cfg.prefers_dark_color_scheme = opts.prefers_dark;
    cfg.subresource_budget_ms = opts.subresource_budget_ms;
    cfg.image_resample_filter = GRAVITY_IMAGE_RESAMPLE_AUTO;
    cfg.enable_subpixel_glyphs = true;
    cfg.has_deterministic_random_seed = opts.has_random_seed;
    cfg.deterministic_random_seed = opts.random_seed;
    if (!opts.snapshot_dir.empty()) {
        cfg.snapshot_dir_utf8 = opts.snapshot_dir.c_str();
    }

#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    gravity::BuiltinCodecs codecs;
    if (!codecs.valid()) {
        std::cerr << "Failed to initialize built-in codecs\n";
        return 1;
    }
    FontLoadSummary font_summary{};
    if (!load_cli_fonts(codecs, opts.font_paths, opts.system_font,
                        opts.max_font_mib * kBytesPerMiB, font_summary, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    report.fonts_loaded = font_summary.loaded_paths;
    cfg.image_port = codecs.image_port();
    cfg.glyph_port = codecs.glyph_port();
    cfg.text_port = codecs.text_port();
    cfg.shaping_port = codecs.shaping_port();
    cfg.font_loader_port = codecs.font_loader_port();
#else
    if (!opts.font_paths.empty() || opts.system_font) {
        std::cerr << "Built-in codecs are disabled in this build (GRAVITY_ENABLE_BUILTIN_CODECS=OFF)\n";
        return 1;
    }
#endif

#ifdef GRAVITY_HAVE_QUICKJS
    GravityQuickJsConfig qjs_cfg = gravity_script_quickjs_default_config();
    qjs_cfg.enable_console_capture = true;
    qjs_cfg.eval_timeout_ms = opts.js_timeout_ms;
    gravity::QuickJsRuntime qjs(&qjs_cfg);
    if (opts.enable_js) {
        if (!qjs.valid()) {
            std::cerr << "Failed to initialize QuickJS runtime\n";
            return 1;
        }
        cfg.script_port = qjs.port();
    }
#else
    if (opts.enable_js) {
        std::cerr << "QuickJS is disabled in this build (GRAVITY_ENABLE_QUICKJS=OFF)\n";
        return 1;
    }
#endif

#ifdef GRAVITY_HAVE_NET_CURL
    GravityNetCurlConfig net_cfg = gravity_net_curl_default_config();
    net_cfg.connect_timeout_ms = opts.connect_timeout_ms;
    net_cfg.transfer_timeout_ms = opts.transfer_timeout_ms;
    net_cfg.max_response_bytes = opts.max_response_mib * kBytesPerMiB;
    net_cfg.verify_tls_peer = !opts.allow_insecure_tls;
    net_cfg.enable_http_cache = true;
    net_cfg.max_connections_per_host =
        static_cast<uint32_t>(GRAVITY_NET_CURL_DEFAULT_MAX_CONNS_PER_HOST);
    net_cfg.max_total_connections =
        static_cast<uint32_t>(GRAVITY_NET_CURL_DEFAULT_MAX_TOTAL_CONNS);
    if (!opts.user_agent.empty()) {
        net_cfg.user_agent = opts.user_agent.c_str();
    }
    gravity::CurlTransport transport(&net_cfg);
    if (opts.enable_fetch || !opts.url.empty()) {
        if (!transport.valid()) {
            std::cerr << "Failed to initialize network transport\n";
            return 1;
        }
        cfg.transport = transport.port();
        report.net_backend = std::string(gravity::CurlTransport::backend_name());
    }
#else
    if (opts.enable_fetch || !opts.url.empty()) {
        std::cerr << "Network transport is disabled in this build (GRAVITY_ENABLE_NET_CURL=OFF)\n";
        return 1;
    }
#endif

    auto page = gravity::Page::create(&cfg);
    if (!page.valid()) {
        std::cerr << "Failed to initialize GravityPage\n";
        return 1;
    }

    const SteadyClock::time_point t_load0 = SteadyClock::now();
    GravityStatus load_st = GRAVITY_OK;
    if (!opts.url.empty()) {
        load_st = gravity_page_navigate(page.handle(), opts.url.c_str(), opts.url.size());
    } else {
        std::vector<uint8_t> html_bytes;
        if (!read_file_bounded(opts.html_path, opts.max_html_mib * kBytesPerMiB, html_bytes, err)) {
            std::cerr << err << "\n";
            return 1;
        }
        const std::string_view html_sv(reinterpret_cast<const char*>(html_bytes.data()),
                                       html_bytes.size());
        load_st = page.load_html(html_sv, path_to_file_url(opts.html_path));
    }
    const SteadyClock::time_point t_load1 = SteadyClock::now();
    report.load_ms = elapsed_ms(t_load0, t_load1);
    if (load_st != GRAVITY_OK) {
        std::cerr << "Failed to load document (status=" << static_cast<int>(load_st) << "): "
                  << report.input << "\n";
        return 1;
    }

    const SteadyClock::time_point t_tick0 = SteadyClock::now();
    uint32_t elapsed_budget_ms = 0U;
    const double tick_wall_cap_ms =
        static_cast<double>(opts.wait_ms) + static_cast<double>(opts.js_timeout_ms) * 2.0;
    while (report.ticks_executed < opts.max_ticks &&
           (gravity_page_pending_task_count(page.handle()) > 0U || elapsed_budget_ms < opts.wait_ms)) {
        const size_t prev_pending = gravity_page_pending_task_count(page.handle());
        const uint32_t step = (elapsed_budget_ms < opts.wait_ms) ? kDefaultTickStepMs : 0U;
        if (gravity_page_tick(page.handle(), step) != GRAVITY_OK) break;
        elapsed_budget_ms += step;
        ++report.ticks_executed;
        const size_t next_pending = gravity_page_pending_task_count(page.handle());
        if (step == 0U && (next_pending == 0U || next_pending >= prev_pending)) break;
        if (elapsed_ms(t_tick0, SteadyClock::now()) >= tick_wall_cap_ms) break;
    }
    const SteadyClock::time_point t_tick1 = SteadyClock::now();
    report.ticks_ms = elapsed_ms(t_tick0, t_tick1);
    report.pending_tasks = gravity_page_pending_task_count(page.handle());

    const SteadyClock::time_point t_render0 = SteadyClock::now();
    if (gravity_page_render(page.handle()) != GRAVITY_OK) {
        std::cerr << "Failed to render page\n";
        return 1;
    }
    const SteadyClock::time_point t_render1 = SteadyClock::now();
    report.render_ms = elapsed_ms(t_render0, t_render1);

    if (page.document() != nullptr) {
        report.dom_nodes = gravity_document_node_count(page.document());
    }
    if (const GravityDisplayList* dl = gravity_page_display_list(page.handle())) {
        report.display_commands = gravity_display_list_command_count(dl);
    }

#ifdef GRAVITY_HAVE_QUICKJS
    if (opts.enable_js && qjs.valid()) {
        const std::string_view jerr = qjs.last_error();
        if (!jerr.empty()) {
            report.js_had_error = true;
            report.js_error = std::string(jerr);
        }
        if (opts.print_console) {
            const std::string_view clog = qjs.console_log();
            if (!clog.empty()) {
                std::cout << "[console] " << clog;
                if (clog.back() != '\n') std::cout << "\n";
            }
            if (!jerr.empty()) {
                std::cerr << "[js-error] " << jerr << "\n";
            }
        }
    }
#endif

    if (opts.dump_dom && page.document() != nullptr) {
        GravityOwnedBuffer dump{};
        if (gravity_html_dump_tree(page.document(), GRAVITY_NODE_INVALID, nullptr, &dump) == GRAVITY_OK) {
            std::cout.write(reinterpret_cast<const char*>(dump.data),
                            static_cast<std::streamsize>(dump.length));
            gravity_owned_buffer_free(&dump);
        }
    }

    if (opts.dump_a11y) {
        GravityAccessibilityTree* a11y = nullptr;
        if (gravity_page_build_accessibility_tree(page.handle(), nullptr, &a11y) == GRAVITY_OK &&
            a11y != nullptr) {
            report.a11y_nodes = gravity_accessibility_tree_count(a11y);
            for (size_t i = 0U; i < report.a11y_nodes; ++i) {
                GravityAccessibilityNode n{};
                if (gravity_accessibility_tree_node_at(a11y, i, &n)) {
                    std::cout << "[a11y] #" << i << " role=" << aria_role_name(n.role)
                              << " name=\"" << n.name << "\" box=(" << n.bounds.x << ","
                              << n.bounds.y << "," << n.bounds.width << "x" << n.bounds.height
                              << ")\n";
                }
            }
            gravity_accessibility_tree_destroy(a11y);
        }
    }

    if (!opts.query_selector.empty()) {
        const GravityNodeId found = page.query_selector(opts.query_selector);
        if (found == GRAVITY_NODE_INVALID) {
            std::cout << "querySelector(\"" << opts.query_selector << "\"): not found\n";
        } else {
            const GravityBoxId bid = gravity_layout_box_for_node(page.layout(), found);
            GravityLayoutBoxView box{};
            if (gravity_layout_get_box(page.layout(), bid, &box)) {
                std::cout << "querySelector(\"" << opts.query_selector << "\"): node=" << found
                          << " box=(" << box.border_box.x << ", " << box.border_box.y << ", "
                          << box.border_box.width << "x" << box.border_box.height << ")\n";
            }
        }
    }

    const SteadyClock::time_point t_enc0 = SteadyClock::now();
    if (!opts.ppm_path.empty() && page.framebuffer() != nullptr) {
        GravityOwnedBuffer ppm{};
        if (gravity_framebuffer_write_ppm(page.framebuffer(), nullptr, &ppm) != GRAVITY_OK ||
            !write_buffer_file(opts.ppm_path, ppm)) {
            gravity_owned_buffer_free(&ppm);
            std::cerr << "Failed to write PPM output: " << opts.ppm_path << "\n";
            return 1;
        }
        report.ppm_bytes = ppm.length;
        gravity_owned_buffer_free(&ppm);
    }

    if (!opts.png_path.empty() && page.framebuffer() != nullptr) {
        GravityOwnedBuffer png{};
        if (gravity_framebuffer_write_png(page.framebuffer(), nullptr, &png) != GRAVITY_OK ||
            !write_buffer_file(opts.png_path, png)) {
            gravity_owned_buffer_free(&png);
            std::cerr << "Failed to write PNG output: " << opts.png_path << "\n";
            return 1;
        }
        report.png_bytes = png.length;
        gravity_owned_buffer_free(&png);
    }
    const SteadyClock::time_point t_enc1 = SteadyClock::now();
    report.encode_ms = elapsed_ms(t_enc0, t_enc1);
    report.total_ms = elapsed_ms(t_start, t_enc1);

    if (opts.profile) {
        print_profile(report);
    }
    if (!opts.json_report_path.empty()) {
        if (!write_json_report(opts.json_report_path, report)) {
            std::cerr << "Failed to write JSON report: " << opts.json_report_path << "\n";
            return 1;
        }
    }
    return 0;
}
