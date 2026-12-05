#include "gravity/adapters/reference_ports.h"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr float kDefaultAdvanceRatio = 0.6F;
constexpr float kDefaultAscentRatio = 0.8F;
constexpr float kDefaultDescentRatio = 0.2F;

void* counting_alloc(size_t size, size_t alignment, void* ctx) {
    auto* s = static_cast<GravityCountingAllocatorState*>(ctx);
    if (s == nullptr || s->upstream == nullptr) {
        return nullptr;
    }
    size_t next_live = 0U;
    if (!gravity_checked_add_size(s->live_bytes, size, &next_live)) {
        ++s->rejected_alloc_count;
        return nullptr;
    }
    if (s->max_bytes_limit > 0U && next_live > s->max_bytes_limit) {
        ++s->rejected_alloc_count;
        return nullptr;
    }
    void* p = s->upstream->alloc(size, alignment, s->upstream->user_ctx);
    if (p == nullptr) {
        ++s->rejected_alloc_count;
        return nullptr;
    }
    ++s->alloc_count;
    s->live_bytes = next_live;
    if (s->live_bytes > s->peak_bytes) {
        s->peak_bytes = s->live_bytes;
    }
    return p;
}

void* counting_realloc(void* ptr, size_t old_size, size_t new_size, size_t alignment, void* ctx) {
    auto* s = static_cast<GravityCountingAllocatorState*>(ctx);
    if (s == nullptr || s->upstream == nullptr) {
        return nullptr;
    }
    const size_t base_live = s->live_bytes >= old_size ? (s->live_bytes - old_size) : 0U;
    size_t next_live = 0U;
    if (!gravity_checked_add_size(base_live, new_size, &next_live)) {
        ++s->rejected_alloc_count;
        return nullptr;
    }
    if (s->max_bytes_limit > 0U && next_live > s->max_bytes_limit) {
        ++s->rejected_alloc_count;
        return nullptr;
    }
    void* p = nullptr;
    if (s->upstream->realloc != nullptr) {
        p = s->upstream->realloc(ptr, old_size, new_size, alignment, s->upstream->user_ctx);
    } else {
        p = s->upstream->alloc(new_size, alignment, s->upstream->user_ctx);
        if (p != nullptr && ptr != nullptr) {
            const size_t copy_bytes = old_size < new_size ? old_size : new_size;
            if (copy_bytes > 0U) {
                std::memcpy(p, ptr, copy_bytes);
            }
            s->upstream->free(ptr, old_size, alignment, s->upstream->user_ctx);
        }
    }
    if (p == nullptr) {
        ++s->rejected_alloc_count;
        return nullptr;
    }
    ++s->realloc_count;
    s->live_bytes = next_live;
    if (s->live_bytes > s->peak_bytes) {
        s->peak_bytes = s->live_bytes;
    }
    return p;
}

void counting_free(void* ptr, size_t size, size_t alignment, void* ctx) {
    auto* s = static_cast<GravityCountingAllocatorState*>(ctx);
    if (s == nullptr || s->upstream == nullptr || ptr == nullptr) {
        return;
    }
    ++s->free_count;
    s->live_bytes = s->live_bytes >= size ? (s->live_bytes - size) : 0U;
    s->upstream->free(ptr, size, alignment, s->upstream->user_ctx);
}

size_t count_utf8_codepoints(const char* utf8, size_t len) noexcept {
    if (utf8 == nullptr || len == 0U) {
        return 0U;
    }
    size_t count = 0U;
    for (size_t i = 0U; i < len; ++i) {
        const uint8_t b = static_cast<uint8_t>(utf8[i]);
        if ((b & 0xC0U) != 0x80U) {
            ++count;
        }
    }
    return count;
}

