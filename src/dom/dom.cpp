#include "dom_internal.hpp"
#include "gravity/dom/dom.h"
#include "gravity/core/spec_constants.h"

#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr size_t kInitialNodeCapacity = 256U;
constexpr size_t kInitialAttrCapacity = 256U;
constexpr size_t kGrowthFactor = 2U;

struct DomAttrRecord {
    GravityNamespace ns;
    GravityAtom prefix;
    GravityAtom name;
    GravityStrSpan value;
};

struct DomNodeRecord {
    GravityNodeKind kind;
    GravityNamespace ns;
    GravityAtom local_name;
    GravityNodeId parent;
    GravityNodeId first_child;
    GravityNodeId last_child;
    GravityNodeId prev_sibling;
    GravityNodeId next_sibling;
    GravityNodeId template_content;
    /* Text / Comment / PI / Doctype data */
    char* text_data;
    size_t text_len;
    size_t text_cap;
    char* pi_target;
    size_t pi_target_len;
    GravityDoctypeView doctype;
    /* Contiguous attribute slice or linked list? Intrusive linked list inside attr slab avoids realloc fragmentation */
    uint32_t first_attr_idx;
    uint32_t last_attr_idx;
    uint32_t attr_count;
    uint32_t dirty_flags;
};

struct DomAttrSlot {
    DomAttrRecord attr;
    uint32_t next_idx;
};

constexpr uint32_t kInvalidAttrIdx = UINT32_MAX;

} /* namespace */

struct GravityDocument {
    const GravityAllocator* allocator;
    GravityArena* arena;
    GravityAtomTable* atoms;
    GravityQuirksMode quirks_mode;
    GravityNodeId root_node;

    DomNodeRecord* nodes;
    size_t node_count;
    size_t node_capacity;

    DomAttrSlot* attrs;
    size_t attr_count;
    size_t attr_capacity;

    gravity::dom_internal::DomRuntimeState* runtime_ext;
};

namespace gravity::dom_internal {

DomRuntimeState* get_or_init_runtime(GravityDocument* doc) {
    if (doc == nullptr) return nullptr;
    if (doc->runtime_ext == nullptr) {
        doc->runtime_ext = create_runtime_state(doc->allocator);
    }
    return doc->runtime_ext;
}

} /* namespace gravity::dom_internal */

namespace {

bool is_valid_node(const GravityDocument* doc, GravityNodeId id) noexcept {
    return doc != nullptr && id != GRAVITY_NODE_INVALID && id < doc->node_count;
}

bool ensure_node_capacity(GravityDocument* doc) {
    if (doc->node_count < doc->node_capacity) {
        return true;
    }
    const size_t new_cap =
        doc->node_capacity == 0U ? kInitialNodeCapacity : doc->node_capacity * kGrowthFactor;
    size_t old_bytes = 0U;
    size_t new_bytes = 0U;
    if (!gravity_checked_mul_size(doc->node_capacity, sizeof(DomNodeRecord), &old_bytes) ||
        !gravity_checked_mul_size(new_cap, sizeof(DomNodeRecord), &new_bytes)) {
        return false;
    }
    auto* resized = static_cast<DomNodeRecord*>(gravity_realloc_aligned(
        doc->allocator, doc->nodes, old_bytes, new_bytes, alignof(DomNodeRecord)));
    if (resized == nullptr) {
        return false;
    }
    doc->nodes = resized;
    doc->node_capacity = new_cap;
    return true;
}

bool ensure_attr_capacity(GravityDocument* doc) {
    if (doc->attr_count < doc->attr_capacity) {
        return true;
    }
    const size_t new_cap =
        doc->attr_capacity == 0U ? kInitialAttrCapacity : doc->attr_capacity * kGrowthFactor;
    size_t old_bytes = 0U;
    size_t new_bytes = 0U;
    if (!gravity_checked_mul_size(doc->attr_capacity, sizeof(DomAttrSlot), &old_bytes) ||
        !gravity_checked_mul_size(new_cap, sizeof(DomAttrSlot), &new_bytes)) {
        return false;
    }
    auto* resized = static_cast<DomAttrSlot*>(gravity_realloc_aligned(
        doc->allocator, doc->attrs, old_bytes, new_bytes, alignof(DomAttrSlot)));
    if (resized == nullptr) {
        return false;
    }
    doc->attrs = resized;
    doc->attr_capacity = new_cap;
    return true;
}

GravityNodeId alloc_node(GravityDocument* doc, GravityNodeKind kind) {
    if (doc == nullptr || !ensure_node_capacity(doc)) {
        return GRAVITY_NODE_INVALID;
    }
    if (doc->node_count >= static_cast<size_t>(UINT32_MAX)) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId id = static_cast<GravityNodeId>(doc->node_count);
    doc->node_count += 1U;
    DomNodeRecord& rec = doc->nodes[id];
    std::memset(&rec, 0, sizeof(rec));
    rec.kind = kind;
    rec.first_attr_idx = kInvalidAttrIdx;
    rec.last_attr_idx = kInvalidAttrIdx;
    return id;
}

bool is_ancestor(const GravityDocument* doc, GravityNodeId candidate, GravityNodeId node) noexcept {
    GravityNodeId cur = node;
    while (cur != GRAVITY_NODE_INVALID) {
        if (cur == candidate) {
            return true;
        }
        cur = doc->nodes[cur].parent;
    }
    return false;
}

} /* namespace */

