#ifndef GRAVITY_DOM_DOM_H
#define GRAVITY_DOM_DOM_H

#include "gravity/core/allocator.h"
#include "gravity/core/arena.h"
#include "gravity/core/atom.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t GravityNodeId;

enum {
    GRAVITY_NODE_INVALID = 0
};

typedef enum GravityNodeKind {
    GRAVITY_NODE_NONE = 0,
    GRAVITY_NODE_DOCUMENT,
    GRAVITY_NODE_DOCUMENT_TYPE,
    GRAVITY_NODE_ELEMENT,
    GRAVITY_NODE_TEXT,
    GRAVITY_NODE_COMMENT,
    GRAVITY_NODE_DOCUMENT_FRAGMENT,
    GRAVITY_NODE_PROCESSING_INSTRUCTION,
    GRAVITY_NODE_SHADOW_ROOT
} GravityNodeKind;

typedef enum GravityNamespace {
    GRAVITY_NS_NONE = 0,
    GRAVITY_NS_HTML,
    GRAVITY_NS_SVG,
    GRAVITY_NS_MATHML,
    GRAVITY_NS_XLINK,
    GRAVITY_NS_XML,
    GRAVITY_NS_XMLNS
} GravityNamespace;

typedef enum GravityShadowMode {
    GRAVITY_SHADOW_MODE_OPEN = 0,
    GRAVITY_SHADOW_MODE_CLOSED = 1
} GravityShadowMode;

typedef enum GravityQuirksMode {
    GRAVITY_QUIRKS_NO = 0,
    GRAVITY_QUIRKS_YES = 1,
    GRAVITY_QUIRKS_LIMITED = 2
} GravityQuirksMode;

typedef enum GravityDirtyFlags {
    GRAVITY_DIRTY_NONE = 0,
    GRAVITY_DIRTY_STYLE = 1 << 0,
    GRAVITY_DIRTY_LAYOUT = 1 << 1,
    GRAVITY_DIRTY_PAINT = 1 << 2,
    GRAVITY_DIRTY_ALL = 0x7
} GravityDirtyFlags;

typedef enum GravityEventPhase {
    GRAVITY_EVENT_NONE = 0,
    GRAVITY_EVENT_CAPTURING = 1,
    GRAVITY_EVENT_AT_TARGET = 2,
    GRAVITY_EVENT_BUBBLING = 3
} GravityEventPhase;

typedef enum GravityMutationKind {
    GRAVITY_MUTATION_CHILD_LIST = 0,
    GRAVITY_MUTATION_ATTRIBUTES,
    GRAVITY_MUTATION_CHARACTER_DATA
} GravityMutationKind;

typedef struct GravityDomEvent {
    const char* type;
    size_t type_len;
    GravityNodeId target;
    GravityNodeId current_target;
    GravityEventPhase phase;
    bool bubbles;
    bool cancelable;
    bool default_prevented;
    bool propagation_stopped;
    void* detail;
    bool stop_immediate_propagation;
    bool composed;
    bool in_passive_listener;
    GravityNodeId related_target;
    const GravityNodeId* composed_path;
    size_t composed_path_len;
    size_t detail_len;
} GravityDomEvent;

typedef void (*GravityEventListenerFn)(GravityDomEvent* ev, void* user_ctx);

typedef struct GravityAbortSignal GravityAbortSignal;
typedef struct GravityAbortController GravityAbortController;

typedef struct GravityEventListenerOptions {
    bool capture;
    bool once;
    bool passive;
    const GravityAbortSignal* signal;
} GravityEventListenerOptions;

typedef struct GravityMutationObserverInit {
    bool child_list;
    bool attributes;
    bool character_data;
    bool subtree;
    bool attribute_old_value;
    bool character_data_old_value;
    const GravityStrSpan* attribute_filter;
    size_t attribute_filter_count;
} GravityMutationObserverInit;

typedef struct GravityMutationRecord {
    GravityMutationKind kind;
    GravityNodeId target;
    GravityStrSpan attribute_name;
    GravityStrSpan old_value;
    const GravityNodeId* added_nodes;
    size_t added_count;
    const GravityNodeId* removed_nodes;
    size_t removed_count;
    GravityNodeId previous_sibling;
    GravityNodeId next_sibling;
    GravityNamespace attribute_ns;
} GravityMutationRecord;

