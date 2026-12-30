#include "gravity/script/script.h"

#include <new>
#include <string>
#include <vector>

struct QueuedScript {
    std::string source;
    std::string url;
    bool is_module = false;
    GravityNodeId script_node = GRAVITY_NODE_INVALID;
};

struct GravityScriptCoordinator {
    const GravityAllocator* allocator = nullptr;
    GravityScriptRuntimePort runtime{};
    GravityScriptHostCallbacks host{};
    void* vm = nullptr;
    std::vector<QueuedScript> deferred_queue;
    std::vector<QueuedScript> async_queue;
    size_t executed_count = 0U;
};

namespace {
GravityStatus execute_script_entry(GravityScriptCoordinator* coord, const QueuedScript& q) {
    if (coord->vm == nullptr) return GRAVITY_OK;
    const GravityNodeId prev_script =
        (coord->host.get_current_script != nullptr)
            ? coord->host.get_current_script(coord->host.host_ctx)
            : GRAVITY_NODE_INVALID;
    const bool bind_current_script =
        (coord->host.set_current_script != nullptr && q.script_node != GRAVITY_NODE_INVALID);
    if (bind_current_script) {
        /* WHATWG HTML §4.12.1.1: module scripts expose document.currentScript === null. */
        coord->host.set_current_script(
            q.is_module ? GRAVITY_NODE_INVALID : q.script_node, coord->host.host_ctx);
    }
    GravityStatus st = GRAVITY_OK;
    if (q.is_module && coord->runtime.eval_module != nullptr) {
        st = coord->runtime.eval_module(
            coord->vm, q.source.data(), q.source.size(),
            q.url.empty() ? nullptr : q.url.c_str(), coord->runtime.port_ctx);
        if (st == GRAVITY_OK) ++coord->executed_count;
    } else if (coord->runtime.eval_script != nullptr) {
        st = coord->runtime.eval_script(
            coord->vm, q.source.data(), q.source.size(),
            q.url.empty() ? nullptr : q.url.c_str(), coord->runtime.port_ctx);
        if (st == GRAVITY_OK) ++coord->executed_count;
    }
    if (bind_current_script) {
        coord->host.set_current_script(prev_script, coord->host.host_ctx);
    }
    return st;
}
} /* namespace */

extern "C" {

GravityStatus gravity_script_coordinator_create(const GravityScriptRuntimePort* runtime_port,
                                                const GravityScriptHostCallbacks* host_callbacks,
                                                const GravityAllocator* allocator,
                                                GravityScriptCoordinator** out_coord) {
    if (out_coord == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_coord = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityScriptCoordinator),
                                      alignof(GravityScriptCoordinator));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* coord = new (mem) GravityScriptCoordinator();
    coord->allocator = alloc;
    if (runtime_port != nullptr) coord->runtime = *runtime_port;
    if (host_callbacks != nullptr) coord->host = *host_callbacks;
    if (coord->runtime.create_vm != nullptr) {
        coord->vm = coord->runtime.create_vm(&coord->host, coord->runtime.port_ctx);
    }
    *out_coord = coord;
    return GRAVITY_OK;
}

void gravity_script_coordinator_destroy(GravityScriptCoordinator* coord) {
    if (coord == nullptr) return;
    if (coord->vm != nullptr && coord->runtime.destroy_vm != nullptr) {
        coord->runtime.destroy_vm(coord->vm, coord->runtime.port_ctx);
    }
    const GravityAllocator* alloc = coord->allocator;
    coord->~GravityScriptCoordinator();
    gravity_free_aligned(alloc, coord, sizeof(GravityScriptCoordinator),
                         alignof(GravityScriptCoordinator));
}

