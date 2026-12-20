#include "gravity/adapters/reference_ports.h"
#include "gravity/core/spec_constants.h"
#include "gravity/script/script.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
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

bool is_zero_width_format_cp(uint32_t cp) noexcept {
    return (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_ZWSP) &&
            cp <= static_cast<uint32_t>(GRAVITY_UNICODE_RLM)) ||
           (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRE) &&
            cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_RLO)) ||
           cp == static_cast<uint32_t>(GRAVITY_UNICODE_WORD_JOINER) ||
           (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRI) &&
            cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_PDI)) ||
           cp == static_cast<uint32_t>(GRAVITY_UNICODE_BOM);
}

size_t count_utf8_codepoints(const char* utf8, size_t len) noexcept {
    if (utf8 == nullptr || len == 0U) {
        return 0U;
    }
    size_t count = 0U;
    size_t i = 0U;
    while (i < len) {
        const uint8_t b = static_cast<uint8_t>(utf8[i]);
        if (b < 0x80U) {
            ++count;
            ++i;
        } else if ((b & 0xE0U) == 0xC0U && i + 1U < len) {
            ++count;
            i += 2U;
        } else if ((b & 0xF0U) == 0xE0U && i + 2U < len) {
            const uint32_t cp =
                (static_cast<uint32_t>(b & 0x0FU) << 12U) |
                (static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 1U]) & 0x3FU) << 6U) |
                static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 2U]) & 0x3FU);
            if (!is_zero_width_format_cp(cp)) ++count;
            i += 3U;
        } else if ((b & 0xF8U) == 0xF0U && i + 3U < len) {
            ++count;
            i += 4U;
        } else {
            ++count;
            ++i;
        }
    }
    return count;
}

bool is_east_asian_wide_cp(uint32_t cp) noexcept {
    /* UAX #11 East Asian Wide/Fullwidth ranges (halfwidth FF67..FF70 intentionally excluded). */
    return (cp >= 0x1100U && cp <= 0x115FU) ||
           (cp >= 0x2E80U && cp <= 0x303EU) ||
           (cp >= 0x3040U && cp <= 0xA4CFU) ||
           (cp >= 0xAC00U && cp <= 0xD7A3U) ||
           (cp >= 0xF900U && cp <= 0xFAFFU) ||
           (cp >= 0xFE10U && cp <= 0xFE19U) ||
           (cp >= 0xFE30U && cp <= 0xFE6FU) ||
           (cp >= 0xFF01U && cp <= 0xFF60U) ||
           (cp >= 0xFFE0U && cp <= 0xFFE6U) ||
           (cp >= 0x20000U && cp <= 0x2FFFDU) ||
           (cp >= 0x30000U && cp <= 0x3FFFDU);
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
    float em_total = 0.0F;
    if (utf8 != nullptr && len > 0U) {
        size_t i = 0U;
        while (i < len) {
            const uint8_t b = static_cast<uint8_t>(utf8[i]);
            uint32_t cp = b;
            size_t step = 1U;
            if (b < 0x80U) {
                step = 1U;
            } else if ((b & 0xE0U) == 0xC0U && i + 1U < len) {
                cp = (static_cast<uint32_t>(b & 0x1FU) << 6U) |
                     static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 1U]) & 0x3FU);
                step = 2U;
            } else if ((b & 0xF0U) == 0xE0U && i + 2U < len) {
                cp = (static_cast<uint32_t>(b & 0x0FU) << 12U) |
                     (static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 1U]) & 0x3FU) << 6U) |
                     static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 2U]) & 0x3FU);
                step = 3U;
            } else if ((b & 0xF8U) == 0xF0U && i + 3U < len) {
                cp = (static_cast<uint32_t>(b & 0x07U) << 18U) |
                     (static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 1U]) & 0x3FU) << 12U) |
                     (static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 2U]) & 0x3FU) << 6U) |
                     static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 3U]) & 0x3FU);
                step = 4U;
            }
            em_total += is_east_asian_wide_cp(cp) ? 1.0F : adv_r;
            i += step;
        }
    }
    return GravityTextMetrics{
        em_total * font_size_px,
        font_size_px * asc_r,
        font_size_px * desc_r,
    };
}

struct AhemGlyphToken {
    const GravityAllocator* allocator = nullptr;
    size_t total_bytes = 0U;
    uint8_t* alpha = nullptr;
};

constexpr uint32_t kAhemCodepointSpace = 0x0020U;
constexpr uint32_t kAhemCodepointTab = 0x0009U;
constexpr uint32_t kAhemCodepointLf = 0x000AU;
constexpr uint32_t kAhemCodepointCr = 0x000DU;
constexpr uint32_t kAhemCodepointNbsp = 0x00A0U;
constexpr uint32_t kAhemCodepointDescenderP = static_cast<uint32_t>('p');
constexpr uint32_t kAhemCodepointAscenderEAcute = 0x00C9U;

GravityTextMetrics ahem_measure_text(const char* utf8,
                                     size_t len,
                                     float font_size_px,
                                     uint16_t font_weight,
                                     void* user_ctx) {
    (void)font_weight;
    (void)user_ctx;
    if (font_size_px <= 0.0F) return GravityTextMetrics{0.0F, 0.0F, 0.0F};
    const float fs = font_size_px;
    const float adv_r = static_cast<float>(GRAVITY_AHEM_ADVANCE_NUM) /
                        static_cast<float>(GRAVITY_AHEM_ADVANCE_DEN);
    const float asc_r = static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
                        static_cast<float>(GRAVITY_AHEM_ASCENT_DEN);
    const float desc_r = static_cast<float>(GRAVITY_AHEM_DESCENT_NUM) /
                         static_cast<float>(GRAVITY_AHEM_DESCENT_DEN);
    const size_t cps = count_utf8_codepoints(utf8, len);
    return GravityTextMetrics{static_cast<float>(cps) * fs * adv_r, fs * asc_r, fs * desc_r};
}

