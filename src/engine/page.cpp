#include "gravity/engine/page.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <string>
#include <vector>

struct PageScriptHostState {
    GravityPage* page = nullptr;
    GravityOwnedBuffer* reentrant_write_target = nullptr;
    std::string post_parse_document_write;
    std::vector<GravityNodeId> handled_scripts;
};

struct PageDecodedImage {
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> rgba;
};

struct GravityPage {
    const GravityAllocator* allocator = nullptr;
    GravityPageConfig config{};

    GravityUrl* url = nullptr;
    GravityDocument* document = nullptr;
    GravityDocument* active_parsing_doc = nullptr;
    GravityCspPolicy* csp = nullptr;
    std::vector<GravityCssStylesheet*> external_sheets;
    std::vector<PageDecodedImage> decoded_images;
    GravityStyleTree* styles = nullptr;
    GravityLayoutTree* layout = nullptr;
    GravityDisplayList* display_list = nullptr;
    GravityFramebuffer* framebuffer = nullptr;
    GravityDamageRegion last_damage{};
    GravityScriptCoordinator* scripts = nullptr;
    PageScriptHostState script_state{};
};

namespace {

std::string node_text_concat(const GravityDocument* doc, GravityNodeId elem) {
    std::string out;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, elem);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT) {
            const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
            if (sp.data != nullptr && sp.length > 0U) out.append(sp.data, sp.length);
        }
    }
    return out;
}

constexpr size_t kMaxCssImportFetches = 8U;
constexpr size_t kRgbaStride = 4U;

int base64_char_val(char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
    if (c >= '0' && c <= '9') return 52 + (c - '0');
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::vector<uint8_t> decode_base64(std::string_view in) {
    std::vector<uint8_t> out;
    uint32_t val = 0U;
    int bits = -8;
    for (const char c : in) {
        if (c == '=') break;
        const int d = base64_char_val(c);
        if (d < 0) continue;
        val = (val << 6U) + static_cast<uint32_t>(d);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((val >> bits) & 0xFFU));
            bits -= 8;
        }
    }
    return out;
}

int hex_digit_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool try_extract_data_uri(std::string_view uri, std::vector<uint8_t>& out_bytes) {
    if (!uri.starts_with("data:")) return false;
    const size_t comma = uri.find(',');
    if (comma == std::string_view::npos) return false;
    const std::string_view meta = uri.substr(5U, comma - 5U);
    const std::string_view payload = uri.substr(comma + 1U);
    if (meta.ends_with(";base64")) {
        out_bytes = decode_base64(payload);
    } else {
        out_bytes.clear();
        out_bytes.reserve(payload.size());
        for (size_t i = 0U; i < payload.size(); ++i) {
            if (payload[i] == '%' && i + 2U < payload.size()) {
                const int hi = hex_digit_val(payload[i + 1U]);
                const int lo = hex_digit_val(payload[i + 2U]);
                if (hi >= 0 && lo >= 0) {
                    out_bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
                    i += 2U;
                    continue;
                }
            }
            out_bytes.push_back(static_cast<uint8_t>(payload[i]));
        }
    }
    return !out_bytes.empty();
}

void collect_external_links_scripts_and_imgs(const GravityDocument* doc,
                                             GravityNodeId node,
                                             std::vector<std::string>& stylesheet_urls,
                                             std::vector<GravityNodeId>& script_nodes,
                                             std::vector<GravityNodeId>& img_nodes) {
    if (node == GRAVITY_NODE_INVALID) return;
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT) {
        const GravityAtom tag = gravity_dom_node_local_name(doc, node);
        if (tag == GRAVITY_ATOM_LINK) {
            GravityStrSpan rel{};
            GravityStrSpan href{};
            if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_REL, &rel) &&
                gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_HREF, &href) &&
                gravity_str_eq_ascii_ci(rel, {"stylesheet", 10U}) &&
                href.data != nullptr && href.length > 0U) {
                stylesheet_urls.emplace_back(href.data, href.length);
            }
        } else if (tag == GRAVITY_ATOM_SCRIPT) {
            script_nodes.push_back(node);
        } else if (tag == GRAVITY_ATOM_IMG) {
            img_nodes.push_back(node);
        }
    }
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        collect_external_links_scripts_and_imgs(doc, ch, stylesheet_urls, script_nodes, img_nodes);
    }
}

void clear_pipeline_artifacts(GravityPage* page, bool keep_document_and_url) {
    gravity_display_list_destroy(page->display_list);
    page->display_list = nullptr;

    gravity_css_style_tree_destroy(page->styles);
    page->styles = nullptr;

    if (!keep_document_and_url) {
        gravity_layout_destroy(page->layout);
        page->layout = nullptr;

        for (GravityCssStylesheet* s : page->external_sheets) {
            gravity_css_stylesheet_destroy(s);
        }
        page->external_sheets.clear();
        page->decoded_images.clear();

        gravity_script_coordinator_destroy(page->scripts);
        page->scripts = nullptr;

        gravity_csp_destroy(page->csp);
        page->csp = nullptr;

        gravity_document_destroy(page->document);
        page->document = nullptr;

        gravity_url_destroy(page->url);
        page->url = nullptr;
    }
}