typedef struct GravityMutationObserver GravityMutationObserver;

typedef void (*GravityMutationCallbackFn)(GravityMutationObserver* observer,
                                            const GravityMutationRecord* records,
                                            size_t count,
                                            void* user_ctx);

typedef struct GravityDomRange GravityDomRange;

typedef enum GravityRangeCompareHow {
    GRAVITY_RANGE_START_TO_START = 0,
    GRAVITY_RANGE_START_TO_END = 1,
    GRAVITY_RANGE_END_TO_START = 2,
    GRAVITY_RANGE_END_TO_END = 3
} GravityRangeCompareHow;

typedef struct GravityDomNodeList GravityDomNodeList;

typedef struct GravityAttrView {
    GravityNamespace ns;
    GravityAtom prefix;
    GravityAtom name;
    GravityStrSpan name_str;
    GravityStrSpan value;
} GravityAttrView;

typedef struct GravityDoctypeView {
    GravityStrSpan name;
    GravityStrSpan public_id;
    GravityStrSpan system_id;
    bool force_quirks;
} GravityDoctypeView;

typedef struct GravityDocument GravityDocument;

GravityDocument* gravity_document_create(const GravityAllocator* allocator, size_t max_arena_bytes);
void gravity_document_destroy(GravityDocument* doc);

GravityNodeId gravity_document_root(const GravityDocument* doc);
GravityNodeId gravity_document_element(const GravityDocument* doc);
GravityQuirksMode gravity_document_quirks_mode(const GravityDocument* doc);
void gravity_document_set_quirks_mode(GravityDocument* doc, GravityQuirksMode mode);
bool gravity_document_scripting_enabled(const GravityDocument* doc);
void gravity_document_set_scripting_enabled(GravityDocument* doc, bool enabled);

GravityAtomTable* gravity_document_atoms(GravityDocument* doc);
const GravityAtomTable* gravity_document_atoms_const(const GravityDocument* doc);
GravityArena* gravity_document_arena(GravityDocument* doc);
size_t gravity_document_node_count(const GravityDocument* doc);

GravityNodeId gravity_dom_create_element(GravityDocument* doc,
                                         GravityNamespace ns,
                                         GravityAtom local_name);
GravityNodeId gravity_dom_create_text(GravityDocument* doc, const char* text, size_t len);
GravityNodeId gravity_dom_create_comment(GravityDocument* doc, const char* text, size_t len);
GravityNodeId gravity_dom_create_pi(GravityDocument* doc,
                                    const char* target,
                                    size_t target_len,
                                    const char* data,
                                    size_t data_len);
GravityNodeId gravity_dom_create_doctype(GravityDocument* doc,
                                         GravityStrSpan name,
                                         GravityStrSpan public_id,
                                         GravityStrSpan system_id,
                                         bool force_quirks);
GravityNodeId gravity_dom_create_fragment(GravityDocument* doc);

GravityStatus gravity_dom_append_child(GravityDocument* doc, GravityNodeId parent, GravityNodeId child);
GravityStatus gravity_dom_insert_before(GravityDocument* doc,
                                        GravityNodeId parent,
                                        GravityNodeId child,
                                        GravityNodeId ref_child);
GravityStatus gravity_dom_replace_child(GravityDocument* doc,
                                        GravityNodeId parent,
                                        GravityNodeId new_child,
                                        GravityNodeId old_child);
GravityStatus gravity_dom_replace_children(GravityDocument* doc,
                                           GravityNodeId parent,
                                           const GravityNodeId* nodes,
                                           size_t count);
GravityStatus gravity_dom_move_before(GravityDocument* doc,
                                      GravityNodeId parent,
                                      GravityNodeId node,
                                      GravityNodeId child);
GravityStatus gravity_dom_remove_child(GravityDocument* doc, GravityNodeId child);
GravityStatus gravity_dom_append_text_to_node(GravityDocument* doc,
                                              GravityNodeId parent,
                                              const char* text,
                                              size_t len);
GravityStatus gravity_dom_clone_node(GravityDocument* doc,
                                     GravityNodeId node,
                                     bool deep,
                                     GravityNodeId* out_clone);