bool ahem_rasterize_codepoint(uint32_t codepoint,
                              float font_size_px,
                              uint16_t font_weight,
                              GravityGlyphBitmap* out_glyph,
                              void** out_glyph_token,
                              void* user_ctx) {
    (void)font_weight;
    if (out_glyph == nullptr || out_glyph_token == nullptr) return false;
    *out_glyph = GravityGlyphBitmap{};
    *out_glyph_token = nullptr;

    const auto* s = static_cast<const GravityAhemFontState*>(user_ctx);
    const GravityAllocator* alloc =
        (s != nullptr && s->allocator != nullptr) ? s->allocator : gravity_default_allocator();
    if (font_size_px <= 0.0F) return false;
    const float fs = font_size_px;
    const float adv_px = fs * static_cast<float>(GRAVITY_AHEM_ADVANCE_NUM) /
                         static_cast<float>(GRAVITY_AHEM_ADVANCE_DEN);
    if (is_zero_width_format_cp(codepoint)) {
        out_glyph->advance_px = 0.0F;
        return true;
    }
    if (codepoint == kAhemCodepointSpace || codepoint == kAhemCodepointTab ||
        codepoint == kAhemCodepointLf || codepoint == kAhemCodepointCr ||
        codepoint == kAhemCodepointNbsp) {
        out_glyph->advance_px = adv_px;
        return true;
    }

    const int32_t asc_px = static_cast<int32_t>(std::lround(
        fs * static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
        static_cast<float>(GRAVITY_AHEM_ASCENT_DEN)));
    const int32_t desc_px = static_cast<int32_t>(std::lround(
        fs * static_cast<float>(GRAVITY_AHEM_DESCENT_NUM) /
        static_cast<float>(GRAVITY_AHEM_DESCENT_DEN)));
    const uint32_t gw = static_cast<uint32_t>(std::max(
        static_cast<int32_t>(GRAVITY_AHEM_MIN_SIZE_PX),
        static_cast<int32_t>(std::lround(adv_px))));
    uint32_t gh = static_cast<uint32_t>(std::max(
        static_cast<int32_t>(GRAVITY_AHEM_MIN_SIZE_PX), asc_px + desc_px));
    int32_t bearing_y = asc_px;

    if (codepoint == kAhemCodepointDescenderP) {
        gh = static_cast<uint32_t>(std::max(static_cast<int32_t>(GRAVITY_AHEM_MIN_SIZE_PX), desc_px));
        bearing_y = 0;
    } else if (codepoint == kAhemCodepointAscenderEAcute) {
        gh = static_cast<uint32_t>(std::max(static_cast<int32_t>(GRAVITY_AHEM_MIN_SIZE_PX), asc_px));
        bearing_y = asc_px;
    }

    size_t alpha_bytes = 0U;
    size_t total_bytes = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(gw), static_cast<size_t>(gh), &alpha_bytes) ||
        !gravity_checked_add_size(sizeof(AhemGlyphToken), alpha_bytes, &total_bytes)) {
        return false;
    }
    void* mem = gravity_alloc_aligned(alloc, total_bytes, alignof(AhemGlyphToken));
    if (mem == nullptr) return false;

    auto* tok = static_cast<AhemGlyphToken*>(mem);
    tok->allocator = alloc;
    tok->total_bytes = total_bytes;
    tok->alpha = static_cast<uint8_t*>(mem) + sizeof(AhemGlyphToken);
    std::memset(tok->alpha, GRAVITY_AHEM_COVERAGE_OPAQUE, alpha_bytes);

    out_glyph->bearing_x = 0;
    out_glyph->bearing_y = bearing_y;
    out_glyph->width = gw;
    out_glyph->height = gh;
    out_glyph->advance_px = adv_px;
    out_glyph->alpha_coverage = tok->alpha;
    *out_glyph_token = tok;
    return true;
}