GravityStatus rebuild_style_and_layout(GravityPage* page) {
    if (page->document == nullptr) return GRAVITY_ERR_INVALID_STATE;

    GravityLayoutTree* prev_layout = page->layout;
    page->layout = nullptr;
    clear_pipeline_artifacts(page, true);

    GravityCssResolveOptions copts = gravity_css_default_resolve_options();
    copts.viewport_width_px = static_cast<float>(page->config.viewport_width);
    copts.viewport_height_px = static_cast<float>(page->config.viewport_height);
    copts.root_font_px = page->config.root_font_px;
    copts.prefers_dark_color_scheme = page->config.prefers_dark_color_scheme;

    GravityStatus st = gravity_css_resolve_document_styles(
        page->document,
        page->external_sheets.empty()
            ? nullptr
            : const_cast<const GravityCssStylesheet* const*>(page->external_sheets.data()),
        page->external_sheets.size(), &copts, page->allocator, &page->styles);
    if (st != GRAVITY_OK) {
        gravity_layout_destroy(prev_layout);
        return st;
    }

    std::vector<GravityNodeIntrinsicSize> intr_sizes;
    intr_sizes.reserve(page->decoded_images.size());
    for (const auto& di : page->decoded_images) {
        intr_sizes.push_back(GravityNodeIntrinsicSize{
            di.dom_node, static_cast<float>(di.width), static_cast<float>(di.height)});
    }

    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = static_cast<float>(page->config.viewport_width);
    lopts.viewport_height_px = static_cast<float>(page->config.viewport_height);
    lopts.text_port = page->config.text_port;
    if (!intr_sizes.empty()) {
        lopts.intrinsic_sizes = intr_sizes.data();
        lopts.intrinsic_size_count = intr_sizes.size();
    }

    st = gravity_layout_compute(page->document, page->styles, &lopts, page->allocator, &page->layout);
    if (st != GRAVITY_OK) {
        gravity_layout_destroy(prev_layout);
        return st;
    }

    page->last_damage = gravity_paint_compute_damage(
        prev_layout, page->layout, page->config.viewport_width, page->config.viewport_height);
    gravity_layout_destroy(prev_layout);

    std::vector<GravityNodeImageBinding> img_bindings;
    img_bindings.reserve(page->decoded_images.size());
    for (const auto& di : page->decoded_images) {
        img_bindings.push_back(GravityNodeImageBinding{
            di.dom_node, di.width, di.height, di.rgba.data(), di.rgba.size()});
    }
    st = gravity_paint_build_display_list_ex(
        page->layout, img_bindings.empty() ? nullptr : img_bindings.data(), img_bindings.size(),
        page->allocator, &page->display_list);
    return st;
}

void fetch_linked_stylesheets(GravityPage* page, const std::vector<std::string>& initial_urls) {
    if (page->config.transport.execute == nullptr) return;
    std::vector<std::string> queue = initial_urls;
    std::vector<std::string> visited;
    size_t idx = 0U;
    while (idx < queue.size() && page->external_sheets.size() < kMaxCssImportFetches) {
        const std::string raw = queue[idx++];
        if (std::find(visited.begin(), visited.end(), raw) != visited.end()) continue;
        visited.push_back(raw);

        GravityUrl* resolved = nullptr;
        if (gravity_url_parse(raw.data(), raw.size(), page->url, page->allocator, &resolved) !=
            GRAVITY_OK) {
            continue;
        }
        if (page->csp != nullptr &&
            !gravity_csp_allows_url(page->csp, GRAVITY_CSP_STYLE_SRC, resolved)) {
            gravity_url_destroy(resolved);
            continue;
        }
        const GravityStrSpan href = gravity_url_href(resolved);
        GravityHttpRequest* req = nullptr;
        if (gravity_net_request_create(GRAVITY_HTTP_GET, href.data, href.length, page->allocator,
                                       &req) == GRAVITY_OK) {
            if (page->url != nullptr) gravity_net_request_set_origin(req, page->url);
            gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_CORS,
                                         GRAVITY_CREDENTIALS_SAME_ORIGIN);
            GravityHttpResponse* resp = nullptr;
            if (gravity_net_fetch(req, &page->config.transport, page->allocator, &resp) ==
                GRAVITY_OK) {
                if (gravity_net_response_status(resp) >= GRAVITY_HTTP_STATUS_OK &&
                    gravity_net_response_status(resp) < 300U) {
                    size_t body_len = 0U;
                    const uint8_t* body = gravity_net_response_body(resp, &body_len);
                    GravityCssStylesheet* sheet = nullptr;
                    if (body != nullptr && body_len > 0U &&
                        gravity_css_parse_stylesheet(reinterpret_cast<const char*>(body), body_len,
                                                     GRAVITY_CSS_ORIGIN_AUTHOR, page->allocator,
                                                     &sheet) == GRAVITY_OK) {
                        const size_t n_imp = gravity_css_stylesheet_import_count(sheet);
                        for (size_t ii = 0U; ii < n_imp; ++ii) {
                            const GravityStrSpan isp = gravity_css_stylesheet_import_at(sheet, ii);
                            if (isp.data != nullptr && isp.length > 0U) {
                                queue.emplace_back(isp.data, isp.length);
                            }
                        }
                        page->external_sheets.push_back(sheet);
                    }
                }
                gravity_net_response_destroy(resp);
            }
            gravity_net_request_destroy(req);
        }
        gravity_url_destroy(resolved);
    }
}