GravityTextMetrics fixed_measure_text(const char* utf8,
                                      size_t len,
                                      float font_size_px,
                                      uint16_t font_weight,
                                      void* user_ctx) {
    (void)font_weight;
    const auto* s = static_cast<const GravityFixedTextPortState*>(user_ctx);
    const float adv_r = s != nullptr ? s->advance_em_ratio : kDefaultAdvanceRatio;
    const float asc_r = s != nullptr ? s->ascent_em_ratio : kDefaultAscentRatio;
    const float desc_r = s != nullptr ? s->descent_em_ratio : kDefaultDescentRatio;
    const size_t cps = count_utf8_codepoints(utf8, len);
    return GravityTextMetrics{
        static_cast<float>(cps) * font_size_px * adv_r,
        font_size_px * asc_r,
        font_size_px * desc_r,
    };
}

void release_static_response(GravityTransportResponse* resp, void* user_ctx) {
    auto* alloc = static_cast<const GravityAllocator*>(user_ctx);
    if (resp == nullptr) {
        return;
    }
    if (alloc == nullptr) {
        alloc = gravity_default_allocator();
    }
    if (resp->headers != nullptr) {
        gravity_free_aligned(alloc, resp->headers,
                             resp->header_count * sizeof(GravityHttpHeaderView),
                             alignof(GravityHttpHeaderView));
        resp->headers = nullptr;
    }
    resp->body = nullptr;
    resp->body_len = 0U;
    resp->header_count = 0U;
}

GravityStatus static_transport_execute(const GravityTransportRequest* req,
                                       GravityTransportResponse* out_resp,
                                       void* user_ctx) {
    auto* s = static_cast<GravityStaticTransportState*>(user_ctx);
    if (s == nullptr || req == nullptr || req->url == nullptr || out_resp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(out_resp, 0, sizeof(*out_resp));
    ++s->request_count;

    const GravityStrSpan href_sp = gravity_url_href(req->url);
    const std::string_view target(href_sp.data != nullptr ? href_sp.data : "", href_sp.length);

    for (size_t i = 0U; i < s->route_count; ++i) {
        const GravityStaticRouteEntry& r = s->routes[i];
        const std::string_view rurl(r.url != nullptr ? r.url : "", r.url_len);
        if (rurl == target) {
            out_resp->status_code =
                r.status_code != 0U ? r.status_code : static_cast<uint16_t>(GRAVITY_REF_HTTP_OK);
            out_resp->body = const_cast<uint8_t*>(r.body);
            out_resp->body_len = r.body_len;
            if (r.content_type != nullptr && r.content_type_len > 0U) {
                const GravityAllocator* alloc =
                    s->allocator != nullptr ? s->allocator : gravity_default_allocator();
                auto* hdr = static_cast<GravityHttpHeaderView*>(
                    gravity_alloc_aligned(alloc, sizeof(GravityHttpHeaderView),
                                          alignof(GravityHttpHeaderView)));
                if (hdr == nullptr) {
                    return GRAVITY_ERR_OOM;
                }
                constexpr std::string_view kCtName = "content-type";
                hdr->name = GravityStrSpan{kCtName.data(), kCtName.size()};
                hdr->value = GravityStrSpan{r.content_type, r.content_type_len};
                out_resp->headers = hdr;
                out_resp->header_count = 1U;
                out_resp->release = &release_static_response;
                out_resp->release_ctx = const_cast<GravityAllocator*>(alloc);
            }
            return GRAVITY_OK;
        }
    }

    out_resp->status_code = static_cast<uint16_t>(GRAVITY_REF_HTTP_NOT_FOUND);
    return GRAVITY_OK;
}

thread_local bool t_in_pool_dispatch = false;

struct ScopedDispatchFlag {
    bool prev = false;
    ScopedDispatchFlag() noexcept : prev(t_in_pool_dispatch) { t_in_pool_dispatch = true; }
    ~ScopedDispatchFlag() { t_in_pool_dispatch = prev; }
    ScopedDispatchFlag(const ScopedDispatchFlag&) = delete;
    ScopedDispatchFlag& operator=(const ScopedDispatchFlag&) = delete;
};

} /* namespace */