void ahem_free_glyph(void* glyph_token, void* user_ctx) {
    (void)user_ctx;
    auto* tok = static_cast<AhemGlyphToken*>(glyph_token);
    if (tok == nullptr) return;
    const GravityAllocator* alloc = tok->allocator != nullptr ? tok->allocator
                                                              : gravity_default_allocator();
    const size_t bytes = tok->total_bytes;
    gravity_free_aligned(alloc, tok, bytes, alignof(AhemGlyphToken));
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

namespace {

/* ---------------- Manual Clock Port ---------------- */
uint64_t manual_clock_ms(void* ctx) {
    const auto* s = static_cast<const GravityManualClockState*>(ctx);
    return s != nullptr ? s->monotonic_ms : 0ULL;
}

int64_t manual_clock_epoch(void* ctx) {
    const auto* s = static_cast<const GravityManualClockState*>(ctx);
    return s != nullptr ? s->wall_epoch_sec : 0LL;
}

/* ---------------- Software Canvas 2D Port ---------------- */
constexpr size_t kCanvasRgbaBytes = 4U;
constexpr size_t kCanvasChannelMax = 255U;
constexpr float kCanvasHalf = 0.5F;
constexpr float kCanvasPi = 3.14159265358979323846F;
constexpr uint32_t kCanvasMaxDim = 4096U;
constexpr uint32_t kCanvasArcSteps = 24U;

struct CanvasPoint {
    float x = 0.0F;
    float y = 0.0F;
    bool move_to = false;
};

struct CanvasMatrix {
    float a = 1.0F, b = 0.0F, c = 0.0F, d = 1.0F, tx = 0.0F, ty = 0.0F;
    CanvasPoint apply(float x, float y) const noexcept {
        return CanvasPoint{a * x + c * y + tx, b * x + d * y + ty, false};
    }
    void multiply(const CanvasMatrix& m) noexcept {
        const float na = a * m.a + c * m.b;
        const float nb = b * m.a + d * m.b;
        const float nc = a * m.c + c * m.d;
        const float nd = b * m.c + d * m.d;
        const float ntx = a * m.tx + c * m.ty + tx;
        const float nty = b * m.tx + d * m.ty + ty;
        a = na; b = nb; c = nc; d = nd; tx = ntx; ty = nty;
    }
};

struct SoftwareCanvasCtx {
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> rgba;
    CanvasMatrix cur_xform{};
    std::vector<CanvasMatrix> xform_stack;
    std::vector<CanvasPoint> path_pts;
    float sub_x = 0.0F;
    float sub_y = 0.0F;
};

void canvas_blend_px(SoftwareCanvasCtx* c, int px, int py, GravityCssColor col, float cov = 1.0F) noexcept {
    if (c == nullptr || px < 0 || py < 0 || px >= static_cast<int>(c->width) ||
        py >= static_cast<int>(c->height) || col.a == 0U || cov <= 0.0F) {
        return;
    }
    const float max_c = static_cast<float>(kCanvasChannelMax);
    const float sa = (static_cast<float>(col.a) / max_c) * std::clamp(cov, 0.0F, 1.0F);
    if (sa <= 1e-6F) return;
    uint8_t* dp = c->rgba.data() + (static_cast<size_t>(py) * c->width + static_cast<size_t>(px)) * kCanvasRgbaBytes;
    if (sa >= 0.999F) {
        dp[0] = col.r; dp[1] = col.g; dp[2] = col.b; dp[3] = static_cast<uint8_t>(kCanvasChannelMax);
        return;
    }
    const float da = static_cast<float>(dp[3]) / max_c;
    const float oa = sa + da * (1.0F - sa);
    if (oa <= 1e-6F) return;
    const float inv = da * (1.0F - sa);
    dp[0] = static_cast<uint8_t>(std::clamp(std::lround((col.r * sa + dp[0] * inv) / oa), 0L, static_cast<long>(kCanvasChannelMax)));
    dp[1] = static_cast<uint8_t>(std::clamp(std::lround((col.g * sa + dp[1] * inv) / oa), 0L, static_cast<long>(kCanvasChannelMax)));
    dp[2] = static_cast<uint8_t>(std::clamp(std::lround((col.b * sa + dp[2] * inv) / oa), 0L, static_cast<long>(kCanvasChannelMax)));
    dp[3] = static_cast<uint8_t>(std::clamp(std::lround(oa * max_c), 0L, static_cast<long>(kCanvasChannelMax)));
}

void canvas_draw_thick_segment(SoftwareCanvasCtx* c,
                               CanvasPoint p0,
                               CanvasPoint p1,
                               float radius,
                               GravityCssColor col) noexcept {
    const float min_x = std::min(p0.x, p1.x) - radius - 1.0F;
    const float max_x = std::max(p0.x, p1.x) + radius + 1.0F;
    const float min_y = std::min(p0.y, p1.y) - radius - 1.0F;
    const float max_y = std::max(p0.y, p1.y) + radius + 1.0F;
    const int ix0 = std::max(0, static_cast<int>(std::floor(min_x)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(min_y)));
    const int ix1 = std::min(static_cast<int>(c->width), static_cast<int>(std::ceil(max_x)));
    const int iy1 = std::min(static_cast<int>(c->height), static_cast<int>(std::ceil(max_y)));
    const float dx = p1.x - p0.x;
    const float dy = p1.y - p0.y;
    const float l2 = dx * dx + dy * dy;
    for (int py = iy0; py < iy1; ++py) {
        const float fcy = static_cast<float>(py) + kCanvasHalf;
        for (int px = ix0; px < ix1; ++px) {
            const float fcx = static_cast<float>(px) + kCanvasHalf;
            float t = (l2 > 1e-6F) ? (((fcx - p0.x) * dx + (fcy - p0.y) * dy) / l2) : 0.0F;
            t = std::clamp(t, 0.0F, 1.0F);
            const float dist = std::hypot(fcx - (p0.x + t * dx), fcy - (p0.y + t * dy)) - radius;
            const float cov = std::clamp(kCanvasHalf + 0.25F - dist, 0.0F, 1.0F);
            if (cov > 0.0F) canvas_blend_px(c, px, py, col, cov);
        }
    }
}

void* c2d_create(uint32_t w, uint32_t h, void*) {
    if (w == 0U || h == 0U || w > kCanvasMaxDim || h > kCanvasMaxDim) return nullptr;
    auto* ctx = new (std::nothrow) SoftwareCanvasCtx{};
    if (ctx == nullptr) return nullptr;
    ctx->width = w;
    ctx->height = h;
    ctx->rgba.assign(static_cast<size_t>(w) * h * kCanvasRgbaBytes, 0U);
    return ctx;
}

void c2d_destroy(void* raw, void*) {
    delete static_cast<SoftwareCanvasCtx*>(raw);
}

void c2d_resize(void* raw, uint32_t w, uint32_t h, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || w == 0U || h == 0U || w > kCanvasMaxDim || h > kCanvasMaxDim) return;
    c->width = w;
    c->height = h;
    c->rgba.assign(static_cast<size_t>(w) * h * kCanvasRgbaBytes, 0U);
}

void c2d_clear_rect(void* raw, float x, float y, float w, float h, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || w <= 0.0F || h <= 0.0F) return;
    const CanvasPoint p0 = c->cur_xform.apply(x, y);
    const CanvasPoint p1 = c->cur_xform.apply(x + w, y + h);
    const int ix0 = std::max(0, static_cast<int>(std::floor(std::min(p0.x, p1.x))));
    const int iy0 = std::max(0, static_cast<int>(std::floor(std::min(p0.y, p1.y))));
    const int ix1 = std::min(static_cast<int>(c->width), static_cast<int>(std::ceil(std::max(p0.x, p1.x))));
    const int iy1 = std::min(static_cast<int>(c->height), static_cast<int>(std::ceil(std::max(p0.y, p1.y))));
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            std::memset(c->rgba.data() + (static_cast<size_t>(py) * c->width + px) * kCanvasRgbaBytes,
                        0, kCanvasRgbaBytes);
        }
    }
}

void c2d_fill_rect(void* raw, float x, float y, float w, float h, GravityCssColor col, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || w <= 0.0F || h <= 0.0F || col.a == 0U) return;
    const std::array<CanvasPoint, 4> corners = {
        c->cur_xform.apply(x, y), c->cur_xform.apply(x + w, y),
        c->cur_xform.apply(x + w, y + h), c->cur_xform.apply(x, y + h)};
    float min_x = corners[0].x, max_x = corners[0].x, min_y = corners[0].y, max_y = corners[0].y;
    for (const auto& pt : corners) {
        min_x = std::min(min_x, pt.x); max_x = std::max(max_x, pt.x);
        min_y = std::min(min_y, pt.y); max_y = std::max(max_y, pt.y);
    }
    const int ix0 = std::max(0, static_cast<int>(std::floor(min_x)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(min_y)));
    const int ix1 = std::min(static_cast<int>(c->width), static_cast<int>(std::ceil(max_x)));
    const int iy1 = std::min(static_cast<int>(c->height), static_cast<int>(std::ceil(max_y)));
    for (int py = iy0; py < iy1; ++py) {
        const float fcy = static_cast<float>(py) + kCanvasHalf;
        for (int px = ix0; px < ix1; ++px) {
            const float fcx = static_cast<float>(px) + kCanvasHalf;
            bool inside = false;
            for (size_t i = 0U, j = 3U; i < 4U; j = i++) {
                if (((corners[i].y > fcy) != (corners[j].y > fcy)) &&
                    (fcx < corners[j].x + (fcy - corners[j].y) * (corners[i].x - corners[j].x) /
                                              (corners[i].y - corners[j].y))) {
                    inside = !inside;
                }
            }
            if (inside) canvas_blend_px(c, px, py, col);
        }
    }
}

void c2d_stroke_rect(void* raw, float x, float y, float w, float h, GravityCssColor col, float lw, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || lw <= 0.0F || col.a == 0U) return;
    const float rad = std::max(kCanvasHalf, lw * kCanvasHalf);
    const CanvasPoint p0 = c->cur_xform.apply(x, y);
    const CanvasPoint p1 = c->cur_xform.apply(x + w, y);
    const CanvasPoint p2 = c->cur_xform.apply(x + w, y + h);
    const CanvasPoint p3 = c->cur_xform.apply(x, y + h);
    canvas_draw_thick_segment(c, p0, p1, rad, col);
    canvas_draw_thick_segment(c, p1, p2, rad, col);
    canvas_draw_thick_segment(c, p2, p3, rad, col);
    canvas_draw_thick_segment(c, p3, p0, rad, col);
}

