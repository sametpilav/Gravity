#include "dom_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace {
constexpr size_t kCycleGuardSlack = 2U;
} /* namespace */

struct GravityAbortSignal {
    bool aborted = false;
    std::vector<GravityDocument*> bound_docs;
    GravityAbortController* owner = nullptr;
};

struct GravityAbortController {
    const GravityAllocator* allocator = nullptr;
    GravityAbortSignal signal;
};

struct GravityDomRange {
    GravityDocument* doc = nullptr;
    const GravityAllocator* allocator = nullptr;
    GravityNodeId start_container = GRAVITY_NODE_INVALID;
    size_t start_offset = 0U;
    GravityNodeId end_container = GRAVITY_NODE_INVALID;
    size_t end_offset = 0U;
};

struct GravityDomNodeList {
    GravityDocument* doc = nullptr;
    const GravityAllocator* allocator = nullptr;
    GravityNodeId anchor = GRAVITY_NODE_INVALID;
    bool by_tag_name = false;
    bool match_all_tags = false;
    std::string tag_lower;
    mutable uint64_t cached_version = 0U;
    mutable std::vector<GravityNodeId> cache;
};

namespace gravity::dom_internal {

struct EventListenerEntry {
    GravityNodeId target = GRAVITY_NODE_INVALID;
    std::string type;
    GravityEventListenerFn fn = nullptr;
    void* user_ctx = nullptr;
    bool use_capture = false;
    bool once = false;
    bool passive = false;
    const GravityAbortSignal* signal = nullptr;
};

struct ObservedTarget {
    GravityNodeId target = GRAVITY_NODE_INVALID;
    bool child_list = false;
    bool attributes = false;
    bool character_data = false;
    bool subtree = false;
    bool attribute_old_value = false;
    bool character_data_old_value = false;
    std::vector<std::string> attribute_filter;
};

struct StoredMutation {
    GravityMutationKind kind = GRAVITY_MUTATION_CHILD_LIST;
    GravityNodeId target = GRAVITY_NODE_INVALID;
    std::string attr_name;
    GravityNamespace attr_ns = GRAVITY_NS_NONE;
    bool has_old_val = false;
    std::string old_val;
    std::vector<GravityNodeId> added_nodes;
    std::vector<GravityNodeId> removed_nodes;
    GravityNodeId previous_sibling = GRAVITY_NODE_INVALID;
    GravityNodeId next_sibling = GRAVITY_NODE_INVALID;
};

} /* namespace gravity::dom_internal */

struct GravityMutationObserver {
    GravityDocument* doc = nullptr;
    const GravityAllocator* allocator = nullptr;
    GravityMutationCallbackFn callback = nullptr;
    void* user_ctx = nullptr;
    std::vector<gravity::dom_internal::ObservedTarget> targets;
    std::vector<gravity::dom_internal::StoredMutation> queue;
    bool alive = true;
};

namespace gravity::dom_internal {

struct DomRuntimeState {
    const GravityAllocator* allocator = nullptr;
    GravityDocument* doc = nullptr;
    std::vector<EventListenerEntry> listeners;
    std::vector<GravityMutationObserver*> observers;
    std::vector<GravityDomRange*> ranges;
    std::vector<GravityDomNodeList*> node_lists;
    std::vector<GravityAbortSignal*> bound_signals;
};

DomRuntimeState* create_runtime_state(const GravityAllocator* alloc) {
    void* mem = gravity_alloc_aligned(alloc, sizeof(DomRuntimeState), alignof(DomRuntimeState));
    if (mem == nullptr) return nullptr;
    auto* st = new (mem) DomRuntimeState();
    st->allocator = alloc;
    return st;
}

void destroy_runtime_state(DomRuntimeState* state, const GravityAllocator* alloc) {
    if (state == nullptr) return;
    for (GravityMutationObserver* obs : state->observers) {
        if (obs != nullptr) obs->doc = nullptr;
    }
    for (GravityDomRange* r : state->ranges) {
        if (r != nullptr) r->doc = nullptr;
    }
    for (GravityDomNodeList* nl : state->node_lists) {
        if (nl != nullptr) nl->doc = nullptr;
    }
    for (GravityAbortSignal* sig : state->bound_signals) {
        if (sig != nullptr && state->doc != nullptr) {
            std::erase(sig->bound_docs, state->doc);
        }
    }
    state->~DomRuntimeState();
    gravity_free_aligned(alloc, state, sizeof(DomRuntimeState), alignof(DomRuntimeState));
}

bool has_active_observers(const DomRuntimeState* state) noexcept {
    return state != nullptr && !state->observers.empty();
}

bool has_active_ranges(const DomRuntimeState* state) noexcept {
    return state != nullptr && !state->ranges.empty();
}

void unregister_abort_signal_listeners(GravityDocument* doc, const GravityAbortSignal* signal) {
    if (doc == nullptr || signal == nullptr) return;
    DomRuntimeState* rt = get_or_init_runtime(doc);
    if (rt == nullptr) return;
    std::erase_if(rt->listeners, [signal](const EventListenerEntry& e) { return e.signal == signal; });
}

namespace {

bool observer_target_matches(const GravityDocument* doc,
                             const ObservedTarget& ot,
                             GravityNodeId target,
                             GravityMutationKind kind,
                             std::string_view attr_sv) noexcept {
    const bool kind_ok =
        (kind == GRAVITY_MUTATION_CHILD_LIST && ot.child_list) ||
        (kind == GRAVITY_MUTATION_ATTRIBUTES && ot.attributes) ||
        (kind == GRAVITY_MUTATION_CHARACTER_DATA && ot.character_data);
    if (!kind_ok) return false;

    if (kind == GRAVITY_MUTATION_ATTRIBUTES && !ot.attribute_filter.empty()) {
        bool attr_ok = false;
        for (const std::string& f : ot.attribute_filter) {
            if (f == attr_sv) {
                attr_ok = true;
                break;
            }
        }
        if (!attr_ok) return false;
    }

    if (ot.target == target) return true;
    if (ot.subtree) {
        const size_t max_hops = gravity_document_node_count(doc) + kCycleGuardSlack;
        size_t hops = 0U;
        for (GravityNodeId p = gravity_dom_node_parent(doc, target);
             p != GRAVITY_NODE_INVALID && hops < max_hops;
             p = gravity_dom_node_parent(doc, p), ++hops) {
            if (p == ot.target) return true;
        }
    }
    return false;
}

} /* namespace */

void notify_mutation(GravityDocument* doc,
                     DomRuntimeState* state,
                     GravityNodeId target,
                     GravityMutationKind kind,
                     const char* attr_name,
                     size_t attr_len,
                     const char* old_val,
                     size_t old_len,
                     GravityNamespace attr_ns) {
    if (doc == nullptr || state == nullptr || state->observers.empty()) return;
    state->doc = doc;
    const std::string_view attr_sv(attr_name != nullptr ? attr_name : "", attr_len);
    for (GravityMutationObserver* obs : state->observers) {
        if (obs == nullptr || !obs->alive) continue;
        bool matched = false;
        bool want_old = false;
        for (const ObservedTarget& ot : obs->targets) {
            if (observer_target_matches(doc, ot, target, kind, attr_sv)) {
                matched = true;
                if ((kind == GRAVITY_MUTATION_ATTRIBUTES && ot.attribute_old_value) ||
                    (kind == GRAVITY_MUTATION_CHARACTER_DATA && ot.character_data_old_value)) {
                    want_old = true;
                }
            }
        }
        if (matched) {
            StoredMutation m;
            m.kind = kind;
            m.target = target;
            if (!attr_sv.empty()) m.attr_name.assign(attr_sv);
            m.attr_ns = attr_ns;
            if (want_old && old_val != nullptr) {
                m.has_old_val = true;
                m.old_val.assign(old_val, old_len);
            }
            obs->queue.push_back(std::move(m));
        }
    }
}

void notify_child_list_mutation(GravityDocument* doc,
                                DomRuntimeState* state,
                                GravityNodeId target,
                                const ChildListMutationInfo& info) {
    if (doc == nullptr || state == nullptr || state->observers.empty()) return;
    state->doc = doc;
    for (GravityMutationObserver* obs : state->observers) {
        if (obs == nullptr || !obs->alive) continue;
        bool matched = false;
        for (const ObservedTarget& ot : obs->targets) {
            if (observer_target_matches(doc, ot, target, GRAVITY_MUTATION_CHILD_LIST, std::string_view{})) {
                matched = true;
                break;
            }
        }
        if (matched) {
            StoredMutation m;
            m.kind = GRAVITY_MUTATION_CHILD_LIST;
            m.target = target;
            if (info.added_nodes != nullptr && info.added_count > 0U) {
                m.added_nodes.assign(info.added_nodes, info.added_nodes + info.added_count);
            }
            if (info.removed_nodes != nullptr && info.removed_count > 0U) {
                m.removed_nodes.assign(info.removed_nodes, info.removed_nodes + info.removed_count);
            }
            m.previous_sibling = info.prev_sibling;
            m.next_sibling = info.next_sibling;
            obs->queue.push_back(std::move(m));
        }
    }
}

void notify_ranges_on_insert(GravityDocument* doc,
                             DomRuntimeState* state,
                             GravityNodeId parent,
                             size_t insert_index,
                             size_t count) {
    (void)doc;
    if (state == nullptr || state->ranges.empty() || count == 0U) return;
    for (GravityDomRange* r : state->ranges) {
        if (r == nullptr) continue;
        if (r->start_container == parent && r->start_offset > insert_index) {
            r->start_offset += count;
        }
        if (r->end_container == parent && r->end_offset > insert_index) {
            r->end_offset += count;
        }
    }
}

void notify_ranges_on_remove(GravityDocument* doc,
                             DomRuntimeState* state,
                             GravityNodeId parent,
                             size_t remove_index,
                             GravityNodeId removed_node) {
    if (state == nullptr || state->ranges.empty()) return;
    for (GravityDomRange* r : state->ranges) {
        if (r == nullptr) continue;
        if (gravity_dom_contains(doc, removed_node, r->start_container)) {
            r->start_container = parent;
            r->start_offset = remove_index;
        } else if (r->start_container == parent && r->start_offset > remove_index) {
            r->start_offset -= 1U;
        }
        if (gravity_dom_contains(doc, removed_node, r->end_container)) {
            r->end_container = parent;
            r->end_offset = remove_index;
        } else if (r->end_container == parent && r->end_offset > remove_index) {
            r->end_offset -= 1U;
        }
    }
}

void notify_ranges_on_char_data(GravityDocument* doc,
                                DomRuntimeState* state,
                                GravityNodeId node,
                                size_t offset,
                                size_t del_count,
                                size_t ins_count) {
    (void)doc;
    if (state == nullptr || state->ranges.empty()) return;
    auto adjust = [&](size_t& pos) {
        if (pos > offset && pos <= offset + del_count) {
            pos = offset;
        } else if (pos > offset + del_count) {
            pos = pos - del_count + ins_count;
        }
    };
    for (GravityDomRange* r : state->ranges) {
        if (r == nullptr) continue;
        if (r->start_container == node) adjust(r->start_offset);
        if (r->end_container == node) adjust(r->end_offset);
    }
}

} /* namespace gravity::dom_internal */