struct GravityThreadPool {
    const GravityAllocator* allocator = nullptr;
    uint32_t total_workers = 1U;
    std::vector<std::thread> workers;

    std::mutex dispatch_mutex;
    std::mutex mutex;
    std::condition_variable work_cv;
    std::condition_variable done_cv;
    bool stop = false;
    uint64_t generation = 0U;
    size_t pending_workers = 0U;

    std::atomic<size_t> next_index{0U};
    size_t task_count = 0U;
    size_t task_grain = 1U;
    GravityParallelForFn task_fn = nullptr;
    void* task_ctx = nullptr;
};

namespace {

void pool_worker_main(GravityThreadPool* pool, uint32_t worker_idx) {
    uint64_t seen_gen = 0U;
    while (true) {
        size_t count = 0U;
        size_t grain = 1U;
        GravityParallelForFn fn = nullptr;
        void* ctx = nullptr;
        {
            std::unique_lock<std::mutex> lock(pool->mutex);
            pool->work_cv.wait(lock, [&]() {
                return pool->stop || pool->generation != seen_gen;
            });
            if (pool->stop) {
                return;
            }
            seen_gen = pool->generation;
            count = pool->task_count;
            grain = pool->task_grain;
            fn = pool->task_fn;
            ctx = pool->task_ctx;
        }

        if (fn != nullptr && count > 0U) {
            const ScopedDispatchFlag guard;
            while (true) {
                const size_t start = pool->next_index.fetch_add(grain, std::memory_order_relaxed);
                if (start >= count) {
                    break;
                }
                const size_t end = std::min(count, start + grain);
                fn(start, end, worker_idx, ctx);
            }
        }

        {
            std::lock_guard<std::mutex> lock(pool->mutex);
            if (pool->pending_workers > 0U) {
                --pool->pending_workers;
            }
            if (pool->pending_workers == 0U) {
                pool->done_cv.notify_one();
            }
        }
    }
}

void pool_parallel_for(size_t count,
                       size_t min_grain,
                       GravityParallelForFn fn,
                       void* task_ctx,
                       void* port_ctx) {
    if (fn == nullptr || count == 0U) {
        return;
    }
    const size_t grain = std::max<size_t>(1U, min_grain);
    auto* pool = static_cast<GravityThreadPool*>(port_ctx);
    if (pool == nullptr || t_in_pool_dispatch || pool->workers.empty() || count <= grain) {
        fn(0U, count, 0U, task_ctx);
        return;
    }

    std::lock_guard<std::mutex> dispatch_lock(pool->dispatch_mutex);
    {
        std::lock_guard<std::mutex> lock(pool->mutex);
        pool->next_index.store(0U, std::memory_order_relaxed);
        pool->task_count = count;
        pool->task_grain = grain;
        pool->task_fn = fn;
        pool->task_ctx = task_ctx;
        pool->pending_workers = pool->workers.size();
        ++pool->generation;
    }
    pool->work_cv.notify_all();

    {
        const ScopedDispatchFlag guard;
        while (true) {
            const size_t start = pool->next_index.fetch_add(grain, std::memory_order_relaxed);
            if (start >= count) {
                break;
            }
            const size_t end = std::min(count, start + grain);
            fn(start, end, 0U, task_ctx);
        }
    }

    std::unique_lock<std::mutex> lock(pool->mutex);
    pool->done_cv.wait(lock, [&]() { return pool->pending_workers == 0U; });
}

uint32_t pool_worker_count(void* port_ctx) {
    const auto* pool = static_cast<const GravityThreadPool*>(port_ctx);
    return pool != nullptr ? pool->total_workers : 1U;
}

} /* namespace */

