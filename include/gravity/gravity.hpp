#ifndef GRAVITY_GRAVITY_HPP
#define GRAVITY_GRAVITY_HPP

#include "gravity/gravity.h"
#include "gravity/adapters/reference_ports.h"
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
#include "gravity/codecs/codecs.h"
#endif
#ifdef GRAVITY_HAVE_NET_CURL
#include "gravity/adapters/net_curl.h"
#endif
#ifdef GRAVITY_HAVE_QUICKJS
#include "gravity/adapters/script_quickjs.h"
#endif

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace gravity {

class Arena final {
public:
    explicit Arena(const GravityArenaConfig* cfg = nullptr)
        : raw_(gravity_arena_create(cfg)) {}

    ~Arena() {
        gravity_arena_destroy(raw_);
    }

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    Arena(Arena&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}

    Arena& operator=(Arena&& other) noexcept {
        if (this != &other) {
            gravity_arena_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityArena* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityArena* handle() const noexcept { return raw_; }

    void reset() noexcept { gravity_arena_reset(raw_); }

    template <typename T>
    [[nodiscard]] T* alloc(size_t count = 1U) noexcept {
        void* p = gravity_arena_calloc(raw_, count, sizeof(T), alignof(T));
        return static_cast<T*>(p);
    }

    [[nodiscard]] std::string_view intern_copy(std::string_view text) noexcept {
        char* copy = gravity_arena_strdup_n(raw_, text.data(), text.size());
        return copy != nullptr ? std::string_view{copy, text.size()} : std::string_view{};
    }

    [[nodiscard]] size_t bytes_used() const noexcept { return gravity_arena_bytes_used(raw_); }
    [[nodiscard]] size_t bytes_reserved() const noexcept { return gravity_arena_bytes_reserved(raw_); }

private:
    GravityArena* raw_ = nullptr;
};

class AtomTable final {
public:
    explicit AtomTable(const GravityAllocator* alloc = nullptr,
                       size_t initial_capacity = GRAVITY_DEFAULT_ATOM_TABLE_INIT_CAPACITY)
        : raw_(gravity_atom_table_create(alloc, initial_capacity)) {}

    ~AtomTable() {
        gravity_atom_table_destroy(raw_);
    }

    AtomTable(const AtomTable&) = delete;
    AtomTable& operator=(const AtomTable&) = delete;

    AtomTable(AtomTable&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}

    AtomTable& operator=(AtomTable&& other) noexcept {
        if (this != &other) {
            gravity_atom_table_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityAtomTable* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityAtomTable* handle() const noexcept { return raw_; }

    [[nodiscard]] GravityAtom intern(std::string_view s) noexcept {
        return gravity_atom_intern(raw_, s.data(), s.size());
    }

    [[nodiscard]] GravityAtom intern_ascii_lower(std::string_view s) noexcept {
        return gravity_atom_intern_ascii_lower(raw_, s.data(), s.size());
    }

    [[nodiscard]] std::string_view name(GravityAtom atom) const noexcept {
        const GravityStrSpan span = gravity_atom_name(raw_, atom);
        return span.data != nullptr ? std::string_view{span.data, span.length} : std::string_view{};
    }

private:
    GravityAtomTable* raw_ = nullptr;
};

class Document final {
public:
    Document() = default;
    ~Document() { gravity_document_destroy(raw_); }
    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;
    Document(Document&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    Document& operator=(Document&& other) noexcept {
        if (this != &other) {
            gravity_document_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static Document create(
        const GravityAllocator* alloc = nullptr,
        size_t max_arena_bytes = GRAVITY_DEFAULT_MAX_ARENA_BYTES) noexcept {
        return Document(gravity_document_create(alloc, max_arena_bytes));
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityDocument* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityDocument* handle() const noexcept { return raw_; }
    [[nodiscard]] GravityNodeId root() const noexcept { return gravity_document_root(raw_); }
    [[nodiscard]] GravityNodeId document_element() const noexcept {
        return gravity_document_element(raw_);
    }
    [[nodiscard]] GravityAtomTable* atoms() noexcept { return gravity_document_atoms(raw_); }
    [[nodiscard]] size_t node_count() const noexcept { return gravity_document_node_count(raw_); }

private:
    explicit Document(GravityDocument* raw) noexcept : raw_(raw) {}
    GravityDocument* raw_ = nullptr;
};

class Url final {
public:
    Url() = default;
    ~Url() { gravity_url_destroy(raw_); }

    Url(const Url&) = delete;
    Url& operator=(const Url&) = delete;

    Url(Url&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}

    Url& operator=(Url&& other) noexcept {
        if (this != &other) {
            gravity_url_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static Url parse(std::string_view input,
                                   const Url* base = nullptr,
                                   const GravityAllocator* alloc = nullptr) noexcept {
        GravityUrl* parsed = nullptr;
        const GravityUrl* raw_base = base != nullptr ? base->handle() : nullptr;
        if (gravity_url_parse(input.data(), input.size(), raw_base, alloc, &parsed) != GRAVITY_OK) {
            return {};
        }
        return Url(parsed);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityUrl* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityUrl* handle() const noexcept { return raw_; }

    [[nodiscard]] std::string_view href() const noexcept { return span_view(gravity_url_href(raw_)); }
    [[nodiscard]] std::string_view scheme() const noexcept { return span_view(gravity_url_scheme(raw_)); }
    [[nodiscard]] std::string_view username() const noexcept { return span_view(gravity_url_username(raw_)); }
    [[nodiscard]] std::string_view password() const noexcept { return span_view(gravity_url_password(raw_)); }
    [[nodiscard]] std::string_view host() const noexcept { return span_view(gravity_url_host(raw_)); }
    [[nodiscard]] std::string_view hostname() const noexcept { return span_view(gravity_url_hostname(raw_)); }
    [[nodiscard]] uint16_t port() const noexcept { return gravity_url_port(raw_); }
    [[nodiscard]] std::string_view pathname() const noexcept { return span_view(gravity_url_pathname(raw_)); }
    [[nodiscard]] std::string_view search() const noexcept { return span_view(gravity_url_search(raw_)); }
    [[nodiscard]] std::string_view hash() const noexcept { return span_view(gravity_url_hash(raw_)); }
    [[nodiscard]] bool has_opaque_path() const noexcept {
        return gravity_url_has_opaque_path(raw_);
    }
    [[nodiscard]] static bool can_parse(std::string_view input,
                                        const Url* base = nullptr) noexcept {
        return gravity_url_can_parse(input.data(), input.size(),
                                     base != nullptr ? base->raw_ : nullptr);
    }
    GravityStatus set_href(std::string_view v) noexcept {
        return gravity_url_set_href(raw_, v.data(), v.size());
    }
    GravityStatus set_protocol(std::string_view v) noexcept {
        return gravity_url_set_protocol(raw_, v.data(), v.size());
    }
    GravityStatus set_username(std::string_view v) noexcept {
        return gravity_url_set_username(raw_, v.data(), v.size());
    }
    GravityStatus set_password(std::string_view v) noexcept {
        return gravity_url_set_password(raw_, v.data(), v.size());
    }
    GravityStatus set_host(std::string_view v) noexcept {
        return gravity_url_set_host(raw_, v.data(), v.size());
    }
    GravityStatus set_hostname(std::string_view v) noexcept {
        return gravity_url_set_hostname(raw_, v.data(), v.size());
    }
    GravityStatus set_port(std::string_view v) noexcept {
        return gravity_url_set_port(raw_, v.data(), v.size());
    }
    GravityStatus set_pathname(std::string_view v) noexcept {
        return gravity_url_set_pathname(raw_, v.data(), v.size());
    }
    GravityStatus set_search(std::string_view v) noexcept {
        return gravity_url_set_search(raw_, v.data(), v.size());
    }
    GravityStatus set_hash(std::string_view v) noexcept {
        return gravity_url_set_hash(raw_, v.data(), v.size());
    }
    [[nodiscard]] GravityUrlSearchParams* search_params() noexcept {
        return gravity_url_search_params(raw_);
    }
    [[nodiscard]] bool is_special() const noexcept { return gravity_url_is_special(raw_); }
    [[nodiscard]] GravityOrigin origin() const noexcept { return gravity_url_origin(raw_); }

    [[nodiscard]] Url resolve(std::string_view relative,
                              const GravityAllocator* alloc = nullptr) const noexcept {
        return parse(relative, this, alloc);
    }

private:
    explicit Url(GravityUrl* raw) noexcept : raw_(raw) {}

    [[nodiscard]] static std::string_view span_view(GravityStrSpan sp) noexcept {
        return sp.data != nullptr ? std::string_view{sp.data, sp.length} : std::string_view{};
    }

    GravityUrl* raw_ = nullptr;
};

class CssSelector final {
public:
    CssSelector() = default;
    ~CssSelector() { gravity_css_selector_destroy(raw_); }
    CssSelector(const CssSelector&) = delete;
    CssSelector& operator=(const CssSelector&) = delete;
    CssSelector(CssSelector&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    CssSelector& operator=(CssSelector&& other) noexcept {
        if (this != &other) {
            gravity_css_selector_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static CssSelector parse(std::string_view text,
                                           const GravityAllocator* alloc = nullptr) noexcept {
        GravityCssSelectorList* out = nullptr;
        if (gravity_css_parse_selector(text.data(), text.size(), alloc, &out) != GRAVITY_OK) {
            return {};
        }
        return CssSelector(out);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityCssSpecificity specificity() const noexcept {
        return gravity_css_selector_specificity(raw_);
    }
    [[nodiscard]] bool matches(const GravityDocument* doc, GravityNodeId elem) const noexcept {
        return gravity_css_selector_matches(raw_, doc, elem);
    }
    [[nodiscard]] GravityNodeId query_first(const GravityDocument* doc,
                                            GravityNodeId root = GRAVITY_NODE_INVALID) const noexcept {
        return gravity_css_query_selector(raw_, doc, root);
    }

private:
    explicit CssSelector(GravityCssSelectorList* raw) noexcept : raw_(raw) {}
    GravityCssSelectorList* raw_ = nullptr;
};

class CssStylesheet final {
public:
    CssStylesheet() = default;
    ~CssStylesheet() { gravity_css_stylesheet_destroy(raw_); }
    CssStylesheet(const CssStylesheet&) = delete;
    CssStylesheet& operator=(const CssStylesheet&) = delete;
    CssStylesheet(CssStylesheet&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    CssStylesheet& operator=(CssStylesheet&& other) noexcept {
        if (this != &other) {
            gravity_css_stylesheet_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static CssStylesheet parse(std::string_view css,
                                             GravityCssOrigin origin = GRAVITY_CSS_ORIGIN_AUTHOR,
                                             const GravityAllocator* alloc = nullptr) noexcept {
        GravityCssStylesheet* out = nullptr;
        if (gravity_css_parse_stylesheet(css.data(), css.size(), origin, alloc, &out) != GRAVITY_OK) {
            return {};
        }
        return CssStylesheet(out);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityCssStylesheet* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityCssStylesheet* handle() const noexcept { return raw_; }
    [[nodiscard]] size_t rule_count() const noexcept {
        return gravity_css_stylesheet_rule_count(raw_);
    }
    [[nodiscard]] size_t font_face_count() const noexcept {
        return gravity_css_stylesheet_font_face_count(raw_);
    }
    [[nodiscard]] bool font_face_at(size_t index, GravityCssFontFaceRule* out_rule) const noexcept {
        return gravity_css_stylesheet_font_face_at(raw_, index, out_rule);
    }

private:
    explicit CssStylesheet(GravityCssStylesheet* raw) noexcept : raw_(raw) {}
    GravityCssStylesheet* raw_ = nullptr;
};

class StyleTree final {
public:
    StyleTree() = default;
    ~StyleTree() { gravity_css_style_tree_destroy(raw_); }
    StyleTree(const StyleTree&) = delete;
    StyleTree& operator=(const StyleTree&) = delete;
    StyleTree(StyleTree&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    StyleTree& operator=(StyleTree&& other) noexcept {
        if (this != &other) {
            gravity_css_style_tree_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static StyleTree resolve_document(
        const GravityDocument* doc,
        const GravityCssResolveOptions* opts = nullptr,
        const GravityAllocator* alloc = nullptr) noexcept {
        GravityStyleTree* out = nullptr;
        if (gravity_css_resolve_document_styles(doc, nullptr, 0U, opts, alloc, &out) != GRAVITY_OK) {
            return {};
        }
        return StyleTree(out);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityStyleTree* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityStyleTree* handle() const noexcept { return raw_; }
    [[nodiscard]] const GravityComputedStyle* style_for(GravityNodeId node) const noexcept {
        return gravity_css_style_for_node(raw_, node);
    }
    [[nodiscard]] const GravityComputedStyleExt* style_ext_for(GravityNodeId node) const noexcept {
        return gravity_css_style_ext_for_node(raw_, node);
    }
    [[nodiscard]] size_t font_face_count() const noexcept {
        return gravity_css_style_tree_font_face_count(raw_);
    }
    [[nodiscard]] bool font_face_at(size_t index, GravityCssFontFaceRule* out_rule) const noexcept {
        return gravity_css_style_tree_font_face_at(raw_, index, out_rule);
    }
    [[nodiscard]] bool eval_calc_for_property(GravityNodeId node,
                                              std::string_view prop_name,
                                              const GravityCssCalcContext* ctx,
                                              GravityCssLength* out_result) const noexcept {
        return gravity_css_eval_calc_for_property(
            raw_, node, prop_name.data(), prop_name.size(), ctx, out_result);
    }
    [[nodiscard]] std::string serialize_style(GravityNodeId node) const {
        const GravityComputedStyle* st = style_for(node);
        const GravityComputedStyleExt* ex = style_ext_for(node);
        if (st == nullptr) return {};
        std::string buf(512U, '\0');
        size_t len = 0U;
        const GravityStatus rc =
            gravity_css_serialize_computed_style(st, ex, buf.data(), buf.size(), &len);
        if (rc == GRAVITY_ERR_OVERFLOW && len >= buf.size()) {
            buf.resize(len + 1U);
            if (gravity_css_serialize_computed_style(st, ex, buf.data(), buf.size(), &len) != GRAVITY_OK) {
                return {};
            }
        } else if (rc != GRAVITY_OK) {
            return {};
        }
        buf.resize(len);
        return buf;
    }

private:
    explicit StyleTree(GravityStyleTree* raw) noexcept : raw_(raw) {}
    GravityStyleTree* raw_ = nullptr;
};

class LayoutTree final {
public:
    LayoutTree() = default;
    ~LayoutTree() { gravity_layout_destroy(raw_); }
    LayoutTree(const LayoutTree&) = delete;
    LayoutTree& operator=(const LayoutTree&) = delete;
    LayoutTree(LayoutTree&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    LayoutTree& operator=(LayoutTree&& other) noexcept {
        if (this != &other) {
            gravity_layout_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static LayoutTree compute(const GravityDocument* doc,
                                            const GravityStyleTree* styles,
                                            const GravityLayoutOptions* opts = nullptr,
                                            const GravityAllocator* alloc = nullptr) noexcept {
        GravityLayoutTree* out = nullptr;
        if (gravity_layout_compute(doc, styles, opts, alloc, &out) != GRAVITY_OK) {
            return {};
        }
        return LayoutTree(out);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityLayoutTree* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityLayoutTree* handle() const noexcept { return raw_; }
    [[nodiscard]] GravityBoxId box_for(GravityNodeId node) const noexcept {
        return gravity_layout_box_for_node(raw_, node);
    }
    [[nodiscard]] GravityNodeId hit_test(float x, float y) const noexcept {
        return gravity_layout_hit_test(raw_, x, y);
    }

private:
    explicit LayoutTree(GravityLayoutTree* raw) noexcept : raw_(raw) {}
    GravityLayoutTree* raw_ = nullptr;
};

class DisplayList final {
public:
    DisplayList() = default;
    ~DisplayList() { gravity_display_list_destroy(raw_); }
    DisplayList(const DisplayList&) = delete;
    DisplayList& operator=(const DisplayList&) = delete;
    DisplayList(DisplayList&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    DisplayList& operator=(DisplayList&& other) noexcept {
        if (this != &other) {
            gravity_display_list_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static DisplayList build(const GravityLayoutTree* layout,
                                           const GravityAllocator* alloc = nullptr) noexcept {
        GravityDisplayList* out = nullptr;
        if (gravity_paint_build_display_list(layout, alloc, &out) != GRAVITY_OK) {
            return {};
        }
        return DisplayList(out);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityDisplayList* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityDisplayList* handle() const noexcept { return raw_; }
    [[nodiscard]] size_t command_count() const noexcept {
        return gravity_display_list_command_count(raw_);
    }

private:
    explicit DisplayList(GravityDisplayList* raw) noexcept : raw_(raw) {}
    GravityDisplayList* raw_ = nullptr;
};

class Framebuffer final {
public:
    Framebuffer() = default;
    ~Framebuffer() { gravity_framebuffer_destroy(raw_); }
    Framebuffer(const Framebuffer&) = delete;
    Framebuffer& operator=(const Framebuffer&) = delete;
    Framebuffer(Framebuffer&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    Framebuffer& operator=(Framebuffer&& other) noexcept {
        if (this != &other) {
            gravity_framebuffer_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static Framebuffer create(uint32_t w,
                                              uint32_t h,
                                              const GravityAllocator* alloc = nullptr) noexcept {
        GravityFramebuffer* out = nullptr;
        if (gravity_framebuffer_create(w, h, alloc, &out) != GRAVITY_OK) {
            return {};
        }
        return Framebuffer(out);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityFramebuffer* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityFramebuffer* handle() const noexcept { return raw_; }
    void clear(GravityCssColor color) noexcept { gravity_framebuffer_clear(raw_, color); }
    [[nodiscard]] GravityStatus rasterize(const GravityDisplayList* list,
                                          const GravityRect* damage = nullptr) noexcept {
        return gravity_paint_rasterize(list, damage, raw_);
    }
    [[nodiscard]] GravityStatus rasterize_ex(const GravityDisplayList* list,
                                             const GravityRasterizeOptions* opts,
                                             const GravityRect* damage = nullptr) noexcept {
        return gravity_paint_rasterize_ex(list, damage, opts, raw_);
    }
    [[nodiscard]] std::span<const uint8_t> pixels() const noexcept {
        size_t len = 0U;
        const uint8_t* ptr = gravity_framebuffer_pixels(raw_, &len);
        return ptr != nullptr ? std::span<const uint8_t>{ptr, len} : std::span<const uint8_t>{};
    }

private:
    explicit Framebuffer(GravityFramebuffer* raw) noexcept : raw_(raw) {}
    GravityFramebuffer* raw_ = nullptr;
};

class MemoryTransport final {
public:
    MemoryTransport() = default;
    ~MemoryTransport() { gravity_net_memory_transport_destroy(raw_); }
    MemoryTransport(const MemoryTransport&) = delete;
    MemoryTransport& operator=(const MemoryTransport&) = delete;
    MemoryTransport(MemoryTransport&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    MemoryTransport& operator=(MemoryTransport&& other) noexcept {
        if (this != &other) {
            gravity_net_memory_transport_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static MemoryTransport create(const GravityAllocator* alloc = nullptr) noexcept {
        GravityMemoryTransport* out = nullptr;
        if (gravity_net_memory_transport_create(alloc, &out) != GRAVITY_OK) return {};
        return MemoryTransport(out);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityStatus add_route(std::string_view url,
                                          uint16_t status,
                                          std::span<const GravityHttpHeaderView> headers,
                                          std::span<const uint8_t> body) noexcept {
        return gravity_net_memory_transport_register(
            raw_, url.data(), url.size(), status, headers.data(), headers.size(), body.data(),
            body.size());
    }
    [[nodiscard]] GravityTransportPort port() noexcept {
        return gravity_net_memory_transport_port(raw_);
    }

private:
    explicit MemoryTransport(GravityMemoryTransport* raw) noexcept : raw_(raw) {}
    GravityMemoryTransport* raw_ = nullptr;
};

class Page final {
public:
    Page() = default;
    ~Page() { gravity_page_destroy(raw_); }
    Page(const Page&) = delete;
    Page& operator=(const Page&) = delete;
    Page(Page&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    Page& operator=(Page&& other) noexcept {
        if (this != &other) {
            gravity_page_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static Page create(const GravityPageConfig* cfg = nullptr) noexcept {
        return Page(gravity_page_create(cfg));
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityPage* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityPage* handle() const noexcept { return raw_; }

    [[nodiscard]] GravityStatus load_html(std::string_view html,
                                          std::string_view base_url = {}) noexcept {
        return gravity_page_load_html(raw_, reinterpret_cast<const uint8_t*>(html.data()),
                                      html.size(), base_url.data(), base_url.size());
    }
    [[nodiscard]] GravityStatus navigate(std::string_view url) noexcept {
        return gravity_page_navigate(raw_, url.data(), url.size());
    }
    [[nodiscard]] GravityStatus resize(uint32_t w, uint32_t h) noexcept {
        return gravity_page_resize(raw_, w, h);
    }
    [[nodiscard]] GravityStatus invalidate_and_relayout() noexcept {
        return gravity_page_invalidate_and_relayout(raw_);
    }
    [[nodiscard]] const GravityDocument* document() const noexcept {
        return gravity_page_document(raw_);
    }
    [[nodiscard]] GravityDocument* document_mut() noexcept {
        return gravity_page_document_mut(raw_);
    }
    [[nodiscard]] const GravityStyleTree* styles() const noexcept {
        return gravity_page_styles(raw_);
    }
    [[nodiscard]] const GravityLayoutTree* layout() const noexcept {
        return gravity_page_layout(raw_);
    }
    [[nodiscard]] const GravityFramebuffer* framebuffer() const noexcept {
        return gravity_page_framebuffer(raw_);
    }
    [[nodiscard]] GravityDamageRegion last_damage() const noexcept {
        return gravity_page_last_damage(raw_);
    }
    [[nodiscard]] GravityNodeId query_selector(std::string_view selector) const noexcept {
        return gravity_page_query_selector(raw_, selector.data(), selector.size());
    }
    [[nodiscard]] GravityNodeId hit_test(float x, float y) const noexcept {
        return gravity_page_hit_test(raw_, x, y);
    }
    [[nodiscard]] GravityStatus tick(uint64_t advance_ms = 0U) noexcept {
        return gravity_page_tick(raw_, advance_ms);
    }
    [[nodiscard]] uint64_t now_ms() const noexcept { return gravity_page_now_ms(raw_); }
    [[nodiscard]] size_t pending_task_count() const noexcept {
        return gravity_page_pending_task_count(raw_);
    }
    [[nodiscard]] GravityStatus dispatch_pointer_event(const GravityPointerEvent& ev) noexcept {
        return gravity_page_dispatch_pointer_event(raw_, &ev);
    }
    [[nodiscard]] GravityStatus dispatch_key_event(const GravityKeyEvent& ev) noexcept {
        return gravity_page_dispatch_key_event(raw_, &ev);
    }
    [[nodiscard]] GravityStatus dispatch_scroll_event(float dx,
                                                      float dy,
                                                      float at_x = 0.0F,
                                                      float at_y = 0.0F) noexcept {
        return gravity_page_dispatch_scroll_event(raw_, dx, dy, at_x, at_y);
    }
    [[nodiscard]] GravityNodeId focused_node() const noexcept {
        return gravity_page_focused_node(raw_);
    }
    [[nodiscard]] bool check_form_validity(GravityNodeId node) const noexcept {
        return gravity_page_check_form_validity(raw_, node);
    }
    [[nodiscard]] GravityStatus serialize_form(GravityNodeId form_node,
                                               GravityOwnedBuffer* out_buf,
                                               const GravityAllocator* alloc = nullptr) const noexcept {
        return gravity_page_serialize_form(raw_, form_node, alloc, out_buf);
    }

private:
    explicit Page(GravityPage* raw) noexcept : raw_(raw) {}
    GravityPage* raw_ = nullptr;
};

class AccessibilityTree final {
public:
    AccessibilityTree() = default;
    ~AccessibilityTree() { gravity_accessibility_tree_destroy(raw_); }
    AccessibilityTree(const AccessibilityTree&) = delete;
    AccessibilityTree& operator=(const AccessibilityTree&) = delete;
    AccessibilityTree(AccessibilityTree&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    AccessibilityTree& operator=(AccessibilityTree&& other) noexcept {
        if (this != &other) {
            gravity_accessibility_tree_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static AccessibilityTree build(const Page& page,
                                                 const GravityAllocator* alloc = nullptr) noexcept {
        GravityAccessibilityTree* t = nullptr;
        (void)gravity_page_build_accessibility_tree(page.handle(), alloc, &t);
        return AccessibilityTree(t);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] size_t count() const noexcept { return gravity_accessibility_tree_count(raw_); }
    [[nodiscard]] bool node_at(size_t idx, GravityAccessibilityNode* out_node) const noexcept {
        return gravity_accessibility_tree_node_at(raw_, idx, out_node);
    }

private:
    explicit AccessibilityTree(GravityAccessibilityTree* raw) noexcept : raw_(raw) {}
    GravityAccessibilityTree* raw_ = nullptr;
};

[[nodiscard]] inline std::string_view version() noexcept {
    return gravity_version_string();
}

class ThreadPool final {
public:
    ThreadPool() = default;
    ~ThreadPool() { gravity_ref_thread_pool_destroy(raw_); }
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    ThreadPool& operator=(ThreadPool&& other) noexcept {
        if (this != &other) {
            gravity_ref_thread_pool_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] static ThreadPool create(uint32_t worker_count = GRAVITY_REF_THREAD_POOL_AUTO_THREADS,
                                           const GravityAllocator* alloc = nullptr) noexcept {
        GravityThreadPool* out = nullptr;
        if (gravity_ref_thread_pool_create(worker_count, alloc, &out) != GRAVITY_OK) {
            return {};
        }
        return ThreadPool(out);
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityThreadPool* handle() noexcept { return raw_; }
    [[nodiscard]] uint32_t worker_count() const noexcept {
        return gravity_ref_thread_pool_worker_count(raw_);
    }
    [[nodiscard]] GravityJobSystemPort port() noexcept {
        return gravity_ref_thread_pool_port(raw_);
    }

private:
    explicit ThreadPool(GravityThreadPool* raw) noexcept : raw_(raw) {}
    GravityThreadPool* raw_ = nullptr;
};

#ifdef GRAVITY_HAVE_BUILTIN_CODECS
class BuiltinCodecs final {
public:
    explicit BuiltinCodecs(const GravityAllocator* alloc = nullptr) noexcept
        : raw_(gravity_codecs_create(alloc)) {}
    ~BuiltinCodecs() { gravity_codecs_destroy(raw_); }
    BuiltinCodecs(const BuiltinCodecs&) = delete;
    BuiltinCodecs& operator=(const BuiltinCodecs&) = delete;
    BuiltinCodecs(BuiltinCodecs&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    BuiltinCodecs& operator=(BuiltinCodecs&& other) noexcept {
        if (this != &other) {
            gravity_codecs_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityCodecs* handle() noexcept { return raw_; }
    [[nodiscard]] const GravityImageDecoderRegistry* registry() const noexcept {
        return gravity_codecs_registry(raw_);
    }
    [[nodiscard]] GravityImageDecoderPort image_port() noexcept {
        return gravity_codecs_image_port(raw_);
    }
    [[nodiscard]] GravityGlyphPort glyph_port() noexcept {
        return gravity_codecs_glyph_port(raw_);
    }
    [[nodiscard]] GravityTextPort text_port() noexcept {
        return gravity_codecs_text_port(raw_);
    }
    [[nodiscard]] GravityTextShapingPort shaping_port() noexcept {
        return gravity_codecs_shaping_port(raw_);
    }
    [[nodiscard]] GravityFontLoaderPort font_loader_port(const GravityAllocator* alloc = nullptr) const noexcept {
        return gravity_codecs_font_loader_port(alloc);
    }
    [[nodiscard]] GravityStatus load_ttf(std::span<const uint8_t> bytes) noexcept {
        return gravity_codecs_load_ttf(raw_, bytes.data(), bytes.size());
    }
    [[nodiscard]] GravityStatus load_font(std::span<const uint8_t> bytes) noexcept {
        return gravity_codecs_load_font(raw_, bytes.data(), bytes.size());
    }
    [[nodiscard]] GravityStatus add_font(std::span<const uint8_t> bytes) noexcept {
        return gravity_codecs_add_font(raw_, bytes.data(), bytes.size());
    }
    [[nodiscard]] GravityStatus add_font_for_lang(std::span<const uint8_t> bytes,
                                                  std::string_view lang_tag) noexcept {
        return gravity_codecs_add_font_for_lang(
            raw_, bytes.data(), bytes.size(), lang_tag.data(), lang_tag.size());
    }
    [[nodiscard]] GravityStatus add_font_for_family(std::span<const uint8_t> bytes,
                                                    std::string_view family,
                                                    uint16_t weight_override = 0U,
                                                    bool italic_override = false) noexcept {
        return gravity_codecs_add_font_for_family(
            raw_, bytes.data(), bytes.size(), family.data(), family.size(),
            weight_override, italic_override);
    }
    [[nodiscard]] bool has_font() const noexcept { return gravity_codecs_has_font(raw_); }

private:
    GravityCodecs* raw_ = nullptr;
};
#endif

#ifdef GRAVITY_HAVE_NET_CURL
class CurlTransport final {
public:
    explicit CurlTransport(const GravityNetCurlConfig* cfg = nullptr) noexcept {
        (void)gravity_net_curl_transport_create(cfg, &raw_);
    }
    ~CurlTransport() { gravity_net_curl_transport_destroy(raw_); }
    CurlTransport(const CurlTransport&) = delete;
    CurlTransport& operator=(const CurlTransport&) = delete;
    CurlTransport(CurlTransport&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    CurlTransport& operator=(CurlTransport&& other) noexcept {
        if (this != &other) {
            gravity_net_curl_transport_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityNetCurlTransport* handle() noexcept { return raw_; }
    [[nodiscard]] GravityTransportPort port() noexcept {
        return gravity_net_curl_transport_port(raw_);
    }
    [[nodiscard]] static std::string_view backend_name() noexcept {
        return gravity_net_curl_backend_name();
    }

private:
    GravityNetCurlTransport* raw_ = nullptr;
};
#endif

#ifdef GRAVITY_HAVE_QUICKJS
class QuickJsRuntime final {
public:
    explicit QuickJsRuntime(const GravityQuickJsConfig* cfg = nullptr) noexcept {
        (void)gravity_script_quickjs_create(cfg, &raw_);
    }
    ~QuickJsRuntime() { gravity_script_quickjs_destroy(raw_); }
    QuickJsRuntime(const QuickJsRuntime&) = delete;
    QuickJsRuntime& operator=(const QuickJsRuntime&) = delete;
    QuickJsRuntime(QuickJsRuntime&& other) noexcept : raw_(std::exchange(other.raw_, nullptr)) {}
    QuickJsRuntime& operator=(QuickJsRuntime&& other) noexcept {
        if (this != &other) {
            gravity_script_quickjs_destroy(raw_);
            raw_ = std::exchange(other.raw_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
    [[nodiscard]] GravityQuickJsAdapter* handle() noexcept { return raw_; }
    [[nodiscard]] GravityScriptRuntimePort port() noexcept {
        return gravity_script_quickjs_runtime_port(raw_);
    }
    [[nodiscard]] std::string_view console_log() const noexcept {
        const GravityStrSpan sp = gravity_script_quickjs_console_log(raw_);
        return sp.data != nullptr ? std::string_view{sp.data, sp.length} : std::string_view{};
    }
    [[nodiscard]] std::string_view last_error() const noexcept {
        const GravityStrSpan sp = gravity_script_quickjs_last_error(raw_);
        return sp.data != nullptr ? std::string_view{sp.data, sp.length} : std::string_view{};
    }

private:
    GravityQuickJsAdapter* raw_ = nullptr;
};
#endif

} /* namespace gravity */

#endif /* GRAVITY_GRAVITY_HPP */
