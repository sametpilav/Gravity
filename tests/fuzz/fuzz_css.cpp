#include "gravity/gravity.h"

#include <cstddef>
#include <cstdint>

namespace {

constexpr size_t kMaxFuzzCssBytes = 65536U;

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (data == nullptr || size > kMaxFuzzCssBytes) {
        return 0;
    }

    const char* raw = reinterpret_cast<const char*>(data);

    GravityCssColor parsed_color{};
    (void)gravity_css_parse_color(raw, size, &parsed_color);

    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(raw, size, nullptr, &sel) == GRAVITY_OK && sel != nullptr) {
        gravity_css_selector_destroy(sel);
    }

    GravityCssStylesheet* sheet = nullptr;
    if (gravity_css_parse_stylesheet(raw, size, GRAVITY_CSS_ORIGIN_AUTHOR, nullptr, &sheet) == GRAVITY_OK &&
        sheet != nullptr) {
        GravityDocument* doc = nullptr;
        const char kDom[] = "<!DOCTYPE html><html><body><div id='a' class='b'><p>fuzz</p></div></body></html>";
        if (gravity_html_parse_utf8(kDom, sizeof(kDom) - 1U, nullptr, &doc) == GRAVITY_OK && doc != nullptr) {
            const GravityCssStylesheet* arr[1] = {sheet};
            GravityStyleTree* styles = nullptr;
            if (gravity_css_resolve_document_styles(doc, arr, 1U, nullptr, nullptr, &styles) == GRAVITY_OK &&
                styles != nullptr) {
                GravityLayoutOptions lopts = gravity_layout_default_options();
                GravityLayoutTree* layout = nullptr;
                if (gravity_layout_compute(doc, styles, &lopts, nullptr, &layout) == GRAVITY_OK &&
                    layout != nullptr) {
                    gravity_layout_destroy(layout);
                }
                gravity_css_style_tree_destroy(styles);
            }
            gravity_document_destroy(doc);
        }
        gravity_css_stylesheet_destroy(sheet);
    }
    return 0;
}