extern "C" {

GravityStatus gravity_ref_counting_allocator_init(GravityCountingAllocatorState* state,
                                                  const GravityAllocator* upstream,
                                                  size_t max_bytes_limit) {
    if (state == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(state, 0, sizeof(*state));
    state->upstream = upstream != nullptr ? upstream : gravity_default_allocator();
    state->max_bytes_limit = max_bytes_limit;
    state->port.alloc = &counting_alloc;
    state->port.realloc = &counting_realloc;
    state->port.free = &counting_free;
    state->port.user_ctx = state;
    return GRAVITY_OK;
}

GravityStatus gravity_ref_fixed_text_port_init(GravityFixedTextPortState* state,
                                               float advance_em_ratio,
                                               float ascent_em_ratio,
                                               float descent_em_ratio) {
    if (state == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    state->advance_em_ratio = advance_em_ratio > 0.0F ? advance_em_ratio : kDefaultAdvanceRatio;
    state->ascent_em_ratio = ascent_em_ratio > 0.0F ? ascent_em_ratio : kDefaultAscentRatio;
    state->descent_em_ratio = descent_em_ratio > 0.0F ? descent_em_ratio : kDefaultDescentRatio;
    state->port.measure_text = &fixed_measure_text;
    state->port.user_ctx = state;
    return GRAVITY_OK;
}

GravityStatus gravity_ref_static_transport_init(GravityStaticTransportState* state,
                                                const GravityStaticRouteEntry* routes,
                                                size_t route_count,
                                                const GravityAllocator* allocator) {
    if (state == nullptr || (routes == nullptr && route_count > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(state, 0, sizeof(*state));
    state->routes = routes;
    state->route_count = route_count;
    state->allocator = allocator != nullptr ? allocator : gravity_default_allocator();
    state->port.execute = &static_transport_execute;
    state->port.user_ctx = state;
    return GRAVITY_OK;
}

GravityStatus gravity_ref_thread_pool_create(uint32_t worker_count,
                                             const GravityAllocator* allocator,
                                             GravityThreadPool** out_pool) {
    if (out_pool == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_pool = nullptr;

    uint32_t target = worker_count;
    if (target == static_cast<uint32_t>(GRAVITY_REF_THREAD_POOL_AUTO_THREADS)) {
        const unsigned int hw = std::thread::hardware_concurrency();
        target = hw > 0U ? static_cast<uint32_t>(hw) : 1U;
    }
    target = std::clamp<uint32_t>(
        target, 1U, static_cast<uint32_t>(GRAVITY_REF_THREAD_POOL_MAX_THREADS));

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem =
        gravity_alloc_aligned(alloc, sizeof(GravityThreadPool), alignof(GravityThreadPool));
    if (mem == nullptr) {
        return GRAVITY_ERR_OOM;
    }

    auto* pool = new (mem) GravityThreadPool();
    pool->allocator = alloc;
    pool->total_workers = target;
    if (target > 1U) {
        pool->workers.reserve(static_cast<size_t>(target - 1U));
        for (uint32_t i = 1U; i < target; ++i) {
            pool->workers.emplace_back(&pool_worker_main, pool, i);
        }
    }
    *out_pool = pool;
    return GRAVITY_OK;
}

void gravity_ref_thread_pool_destroy(GravityThreadPool* pool) {
    if (pool == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(pool->mutex);
        pool->stop = true;
        ++pool->generation;
    }
    pool->work_cv.notify_all();
    for (std::thread& w : pool->workers) {
        if (w.joinable()) {
            w.join();
        }
    }
    const GravityAllocator* alloc = pool->allocator;
    pool->~GravityThreadPool();
    gravity_free_aligned(alloc, pool, sizeof(GravityThreadPool), alignof(GravityThreadPool));
}

GravityJobSystemPort gravity_ref_thread_pool_port(GravityThreadPool* pool) {
    GravityJobSystemPort port{};
    if (pool != nullptr) {
        port.parallel_for = &pool_parallel_for;
        port.worker_count = &pool_worker_count;
        port.port_ctx = pool;
    }
    return port;
}

uint32_t gravity_ref_thread_pool_worker_count(const GravityThreadPool* pool) {
    return pool != nullptr ? pool->total_workers : 0U;
}

} /* extern "C" */
