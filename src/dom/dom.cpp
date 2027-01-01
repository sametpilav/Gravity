#include "dom_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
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
    GravityNodeId template_host;
    GravityNodeId shadow_root;
    GravityNodeId shadow_host;
    GravityShadowMode shadow_mode;
    GravityNodeId manual_slot;
    GravityNodeId form_owner;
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
    bool is_top_layer;
    bool is_custom_defined;
    bool post_insert_deferred;
    bool is_popover_open;
    bool has_dirty_checked;
    bool dirty_checked_value;
    bool script_already_started;
    bool shadow_manual;
    bool shadow_delegates_focus;
    bool shadow_clonable;
    bool is_indeterminate;
    uint8_t media_state_flags;
};

struct DomAttrSlot {
    DomAttrRecord attr;
    uint32_t next_idx;
};

constexpr uint32_t kInvalidAttrIdx = UINT32_MAX;
constexpr uint32_t kMaxIncrementalStyleDirtyLeaves = 1024U;
/* WHATWG HTML §13.2.6.4.7 declarative shadow root boolean attributes on <template> */
constexpr std::string_view kDeclarativeShadowClonableAttr = "shadowrootclonable";
constexpr std::string_view kDeclarativeShadowDelegatesFocusAttr = "shadowrootdelegatesfocus";

} /* namespace */

struct GravityDocument {
    const GravityAllocator* allocator;
    GravityArena* arena;
    GravityAtomTable* atoms;
    GravityQuirksMode quirks_mode;
    bool scripting_enabled;
    GravityNodeId root_node;
    uint64_t mutation_version;

    DomNodeRecord* nodes;
    size_t node_count;
    size_t node_capacity;

    DomAttrSlot* attrs;
    size_t attr_count;
    size_t attr_capacity;

    gravity::dom_internal::DomRuntimeState* runtime_ext;
    GravityNodeId focused_node;
    bool focus_visible;
    char* target_fragment;
    size_t target_fragment_len;
    std::unordered_map<GravityNodeId, std::vector<std::string>>* custom_states;
    GravityNodeId style_dirty_leaves[kMaxIncrementalStyleDirtyLeaves];
    uint32_t style_dirty_leaf_count;
    bool style_dirty_all;
    bool force_full_style_recalc;
};

namespace gravity::dom_internal {

DomRuntimeState* get_or_init_runtime(GravityDocument* doc) {
    if (doc == nullptr) return nullptr;
    if (doc->runtime_ext == nullptr) {
        doc->runtime_ext = create_runtime_state(doc->allocator);
    }
    return doc->runtime_ext;
}

uint64_t document_mutation_version(const GravityDocument* doc) noexcept {
    return doc != nullptr ? doc->mutation_version : 0U;
}

void increment_document_mutation_version(GravityDocument* doc) noexcept {
    if (doc != nullptr) {
        doc->mutation_version += 1U;
    }
}

bool document_style_dirty_all(const GravityDocument* doc) noexcept {
    return doc == nullptr || doc->style_dirty_all;
}

bool document_force_full_style_recalc(const GravityDocument* doc) noexcept {
    return doc != nullptr && doc->force_full_style_recalc;
}

const GravityNodeId* document_style_dirty_leaves(const GravityDocument* doc, size_t* out_count) noexcept {
    if (doc == nullptr) {
        if (out_count != nullptr) *out_count = 0U;
        return nullptr;
    }
    if (out_count != nullptr) *out_count = doc->style_dirty_leaf_count;
    return doc->style_dirty_leaves;
}

void document_clear_style_dirty(GravityDocument* doc) noexcept {
    if (doc == nullptr) return;
    doc->style_dirty_all = false;
    doc->force_full_style_recalc = false;
    doc->style_dirty_leaf_count = 0U;
}

static bool is_style_structural_atom(GravityAtom atom) noexcept {
    return atom == GRAVITY_ATOM_STYLE || atom == GRAVITY_ATOM_LINK || atom == GRAVITY_ATOM_BASE ||
           atom == GRAVITY_ATOM_TEMPLATE || atom == GRAVITY_ATOM_SLOT || atom == GRAVITY_ATOM_TABLE ||
           atom == GRAVITY_ATOM_THEAD || atom == GRAVITY_ATOM_TBODY || atom == GRAVITY_ATOM_TFOOT ||
           atom == GRAVITY_ATOM_TR || atom == GRAVITY_ATOM_COL || atom == GRAVITY_ATOM_COLGROUP ||
           atom == GRAVITY_ATOM_SVG || atom == GRAVITY_ATOM_INPUT || atom == GRAVITY_ATOM_SELECT ||
           atom == GRAVITY_ATOM_OPTION || atom == GRAVITY_ATOM_OPTGROUP || atom == GRAVITY_ATOM_TEXTAREA ||
           atom == GRAVITY_ATOM_IFRAME || atom == GRAVITY_ATOM_FRAME;
}

static bool is_node_connected_to_doc_root(const GravityDocument* doc, GravityNodeId node) noexcept {
    GravityNodeId cur = node;
    size_t hops = 0U;
    const size_t limit = doc->node_count + 1U;
    while (cur != GRAVITY_NODE_INVALID && cur < doc->node_count && hops < limit) {
        if (cur == doc->root_node) return true;
        const DomNodeRecord& r = doc->nodes[cur];
        cur = (r.kind == GRAVITY_NODE_SHADOW_ROOT && r.shadow_host != GRAVITY_NODE_INVALID)
                  ? r.shadow_host
                  : r.parent;
        ++hops;
    }
    return false;
}

static bool is_safe_incremental_style_leaf(const GravityDocument* doc,
                                           GravityNodeId node,
                                           bool require_last_sibling) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID || node >= doc->node_count) return false;
    const DomNodeRecord& r = doc->nodes[node];
    if (r.kind != GRAVITY_NODE_ELEMENT || r.first_child != GRAVITY_NODE_INVALID ||
        r.shadow_root != GRAVITY_NODE_INVALID ||
        (require_last_sibling && r.next_sibling != GRAVITY_NODE_INVALID) ||
        r.parent == GRAVITY_NODE_INVALID || r.parent >= doc->node_count ||
        r.ns != GRAVITY_NS_HTML || is_style_structural_atom(r.local_name)) {
        return false;
    }
    const DomNodeRecord& pr = doc->nodes[r.parent];
    if (pr.kind != GRAVITY_NODE_ELEMENT || pr.shadow_root != GRAVITY_NODE_INVALID ||
        pr.ns != GRAVITY_NS_HTML || is_style_structural_atom(pr.local_name)) {
        return false;
    }
    return is_node_connected_to_doc_root(doc, r.parent);
}

static void mark_dirty_preserve_style_tracking(GravityDocument* doc,
                                               GravityNodeId node,
                                               uint32_t dirty_flags) noexcept {
    if (doc == nullptr) return;
    doc->mutation_version += 1U;
    GravityNodeId cur = node;
    const size_t max_hops = doc->node_count + 1U;
    size_t hops = 0U;
    while (cur != GRAVITY_NODE_INVALID && cur < doc->node_count && hops < max_hops) {
        ++hops;
        doc->nodes[cur].dirty_flags |= dirty_flags;
        if (doc->nodes[cur].kind == GRAVITY_NODE_SHADOW_ROOT &&
            doc->nodes[cur].shadow_host != GRAVITY_NODE_INVALID &&
            doc->nodes[cur].shadow_host < doc->node_count) {
            cur = doc->nodes[cur].shadow_host;
        } else {
            cur = doc->nodes[cur].parent;
        }
    }
}

static void record_style_dirty_leaf(GravityDocument* doc, GravityNodeId leaf) noexcept {
    if (doc == nullptr || doc->style_dirty_all) return;
    for (uint32_t i = 0U; i < doc->style_dirty_leaf_count; ++i) {
        if (doc->style_dirty_leaves[i] == leaf) return;
    }
    if (doc->style_dirty_leaf_count < kMaxIncrementalStyleDirtyLeaves) {
        doc->style_dirty_leaves[doc->style_dirty_leaf_count++] = leaf;
    } else {
        doc->style_dirty_all = true;
        doc->style_dirty_leaf_count = 0U;
    }
}

} /* namespace gravity::dom_internal */