namespace {

GravityNodeId root_of_tree(const GravityDocument* doc, GravityNodeId node) noexcept {
    GravityNodeId cur = node;
    const size_t max_hops = gravity_document_node_count(doc) + kCycleGuardSlack;
    size_t hops = 0U;
    while (cur != GRAVITY_NODE_INVALID && hops < max_hops) {
        const GravityNodeId p = gravity_dom_node_parent(doc, cur);
        if (p == GRAVITY_NODE_INVALID) return cur;
        cur = p;
        ++hops;
    }
    return cur;
}

bool is_shadow_including_inclusive_ancestor(const GravityDocument* doc,
                                            GravityNodeId a_root,
                                            GravityNodeId b_root) noexcept {
    GravityNodeId cur = b_root;
    const size_t max_hops = gravity_document_node_count(doc) + kCycleGuardSlack;
    size_t hops = 0U;
    while (cur != GRAVITY_NODE_INVALID && hops < max_hops) {
        if (cur == a_root) return true;
        if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_SHADOW_ROOT) {
            const GravityNodeId host = gravity_dom_shadow_host(doc, cur);
            cur = root_of_tree(doc, host);
        } else {
            break;
        }
        ++hops;
    }
    return false;
}

GravityNodeId retarget_node(const GravityDocument* doc,
                            GravityNodeId a,
                            GravityNodeId b) noexcept {
    if (a == GRAVITY_NODE_INVALID || b == GRAVITY_NODE_INVALID) return a;
    const GravityNodeId b_root = root_of_tree(doc, b);
    const size_t max_hops = gravity_document_node_count(doc) + kCycleGuardSlack;
    size_t hops = 0U;
    while (a != GRAVITY_NODE_INVALID && hops < max_hops) {
        const GravityNodeId a_root = root_of_tree(doc, a);
        if (gravity_dom_node_kind(doc, a_root) != GRAVITY_NODE_SHADOW_ROOT ||
            is_shadow_including_inclusive_ancestor(doc, a_root, b_root)) {
            return a;
        }
        a = gravity_dom_shadow_host(doc, a_root);
        ++hops;
    }
    return a;
}