GravityStatus gravity_script_execute_typed(GravityScriptCoordinator* coord,
                                           const char* source_utf8,
                                           size_t source_len,
                                           const char* source_url,
                                           bool is_defer,
                                           bool is_async,
                                           bool is_module) {
    if (coord == nullptr || (source_utf8 == nullptr && source_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityNodeId cur_sn =
        (coord->host.get_current_script != nullptr)
            ? coord->host.get_current_script(coord->host.host_ctx)
            : GRAVITY_NODE_INVALID;
    QueuedScript qs{
        std::string(source_utf8 != nullptr ? source_utf8 : "", source_len),
        source_url != nullptr ? std::string(source_url) : std::string{},
        is_module,
        cur_sn};
    if (is_async && !is_defer) {
        coord->async_queue.push_back(std::move(qs));
        return GRAVITY_OK;
    }
    if (is_defer || is_module) {
        coord->deferred_queue.push_back(std::move(qs));
        return GRAVITY_OK;
    }
    return execute_script_entry(coord, qs);
}

GravityStatus gravity_script_execute_inline_or_queue(GravityScriptCoordinator* coord,
                                                     const char* source_utf8,
                                                     size_t source_len,
                                                     const char* source_url,
                                                     bool is_defer,
                                                     bool is_async) {
    return gravity_script_execute_typed(
        coord, source_utf8, source_len, source_url, is_defer, is_async, false);
}

GravityStatus gravity_script_flush_async_queue(GravityScriptCoordinator* coord) {
    if (coord == nullptr) return GRAVITY_ERR_INVALID_ARG;
    std::vector<QueuedScript> batch = std::move(coord->async_queue);
    coord->async_queue.clear();
    GravityStatus first_err = GRAVITY_OK;
    for (const QueuedScript& q : batch) {
        const GravityStatus st = execute_script_entry(coord, q);
        if (st != GRAVITY_OK && first_err == GRAVITY_OK) first_err = st;
    }
    return first_err;
}

GravityStatus gravity_script_flush_deferred_and_dom_ready(GravityScriptCoordinator* coord,
                                                          GravityDocument* doc) {
    if (coord == nullptr) return GRAVITY_ERR_INVALID_ARG;
    std::vector<QueuedScript> batch = std::move(coord->deferred_queue);
    coord->deferred_queue.clear();
    GravityStatus first_err = GRAVITY_OK;
    for (const QueuedScript& q : batch) {
        const GravityStatus st = execute_script_entry(coord, q);
        if (st != GRAVITY_OK && first_err == GRAVITY_OK) first_err = st;
    }

    if (coord->runtime.dispatch_event != nullptr && coord->vm != nullptr && doc != nullptr) {
        const GravityNodeId target = gravity_document_root(doc);
        const GravityStatus ev_st = coord->runtime.dispatch_event(
            coord->vm, "DOMContentLoaded", target, coord->runtime.port_ctx);
        if (ev_st != GRAVITY_OK) return ev_st;
    }
    return first_err;
}

GravityStatus gravity_script_dispatch_dom_event(GravityScriptCoordinator* coord,
                                                const char* event_name,
                                                GravityNodeId target) {
    if (coord == nullptr || event_name == nullptr) return GRAVITY_ERR_INVALID_ARG;
    if (coord->runtime.dispatch_window_event == nullptr || coord->vm == nullptr) return GRAVITY_OK;
    return coord->runtime.dispatch_window_event(
        coord->vm, event_name, target, coord->runtime.port_ctx);
}

void gravity_script_invoke_callback(GravityScriptCoordinator* coord,
                                    uint32_t callback_id,
                                    double arg0) {
    if (coord == nullptr || coord->vm == nullptr || coord->runtime.invoke_callback == nullptr) {
        return;
    }
    coord->runtime.invoke_callback(coord->vm, callback_id, arg0, coord->runtime.port_ctx);
}

void gravity_script_resolve_fetch(GravityScriptCoordinator* coord,
                                  uint32_t callback_id,
                                  GravityStatus status,
                                  uint16_t http_status,
                                  const uint8_t* body,
                                  size_t body_len) {
    if (coord == nullptr || coord->vm == nullptr || coord->runtime.resolve_fetch == nullptr) {
        return;
    }
    coord->runtime.resolve_fetch(
        coord->vm, callback_id, status, http_status, body, body_len, coord->runtime.port_ctx);
}

void gravity_script_pump_microtasks(GravityScriptCoordinator* coord) {
    if (coord == nullptr || coord->vm == nullptr || coord->runtime.pump_microtasks == nullptr) {
        return;
    }
    coord->runtime.pump_microtasks(coord->vm, coord->runtime.port_ctx);
}

void gravity_script_notify_layout_observers(GravityScriptCoordinator* coord) {
    if (coord == nullptr || coord->vm == nullptr ||
        coord->runtime.notify_layout_observers == nullptr) {
        return;
    }
    coord->runtime.notify_layout_observers(coord->vm, coord->runtime.port_ctx);
}

void gravity_script_dispatch_message(GravityScriptCoordinator* coord,
                                     uint32_t channel_kind,
                                     uint32_t worker_id,
                                     const char* msg_json,
                                     size_t msg_len,
                                     const char* origin_utf8,
                                     size_t origin_len) {
    if (coord == nullptr || coord->vm == nullptr || coord->runtime.dispatch_message == nullptr) {
        return;
    }
    coord->runtime.dispatch_message(coord->vm, channel_kind, worker_id, msg_json, msg_len,
                                    origin_utf8, origin_len, coord->runtime.port_ctx);
}

void gravity_script_upgrade_custom_element(GravityScriptCoordinator* coord,
                                           GravityDocument* doc,
                                           GravityNodeId node) {
    if (coord == nullptr || coord->vm == nullptr ||
        coord->runtime.upgrade_custom_element == nullptr ||
        doc == nullptr || node == GRAVITY_NODE_INVALID) {
        return;
    }
    coord->runtime.upgrade_custom_element(coord->vm, doc, node, coord->runtime.port_ctx);
}

size_t gravity_script_pending_async_count(const GravityScriptCoordinator* coord) {
    return coord != nullptr ? coord->async_queue.size() : 0U;
}

size_t gravity_script_executed_count(const GravityScriptCoordinator* coord) {
    return coord != nullptr ? coord->executed_count : 0U;
}

} /* extern "C" */