namespace {

bool is_valid_node(const GravityDocument* doc, GravityNodeId id) noexcept;
bool is_ancestor(const GravityDocument* doc, GravityNodeId candidate, GravityNodeId node) noexcept;
bool is_host_including_inclusive_ancestor(const GravityDocument* doc,
                                          GravityNodeId candidate,
                                          GravityNodeId node) noexcept;

size_t compute_child_index(const GravityDocument* doc,
                           GravityNodeId parent,
                           GravityNodeId target_child) noexcept {
    size_t idx = 0U;
    for (GravityNodeId c = doc->nodes[parent].first_child; c != GRAVITY_NODE_INVALID;
         c = doc->nodes[c].next_sibling) {
        if (c == target_child) return idx;
        ++idx;
    }
    return idx;
}

size_t count_children(const GravityDocument* doc, GravityNodeId parent) noexcept {
    size_t cnt = 0U;
    for (GravityNodeId c = doc->nodes[parent].first_child; c != GRAVITY_NODE_INVALID;
         c = doc->nodes[c].next_sibling) {
        ++cnt;
    }
    return cnt;
}

GravityStatus replace_node_text_buffer(GravityDocument* doc,
                                       DomNodeRecord& rec,
                                       const char* data,
                                       size_t len) {
    size_t needed = 0U;
    if (!gravity_checked_add_size(len, 1U, &needed)) {
        return GRAVITY_ERR_OVERFLOW;
    }
    if (rec.text_cap == 0U || needed > rec.text_cap) {
        size_t cap = rec.text_cap == 0U ? 64U : rec.text_cap;
        while (cap < needed) {
            if (!gravity_checked_mul_size(cap, kGrowthFactor, &cap)) {
                cap = needed;
                break;
            }
        }
        char* next = nullptr;
        if (rec.text_cap == 0U) {
            next = static_cast<char*>(gravity_alloc_aligned(doc->allocator, cap, alignof(char)));
        } else {
            next = static_cast<char*>(gravity_realloc_aligned(
                doc->allocator, rec.text_data, rec.text_cap, cap, alignof(char)));
        }
        if (next == nullptr) {
            return GRAVITY_ERR_OOM;
        }
        rec.text_data = next;
        rec.text_cap = cap;
    }
    if (len > 0U && data != nullptr) {
        std::memcpy(rec.text_data, data, len);
    }
    rec.text_len = len;
    rec.text_data[len] = '\0';
    return GRAVITY_OK;
}

bool can_insert_into_parent(const GravityDocument* doc,
                            GravityNodeId parent,
                            GravityNodeId child,
                            GravityNodeId ref_child = GRAVITY_NODE_INVALID,
                            GravityNodeId ignore_existing = GRAVITY_NODE_INVALID) noexcept {
    const DomNodeRecord& p = doc->nodes[parent];
    if (p.kind != GRAVITY_NODE_DOCUMENT && p.kind != GRAVITY_NODE_DOCUMENT_FRAGMENT &&
        p.kind != GRAVITY_NODE_SHADOW_ROOT && p.kind != GRAVITY_NODE_ELEMENT) {
        return false;
    }
    const DomNodeRecord& c = doc->nodes[child];
    if (c.kind == GRAVITY_NODE_DOCUMENT || c.kind == GRAVITY_NODE_SHADOW_ROOT) {
        return false;
    }
    if (p.kind == GRAVITY_NODE_DOCUMENT) {
        if (c.kind == GRAVITY_NODE_TEXT) {
            return false;
        }
        if (c.kind == GRAVITY_NODE_ELEMENT) {
            bool at_or_after_ref = false;
            for (GravityNodeId it = p.first_child; it != GRAVITY_NODE_INVALID;
                 it = doc->nodes[it].next_sibling) {
                if (ref_child != GRAVITY_NODE_INVALID && it == ref_child) at_or_after_ref = true;
                if (it != child && it != ignore_existing) {
                    if (doc->nodes[it].kind == GRAVITY_NODE_ELEMENT) return false;
                    if (at_or_after_ref && doc->nodes[it].kind == GRAVITY_NODE_DOCUMENT_TYPE) return false;
                }
            }
        }
        if (c.kind == GRAVITY_NODE_DOCUMENT_TYPE) {
            bool before_ref = true;
            for (GravityNodeId it = p.first_child; it != GRAVITY_NODE_INVALID;
                 it = doc->nodes[it].next_sibling) {
                if (it == ref_child) before_ref = false;
                if (it != child && it != ignore_existing) {
                    if (doc->nodes[it].kind == GRAVITY_NODE_DOCUMENT_TYPE) return false;
                    if (before_ref && doc->nodes[it].kind == GRAVITY_NODE_ELEMENT) return false;
                }
            }
        }
    } else if (c.kind == GRAVITY_NODE_DOCUMENT_TYPE) {
        return false;
    }
    return true;
}

bool can_insert_fragment_children(const GravityDocument* doc,
                                  GravityNodeId parent,
                                  GravityNodeId fragment,
                                  GravityNodeId ref_child = GRAVITY_NODE_INVALID,
                                  GravityNodeId ignore_existing = GRAVITY_NODE_INVALID) noexcept {
    const DomNodeRecord& p = doc->nodes[parent];
    if (p.kind != GRAVITY_NODE_DOCUMENT && p.kind != GRAVITY_NODE_DOCUMENT_FRAGMENT &&
        p.kind != GRAVITY_NODE_SHADOW_ROOT && p.kind != GRAVITY_NODE_ELEMENT) {
        return false;
    }
    size_t frag_elems = 0U;
    size_t frag_doctypes = 0U;
    bool saw_elem_in_frag = false;
    for (GravityNodeId gc = doc->nodes[fragment].first_child; gc != GRAVITY_NODE_INVALID;
         gc = doc->nodes[gc].next_sibling) {
        if (is_host_including_inclusive_ancestor(doc, gc, parent) ||
            !can_insert_into_parent(doc, parent, gc, ref_child, ignore_existing)) {
            return false;
        }
        if (doc->nodes[gc].kind == GRAVITY_NODE_ELEMENT) {
            ++frag_elems;
            saw_elem_in_frag = true;
        }
        if (doc->nodes[gc].kind == GRAVITY_NODE_DOCUMENT_TYPE) {
            ++frag_doctypes;
            if (saw_elem_in_frag && p.kind == GRAVITY_NODE_DOCUMENT) return false;
        }
    }
    if (p.kind == GRAVITY_NODE_DOCUMENT && (frag_elems > 1U || frag_doctypes > 1U)) {
        return false;
    }
    return true;
}

void unlink_child_raw(GravityDocument* doc, GravityNodeId child) noexcept {
    DomNodeRecord& c = doc->nodes[child];
    const GravityNodeId parent_id = c.parent;
    if (parent_id == GRAVITY_NODE_INVALID) return;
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
}

void link_single_child_before(GravityDocument* doc,
                              GravityNodeId parent,
                              GravityNodeId child,
                              GravityNodeId ref_child) noexcept {
    DomNodeRecord& p = doc->nodes[parent];
    DomNodeRecord& c = doc->nodes[child];
    if (ref_child == GRAVITY_NODE_INVALID) {
        c.parent = parent;
        c.prev_sibling = p.last_child;
        c.next_sibling = GRAVITY_NODE_INVALID;
        if (p.last_child != GRAVITY_NODE_INVALID) {
            doc->nodes[p.last_child].next_sibling = child;
        } else {
            p.first_child = child;
        }
        p.last_child = child;
    } else {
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
    }
}

GravityStatus remove_child_internal(GravityDocument* doc,
                                    GravityNodeId child,
                                    bool emit_observer) {
    if (!is_valid_node(doc, child)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId parent_id = doc->nodes[child].parent;
    if (parent_id == GRAVITY_NODE_INVALID) {
        return GRAVITY_OK;
    }
    const bool track_ranges = gravity::dom_internal::has_active_ranges(doc->runtime_ext);
    const bool track_obs = emit_observer && gravity::dom_internal::has_active_observers(doc->runtime_ext);
    const size_t remove_idx = track_ranges ? compute_child_index(doc, parent_id, child) : 0U;
    const GravityNodeId prev_sib = doc->nodes[child].prev_sibling;
    const GravityNodeId next_sib = doc->nodes[child].next_sibling;

    unlink_child_raw(doc, child);
    doc->mutation_version += 1U;
    if (doc->nodes[parent_id].kind == GRAVITY_NODE_ELEMENT &&
        doc->nodes[parent_id].local_name == GRAVITY_ATOM_STYLE &&
        doc->nodes[child].kind == GRAVITY_NODE_TEXT) {
        gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, parent_id, GRAVITY_DIRTY_ALL);
    } else {
        gravity_dom_mark_dirty(doc, parent_id, GRAVITY_DIRTY_ALL);
    }

    if (track_ranges) {
        gravity::dom_internal::notify_ranges_on_remove(doc, doc->runtime_ext, parent_id, remove_idx, child);
    }
    if (track_obs) {
        gravity::dom_internal::ChildListMutationInfo info{};
        info.removed_nodes = &child;
        info.removed_count = 1U;
        info.prev_sibling = prev_sib;
        info.next_sibling = next_sib;
        gravity::dom_internal::notify_child_list_mutation(doc, doc->runtime_ext, parent_id, info);
    }
    return GRAVITY_OK;
}

GravityStatus insert_before_internal(GravityDocument* doc,
                                     GravityNodeId parent,
                                     GravityNodeId child,
                                     GravityNodeId ref_child,
                                     bool emit_observer,
                                     std::vector<GravityNodeId>* out_added_nodes = nullptr) {
    if (!is_valid_node(doc, parent) || !is_valid_node(doc, child) ||
        is_host_including_inclusive_ancestor(doc, child, parent)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (ref_child != GRAVITY_NODE_INVALID &&
        (!is_valid_node(doc, ref_child) || doc->nodes[ref_child].parent != parent)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (child == ref_child) {
        return GRAVITY_OK;
    }

    if (doc->nodes[child].kind == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
        if (!can_insert_fragment_children(doc, parent, child, ref_child)) {
            return GRAVITY_ERR_INVALID_STATE;
        }
        std::vector<GravityNodeId> moved;
        for (GravityNodeId gc = doc->nodes[child].first_child; gc != GRAVITY_NODE_INVALID;
             gc = doc->nodes[gc].next_sibling) {
            moved.push_back(gc);
        }
        if (moved.empty()) {
            return GRAVITY_OK;
        }
        const bool track_ranges = gravity::dom_internal::has_active_ranges(doc->runtime_ext);
        const bool track_obs = gravity::dom_internal::has_active_observers(doc->runtime_ext);
        const size_t ins_idx =
            track_ranges ? (ref_child == GRAVITY_NODE_INVALID ? count_children(doc, parent)
                                                              : compute_child_index(doc, parent, ref_child))
                         : 0U;
        const GravityNodeId prev_sib =
            (ref_child != GRAVITY_NODE_INVALID) ? doc->nodes[ref_child].prev_sibling
                                                : doc->nodes[parent].last_child;
        const GravityNodeId next_sib = ref_child;

        for (size_t i = 0U; i < moved.size(); ++i) {
            unlink_child_raw(doc, moved[i]);
        }
        if (track_ranges) {
            for (size_t i = moved.size(); i > 0U; --i) {
                gravity::dom_internal::notify_ranges_on_remove(
                    doc, doc->runtime_ext, child, i - 1U, moved[i - 1U]);
            }
        }
        if (emit_observer && track_obs) {
            gravity::dom_internal::ChildListMutationInfo frag_info{};
            frag_info.removed_nodes = moved.data();
            frag_info.removed_count = moved.size();
            gravity::dom_internal::notify_child_list_mutation(doc, doc->runtime_ext, child, frag_info);
        }

        for (GravityNodeId gc : moved) {
            link_single_child_before(doc, parent, gc, ref_child);
        }
        doc->mutation_version += 1U;
        gravity_dom_mark_dirty(doc, parent, GRAVITY_DIRTY_ALL);
        if (track_ranges) {
            gravity::dom_internal::notify_ranges_on_insert(doc, doc->runtime_ext, parent, ins_idx, moved.size());
        }
        if (emit_observer && track_obs) {
            gravity::dom_internal::ChildListMutationInfo info{};
            info.added_nodes = moved.data();
            info.added_count = moved.size();
            info.prev_sibling = prev_sib;
            info.next_sibling = next_sib;
            gravity::dom_internal::notify_child_list_mutation(doc, doc->runtime_ext, parent, info);
        }
        if (out_added_nodes != nullptr) {
            *out_added_nodes = std::move(moved);
        }
        return GRAVITY_OK;
    }

    if (!can_insert_into_parent(doc, parent, child, ref_child)) {
        return doc->nodes[child].kind == GRAVITY_NODE_TEXT ? GRAVITY_ERR_INVALID_ARG
                                                           : GRAVITY_ERR_INVALID_STATE;
    }
    if (doc->nodes[child].parent != GRAVITY_NODE_INVALID) {
        if (ref_child == doc->nodes[child].next_sibling && doc->nodes[child].parent == parent) {
            return GRAVITY_OK;
        }
        remove_child_internal(doc, child, emit_observer);
    }

    const bool track_ranges = gravity::dom_internal::has_active_ranges(doc->runtime_ext);
    const bool track_obs = emit_observer && gravity::dom_internal::has_active_observers(doc->runtime_ext);
    const size_t ins_idx =
        track_ranges ? (ref_child == GRAVITY_NODE_INVALID ? count_children(doc, parent)
                                                          : compute_child_index(doc, parent, ref_child))
                     : 0U;
    const GravityNodeId prev_sib =
        (ref_child != GRAVITY_NODE_INVALID) ? doc->nodes[ref_child].prev_sibling
                                            : doc->nodes[parent].last_child;
    const GravityNodeId next_sib = ref_child;

    link_single_child_before(doc, parent, child, ref_child);
    doc->mutation_version += 1U;
    if (ref_child == GRAVITY_NODE_INVALID &&
        gravity::dom_internal::is_safe_incremental_style_leaf(doc, child, true)) {
        gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, parent, GRAVITY_DIRTY_ALL);
        gravity::dom_internal::record_style_dirty_leaf(doc, child);
    } else {
        gravity_dom_mark_dirty(doc, parent, GRAVITY_DIRTY_ALL);
    }

    if (track_ranges) {
        gravity::dom_internal::notify_ranges_on_insert(doc, doc->runtime_ext, parent, ins_idx, 1U);
    }
    if (track_obs) {
        gravity::dom_internal::ChildListMutationInfo info{};
        info.added_nodes = &child;
        info.added_count = 1U;
        info.prev_sibling = prev_sib;
        info.next_sibling = next_sib;
        gravity::dom_internal::notify_child_list_mutation(doc, doc->runtime_ext, parent, info);
    }
    if (out_added_nodes != nullptr) {
        out_added_nodes->push_back(child);
    }
    return GRAVITY_OK;
}

GravityStatus clone_node_subtree(GravityDocument* doc,
                                 GravityNodeId root_src,
                                 bool deep,
                                 GravityNodeId* out_clone) {
    auto clone_single = [&](GravityNodeId src) -> GravityNodeId {
        /* Copy by value: subsequent gravity_dom_create_* calls may reallocate doc->nodes. */
        const DomNodeRecord r = doc->nodes[src];
        switch (r.kind) {
            case GRAVITY_NODE_ELEMENT: {
                const GravityNodeId dst = gravity_dom_create_element(doc, r.ns, r.local_name);
                if (dst == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
                if (r.ns == GRAVITY_NS_HTML && r.local_name == GRAVITY_ATOM_TEMPLATE) {
                    const GravityNodeId tpl = gravity_dom_create_fragment(doc);
                    if (tpl != GRAVITY_NODE_INVALID) {
                        gravity_dom_set_template_content(doc, dst, tpl);
                    }
                }
                const size_t ac = gravity_dom_element_attr_count(doc, src);
                for (size_t i = 0U; i < ac; ++i) {
                    GravityAttrView av{};
                    if (gravity_dom_element_attr_at(doc, src, i, &av)) {
                        if (gravity_dom_element_set_attr(doc, dst, av.ns, av.prefix, av.name,
                                                         av.value.data, av.value.length) != GRAVITY_OK) {
                            return GRAVITY_NODE_INVALID;
                        }
                    }
                }
                return dst;
            }
            case GRAVITY_NODE_TEXT:
                return gravity_dom_create_text(doc, r.text_data, r.text_len);
            case GRAVITY_NODE_COMMENT:
                return gravity_dom_create_comment(doc, r.text_data, r.text_len);
            case GRAVITY_NODE_PROCESSING_INSTRUCTION:
                return gravity_dom_create_pi(doc, r.pi_target, r.pi_target_len, r.text_data, r.text_len);
            case GRAVITY_NODE_DOCUMENT_TYPE:
                return gravity_dom_create_doctype(doc, r.doctype.name, r.doctype.public_id,
                                                  r.doctype.system_id, r.doctype.force_quirks);
            case GRAVITY_NODE_DOCUMENT_FRAGMENT:
                return gravity_dom_create_fragment(doc);
            default:
                return GRAVITY_NODE_INVALID;
        }
    };

    const GravityNodeId root_dst = clone_single(root_src);
    if (root_dst == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_OOM;
    }
    struct CopyWork {
        GravityNodeId src_parent;
        GravityNodeId dst_parent;
    };
    std::vector<CopyWork> stack;
    auto maybe_clone_clonable_shadow = [&](GravityNodeId src_el, GravityNodeId dst_el) {
        if (src_el == GRAVITY_NODE_INVALID || dst_el == GRAVITY_NODE_INVALID) return;
        const GravityNodeId s_sr = doc->nodes[src_el].shadow_root;
        if (s_sr == GRAVITY_NODE_INVALID || !doc->nodes[s_sr].shadow_clonable) return;
        const GravityNodeId d_sr = gravity_dom_attach_shadow(doc, dst_el, doc->nodes[s_sr].shadow_mode);
        if (d_sr != GRAVITY_NODE_INVALID) {
            doc->nodes[d_sr].shadow_manual = doc->nodes[s_sr].shadow_manual;
            doc->nodes[d_sr].shadow_delegates_focus = doc->nodes[s_sr].shadow_delegates_focus;
            doc->nodes[d_sr].shadow_clonable = true;
            if (deep) stack.push_back(CopyWork{s_sr, d_sr});
        }
    };
    maybe_clone_clonable_shadow(root_src, root_dst);
    if (!deep) {
        *out_clone = root_dst;
        return GRAVITY_OK;
    }

    stack.push_back(CopyWork{root_src, root_dst});
    if (doc->nodes[root_src].template_content != GRAVITY_NODE_INVALID &&
        doc->nodes[root_dst].template_content != GRAVITY_NODE_INVALID) {
        stack.push_back(CopyWork{doc->nodes[root_src].template_content,
                                 doc->nodes[root_dst].template_content});
    }

    while (!stack.empty()) {
        const CopyWork w = stack.back();
        stack.pop_back();
        for (GravityNodeId sc = doc->nodes[w.src_parent].first_child;
             sc != GRAVITY_NODE_INVALID;
             sc = doc->nodes[sc].next_sibling) {
            const GravityNodeId dc = clone_single(sc);
            if (dc == GRAVITY_NODE_INVALID) return GRAVITY_ERR_OOM;
            link_single_child_before(doc, w.dst_parent, dc, GRAVITY_NODE_INVALID);
            stack.push_back(CopyWork{sc, dc});
            maybe_clone_clonable_shadow(sc, dc);
            if (doc->nodes[sc].template_content != GRAVITY_NODE_INVALID &&
                doc->nodes[dc].template_content != GRAVITY_NODE_INVALID) {
                stack.push_back(CopyWork{doc->nodes[sc].template_content,
                                         doc->nodes[dc].template_content});
            }
        }
    }
    *out_clone = root_dst;
    return GRAVITY_OK;
}

GravityStatus allocate_owned_string_buf(const GravityAllocator* allocator,
                                        std::string_view text,
                                        GravityOwnedBuffer* out_utf8) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    const size_t cap = text.size() + 1U;
    auto* buf = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, cap, alignof(uint8_t)));
    if (buf == nullptr) return GRAVITY_ERR_OOM;
    if (!text.empty()) std::memcpy(buf, text.data(), text.size());
    buf[text.size()] = '\0';
    out_utf8->data = buf;
    out_utf8->length = text.size();
    out_utf8->capacity = cap;
    out_utf8->allocator = alloc;
    return GRAVITY_OK;
}

