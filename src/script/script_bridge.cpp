#include "gravity/script/script.h"

#include <new>
#include <string>
#include <vector>

struct QueuedScript {
    std::string source;
    std::string url;
};

struct GravityScriptCoordinator {
    const GravityAllocator* allocator = nullptr;
    GravityScriptRuntimePort runtime{};
    GravityScriptHostCallbacks host{};
    void* vm = nullptr;
    std::vector<QueuedScript> deferred_queue;
    size_t executed_count = 0U;
};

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

GravityStatus gravity_script_execute_inline_or_queue(GravityScriptCoordinator* coord,
                                                     const char* source_utf8,
                                                     size_t source_len,
                                                     const char* source_url,
                                                     bool is_defer,
                                                     bool is_async) {
    if (coord == nullptr || (source_utf8 == nullptr && source_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    (void)is_async;
    if (is_defer) {
        coord->deferred_queue.push_back(QueuedScript{
            std::string(source_utf8 != nullptr ? source_utf8 : "", source_len),
            source_url != nullptr ? std::string(source_url) : std::string{}});
        return GRAVITY_OK;
    }
    if (coord->runtime.eval_script == nullptr || coord->vm == nullptr) {
        return GRAVITY_OK;
    }
    const GravityStatus st = coord->runtime.eval_script(
        coord->vm, source_utf8, source_len, source_url, coord->runtime.port_ctx);
    if (st == GRAVITY_OK) ++coord->executed_count;
    return st;
}

GravityStatus gravity_script_flush_deferred_and_dom_ready(GravityScriptCoordinator* coord,
                                                          GravityDocument* doc) {
    if (coord == nullptr) return GRAVITY_ERR_INVALID_ARG;
    if (coord->runtime.eval_script != nullptr && coord->vm != nullptr) {
        for (const QueuedScript& q : coord->deferred_queue) {
            const GravityStatus st = coord->runtime.eval_script(
                coord->vm, q.source.data(), q.source.size(),
                q.url.empty() ? nullptr : q.url.c_str(), coord->runtime.port_ctx);
            if (st != GRAVITY_OK) return st;
            ++coord->executed_count;
        }
    }
    coord->deferred_queue.clear();

    if (coord->runtime.dispatch_event != nullptr && coord->vm != nullptr && doc != nullptr) {
        const GravityNodeId doc_elem = gravity_document_element(doc);
        const GravityNodeId target =
            (doc_elem != GRAVITY_NODE_INVALID) ? doc_elem : gravity_document_root(doc);
        return coord->runtime.dispatch_event(coord->vm, "DOMContentLoaded", target,
                                             coord->runtime.port_ctx);
    }
    return GRAVITY_OK;
}

size_t gravity_script_executed_count(const GravityScriptCoordinator* coord) {
    return coord != nullptr ? coord->executed_count : 0U;
}

} /* extern "C" */