bool gravity_dom_contains(const GravityDocument* doc, GravityNodeId root, GravityNodeId other);
GravityStatus gravity_dom_normalize(GravityDocument* doc, GravityNodeId root);
GravityStatus gravity_dom_text_content(const GravityDocument* doc,
                                     GravityNodeId node,
                                     const GravityAllocator* allocator,
                                     GravityOwnedBuffer* out_utf8);
GravityStatus gravity_dom_set_text_content(GravityDocument* doc,
                                         GravityNodeId node,
                                         const char* text,
                                         size_t len);

GravityStatus gravity_dom_set_template_content(GravityDocument* doc,
                                               GravityNodeId template_elem,
                                               GravityNodeId fragment);
GravityNodeId gravity_dom_template_content(const GravityDocument* doc, GravityNodeId template_elem);

GravityNodeId gravity_dom_attach_shadow(GravityDocument* doc,
                                        GravityNodeId host,
                                        GravityShadowMode mode);
GravityStatus gravity_dom_shadow_set_manual_slotting(GravityDocument* doc,
                                                   GravityNodeId shadow_root,
                                                   bool manual);
bool gravity_dom_shadow_is_manual_slotting(const GravityDocument* doc, GravityNodeId shadow_root);
GravityStatus gravity_dom_shadow_set_clonable(GravityDocument* doc,
                                              GravityNodeId shadow_root,
                                              bool clonable);
bool gravity_dom_shadow_is_clonable(const GravityDocument* doc, GravityNodeId shadow_root);
GravityStatus gravity_dom_slot_assign_nodes(GravityDocument* doc,
                                            GravityNodeId slot_elem,
                                            const GravityNodeId* nodes,
                                            size_t count);
GravityNodeId gravity_dom_shadow_root(const GravityDocument* doc, GravityNodeId host);
GravityNodeId gravity_dom_shadow_host(const GravityDocument* doc, GravityNodeId shadow_root);
GravityShadowMode gravity_dom_shadow_mode(const GravityDocument* doc, GravityNodeId shadow_root);
GravityNodeId gravity_dom_tree_root(const GravityDocument* doc, GravityNodeId node);
GravityNodeId gravity_dom_flat_parent(const GravityDocument* doc, GravityNodeId node);
GravityStatus gravity_dom_flat_children(const GravityDocument* doc,
                                        GravityNodeId node,
                                        const GravityAllocator* allocator,
                                        GravityNodeId** out_nodes,
                                        size_t* out_count);
void gravity_dom_flat_children_free(const GravityAllocator* allocator, GravityNodeId* nodes);
GravityNodeId gravity_dom_assigned_slot(const GravityDocument* doc, GravityNodeId child_node);
GravityStatus gravity_dom_slot_assigned_nodes(const GravityDocument* doc,
                                            GravityNodeId slot_elem,
                                            bool flatten,
                                            const GravityAllocator* allocator,
                                            GravityNodeId** out_nodes,
                                            size_t* out_count);
void gravity_dom_assigned_nodes_free(const GravityAllocator* allocator, GravityNodeId* nodes);

GravityStatus gravity_dom_set_form_owner(GravityDocument* doc,
                                         GravityNodeId elem,
                                         GravityNodeId form_elem);
GravityNodeId gravity_dom_form_owner(const GravityDocument* doc, GravityNodeId elem);

GravityStatus gravity_dom_element_set_attr(GravityDocument* doc,
                                           GravityNodeId elem,
                                           GravityNamespace ns,
                                           GravityAtom prefix,
                                           GravityAtom name,
                                           const char* value,
                                           size_t value_len);
GravityStatus gravity_dom_element_add_attr_if_missing(GravityDocument* doc,
                                                      GravityNodeId elem,
                                                      GravityNamespace ns,
                                                      GravityAtom prefix,
                                                      GravityAtom name,
                                                      const char* value,
                                                      size_t value_len);

GravityNodeKind gravity_dom_node_kind(const GravityDocument* doc, GravityNodeId node);
GravityNamespace gravity_dom_node_namespace(const GravityDocument* doc, GravityNodeId node);
GravityAtom gravity_dom_node_local_name(const GravityDocument* doc, GravityNodeId node);
GravityStrSpan gravity_dom_node_tag_name(const GravityDocument* doc, GravityNodeId node);

