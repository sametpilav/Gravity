#include "dom_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::dom_internal {

struct EventListenerEntry {
    GravityNodeId target = GRAVITY_NODE_INVALID;
    std::string type;
    GravityEventListenerFn fn = nullptr;
    void* user_ctx = nullptr;
    bool use_capture = false;
};

struct ObservedTarget {
    GravityNodeId target = GRAVITY_NODE_INVALID;
    GravityMutationObserverInit init{};
};

struct StoredMutation {
    GravityMutationKind kind = GRAVITY_MUTATION_CHILD_LIST;
    GravityNodeId target = GRAVITY_NODE_INVALID;
    std::string attr_name;
    std::string old_val;
};

} /* namespace gravity::dom_internal */

struct GravityMutationObserver {
    GravityDocument* doc = nullptr;
    const GravityAllocator* allocator = nullptr;
    std::vector<gravity::dom_internal::ObservedTarget> targets;
    std::vector<gravity::dom_internal::StoredMutation> queue;
    bool alive = true;
};

namespace gravity::dom_internal {

struct DomRuntimeState {
    const GravityAllocator* allocator = nullptr;
    std::vector<EventListenerEntry> listeners;
    std::vector<GravityMutationObserver*> observers;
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
    state->~DomRuntimeState();
    gravity_free_aligned(alloc, state, sizeof(DomRuntimeState), alignof(DomRuntimeState));
}

void notify_mutation(GravityDocument* doc,
                     DomRuntimeState* state,
                     GravityNodeId target,
                     GravityMutationKind kind,
                     const char* attr_name,
                     size_t attr_len,
                     const char* old_val,
                     size_t old_len) {
    if (doc == nullptr || state == nullptr || state->observers.empty()) return;
    for (GravityMutationObserver* obs : state->observers) {
        if (obs == nullptr || !obs->alive) continue;
        bool matched = false;
        for (const ObservedTarget& ot : obs->targets) {
            const bool kind_ok =
                (kind == GRAVITY_MUTATION_CHILD_LIST && ot.init.child_list) ||
                (kind == GRAVITY_MUTATION_ATTRIBUTES && ot.init.attributes) ||
                (kind == GRAVITY_MUTATION_CHARACTER_DATA && ot.init.character_data);
            if (!kind_ok) continue;
            if (ot.target == target) {
                matched = true;
                break;
            }
            if (ot.init.subtree) {
                for (GravityNodeId p = gravity_dom_node_parent(doc, target);
                     p != GRAVITY_NODE_INVALID;
                     p = gravity_dom_node_parent(doc, p)) {
                    if (p == ot.target) {
                        matched = true;
                        break;
                    }
                }
                if (matched) break;
            }
        }
        if (matched) {
            StoredMutation m;
            m.kind = kind;
            m.target = target;
            if (attr_name != nullptr && attr_len > 0U) m.attr_name.assign(attr_name, attr_len);
            if (old_val != nullptr && old_len > 0U) m.old_val.assign(old_val, old_len);
            obs->queue.push_back(std::move(m));
        }
    }
}

DomRuntimeState* get_or_init_runtime(GravityDocument* doc);

} /* namespace gravity::dom_internal */