void fetch_and_decode_page_images(GravityPage* page, const std::vector<GravityNodeId>& img_nodes) {
    if (page == nullptr || page->document == nullptr ||
        page->config.image_port.decode_image == nullptr) {
        return;
    }
    for (const GravityNodeId node : img_nodes) {
        GravityStrSpan src{};
        if (!gravity_dom_element_get_attr(page->document, node, GRAVITY_ATOM_ATTR_SRC, &src) ||
            src.data == nullptr || src.length == 0U) {
            continue;
        }
        std::vector<uint8_t> encoded;
        const std::string_view src_sv(src.data, src.length);
        if (!try_extract_data_uri(src_sv, encoded)) {
            if (page->config.transport.execute == nullptr) continue;
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(src.data, src.length, page->url, page->allocator, &resolved) !=
                GRAVITY_OK) {
                continue;
            }
            const bool allowed =
                (page->csp == nullptr ||
                 gravity_csp_allows_url(page->csp, GRAVITY_CSP_IMG_SRC, resolved));
            if (allowed) {
                const GravityStrSpan href = gravity_url_href(resolved);
                GravityHttpRequest* req = nullptr;
                if (gravity_net_request_create(GRAVITY_HTTP_GET, href.data, href.length,
                                               page->allocator, &req) == GRAVITY_OK) {
                    GravityHttpResponse* resp = nullptr;
                    if (gravity_net_fetch(req, &page->config.transport, page->allocator, &resp) ==
                        GRAVITY_OK) {
                        if (gravity_net_response_status(resp) >= GRAVITY_HTTP_STATUS_OK &&
                            gravity_net_response_status(resp) < 300U) {
                            size_t bl = 0U;
                            const uint8_t* bd = gravity_net_response_body(resp, &bl);
                            if (bd != nullptr && bl > 0U) encoded.assign(bd, bd + bl);
                        }
                        gravity_net_response_destroy(resp);
                    }
                    gravity_net_request_destroy(req);
                }
            }
            gravity_url_destroy(resolved);
        }

        if (encoded.empty()) continue;
        uint32_t iw = 0U, ih = 0U;
        uint8_t* rgba = nullptr;
        size_t rgba_len = 0U;
        if (page->config.image_port.decode_image(
                encoded.data(), encoded.size(), &iw, &ih, &rgba, &rgba_len,
                page->config.image_port.user_ctx) == GRAVITY_OK &&
            rgba != nullptr && iw > 0U && ih > 0U &&
            rgba_len >= static_cast<size_t>(iw) * ih * kRgbaStride) {
            PageDecodedImage pdi;
            pdi.dom_node = node;
            pdi.width = iw;
            pdi.height = ih;
            pdi.rgba.assign(rgba, rgba + static_cast<size_t>(iw) * ih * kRgbaStride);
            page->decoded_images.push_back(std::move(pdi));
        }
        if (rgba != nullptr && page->config.image_port.free_image != nullptr) {
            page->config.image_port.free_image(rgba, rgba_len, page->config.image_port.user_ctx);
        }
    }
}

constexpr std::string_view kDeferAttr = "defer";
constexpr std::string_view kAsyncAttr = "async";
constexpr std::string_view kBodySelector = "body";
constexpr std::string_view kDomContentLoadedEvent = "DOMContentLoaded";
constexpr size_t kOwnedBufferInitialCapacity = 64U;
constexpr size_t kOwnedBufferGrowthFactor = 2U;

