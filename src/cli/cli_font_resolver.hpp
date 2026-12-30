#ifndef GRAVITY_CLI_FONT_RESOLVER_HPP
#define GRAVITY_CLI_FONT_RESOLVER_HPP

#include "gravity/gravity.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::cli {

inline bool read_file_bounded(const std::string& path,
                              size_t max_bytes,
                              std::vector<uint8_t>& out_bytes,
                              std::string& out_error) {
    out_bytes.clear();
    out_error.clear();
    std::error_code ec;
    const auto fsz = std::filesystem::file_size(path, ec);
    if (ec) {
        out_error = "Failed to stat file: " + path;
        return false;
    }
    if (fsz > max_bytes) {
        out_error = "File exceeds configured size limit: " + path;
        return false;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        out_error = "Failed to open file: " + path;
        return false;
    }
    out_bytes.resize(static_cast<size_t>(fsz));
    if (!out_bytes.empty()) {
        ifs.read(reinterpret_cast<char*>(out_bytes.data()),
                 static_cast<std::streamsize>(out_bytes.size()));
        if (!ifs) {
            out_bytes.clear();
            out_error = "Failed to read file: " + path;
            return false;
        }
    }
    return true;
}

inline std::vector<std::string_view> system_font_candidates() noexcept {
#if defined(_WIN32)
    /* CSS Fonts 4 / HTML UA default: generic serif (Times New Roman on Windows) leads fallback order. */
    return {
        "C:\\Windows\\Fonts\\times.ttf",
        "C:\\Windows\\Fonts\\timesbd.ttf",
        "C:\\Windows\\Fonts\\timesi.ttf",
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\segoeuib.ttf",
        "C:\\Windows\\Fonts\\segoeuii.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "C:\\Windows\\Fonts\\arialbd.ttf",
        "C:\\Windows\\Fonts\\ariali.ttf",
        "C:\\Windows\\Fonts\\verdana.ttf",
        "C:\\Windows\\Fonts\\verdanab.ttf",
        "C:\\Windows\\Fonts\\verdanai.ttf",
        "C:\\Windows\\Fonts\\georgia.ttf",
        "C:\\Windows\\Fonts\\georgiab.ttf",
        "C:\\Windows\\Fonts\\georgiai.ttf",
        "C:\\Windows\\Fonts\\trebuc.ttf",
        "C:\\Windows\\Fonts\\trebucbd.ttf",
        "C:\\Windows\\Fonts\\trebucit.ttf",
        "C:\\Windows\\Fonts\\consola.ttf",
        "C:\\Windows\\Fonts\\consolab.ttf",
        "C:\\Windows\\Fonts\\consolai.ttf",
        "C:\\Windows\\Fonts\\cour.ttf",
        "C:\\Windows\\Fonts\\courbd.ttf",
        "C:\\Windows\\Fonts\\msyh.ttc",
        "C:\\Windows\\Fonts\\YuGothR.ttc",
        "C:\\Windows\\Fonts\\malgun.ttf",
        "C:\\Windows\\Fonts\\NotoSansArabic-Regular.ttf",
        "C:\\Windows\\Fonts\\seguiemj.ttf"
    };
#elif defined(__APPLE__)
    return {
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
        "/System/Library/Fonts/PingFang.ttc",
        "/System/Library/Fonts/Helvetica.ttc"
    };
#else
    return {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansArabic-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"
    };
#endif
}

#ifdef GRAVITY_HAVE_BUILTIN_CODECS
struct FontLoadSummary {
    size_t loaded_count = 0U;
    std::vector<std::string> loaded_paths;
};

inline bool load_cli_fonts(gravity::BuiltinCodecs& codecs,
                           const std::vector<std::string>& explicit_paths,
                           bool try_system_font,
                           size_t max_font_bytes,
                           FontLoadSummary& summary,
                           std::string& out_error) {
    summary = FontLoadSummary{};
    out_error.clear();

    std::vector<uint8_t> bytes;
    for (const std::string& p : explicit_paths) {
        if (!read_file_bounded(p, max_font_bytes, bytes, out_error)) {
            return false;
        }
        if (codecs.add_font(bytes) != GRAVITY_OK) {
            out_error = "Failed to parse font file: " + p;
            return false;
        }
        summary.loaded_paths.push_back(p);
        ++summary.loaded_count;
    }

    if (try_system_font && summary.loaded_count == 0U) {
        for (const std::string_view cand : system_font_candidates()) {
            std::error_code ec;
            if (!std::filesystem::exists(cand, ec) || ec) continue;
            std::string cand_err;
            if (!read_file_bounded(std::string(cand), max_font_bytes, bytes, cand_err)) continue;
            if (codecs.add_font(bytes) == GRAVITY_OK) {
                summary.loaded_paths.emplace_back(cand);
                ++summary.loaded_count;
            }
        }
    }
    return true;
}
#endif

} /* namespace gravity::cli */

#endif /* GRAVITY_CLI_FONT_RESOLVER_HPP */