GravityNodeId internal_find_slot_unchecked(const GravityDocument* doc, GravityNodeId child) noexcept {
    const GravityNodeKind k = gravity_dom_node_kind(doc, child);
    if (k != GRAVITY_NODE_ELEMENT && k != GRAVITY_NODE_TEXT) return GRAVITY_NODE_INVALID;
    const GravityNodeId host = gravity_dom_node_parent(doc, child);
    if (host == GRAVITY_NODE_INVALID || gravity_dom_node_kind(doc, host) != GRAVITY_NODE_ELEMENT) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId sr = gravity_dom_shadow_root(doc, host);
    if (sr == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;

    std::string_view wanted_name;
    if (k == GRAVITY_NODE_ELEMENT) {
        GravityStrSpan sp{};
        if (gravity_dom_element_get_attr(doc, child, GRAVITY_ATOM_ATTR_SLOT, &sp) && sp.data != nullptr) {
            wanted_name = std::string_view(sp.data, sp.length);
        }
    }
    std::vector<GravityNodeId> stack;
    for (GravityNodeId c = gravity_dom_node_last_child(doc, sr);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_prev_sibling(doc, c)) {
        stack.push_back(c);
    }
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT) {
            if (gravity_dom_node_namespace(doc, cur) == GRAVITY_NS_HTML &&
                gravity_dom_node_local_name(doc, cur) == GRAVITY_ATOM_SLOT) {
                GravityStrSpan sn{};
                std::string_view slot_name;
                if (gravity_dom_element_get_attr(doc, cur, GRAVITY_ATOM_ATTR_NAME, &sn) &&
                    sn.data != nullptr) {
                    slot_name = std::string_view(sn.data, sn.length);
                }
                if (slot_name == wanted_name) return cur;
            }
            for (GravityNodeId c = gravity_dom_node_last_child(doc, cur);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_prev_sibling(doc, c)) {
                stack.push_back(c);
            }
        }
    }
    return GRAVITY_NODE_INVALID;
}

struct EventPathEntry {
    GravityNodeId item = GRAVITY_NODE_INVALID;
    GravityNodeId root_closed_tree = GRAVITY_NODE_INVALID;
};

size_t range_node_max_offset(const GravityDocument* doc, GravityNodeId node) noexcept {
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT ||
        k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
        return gravity_dom_node_text(doc, node).length;
    }
    size_t n = 0U;
    for (GravityNodeId c = gravity_dom_node_first_child(doc, node);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_next_sibling(doc, c)) {
        ++n;
    }
    return n;
}

int compare_boundary_points_internal(const GravityDocument* doc,
                                     GravityNodeId container_a, size_t offset_a,
                                     GravityNodeId container_b, size_t offset_b) {
    if (container_a == container_b) {
        return (offset_a < offset_b) ? -1 : ((offset_a > offset_b) ? 1 : 0);
    }
    /* Compute ancestor chains from root down to container */
    const size_t max_chain_hops = gravity_document_node_count(doc) + kCycleGuardSlack;
    auto build_chain = [&](GravityNodeId n, std::vector<GravityNodeId>& out) {
        size_t hops = 0U;
        for (GravityNodeId cur = n; cur != GRAVITY_NODE_INVALID && hops < max_chain_hops;
             cur = gravity_dom_node_parent(doc, cur), ++hops) {
            out.push_back(cur);
        }
        std::reverse(out.begin(), out.end());
    };
    std::vector<GravityNodeId> ca;
    std::vector<GravityNodeId> cb;
    build_chain(container_a, ca);
    build_chain(container_b, cb);
    if (ca.empty() || cb.empty() || ca.front() != cb.front()) return 0;

    size_t common = 0U;
    const size_t min_len = std::min(ca.size(), cb.size());
    while (common < min_len && ca[common] == cb[common]) ++common;

    if (common == ca.size()) {
        /* container_a is ancestor of container_b; find child of container_a leading to b */
        const GravityNodeId child_towards_b = cb[common];
        size_t idx = 0U;
        for (GravityNodeId c = gravity_dom_node_first_child(doc, container_a);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c), ++idx) {
            if (c == child_towards_b) {
                return (offset_a <= idx) ? -1 : 1;
            }
        }
    }
    if (common == cb.size()) {
        const GravityNodeId child_towards_a = ca[common];
        size_t idx = 0U;
        for (GravityNodeId c = gravity_dom_node_first_child(doc, container_b);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c), ++idx) {
            if (c == child_towards_a) {
                return (idx < offset_b) ? -1 : 1;
            }
        }
    }
    /* Compare sibling order at common parent ca[common - 1] */
    const GravityNodeId anc = ca[common - 1U];
    const GravityNodeId child_a = ca[common];
    const GravityNodeId child_b = cb[common];
    for (GravityNodeId c = gravity_dom_node_first_child(doc, anc);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_next_sibling(doc, c)) {
        if (c == child_a) return -1;
        if (c == child_b) return 1;
    }
    return 0;
}

} /* namespace */