void c2d_begin_path(void* raw, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c != nullptr) c->path_pts.clear();
}

void c2d_move_to(void* raw, float x, float y, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || c->path_pts.size() >= static_cast<size_t>(GRAVITY_CANVAS2D_MAX_PATH_OPS)) return;
    CanvasPoint p = c->cur_xform.apply(x, y);
    p.move_to = true;
    c->path_pts.push_back(p);
    c->sub_x = p.x; c->sub_y = p.y;
}

void c2d_line_to(void* raw, float x, float y, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || c->path_pts.size() >= static_cast<size_t>(GRAVITY_CANVAS2D_MAX_PATH_OPS)) return;
    CanvasPoint p = c->cur_xform.apply(x, y);
    p.move_to = c->path_pts.empty();
    if (p.move_to) { c->sub_x = p.x; c->sub_y = p.y; }
    c->path_pts.push_back(p);
}

void c2d_arc(void* raw, float cx, float cy, float r, float sa, float ea, bool ccw, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || r <= 0.0F) return;
    float sweep = ea - sa;
    if (ccw && sweep > 0.0F) sweep -= 2.0F * kCanvasPi;
    else if (!ccw && sweep < 0.0F) sweep += 2.0F * kCanvasPi;
    const uint32_t steps = std::max<uint32_t>(8U, std::min<uint32_t>(kCanvasArcSteps * 2U,
        static_cast<uint32_t>(std::ceil(std::fabs(sweep) * static_cast<float>(kCanvasArcSteps) / kCanvasPi))));
    for (uint32_t i = 0U; i <= steps; ++i) {
        const float ang = sa + sweep * (static_cast<float>(i) / static_cast<float>(steps));
        const float px = cx + r * std::cos(ang);
        const float py = cy + r * std::sin(ang);
        if (i == 0U && c->path_pts.empty()) c2d_move_to(raw, px, py, nullptr);
        else c2d_line_to(raw, px, py, nullptr);
    }
}

void c2d_close_path(void* raw, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || c->path_pts.empty()) return;
    c->path_pts.push_back(CanvasPoint{c->sub_x, c->sub_y, false});
}

void c2d_fill_path(void* raw, GravityCssColor col, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || c->path_pts.size() < 3U || col.a == 0U) return;
    float min_x = c->path_pts[0].x, max_x = c->path_pts[0].x;
    float min_y = c->path_pts[0].y, max_y = c->path_pts[0].y;
    for (const auto& pt : c->path_pts) {
        min_x = std::min(min_x, pt.x); max_x = std::max(max_x, pt.x);
        min_y = std::min(min_y, pt.y); max_y = std::max(max_y, pt.y);
    }
    const int ix0 = std::max(0, static_cast<int>(std::floor(min_x)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(min_y)));
    const int ix1 = std::min(static_cast<int>(c->width), static_cast<int>(std::ceil(max_x)));
    const int iy1 = std::min(static_cast<int>(c->height), static_cast<int>(std::ceil(max_y)));
    for (int py = iy0; py < iy1; ++py) {
        const float fcy = static_cast<float>(py) + kCanvasHalf;
        for (int px = ix0; px < ix1; ++px) {
            const float fcx = static_cast<float>(px) + kCanvasHalf;
            int winding = 0;
            size_t sub_start = 0U;
            for (size_t i = 0U; i < c->path_pts.size(); ++i) {
                if (c->path_pts[i].move_to) { sub_start = i; continue; }
                const CanvasPoint& a = c->path_pts[i - 1U];
                const CanvasPoint& b = c->path_pts[i];
                const float dx = b.x - a.x;
                const float dy = b.y - a.y;
                if (a.y <= fcy && b.y > fcy && (dx * (fcy - a.y) - (fcx - a.x) * dy) > 0.0F) ++winding;
                else if (a.y > fcy && b.y <= fcy && (dx * (fcy - a.y) - (fcx - a.x) * dy) < 0.0F) --winding;
                if (i + 1U == c->path_pts.size() || c->path_pts[i + 1U].move_to) {
                    const CanvasPoint& s0 = c->path_pts[i];
                    const CanvasPoint& s1 = c->path_pts[sub_start];
                    const float cdx = s1.x - s0.x;
                    const float cdy = s1.y - s0.y;
                    if (s0.y <= fcy && s1.y > fcy && (cdx * (fcy - s0.y) - (fcx - s0.x) * cdy) > 0.0F) ++winding;
                    else if (s0.y > fcy && s1.y <= fcy && (cdx * (fcy - s0.y) - (fcx - s0.x) * cdy) < 0.0F) --winding;
                }
            }
            if (winding != 0) canvas_blend_px(c, px, py, col);
        }
    }
}

void c2d_stroke_path(void* raw, GravityCssColor col, float lw, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c == nullptr || c->path_pts.size() < 2U || lw <= 0.0F || col.a == 0U) return;
    const float rad = std::max(kCanvasHalf, lw * kCanvasHalf);
    for (size_t i = 1U; i < c->path_pts.size(); ++i) {
        if (c->path_pts[i].move_to) continue;
        canvas_draw_thick_segment(c, c->path_pts[i - 1U], c->path_pts[i], rad, col);
    }
}

void c2d_fill_text(void* raw, const char* utf8, size_t len, float x, float y, float font_px, GravityCssColor col, void*) {
    if (utf8 == nullptr || len == 0U || col.a == 0U) return;
    const float fs = font_px > 0.0F ? font_px : 14.0F;
    const float cw = fs * kDefaultAdvanceRatio;
    for (size_t i = 0U; i < len; ++i) {
        if (utf8[i] != ' ') {
            c2d_fill_rect(raw, x + static_cast<float>(i) * cw, y - fs * kDefaultAscentRatio,
                          cw * 0.75F, fs * kDefaultAscentRatio, col, nullptr);
        }
    }
}

