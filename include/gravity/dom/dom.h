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
    GRAVITY_NODE_PROCESSING_INSTRUCTION
} GravityNodeKind;

typedef enum GravityNamespace {
    GRAVITY_NS_NONE = 0,
    GRAVITY_NS_HTML,
    GRAVITY_NS_SVG,
    GRAVITY_NS_MATHML
} GravityNamespace;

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
} GravityDomEvent;

typedef void (*GravityEventListenerFn)(GravityDomEvent* ev, void* user_ctx);

typedef struct GravityMutationObserverInit {
    bool child_list;
    bool attributes;
    bool character_data;
    bool subtree;
} GravityMutationObserverInit;

typedef struct GravityMutationRecord {
    GravityMutationKind kind;
    GravityNodeId target;
    GravityStrSpan attribute_name;
    GravityStrSpan old_value;
} GravityMutationRecord;

typedef struct GravityMutationObserver GravityMutationObserver;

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
GravityStatus gravity_dom_remove_child(GravityDocument* doc, GravityNodeId child);
GravityStatus gravity_dom_append_text_to_node(GravityDocument* doc,
                                              GravityNodeId parent,
                                              const char* text,
                                              size_t len);

GravityStatus gravity_dom_set_template_content(GravityDocument* doc,
                                               GravityNodeId template_elem,
                                               GravityNodeId fragment);
GravityNodeId gravity_dom_template_content(const GravityDocument* doc, GravityNodeId template_elem);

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

GravityStatus gravity_dom_set_text(GravityDocument* doc,
                                   GravityNodeId text_or_elem,
                                   const char* text,
                                   size_t len);
GravityStatus gravity_dom_element_remove_attr(GravityDocument* doc,
                                              GravityNodeId elem,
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

GravityStatus gravity_dom_add_event_listener(GravityDocument* doc,
                                             GravityNodeId target,
                                             const char* type,
                                             size_t type_len,
                                             GravityEventListenerFn listener,
                                             void* user_ctx,
                                             bool use_capture);
void gravity_dom_remove_event_listener(GravityDocument* doc,
                                       GravityNodeId target,
                                       const char* type,
                                       size_t type_len,
                                       GravityEventListenerFn listener,
                                       void* user_ctx,
                                       bool use_capture);
bool gravity_dom_dispatch_event(GravityDocument* doc,
                                GravityNodeId target,
                                GravityDomEvent* event);

GravityMutationObserver* gravity_dom_mutation_observer_create(GravityDocument* doc);
void gravity_dom_mutation_observer_destroy(GravityMutationObserver* observer);
GravityStatus gravity_dom_mutation_observer_observe(GravityMutationObserver* observer,
                                                    GravityNodeId target,
                                                    GravityMutationObserverInit init);
GravityStatus gravity_dom_mutation_observer_take_records(GravityMutationObserver* observer,
                                                         GravityMutationRecord** out_records,
                                                         size_t* out_count);
void gravity_dom_mutation_records_free(GravityMutationObserver* observer,
                                       GravityMutationRecord* records);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_DOM_DOM_H */