extern "C" {

GravityDocument* gravity_document_create(const GravityAllocator* allocator, size_t max_arena_bytes) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityDocument), alignof(GravityDocument));
    if (mem == nullptr) {
        return nullptr;
    }
    auto* doc = new (mem) GravityDocument{};
    doc->allocator = alloc;

    GravityArenaConfig arena_cfg = gravity_arena_default_config();
    arena_cfg.allocator = alloc;
    if (max_arena_bytes > 0U) {
        arena_cfg.max_total_bytes = max_arena_bytes;
    }
    doc->arena = gravity_arena_create(&arena_cfg);
    doc->atoms = gravity_atom_table_create(alloc, static_cast<size_t>(GRAVITY_DEFAULT_ATOM_TABLE_INIT_CAPACITY));
    if (doc->arena == nullptr || doc->atoms == nullptr) {
        gravity_document_destroy(doc);
        return nullptr;
    }

    /* Slot 0 is GRAVITY_NODE_INVALID */
    if (alloc_node(doc, GRAVITY_NODE_NONE) != GRAVITY_NODE_INVALID) {
        gravity_document_destroy(doc);
        return nullptr;
    }
    doc->root_node = alloc_node(doc, GRAVITY_NODE_DOCUMENT);
    if (doc->root_node == GRAVITY_NODE_INVALID) {
        gravity_document_destroy(doc);
        return nullptr;
    }
    doc->quirks_mode = GRAVITY_QUIRKS_NO;
    return doc;
}

void gravity_document_destroy(GravityDocument* doc) {
    if (doc == nullptr) {
        return;
    }
    const GravityAllocator* alloc = doc->allocator;
    if (doc->nodes != nullptr) {
        for (size_t i = 0U; i < doc->node_count; ++i) {
            if (doc->nodes[i].text_data != nullptr && doc->nodes[i].text_cap > 0U) {
                gravity_free_aligned(alloc, doc->nodes[i].text_data, doc->nodes[i].text_cap, alignof(char));
            }
        }
        gravity_free_aligned(
            alloc, doc->nodes, doc->node_capacity * sizeof(DomNodeRecord), alignof(DomNodeRecord));
    }
    if (doc->attrs != nullptr) {
        gravity_free_aligned(
            alloc, doc->attrs, doc->attr_capacity * sizeof(DomAttrSlot), alignof(DomAttrSlot));
    }
    if (doc->atoms != nullptr) {
        gravity_atom_table_destroy(doc->atoms);
    }
    if (doc->runtime_ext != nullptr) {
        gravity::dom_internal::destroy_runtime_state(doc->runtime_ext, alloc);
    }
    if (doc->arena != nullptr) {
        gravity_arena_destroy(doc->arena);
    }
    gravity_free_aligned(alloc, doc, sizeof(GravityDocument), alignof(GravityDocument));
}

GravityNodeId gravity_document_root(const GravityDocument* doc) {
    return doc != nullptr ? doc->root_node : GRAVITY_NODE_INVALID;
}