void c2d_save(void* raw, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c != nullptr) c->xform_stack.push_back(c->cur_xform);
}
void c2d_restore(void* raw, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c != nullptr && !c->xform_stack.empty()) {
        c->cur_xform = c->xform_stack.back();
        c->xform_stack.pop_back();
    }
}
void c2d_translate(void* raw, float tx, float ty, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c != nullptr) c->cur_xform.multiply(CanvasMatrix{1, 0, 0, 1, tx, ty});
}
void c2d_rotate(void* raw, float rad, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c != nullptr) {
        const float cs = std::cos(rad), sn = std::sin(rad);
        c->cur_xform.multiply(CanvasMatrix{cs, sn, -sn, cs, 0, 0});
    }
}
void c2d_scale(void* raw, float sx, float sy, void*) {
    auto* c = static_cast<SoftwareCanvasCtx*>(raw);
    if (c != nullptr) c->cur_xform.multiply(CanvasMatrix{sx, 0, 0, sy, 0, 0});
}
const uint8_t* c2d_read_rgba(void* raw, uint32_t* ow, uint32_t* oh, size_t* ol, void*) {
    const auto* c = static_cast<const SoftwareCanvasCtx*>(raw);
    if (c == nullptr) return nullptr;
    if (ow != nullptr) *ow = c->width;
    if (oh != nullptr) *oh = c->height;
    if (ol != nullptr) *ol = c->rgba.size();
    return c->rgba.data();
}

/* ---------------- WebAssembly 1.0 Interpreter Port ---------------- */
constexpr uint32_t kWasmMagic = 0x6D736100U; /* "\0asm" little-endian */
constexpr uint32_t kWasmVersion = 1U;
constexpr size_t kWasmMaxFuel = 100000U;
constexpr int kWasmMaxDepth = 32;

struct WasmFuncType {
    std::vector<uint8_t> params;
    std::vector<uint8_t> results;
};
struct WasmFuncBody {
    std::vector<uint8_t> local_types;
    std::vector<uint8_t> code;
};
struct WasmExport {
    std::string name;
    uint8_t kind = 0U;
    uint32_t index = 0U;
};
struct WasmModuleInst {
    std::vector<WasmFuncType> types;
    std::vector<uint32_t> func_type_idxs;
    std::vector<WasmExport> exports;
    std::vector<WasmFuncBody> bodies;
};

bool wasm_read_u32(const uint8_t* b, size_t len, size_t& pos, uint32_t& out) noexcept {
    out = 0U;
    uint32_t shift = 0U;
    for (int i = 0; i < 5; ++i) {
        if (pos >= len) return false;
        const uint8_t byte = b[pos++];
        out |= static_cast<uint32_t>(byte & 0x7FU) << shift;
        if ((byte & 0x80U) == 0U) return true;
        shift += 7U;
    }
    return false;
}

bool wasm_read_s32(const uint8_t* b, size_t len, size_t& pos, int32_t& out) noexcept {
    int64_t val = 0;
    uint32_t shift = 0U;
    uint8_t byte = 0U;
    for (int i = 0; i < 5; ++i) {
        if (pos >= len) return false;
        byte = b[pos++];
        val |= static_cast<int64_t>(byte & 0x7FU) << shift;
        shift += 7U;
        if ((byte & 0x80U) == 0U) break;
    }
    if ((byte & 0x40U) != 0U && shift < 64U) val |= -(1LL << shift);
    out = static_cast<int32_t>(val);
    return true;
}

void* wasm_instantiate(const uint8_t* bytes, size_t len, void*) {
    if (bytes == nullptr || len < 8U) return nullptr;
    uint32_t magic = 0U, ver = 0U;
    std::memcpy(&magic, bytes, 4U);
    std::memcpy(&ver, bytes + 4U, 4U);
    if (magic != kWasmMagic || ver != kWasmVersion) return nullptr;

    auto* mod = new (std::nothrow) WasmModuleInst{};
    if (mod == nullptr) return nullptr;
    size_t pos = 8U;
    while (pos < len) {
        const uint8_t sec_id = bytes[pos++];
        uint32_t sec_size = 0U;
        if (!wasm_read_u32(bytes, len, pos, sec_size) || pos + sec_size > len) {
            delete mod;
            return nullptr;
        }
        const size_t sec_end = pos + sec_size;
        if (sec_id == 1U) {
            uint32_t cnt = 0U;
            if (!wasm_read_u32(bytes, sec_end, pos, cnt)) { delete mod; return nullptr; }
            for (uint32_t i = 0U; i < cnt; ++i) {
                if (pos >= sec_end || bytes[pos++] != 0x60U) { delete mod; return nullptr; }
                WasmFuncType ft;
                uint32_t np = 0U, nr = 0U;
                if (!wasm_read_u32(bytes, sec_end, pos, np) || pos + np > sec_end) { delete mod; return nullptr; }
                ft.params.assign(bytes + pos, bytes + pos + np); pos += np;
                if (!wasm_read_u32(bytes, sec_end, pos, nr) || pos + nr > sec_end) { delete mod; return nullptr; }
                ft.results.assign(bytes + pos, bytes + pos + nr); pos += nr;
                mod->types.push_back(std::move(ft));
            }
        } else if (sec_id == 3U) {
            uint32_t cnt = 0U;
            if (!wasm_read_u32(bytes, sec_end, pos, cnt)) { delete mod; return nullptr; }
            for (uint32_t i = 0U; i < cnt; ++i) {
                uint32_t ti = 0U;
                if (!wasm_read_u32(bytes, sec_end, pos, ti)) { delete mod; return nullptr; }
                mod->func_type_idxs.push_back(ti);
            }
        } else if (sec_id == 7U) {
            uint32_t cnt = 0U;
            if (!wasm_read_u32(bytes, sec_end, pos, cnt)) { delete mod; return nullptr; }
            for (uint32_t i = 0U; i < cnt; ++i) {
                uint32_t nlen = 0U;
                if (!wasm_read_u32(bytes, sec_end, pos, nlen) || pos + nlen + 1U > sec_end) {
                    delete mod; return nullptr;
                }
                WasmExport ex;
                ex.name.assign(reinterpret_cast<const char*>(bytes + pos), nlen);
                pos += nlen;
                ex.kind = bytes[pos++];
                if (!wasm_read_u32(bytes, sec_end, pos, ex.index)) { delete mod; return nullptr; }
                mod->exports.push_back(std::move(ex));
            }
        } else if (sec_id == 10U) {
            uint32_t cnt = 0U;
            if (!wasm_read_u32(bytes, sec_end, pos, cnt)) { delete mod; return nullptr; }
            for (uint32_t i = 0U; i < cnt; ++i) {
                uint32_t bsz = 0U;
                if (!wasm_read_u32(bytes, sec_end, pos, bsz) || pos + bsz > sec_end) {
                    delete mod; return nullptr;
                }
                const size_t body_end = pos + bsz;
                WasmFuncBody fb;
                uint32_t nld = 0U;
                if (!wasm_read_u32(bytes, body_end, pos, nld)) { delete mod; return nullptr; }
                for (uint32_t li = 0U; li < nld; ++li) {
                    uint32_t rc = 0U;
                    if (!wasm_read_u32(bytes, body_end, pos, rc) || pos >= body_end) {
                        delete mod; return nullptr;
                    }
                    const uint8_t vt = bytes[pos++];
                    for (uint32_t k = 0U; k < rc && fb.local_types.size() < 256U; ++k) {
                        fb.local_types.push_back(vt);
                    }
                }
                fb.code.assign(bytes + pos, bytes + body_end);
                mod->bodies.push_back(std::move(fb));
                pos = body_end;
            }
        }
        pos = sec_end;
    }
    return mod;
}