GravityNodeId gravity_dom_node_parent(const GravityDocument* doc, GravityNodeId node);
GravityNodeId gravity_dom_node_first_child(const GravityDocument* doc, GravityNodeId node);
GravityNodeId gravity_dom_node_last_child(const GravityDocument* doc, GravityNodeId node);
GravityNodeId gravity_dom_node_prev_sibling(const GravityDocument* doc, GravityNodeId node);
GravityNodeId gravity_dom_node_next_sibling(const GravityDocument* doc, GravityNodeId node);

GravityStrSpan gravity_dom_node_text(const GravityDocument* doc, GravityNodeId node);
bool gravity_dom_pi_info(const GravityDocument* doc,
                         GravityNodeId node,
                         GravityStrSpan* out_target,
                         GravityStrSpan* out_data);
bool gravity_dom_doctype_info(const GravityDocument* doc, GravityNodeId node, GravityDoctypeView* out_info);

size_t gravity_dom_element_attr_count(const GravityDocument* doc, GravityNodeId elem);
bool gravity_dom_element_attr_at(const GravityDocument* doc,
                                 GravityNodeId elem,
                                 size_t index,
                                 GravityAttrView* out_attr);
bool gravity_dom_element_get_attr(const GravityDocument* doc,
                                  GravityNodeId elem,
                                  GravityAtom name,
                                  GravityStrSpan* out_value);
bool gravity_dom_element_get_attr_ns(const GravityDocument* doc,
                                     GravityNodeId elem,
                                     GravityNamespace ns,
                                     GravityAtom name,
                                     GravityStrSpan* out_value);
bool gravity_dom_element_has_attr(const GravityDocument* doc, GravityNodeId elem, GravityAtom name);

GravityStatus gravity_dom_character_data_substring(const GravityDocument* doc,
                                                 GravityNodeId node,
                                                 size_t offset,
                                                 size_t count,
                                                 const GravityAllocator* allocator,
                                                 GravityOwnedBuffer* out_utf8);
GravityStatus gravity_dom_character_data_append(GravityDocument* doc,
                                              GravityNodeId node,
                                              const char* data,
                                              size_t len);
GravityStatus gravity_dom_character_data_insert(GravityDocument* doc,
                                              GravityNodeId node,
                                              size_t offset,
                                              const char* data,
                                              size_t len);
GravityStatus gravity_dom_character_data_delete(GravityDocument* doc,
                                              GravityNodeId node,
                                              size_t offset,
                                              size_t count);
GravityStatus gravity_dom_character_data_replace(GravityDocument* doc,
                                               GravityNodeId node,
                                               size_t offset,
                                               size_t count,
                                               const char* data,
                                               size_t len);

GravityStatus gravity_dom_set_text(GravityDocument* doc,
                                   GravityNodeId text_or_elem,
                                   const char* text,
                                   size_t len);
GravityStatus gravity_dom_element_remove_attr(GravityDocument* doc,
                                              GravityNodeId elem,
                                              GravityAtom name);
GravityStatus gravity_dom_element_remove_attr_ns(GravityDocument* doc,
                                                 GravityNodeId elem,
                                                 GravityNamespace ns,
                                                 GravityAtom name);
GravityStatus gravity_dom_class_list_toggle(GravityDocument* doc,
                                            GravityNodeId elem,
                                            const char* cls_name,
                                            size_t cls_len,
                                            bool force_set,
                                            bool force_val,
                                            bool* out_present);

uint32_t gravity_dom_node_dirty_flags(const GravityDocument* doc, GravityNodeId node);
void gravity_dom_mark_dirty(GravityDocument* doc, GravityNodeId node, uint32_t dirty_flags);
void gravity_dom_clear_dirty_subtree(GravityDocument* doc, GravityNodeId root);
bool gravity_dom_style_dirty_all(const GravityDocument* doc);
const GravityNodeId* gravity_dom_style_dirty_leaves(const GravityDocument* doc, size_t* out_count);
void gravity_dom_clear_style_dirty(GravityDocument* doc);
void gravity_dom_set_top_layer(GravityDocument* doc, GravityNodeId node, bool in_top_layer);
bool gravity_dom_is_top_layer(const GravityDocument* doc, GravityNodeId node);
void gravity_dom_set_post_insert_deferred(GravityDocument* doc, GravityNodeId node, bool deferred);
bool gravity_dom_is_post_insert_deferred(const GravityDocument* doc, GravityNodeId node);
void gravity_dom_mark_script_started(GravityDocument* doc, GravityNodeId node);
bool gravity_dom_is_script_started(const GravityDocument* doc, GravityNodeId node);
void gravity_dom_set_popover_open(GravityDocument* doc, GravityNodeId node, bool open);
bool gravity_dom_is_popover_open(const GravityDocument* doc, GravityNodeId node);
void gravity_dom_set_checked_override(GravityDocument* doc,
                                      GravityNodeId node,
                                      bool dirty,
                                      bool checked);