void run_single_script_node(GravityPage* page,
                            GravityDocument* doc,
                            GravityNodeId sn,
                            const char* inline_text,
                            size_t inline_len,
                            GravityOwnedBuffer* reentrant_write_target) {
    if (page == nullptr || page->scripts == nullptr || doc == nullptr ||
        sn == GRAVITY_NODE_INVALID) {
        return;
    }
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom defer_atom =
        gravity_atom_lookup(atoms, kDeferAttr.data(), kDeferAttr.size()) != GRAVITY_ATOM_INVALID
            ? gravity_atom_lookup(atoms, kDeferAttr.data(), kDeferAttr.size())
            : gravity_atom_intern(atoms, kDeferAttr.data(), kDeferAttr.size());
    const GravityAtom async_atom =
        gravity_atom_lookup(atoms, kAsyncAttr.data(), kAsyncAttr.size()) != GRAVITY_ATOM_INVALID
            ? gravity_atom_lookup(atoms, kAsyncAttr.data(), kAsyncAttr.size())
            : gravity_atom_intern(atoms, kAsyncAttr.data(), kAsyncAttr.size());

    GravityStrSpan sp{};
    const bool is_defer = gravity_dom_element_get_attr(doc, sn, defer_atom, &sp);
    const bool is_async = gravity_dom_element_get_attr(doc, sn, async_atom, &sp);

    GravityStrSpan src{};
    std::string source_code;
    std::string source_url;
    if (gravity_dom_element_get_attr(doc, sn, GRAVITY_ATOM_ATTR_SRC, &src) &&
        src.length > 0U && page->config.transport.execute != nullptr) {
        GravityUrl* resolved = nullptr;
        if (gravity_url_parse(src.data, src.length, page->url, page->allocator, &resolved) ==
            GRAVITY_OK) {
            const bool allowed =
                (page->csp == nullptr ||
                 gravity_csp_allows_url(page->csp, GRAVITY_CSP_SCRIPT_SRC, resolved));
            if (allowed) {
                const GravityStrSpan href = gravity_url_href(resolved);
                source_url.assign(href.data, href.length);
                GravityHttpRequest* req = nullptr;
                if (gravity_net_request_create(GRAVITY_HTTP_GET, href.data, href.length,
                                               page->allocator, &req) == GRAVITY_OK) {
                    GravityHttpResponse* resp = nullptr;
                    if (gravity_net_fetch(req, &page->config.transport, page->allocator, &resp) ==
                        GRAVITY_OK) {
                        size_t bl = 0U;
                        const uint8_t* bd = gravity_net_response_body(resp, &bl);
                        if (bd != nullptr && bl > 0U) {
                            source_code.assign(reinterpret_cast<const char*>(bd), bl);
                        }
                        gravity_net_response_destroy(resp);
                    }
                    gravity_net_request_destroy(req);
                }
            }
            gravity_url_destroy(resolved);
        }
    } else if (inline_text != nullptr && inline_len > 0U) {
        source_code.assign(inline_text, inline_len);
    } else {
        source_code = node_text_concat(doc, sn);
    }

    if (source_code.empty()) return;

    if (!is_defer) {
        page->script_state.reentrant_write_target = reentrant_write_target;
    }
    gravity_script_execute_inline_or_queue(
        page->scripts, source_code.data(), source_code.size(),
        source_url.empty() ? nullptr : source_url.c_str(), is_defer, is_async);
    page->script_state.reentrant_write_target = nullptr;
}

GravityStatus append_owned_buffer_utf8(const GravityAllocator* alloc,
                                       GravityOwnedBuffer* buf,
                                       const char* data,
                                       size_t len) {
    if (buf == nullptr || data == nullptr || len == 0U) return GRAVITY_OK;
    size_t new_len = 0U;
    size_t needed_cap = 0U;
    if (!gravity_checked_add_size(buf->length, len, &new_len) ||
        !gravity_checked_add_size(new_len, 1U, &needed_cap)) {
        return GRAVITY_ERR_OVERFLOW;
    }
    if (needed_cap > buf->capacity) {
        size_t next_cap = buf->capacity == 0U ? kOwnedBufferInitialCapacity : buf->capacity;
        while (next_cap < needed_cap) {
            size_t doubled = 0U;
            if (!gravity_checked_mul_size(next_cap, kOwnedBufferGrowthFactor, &doubled)) {
                next_cap = needed_cap;
                break;
            }
            next_cap = doubled;
        }
        uint8_t* grown = static_cast<uint8_t*>(gravity_realloc_aligned(
            alloc, buf->data, buf->capacity, next_cap, alignof(uint8_t)));
        if (grown == nullptr) return GRAVITY_ERR_OOM;
        buf->data = grown;
        buf->capacity = next_cap;
        buf->allocator = alloc;
    }
    std::memcpy(buf->data + buf->length, data, len);
    buf->length = new_len;
    buf->data[buf->length] = '\0';
    return GRAVITY_OK;
}

