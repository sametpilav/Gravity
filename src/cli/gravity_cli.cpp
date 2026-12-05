#include "gravity/gravity.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {

std::string read_file_bytes(const std::string& path, bool& ok) {
    ok = false;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return {};
    ok = true;
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

void print_usage() {
    std::cout << "Gravity Standalone Web Engine v" << gravity::version() << "\n"
              << "Usage: gravity_cli --html <file> [--width N] [--height N] "
                 "[--dump-dom] [--query <selector>] [--ppm <out.ppm>]\n";
}

} /* namespace */

int main(int argc, char** argv) {
    std::string html_path;
    std::string query_sel;
    std::string ppm_path;
    uint32_t width = GRAVITY_DEFAULT_VIEWPORT_WIDTH;
    uint32_t height = GRAVITY_DEFAULT_VIEWPORT_HEIGHT;
    bool dump_dom = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        }
        if (arg == "--html" && i + 1 < argc) {
            html_path = argv[++i];
        } else if (arg == "--width" && i + 1 < argc) {
            width = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, GRAVITY_RADIX_DECIMAL));
        } else if (arg == "--height" && i + 1 < argc) {
            height = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, GRAVITY_RADIX_DECIMAL));
        } else if (arg == "--dump-dom") {
            dump_dom = true;
        } else if (arg == "--query" && i + 1 < argc) {
            query_sel = argv[++i];
        } else if (arg == "--ppm" && i + 1 < argc) {
            ppm_path = argv[++i];
        }
    }

    if (html_path.empty()) {
        print_usage();
        return 1;
    }

    bool ok = false;
    const std::string html = read_file_bytes(html_path, ok);
    if (!ok) {
        std::cerr << "Failed to open HTML file: " << html_path << "\n";
        return 1;
    }

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = width;
    cfg.viewport_height = height;
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    gravity::BuiltinCodecs codecs;
    if (codecs.valid()) {
        cfg.image_port = codecs.image_port();
        cfg.glyph_port = codecs.glyph_port();
        cfg.text_port = codecs.text_port();
    }
#endif
    auto page = gravity::Page::create(&cfg);
    if (!page.valid()) {
        std::cerr << "Failed to initialize GravityPage\n";
        return 1;
    }
    if (page.load_html(html, "file://" + html_path) != GRAVITY_OK) {
        std::cerr << "Failed to load/render HTML document\n";
        return 1;
    }

    if (dump_dom && page.document() != nullptr) {
        GravityOwnedBuffer dump{};
        if (gravity_html_dump_tree(page.document(), GRAVITY_NODE_INVALID, nullptr, &dump) == GRAVITY_OK) {
            std::cout.write(reinterpret_cast<const char*>(dump.data),
                            static_cast<std::streamsize>(dump.length));
            gravity_owned_buffer_free(&dump);
        }
    }

    if (!query_sel.empty()) {
        const GravityNodeId found = page.query_selector(query_sel);
        if (found == GRAVITY_NODE_INVALID) {
            std::cout << "querySelector(\"" << query_sel << "\"): not found\n";
        } else {
            const GravityBoxId bid = gravity_layout_box_for_node(page.layout(), found);
            GravityLayoutBoxView box{};
            if (gravity_layout_get_box(page.layout(), bid, &box)) {
                std::cout << "querySelector(\"" << query_sel << "\"): node=" << found
                          << " box=(" << box.border_box.x << ", " << box.border_box.y << ", "
                          << box.border_box.width << "x" << box.border_box.height << ")\n";
            }
        }
    }

    if (!ppm_path.empty() && page.framebuffer() != nullptr) {
        GravityOwnedBuffer ppm{};
        if (gravity_framebuffer_write_ppm(page.framebuffer(), nullptr, &ppm) == GRAVITY_OK) {
            std::ofstream ofs(ppm_path, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(ppm.data),
                      static_cast<std::streamsize>(ppm.length));
            gravity_owned_buffer_free(&ppm);
        }
    }

    return 0;
}