GravityNodeId gravity_document_element(const GravityDocument* doc) {
    if (doc == nullptr || doc->root_node == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    GravityNodeId child = doc->nodes[doc->root_node].first_child;
    while (child != GRAVITY_NODE_INVALID) {
        if (doc->nodes[child].kind == GRAVITY_NODE_ELEMENT) {
            return child;
        }
        child = doc->nodes[child].next_sibling;
    }
    return GRAVITY_NODE_INVALID;
}

GravityQuirksMode gravity_document_quirks_mode(const GravityDocument* doc) {
    return doc != nullptr ? doc->quirks_mode : GRAVITY_QUIRKS_NO;
}

void gravity_document_set_quirks_mode(GravityDocument* doc, GravityQuirksMode mode) {
    if (doc != nullptr) {
        doc->quirks_mode = mode;
    }
}

GravityAtomTable* gravity_document_atoms(GravityDocument* doc) {
    return doc != nullptr ? doc->atoms : nullptr;
}

const GravityAtomTable* gravity_document_atoms_const(const GravityDocument* doc) {
    return doc != nullptr ? doc->atoms : nullptr;
}

GravityArena* gravity_document_arena(GravityDocument* doc) {
    return doc != nullptr ? doc->arena : nullptr;
}

size_t gravity_document_node_count(const GravityDocument* doc) {
    if (doc == nullptr || doc->node_count <= 1U) {
        return 0U;
    }
    return doc->node_count - 1U;
}

GravityNodeId gravity_dom_create_element(GravityDocument* doc,
                                         GravityNamespace ns,
                                         GravityAtom local_name) {
    if (doc == nullptr || local_name == GRAVITY_ATOM_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId id = alloc_node(doc, GRAVITY_NODE_ELEMENT);
    if (id == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    doc->nodes[id].ns = ns;
    doc->nodes[id].local_name = local_name;
    return id;
}

GravityNodeId gravity_dom_create_text(GravityDocument* doc, const char* text, size_t len) {
    if (doc == nullptr || (text == nullptr && len > 0U)) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId id = alloc_node(doc, GRAVITY_NODE_TEXT);
    if (id == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    const size_t cap = len > 0U ? len + 1U : 1U;
    auto* buf = static_cast<char*>(gravity_alloc_aligned(doc->allocator, cap, alignof(char)));
    if (buf == nullptr) {
        return GRAVITY_NODE_INVALID;
    }
    if (len > 0U) {
        std::memcpy(buf, text, len);
    }
    buf[len] = '\0';
    doc->nodes[id].text_data = buf;
    doc->nodes[id].text_len = len;
    doc->nodes[id].text_cap = cap;
    return id;
}

GravityNodeId gravity_dom_create_comment(GravityDocument* doc, const char* text, size_t len) {
    if (doc == nullptr || (text == nullptr && len > 0U)) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId id = alloc_node(doc, GRAVITY_NODE_COMMENT);
    if (id == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    char* copy = gravity_arena_strdup_n(doc->arena, text != nullptr ? text : "", len);
    if (copy == nullptr) {
        return GRAVITY_NODE_INVALID;
    }
    doc->nodes[id].text_data = copy;
    doc->nodes[id].text_len = len;
    doc->nodes[id].text_cap = 0U; /* owned by arena */
    return id;
}

GravityNodeId gravity_dom_create_pi(GravityDocument* doc,
                                    const char* target,
                                    size_t target_len,
                                    const char* data,
                                    size_t data_len) {
    if (doc == nullptr || (target == nullptr && target_len > 0U) || (data == nullptr && data_len > 0U)) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId id = alloc_node(doc, GRAVITY_NODE_PROCESSING_INSTRUCTION);
    if (id == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    char* t_copy = gravity_arena_strdup_n(doc->arena, target != nullptr ? target : "", target_len);
    char* d_copy = gravity_arena_strdup_n(doc->arena, data != nullptr ? data : "", data_len);
    if (t_copy == nullptr || d_copy == nullptr) {
        return GRAVITY_NODE_INVALID;
    }
    doc->nodes[id].pi_target = t_copy;
    doc->nodes[id].pi_target_len = target_len;
    doc->nodes[id].text_data = d_copy;
    doc->nodes[id].text_len = data_len;
    doc->nodes[id].text_cap = 0U;
    return id;
}

GravityNodeId gravity_dom_create_doctype(GravityDocument* doc,
                                         GravityStrSpan name,
                                         GravityStrSpan public_id,
                                         GravityStrSpan system_id,
                                         bool force_quirks) {
    if (doc == nullptr) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId id = alloc_node(doc, GRAVITY_NODE_DOCUMENT_TYPE);
    if (id == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    auto copy_span = [&](GravityStrSpan s) -> GravityStrSpan {
        if (s.data == nullptr) {
            return GravityStrSpan{nullptr, 0U};
        }
        char* p = gravity_arena_strdup_n(doc->arena, s.data, s.length);
        return p != nullptr ? GravityStrSpan{p, s.length} : GravityStrSpan{nullptr, 0U};
    };
    doc->nodes[id].doctype.name = copy_span(name);
    doc->nodes[id].doctype.public_id = copy_span(public_id);
    doc->nodes[id].doctype.system_id = copy_span(system_id);
    doc->nodes[id].doctype.force_quirks = force_quirks;
    return id;
}

GravityNodeId gravity_dom_create_fragment(GravityDocument* doc) {
    return alloc_node(doc, GRAVITY_NODE_DOCUMENT_FRAGMENT);
}

GravityStatus gravity_dom_remove_child(GravityDocument* doc, GravityNodeId child) {
    if (!is_valid_node(doc, child)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    DomNodeRecord& c = doc->nodes[child];
    const GravityNodeId parent_id = c.parent;
    if (parent_id == GRAVITY_NODE_INVALID) {
        return GRAVITY_OK;
    }
    DomNodeRecord& p = doc->nodes[parent_id];
    if (c.prev_sibling != GRAVITY_NODE_INVALID) {
        doc->nodes[c.prev_sibling].next_sibling = c.next_sibling;
    } else {
        p.first_child = c.next_sibling;
    }
    if (c.next_sibling != GRAVITY_NODE_INVALID) {
        doc->nodes[c.next_sibling].prev_sibling = c.prev_sibling;
    } else {
        p.last_child = c.prev_sibling;
    }
    c.parent = GRAVITY_NODE_INVALID;
    c.prev_sibling = GRAVITY_NODE_INVALID;
    c.next_sibling = GRAVITY_NODE_INVALID;
    gravity_dom_mark_dirty(doc, parent_id, GRAVITY_DIRTY_ALL);
    if (doc->runtime_ext != nullptr) {
        gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, parent_id,
                                               GRAVITY_MUTATION_CHILD_LIST, nullptr, 0U, nullptr, 0U);
    }
    return GRAVITY_OK;
}

static bool can_insert_into_parent(const GravityDocument* doc,
                                   GravityNodeId parent,
                                   GravityNodeId child) noexcept {
    const DomNodeRecord& p = doc->nodes[parent];
    const DomNodeRecord& c = doc->nodes[child];
    if (p.kind == GRAVITY_NODE_DOCUMENT) {
        if (c.kind == GRAVITY_NODE_TEXT) {
            return false;
        }
        if (c.kind == GRAVITY_NODE_ELEMENT) {
            for (GravityNodeId it = p.first_child; it != GRAVITY_NODE_INVALID;
                 it = doc->nodes[it].next_sibling) {
                if (it != child && doc->nodes[it].kind == GRAVITY_NODE_ELEMENT) {
                    return false;
                }
            }
        }
    }
    return true;
}

GravityStatus gravity_dom_append_child(GravityDocument* doc, GravityNodeId parent, GravityNodeId child) {
    if (!is_valid_node(doc, parent) || !is_valid_node(doc, child) || is_ancestor(doc, child, parent)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (!can_insert_into_parent(doc, parent, child)) {
        return doc->nodes[child].kind == GRAVITY_NODE_TEXT ? GRAVITY_ERR_INVALID_ARG
                                                           : GRAVITY_ERR_INVALID_STATE;
    }
    if (doc->nodes[child].parent != GRAVITY_NODE_INVALID) {
        gravity_dom_remove_child(doc, child);
    }
    DomNodeRecord& p = doc->nodes[parent];
    DomNodeRecord& c = doc->nodes[child];
    c.parent = parent;
    c.prev_sibling = p.last_child;
    c.next_sibling = GRAVITY_NODE_INVALID;
    if (p.last_child != GRAVITY_NODE_INVALID) {
        doc->nodes[p.last_child].next_sibling = child;
    } else {
        p.first_child = child;
    }
    p.last_child = child;
    gravity_dom_mark_dirty(doc, parent, GRAVITY_DIRTY_ALL);
    if (doc->runtime_ext != nullptr) {
        gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, parent,
                                               GRAVITY_MUTATION_CHILD_LIST, nullptr, 0U, nullptr, 0U);
    }
    return GRAVITY_OK;
}

GravityStatus gravity_dom_insert_before(GravityDocument* doc,
                                        GravityNodeId parent,
                                        GravityNodeId child,
                                        GravityNodeId ref_child) {
    if (ref_child == GRAVITY_NODE_INVALID) {
        return gravity_dom_append_child(doc, parent, child);
    }
    if (!is_valid_node(doc, parent) || !is_valid_node(doc, child) ||
        !is_valid_node(doc, ref_child) || doc->nodes[ref_child].parent != parent ||
        is_ancestor(doc, child, parent)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (!can_insert_into_parent(doc, parent, child)) {
        return doc->nodes[child].kind == GRAVITY_NODE_TEXT ? GRAVITY_ERR_INVALID_ARG
                                                           : GRAVITY_ERR_INVALID_STATE;
    }
    if (child == ref_child) {
        return GRAVITY_OK;
    }
    if (doc->nodes[child].parent != GRAVITY_NODE_INVALID) {
        gravity_dom_remove_child(doc, child);
    }
    DomNodeRecord& p = doc->nodes[parent];
    DomNodeRecord& c = doc->nodes[child];
    DomNodeRecord& ref = doc->nodes[ref_child];

    c.parent = parent;
    c.prev_sibling = ref.prev_sibling;
    c.next_sibling = ref_child;
    if (ref.prev_sibling != GRAVITY_NODE_INVALID) {
        doc->nodes[ref.prev_sibling].next_sibling = child;
    } else {
        p.first_child = child;
    }
    ref.prev_sibling = child;
    return GRAVITY_OK;
}

GravityStatus gravity_dom_append_text_to_node(GravityDocument* doc,
                                              GravityNodeId parent,
                                              const char* text,
                                              size_t len) {
    if (!is_valid_node(doc, parent) || (text == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (doc->nodes[parent].kind == GRAVITY_NODE_DOCUMENT) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (len == 0U) {
        return GRAVITY_OK;
    }
    const GravityNodeId last = doc->nodes[parent].last_child;
    if (last != GRAVITY_NODE_INVALID && doc->nodes[last].kind == GRAVITY_NODE_TEXT) {
        DomNodeRecord& t = doc->nodes[last];
        size_t new_len = 0U;
        size_t needed_cap = 0U;
        if (!gravity_checked_add_size(t.text_len, len, &new_len) ||
            !gravity_checked_add_size(new_len, 1U, &needed_cap)) {
            return GRAVITY_ERR_OVERFLOW;
        }
        if (needed_cap > t.text_cap) {
            size_t grown_cap = t.text_cap == 0U ? 64U : t.text_cap;
            while (grown_cap < needed_cap) {
                if (!gravity_checked_mul_size(grown_cap, kGrowthFactor, &grown_cap)) {
                    return GRAVITY_ERR_OVERFLOW;
                }
            }
            auto* resized = static_cast<char*>(gravity_realloc_aligned(
                doc->allocator, t.text_data, t.text_cap, grown_cap, alignof(char)));
            if (resized == nullptr) {
                return GRAVITY_ERR_OOM;
            }
            t.text_data = resized;
            t.text_cap = grown_cap;
        }
        std::memcpy(t.text_data + t.text_len, text, len);
        t.text_len = new_len;
        t.text_data[new_len] = '\0';
        return GRAVITY_OK;
    }
    const GravityNodeId text_node = gravity_dom_create_text(doc, text, len);
    if (text_node == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_OOM;
    }
    return gravity_dom_append_child(doc, parent, text_node);
}

GravityStatus gravity_dom_set_template_content(GravityDocument* doc,
                                               GravityNodeId template_elem,
                                               GravityNodeId fragment) {
    if (!is_valid_node(doc, template_elem) || !is_valid_node(doc, fragment)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    doc->nodes[template_elem].template_content = fragment;
    return GRAVITY_OK;
}

GravityNodeId gravity_dom_template_content(const GravityDocument* doc, GravityNodeId template_elem) {
    if (!is_valid_node(doc, template_elem)) {
        return GRAVITY_NODE_INVALID;
    }
    return doc->nodes[template_elem].template_content;
}

GravityStatus gravity_dom_element_set_attr(GravityDocument* doc,
                                           GravityNodeId elem,
                                           GravityNamespace ns,
                                           GravityAtom prefix,
                                           GravityAtom name,
                                           const char* value,
                                           size_t value_len) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT ||
        name == GRAVITY_ATOM_INVALID || (value == nullptr && value_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    char* copy = gravity_arena_strdup_n(doc->arena, value != nullptr ? value : "", value_len);
    if (copy == nullptr) {
        return GRAVITY_ERR_OOM;
    }
    DomNodeRecord& rec = doc->nodes[elem];
    uint32_t idx = rec.first_attr_idx;
    while (idx != kInvalidAttrIdx) {
        if (doc->attrs[idx].attr.name == name && doc->attrs[idx].attr.ns == ns) {
            const GravityStrSpan old_val = doc->attrs[idx].attr.value;
            doc->attrs[idx].attr.prefix = prefix;
            doc->attrs[idx].attr.value = GravityStrSpan{copy, value_len};
            gravity_dom_mark_dirty(doc, elem, GRAVITY_DIRTY_ALL);
            if (doc->runtime_ext != nullptr) {
                const GravityStrSpan an = gravity_atom_name(doc->atoms, name);
                gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, elem,
                                                       GRAVITY_MUTATION_ATTRIBUTES, an.data, an.length,
                                                       old_val.data, old_val.length);
            }
            return GRAVITY_OK;
        }
        idx = doc->attrs[idx].next_idx;
    }

    if (!ensure_attr_capacity(doc) || doc->attr_count >= static_cast<size_t>(kInvalidAttrIdx)) {
        return GRAVITY_ERR_OOM;
    }
    const uint32_t new_idx = static_cast<uint32_t>(doc->attr_count);
    doc->attr_count += 1U;
    doc->attrs[new_idx].attr = DomAttrRecord{ns, prefix, name, GravityStrSpan{copy, value_len}};
    doc->attrs[new_idx].next_idx = kInvalidAttrIdx;
    if (rec.last_attr_idx != kInvalidAttrIdx) {
        doc->attrs[rec.last_attr_idx].next_idx = new_idx;
    } else {
        rec.first_attr_idx = new_idx;
    }
    rec.last_attr_idx = new_idx;
    rec.attr_count += 1U;
    gravity_dom_mark_dirty(doc, elem, GRAVITY_DIRTY_ALL);
    if (doc->runtime_ext != nullptr) {
        const GravityStrSpan an = gravity_atom_name(doc->atoms, name);
        gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, elem,
                                               GRAVITY_MUTATION_ATTRIBUTES, an.data, an.length,
                                               nullptr, 0U);
    }
    return GRAVITY_OK;
}

GravityStatus gravity_dom_element_add_attr_if_missing(GravityDocument* doc,
                                                      GravityNodeId elem,
                                                      GravityNamespace ns,
                                                      GravityAtom prefix,
                                                      GravityAtom name,
                                                      const char* value,
                                                      size_t value_len) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT ||
        name == GRAVITY_ATOM_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    uint32_t idx = doc->nodes[elem].first_attr_idx;
    while (idx != kInvalidAttrIdx) {
        if (doc->attrs[idx].attr.name == name && doc->attrs[idx].attr.ns == ns) {
            return GRAVITY_OK;
        }
        idx = doc->attrs[idx].next_idx;
    }
    return gravity_dom_element_set_attr(doc, elem, ns, prefix, name, value, value_len);
}

GravityNodeKind gravity_dom_node_kind(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].kind : GRAVITY_NODE_NONE;
}

GravityNamespace gravity_dom_node_namespace(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].ns : GRAVITY_NS_NONE;
}

GravityAtom gravity_dom_node_local_name(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].local_name : GRAVITY_ATOM_INVALID;
}

GravityStrSpan gravity_dom_node_tag_name(const GravityDocument* doc, GravityNodeId node) {
    if (!is_valid_node(doc, node)) {
        return GravityStrSpan{nullptr, 0U};
    }
    return gravity_atom_name(doc->atoms, doc->nodes[node].local_name);
}

GravityNodeId gravity_dom_node_parent(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].parent : GRAVITY_NODE_INVALID;
}

GravityNodeId gravity_dom_node_first_child(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].first_child : GRAVITY_NODE_INVALID;
}

GravityNodeId gravity_dom_node_last_child(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].last_child : GRAVITY_NODE_INVALID;
}

GravityNodeId gravity_dom_node_prev_sibling(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].prev_sibling : GRAVITY_NODE_INVALID;
}

GravityNodeId gravity_dom_node_next_sibling(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].next_sibling : GRAVITY_NODE_INVALID;
}