void ensure_page_script_coordinator(GravityPage* page) {
    if (page == nullptr || !page->config.enable_scripting ||
        page->config.script_port.create_vm == nullptr || page->scripts != nullptr) {
        return;
    }
    page->script_state.page = page;
    page->script_state.reentrant_write_target = nullptr;
    page->script_state.post_parse_document_write.clear();
    page->script_state.handled_scripts.clear();

    GravityScriptHostCallbacks host{};
    host.host_ctx = &page->script_state;
    host.document_write = [](const char* html, size_t len, void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || html == nullptr || len == 0U) return GRAVITY_OK;
        if (hs->reentrant_write_target != nullptr && hs->page != nullptr) {
            return append_owned_buffer_utf8(
                hs->page->allocator, hs->reentrant_write_target, html, len);
        }
        hs->post_parse_document_write.append(html, len);
        return GRAVITY_OK;
    };
    host.query_selector = [](const char* sel, size_t len, void* ctx) -> GravityNodeId {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        return (hs != nullptr && hs->page != nullptr)
                   ? gravity_page_query_selector(hs->page, sel, len)
                   : GRAVITY_NODE_INVALID;
    };
    host.get_document = [](void* ctx) -> GravityDocument* {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return nullptr;
        return hs->page->document != nullptr ? hs->page->document
                                             : hs->page->active_parsing_doc;
    };
    host.fetch_url = [](const char* url_utf8,
                        size_t url_len,
                        const char* method_utf8,
                        size_t method_len,
                        const uint8_t* body,
                        size_t body_len,
                        uint16_t* out_status,
                        const GravityAllocator* alloc,
                        GravityOwnedBuffer* out_body,
                        void* ctx) -> GravityStatus {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || url_utf8 == nullptr || url_len == 0U ||
            out_body == nullptr) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        if (hs->page->config.transport.execute == nullptr) {
            return GRAVITY_ERR_INVALID_STATE;
        }
        GravityUrl* resolved = nullptr;
        GravityStatus st =
            gravity_url_parse(url_utf8, url_len, hs->page->url, hs->page->allocator, &resolved);
        if (st != GRAVITY_OK) return st;

        if (hs->page->csp != nullptr &&
            !gravity_csp_allows_url(hs->page->csp, GRAVITY_CSP_CONNECT_SRC, resolved)) {
            gravity_url_destroy(resolved);
            return GRAVITY_ERR_SECURITY_BLOCKED;
        }

        GravityHttpMethod method = GRAVITY_HTTP_GET;
        if (method_utf8 != nullptr && method_len > 0U) {
            const std::string_view ms(method_utf8, method_len);
            if (ms == "POST" || ms == "post") method = GRAVITY_HTTP_POST;
            else if (ms == "PUT" || ms == "put") method = GRAVITY_HTTP_PUT;
            else if (ms == "DELETE" || ms == "delete") method = GRAVITY_HTTP_DELETE;
            else if (ms == "HEAD" || ms == "head") method = GRAVITY_HTTP_HEAD;
            else if (ms == "OPTIONS" || ms == "options") method = GRAVITY_HTTP_OPTIONS;
            else if (ms == "PATCH" || ms == "patch") method = GRAVITY_HTTP_PATCH;
        }

        const GravityStrSpan href = gravity_url_href(resolved);
        GravityHttpRequest* req = nullptr;
        st = gravity_net_request_create(method, href.data, href.length, hs->page->allocator, &req);
        gravity_url_destroy(resolved);
        if (st != GRAVITY_OK) return st;

        if (hs->page->url != nullptr) {
            gravity_net_request_set_origin(req, hs->page->url);
            gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_CORS,
                                         GRAVITY_CREDENTIALS_SAME_ORIGIN);
        }
        (void)body;
        (void)body_len;

        GravityHttpResponse* resp = nullptr;
        st = gravity_net_fetch(req, &hs->page->config.transport, hs->page->allocator, &resp);
        gravity_net_request_destroy(req);
        if (st != GRAVITY_OK) return st;

        if (out_status != nullptr) {
            *out_status = gravity_net_response_status(resp);
        }
        size_t rlen = 0U;
        const uint8_t* rbytes = gravity_net_response_body(resp, &rlen);
        const GravityAllocator* dst_alloc =
            alloc != nullptr ? alloc : hs->page->allocator;
        std::memset(out_body, 0, sizeof(*out_body));
        const GravityStatus ast = append_owned_buffer_utf8(
            dst_alloc, out_body, reinterpret_cast<const char*>(rbytes), rlen);
        gravity_net_response_destroy(resp);
        return ast;
    };
    host.invalidate_layout = [](void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GRAVITY_ERR_INVALID_ARG;
        if (hs->page->document == nullptr) return GRAVITY_OK;
        return gravity_page_invalidate_and_relayout(hs->page);
    };

    gravity_script_coordinator_create(
        &page->config.script_port, &host, page->allocator, &page->scripts);
}