bool gravity_dom_effective_checked(const GravityDocument* doc, GravityNodeId node);
void gravity_dom_set_indeterminate(GravityDocument* doc, GravityNodeId node, bool indeterminate);
bool gravity_dom_is_indeterminate(const GravityDocument* doc, GravityNodeId node);
void gravity_dom_shadow_set_delegates_focus(GravityDocument* doc,
                                            GravityNodeId shadow_root,
                                            bool delegates_focus);
bool gravity_dom_shadow_delegates_focus(const GravityDocument* doc, GravityNodeId shadow_root);
void gravity_dom_element_update_custom_state(GravityDocument* doc,
                                             GravityNodeId node,
                                             const char* state_utf8,
                                             size_t state_len,
                                             uint8_t op);
bool gravity_dom_element_has_custom_state(const GravityDocument* doc,
                                          GravityNodeId node,
                                          const char* state_utf8,
                                          size_t state_len);
void gravity_dom_set_focused_node(GravityDocument* doc, GravityNodeId node);
GravityNodeId gravity_dom_focused_node(const GravityDocument* doc);
void gravity_dom_set_focus_visible(GravityDocument* doc, bool focus_visible);
bool gravity_dom_is_focus_visible(const GravityDocument* doc);
uint64_t gravity_dom_style_epoch(const GravityDocument* doc);
void gravity_dom_set_target_fragment(GravityDocument* doc, const char* frag_utf8, size_t frag_len);
GravityStrSpan gravity_dom_target_fragment(const GravityDocument* doc);
GravityNodeId gravity_dom_flat_parent(const GravityDocument* doc, GravityNodeId node);
void gravity_dom_set_custom_defined(GravityDocument* doc, GravityNodeId node, bool defined);
bool gravity_dom_is_custom_defined(const GravityDocument* doc, GravityNodeId node);

typedef enum GravityMediaStateFlag {
    GRAVITY_MEDIA_PAUSED = 1U << 0U,
    GRAVITY_MEDIA_PLAYING = 1U << 1U,
    GRAVITY_MEDIA_SEEKING = 1U << 2U,
    GRAVITY_MEDIA_BUFFERING = 1U << 3U,
    GRAVITY_MEDIA_STALLED = 1U << 4U,
    GRAVITY_MEDIA_MUTED = 1U << 5U,
    GRAVITY_MEDIA_MUTED_OVERRIDE = 1U << 6U,
    GRAVITY_MEDIA_VOLUME_LOCKED = 1U << 7U
} GravityMediaStateFlag;

void gravity_dom_set_media_state_flags(GravityDocument* doc,
                                       GravityNodeId node,
                                       uint8_t flags,
                                       uint8_t mask);
uint8_t gravity_dom_media_state_flags(const GravityDocument* doc, GravityNodeId node);

GravityStatus gravity_dom_add_event_listener(GravityDocument* doc,
                                             GravityNodeId target,
                                             const char* type,
                                             size_t type_len,
                                             GravityEventListenerFn listener,
                                             void* user_ctx,
                                             bool use_capture);
GravityStatus gravity_dom_add_event_listener_ex(GravityDocument* doc,
                                                GravityNodeId target,
                                                const char* type,
                                                size_t type_len,
                                                GravityEventListenerFn listener,
                                                void* user_ctx,
                                                GravityEventListenerOptions opts);
void gravity_dom_remove_event_listener(GravityDocument* doc,
                                       GravityNodeId target,
                                       const char* type,
                                       size_t type_len,
                                       GravityEventListenerFn listener,
                                       void* user_ctx,
                                       bool use_capture);
typedef void (*GravityWindowDispatchPhaseFn)(GravityEventPhase phase,
                                             GravityDomEvent* event,
                                             void* user_ctx);