GravityStrSpan gravity_dom_node_text(const GravityDocument* doc, GravityNodeId node) {
    if (!is_valid_node(doc, node)) {
        return GravityStrSpan{nullptr, 0U};
    }
    return GravityStrSpan{doc->nodes[node].text_data, doc->nodes[node].text_len};
}

bool gravity_dom_pi_info(const GravityDocument* doc,
                         GravityNodeId node,
                         GravityStrSpan* out_target,
                         GravityStrSpan* out_data) {
    if (!is_valid_node(doc, node) || doc->nodes[node].kind != GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        return false;
    }
    if (out_target != nullptr) {
        *out_target = GravityStrSpan{doc->nodes[node].pi_target, doc->nodes[node].pi_target_len};
    }
    if (out_data != nullptr) {
        *out_data = GravityStrSpan{doc->nodes[node].text_data, doc->nodes[node].text_len};
    }
    return true;
}

bool gravity_dom_doctype_info(const GravityDocument* doc, GravityNodeId node, GravityDoctypeView* out_info) {
    if (!is_valid_node(doc, node) || doc->nodes[node].kind != GRAVITY_NODE_DOCUMENT_TYPE ||
        out_info == nullptr) {
        return false;
    }
    *out_info = doc->nodes[node].doctype;
    return true;
}