GravityStatus on_page_script_end(GravityDocument* doc,
                                 GravityNodeId script_elem,
                                 const char* text,
                                 size_t text_len,
                                 GravityOwnedBuffer* out_document_write,
                                 void* user_ctx) {
    auto* page = static_cast<GravityPage*>(user_ctx);
    if (page == nullptr || page->scripts == nullptr || doc == nullptr) return GRAVITY_OK;
    page->script_state.handled_scripts.push_back(script_elem);
    GravityDocument* prev = page->active_parsing_doc;
    page->active_parsing_doc = doc;
    run_single_script_node(page, doc, script_elem, text, text_len, out_document_write);
    page->active_parsing_doc = prev;
    return GRAVITY_OK;
}

void run_page_scripts(GravityPage* page, const std::vector<GravityNodeId>& script_nodes) {
    if (page == nullptr || !page->config.enable_scripting ||
        page->config.script_port.create_vm == nullptr || page->document == nullptr) {
        return;
    }
    ensure_page_script_coordinator(page);
    if (page->scripts == nullptr) return;

    for (const GravityNodeId sn : script_nodes) {
        if (std::find(page->script_state.handled_scripts.begin(),
                      page->script_state.handled_scripts.end(),
                      sn) != page->script_state.handled_scripts.end()) {
            continue;
        }
        page->script_state.handled_scripts.push_back(sn);
        run_single_script_node(page, page->document, sn, nullptr, 0U, nullptr);
    }

    gravity_script_flush_deferred_and_dom_ready(page->scripts, page->document);

    const GravityNodeId doc_elem = gravity_document_element(page->document);
    const GravityNodeId ready_target =
        (doc_elem != GRAVITY_NODE_INVALID) ? doc_elem : gravity_document_root(page->document);
    if (ready_target != GRAVITY_NODE_INVALID) {
        GravityDomEvent ready_ev{};
        ready_ev.type = kDomContentLoadedEvent.data();
        ready_ev.type_len = kDomContentLoadedEvent.size();
        ready_ev.bubbles = true;
        ready_ev.cancelable = false;
        gravity_dom_dispatch_event(page->document, ready_target, &ready_ev);
    }

    if (!page->script_state.post_parse_document_write.empty()) {
        const GravityNodeId body =
            gravity_page_query_selector(page, kBodySelector.data(), kBodySelector.size());
        if (body != GRAVITY_NODE_INVALID) {
            GravityNodeId frag = GRAVITY_NODE_INVALID;
            if (gravity_html_parse_fragment_utf8(
                    page->document, body, page->script_state.post_parse_document_write.data(),
                    page->script_state.post_parse_document_write.size(), nullptr, &frag) ==
                    GRAVITY_OK &&
                frag != GRAVITY_NODE_INVALID) {
                GravityNodeId ch = gravity_dom_node_first_child(page->document, frag);
                while (ch != GRAVITY_NODE_INVALID) {
                    const GravityNodeId next = gravity_dom_node_next_sibling(page->document, ch);
                    gravity_dom_append_child(page->document, body, ch);
                    ch = next;
                }
            }
        }
        page->script_state.post_parse_document_write.clear();
    }
}

} /* namespace */

extern "C" {

GravityPageConfig gravity_page_default_config(void) {
    GravityPageConfig cfg{};
    cfg.viewport_width = GRAVITY_DEFAULT_VIEWPORT_WIDTH;
    cfg.viewport_height = GRAVITY_DEFAULT_VIEWPORT_HEIGHT;
    cfg.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    cfg.prefers_dark_color_scheme = false;
    cfg.enable_scripting = true;
    return cfg;
}

GravityPage* gravity_page_create(const GravityPageConfig* config) {
    const GravityPageConfig cfg = config != nullptr ? *config : gravity_page_default_config();
    const GravityAllocator* alloc =
        cfg.allocator != nullptr ? cfg.allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityPage), alignof(GravityPage));
    if (mem == nullptr) return nullptr;

    auto* page = new (mem) GravityPage();
    page->allocator = alloc;
    page->config = cfg;
    if (page->config.viewport_width == 0U) page->config.viewport_width = GRAVITY_DEFAULT_VIEWPORT_WIDTH;
    if (page->config.viewport_height == 0U) page->config.viewport_height = GRAVITY_DEFAULT_VIEWPORT_HEIGHT;
    if (page->config.root_font_px <= 0.0F) {
        page->config.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    }

    if (gravity_framebuffer_create(page->config.viewport_width, page->config.viewport_height, alloc,
                                   &page->framebuffer) != GRAVITY_OK) {
        gravity_page_destroy(page);
        return nullptr;
    }
    return page;
}