GravityNodeId find_slot_for_child_internal(const GravityDocument* doc,
                                           GravityNodeId child,
                                           bool respect_closed_for_caller) noexcept {
    if (!is_valid_node(doc, child)) return GRAVITY_NODE_INVALID;
    const GravityNodeKind k = doc->nodes[child].kind;
    if (k != GRAVITY_NODE_ELEMENT && k != GRAVITY_NODE_TEXT) return GRAVITY_NODE_INVALID;
    const GravityNodeId host = doc->nodes[child].parent;
    if (!is_valid_node(doc, host) || doc->nodes[host].kind != GRAVITY_NODE_ELEMENT) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId sr = doc->nodes[host].shadow_root;
    if (sr == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
    if (respect_closed_for_caller && doc->nodes[sr].shadow_mode == GRAVITY_SHADOW_MODE_CLOSED) {
        return GRAVITY_NODE_INVALID;
    }
    if (doc->nodes[sr].shadow_manual) {
        const GravityNodeId mslot = doc->nodes[child].manual_slot;
        if (is_valid_node(doc, mslot) && doc->nodes[mslot].kind == GRAVITY_NODE_ELEMENT &&
            doc->nodes[mslot].ns == GRAVITY_NS_HTML &&
            doc->nodes[mslot].local_name == GRAVITY_ATOM_SLOT &&
            gravity_dom_tree_root(doc, mslot) == sr) {
            return mslot;
        }
        return GRAVITY_NODE_INVALID;
    }
    std::string_view wanted_name;
    if (k == GRAVITY_NODE_ELEMENT) {
        GravityStrSpan sp{};
        if (gravity_dom_element_get_attr(doc, child, GRAVITY_ATOM_ATTR_SLOT, &sp) && sp.data != nullptr) {
            wanted_name = std::string_view(sp.data, sp.length);
        }
    }

    std::vector<GravityNodeId> stack;
    for (GravityNodeId c = doc->nodes[sr].last_child; c != GRAVITY_NODE_INVALID;
         c = doc->nodes[c].prev_sibling) {
        stack.push_back(c);
    }
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        if (doc->nodes[cur].kind == GRAVITY_NODE_ELEMENT) {
            if (doc->nodes[cur].ns == GRAVITY_NS_HTML &&
                doc->nodes[cur].local_name == GRAVITY_ATOM_SLOT) {
                GravityStrSpan sn{};
                std::string_view slot_name;
                if (gravity_dom_element_get_attr(doc, cur, GRAVITY_ATOM_ATTR_NAME, &sn) &&
                    sn.data != nullptr) {
                    slot_name = std::string_view(sn.data, sn.length);
                }
                if (slot_name == wanted_name) {
                    return cur;
                }
            }
            for (GravityNodeId c = doc->nodes[cur].last_child; c != GRAVITY_NODE_INVALID;
                 c = doc->nodes[c].prev_sibling) {
                stack.push_back(c);
            }
        }
    }
    return GRAVITY_NODE_INVALID;
}

} /* namespace */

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
    const size_t max_hops = doc->node_count + 1U;
    size_t hops = 0U;
    while (cur != GRAVITY_NODE_INVALID && cur < doc->node_count && hops < max_hops) {
        if (cur == candidate) {
            return true;
        }
        cur = doc->nodes[cur].parent;
        ++hops;
    }
    return false;
}

/* WHATWG DOM §4.2.1: host-including inclusive ancestor walks parent, shadow root host,
   and <template> content DocumentFragment host to prevent cyclic cross-tree graphs. */