size_t gravity_dom_element_attr_count(const GravityDocument* doc, GravityNodeId elem) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT) {
        return 0U;
    }
    return doc->nodes[elem].attr_count;
}

bool gravity_dom_element_attr_at(const GravityDocument* doc,
                                 GravityNodeId elem,
                                 size_t index,
                                 GravityAttrView* out_attr) {
    if (!is_valid_node(doc, elem) || out_attr == nullptr ||
        index >= doc->nodes[elem].attr_count) {
        return false;
    }
    uint32_t idx = doc->nodes[elem].first_attr_idx;
    for (size_t i = 0U; i < index && idx != kInvalidAttrIdx; ++i) {
        idx = doc->attrs[idx].next_idx;
    }
    if (idx == kInvalidAttrIdx) {
        return false;
    }
    const DomAttrRecord& r = doc->attrs[idx].attr;
    out_attr->ns = r.ns;
    out_attr->prefix = r.prefix;
    out_attr->name = r.name;
    out_attr->name_str = gravity_atom_name(doc->atoms, r.name);
    out_attr->value = r.value;
    return true;
}

bool gravity_dom_element_get_attr(const GravityDocument* doc,
                                  GravityNodeId elem,
                                  GravityAtom name,
                                  GravityStrSpan* out_value) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT ||
        name == GRAVITY_ATOM_INVALID || out_value == nullptr) {
        return false;
    }
    uint32_t idx = doc->nodes[elem].first_attr_idx;
    while (idx != kInvalidAttrIdx) {
        if (doc->attrs[idx].attr.name == name) {
            *out_value = doc->attrs[idx].attr.value;
            return true;
        }
        idx = doc->attrs[idx].next_idx;
    }
    return false;
}