void wasm_destroy(void* inst, void*) { delete static_cast<WasmModuleInst*>(inst); }
size_t wasm_export_count(void* inst, void*) {
    const auto* m = static_cast<const WasmModuleInst*>(inst);
    return m != nullptr ? m->exports.size() : 0U;
}
bool wasm_export_name_at(void* inst, size_t idx, char* out, size_t cap, void*) {
    const auto* m = static_cast<const WasmModuleInst*>(inst);
    if (m == nullptr || idx >= m->exports.size() || out == nullptr || cap == 0U) return false;
    const size_t n = std::min(m->exports[idx].name.size(), cap - 1U);
    std::memcpy(out, m->exports[idx].name.data(), n);
    out[n] = '\0';
    return true;
}

bool wasm_exec_func(const WasmModuleInst* m,
                    uint32_t func_idx,
                    const std::vector<int64_t>& args,
                    int64_t& out_ret,
                    bool& out_has_ret,
                    size_t& fuel,
                    int depth) {
    if (depth > kWasmMaxDepth || func_idx >= m->func_type_idxs.size() ||
        func_idx >= m->bodies.size()) {
        return false;
    }
    const uint32_t tidx = m->func_type_idxs[func_idx];
    if (tidx >= m->types.size()) return false;
    const WasmFuncType& ft = m->types[tidx];
    const WasmFuncBody& fb = m->bodies[func_idx];

    std::vector<int64_t> locals(ft.params.size() + fb.local_types.size(), 0);
    for (size_t i = 0U; i < std::min(ft.params.size(), args.size()); ++i) locals[i] = args[i];

    std::vector<int64_t> stk;
    struct CtrlFrame { size_t start_pc = 0U; size_t sp_base = 0U; bool is_loop = false; };
    std::vector<CtrlFrame> ctrl;
    const uint8_t* code = fb.code.data();
    const size_t clen = fb.code.size();
    size_t pc = 0U;

    auto find_matching_end = [&](size_t from_pc, bool stop_at_else) -> size_t {
        int d = 1;
        size_t q = from_pc;
        while (q < clen) {
            const uint8_t op = code[q++];
            if (op == 0x02U || op == 0x03U || op == 0x04U) { ++d; if (q < clen) ++q; }
            else if (op == 0x05U && d == 1 && stop_at_else) return q;
            else if (op == 0x0BU) { --d; if (d == 0) return q; }
            else if (op == 0x0CU || op == 0x0DU || op == 0x10U || op == 0x20U ||
                     op == 0x21U || op == 0x22U) { uint32_t u = 0U; (void)wasm_read_u32(code, clen, q, u); }
            else if (op == 0x41U) { int32_t s = 0; (void)wasm_read_s32(code, clen, q, s); }
        }
        return clen;
    };

    while (pc < clen) {
        if (--fuel == 0U) return false;
        const uint8_t op = code[pc++];
        if (op == 0x0BU) {
            if (!ctrl.empty()) ctrl.pop_back();
            else break;
        } else if (op == 0x0FU) {
            break;
        } else if (op == 0x02U || op == 0x03U) {
            if (pc < clen) ++pc;
            ctrl.push_back(CtrlFrame{pc, stk.size(), op == 0x03U});
        } else if (op == 0x04U) {
            if (pc < clen) ++pc;
            if (stk.empty()) return false;
            const int64_t cond = stk.back(); stk.pop_back();
            if (cond != 0) ctrl.push_back(CtrlFrame{pc, stk.size(), false});
            else {
                const size_t ep = find_matching_end(pc, true);
                if (ep > pc && ep <= clen && code[ep - 1U] == 0x05U) {
                    ctrl.push_back(CtrlFrame{ep, stk.size(), false});
                    pc = ep;
                } else {
                    pc = ep;
                }
            }
        } else if (op == 0x05U) {
            pc = find_matching_end(pc, false);
            if (!ctrl.empty()) ctrl.pop_back();
        } else if (op == 0x0CU || op == 0x0DU) {
            uint32_t lbl = 0U;
            if (!wasm_read_u32(code, clen, pc, lbl)) return false;
            bool do_br = (op == 0x0CU);
            if (op == 0x0DU) {
                if (stk.empty()) return false;
                do_br = (stk.back() != 0); stk.pop_back();
            }
            if (do_br) {
                if (lbl >= ctrl.size()) break;
                const size_t idx = ctrl.size() - 1U - lbl;
                const CtrlFrame target = ctrl[idx];
                if (target.is_loop) {
                    ctrl.resize(idx + 1U);
                    pc = target.start_pc;
                } else {
                    ctrl.resize(idx);
                    pc = find_matching_end(target.start_pc, false);
                }
            }
        } else if (op == 0x10U) {
            uint32_t cf = 0U;
            if (!wasm_read_u32(code, clen, pc, cf) || cf >= m->func_type_idxs.size()) return false;
            const WasmFuncType& cft = m->types[m->func_type_idxs[cf]];
            if (stk.size() < cft.params.size()) return false;
            std::vector<int64_t> cargs(cft.params.size());
            for (size_t k = cft.params.size(); k > 0U; --k) { cargs[k - 1U] = stk.back(); stk.pop_back(); }
            int64_t cret = 0; bool chas = false;
            if (!wasm_exec_func(m, cf, cargs, cret, chas, fuel, depth + 1)) return false;
            if (chas) stk.push_back(cret);
        } else if (op == 0x1AU) {
            if (!stk.empty()) stk.pop_back();
        } else if (op == 0x1BU) {
            if (stk.size() < 3U) return false;
            const int64_t c = stk.back(); stk.pop_back();
            const int64_t b = stk.back(); stk.pop_back();
            const int64_t a = stk.back(); stk.pop_back();
            stk.push_back(c != 0 ? a : b);
        } else if (op == 0x20U || op == 0x21U || op == 0x22U) {
            uint32_t li = 0U;
            if (!wasm_read_u32(code, clen, pc, li) || li >= locals.size()) return false;
            if (op == 0x20U) stk.push_back(locals[li]);
            else {
                if (stk.empty()) return false;
                locals[li] = stk.back();
                if (op == 0x21U) stk.pop_back();
            }
        } else if (op == 0x41U) {
            int32_t v = 0;
            if (!wasm_read_s32(code, clen, pc, v)) return false;
            stk.push_back(static_cast<int64_t>(v));
        } else if (op == 0x45U) {
            if (stk.empty()) return false;
            const int32_t a = static_cast<int32_t>(stk.back()); stk.pop_back();
            stk.push_back(a == 0 ? 1 : 0);
        } else if (op >= 0x46U && op <= 0x4FU) {
            if (stk.size() < 2U) return false;
            const int32_t b = static_cast<int32_t>(stk.back()); stk.pop_back();
            const int32_t a = static_cast<int32_t>(stk.back()); stk.pop_back();
            int32_t r = 0;
            if (op == 0x46U) r = (a == b);
            else if (op == 0x47U) r = (a != b);
            else if (op == 0x48U) r = (a < b);
            else if (op == 0x49U) r = (static_cast<uint32_t>(a) < static_cast<uint32_t>(b));
            else if (op == 0x4AU) r = (a > b);
            else if (op == 0x4BU) r = (static_cast<uint32_t>(a) > static_cast<uint32_t>(b));
            else if (op == 0x4CU) r = (a <= b);
            else if (op == 0x4EU) r = (a >= b);
            stk.push_back(r);
        } else if (op >= 0x6AU && op <= 0x73U) {
            if (stk.size() < 2U) return false;
            const int32_t b = static_cast<int32_t>(stk.back()); stk.pop_back();
            const int32_t a = static_cast<int32_t>(stk.back()); stk.pop_back();
            uint32_t r = 0U;
            const uint32_t ua = static_cast<uint32_t>(a), ub = static_cast<uint32_t>(b);
            if (op == 0x6AU) r = ua + ub;
            else if (op == 0x6BU) r = ua - ub;
            else if (op == 0x6CU) r = ua * ub;
            else if (op == 0x6DU) { if (b == 0 || (a == INT32_MIN && b == -1)) return false; r = static_cast<uint32_t>(a / b); }
            else if (op == 0x6FU) { if (b == 0 || (a == INT32_MIN && b == -1)) return false; r = static_cast<uint32_t>(a % b); }
            else if (op == 0x71U) r = ua & ub;
            else if (op == 0x72U) r = ua | ub;
            else if (op == 0x73U) r = ua ^ ub;
            stk.push_back(static_cast<int32_t>(r));
        } else {
            return false;
        }
    }
    out_has_ret = !ft.results.empty() && !stk.empty();
    if (out_has_ret) out_ret = stk.back();
    return true;
}