extern "C" {

GravityStatus gravity_dom_add_event_listener(GravityDocument* doc,
                                             GravityNodeId target,
                                             const char* type,
                                             size_t type_len,
                                             GravityEventListenerFn listener,
                                             void* user_ctx,
                                             bool use_capture) {
    GravityEventListenerOptions opts{};
    opts.capture = use_capture;
    return gravity_dom_add_event_listener_ex(doc, target, type, type_len, listener, user_ctx, opts);
}

GravityStatus gravity_dom_add_event_listener_ex(GravityDocument* doc,
                                                GravityNodeId target,
                                                const char* type,
                                                size_t type_len,
                                                GravityEventListenerFn listener,
                                                void* user_ctx,
                                                GravityEventListenerOptions opts) {
    if (doc == nullptr || target == GRAVITY_NODE_INVALID || type == nullptr ||
        listener == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (opts.signal != nullptr && opts.signal->aborted) {
        return GRAVITY_OK;
    }
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return GRAVITY_ERR_OOM;
    rt->doc = doc;
    const std::string_view tsv(type, type_len);
    for (const auto& e : rt->listeners) {
        if (e.target == target && e.type == tsv && e.fn == listener && e.user_ctx == user_ctx &&
            e.use_capture == opts.capture) {
            return GRAVITY_OK;
        }
    }
    if (opts.signal != nullptr) {
        auto* mut_sig = const_cast<GravityAbortSignal*>(opts.signal);
        if (std::find(mut_sig->bound_docs.begin(), mut_sig->bound_docs.end(), doc) ==
            mut_sig->bound_docs.end()) {
            mut_sig->bound_docs.push_back(doc);
        }
        if (std::find(rt->bound_signals.begin(), rt->bound_signals.end(), mut_sig) ==
            rt->bound_signals.end()) {
            rt->bound_signals.push_back(mut_sig);
        }
    }
    rt->listeners.push_back(gravity::dom_internal::EventListenerEntry{
        target, std::string(tsv), listener, user_ctx, opts.capture, opts.once, opts.passive, opts.signal});
    return GRAVITY_OK;
}

void gravity_dom_remove_event_listener(GravityDocument* doc,
                                       GravityNodeId target,
                                       const char* type,
                                       size_t type_len,
                                       GravityEventListenerFn listener,
                                       void* user_ctx,
                                       bool use_capture) {
    if (doc == nullptr || type == nullptr || listener == nullptr) return;
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return;
    const std::string_view tsv(type, type_len);
    std::erase_if(rt->listeners, [&](const gravity::dom_internal::EventListenerEntry& e) {
        return e.target == target && e.type == tsv && e.fn == listener &&
               e.user_ctx == user_ctx && e.use_capture == use_capture;
    });
}

bool gravity_dom_dispatch_event(GravityDocument* doc,
                                GravityNodeId target,
                                GravityDomEvent* event) {
    return gravity_dom_dispatch_event_ex(doc, target, event, nullptr, nullptr);
}

bool gravity_dom_dispatch_event_ex(GravityDocument* doc,
                                   GravityNodeId target,
                                   GravityDomEvent* event,
                                   GravityWindowDispatchPhaseFn window_cb,
                                   void* window_ctx) {
    if (doc == nullptr || target == GRAVITY_NODE_INVALID || event == nullptr ||
        event->type == nullptr) {
        return true;
    }
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return !event->default_prevented;
    rt->doc = doc;

    const GravityNodeId original_target = target;
    const GravityNodeId original_related = event->related_target;
    event->default_prevented = false;
    event->in_passive_listener = false;
    const std::string_view ev_type(event->type, event->type_len);

    /* Build full event path per WHATWG DOM §2.9 BEFORE invoking any listener */
    std::vector<EventPathEntry> path;
    auto closed_root_for = [&](GravityNodeId n) -> GravityNodeId {
        const GravityNodeId r = root_of_tree(doc, n);
        if (r != GRAVITY_NODE_INVALID &&
            gravity_dom_node_kind(doc, r) == GRAVITY_NODE_SHADOW_ROOT &&
            gravity_dom_shadow_mode(doc, r) == GRAVITY_SHADOW_MODE_CLOSED) {
            return r;
        }
        return GRAVITY_NODE_INVALID;
    };

    const GravityNodeId origin_root = root_of_tree(doc, original_target);
    const size_t max_path_hops = gravity_document_node_count(doc) + kCycleGuardSlack;
    size_t path_hops = 0U;
    GravityNodeId cur = original_target;
    while (cur != GRAVITY_NODE_INVALID && path_hops < max_path_hops) {
        ++path_hops;
        path.push_back(EventPathEntry{cur, closed_root_for(cur)});

        /* If cur is slot-eligible inside a shadow host, walk assigned slot chain before host */
        const GravityNodeId slot = internal_find_slot_unchecked(doc, cur);
        if (slot != GRAVITY_NODE_INVALID) {
            GravityNodeId scur = slot;
            size_t slot_hops = 0U;
            while (scur != GRAVITY_NODE_INVALID && slot_hops < max_path_hops) {
                ++slot_hops;
                path.push_back(EventPathEntry{scur, closed_root_for(scur)});
                if (gravity_dom_node_kind(doc, scur) == GRAVITY_NODE_SHADOW_ROOT) {
                    break;
                }
                scur = gravity_dom_node_parent(doc, scur);
            }
        }

        if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_SHADOW_ROOT) {
            if (!event->composed && cur == origin_root) {
                break;
            }
            cur = gravity_dom_shadow_host(doc, cur);
        } else {
            cur = gravity_dom_node_parent(doc, cur);
        }
    }

    const GravityNodeId doc_root = gravity_document_root(doc);
    const bool has_window_target =
        (window_cb != nullptr && !path.empty() && path.back().item == doc_root && ev_type != "load");

    std::vector<GravityNodeId> visible_comp_path;
    auto update_event_views_for_node = [&](GravityNodeId current_target) {
        event->current_target = current_target;
        event->target = (current_target == GRAVITY_NODE_INVALID)
                            ? retarget_node(doc, original_target, doc_root)
                            : retarget_node(doc, original_target, current_target);
        if (original_related != GRAVITY_NODE_INVALID) {
            event->related_target = (current_target == GRAVITY_NODE_INVALID)
                                        ? retarget_node(doc, original_related, doc_root)
                                        : retarget_node(doc, original_related, current_target);
        }
        const GravityNodeId ct_root =
            (current_target == GRAVITY_NODE_INVALID) ? doc_root : root_of_tree(doc, current_target);
        visible_comp_path.clear();
        for (const EventPathEntry& pe : path) {
            if (pe.root_closed_tree != GRAVITY_NODE_INVALID &&
                !is_shadow_including_inclusive_ancestor(doc, pe.root_closed_tree, ct_root)) {
                continue;
            }
            visible_comp_path.push_back(pe.item);
        }
        event->composed_path = visible_comp_path.empty() ? nullptr : visible_comp_path.data();
        event->composed_path_len = visible_comp_path.size();
    };

    auto is_still_registered = [&](const gravity::dom_internal::EventListenerEntry& e) -> bool {
        for (const auto& cur_e : rt->listeners) {
            if (cur_e.target == e.target && cur_e.type == e.type && cur_e.fn == e.fn &&
                cur_e.user_ctx == e.user_ctx && cur_e.use_capture == e.use_capture) {
                return true;
            }
        }
        return false;
    };

    auto invoke_for_node = [&](GravityNodeId node, GravityEventPhase phase, bool match_capture_only,
                               bool any_capture) {
        update_event_views_for_node(node);
        const auto snapshot = rt->listeners;
        for (const auto& e : snapshot) {
            if (event->stop_immediate_propagation) break;
            if (e.signal != nullptr && e.signal->aborted) continue;
            if (e.target == node && e.type == ev_type && is_still_registered(e)) {
                if (any_capture || e.use_capture == match_capture_only) {
                    if (e.once) {
                        std::erase_if(rt->listeners, [&](const gravity::dom_internal::EventListenerEntry& cur_e) {
                            return cur_e.target == e.target && cur_e.type == e.type &&
                                   cur_e.fn == e.fn && cur_e.user_ctx == e.user_ctx &&
                                   cur_e.use_capture == e.use_capture;
                        });
                    }
                    const bool prev_def = event->default_prevented;
                    event->phase = phase;
                    event->in_passive_listener = e.passive;
                    e.fn(event, e.user_ctx);
                    event->in_passive_listener = false;
                    if (e.passive) {
                        event->default_prevented = prev_def;
                    }
                }
            }
        }
    };

    /* 0. Window capture before node tree traversal (path already frozen) */
    if (has_window_target && !event->propagation_stopped && !event->stop_immediate_propagation) {
        update_event_views_for_node(GRAVITY_NODE_INVALID);
        event->phase = GRAVITY_EVENT_CAPTURING;
        window_cb(GRAVITY_EVENT_CAPTURING, event, window_ctx);
    }

    /* 1. Capturing phase (outermost -> target capturing listeners) */
    for (size_t i = path.size();
         i >= 1U && !event->propagation_stopped && !event->stop_immediate_propagation; --i) {
        const GravityEventPhase ph = (i == 1U) ? GRAVITY_EVENT_AT_TARGET : GRAVITY_EVENT_CAPTURING;
        invoke_for_node(path[i - 1U].item, ph, true, false);
    }

    /* 2. At target (non-capturing listeners) */
    if (!path.empty() && !event->propagation_stopped && !event->stop_immediate_propagation) {
        invoke_for_node(path[0].item, GRAVITY_EVENT_AT_TARGET, false, false);
    }

    /* 3. Bubbling phase */
    if (event->bubbles && !event->propagation_stopped && !event->stop_immediate_propagation) {
        const bool is_form_scoped_ev = (ev_type == "submit" || ev_type == "reset");
        for (size_t i = 1U;
             i < path.size() && !event->propagation_stopped && !event->stop_immediate_propagation;
             ++i) {
            /* Match Blink HTMLFormElement::HandleLocalEvents & Gecko: a bubbling submit/reset
               event stops propagation upon reaching an ancestor HTML <form> before its local
               bubbling listeners run. */
            if (is_form_scoped_ev &&
                gravity_dom_node_kind(doc, path[i].item) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_namespace(doc, path[i].item) == GRAVITY_NS_HTML &&
                gravity_dom_node_local_name(doc, path[i].item) == GRAVITY_ATOM_FORM) {
                event->propagation_stopped = true;
                break;
            }
            invoke_for_node(path[i].item, GRAVITY_EVENT_BUBBLING, false, false);
        }
        if (has_window_target && !event->propagation_stopped && !event->stop_immediate_propagation) {
            update_event_views_for_node(GRAVITY_NODE_INVALID);
            event->phase = GRAVITY_EVENT_BUBBLING;
            window_cb(GRAVITY_EVENT_BUBBLING, event, window_ctx);
        }
    }

    event->propagation_stopped = false;
    event->stop_immediate_propagation = false;
    event->phase = GRAVITY_EVENT_NONE;
    event->current_target = GRAVITY_NODE_INVALID;
    event->target = original_target;
    event->related_target = original_related;
    event->composed_path = nullptr;
    event->composed_path_len = 0U;
    return !event->default_prevented;
}

void gravity_dom_event_stop_propagation(GravityDomEvent* event) {
    if (event != nullptr) event->propagation_stopped = true;
}

void gravity_dom_event_stop_immediate_propagation(GravityDomEvent* event) {
    if (event != nullptr) {
        event->propagation_stopped = true;
        event->stop_immediate_propagation = true;
    }
}

void gravity_dom_event_prevent_default(GravityDomEvent* event) {
    if (event != nullptr && event->cancelable && !event->in_passive_listener) {
        event->default_prevented = true;
    }
}

GravityAbortController* gravity_dom_abort_controller_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc = allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityAbortController), alignof(GravityAbortController));
    if (mem == nullptr) return nullptr;
    auto* ctrl = new (mem) GravityAbortController();
    ctrl->allocator = alloc;
    ctrl->signal.owner = ctrl;
    return ctrl;
}