void gravity_page_destroy(GravityPage* page) {
    if (page == nullptr) return;
    clear_pipeline_artifacts(page, false);
    gravity_framebuffer_destroy(page->framebuffer);
    page->framebuffer = nullptr;

    const GravityAllocator* alloc = page->allocator;
    page->~GravityPage();
    gravity_free_aligned(alloc, page, sizeof(GravityPage), alignof(GravityPage));
}

GravityStatus gravity_page_load_html(GravityPage* page,
                                     const uint8_t* html_bytes,
                                     size_t html_len,
                                     const char* base_url_utf8,
                                     size_t base_url_len) {
    if (page == nullptr || (html_bytes == nullptr && html_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    GravityCspPolicy* preserved_csp = page->csp;
    page->csp = nullptr;
    clear_pipeline_artifacts(page, false);
    page->csp = preserved_csp;

    if (base_url_utf8 != nullptr && base_url_len > 0U) {
        const GravityStatus ust = gravity_url_parse(base_url_utf8, base_url_len, nullptr,
                                                    page->allocator, &page->url);
        if (ust != GRAVITY_OK) return ust;
    }

    if (page->config.preload_sink.emit != nullptr && html_bytes != nullptr && html_len > 0U) {
        gravity_html_speculative_scan(reinterpret_cast<const char*>(html_bytes), html_len,
                                      &page->config.preload_sink);
    }

    GravityHtmlParseOptions hopts = gravity_html_default_options();
    hopts.allocator = page->allocator;
    hopts.diagnostic_sink = page->config.diagnostic_sink;
    hopts.scripting_enabled = page->config.enable_scripting;

    ensure_page_script_coordinator(page);
    if (page->scripts != nullptr) {
        hopts.on_script_end = &on_page_script_end;
        hopts.script_ctx = page;
    }

    const GravityStatus pst =
        gravity_html_parse_bytes(html_bytes, html_len, &hopts, &page->document);
    page->active_parsing_doc = nullptr;
    if (pst != GRAVITY_OK) return pst;

    std::vector<std::string> sheet_urls;
    std::vector<GravityNodeId> script_nodes;
    std::vector<GravityNodeId> img_nodes;
    collect_external_links_scripts_and_imgs(
        page->document, gravity_document_root(page->document), sheet_urls, script_nodes, img_nodes);
    fetch_linked_stylesheets(page, sheet_urls);
    run_page_scripts(page, script_nodes);

    sheet_urls.clear();
    script_nodes.clear();
    img_nodes.clear();
    collect_external_links_scripts_and_imgs(
        page->document, gravity_document_root(page->document), sheet_urls, script_nodes, img_nodes);
    fetch_and_decode_page_images(page, img_nodes);

    const GravityStatus st = rebuild_style_and_layout(page);
    if (st != GRAVITY_OK) return st;
    gravity_dom_clear_dirty_subtree(page->document, gravity_document_root(page->document));
    return gravity_page_render(page);
}

GravityStatus gravity_page_navigate(GravityPage* page,
                                    const char* url_utf8,
                                    size_t url_len) {
    if (page == nullptr || url_utf8 == nullptr || url_len == 0U ||
        page->config.transport.execute == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityHttpRequest* req = nullptr;
    GravityStatus st = gravity_net_request_create(GRAVITY_HTTP_GET, url_utf8, url_len,
                                                  page->allocator, &req);
    if (st != GRAVITY_OK) return st;
    gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_NAVIGATE, GRAVITY_CREDENTIALS_SAME_ORIGIN);

    GravityHttpResponse* resp = nullptr;
    st = gravity_net_fetch(req, &page->config.transport, page->allocator, &resp);
    if (st != GRAVITY_OK) {
        gravity_net_request_destroy(req);
        return st;
    }

    gravity_csp_destroy(page->csp);
    page->csp = nullptr;
    GravityStrSpan csp_val{};
    if (gravity_net_response_get_header(resp, "content-security-policy", 23U, &csp_val) &&
        csp_val.length > 0U) {
        gravity_csp_parse(csp_val.data, csp_val.length, gravity_net_request_url(req),
                          page->allocator, &page->csp);
    }

    const GravityStrSpan href = gravity_url_href(gravity_net_request_url(req));
    size_t body_len = 0U;
    const uint8_t* body = gravity_net_response_body(resp, &body_len);
    const GravityStatus load_st =
        gravity_page_load_html(page, body, body_len, href.data, href.length);

    gravity_net_response_destroy(resp);
    gravity_net_request_destroy(req);
    return load_st;
}

GravityStatus gravity_page_resize(GravityPage* page, uint32_t width, uint32_t height) {
    if (page == nullptr || width == 0U || height == 0U) return GRAVITY_ERR_INVALID_ARG;
    if (width != page->config.viewport_width || height != page->config.viewport_height) {
        GravityFramebuffer* next_fb = nullptr;
        const GravityStatus fbs =
            gravity_framebuffer_create(width, height, page->allocator, &next_fb);
        if (fbs != GRAVITY_OK) return fbs;
        gravity_framebuffer_destroy(page->framebuffer);
        page->framebuffer = next_fb;
        page->config.viewport_width = width;
        page->config.viewport_height = height;
    }
    if (page->document == nullptr) return GRAVITY_OK;
    const GravityStatus st = rebuild_style_and_layout(page);
    if (st != GRAVITY_OK) return st;
    return gravity_page_render(page);
}

GravityStatus gravity_page_render(GravityPage* page) {
    if (page == nullptr || page->display_list == nullptr || page->framebuffer == nullptr) {
        return GRAVITY_ERR_INVALID_STATE;
    }
    gravity_framebuffer_clear(
        page->framebuffer,
        GravityCssColor{static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX),
                        static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX),
                        static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX),
                        static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)});
    GravityRasterizeOptions ropts{};
    ropts.glyph_port = page->config.glyph_port;
    ropts.job_system = page->config.job_system;
    return gravity_paint_rasterize_ex(page->display_list, nullptr, &ropts, page->framebuffer);
}