GravityStatus wasm_call_export(void* inst,
                               const char* fn,
                               size_t fn_len,
                               const GravityWasmValue* args,
                               size_t arg_count,
                               GravityWasmValue* out_res,
                               void*) {
    const auto* m = static_cast<const WasmModuleInst*>(inst);
    if (m == nullptr || fn == nullptr || fn_len == 0U) return GRAVITY_ERR_INVALID_ARG;
    const std::string_view fname(fn, fn_len);
    for (const auto& ex : m->exports) {
        if (ex.kind == 0U && ex.name == fname) {
            std::vector<int64_t> a(arg_count, 0);
            for (size_t i = 0U; i < arg_count; ++i) a[i] = args[i].v.i32;
            int64_t r = 0; bool hr = false; size_t fuel = kWasmMaxFuel;
            if (!wasm_exec_func(m, ex.index, a, r, hr, fuel, 0)) return GRAVITY_ERR_SYNTAX;
            if (out_res != nullptr) {
                out_res->kind = 0U;
                out_res->v.i32 = hr ? static_cast<int32_t>(r) : 0;
            }
            return GRAVITY_OK;
        }
    }
    return GRAVITY_ERR_NOT_FOUND;
}

struct RefWorkerInstance {
    GravityRefWorkerPoolPortState* port_state = nullptr;
    uint32_t worker_id = 0U;
    std::string script;
    std::string name;
    GravityWorkerMessageCallback on_message = nullptr;
    void* user_ctx = nullptr;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::string> inbox;
    bool terminated = false;
    std::thread worker_thread;
};

} /* namespace */

struct GravityRefWorkerPoolPortState {
    const GravityAllocator* allocator = nullptr;
    GravityThreadPool* pool = nullptr;
    GravityScriptRuntimePort runtime{};
    bool has_runtime = false;
    std::mutex instances_mu;
    std::vector<RefWorkerInstance*> instances;
};

namespace {

void ref_worker_thread_entry(RefWorkerInstance* inst) {
    if (inst == nullptr || inst->port_state == nullptr) return;
    void* vm = nullptr;
    GravityScriptRuntimePort rt = inst->port_state->runtime;
    GravityScriptHostCallbacks host{};
    host.worker_post_to_parent = [](const char* msg_json, size_t msg_len, void* hctx) {
        auto* wi = static_cast<RefWorkerInstance*>(hctx);
        if (wi != nullptr && wi->on_message != nullptr && !wi->terminated) {
            wi->on_message(wi->worker_id, msg_json != nullptr ? msg_json : "", msg_len, wi->user_ctx);
        }
    };
    host.host_ctx = inst;

    if (inst->port_state->has_runtime && rt.create_vm != nullptr) {
        vm = rt.create_vm(&host, rt.port_ctx);
        if (vm != nullptr && rt.eval_script != nullptr && !inst->script.empty()) {
            (void)rt.eval_script(vm, inst->script.data(), inst->script.size(),
                                 inst->name.empty() ? "worker.js" : inst->name.c_str(), rt.port_ctx);
            if (rt.pump_microtasks != nullptr) rt.pump_microtasks(vm, rt.port_ctx);
        }
    }

    for (;;) {
        std::string next_msg;
        {
            std::unique_lock<std::mutex> lk(inst->mu);
            inst->cv.wait(lk, [inst] { return inst->terminated || !inst->inbox.empty(); });
            if (inst->terminated && inst->inbox.empty()) break;
            next_msg = std::move(inst->inbox.front());
            inst->inbox.erase(inst->inbox.begin());
        }
        if (vm != nullptr && rt.dispatch_message != nullptr) {
            constexpr uint32_t kWorkerSelfChannel = 2U;
            rt.dispatch_message(vm, kWorkerSelfChannel, 0U, next_msg.data(), next_msg.size(),
                                nullptr, 0U, rt.port_ctx);
            if (rt.pump_microtasks != nullptr) rt.pump_microtasks(vm, rt.port_ctx);
        } else if (inst->on_message != nullptr && !inst->terminated) {
            inst->on_message(inst->worker_id, next_msg.data(), next_msg.size(), inst->user_ctx);
        }
    }

    if (vm != nullptr && rt.destroy_vm != nullptr) {
        rt.destroy_vm(vm, rt.port_ctx);
    }
}

void* ref_worker_spawn(const char* script_utf8,
                       size_t script_len,
                       const char* name_utf8,
                       size_t name_len,
                       uint32_t worker_id,
                       GravityWorkerMessageCallback on_message,
                       void* user_ctx,
                       void* port_ctx) {
    auto* state = static_cast<GravityRefWorkerPoolPortState*>(port_ctx);
    if (state == nullptr || script_utf8 == nullptr || script_len == 0U) return nullptr;
    auto* inst = new (std::nothrow) RefWorkerInstance();
    if (inst == nullptr) return nullptr;
    inst->port_state = state;
    inst->worker_id = worker_id;
    inst->script.assign(script_utf8, script_len);
    if (name_utf8 != nullptr && name_len > 0U) inst->name.assign(name_utf8, name_len);
    inst->on_message = on_message;
    inst->user_ctx = user_ctx;
    {
        std::lock_guard<std::mutex> lk(state->instances_mu);
        state->instances.push_back(inst);
    }
    inst->worker_thread = std::thread(&ref_worker_thread_entry, inst);
    return inst;
}

void ref_worker_post_message(void* worker_handle,
                             const char* msg_json_utf8,
                             size_t msg_len,
                             void*) {
    auto* inst = static_cast<RefWorkerInstance*>(worker_handle);
    if (inst == nullptr || inst->terminated) return;
    {
        std::lock_guard<std::mutex> lk(inst->mu);
        inst->inbox.emplace_back(msg_json_utf8 != nullptr ? msg_json_utf8 : "", msg_len);
    }
    inst->cv.notify_one();
}

void ref_worker_terminate(void* worker_handle, void* port_ctx) {
    auto* inst = static_cast<RefWorkerInstance*>(worker_handle);
    if (inst == nullptr) return;
    auto* state = static_cast<GravityRefWorkerPoolPortState*>(port_ctx);
    if (state != nullptr) {
        std::lock_guard<std::mutex> lk(state->instances_mu);
        state->instances.erase(
            std::remove(state->instances.begin(), state->instances.end(), inst),
            state->instances.end());
    }
    {
        std::lock_guard<std::mutex> lk(inst->mu);
        inst->terminated = true;
    }
    inst->cv.notify_one();
    if (inst->worker_thread.joinable()) inst->worker_thread.join();
    delete inst;
}

} /* namespace */