void gravity_dom_abort_controller_destroy(GravityAbortController* controller) {
    if (controller == nullptr) return;
    for (GravityDocument* d : controller->signal.bound_docs) {
        if (d != nullptr) {
            auto* rt = gravity::dom_internal::get_or_init_runtime(d);
            if (rt != nullptr) {
                for (auto& e : rt->listeners) {
                    if (e.signal == &controller->signal) e.signal = nullptr;
                }
                std::erase(rt->bound_signals, &controller->signal);
            }
        }
    }
    const GravityAllocator* alloc = controller->allocator;
    controller->~GravityAbortController();
    gravity_free_aligned(alloc, controller, sizeof(GravityAbortController), alignof(GravityAbortController));
}

void gravity_dom_abort_controller_abort(GravityAbortController* controller) {
    if (controller == nullptr || controller->signal.aborted) return;
    controller->signal.aborted = true;
    for (GravityDocument* d : controller->signal.bound_docs) {
        gravity::dom_internal::unregister_abort_signal_listeners(d, &controller->signal);
    }
}

const GravityAbortSignal* gravity_dom_abort_controller_signal(const GravityAbortController* controller) {
    return controller != nullptr ? &controller->signal : nullptr;
}

bool gravity_dom_abort_signal_aborted(const GravityAbortSignal* signal) {
    return signal != nullptr && signal->aborted;
}

GravityMutationObserver* gravity_dom_mutation_observer_create(GravityDocument* doc) {
    return gravity_dom_mutation_observer_create_ex(doc, nullptr, nullptr);
}

GravityMutationObserver* gravity_dom_mutation_observer_create_ex(GravityDocument* doc,
                                                                 GravityMutationCallbackFn callback,
                                                                 void* user_ctx) {
    if (doc == nullptr) return nullptr;
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return nullptr;
    rt->doc = doc;
    const GravityAllocator* alloc = rt->allocator;
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityMutationObserver),
                                      alignof(GravityMutationObserver));
    if (mem == nullptr) return nullptr;
    auto* obs = new (mem) GravityMutationObserver();
    obs->doc = doc;
    obs->allocator = alloc;
    obs->callback = callback;
    obs->user_ctx = user_ctx;
    rt->observers.push_back(obs);
    return obs;
}

GravityDocument* gravity_dom_mutation_observer_document(const GravityMutationObserver* observer) {
    return (observer != nullptr && observer->alive) ? observer->doc : nullptr;
}

void gravity_dom_mutation_observer_destroy(GravityMutationObserver* observer) {
    if (observer == nullptr) return;
    if (observer->doc != nullptr) {
        if (auto* rt = gravity::dom_internal::get_or_init_runtime(observer->doc)) {
            std::erase(rt->observers, observer);
        }
    }
    const GravityAllocator* alloc = observer->allocator;
    observer->~GravityMutationObserver();
    gravity_free_aligned(alloc, observer, sizeof(GravityMutationObserver),
                         alignof(GravityMutationObserver));
}

void gravity_dom_mutation_observer_disconnect(GravityMutationObserver* observer) {
    if (observer == nullptr) return;
    observer->targets.clear();
    observer->queue.clear();
}

GravityStatus gravity_dom_mutation_observer_observe(GravityMutationObserver* observer,
                                                    GravityNodeId target,
                                                    GravityMutationObserverInit init) {
    if (observer == nullptr || target == GRAVITY_NODE_INVALID) return GRAVITY_ERR_INVALID_ARG;
    gravity::dom_internal::ObservedTarget ot{};
    ot.target = target;
    ot.child_list = init.child_list;
    ot.attributes = init.attributes || init.attribute_old_value || init.attribute_filter_count > 0U;
    ot.character_data = init.character_data || init.character_data_old_value;
    ot.subtree = init.subtree;
    ot.attribute_old_value = init.attribute_old_value;
    ot.character_data_old_value = init.character_data_old_value;
    if (init.attribute_filter != nullptr && init.attribute_filter_count > 0U) {
        for (size_t i = 0U; i < init.attribute_filter_count; ++i) {
            if (init.attribute_filter[i].data != nullptr && init.attribute_filter[i].length > 0U) {
                ot.attribute_filter.emplace_back(init.attribute_filter[i].data,
                                                 init.attribute_filter[i].length);
            }
        }
    }
    for (auto& t : observer->targets) {
        if (t.target == target) {
            t = std::move(ot);
            return GRAVITY_OK;
        }
    }
    observer->targets.push_back(std::move(ot));
    return GRAVITY_OK;
}