bool is_host_including_inclusive_ancestor(const GravityDocument* doc,
                                          GravityNodeId candidate,
                                          GravityNodeId node) noexcept {
    GravityNodeId cur = node;
    const size_t max_hops = doc->node_count + 1U;
    size_t hops = 0U;
    while (cur != GRAVITY_NODE_INVALID && cur < doc->node_count && hops < max_hops) {
        if (cur == candidate) {
            return true;
        }
        const DomNodeRecord& r = doc->nodes[cur];
        if (r.kind == GRAVITY_NODE_SHADOW_ROOT && is_valid_node(doc, r.shadow_host)) {
            cur = r.shadow_host;
        } else if (r.kind == GRAVITY_NODE_DOCUMENT_FRAGMENT && is_valid_node(doc, r.template_host)) {
            cur = r.template_host;
        } else {
            cur = r.parent;
        }
        ++hops;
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
    doc->mutation_version = 1U;
    doc->style_dirty_all = true;
    doc->force_full_style_recalc = false;
    doc->style_dirty_leaf_count = 0U;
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
    delete doc->custom_states;
    doc->custom_states = nullptr;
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

bool gravity_document_scripting_enabled(const GravityDocument* doc) {
    return doc != nullptr && doc->scripting_enabled;
}

void gravity_document_set_scripting_enabled(GravityDocument* doc, bool enabled) {
    if (doc != nullptr) {
        doc->scripting_enabled = enabled;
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
    return remove_child_internal(doc, child, true);
}

GravityStatus gravity_dom_append_child(GravityDocument* doc, GravityNodeId parent, GravityNodeId child) {
    return insert_before_internal(doc, parent, child, GRAVITY_NODE_INVALID, true);
}

GravityStatus gravity_dom_insert_before(GravityDocument* doc,
                                        GravityNodeId parent,
                                        GravityNodeId child,
                                        GravityNodeId ref_child) {
    return insert_before_internal(doc, parent, child, ref_child, true);
}

GravityStatus gravity_dom_replace_child(GravityDocument* doc,
                                        GravityNodeId parent,
                                        GravityNodeId new_child,
                                        GravityNodeId old_child) {
    if (!is_valid_node(doc, parent) || !is_valid_node(doc, new_child) ||
        !is_valid_node(doc, old_child) || doc->nodes[old_child].parent != parent ||
        is_host_including_inclusive_ancestor(doc, new_child, parent)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId raw_ref_after = doc->nodes[old_child].next_sibling;
    const bool new_is_frag = (doc->nodes[new_child].kind == GRAVITY_NODE_DOCUMENT_FRAGMENT);
    if (new_is_frag) {
        if (!can_insert_fragment_children(doc, parent, new_child, raw_ref_after, old_child)) {
            return GRAVITY_ERR_INVALID_STATE;
        }
    } else if (!can_insert_into_parent(doc, parent, new_child, raw_ref_after, old_child)) {
        return doc->nodes[new_child].kind == GRAVITY_NODE_TEXT ? GRAVITY_ERR_INVALID_ARG
                                                               : GRAVITY_ERR_INVALID_STATE;
    }

    GravityNodeId ref_after = raw_ref_after;
    if (ref_after == new_child) {
        ref_after = doc->nodes[new_child].next_sibling;
    }
    /* WHATWG DOM §4.2.3: adopting/removing existing new_child emits its removal record before replace */
    if (!new_is_frag && doc->nodes[new_child].parent != GRAVITY_NODE_INVALID) {
        const GravityStatus ast = remove_child_internal(doc, new_child, true);
        if (ast != GRAVITY_OK) return ast;
    }
    const GravityNodeId prev_sib = doc->nodes[old_child].prev_sibling;

    GravityNodeId removed_node = GRAVITY_NODE_INVALID;
    if (doc->nodes[old_child].parent == parent) {
        const GravityStatus rst = remove_child_internal(doc, old_child, false);
        if (rst != GRAVITY_OK) return rst;
        removed_node = old_child;
    }

    std::vector<GravityNodeId> added;
    const GravityStatus ist = insert_before_internal(
        doc, parent, new_child, ref_after, false, &added);
    if (ist != GRAVITY_OK) return ist;

    if (gravity::dom_internal::has_active_observers(doc->runtime_ext)) {
        gravity::dom_internal::ChildListMutationInfo info{};
        info.added_nodes = added.empty() ? nullptr : added.data();
        info.added_count = added.size();
        info.removed_nodes = (removed_node != GRAVITY_NODE_INVALID) ? &removed_node : nullptr;
        info.removed_count = (removed_node != GRAVITY_NODE_INVALID) ? 1U : 0U;
        info.prev_sibling = (removed_node != GRAVITY_NODE_INVALID)
                                ? prev_sib
                                : (ref_after != GRAVITY_NODE_INVALID ? doc->nodes[ref_after].prev_sibling
                                                                     : doc->nodes[parent].last_child);
        if (removed_node == GRAVITY_NODE_INVALID && !added.empty()) {
            info.prev_sibling = doc->nodes[added.front()].prev_sibling;
        }
        info.next_sibling = ref_after;
        gravity::dom_internal::notify_child_list_mutation(doc, doc->runtime_ext, parent, info);
    }
    return GRAVITY_OK;
}

GravityStatus gravity_dom_replace_children(GravityDocument* doc,
                                           GravityNodeId parent,
                                           const GravityNodeId* nodes,
                                           size_t count) {
    if (!is_valid_node(doc, parent)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeKind pk = doc->nodes[parent].kind;
    if (pk != GRAVITY_NODE_DOCUMENT && pk != GRAVITY_NODE_DOCUMENT_FRAGMENT &&
        pk != GRAVITY_NODE_SHADOW_ROOT && pk != GRAVITY_NODE_ELEMENT) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    for (size_t i = 0U; i < count; ++i) {
        const GravityNodeId n = nodes[i];
        if (!is_valid_node(doc, n) || is_host_including_inclusive_ancestor(doc, n, parent)) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        const GravityNodeKind nk = doc->nodes[n].kind;
        if (nk == GRAVITY_NODE_DOCUMENT || nk == GRAVITY_NODE_SHADOW_ROOT) {
            return GRAVITY_ERR_INVALID_STATE;
        }
        if (pk != GRAVITY_NODE_DOCUMENT && nk == GRAVITY_NODE_DOCUMENT_TYPE) {
            return GRAVITY_ERR_INVALID_STATE;
        }
    }
    if (pk == GRAVITY_NODE_DOCUMENT) {
        size_t el_cnt = 0U;
        size_t dt_cnt = 0U;
        bool saw_el = false;
        auto check_doc_child = [&](GravityNodeId ch) -> bool {
            const GravityNodeKind ck = doc->nodes[ch].kind;
            if (ck == GRAVITY_NODE_TEXT) return false;
            if (ck == GRAVITY_NODE_ELEMENT) {
                ++el_cnt;
                saw_el = true;
            } else if (ck == GRAVITY_NODE_DOCUMENT_TYPE) {
                ++dt_cnt;
                if (saw_el) return false;
            }
            return el_cnt <= 1U && dt_cnt <= 1U;
        };
        for (size_t i = 0U; i < count; ++i) {
            const GravityNodeId n = nodes[i];
            if (doc->nodes[n].kind == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
                for (GravityNodeId gc = doc->nodes[n].first_child; gc != GRAVITY_NODE_INVALID;
                     gc = doc->nodes[gc].next_sibling) {
                    if (!check_doc_child(gc)) return GRAVITY_ERR_INVALID_STATE;
                }
            } else if (!check_doc_child(n)) {
                return doc->nodes[n].kind == GRAVITY_NODE_TEXT ? GRAVITY_ERR_INVALID_ARG
                                                               : GRAVITY_ERR_INVALID_STATE;
            }
        }
    }
    std::vector<GravityNodeId> removed_old;
    for (GravityNodeId c = doc->nodes[parent].first_child; c != GRAVITY_NODE_INVALID;
         c = doc->nodes[c].next_sibling) {
        removed_old.push_back(c);
    }
    /* Detach incoming nodes that live in a DIFFERENT parent first so external observers record removal */
    for (size_t i = 0U; i < count; ++i) {
        const GravityNodeId n = nodes[i];
        if (doc->nodes[n].kind == GRAVITY_NODE_DOCUMENT_FRAGMENT) continue;
        const GravityNodeId op = doc->nodes[n].parent;
        if (op != GRAVITY_NODE_INVALID && op != parent) {
            remove_child_internal(doc, n, true);
        }
    }
    while (doc->nodes[parent].first_child != GRAVITY_NODE_INVALID) {
        remove_child_internal(doc, doc->nodes[parent].first_child, false);
    }
    std::vector<GravityNodeId> added_all;
    for (size_t i = 0U; i < count; ++i) {
        const GravityNodeId n = nodes[i];
        if (doc->nodes[n].parent != GRAVITY_NODE_INVALID) {
            remove_child_internal(doc, n, true);
        }
        std::vector<GravityNodeId> step_added;
        const GravityStatus st = insert_before_internal(doc, parent, n, GRAVITY_NODE_INVALID, false, &step_added);
        if (st != GRAVITY_OK) return st;
        added_all.insert(added_all.end(), step_added.begin(), step_added.end());
    }
    if ((!removed_old.empty() || !added_all.empty()) &&
        gravity::dom_internal::has_active_observers(doc->runtime_ext)) {
        gravity::dom_internal::ChildListMutationInfo info{};
        info.added_nodes = added_all.empty() ? nullptr : added_all.data();
        info.added_count = added_all.size();
        info.removed_nodes = removed_old.empty() ? nullptr : removed_old.data();
        info.removed_count = removed_old.size();
        gravity::dom_internal::notify_child_list_mutation(doc, doc->runtime_ext, parent, info);
    }
    return GRAVITY_OK;
}

GravityStatus gravity_dom_move_before(GravityDocument* doc,
                                      GravityNodeId parent,
                                      GravityNodeId node,
                                      GravityNodeId child) {
    if (!is_valid_node(doc, parent) || !is_valid_node(doc, node) ||
        is_host_including_inclusive_ancestor(doc, node, parent)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeKind nk = doc->nodes[node].kind;
    if (nk == GRAVITY_NODE_DOCUMENT || nk == GRAVITY_NODE_DOCUMENT_FRAGMENT || nk == GRAVITY_NODE_NONE) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (child != GRAVITY_NODE_INVALID && (!is_valid_node(doc, child) || doc->nodes[child].parent != parent)) {
        return GRAVITY_ERR_NOT_FOUND;
    }
    if (doc->nodes[node].parent == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (child == node) {
        child = doc->nodes[node].next_sibling;
    }
    if (!can_insert_into_parent(doc, parent, node, GRAVITY_NODE_INVALID)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId old_parent = doc->nodes[node].parent;
    const GravityStatus st = insert_before_internal(doc, parent, node, child, true);
    if (st == GRAVITY_OK) {
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
        if (is_valid_node(doc, old_parent)) gravity_dom_mark_dirty(doc, old_parent, GRAVITY_DIRTY_ALL);
        gravity_dom_mark_dirty(doc, parent, GRAVITY_DIRTY_ALL);
    }
    return st;
}

GravityStatus gravity_dom_clone_node(GravityDocument* doc,
                                     GravityNodeId node,
                                     bool deep,
                                     GravityNodeId* out_clone) {
    if (!is_valid_node(doc, node) || out_clone == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_clone = GRAVITY_NODE_INVALID;
    const GravityNodeKind k = doc->nodes[node].kind;
    if (k == GRAVITY_NODE_DOCUMENT || k == GRAVITY_NODE_SHADOW_ROOT || k == GRAVITY_NODE_NONE) {
        return GRAVITY_ERR_INVALID_STATE;
    }
    return clone_node_subtree(doc, node, deep, out_clone);
}

bool gravity_dom_contains(const GravityDocument* doc, GravityNodeId root, GravityNodeId other) {
    if (!is_valid_node(doc, root) || !is_valid_node(doc, other)) {
        return false;
    }
    return is_ancestor(doc, root, other);
}

GravityStatus gravity_dom_normalize(GravityDocument* doc, GravityNodeId root) {
    if (doc == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityNodeId start = (root == GRAVITY_NODE_INVALID) ? doc->root_node : root;
    if (!is_valid_node(doc, start)) return GRAVITY_ERR_INVALID_ARG;

    std::vector<GravityNodeId> stack{start};
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        GravityNodeId child = doc->nodes[cur].first_child;
        while (child != GRAVITY_NODE_INVALID) {
            const GravityNodeId next = doc->nodes[child].next_sibling;
            if (doc->nodes[child].kind == GRAVITY_NODE_TEXT) {
                if (doc->nodes[child].text_len == 0U) {
                    remove_child_internal(doc, child, true);
                    child = next;
                    continue;
                }
                while (doc->nodes[child].next_sibling != GRAVITY_NODE_INVALID &&
                       doc->nodes[doc->nodes[child].next_sibling].kind == GRAVITY_NODE_TEXT) {
                    const GravityNodeId adj = doc->nodes[child].next_sibling;
                    const size_t adj_len = doc->nodes[adj].text_len;
                    const char* adj_data = doc->nodes[adj].text_data;
                    if (adj_len > 0U && adj_data != nullptr) {
                        const GravityStatus st = gravity_dom_character_data_append(
                            doc, child, adj_data, adj_len);
                        if (st != GRAVITY_OK) return st;
                    }
                    remove_child_internal(doc, adj, true);
                }
                child = doc->nodes[child].next_sibling;
            } else {
                stack.push_back(child);
                child = next;
            }
        }
    }
    return GRAVITY_OK;
}

GravityStatus gravity_dom_text_content(const GravityDocument* doc,
                                     GravityNodeId node,
                                     const GravityAllocator* allocator,
                                     GravityOwnedBuffer* out_utf8) {
    if (!is_valid_node(doc, node) || out_utf8 == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeKind k = doc->nodes[node].kind;
    if (k == GRAVITY_NODE_DOCUMENT || k == GRAVITY_NODE_DOCUMENT_TYPE) {
        return allocate_owned_string_buf(allocator, std::string_view{}, out_utf8);
    }
    if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT ||
        k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        const char* p = doc->nodes[node].text_data;
        const size_t l = doc->nodes[node].text_len;
        return allocate_owned_string_buf(allocator,
                                         p != nullptr ? std::string_view(p, l) : std::string_view{},
                                         out_utf8);
    }
    std::string acc;
    std::vector<GravityNodeId> stack;
    for (GravityNodeId c = doc->nodes[node].last_child; c != GRAVITY_NODE_INVALID;
         c = doc->nodes[c].prev_sibling) {
        stack.push_back(c);
    }
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        if (doc->nodes[cur].kind == GRAVITY_NODE_TEXT) {
            if (doc->nodes[cur].text_data != nullptr && doc->nodes[cur].text_len > 0U) {
                acc.append(doc->nodes[cur].text_data, doc->nodes[cur].text_len);
            }
        } else if (doc->nodes[cur].kind == GRAVITY_NODE_ELEMENT) {
            for (GravityNodeId c = doc->nodes[cur].last_child; c != GRAVITY_NODE_INVALID;
                 c = doc->nodes[c].prev_sibling) {
                stack.push_back(c);
            }
        }
    }
    return allocate_owned_string_buf(allocator, acc, out_utf8);
}

GravityStatus gravity_dom_set_text_content(GravityDocument* doc,
                                         GravityNodeId node,
                                         const char* text,
                                         size_t len) {
    if (!is_valid_node(doc, node) || (text == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeKind k = doc->nodes[node].kind;
    if (k == GRAVITY_NODE_DOCUMENT || k == GRAVITY_NODE_DOCUMENT_TYPE) {
        return GRAVITY_OK;
    }
    if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT ||
        k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        return gravity_dom_set_text(doc, node, text, len);
    }
    std::vector<GravityNodeId> removed;
    while (doc->nodes[node].first_child != GRAVITY_NODE_INVALID) {
        const GravityNodeId ch = doc->nodes[node].first_child;
        removed.push_back(ch);
        remove_child_internal(doc, ch, false);
    }
    GravityNodeId added = GRAVITY_NODE_INVALID;
    if (len > 0U) {
        added = gravity_dom_create_text(doc, text, len);
        if (added == GRAVITY_NODE_INVALID) return GRAVITY_ERR_OOM;
        link_single_child_before(doc, node, added, GRAVITY_NODE_INVALID);
        doc->mutation_version += 1U;
        if (k == GRAVITY_NODE_ELEMENT && doc->nodes[node].local_name == GRAVITY_ATOM_STYLE) {
            gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, node, GRAVITY_DIRTY_ALL);
        } else {
            gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
        }
    }
    if (gravity::dom_internal::has_active_observers(doc->runtime_ext) &&
        (!removed.empty() || added != GRAVITY_NODE_INVALID)) {
        gravity::dom_internal::ChildListMutationInfo info{};
        info.added_nodes = (added != GRAVITY_NODE_INVALID) ? &added : nullptr;
        info.added_count = (added != GRAVITY_NODE_INVALID) ? 1U : 0U;
        info.removed_nodes = removed.empty() ? nullptr : removed.data();
        info.removed_count = removed.size();
        gravity::dom_internal::notify_child_list_mutation(doc, doc->runtime_ext, node, info);
    }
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
        const std::string old_txt(t.text_data != nullptr ? t.text_data : "", t.text_len);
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
        doc->mutation_version += 1U;
        gravity_dom_mark_dirty(doc, last, GRAVITY_DIRTY_LAYOUT | GRAVITY_DIRTY_PAINT);
        if (doc->runtime_ext != nullptr) {
            gravity::dom_internal::notify_mutation(
                doc, doc->runtime_ext, last, GRAVITY_MUTATION_CHARACTER_DATA,
                nullptr, 0U, old_txt.data(), old_txt.size());
        }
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
    doc->nodes[fragment].template_host = template_elem;
    /* WHATWG HTML §13.2.6.4.7: declarative shadow root templates carry boolean
       shadowrootclonable and shadowrootdelegatesfocus flags onto the attached ShadowRoot. */
    if (doc->nodes[fragment].kind == GRAVITY_NODE_SHADOW_ROOT && doc->atoms != nullptr) {
        GravityStrSpan attr_dummy{};
        const GravityAtom clonable_a = gravity_atom_lookup(
            doc->atoms, kDeclarativeShadowClonableAttr.data(), kDeclarativeShadowClonableAttr.size());
        if (clonable_a != GRAVITY_ATOM_INVALID &&
            gravity_dom_element_get_attr(doc, template_elem, clonable_a, &attr_dummy)) {
            doc->nodes[fragment].shadow_clonable = true;
        }
        const GravityAtom focus_a = gravity_atom_lookup(
            doc->atoms, kDeclarativeShadowDelegatesFocusAttr.data(), kDeclarativeShadowDelegatesFocusAttr.size());
        if (focus_a != GRAVITY_ATOM_INVALID &&
            gravity_dom_element_get_attr(doc, template_elem, focus_a, &attr_dummy)) {
            doc->nodes[fragment].shadow_delegates_focus = true;
        }
    }
    return GRAVITY_OK;
}

GravityNodeId gravity_dom_template_content(const GravityDocument* doc, GravityNodeId template_elem) {
    if (!is_valid_node(doc, template_elem)) {
        return GRAVITY_NODE_INVALID;
    }
    return doc->nodes[template_elem].template_content;
}

GravityNodeId gravity_dom_attach_shadow(GravityDocument* doc,
                                        GravityNodeId host,
                                        GravityShadowMode mode) {
    if (!is_valid_node(doc, host) || doc->nodes[host].kind != GRAVITY_NODE_ELEMENT ||
        doc->nodes[host].shadow_root != GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId sr = alloc_node(doc, GRAVITY_NODE_SHADOW_ROOT);
    if (sr == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    doc->nodes[host].shadow_root = sr;
    doc->nodes[sr].shadow_host = host;
    doc->nodes[sr].shadow_mode = mode;
    doc->mutation_version += 1U;
    gravity_dom_mark_dirty(doc, host, GRAVITY_DIRTY_ALL);
    return sr;
}

GravityNodeId gravity_dom_shadow_root(const GravityDocument* doc, GravityNodeId host) {
    if (!is_valid_node(doc, host)) {
        return GRAVITY_NODE_INVALID;
    }
    return doc->nodes[host].shadow_root;
}

GravityNodeId gravity_dom_shadow_host(const GravityDocument* doc, GravityNodeId shadow_root) {
    if (!is_valid_node(doc, shadow_root) ||
        doc->nodes[shadow_root].kind != GRAVITY_NODE_SHADOW_ROOT) {
        return GRAVITY_NODE_INVALID;
    }
    return doc->nodes[shadow_root].shadow_host;
}

GravityShadowMode gravity_dom_shadow_mode(const GravityDocument* doc, GravityNodeId shadow_root) {
    if (!is_valid_node(doc, shadow_root) ||
        doc->nodes[shadow_root].kind != GRAVITY_NODE_SHADOW_ROOT) {
        return GRAVITY_SHADOW_MODE_OPEN;
    }
    return doc->nodes[shadow_root].shadow_mode;
}

GravityStatus gravity_dom_shadow_set_manual_slotting(GravityDocument* doc,
                                                   GravityNodeId shadow_root,
                                                   bool manual) {
    if (!is_valid_node(doc, shadow_root) ||
        doc->nodes[shadow_root].kind != GRAVITY_NODE_SHADOW_ROOT) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    doc->nodes[shadow_root].shadow_manual = manual;
    doc->mutation_version += 1U;
    gravity_dom_mark_dirty(doc, doc->nodes[shadow_root].shadow_host, GRAVITY_DIRTY_ALL);
    return GRAVITY_OK;
}

bool gravity_dom_shadow_is_manual_slotting(const GravityDocument* doc, GravityNodeId shadow_root) {
    return is_valid_node(doc, shadow_root) &&
           doc->nodes[shadow_root].kind == GRAVITY_NODE_SHADOW_ROOT &&
           doc->nodes[shadow_root].shadow_manual;
}

GravityStatus gravity_dom_shadow_set_clonable(GravityDocument* doc,
                                              GravityNodeId shadow_root,
                                              bool clonable) {
    if (!is_valid_node(doc, shadow_root) ||
        doc->nodes[shadow_root].kind != GRAVITY_NODE_SHADOW_ROOT) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    doc->nodes[shadow_root].shadow_clonable = clonable;
    return GRAVITY_OK;
}

bool gravity_dom_shadow_is_clonable(const GravityDocument* doc, GravityNodeId shadow_root) {
    return is_valid_node(doc, shadow_root) &&
           doc->nodes[shadow_root].kind == GRAVITY_NODE_SHADOW_ROOT &&
           doc->nodes[shadow_root].shadow_clonable;
}

GravityStatus gravity_dom_slot_assign_nodes(GravityDocument* doc,
                                            GravityNodeId slot_elem,
                                            const GravityNodeId* nodes,
                                            size_t count) {
    if (!is_valid_node(doc, slot_elem) || doc->nodes[slot_elem].kind != GRAVITY_NODE_ELEMENT ||
        doc->nodes[slot_elem].ns != GRAVITY_NS_HTML ||
        doc->nodes[slot_elem].local_name != GRAVITY_ATOM_SLOT ||
        (count > 0U && nodes == nullptr)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const size_t total = doc->node_count;
    for (size_t i = 1U; i < total; ++i) {
        if (doc->nodes[i].manual_slot == slot_elem) {
            doc->nodes[i].manual_slot = GRAVITY_NODE_INVALID;
        }
    }
    for (size_t i = 0U; i < count; ++i) {
        const GravityNodeId nid = nodes[i];
        if (!is_valid_node(doc, nid)) continue;
        const GravityNodeKind k = doc->nodes[nid].kind;
        if (k != GRAVITY_NODE_ELEMENT && k != GRAVITY_NODE_TEXT) continue;
        doc->nodes[nid].manual_slot = slot_elem;
    }
    doc->mutation_version += 1U;
    const GravityNodeId sr = gravity_dom_tree_root(doc, slot_elem);
    const GravityNodeId mark_root =
        is_valid_node(doc, sr) && doc->nodes[sr].kind == GRAVITY_NODE_SHADOW_ROOT
            ? doc->nodes[sr].shadow_host
            : slot_elem;
    gravity_dom_mark_dirty(doc, mark_root, GRAVITY_DIRTY_ALL);
    return GRAVITY_OK;
}

GravityNodeId gravity_dom_assigned_slot(const GravityDocument* doc, GravityNodeId child_node) {
    return find_slot_for_child_internal(doc, child_node, true);
}

GravityStatus gravity_dom_slot_assigned_nodes(const GravityDocument* doc,
                                            GravityNodeId slot_elem,
                                            bool flatten,
                                            const GravityAllocator* allocator,
                                            GravityNodeId** out_nodes,
                                            size_t* out_count) {
    if (!is_valid_node(doc, slot_elem) || doc->nodes[slot_elem].kind != GRAVITY_NODE_ELEMENT ||
        doc->nodes[slot_elem].ns != GRAVITY_NS_HTML ||
        doc->nodes[slot_elem].local_name != GRAVITY_ATOM_SLOT ||
        out_nodes == nullptr || out_count == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_nodes = nullptr;
    *out_count = 0U;

    GravityNodeId sr = doc->nodes[slot_elem].parent;
    while (sr != GRAVITY_NODE_INVALID && doc->nodes[sr].kind != GRAVITY_NODE_SHADOW_ROOT) {
        sr = doc->nodes[sr].parent;
    }
    if (sr == GRAVITY_NODE_INVALID) {
        return GRAVITY_OK;
    }

    auto collect_direct_slot_nodes = [&](GravityNodeId target_slot, GravityNodeId target_sr,
                                         std::vector<GravityNodeId>& dst) {
        const GravityNodeId host = doc->nodes[target_sr].shadow_host;
        if (!is_valid_node(doc, host)) return;
        for (GravityNodeId c = doc->nodes[host].first_child; c != GRAVITY_NODE_INVALID;
             c = doc->nodes[c].next_sibling) {
            if (find_slot_for_child_internal(doc, c, false) == target_slot) {
                dst.push_back(c);
            }
        }
    };

    std::vector<GravityNodeId> direct;
    collect_direct_slot_nodes(slot_elem, sr, direct);

    std::vector<GravityNodeId> result;
    if (!flatten) {
        result = std::move(direct);
    } else {
        std::vector<GravityNodeId> stack;
        for (size_t i = direct.size(); i > 0U; --i) {
            stack.push_back(direct[i - 1U]);
        }
        if (direct.empty()) {
            for (GravityNodeId fb = doc->nodes[slot_elem].last_child; fb != GRAVITY_NODE_INVALID;
                 fb = doc->nodes[fb].prev_sibling) {
                stack.push_back(fb);
            }
        }
        while (!stack.empty()) {
            const GravityNodeId cur = stack.back();
            stack.pop_back();
            if (doc->nodes[cur].kind == GRAVITY_NODE_ELEMENT &&
                doc->nodes[cur].ns == GRAVITY_NS_HTML &&
                doc->nodes[cur].local_name == GRAVITY_ATOM_SLOT) {
                GravityNodeId inner_sr = doc->nodes[cur].parent;
                while (inner_sr != GRAVITY_NODE_INVALID &&
                       doc->nodes[inner_sr].kind != GRAVITY_NODE_SHADOW_ROOT) {
                    inner_sr = doc->nodes[inner_sr].parent;
                }
                if (inner_sr != GRAVITY_NODE_INVALID) {
                    std::vector<GravityNodeId> nested;
                    collect_direct_slot_nodes(cur, inner_sr, nested);
                    if (!nested.empty()) {
                        for (size_t i = nested.size(); i > 0U; --i) {
                            stack.push_back(nested[i - 1U]);
                        }
                    } else {
                        for (GravityNodeId fb = doc->nodes[cur].last_child; fb != GRAVITY_NODE_INVALID;
                             fb = doc->nodes[fb].prev_sibling) {
                            stack.push_back(fb);
                        }
                    }
                    continue;
                }
            }
            result.push_back(cur);
        }
    }

    if (result.empty()) return GRAVITY_OK;
    const GravityAllocator* alloc = allocator != nullptr ? allocator : gravity_default_allocator();
    auto* arr = static_cast<GravityNodeId*>(
        gravity_alloc_aligned(alloc, result.size() * sizeof(GravityNodeId), alignof(GravityNodeId)));
    if (arr == nullptr) return GRAVITY_ERR_OOM;
    std::memcpy(arr, result.data(), result.size() * sizeof(GravityNodeId));
    *out_nodes = arr;
    *out_count = result.size();
    return GRAVITY_OK;
}

void gravity_dom_assigned_nodes_free(const GravityAllocator* allocator, GravityNodeId* nodes) {
    if (nodes == nullptr) return;
    const GravityAllocator* alloc = allocator != nullptr ? allocator : gravity_default_allocator();
    gravity_free_aligned(alloc, nodes, 0U, alignof(GravityNodeId));
}

GravityNodeId gravity_dom_tree_root(const GravityDocument* doc, GravityNodeId node) {
    if (!is_valid_node(doc, node)) return GRAVITY_NODE_INVALID;
    GravityNodeId cur = node;
    while (cur != GRAVITY_NODE_INVALID) {
        const DomNodeRecord& r = doc->nodes[cur];
        if (r.kind == GRAVITY_NODE_DOCUMENT || r.kind == GRAVITY_NODE_SHADOW_ROOT ||
            r.parent == GRAVITY_NODE_INVALID) {
            return cur;
        }
        cur = r.parent;
    }
    return GRAVITY_NODE_INVALID;
}

GravityNodeId gravity_dom_flat_parent(const GravityDocument* doc, GravityNodeId node) {
    if (!is_valid_node(doc, node)) return GRAVITY_NODE_INVALID;
    const DomNodeRecord& rec = doc->nodes[node];
    if (rec.kind == GRAVITY_NODE_SHADOW_ROOT) {
        return rec.shadow_host;
    }
    const GravityNodeId p = rec.parent;
    if (!is_valid_node(doc, p)) return GRAVITY_NODE_INVALID;
    const DomNodeRecord& prec = doc->nodes[p];
    if (prec.kind == GRAVITY_NODE_SHADOW_ROOT) {
        return prec.shadow_host;
    }
    if (prec.kind == GRAVITY_NODE_ELEMENT && prec.shadow_root != GRAVITY_NODE_INVALID) {
        return find_slot_for_child_internal(doc, node, false);
    }
    if (prec.kind == GRAVITY_NODE_ELEMENT && prec.ns == GRAVITY_NS_HTML &&
        prec.local_name == GRAVITY_ATOM_SLOT) {
        /* Fallback children belong to <slot> only if no light nodes are assigned to it. */
        GravityNodeId sr = prec.parent;
        while (is_valid_node(doc, sr) && doc->nodes[sr].kind != GRAVITY_NODE_SHADOW_ROOT) {
            sr = doc->nodes[sr].parent;
        }
        if (is_valid_node(doc, sr)) {
            const GravityNodeId host = doc->nodes[sr].shadow_host;
            if (is_valid_node(doc, host)) {
                for (GravityNodeId c = doc->nodes[host].first_child; c != GRAVITY_NODE_INVALID;
                     c = doc->nodes[c].next_sibling) {
                    if (find_slot_for_child_internal(doc, c, false) == p) {
                        return GRAVITY_NODE_INVALID;
                    }
                }
            }
        }
        return p;
    }
    return p;
}

GravityStatus gravity_dom_flat_children(const GravityDocument* doc,
                                        GravityNodeId node,
                                        const GravityAllocator* allocator,
                                        GravityNodeId** out_nodes,
                                        size_t* out_count) {
    if (!is_valid_node(doc, node) || out_nodes == nullptr || out_count == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_nodes = nullptr;
    *out_count = 0U;
    const DomNodeRecord& rec = doc->nodes[node];
    if (rec.kind == GRAVITY_NODE_ELEMENT && rec.shadow_root != GRAVITY_NODE_INVALID) {
        std::vector<GravityNodeId> kids;
        for (GravityNodeId c = doc->nodes[rec.shadow_root].first_child; c != GRAVITY_NODE_INVALID;
             c = doc->nodes[c].next_sibling) {
            kids.push_back(c);
        }
        if (kids.empty()) return GRAVITY_OK;
        const GravityAllocator* alloc = allocator != nullptr ? allocator : gravity_default_allocator();
        auto* arr = static_cast<GravityNodeId*>(
            gravity_alloc_aligned(alloc, kids.size() * sizeof(GravityNodeId), alignof(GravityNodeId)));
        if (arr == nullptr) return GRAVITY_ERR_OOM;
        std::memcpy(arr, kids.data(), kids.size() * sizeof(GravityNodeId));
        *out_nodes = arr;
        *out_count = kids.size();
        return GRAVITY_OK;
    }
    if (rec.kind == GRAVITY_NODE_ELEMENT && rec.ns == GRAVITY_NS_HTML &&
        rec.local_name == GRAVITY_ATOM_SLOT) {
        GravityNodeId sr = rec.parent;
        while (is_valid_node(doc, sr) && doc->nodes[sr].kind != GRAVITY_NODE_SHADOW_ROOT) {
            sr = doc->nodes[sr].parent;
        }
        if (is_valid_node(doc, sr)) {
            return gravity_dom_slot_assigned_nodes(doc, node, true, allocator, out_nodes, out_count);
        }
    }
    std::vector<GravityNodeId> kids;
    for (GravityNodeId c = rec.first_child; c != GRAVITY_NODE_INVALID; c = doc->nodes[c].next_sibling) {
        kids.push_back(c);
    }
    if (kids.empty()) return GRAVITY_OK;
    const GravityAllocator* alloc = allocator != nullptr ? allocator : gravity_default_allocator();
    auto* arr = static_cast<GravityNodeId*>(
        gravity_alloc_aligned(alloc, kids.size() * sizeof(GravityNodeId), alignof(GravityNodeId)));
    if (arr == nullptr) return GRAVITY_ERR_OOM;
    std::memcpy(arr, kids.data(), kids.size() * sizeof(GravityNodeId));
    *out_nodes = arr;
    *out_count = kids.size();
    return GRAVITY_OK;
}

void gravity_dom_flat_children_free(const GravityAllocator* allocator, GravityNodeId* nodes) {
    gravity_dom_assigned_nodes_free(allocator, nodes);
}

GravityStatus gravity_dom_set_form_owner(GravityDocument* doc,
                                         GravityNodeId elem,
                                         GravityNodeId form_elem) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (form_elem != GRAVITY_NODE_INVALID &&
        (!is_valid_node(doc, form_elem) || doc->nodes[form_elem].kind != GRAVITY_NODE_ELEMENT)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    doc->nodes[elem].form_owner = form_elem;
    return GRAVITY_OK;
}

GravityNodeId gravity_dom_form_owner(const GravityDocument* doc, GravityNodeId elem) {
    if (!is_valid_node(doc, elem)) {
        return GRAVITY_NODE_INVALID;
    }
    return doc->nodes[elem].form_owner;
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
            const bool val_unchanged =
                (old_val.length == value_len &&
                 (value_len == 0U || std::memcmp(old_val.data, copy, value_len) == 0));
            const bool attr_is_safe_leaf_prop =
                (ns == GRAVITY_NS_NONE) &&
                (name == GRAVITY_ATOM_ATTR_STYLE || name == GRAVITY_ATOM_ATTR_CLASS ||
                 name == GRAVITY_ATOM_ATTR_ID);
            if (!val_unchanged) {
                if (!gravity::dom_internal::is_node_connected_to_doc_root(doc, elem)) {
                    gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, elem, GRAVITY_DIRTY_ALL);
                } else if (attr_is_safe_leaf_prop &&
                           gravity::dom_internal::is_safe_incremental_style_leaf(doc, elem, false)) {
                    gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, elem, GRAVITY_DIRTY_ALL);
                    gravity::dom_internal::record_style_dirty_leaf(doc, elem);
                } else {
                    gravity_dom_mark_dirty(doc, elem, GRAVITY_DIRTY_ALL);
                }
            }
            if (doc->runtime_ext != nullptr) {
                const GravityStrSpan an = gravity_atom_name(doc->atoms, name);
                gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, elem,
                                                       GRAVITY_MUTATION_ATTRIBUTES, an.data, an.length,
                                                       old_val.data, old_val.length, ns);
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
    const bool attr_is_safe_leaf_prop =
        (ns == GRAVITY_NS_NONE) &&
        (name == GRAVITY_ATOM_ATTR_STYLE || name == GRAVITY_ATOM_ATTR_CLASS ||
         name == GRAVITY_ATOM_ATTR_ID);
    if (!gravity::dom_internal::is_node_connected_to_doc_root(doc, elem)) {
        gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, elem, GRAVITY_DIRTY_ALL);
    } else if (attr_is_safe_leaf_prop &&
               gravity::dom_internal::is_safe_incremental_style_leaf(doc, elem, false)) {
        gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, elem, GRAVITY_DIRTY_ALL);
        gravity::dom_internal::record_style_dirty_leaf(doc, elem);
    } else {
        gravity_dom_mark_dirty(doc, elem, GRAVITY_DIRTY_ALL);
    }
    if (doc->runtime_ext != nullptr) {
        const GravityStrSpan an = gravity_atom_name(doc->atoms, name);
        gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, elem,
                                               GRAVITY_MUTATION_ATTRIBUTES, an.data, an.length,
                                               nullptr, 0U, ns);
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
        if (doc->attrs[idx].attr.name == name && doc->attrs[idx].attr.ns == GRAVITY_NS_NONE) {
            *out_value = doc->attrs[idx].attr.value;
            return true;
        }
        idx = doc->attrs[idx].next_idx;
    }
    return false;
}

bool gravity_dom_element_get_attr_ns(const GravityDocument* doc,
                                     GravityNodeId elem,
                                     GravityNamespace ns,
                                     GravityAtom name,
                                     GravityStrSpan* out_value) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT ||
        name == GRAVITY_ATOM_INVALID || out_value == nullptr) {
        return false;
    }
    uint32_t idx = doc->nodes[elem].first_attr_idx;
    while (idx != kInvalidAttrIdx) {
        if (doc->attrs[idx].attr.name == name && doc->attrs[idx].attr.ns == ns) {
            *out_value = doc->attrs[idx].attr.value;
            return true;
        }
        idx = doc->attrs[idx].next_idx;
    }
    return false;
}

bool gravity_dom_element_has_attr(const GravityDocument* doc, GravityNodeId elem, GravityAtom name) {
    GravityStrSpan dummy{};
    return gravity_dom_element_get_attr(doc, elem, name, &dummy);
}

GravityStatus gravity_dom_character_data_substring(const GravityDocument* doc,
                                                 GravityNodeId node,
                                                 size_t offset,
                                                 size_t count,
                                                 const GravityAllocator* allocator,
                                                 GravityOwnedBuffer* out_utf8) {
    if (!is_valid_node(doc, node) || out_utf8 == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const DomNodeRecord& rec = doc->nodes[node];
    if (rec.kind != GRAVITY_NODE_TEXT && rec.kind != GRAVITY_NODE_COMMENT &&
        rec.kind != GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (offset > rec.text_len) return GRAVITY_ERR_INVALID_ARG;
    const size_t avail = rec.text_len - offset;
    const size_t take = count < avail ? count : avail;
    return allocate_owned_string_buf(
        allocator, take > 0U && rec.text_data != nullptr ? std::string_view(rec.text_data + offset, take)
                                                         : std::string_view{},
        out_utf8);
}

GravityStatus gravity_dom_character_data_replace(GravityDocument* doc,
                                               GravityNodeId node,
                                               size_t offset,
                                               size_t count,
                                               const char* data,
                                               size_t len) {
    if (!is_valid_node(doc, node) || (data == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    DomNodeRecord& rec = doc->nodes[node];
    if (rec.kind != GRAVITY_NODE_TEXT && rec.kind != GRAVITY_NODE_COMMENT &&
        rec.kind != GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (offset > rec.text_len) return GRAVITY_ERR_INVALID_ARG;
    const size_t avail = rec.text_len - offset;
    const size_t del_count = count < avail ? count : avail;
    const std::string old_copy(rec.text_data != nullptr ? rec.text_data : "", rec.text_len);

    std::string rebuilt;
    rebuilt.reserve(old_copy.size() - del_count + len);
    rebuilt.append(old_copy.data(), offset);
    if (len > 0U) rebuilt.append(data, len);
    rebuilt.append(old_copy.data() + offset + del_count, old_copy.size() - offset - del_count);

    const GravityStatus st = replace_node_text_buffer(doc, rec, rebuilt.data(), rebuilt.size());
    if (st != GRAVITY_OK) return st;

    doc->mutation_version += 1U;
    gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_LAYOUT | GRAVITY_DIRTY_PAINT);
    if (gravity::dom_internal::has_active_ranges(doc->runtime_ext)) {
        gravity::dom_internal::notify_ranges_on_char_data(
            doc, doc->runtime_ext, node, offset, del_count, len);
    }
    if (gravity::dom_internal::has_active_observers(doc->runtime_ext)) {
        gravity::dom_internal::notify_mutation(
            doc, doc->runtime_ext, node, GRAVITY_MUTATION_CHARACTER_DATA, nullptr, 0U,
            old_copy.data(), old_copy.size());
    }
    return GRAVITY_OK;
}

GravityStatus gravity_dom_character_data_append(GravityDocument* doc,
                                              GravityNodeId node,
                                              const char* data,
                                              size_t len) {
    if (!is_valid_node(doc, node)) return GRAVITY_ERR_INVALID_ARG;
    return gravity_dom_character_data_replace(doc, node, doc->nodes[node].text_len, 0U, data, len);
}

GravityStatus gravity_dom_character_data_insert(GravityDocument* doc,
                                              GravityNodeId node,
                                              size_t offset,
                                              const char* data,
                                              size_t len) {
    return gravity_dom_character_data_replace(doc, node, offset, 0U, data, len);
}

GravityStatus gravity_dom_character_data_delete(GravityDocument* doc,
                                              GravityNodeId node,
                                              size_t offset,
                                              size_t count) {
    return gravity_dom_character_data_replace(doc, node, offset, count, nullptr, 0U);
}

GravityStatus gravity_dom_set_text(GravityDocument* doc,
                                   GravityNodeId text_or_elem,
                                   const char* text,
                                   size_t len) {
    if (!is_valid_node(doc, text_or_elem) || (text == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    DomNodeRecord& rec = doc->nodes[text_or_elem];
    if (rec.kind == GRAVITY_NODE_TEXT || rec.kind == GRAVITY_NODE_COMMENT ||
        rec.kind == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        return gravity_dom_character_data_replace(doc, text_or_elem, 0U, rec.text_len, text, len);
    }
    if (rec.kind == GRAVITY_NODE_ELEMENT) {
        while (rec.first_child != GRAVITY_NODE_INVALID) {
            remove_child_internal(doc, rec.first_child, true);
        }
        if (len > 0U) {
            return gravity_dom_append_text_to_node(doc, text_or_elem, text, len);
        }
        return GRAVITY_OK;
    }
    return GRAVITY_ERR_INVALID_ARG;
}

static GravityStatus element_remove_attr_impl(GravityDocument* doc,
                                              GravityNodeId elem,
                                              GravityNamespace ns,
                                              GravityAtom name) {
    if (!is_valid_node(doc, elem) || doc->nodes[elem].kind != GRAVITY_NODE_ELEMENT ||
        name == GRAVITY_ATOM_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    DomNodeRecord& rec = doc->nodes[elem];
    uint32_t prev = kInvalidAttrIdx;
    uint32_t idx = rec.first_attr_idx;
    while (idx != kInvalidAttrIdx) {
        if (doc->attrs[idx].attr.name == name && doc->attrs[idx].attr.ns == ns) {
            const GravityStrSpan old_val = doc->attrs[idx].attr.value;
            const uint32_t next = doc->attrs[idx].next_idx;
            if (prev != kInvalidAttrIdx) doc->attrs[prev].next_idx = next;
            else rec.first_attr_idx = next;
            if (idx == rec.last_attr_idx) rec.last_attr_idx = prev;
            if (rec.attr_count > 0U) rec.attr_count -= 1U;
            const bool attr_is_safe_leaf_prop =
                (ns == GRAVITY_NS_NONE) &&
                (name == GRAVITY_ATOM_ATTR_STYLE || name == GRAVITY_ATOM_ATTR_CLASS ||
                 name == GRAVITY_ATOM_ATTR_ID);
            if (!gravity::dom_internal::is_node_connected_to_doc_root(doc, elem)) {
                gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, elem, GRAVITY_DIRTY_ALL);
            } else if (attr_is_safe_leaf_prop &&
                       gravity::dom_internal::is_safe_incremental_style_leaf(doc, elem, false)) {
                gravity::dom_internal::mark_dirty_preserve_style_tracking(doc, elem, GRAVITY_DIRTY_ALL);
                gravity::dom_internal::record_style_dirty_leaf(doc, elem);
            } else {
                gravity_dom_mark_dirty(doc, elem, GRAVITY_DIRTY_ALL);
            }
            if (doc->runtime_ext != nullptr) {
                const GravityStrSpan an = gravity_atom_name(doc->atoms, name);
                gravity::dom_internal::notify_mutation(doc, doc->runtime_ext, elem,
                                                       GRAVITY_MUTATION_ATTRIBUTES, an.data, an.length,
                                                       old_val.data, old_val.length, ns);
            }
            return GRAVITY_OK;
        }
        prev = idx;
        idx = doc->attrs[idx].next_idx;
    }
    return GRAVITY_ERR_NOT_FOUND;
}

GravityStatus gravity_dom_element_remove_attr(GravityDocument* doc,
                                              GravityNodeId elem,
                                              GravityAtom name) {
    return element_remove_attr_impl(doc, elem, GRAVITY_NS_NONE, name);
}

GravityStatus gravity_dom_element_remove_attr_ns(GravityDocument* doc,
                                                 GravityNodeId elem,
                                                 GravityNamespace ns,
                                                 GravityAtom name) {
    return element_remove_attr_impl(doc, elem, ns, name);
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

void gravity_dom_set_post_insert_deferred(GravityDocument* doc, GravityNodeId node, bool deferred) {
    if (is_valid_node(doc, node)) {
        doc->nodes[node].post_insert_deferred = deferred;
    }
}

bool gravity_dom_is_post_insert_deferred(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) && doc->nodes[node].post_insert_deferred;
}

void gravity_dom_mark_script_started(GravityDocument* doc, GravityNodeId node) {
    if (is_valid_node(doc, node)) doc->nodes[node].script_already_started = true;
}

bool gravity_dom_is_script_started(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) && doc->nodes[node].script_already_started;
}

void gravity_dom_set_popover_open(GravityDocument* doc, GravityNodeId node, bool open) {
    if (is_valid_node(doc, node)) {
        doc->nodes[node].is_popover_open = open;
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
}

bool gravity_dom_is_popover_open(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) && doc->nodes[node].is_popover_open;
}

void gravity_dom_set_checked_override(GravityDocument* doc,
                                      GravityNodeId node,
                                      bool dirty,
                                      bool checked) {
    if (!is_valid_node(doc, node)) return;
    doc->nodes[node].has_dirty_checked = dirty;
    doc->nodes[node].dirty_checked_value = checked;
    gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
}

bool gravity_dom_effective_checked(const GravityDocument* doc, GravityNodeId node) {
    if (!is_valid_node(doc, node) || doc->nodes[node].kind != GRAVITY_NODE_ELEMENT) return false;
    static constexpr std::string_view kAttrSelected = "selected";
    static constexpr std::string_view kAttrChecked = "checked";
    static constexpr std::string_view kAttrType = "type";
    static constexpr std::string_view kTypeCheckbox = "checkbox";
    static constexpr std::string_view kTypeRadio = "radio";

    const GravityAtom local = doc->nodes[node].local_name;
    const size_t cnt = gravity_dom_element_attr_count(doc, node);
    if (local == GRAVITY_ATOM_OPTION) {
        if (doc->nodes[node].has_dirty_checked) return doc->nodes[node].dirty_checked_value;
        for (size_t i = 0U; i < cnt; ++i) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, node, i, &av) &&
                av.ns == GRAVITY_NS_NONE &&
                gravity_str_eq_ascii_ci(av.name_str, {kAttrSelected.data(), kAttrSelected.size()})) {
                return true;
            }
        }
        return false;
    }
    if (local == GRAVITY_ATOM_INPUT) {
        bool is_checkable = false;
        bool has_checked_attr = false;
        for (size_t i = 0U; i < cnt; ++i) {
            GravityAttrView av{};
            if (!gravity_dom_element_attr_at(doc, node, i, &av) || av.ns != GRAVITY_NS_NONE) continue;
            if (gravity_str_eq_ascii_ci(av.name_str, {kAttrType.data(), kAttrType.size()})) {
                is_checkable =
                    gravity_str_eq_ascii_ci(av.value, {kTypeCheckbox.data(), kTypeCheckbox.size()}) ||
                    gravity_str_eq_ascii_ci(av.value, {kTypeRadio.data(), kTypeRadio.size()});
            } else if (gravity_str_eq_ascii_ci(av.name_str, {kAttrChecked.data(), kAttrChecked.size()})) {
                has_checked_attr = true;
            }
        }
        if (!is_checkable) return false;
        if (doc->nodes[node].has_dirty_checked) return doc->nodes[node].dirty_checked_value;
        return has_checked_attr;
    }
    return false;
}

void gravity_dom_set_indeterminate(GravityDocument* doc, GravityNodeId node, bool indeterminate) {
    if (!is_valid_node(doc, node)) return;
    if (doc->nodes[node].is_indeterminate != indeterminate) {
        doc->nodes[node].is_indeterminate = indeterminate;
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
}

bool gravity_dom_is_indeterminate(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) && doc->nodes[node].is_indeterminate;
}

void gravity_dom_shadow_set_delegates_focus(GravityDocument* doc,
                                            GravityNodeId shadow_root,
                                            bool delegates_focus) {
    if (!is_valid_node(doc, shadow_root) ||
        doc->nodes[shadow_root].kind != GRAVITY_NODE_SHADOW_ROOT) {
        return;
    }
    doc->nodes[shadow_root].shadow_delegates_focus = delegates_focus;
}

bool gravity_dom_shadow_delegates_focus(const GravityDocument* doc, GravityNodeId shadow_root) {
    return is_valid_node(doc, shadow_root) &&
           doc->nodes[shadow_root].kind == GRAVITY_NODE_SHADOW_ROOT &&
           doc->nodes[shadow_root].shadow_delegates_focus;
}

void gravity_dom_element_update_custom_state(GravityDocument* doc,
                                             GravityNodeId node,
                                             const char* state_utf8,
                                             size_t state_len,
                                             uint8_t op) {
    if (!is_valid_node(doc, node) || doc->nodes[node].kind != GRAVITY_NODE_ELEMENT) return;
    if (op == 2U) {
        if (doc->custom_states != nullptr && doc->custom_states->erase(node) > 0U) {
            gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
        }
        return;
    }
    if (state_utf8 == nullptr || state_len == 0U) return;
    const std::string key(state_utf8, state_len);
    if (op == 1U) {
        if (doc->custom_states == nullptr) {
            doc->custom_states = new std::unordered_map<GravityNodeId, std::vector<std::string>>();
        }
        auto& vec = (*doc->custom_states)[node];
        if (std::find(vec.begin(), vec.end(), key) == vec.end()) {
            vec.push_back(key);
            gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
        }
    } else if (doc->custom_states != nullptr) {
        auto it = doc->custom_states->find(node);
        if (it != doc->custom_states->end()) {
            auto vit = std::find(it->second.begin(), it->second.end(), key);
            if (vit != it->second.end()) {
                it->second.erase(vit);
                if (it->second.empty()) doc->custom_states->erase(it);
                gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
            }
        }
    }
}

bool gravity_dom_element_has_custom_state(const GravityDocument* doc,
                                          GravityNodeId node,
                                          const char* state_utf8,
                                          size_t state_len) {
    if (!is_valid_node(doc, node) || doc->custom_states == nullptr ||
        state_utf8 == nullptr || state_len == 0U) {
        return false;
    }
    const auto it = doc->custom_states->find(node);
    if (it == doc->custom_states->end()) return false;
    const std::string_view sv(state_utf8, state_len);
    for (const std::string& st : it->second) {
        if (st == sv) return true;
    }
    return false;
}

void gravity_dom_set_focused_node(GravityDocument* doc, GravityNodeId node) {
    if (doc == nullptr) return;
    doc->focused_node = (node != GRAVITY_NODE_INVALID && is_valid_node(doc, node))
                            ? node
                            : GRAVITY_NODE_INVALID;
    gravity_dom_mark_dirty(doc, doc->root_node, GRAVITY_DIRTY_STYLE);
}

GravityNodeId gravity_dom_focused_node(const GravityDocument* doc) {
    if (doc == nullptr || doc->focused_node == GRAVITY_NODE_INVALID ||
        !is_valid_node(doc, doc->focused_node)) {
        return GRAVITY_NODE_INVALID;
    }
    return doc->focused_node;
}

void gravity_dom_set_focus_visible(GravityDocument* doc, bool focus_visible) {
    if (doc == nullptr) return;
    if (doc->focus_visible != focus_visible) {
        doc->focus_visible = focus_visible;
        gravity_dom_mark_dirty(doc, doc->root_node, GRAVITY_DIRTY_STYLE);
    }
}

bool gravity_dom_is_focus_visible(const GravityDocument* doc) {
    return doc != nullptr && doc->focus_visible;
}

uint64_t gravity_dom_style_epoch(const GravityDocument* doc) {
    return doc != nullptr ? doc->mutation_version : 0ULL;
}

void gravity_dom_set_target_fragment(GravityDocument* doc, const char* frag_utf8, size_t frag_len) {
    if (doc == nullptr) return;
    if (frag_utf8 == nullptr || frag_len == 0U) {
        if (doc->target_fragment != nullptr || doc->target_fragment_len != 0U) {
            doc->target_fragment = nullptr;
            doc->target_fragment_len = 0U;
            gravity_dom_mark_dirty(doc, doc->root_node, GRAVITY_DIRTY_STYLE);
        }
        return;
    }
    char* cp = gravity_arena_strdup_n(doc->arena, frag_utf8, frag_len);
    if (cp != nullptr) {
        doc->target_fragment = cp;
        doc->target_fragment_len = frag_len;
        gravity_dom_mark_dirty(doc, doc->root_node, GRAVITY_DIRTY_STYLE);
    }
}

GravityStrSpan gravity_dom_target_fragment(const GravityDocument* doc) {
    if (doc == nullptr || doc->target_fragment == nullptr || doc->target_fragment_len == 0U) {
        return GravityStrSpan{nullptr, 0U};
    }
    return GravityStrSpan{doc->target_fragment, doc->target_fragment_len};
}

uint32_t gravity_dom_node_dirty_flags(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) ? doc->nodes[node].dirty_flags : GRAVITY_DIRTY_NONE;
}

void gravity_dom_mark_dirty(GravityDocument* doc, GravityNodeId node, uint32_t dirty_flags) {
    if (doc == nullptr) return;
    doc->mutation_version += 1U;
    doc->style_dirty_all = true;
    doc->style_dirty_leaf_count = 0U;
    if (node == doc->root_node && (dirty_flags & GRAVITY_DIRTY_STYLE) != 0U) {
        doc->force_full_style_recalc = true;
    }
    GravityNodeId cur = node;
    const size_t max_hops = doc->node_count + 1U;
    size_t hops = 0U;
    while (is_valid_node(doc, cur) && hops < max_hops) {
        ++hops;
        doc->nodes[cur].dirty_flags |= dirty_flags;
        if (doc->nodes[cur].kind == GRAVITY_NODE_SHADOW_ROOT &&
            is_valid_node(doc, doc->nodes[cur].shadow_host)) {
            cur = doc->nodes[cur].shadow_host;
        } else {
            cur = doc->nodes[cur].parent;
        }
    }
}

bool gravity_dom_style_dirty_all(const GravityDocument* doc) {
    return gravity::dom_internal::document_style_dirty_all(doc);
}

const GravityNodeId* gravity_dom_style_dirty_leaves(const GravityDocument* doc, size_t* out_count) {
    return gravity::dom_internal::document_style_dirty_leaves(doc, out_count);
}

void gravity_dom_clear_style_dirty(GravityDocument* doc) {
    gravity::dom_internal::document_clear_style_dirty(doc);
}

void gravity_dom_clear_dirty_subtree(GravityDocument* doc, GravityNodeId root) {
    if (doc == nullptr) return;
    const GravityNodeId start = (root == GRAVITY_NODE_INVALID) ? doc->root_node : root;
    if (!is_valid_node(doc, start)) return;
    if (start == doc->root_node) {
        doc->force_full_style_recalc = false;
    }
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

void gravity_dom_set_top_layer(GravityDocument* doc, GravityNodeId node, bool in_top_layer) {
    if (!is_valid_node(doc, node)) return;
    doc->nodes[node].is_top_layer = in_top_layer;
    gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
}

bool gravity_dom_is_top_layer(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) && doc->nodes[node].is_top_layer;
}

void gravity_dom_set_custom_defined(GravityDocument* doc, GravityNodeId node, bool defined) {
    if (!is_valid_node(doc, node)) return;
    if (doc->nodes[node].is_custom_defined != defined) {
        doc->nodes[node].is_custom_defined = defined;
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
}

bool gravity_dom_is_custom_defined(const GravityDocument* doc, GravityNodeId node) {
    return is_valid_node(doc, node) && doc->nodes[node].is_custom_defined;
}

void gravity_dom_set_media_state_flags(GravityDocument* doc,
                                       GravityNodeId node,
                                       uint8_t flags,
                                       uint8_t mask) {
    if (!is_valid_node(doc, node)) return;
    const uint8_t prev = doc->nodes[node].media_state_flags;
    const uint8_t next = static_cast<uint8_t>((prev & ~mask) | (flags & mask));
    if (prev != next) {
        doc->nodes[node].media_state_flags = next;
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
}

uint8_t gravity_dom_media_state_flags(const GravityDocument* doc, GravityNodeId node) {
    if (!is_valid_node(doc, node)) return 0U;
    uint8_t flags = doc->nodes[node].media_state_flags;
    if ((flags & static_cast<uint8_t>(GRAVITY_MEDIA_PLAYING | GRAVITY_MEDIA_PAUSED)) == 0U) {
        flags |= static_cast<uint8_t>(GRAVITY_MEDIA_PAUSED);
    }
    return flags;
}

} /* extern "C" */
