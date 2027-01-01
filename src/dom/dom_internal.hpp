#ifndef GRAVITY_DOM_INTERNAL_HPP
#define GRAVITY_DOM_INTERNAL_HPP

#include "gravity/dom/dom.h"

namespace gravity::dom_internal {

struct DomRuntimeState;

struct ChildListMutationInfo {
    const GravityNodeId* added_nodes = nullptr;
    size_t added_count = 0U;
    const GravityNodeId* removed_nodes = nullptr;
    size_t removed_count = 0U;
    GravityNodeId prev_sibling = GRAVITY_NODE_INVALID;
    GravityNodeId next_sibling = GRAVITY_NODE_INVALID;
};

DomRuntimeState* create_runtime_state(const GravityAllocator* alloc);
DomRuntimeState* get_or_init_runtime(GravityDocument* doc);
void destroy_runtime_state(DomRuntimeState* state, const GravityAllocator* alloc);

bool has_active_observers(const DomRuntimeState* state) noexcept;
bool has_active_ranges(const DomRuntimeState* state) noexcept;
void unregister_abort_signal_listeners(GravityDocument* doc, const GravityAbortSignal* signal);

void notify_mutation(GravityDocument* doc,
                     DomRuntimeState* state,
                     GravityNodeId target,
                     GravityMutationKind kind,
                     const char* attr_name,
                     size_t attr_len,
                     const char* old_val,
                     size_t old_len,
                     GravityNamespace attr_ns = GRAVITY_NS_NONE);

void notify_child_list_mutation(GravityDocument* doc,
                                DomRuntimeState* state,
                                GravityNodeId target,
                                const ChildListMutationInfo& info);

void notify_ranges_on_insert(GravityDocument* doc,
                             DomRuntimeState* state,
                             GravityNodeId parent,
                             size_t insert_index,
                             size_t count);

void notify_ranges_on_remove(GravityDocument* doc,
                             DomRuntimeState* state,
                             GravityNodeId parent,
                             size_t remove_index,
                             GravityNodeId removed_node);

void notify_ranges_on_char_data(GravityDocument* doc,
                                DomRuntimeState* state,
                                GravityNodeId node,
                                size_t offset,
                                size_t del_count,
                                size_t ins_count);

uint64_t document_mutation_version(const GravityDocument* doc) noexcept;
void increment_document_mutation_version(GravityDocument* doc) noexcept;
bool document_style_dirty_all(const GravityDocument* doc) noexcept;
bool document_force_full_style_recalc(const GravityDocument* doc) noexcept;
const GravityNodeId* document_style_dirty_leaves(const GravityDocument* doc, size_t* out_count) noexcept;
void document_clear_style_dirty(GravityDocument* doc) noexcept;

} /* namespace gravity::dom_internal */

#endif /* GRAVITY_DOM_INTERNAL_HPP */