GravityStatus gravity_dom_mutation_observer_take_records(GravityMutationObserver* observer,
                                                         GravityMutationRecord** out_records,
                                                         size_t* out_count) {
    if (observer == nullptr || out_records == nullptr || out_count == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_records = nullptr;
    *out_count = 0U;
    if (observer->queue.empty()) return GRAVITY_OK;

    const size_t n = observer->queue.size();
    size_t total_node_slots = 0U;
    for (const auto& m : observer->queue) {
        total_node_slots += m.added_nodes.size() + m.removed_nodes.size();
    }
    const size_t recs_bytes = n * sizeof(GravityMutationRecord);
    const size_t total_bytes = recs_bytes + total_node_slots * sizeof(GravityNodeId);
    void* mem = gravity_alloc_aligned(observer->allocator, total_bytes,
                                      alignof(GravityMutationRecord));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    auto* recs = static_cast<GravityMutationRecord*>(mem);
    auto* id_pool = reinterpret_cast<GravityNodeId*>(static_cast<uint8_t*>(mem) + recs_bytes);
    size_t id_off = 0U;

    for (size_t i = 0U; i < n; ++i) {
        const auto& m = observer->queue[i];
        recs[i] = GravityMutationRecord{};
        recs[i].kind = m.kind;
        recs[i].target = m.target;
        recs[i].previous_sibling = m.previous_sibling;
        recs[i].next_sibling = m.next_sibling;
        recs[i].attribute_ns = m.attr_ns;
        if (!m.attr_name.empty()) {
            char* s = gravity_arena_strdup_n(
                observer->doc != nullptr ? gravity_document_arena(observer->doc) : nullptr,
                m.attr_name.data(), m.attr_name.size());
            if (s != nullptr) recs[i].attribute_name = GravityStrSpan{s, m.attr_name.size()};
        }
        if (m.has_old_val) {
            char* s = gravity_arena_strdup_n(
                observer->doc != nullptr ? gravity_document_arena(observer->doc) : nullptr,
                m.old_val.data(), m.old_val.size());
            if (s != nullptr) recs[i].old_value = GravityStrSpan{s, m.old_val.size()};
        }
        if (!m.added_nodes.empty()) {
            GravityNodeId* dst = id_pool + id_off;
            std::memcpy(dst, m.added_nodes.data(), m.added_nodes.size() * sizeof(GravityNodeId));
            recs[i].added_nodes = dst;
            recs[i].added_count = m.added_nodes.size();
            id_off += m.added_nodes.size();
        }
        if (!m.removed_nodes.empty()) {
            GravityNodeId* dst = id_pool + id_off;
            std::memcpy(dst, m.removed_nodes.data(), m.removed_nodes.size() * sizeof(GravityNodeId));
            recs[i].removed_nodes = dst;
            recs[i].removed_count = m.removed_nodes.size();
            id_off += m.removed_nodes.size();
        }
    }
    observer->queue.clear();
    *out_records = recs;
    *out_count = n;
    return GRAVITY_OK;
}

void gravity_dom_mutation_records_free(GravityMutationObserver* observer,
                                       GravityMutationRecord* records) {
    if (observer == nullptr || records == nullptr) return;
    gravity_free_aligned(observer->allocator, records, 0U, alignof(GravityMutationRecord));
}

void gravity_dom_flush_mutation_observers(GravityDocument* doc) {
    if (doc == nullptr) return;
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr || rt->observers.empty()) return;
    const std::vector<GravityMutationObserver*> obs_snapshot = rt->observers;
    for (GravityMutationObserver* obs : obs_snapshot) {
        if (obs == nullptr || !obs->alive || obs->callback == nullptr || obs->queue.empty()) {
            continue;
        }
        GravityMutationRecord* recs = nullptr;
        size_t count = 0U;
        if (gravity_dom_mutation_observer_take_records(obs, &recs, &count) == GRAVITY_OK &&
            count > 0U && recs != nullptr) {
            obs->callback(obs, recs, count, obs->user_ctx);
            gravity_dom_mutation_records_free(obs, recs);
        }
    }
}

GravityDomRange* gravity_dom_range_create(GravityDocument* doc) {
    if (doc == nullptr) return nullptr;
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return nullptr;
    rt->doc = doc;
    void* mem = gravity_alloc_aligned(rt->allocator, sizeof(GravityDomRange), alignof(GravityDomRange));
    if (mem == nullptr) return nullptr;
    auto* r = new (mem) GravityDomRange();
    r->doc = doc;
    r->allocator = rt->allocator;
    r->start_container = gravity_document_root(doc);
    r->end_container = gravity_document_root(doc);
    rt->ranges.push_back(r);
    return r;
}

void gravity_dom_range_destroy(GravityDomRange* range) {
    if (range == nullptr) return;
    if (range->doc != nullptr) {
        if (auto* rt = gravity::dom_internal::get_or_init_runtime(range->doc)) {
            std::erase(rt->ranges, range);
        }
    }
    const GravityAllocator* alloc = range->allocator;
    range->~GravityDomRange();
    gravity_free_aligned(alloc, range, sizeof(GravityDomRange), alignof(GravityDomRange));
}