bool gravity_dom_dispatch_event(GravityDocument* doc,
                                GravityNodeId target,
                                GravityDomEvent* event);
bool gravity_dom_dispatch_event_ex(GravityDocument* doc,
                                   GravityNodeId target,
                                   GravityDomEvent* event,
                                   GravityWindowDispatchPhaseFn window_cb,
                                   void* window_ctx);
void gravity_dom_event_stop_propagation(GravityDomEvent* event);
void gravity_dom_event_stop_immediate_propagation(GravityDomEvent* event);
void gravity_dom_event_prevent_default(GravityDomEvent* event);

GravityAbortController* gravity_dom_abort_controller_create(const GravityAllocator* allocator);
void gravity_dom_abort_controller_destroy(GravityAbortController* controller);
void gravity_dom_abort_controller_abort(GravityAbortController* controller);
const GravityAbortSignal* gravity_dom_abort_controller_signal(const GravityAbortController* controller);
bool gravity_dom_abort_signal_aborted(const GravityAbortSignal* signal);

GravityMutationObserver* gravity_dom_mutation_observer_create(GravityDocument* doc);
GravityMutationObserver* gravity_dom_mutation_observer_create_ex(GravityDocument* doc,
                                                                 GravityMutationCallbackFn callback,
                                                                 void* user_ctx);
GravityDocument* gravity_dom_mutation_observer_document(const GravityMutationObserver* observer);
void gravity_dom_mutation_observer_destroy(GravityMutationObserver* observer);
void gravity_dom_mutation_observer_disconnect(GravityMutationObserver* observer);
GravityStatus gravity_dom_mutation_observer_observe(GravityMutationObserver* observer,
                                                    GravityNodeId target,
                                                    GravityMutationObserverInit init);
GravityStatus gravity_dom_mutation_observer_take_records(GravityMutationObserver* observer,
                                                         GravityMutationRecord** out_records,
                                                         size_t* out_count);
void gravity_dom_mutation_records_free(GravityMutationObserver* observer,
                                       GravityMutationRecord* records);
void gravity_dom_flush_mutation_observers(GravityDocument* doc);

GravityDomRange* gravity_dom_range_create(GravityDocument* doc);
void gravity_dom_range_destroy(GravityDomRange* range);
GravityStatus gravity_dom_range_set_start(GravityDomRange* range, GravityNodeId node, size_t offset);
GravityStatus gravity_dom_range_set_end(GravityDomRange* range, GravityNodeId node, size_t offset);
void gravity_dom_range_collapse(GravityDomRange* range, bool to_start);
GravityStatus gravity_dom_range_select_node_contents(GravityDomRange* range, GravityNodeId node);
GravityStatus gravity_dom_range_compare_boundary_points(const GravityDomRange* range,
                                                        GravityRangeCompareHow how,
                                                        const GravityDomRange* source,
                                                        int32_t* out_cmp);
GravityStatus gravity_dom_range_delete_contents(GravityDomRange* range);
GravityStatus gravity_dom_range_extract_contents(GravityDomRange* range, GravityNodeId* out_fragment);
GravityStatus gravity_dom_range_clone_contents(const GravityDomRange* range, GravityNodeId* out_fragment);
GravityStatus gravity_dom_range_insert_node(GravityDomRange* range, GravityNodeId node);
GravityNodeId gravity_dom_range_start_container(const GravityDomRange* range);
size_t gravity_dom_range_start_offset(const GravityDomRange* range);
GravityNodeId gravity_dom_range_end_container(const GravityDomRange* range);
size_t gravity_dom_range_end_offset(const GravityDomRange* range);
bool gravity_dom_range_collapsed(const GravityDomRange* range);

GravityDomNodeList* gravity_dom_child_nodes_live(GravityDocument* doc, GravityNodeId parent);
GravityDomNodeList* gravity_dom_get_elements_by_tag_name_live(GravityDocument* doc,
                                                              GravityNodeId root,
                                                              const char* tag_name,
                                                              size_t len);
size_t gravity_dom_node_list_length(const GravityDomNodeList* list);
GravityNodeId gravity_dom_node_list_item(const GravityDomNodeList* list, size_t index);
void gravity_dom_node_list_destroy(GravityDomNodeList* list);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_DOM_DOM_H */