GravityStatus gravity_dom_set_text(GravityDocument* doc,
                                   GravityNodeId text_or_elem,
                                   const char* text,
                                   size_t len) {
    if (!is_valid_node(doc, text_or_elem) || (text == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    DomNodeRecord& rec = doc->nodes[text_or_elem];
    if (rec.kind == GRAVITY_NODE_TEXT) {
        const std::string old_copy(rec.text_data != nullptr ? rec.text_data : "", rec.text_len);
        const size_t needed = len + 1U;
        if (needed > rec.text_cap) {
            auto* next = static_cast<char*>(gravity_realloc_aligned(
                doc->allocator, rec.text_data, rec.text_cap, needed, alignof(char)));
            if (next == nullptr) return GRAVITY_ERR_OOM;
            rec.text_data = next;
            rec.text_cap = needed;
        }
        if (len > 0U) std::memcpy(rec.text_data, text, len);
        rec.text_len = len;
        rec.text_data[len] = '\0';
        gravity_dom_mark_dirty(doc, text_or_elem, GRAVITY_DIRTY_LAYOUT | GRAVITY_DIRTY_PAINT);
        if (doc->runtime_ext != nullptr) {
            gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, text_or_elem,
                                                   GRAVITY_MUTATION_CHARACTER_DATA, nullptr, 0U,
                                                   old_copy.data(), old_copy.size());
        }
        return GRAVITY_OK;
    }
    if (rec.kind == GRAVITY_NODE_ELEMENT) {
        while (rec.first_child != GRAVITY_NODE_INVALID) {
            gravity_dom_remove_child(doc, rec.first_child);
        }
        if (len > 0U) {
            return gravity_dom_append_text_to_node(doc, text_or_elem, text, len);
        }
        return GRAVITY_OK;
    }
    return GRAVITY_ERR_INVALID_ARG;
}

GravityStatus gravity_dom_element_remove_attr(GravityDocument* doc,
                                              GravityNodeId elem,
                                              GravityAtom name) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT ||
        name == GRAVITY_ATOM_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    DomNodeRecord& rec = doc->nodes[elem];
    uint32_t prev = kInvalidAttrIdx;
    uint32_t idx = rec.first_attr_idx;
    while (idx != kInvalidAttrIdx) {
        if (doc->attrs[idx].attr.name == name) {
            const GravityStrSpan old_val = doc->attrs[idx].attr.value;
            const uint32_t next = doc->attrs[idx].next_idx;
            if (prev != kInvalidAttrIdx) doc->attrs[prev].next_idx = next;
            else rec.first_attr_idx = next;
            if (idx == rec.last_attr_idx) rec.last_attr_idx = prev;
            if (rec.attr_count > 0U) rec.attr_count -= 1U;
            gravity_dom_mark_dirty(doc, elem, GRAVITY_DIRTY_ALL);
            if (doc->runtime_ext != nullptr) {
                const GravityStrSpan an = gravity_atom_name(doc->atoms, name);
                gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, elem,
                                                       GRAVITY_MUTATION_ATTRIBUTES, an.data, an.length,
                                                       old_val.data, old_val.length);
            }
            return GRAVITY_OK;
        }
        prev = idx;
        idx = doc->attrs[idx].next_idx;
    }
    return GRAVITY_ERR_NOT_FOUND;
}

