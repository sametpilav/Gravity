#ifndef GRAVITY_CLI_REPORT_HPP
#define GRAVITY_CLI_REPORT_HPP

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::cli {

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

} /* namespace gravity::cli */

#endif /* GRAVITY_CLI_REPORT_HPP */