extern "C" {

GravityStatus gravity_dom_add_event_listener(GravityDocument* doc,
                                             GravityNodeId target,
                                             const char* type,
                                             size_t type_len,
                                             GravityEventListenerFn listener,
                                             void* user_ctx,
                                             bool use_capture) {
    if (doc == nullptr || target == GRAVITY_NODE_INVALID || type == nullptr || type_len == 0U ||
        listener == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return GRAVITY_ERR_OOM;
    const std::string_view tsv(type, type_len);
    for (const auto& e : rt->listeners) {
        if (e.target == target && e.type == tsv && e.fn == listener && e.user_ctx == user_ctx &&
            e.use_capture == use_capture) {
            return GRAVITY_OK;
        }
    }
    rt->listeners.push_back(
        gravity::dom_internal::EventListenerEntry{target, std::string(tsv), listener, user_ctx, use_capture});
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
    if (doc == nullptr || target == GRAVITY_NODE_INVALID || event == nullptr ||
        event->type == nullptr || event->type_len == 0U) {
        return true;
    }
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return !event->default_prevented;

    event->target = target;
    event->propagation_stopped = false;
    event->default_prevented = false;
    const std::string_view ev_type(event->type, event->type_len);

    /* Build ancestor chain from target up to root */
    std::vector<GravityNodeId> chain;
    for (GravityNodeId p = gravity_dom_node_parent(doc, target);
         p != GRAVITY_NODE_INVALID;
         p = gravity_dom_node_parent(doc, p)) {
        chain.push_back(p);
    }

    auto invoke_for_node = [&](GravityNodeId node, GravityEventPhase phase, bool match_capture_only,
                               bool any_capture) {
        const auto snapshot = rt->listeners; /* Safe if listener mutates listeners */
        for (const auto& e : snapshot) {
            if (event->propagation_stopped) break;
            if (e.target == node && e.type == ev_type) {
                if (any_capture || e.use_capture == match_capture_only) {
                    event->current_target = node;
                    event->phase = phase;
                    e.fn(event, e.user_ctx);
                }
            }
        }
    };

    /* 1. Capturing phase: root down to target's parent */
    for (size_t i = chain.size(); i > 0U && !event->propagation_stopped; --i) {
        invoke_for_node(chain[i - 1U], GRAVITY_EVENT_CAPTURING, true, false);
    }

    /* 2. At target */
    if (!event->propagation_stopped) {
        invoke_for_node(target, GRAVITY_EVENT_AT_TARGET, false, true);
    }

    /* 3. Bubbling phase: parent up to root */
    if (event->bubbles && !event->propagation_stopped) {
        for (const GravityNodeId anc : chain) {
            if (event->propagation_stopped) break;
            invoke_for_node(anc, GRAVITY_EVENT_BUBBLING, false, false);
        }
    }

    event->phase = GRAVITY_EVENT_NONE;
    event->current_target = GRAVITY_NODE_INVALID;
    return !event->default_prevented;
}

GravityMutationObserver* gravity_dom_mutation_observer_create(GravityDocument* doc) {
    if (doc == nullptr) return nullptr;
    auto* rt = gravity::dom_internal::get_or_init_runtime(doc);
    if (rt == nullptr) return nullptr;
    const GravityAllocator* alloc = rt->allocator;
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityMutationObserver),
                                      alignof(GravityMutationObserver));
    if (mem == nullptr) return nullptr;
    auto* obs = new (mem) GravityMutationObserver();
    obs->doc = doc;
    obs->allocator = alloc;
    rt->observers.push_back(obs);
    return obs;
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

GravityStatus gravity_dom_mutation_observer_observe(GravityMutationObserver* observer,
                                                    GravityNodeId target,
                                                    GravityMutationObserverInit init) {
    if (observer == nullptr || target == GRAVITY_NODE_INVALID) return GRAVITY_ERR_INVALID_ARG;
    for (auto& t : observer->targets) {
        if (t.target == target) {
            t.init = init;
            return GRAVITY_OK;
        }
    }
    observer->targets.push_back(gravity::dom_internal::ObservedTarget{target, init});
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
    void* mem = gravity_alloc_aligned(observer->allocator, n * sizeof(GravityMutationRecord),
                                      alignof(GravityMutationRecord));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    auto* recs = static_cast<GravityMutationRecord*>(mem);

    for (size_t i = 0U; i < n; ++i) {
        const auto& m = observer->queue[i];
        recs[i].kind = m.kind;
        recs[i].target = m.target;
        recs[i].attribute_name = GravityStrSpan{};
        recs[i].old_value = GravityStrSpan{};
        if (!m.attr_name.empty()) {
            char* s = gravity_arena_strdup_n(
                observer->doc != nullptr ? gravity_document_arena(observer->doc) : nullptr,
                m.attr_name.data(), m.attr_name.size());
            if (s != nullptr) recs[i].attribute_name = GravityStrSpan{s, m.attr_name.size()};
        }
        if (!m.old_val.empty()) {
            char* s = gravity_arena_strdup_n(
                observer->doc != nullptr ? gravity_document_arena(observer->doc) : nullptr,
                m.old_val.data(), m.old_val.size());
            if (s != nullptr) recs[i].old_value = GravityStrSpan{s, m.old_val.size()};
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

} /* extern "C" */