GravityStatus gravity_page_invalidate_and_relayout(GravityPage* page) {
    if (page == nullptr || page->document == nullptr) return GRAVITY_ERR_INVALID_STATE;
    const GravityNodeId root = gravity_document_root(page->document);
    const uint32_t dirty = gravity_dom_node_dirty_flags(page->document, root);
    if (dirty == GRAVITY_DIRTY_NONE && page->styles != nullptr && page->layout != nullptr &&
        page->display_list != nullptr) {
        page->last_damage =
            GravityDamageRegion{GravityRect{0.0F, 0.0F, 0.0F, 0.0F}, true, 0U};
        return GRAVITY_OK;
    }

    if ((dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) == 0U &&
        (dirty & GRAVITY_DIRTY_PAINT) != 0U && page->layout != nullptr) {
        gravity_display_list_destroy(page->display_list);
        page->display_list = nullptr;
        const GravityStatus dls =
            gravity_paint_build_display_list(page->layout, page->allocator, &page->display_list);
        if (dls != GRAVITY_OK) return dls;
        page->last_damage = GravityDamageRegion{
            GravityRect{0.0F, 0.0F, static_cast<float>(page->config.viewport_width),
                        static_cast<float>(page->config.viewport_height)},
            false, 1U};
        gravity_dom_clear_dirty_subtree(page->document, root);
        return gravity_page_render(page);
    }

    const GravityStatus st = rebuild_style_and_layout(page);
    if (st != GRAVITY_OK) return st;
    gravity_dom_clear_dirty_subtree(page->document, root);
    return gravity_page_render(page);
}

const GravityDocument* gravity_page_document(const GravityPage* page) {
    if (page == nullptr) return nullptr;
    return page->document != nullptr ? page->document : page->active_parsing_doc;
}
GravityDocument* gravity_page_document_mut(GravityPage* page) {
    if (page == nullptr) return nullptr;
    return page->document != nullptr ? page->document : page->active_parsing_doc;
}
const GravityUrl* gravity_page_url(const GravityPage* page) {
    return page != nullptr ? page->url : nullptr;
}
const GravityStyleTree* gravity_page_styles(const GravityPage* page) {
    return page != nullptr ? page->styles : nullptr;
}
const GravityLayoutTree* gravity_page_layout(const GravityPage* page) {
    return page != nullptr ? page->layout : nullptr;
}
const GravityDisplayList* gravity_page_display_list(const GravityPage* page) {
    return page != nullptr ? page->display_list : nullptr;
}
const GravityFramebuffer* gravity_page_framebuffer(const GravityPage* page) {
    return page != nullptr ? page->framebuffer : nullptr;
}
GravityDamageRegion gravity_page_last_damage(const GravityPage* page) {
    return page != nullptr ? page->last_damage : GravityDamageRegion{};
}

GravityNodeId gravity_page_query_selector(const GravityPage* page,
                                          const char* selector_utf8,
                                          size_t selector_len) {
    const GravityDocument* doc = gravity_page_document(page);
    if (doc == nullptr || selector_utf8 == nullptr || selector_len == 0U) {
        return GRAVITY_NODE_INVALID;
    }
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(selector_utf8, selector_len, page->allocator, &sel) !=
        GRAVITY_OK) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId found = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
    gravity_css_selector_destroy(sel);
    return found;
}

GravityNodeId gravity_page_hit_test(const GravityPage* page, float x_px, float y_px) {
    if (page == nullptr || page->layout == nullptr) return GRAVITY_NODE_INVALID;
    return gravity_layout_hit_test(page->layout, x_px, y_px);
}

} /* extern "C" */