GravityStatus gravity_dom_range_set_start(GravityDomRange* range, GravityNodeId node, size_t offset) {
    if (range == nullptr || range->doc == nullptr || node == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const size_t max_off = range_node_max_offset(range->doc, node);
    if (offset > max_off) return GRAVITY_ERR_INVALID_ARG;
    range->start_container = node;
    range->start_offset = offset;
    if (range->end_container == GRAVITY_NODE_INVALID ||
        compare_boundary_points_internal(range->doc, range->start_container, range->start_offset,
                                         range->end_container, range->end_offset) > 0) {
        range->end_container = node;
        range->end_offset = offset;
    }
    return GRAVITY_OK;
}

GravityStatus gravity_dom_range_set_end(GravityDomRange* range, GravityNodeId node, size_t offset) {
    if (range == nullptr || range->doc == nullptr || node == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const size_t max_off = range_node_max_offset(range->doc, node);
    if (offset > max_off) return GRAVITY_ERR_INVALID_ARG;
    range->end_container = node;
    range->end_offset = offset;
    if (range->start_container == GRAVITY_NODE_INVALID ||
        compare_boundary_points_internal(range->doc, range->end_container, range->end_offset,
                                         range->start_container, range->start_offset) < 0) {
        range->start_container = node;
        range->start_offset = offset;
    }
    return GRAVITY_OK;
}

void gravity_dom_range_collapse(GravityDomRange* range, bool to_start) {
    if (range == nullptr) return;
    if (to_start) {
        range->end_container = range->start_container;
        range->end_offset = range->start_offset;
    } else {
        range->start_container = range->end_container;
        range->start_offset = range->end_offset;
    }
}

GravityStatus gravity_dom_range_select_node_contents(GravityDomRange* range, GravityNodeId node) {
    if (range == nullptr || range->doc == nullptr || node == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    range->start_container = node;
    range->start_offset = 0U;
    range->end_container = node;
    range->end_offset = range_node_max_offset(range->doc, node);
    return GRAVITY_OK;
}

GravityStatus gravity_dom_range_compare_boundary_points(const GravityDomRange* range,
                                                        GravityRangeCompareHow how,
                                                        const GravityDomRange* source,
                                                        int32_t* out_cmp) {
    if (range == nullptr || source == nullptr || range->doc == nullptr ||
        range->doc != source->doc || out_cmp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityNodeId a_node = range->start_container;
    size_t a_off = range->start_offset;
    GravityNodeId b_node = source->start_container;
    size_t b_off = source->start_offset;
    if (how == GRAVITY_RANGE_START_TO_END) {
        b_node = source->end_container;
        b_off = source->end_offset;
    } else if (how == GRAVITY_RANGE_END_TO_START) {
        a_node = range->end_container;
        a_off = range->end_offset;
    } else if (how == GRAVITY_RANGE_END_TO_END) {
        a_node = range->end_container;
        a_off = range->end_offset;
        b_node = source->end_container;
        b_off = source->end_offset;
    }
    *out_cmp = compare_boundary_points_internal(range->doc, a_node, a_off, b_node, b_off);
    return GRAVITY_OK;
}

GravityStatus gravity_dom_range_delete_contents(GravityDomRange* range) {
    if (range == nullptr || range->doc == nullptr) return GRAVITY_ERR_INVALID_ARG;
    if (gravity_dom_range_collapsed(range)) return GRAVITY_OK;
    if (range->start_container == range->end_container) {
        const GravityNodeKind k = gravity_dom_node_kind(range->doc, range->start_container);
        if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT ||
            k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            return gravity_dom_character_data_delete(
                range->doc, range->start_container, range->start_offset,
                range->end_offset - range->start_offset);
        }
        std::vector<GravityNodeId> to_del;
        size_t idx = 0U;
        for (GravityNodeId c = gravity_dom_node_first_child(range->doc, range->start_container);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(range->doc, c), ++idx) {
            if (idx >= range->start_offset && idx < range->end_offset) {
                to_del.push_back(c);
            }
        }
        for (GravityNodeId c : to_del) {
            gravity_dom_remove_child(range->doc, c);
        }
        gravity_dom_range_collapse(range, true);
        return GRAVITY_OK;
    }
    GravityNodeId dummy_frag = GRAVITY_NODE_INVALID;
    return gravity_dom_range_extract_contents(range, &dummy_frag);
}

GravityStatus gravity_dom_range_extract_contents(GravityDomRange* range, GravityNodeId* out_fragment) {
    if (range == nullptr || range->doc == nullptr || out_fragment == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId frag = gravity_dom_create_fragment(range->doc);
    if (frag == GRAVITY_NODE_INVALID) return GRAVITY_ERR_OOM;
    *out_fragment = frag;
    if (gravity_dom_range_collapsed(range)) return GRAVITY_OK;

    if (range->start_container == range->end_container) {
        const GravityNodeKind k = gravity_dom_node_kind(range->doc, range->start_container);
        if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT ||
            k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            GravityOwnedBuffer sub{};
            const size_t cnt = range->end_offset - range->start_offset;
            const GravityStatus sst = gravity_dom_character_data_substring(
                range->doc, range->start_container, range->start_offset, cnt, nullptr, &sub);
            if (sst != GRAVITY_OK) return sst;
            const GravityNodeId tn = gravity_dom_create_text(
                range->doc, reinterpret_cast<const char*>(sub.data), sub.length);
            gravity_owned_buffer_free(&sub);
            if (tn == GRAVITY_NODE_INVALID) return GRAVITY_ERR_OOM;
            gravity_dom_append_child(range->doc, frag, tn);
            return gravity_dom_character_data_delete(
                range->doc, range->start_container, range->start_offset, cnt);
        }
        std::vector<GravityNodeId> to_move;
        size_t idx = 0U;
        for (GravityNodeId c = gravity_dom_node_first_child(range->doc, range->start_container);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(range->doc, c), ++idx) {
            if (idx >= range->start_offset && idx < range->end_offset) {
                to_move.push_back(c);
            }
        }
        for (GravityNodeId c : to_move) {
            gravity_dom_append_child(range->doc, frag, c);
        }
        gravity_dom_range_collapse(range, true);
        return GRAVITY_OK;
    }
    /* General cross-container extract: move full nodes strictly inside [start, end] */
    const GravityNodeId orig_start = range->start_container;
    const size_t orig_soff = range->start_offset;
    const GravityNodeKind sk = gravity_dom_node_kind(range->doc, orig_start);
    if (sk == GRAVITY_NODE_TEXT || sk == GRAVITY_NODE_COMMENT) {
        const size_t len = range_node_max_offset(range->doc, orig_start);
        if (orig_soff < len) {
            GravityOwnedBuffer sub{};
            gravity_dom_character_data_substring(range->doc, orig_start, orig_soff, len - orig_soff,
                                                 nullptr, &sub);
            const GravityNodeId tn = gravity_dom_create_text(
                range->doc, reinterpret_cast<const char*>(sub.data), sub.length);
            gravity_owned_buffer_free(&sub);
            if (tn != GRAVITY_NODE_INVALID) gravity_dom_append_child(range->doc, frag, tn);
            gravity_dom_character_data_delete(range->doc, orig_start, orig_soff, len - orig_soff);
        }
    }
    const GravityNodeKind ek = gravity_dom_node_kind(range->doc, range->end_container);
    if ((ek == GRAVITY_NODE_TEXT || ek == GRAVITY_NODE_COMMENT) && range->end_offset > 0U) {
        GravityOwnedBuffer sub{};
        gravity_dom_character_data_substring(range->doc, range->end_container, 0U, range->end_offset,
                                             nullptr, &sub);
        const GravityNodeId tn = gravity_dom_create_text(
            range->doc, reinterpret_cast<const char*>(sub.data), sub.length);
        gravity_owned_buffer_free(&sub);
        if (tn != GRAVITY_NODE_INVALID) gravity_dom_append_child(range->doc, frag, tn);
        gravity_dom_character_data_delete(range->doc, range->end_container, 0U, range->end_offset);
    }
    gravity_dom_range_collapse(range, true);
    return GRAVITY_OK;
}

GravityStatus gravity_dom_range_clone_contents(const GravityDomRange* range, GravityNodeId* out_fragment) {
    if (range == nullptr || range->doc == nullptr || out_fragment == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId frag = gravity_dom_create_fragment(range->doc);
    if (frag == GRAVITY_NODE_INVALID) return GRAVITY_ERR_OOM;
    *out_fragment = frag;
    if (gravity_dom_range_collapsed(range)) return GRAVITY_OK;

    if (range->start_container == range->end_container) {
        const GravityNodeKind k = gravity_dom_node_kind(range->doc, range->start_container);
        if (k == GRAVITY_NODE_TEXT || k == GRAVITY_NODE_COMMENT ||
            k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            GravityOwnedBuffer sub{};
            const GravityStatus sst = gravity_dom_character_data_substring(
                range->doc, range->start_container, range->start_offset,
                range->end_offset - range->start_offset, nullptr, &sub);
            if (sst != GRAVITY_OK) return sst;
            const GravityNodeId tn = gravity_dom_create_text(
                range->doc, reinterpret_cast<const char*>(sub.data), sub.length);
            gravity_owned_buffer_free(&sub);
            if (tn == GRAVITY_NODE_INVALID) return GRAVITY_ERR_OOM;
            return gravity_dom_append_child(range->doc, frag, tn);
        }
        size_t idx = 0U;
        for (GravityNodeId c = gravity_dom_node_first_child(range->doc, range->start_container);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(range->doc, c), ++idx) {
            if (idx >= range->start_offset && idx < range->end_offset) {
                GravityNodeId cl = GRAVITY_NODE_INVALID;
                const GravityStatus cst = gravity_dom_clone_node(range->doc, c, true, &cl);
                if (cst != GRAVITY_OK) return cst;
                gravity_dom_append_child(range->doc, frag, cl);
            }
        }
    }
    return GRAVITY_OK;
}

GravityStatus gravity_dom_range_insert_node(GravityDomRange* range, GravityNodeId node) {
    if (range == nullptr || range->doc == nullptr || node == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeKind sk = gravity_dom_node_kind(range->doc, range->start_container);
    if (sk == GRAVITY_NODE_TEXT) {
        const GravityNodeId parent = gravity_dom_node_parent(range->doc, range->start_container);
        if (parent == GRAVITY_NODE_INVALID) return GRAVITY_ERR_INVALID_STATE;
        const GravityStrSpan sp = gravity_dom_node_text(range->doc, range->start_container);
        const size_t tail_len = sp.length - range->start_offset;
        const GravityNodeId ref_after = gravity_dom_node_next_sibling(range->doc, range->start_container);
        if (tail_len > 0U && range->start_offset < sp.length) {
            const GravityNodeId tail = gravity_dom_create_text(
                range->doc, sp.data + range->start_offset, tail_len);
            if (tail == GRAVITY_NODE_INVALID) return GRAVITY_ERR_OOM;
            gravity_dom_character_data_delete(
                range->doc, range->start_container, range->start_offset, tail_len);
            gravity_dom_insert_before(range->doc, parent, tail, ref_after);
            return gravity_dom_insert_before(range->doc, parent, node, tail);
        }
        return gravity_dom_insert_before(range->doc, parent, node, ref_after);
    }
    GravityNodeId ref = GRAVITY_NODE_INVALID;
    size_t idx = 0U;
    for (GravityNodeId c = gravity_dom_node_first_child(range->doc, range->start_container);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_next_sibling(range->doc, c), ++idx) {
        if (idx == range->start_offset) {
            ref = c;
            break;
        }
    }
    return gravity_dom_insert_before(range->doc, range->start_container, node, ref);
}

GravityNodeId gravity_dom_range_start_container(const GravityDomRange* range) {
    return range != nullptr ? range->start_container : GRAVITY_NODE_INVALID;
}

size_t gravity_dom_range_start_offset(const GravityDomRange* range) {
    return range != nullptr ? range->start_offset : 0U;
}

GravityNodeId gravity_dom_range_end_container(const GravityDomRange* range) {
    return range != nullptr ? range->end_container : GRAVITY_NODE_INVALID;
}

size_t gravity_dom_range_end_offset(const GravityDomRange* range) {
    return range != nullptr ? range->end_offset : 0U;
}

bool gravity_dom_range_collapsed(const GravityDomRange* range) {
    if (range == nullptr) return true;
    return range->start_container == range->end_container &&
           range->start_offset == range->end_offset;
}

GravityDomNodeList* gravity_dom_child_nodes_live(GravityDocument* doc, GravityNodeId parent) {
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID) return nullptr;
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return nullptr;
    rt->doc = doc;
    void* mem = gravity_alloc_aligned(rt->allocator, sizeof(GravityDomNodeList), alignof(GravityDomNodeList));
    if (mem == nullptr) return nullptr;
    auto* nl = new (mem) GravityDomNodeList();
    nl->doc = doc;
    nl->allocator = rt->allocator;
    nl->anchor = parent;
    nl->by_tag_name = false;
    rt->node_lists.push_back(nl);
    return nl;
}

GravityDomNodeList* gravity_dom_get_elements_by_tag_name_live(GravityDocument* doc,
                                                              GravityNodeId root,
                                                              const char* tag_name,
                                                              size_t len) {
    if (doc == nullptr || tag_name == nullptr) return nullptr;
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return nullptr;
    rt->doc = doc;
    void* mem = gravity_alloc_aligned(rt->allocator, sizeof(GravityDomNodeList), alignof(GravityDomNodeList));
    if (mem == nullptr) return nullptr;
    auto* nl = new (mem) GravityDomNodeList();
    nl->doc = doc;
    nl->allocator = rt->allocator;
    nl->anchor = (root != GRAVITY_NODE_INVALID) ? root : gravity_document_root(doc);
    nl->by_tag_name = true;
    nl->match_all_tags = (len == 1U && tag_name[0] == '*');
    for (size_t i = 0U; i < len; ++i) {
        const char ch = tag_name[i];
        nl->tag_lower.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch);
    }
    rt->node_lists.push_back(nl);
    return nl;
}

static void refresh_node_list_cache(const GravityDomNodeList* list) {
    if (list == nullptr || list->doc == nullptr) return;
    const uint64_t ver = gravity::dom_internal::document_mutation_version(list->doc);
    if (list->cached_version == ver) return;
    list->cached_version = ver;
    list->cache.clear();
    if (!list->by_tag_name) {
        for (GravityNodeId c = gravity_dom_node_first_child(list->doc, list->anchor);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(list->doc, c)) {
            list->cache.push_back(c);
        }
        return;
    }
    std::vector<GravityNodeId> stack;
    for (GravityNodeId c = gravity_dom_node_last_child(list->doc, list->anchor);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_prev_sibling(list->doc, c)) {
        stack.push_back(c);
    }
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        if (gravity_dom_node_kind(list->doc, cur) == GRAVITY_NODE_ELEMENT) {
            if (list->match_all_tags) {
                list->cache.push_back(cur);
            } else {
                const GravityStrSpan tn = gravity_dom_node_tag_name(list->doc, cur);
                if (gravity_str_eq_ascii_ci(tn, GravityStrSpan{list->tag_lower.data(),
                                                               list->tag_lower.size()})) {
                    list->cache.push_back(cur);
                }
            }
            for (GravityNodeId c = gravity_dom_node_last_child(list->doc, cur);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_prev_sibling(list->doc, c)) {
                stack.push_back(c);
            }
        }
    }
}

size_t gravity_dom_node_list_length(const GravityDomNodeList* list) {
    if (list == nullptr || list->doc == nullptr) return 0U;
    refresh_node_list_cache(list);
    return list->cache.size();
}

GravityNodeId gravity_dom_node_list_item(const GravityDomNodeList* list, size_t index) {
    if (list == nullptr || list->doc == nullptr) return GRAVITY_NODE_INVALID;
    refresh_node_list_cache(list);
    return (index < list->cache.size()) ? list->cache[index] : GRAVITY_NODE_INVALID;
}

void gravity_dom_node_list_destroy(GravityDomNodeList* list) {
    if (list == nullptr) return;
    if (list->doc != nullptr) {
        if (auto* rt = gravity::dom_internal::get_or_init_runtime(list->doc)) {
            std::erase(rt->node_lists, list);
        }
    }
    const GravityAllocator* alloc = list->allocator;
    list->~GravityDomNodeList();
    gravity_free_aligned(alloc, list, sizeof(GravityDomNodeList), alignof(GravityDomNodeList));
}

} /* extern "C" */
