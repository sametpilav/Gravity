#ifndef GRAVITY_CLI_REPORT_HPP
#define GRAVITY_CLI_REPORT_HPP

#include "gravity/engine/page.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::cli {

inline constexpr const char* aria_role_name(GravityAriaRole role) noexcept {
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

struct CliRenderReport {
    std::string input;
    std::string net_backend;
    std::vector<std::string> fonts_loaded;
    uint32_t width = 0U;
    uint32_t height = 0U;
    uint32_t ticks_executed = 0U;
    size_t dom_nodes = 0U;
    size_t display_commands = 0U;
    size_t a11y_nodes = 0U;
    size_t pending_tasks = 0U;
    size_t png_bytes = 0U;
    size_t ppm_bytes = 0U;
    size_t actions_executed = 0U;
    bool js_enabled = false;
    bool js_had_error = false;
    bool fetch_enabled = false;
    double load_ms = 0.0;
    double ticks_ms = 0.0;
    double render_ms = 0.0;
    double encode_ms = 0.0;
    double total_ms = 0.0;
    std::string js_error;
};

inline std::string json_escape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8U);
    for (const char ch : sv) {
        const unsigned char u = static_cast<unsigned char>(ch);
        switch (ch) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (u < 0x20U) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(u));
                    out.append(buf);
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

inline void print_profile(const CliRenderReport& r) {
    std::cout << "[gravity-profile] input=" << r.input
              << " viewport=" << r.width << "x" << r.height
              << " js=" << (r.js_enabled ? "on" : "off")
              << " fetch=" << (r.fetch_enabled ? "on" : "off")
              << (r.net_backend.empty() ? "" : (" net=" + r.net_backend))
              << " fonts=" << r.fonts_loaded.size()
              << "\n"
              << "[gravity-profile] nodes=" << r.dom_nodes
              << " display_cmds=" << r.display_commands
              << " ticks=" << r.ticks_executed
              << " pending=" << r.pending_tasks
              << " png_bytes=" << r.png_bytes
              << " ppm_bytes=" << r.ppm_bytes
              << "\n";
    char timing_buf[256]{};
    std::snprintf(timing_buf, sizeof(timing_buf),
                  "[gravity-profile] load_ms=%.2f ticks_ms=%.2f render_ms=%.2f encode_ms=%.2f total_ms=%.2f\n",
                  r.load_ms, r.ticks_ms, r.render_ms, r.encode_ms, r.total_ms);
    std::cout << timing_buf;
    for (const std::string& fp : r.fonts_loaded) {
        std::cout << "[gravity-profile] font=" << fp << "\n";
    }
    if (r.js_had_error) {
        std::cout << "[gravity-profile] js_error=" << r.js_error << "\n";
    }
}

inline bool write_json_report(const std::string& path, const CliRenderReport& r) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    char num_buf[256]{};
    std::snprintf(num_buf, sizeof(num_buf),
                  "  \"load_ms\": %.3f,\n  \"ticks_ms\": %.3f,\n"
                  "  \"render_ms\": %.3f,\n  \"encode_ms\": %.3f,\n  \"total_ms\": %.3f,\n",
                  r.load_ms, r.ticks_ms, r.render_ms, r.encode_ms, r.total_ms);

    ofs << "{\n"
        << "  \"input\": \"" << json_escape(r.input) << "\",\n"
        << "  \"net_backend\": \"" << json_escape(r.net_backend) << "\",\n"
        << "  \"viewport_width\": " << r.width << ",\n"
        << "  \"viewport_height\": " << r.height << ",\n"
        << "  \"js_enabled\": " << (r.js_enabled ? "true" : "false") << ",\n"
        << "  \"js_had_error\": " << (r.js_had_error ? "true" : "false") << ",\n"
        << "  \"js_error\": \"" << json_escape(r.js_error) << "\",\n"
        << "  \"fetch_enabled\": " << (r.fetch_enabled ? "true" : "false") << ",\n"
        << "  \"dom_nodes\": " << r.dom_nodes << ",\n"
        << "  \"display_commands\": " << r.display_commands << ",\n"
        << "  \"a11y_nodes\": " << r.a11y_nodes << ",\n"
        << "  \"ticks_executed\": " << r.ticks_executed << ",\n"
        << "  \"pending_tasks\": " << r.pending_tasks << ",\n"
        << "  \"png_bytes\": " << r.png_bytes << ",\n"
        << "  \"ppm_bytes\": " << r.ppm_bytes << ",\n"
        << "  \"fonts_loaded\": [";
    for (size_t i = 0U; i < r.fonts_loaded.size(); ++i) {
        if (i > 0U) ofs << ", ";
        ofs << "\"" << json_escape(r.fonts_loaded[i]) << "\"";
    }
    ofs << "],\n" << num_buf << "  \"ok\": true\n}\n";
    return static_cast<bool>(ofs);
}

inline bool write_a11y_json(const std::string& path,
                            const GravityAccessibilityTree* tree,
                            size_t* out_node_count = nullptr) {
    if (tree == nullptr) return false;
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    const size_t count = gravity_accessibility_tree_count(tree);
    if (out_node_count != nullptr) *out_node_count = count;

    auto safe_num = [](float v) noexcept -> double {
        return std::isfinite(v) ? static_cast<double>(v) : 0.0;
    };

    constexpr size_t kBoundsBufLen = 160U;
    ofs << "{\n"
        << "  \"node_count\": " << count << ",\n"
        << "  \"nodes\": [";
    bool first_node = true;
    for (size_t i = 0U; i < count; ++i) {
        GravityAccessibilityNode n{};
        if (!gravity_accessibility_tree_node_at(tree, i, &n)) continue;
        if (!first_node) ofs << ",";
        first_node = false;
        char bounds_buf[kBoundsBufLen]{};
        std::snprintf(bounds_buf, sizeof(bounds_buf),
                      "{\"x\": %.2f, \"y\": %.2f, \"width\": %.2f, \"height\": %.2f}",
                      safe_num(n.bounds.x), safe_num(n.bounds.y),
                      safe_num(n.bounds.width), safe_num(n.bounds.height));
        ofs << "\n    {\n"
            << "      \"index\": " << i << ",\n"
            << "      \"dom_node\": " << n.dom_node << ",\n"
            << "      \"role\": \"" << json_escape(aria_role_name(n.role)) << "\",\n"
            << "      \"heading_level\": " << static_cast<unsigned>(n.heading_level) << ",\n"
            << "      \"name\": \"" << json_escape(n.name) << "\",\n"
            << "      \"value\": \"" << json_escape(n.value) << "\",\n"
            << "      \"focusable\": " << (n.focusable ? "true" : "false") << ",\n"
            << "      \"focused\": " << (n.focused ? "true" : "false") << ",\n"
            << "      \"checked\": " << (n.checked ? "true" : "false") << ",\n"
            << "      \"disabled\": " << (n.disabled ? "true" : "false") << ",\n"
            << "      \"hidden\": " << (n.hidden ? "true" : "false") << ",\n"
            << "      \"bounds\": " << bounds_buf << ",\n"
            << "      \"parent_idx\": " << n.parent_idx << ",\n"
            << "      \"first_child_idx\": " << n.first_child_idx << ",\n"
            << "      \"next_sibling_idx\": " << n.next_sibling_idx << "\n"
            << "    }";
    }
    if (count > 0U) ofs << "\n  ";
    ofs << "]\n}\n";
    return static_cast<bool>(ofs);
}

} /* namespace gravity::cli */

#endif /* GRAVITY_CLI_REPORT_HPP */