GravityStatus gravity_dom_class_list_toggle(GravityDocument* doc,
                                            GravityNodeId elem,
                                            const char* cls_name,
                                            size_t cls_len,
                                            bool force_set,
                                            bool force_val,
                                            bool* out_present) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT ||
        cls_name == nullptr || cls_len == 0U) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const std::string_view target(cls_name, cls_len);
    GravityStrSpan cur{};
    std::vector<std::string_view> tokens;
    bool present = false;
    if (gravity_dom_element_get_attr(doc, elem, GRAVITY_ATOM_ATTR_CLASS, &cur) && cur.length > 0U) {
        const std::string_view sv(cur.data, cur.length);
        size_t i = 0U;
        while (i < sv.size()) {
            while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t' || sv[i] == '\n')) ++i;
            const size_t s = i;
            while (i < sv.size() && sv[i] != ' ' && sv[i] != '\t' && sv[i] != '\n') ++i;
            if (i > s) {
                const std::string_view tok = sv.substr(s, i - s);
                if (tok == target) present = true;
                else tokens.push_back(tok);
            }
        }
    }
    const bool next_present = force_set ? force_val : !present;
    std::string rebuilt;
    for (size_t k = 0U; k < tokens.size(); ++k) {
        if (k > 0U) rebuilt.push_back(' ');
        rebuilt.append(tokens[k]);
    }
    if (next_present) {
        if (!rebuilt.empty()) rebuilt.push_back(' ');
        rebuilt.append(target);
    }
    if (out_present != nullptr) *out_present = next_present;
    return gravity_dom_element_set_attr(doc, elem, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                        GRAVITY_ATOM_ATTR_CLASS, rebuilt.data(), rebuilt.size());
}

uint32_t gravity_dom_node_dirty_flags(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].dirty_flags : GRAVITY_DIRTY_NONE;
}

void gravity_dom_mark_dirty(GravityDocument* doc, GravityNodeId node, uint32_t dirty_flags) {
    if (doc == nullptr) return;
    GravityNodeId cur = node;
    while (is_valid_node(doc, cur)) {
        doc->nodes[cur].dirty_flags |= dirty_flags;
        cur = doc->nodes[cur].parent;
    }
}

void gravity_dom_clear_dirty_subtree(GravityDocument* doc, GravityNodeId root) {
    if (doc == nullptr) return;
    const GravityNodeId start = (root == GRAVITY_NODE_INVALID) ? doc->root_node : root;
    if (!is_valid_node(doc, start)) return;
    std::vector<GravityNodeId> stack{start};
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        doc->nodes[cur].dirty_flags = GRAVITY_DIRTY_NONE;
        for (GravityNodeId ch = doc->nodes[cur].first_child;
             ch != GRAVITY_NODE_INVALID;
             ch = doc->nodes[ch].next_sibling) {
            stack.push_back(ch);
        }
    }
}

} /* extern "C" */