extern "C" {

GravityStatus gravity_ref_ahem_font_port_init(GravityAhemFontState* state,
                                              const GravityAllocator* allocator) {
    if (state == nullptr) return GRAVITY_ERR_INVALID_ARG;
    state->allocator = allocator != nullptr ? allocator : gravity_default_allocator();
    state->text_port.measure_text = &ahem_measure_text;
    state->text_port.user_ctx = state;
    state->glyph_port.rasterize_codepoint = &ahem_rasterize_codepoint;
    state->glyph_port.free_glyph = &ahem_free_glyph;
    state->glyph_port.user_ctx = state;
    return GRAVITY_OK;
}

GravityStatus gravity_ref_manual_clock_init(GravityManualClockState* state,
                                            uint64_t initial_ms,
                                            int64_t initial_epoch_sec) {
    if (state == nullptr) return GRAVITY_ERR_INVALID_ARG;
    state->monotonic_ms = initial_ms;
    state->wall_epoch_sec = initial_epoch_sec;
    state->port.monotonic_ms = &manual_clock_ms;
    state->port.wall_epoch_sec = &manual_clock_epoch;
    state->port.user_ctx = state;
    return GRAVITY_OK;
}

GravityCanvas2DPort gravity_ref_canvas2d_port(const GravityAllocator*) {
    GravityCanvas2DPort p{};
    p.create_context = &c2d_create;
    p.destroy_context = &c2d_destroy;
    p.resize_context = &c2d_resize;
    p.clear_rect = &c2d_clear_rect;
    p.fill_rect = &c2d_fill_rect;
    p.stroke_rect = &c2d_stroke_rect;
    p.begin_path = &c2d_begin_path;
    p.move_to = &c2d_move_to;
    p.line_to = &c2d_line_to;
    p.arc = &c2d_arc;
    p.close_path = &c2d_close_path;
    p.fill_path = &c2d_fill_path;
    p.stroke_path = &c2d_stroke_path;
    p.fill_text = &c2d_fill_text;
    p.save = &c2d_save;
    p.restore = &c2d_restore;
    p.translate = &c2d_translate;
    p.rotate = &c2d_rotate;
    p.scale = &c2d_scale;
    p.read_rgba = &c2d_read_rgba;
    return p;
}

GravityWasmPort gravity_ref_wasm_port(const GravityAllocator*) {
    GravityWasmPort p{};
    p.instantiate = &wasm_instantiate;
    p.destroy_instance = &wasm_destroy;
    p.export_count = &wasm_export_count;
    p.export_name_at = &wasm_export_name_at;
    p.call_export = &wasm_call_export;
    return p;
}

GravityStatus gravity_ref_worker_port_create(GravityThreadPool* pool,
                                             const GravityScriptRuntimePort* runtime_port,
                                             const GravityAllocator* allocator,
                                             GravityRefWorkerPoolPortState** out_state) {
    if (out_state == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_state = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityRefWorkerPoolPortState),
                                      alignof(GravityRefWorkerPoolPortState));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    auto* st = new (mem) GravityRefWorkerPoolPortState();
    st->allocator = alloc;
    st->pool = pool;
    if (runtime_port != nullptr && runtime_port->create_vm != nullptr) {
        st->runtime = *runtime_port;
        st->has_runtime = true;
    }
    *out_state = st;
    return GRAVITY_OK;
}

void gravity_ref_worker_port_destroy(GravityRefWorkerPoolPortState* state) {
    if (state == nullptr) return;
    std::vector<RefWorkerInstance*> remaining;
    {
        std::lock_guard<std::mutex> lk(state->instances_mu);
        remaining = std::move(state->instances);
        state->instances.clear();
    }
    for (RefWorkerInstance* wi : remaining) {
        ref_worker_terminate(wi, nullptr);
    }
    const GravityAllocator* alloc = state->allocator;
    state->~GravityRefWorkerPoolPortState();
    gravity_free_aligned(alloc, state, sizeof(GravityRefWorkerPoolPortState),
                         alignof(GravityRefWorkerPoolPortState));
}

GravityWorkerPort gravity_ref_worker_port(GravityRefWorkerPoolPortState* state) {
    GravityWorkerPort p{};
    p.spawn = &ref_worker_spawn;
    p.post_message = &ref_worker_post_message;
    p.terminate = &ref_worker_terminate;
    p.port_ctx = state;
    return p;
}

} /* extern "C" */
