#include "gravity/engine/page.h"
#include "gravity/encoding/encoding.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct PageScriptHostState {
    GravityPage* page = nullptr;
    GravityOwnedBuffer* reentrant_write_target = nullptr;
    std::string post_parse_document_write;
    std::vector<GravityNodeId> handled_scripts;
    GravityNodeId current_script_node = GRAVITY_NODE_INVALID;
    int ignore_destructive_writes = 0;
    bool document_open_active = false;
    std::string open_stream_html;
    GravityHtmlParser* open_stream_parser = nullptr;
};

struct PageSubresourceCacheEntry {
    bool ok = false;
    std::vector<uint8_t> bytes;
};

struct PageDecodedImageUrlEntry {
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> rgba;
    bool is_svg_img_viewbox = false;
    std::vector<uint8_t> svg_source_bytes;
};

constexpr size_t kMaxSubresourceCacheEntries = 256U;
constexpr size_t kMaxSubresourceCacheBytes = 32U * 1024U * 1024U;

struct PageDecodedImage {
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    uint8_t pseudo_kind = 0U;
    std::string url_override;
    uint32_t width = 0U;
    uint32_t height = 0U;
    uint32_t intrinsic_width = 0U;
    uint32_t intrinsic_height = 0U;
    uint32_t source_width = 0U;
    uint32_t source_height = 0U;
    bool is_svg_img_viewbox = false;
    bool is_video_poster_composited = false;
    uint64_t last_svg_xml_hash = 0ULL;
    std::vector<uint8_t> svg_source_bytes;
    std::vector<uint8_t> source_rgba;
    std::vector<uint8_t> rgba;
};

enum class PageReadyState : uint8_t {
    Loading = 0U,
    Interactive = 1U,
    Complete = 2U
};

struct PageTimerTask {
    uint32_t id = 0U;
    uint32_t callback_id = 0U;
    uint64_t fire_at_ms = 0ULL;
    uint64_t interval_ms = 0ULL;
    bool repeat = false;
    bool canceled = false;
};

struct PageRafTask {
    uint32_t id = 0U;
    uint32_t callback_id = 0U;
    bool canceled = false;
};

struct PageLoadedWebFontMetric {
    std::string family;
    float ch_ratio = 0.0F;
    float lh_ratio = 0.0F;
};

struct PagePendingFetch {
    uint32_t callback_id = 0U;
    std::string url;
    std::string method;
    std::string req_headers;
    std::vector<uint8_t> req_body;
    uint8_t credentials_mode = static_cast<uint8_t>(GRAVITY_CREDENTIALS_SAME_ORIGIN);
    uint32_t reply_worker_id = 0U;
    uint32_t worker_fetch_cb_id = 0U;
    bool has_custom_origin = false;
    bool custom_opaque_origin = false;
    std::string custom_origin_url;
    bool has_referrer_policy = false;
    GravityReferrerPolicy referrer_policy = GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
};

struct PageCanvasBinding {
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    void* ctx = nullptr;
};

struct PageMediaBinding {
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    void* player = nullptr;
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> last_frame_rgba;
    double current_time_sec = 0.0;
    double duration_sec = 0.0;
};

struct PageSubframeBinding {
    GravityNodeId iframe_node = GRAVITY_NODE_INVALID;
    GravityPage* child_page = nullptr;
    std::string loaded_src;
    std::string loaded_srcdoc;
};

struct PageWorkerBinding {
    uint32_t worker_id = 0U;
    void* handle = nullptr;
    bool terminated = false;
    bool has_opaque_origin = false;
    std::string origin_url;
};

struct PageWorkerInboxMsg {
    uint32_t worker_id = 0U;
    std::string json;
};

struct PageFrameMsg {
    std::string json;
    std::string origin;
    uint32_t source_iframe_node = 0U;
};

struct PageSessionHistoryEntry {
    std::string url;
    std::string title;
    std::string state_json = "null";
    std::vector<uint8_t> html_snapshot;
    bool is_push_state = false;
};

struct PageCachedInlineSheet {
    GravityNodeId owner_parent = GRAVITY_NODE_INVALID;
    uint64_t hash = 0ULL;
    std::string css;
    GravityCssStylesheet* sheet = nullptr;
};

struct PageUnicodeRange {
    uint32_t lo = 0U;
    uint32_t hi = static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT);
};

struct PageLoadedFontFace {
    GravityFontFaceData face{};
    std::string family_lower;
    uint16_t weight = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    uint16_t weight_min = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    uint16_t weight_max = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    bool italic = false;
    std::vector<PageUnicodeRange> ranges;
};

struct PageKeyframesStyleEntry {
    GravityNodeId owner_parent = GRAVITY_NODE_INVALID;
    std::string css;
    GravityCssStylesheet* sheet = nullptr;
};

struct PageStyleCacheKey {
    bool valid = false;
    const GravityDocument* doc = nullptr;
    uint64_t dom_style_epoch = 0ULL;
    size_t node_count = 0U;
    uint64_t sheet_cache_epoch = 0ULL;
    uint64_t loaded_fonts_hash = 0ULL;
    uint64_t interaction_hash = 0ULL;
    float viewport_w = 0.0F;
    float viewport_h = 0.0F;
    float root_font_px = 0.0F;
    float animation_time_sec = 0.0F;
    bool prefers_dark = false;
    std::vector<const GravityCssStylesheet*> sheets;
    std::vector<GravityNodeId> scopes;
};

struct PageAdoptedSheetCacheEntry {
    std::string css;
    GravityCssStylesheet* sheet = nullptr;
};

struct GravityPage {
    const GravityAllocator* allocator = nullptr;
    GravityPageConfig config{};
    GravityPage* parent_page = nullptr;
    GravityNodeId host_iframe_node = GRAVITY_NODE_INVALID;
    uint32_t subframe_depth = 0U;

    GravityUrl* url = nullptr;
    GravityDocument* document = nullptr;
    GravityDocument* active_parsing_doc = nullptr;
    GravityCspPolicy* csp = nullptr;
    GravityReferrerPolicy referrer_policy = GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    std::vector<GravityCssStylesheet*> external_sheets;
    std::vector<std::pair<std::string, GravityCssStylesheet*>> external_sheet_entries;
    std::vector<std::pair<std::string, std::string>> import_map;
    std::vector<PageCachedInlineSheet> inline_sheet_cache;
    std::unordered_map<uint64_t, std::vector<size_t>> inline_sheet_index;
    std::unordered_map<GravityNodeId, PageKeyframesStyleEntry> inline_kf_node_cache;
    size_t inline_sheet_next_slot = 0U;
    uint64_t sheet_cache_epoch = 1U;
    std::vector<std::string> attempted_import_urls;
    std::vector<std::pair<GravityNodeId, std::string>> adopted_sheets;
    std::unordered_map<uint64_t, PageAdoptedSheetCacheEntry> adopted_sheet_cache;
    PageStyleCacheKey style_cache_key{};
    std::unordered_set<GravityNodeId> fired_link_load_nodes;
    std::unordered_set<GravityNodeId> fired_script_load_nodes;
    size_t last_dyn_script_scan_nodes = 0U;
    size_t last_dyn_svg_scan_nodes = 0U;
    std::vector<PageDecodedImage> decoded_images;
    std::unordered_map<std::string, PageSubresourceCacheEntry> subresource_cache;
    size_t subresource_cache_bytes = 0U;
    std::unordered_map<std::string, PageDecodedImageUrlEntry> decoded_image_url_cache;
    std::vector<PageLoadedFontFace> loaded_fonts;
    std::vector<PageLoadedWebFontMetric> loaded_font_metrics;
    std::vector<GravityStrSpan> loaded_font_spans;
    std::vector<float> loaded_font_ch_arr;
    std::vector<float> loaded_font_lh_arr;
    std::vector<std::string> attempted_font_keys;
    std::unordered_map<std::string, std::pair<float, float>> loaded_font_metric_cache;
    GravityStyleTree* styles = nullptr;
    GravityLayoutTree* layout = nullptr;
    GravityDisplayList* display_list = nullptr;
    GravityFramebuffer* framebuffer = nullptr;
    GravityDamageRegion last_damage{};
    uint64_t image_content_epoch = 1ULL;
    bool fb_rendered_valid = false;
    uint64_t rendered_dl_signature = 0ULL;
    uint32_t rendered_clear_rgba = 0U;
    GravityImageResampleFilter rendered_resample_filter = GRAVITY_IMAGE_RESAMPLE_AUTO;
    bool rendered_subpixel_glyphs = false;
    std::vector<uint64_t> prev_dl_cmd_hashes;
    std::vector<GravityRect> prev_dl_cmd_rects;
    std::string snapshot_dir;
    GravityTransportPort underlying_transport{};
    bool snapshot_transport_active = false;
    GravityScriptCoordinator* scripts = nullptr;
    PageScriptHostState script_state{};

    /* Phase 19: Event loop, interaction, scroll, canvas & media state */
    uint64_t virtual_clock_ms = 0ULL;
    bool has_smil_svg = false;
    bool transparent_fb = false;
    struct SvgFillTransition {
        GravityCssColor from_col{};
        GravityCssColor to_col{};
        uint64_t start_ms = 0ULL;
        float duration_s = 0.0F;
        uint32_t steps_n = 1U;
        bool jump_start = false;
    };
    bool has_svg_fill_snapshot = false;
    std::unordered_map<GravityNodeId, GravityCssColor> prev_svg_fills;
    std::unordered_map<GravityNodeId, SvgFillTransition> active_svg_fill_transitions;
    uint64_t load_clock_ms = 0ULL;
    std::chrono::steady_clock::time_point load_deadline{};
    bool has_load_deadline = false;
    float animation_time_sec = 0.0F;
    bool load_event_fired = false;
    PageReadyState ready_state = PageReadyState::Complete;
    std::unordered_map<GravityNodeId, std::string> fired_svg_load_hrefs;
    std::unordered_set<GravityNodeId> fired_animation_end_nodes;
    bool is_flushing_layout = false;
    bool style_needs_layout = false;
    bool layout_needs_paint = false;
    std::string document_content_type = "text/html";
    uint32_t next_timer_id = 1U;
    uint32_t next_raf_id = 1U;
    std::vector<PageTimerTask> timers;
    std::vector<PageRafTask> raf_queue;
    std::vector<uint32_t> microtask_callbacks;
    std::vector<PagePendingFetch> pending_fetches;

    GravityNodeId hovered_node = GRAVITY_NODE_INVALID;
    GravityNodeId active_node = GRAVITY_NODE_INVALID;
    GravityNodeId focused_node = GRAVITY_NODE_INVALID;
    bool focus_visible = false;
    bool last_input_keyboard = true;
    std::vector<GravityNodeId> user_interacted_nodes;
    float scroll_x_px = 0.0F;
    float scroll_y_px = 0.0F;
    std::vector<GravityScrollOffsetEntry> container_scrolls;

    std::vector<PageCanvasBinding> canvas_bindings;
    std::vector<PageMediaBinding> media_bindings;

    /* Phase 24: Session History, Multi-Doc Subframes (<iframe>), & Web Workers */
    std::vector<PageSubframeBinding> subframes;
    std::vector<PageFrameMsg> frame_inbox;
    std::vector<PageSessionHistoryEntry> session_history;
    size_t history_index = 0U;
    bool navigating_history = false;
    uint32_t next_worker_id = 1U;
    std::vector<PageWorkerBinding> workers;
    mutable std::mutex worker_mu;
    std::vector<PageWorkerInboxMsg> worker_inbox;
};

namespace {

std::string node_text_concat(const GravityDocument* doc, GravityNodeId elem) {
    std::string out;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, elem);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT) {
            const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
            if (sp.data != nullptr && sp.length > 0U) out.append(sp.data, sp.length);
        }
    }
    return out;
}

constexpr size_t kMaxExternalStylesheets = 64U;
constexpr size_t kMaxParallelSubresourceFetches =
    static_cast<size_t>(GRAVITY_PAGE_DEFAULT_MAX_SUBRESOURCE_WORKERS);
constexpr size_t kMaxImportMapEntries = 128U;
constexpr size_t kRgbaStride = 4U;

void reset_page_load_deadline(GravityPage* page) noexcept {
    if (page == nullptr) return;
    if (page->config.subresource_budget_ms > 0U) {
        page->has_load_deadline = true;
        page->load_deadline =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(page->config.subresource_budget_ms);
    } else {
        page->has_load_deadline = false;
    }
}

bool page_subresource_budget_exceeded(const GravityPage* page) noexcept {
    return page != nullptr && page->has_load_deadline &&
           std::chrono::steady_clock::now() >= page->load_deadline;
}

struct PrefetchJob {
    std::string url;
    GravityFetchMode mode = GRAVITY_FETCH_MODE_NO_CORS;
    GravityCredentialsMode credentials = GRAVITY_CREDENTIALS_SAME_ORIGIN;
    bool internal_subresource = true;
};

struct PrefetchResult {
    bool ok = false;
    std::vector<uint8_t> bytes;
};

void prefetch_subresources_parallel(GravityPage* page, const std::vector<PrefetchJob>& jobs) {
    if (page == nullptr || page->config.transport.execute == nullptr || jobs.empty()) return;
    if (page_subresource_budget_exceeded(page)) return;
    std::vector<PrefetchJob> unique_jobs;
    unique_jobs.reserve(jobs.size());
    for (const PrefetchJob& j : jobs) {
        if (j.url.empty()) continue;
        if (page->subresource_cache.find(j.url) != page->subresource_cache.end()) continue;
        bool dup = false;
        for (const PrefetchJob& u : unique_jobs) {
            if (u.url == j.url) { dup = true; break; }
        }
        if (!dup) unique_jobs.push_back(j);
    }
    if (unique_jobs.empty()) return;

    std::vector<PrefetchResult> results(unique_jobs.size());
    const bool can_parallel =
        (unique_jobs.size() >= 2U &&
         (page->allocator == nullptr || page->allocator == gravity_default_allocator()));
    const size_t configured_workers =
        (page->config.max_subresource_workers > 0U)
            ? static_cast<size_t>(page->config.max_subresource_workers)
            : ((page->config.max_connections_per_host > 0U)
                   ? std::max<size_t>(static_cast<size_t>(page->config.max_connections_per_host),
                                      kMaxParallelSubresourceFetches)
                   : kMaxParallelSubresourceFetches);
    const size_t n_workers = can_parallel
                                 ? std::min<size_t>(unique_jobs.size(), configured_workers)
                                 : 1U;
    const bool has_deadline = page->has_load_deadline;
    const auto deadline = page->load_deadline;

    const GravityTransportPort transport = page->config.transport;
    const GravityAllocator* alloc = page->allocator;
    const GravityReferrerPolicy ref_policy = page->referrer_policy;
    std::string origin_href;
    if (page->url != nullptr) {
        const GravityStrSpan sp = gravity_url_href(page->url);
        if (sp.data != nullptr && sp.length > 0U) origin_href.assign(sp.data, sp.length);
    }

    std::atomic<size_t> next_job_idx{0U};
    auto run_worker = [&]() {
        GravityUrl* thread_origin = nullptr;
        if (!origin_href.empty()) {
            (void)gravity_url_parse(origin_href.data(), origin_href.size(), nullptr, alloc,
                                    &thread_origin);
        }
        while (true) {
            if (has_deadline && std::chrono::steady_clock::now() >= deadline) break;
            const size_t i = next_job_idx.fetch_add(1U, std::memory_order_relaxed);
            if (i >= unique_jobs.size()) break;
            const PrefetchJob& job = unique_jobs[i];
            GravityHttpRequest* req = nullptr;
            if (gravity_net_request_create(GRAVITY_HTTP_GET, job.url.data(), job.url.size(), alloc,
                                           &req) != GRAVITY_OK) {
                continue;
            }
            if (thread_origin != nullptr) {
                gravity_net_request_set_origin(req, thread_origin);
                gravity_net_request_set_referrer_url(req, thread_origin);
                gravity_net_request_set_referrer_policy(req, ref_policy);
            }
            gravity_net_request_set_mode(req, job.mode, job.credentials);
            gravity_net_request_set_internal_subresource(req, job.internal_subresource);
            gravity_net_request_set_security_policies(req, nullptr, true, nullptr, 0U);
            GravityHttpResponse* resp = nullptr;
            if (gravity_net_fetch(req, &transport, alloc, &resp) == GRAVITY_OK) {
                const uint16_t hst = gravity_net_response_status(resp);
                if (hst >= GRAVITY_HTTP_STATUS_OK && hst < 300U) {
                    size_t bl = 0U;
                    const uint8_t* bd = gravity_net_response_body(resp, &bl);
                    if (bd != nullptr && bl > 0U) {
                        results[i].bytes.assign(bd, bd + bl);
                        results[i].ok = true;
                    }
                }
                gravity_net_response_destroy(resp);
            }
            gravity_net_request_destroy(req);
        }
        gravity_url_destroy(thread_origin);
    };

    if (n_workers == 1U) {
        run_worker();
    } else {
        std::vector<std::thread> workers;
        workers.reserve(n_workers);
        for (size_t w = 0U; w < n_workers; ++w) {
            workers.emplace_back(run_worker);
        }
        for (std::thread& t : workers) t.join();
    }

    for (size_t i = 0U; i < unique_jobs.size(); ++i) {
        if (page->subresource_cache.size() >= kMaxSubresourceCacheEntries) break;
        const size_t sz = results[i].bytes.size();
        if (results[i].ok && page->subresource_cache_bytes + sz <= kMaxSubresourceCacheBytes) {
            page->subresource_cache_bytes += sz;
            page->subresource_cache.emplace(
                unique_jobs[i].url,
                PageSubresourceCacheEntry{true, std::move(results[i].bytes)});
        } else if (!results[i].ok) {
            page->subresource_cache.emplace(
                unique_jobs[i].url, PageSubresourceCacheEntry{false, {}});
        }
    }
}

void parse_import_map_into_page(GravityPage* page, std::string_view json) {
    if (page == nullptr || json.empty()) return;
    auto skip_ws = [&](size_t& p) {
        while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) {
            ++p;
        }
    };
    auto read_str = [&](size_t& p, std::string& out) -> bool {
        out.clear();
        skip_ws(p);
        if (p >= json.size() || json[p] != '"') return false;
        ++p;
        while (p < json.size() && json[p] != '"') {
            if (json[p] == '\\' && p + 1U < json.size()) {
                ++p;
                const char esc = json[p++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(json[p++]);
            }
        }
        if (p >= json.size() || json[p] != '"') return false;
        ++p;
        return true;
    };
    const size_t imp_pos = json.find("\"imports\"");
    if (imp_pos == std::string_view::npos) return;
    size_t p = imp_pos + 9U;
    skip_ws(p);
    if (p >= json.size() || json[p] != ':') return;
    ++p;
    skip_ws(p);
    if (p >= json.size() || json[p] != '{') return;
    ++p;
    std::string k, v;
    while (p < json.size() && page->import_map.size() < kMaxImportMapEntries) {
        skip_ws(p);
        if (p >= json.size() || json[p] == '}') break;
        if (json[p] == ',') { ++p; continue; }
        if (!read_str(p, k)) break;
        skip_ws(p);
        if (p >= json.size() || json[p] != ':') break;
        ++p;
        if (!read_str(p, v)) break;
        if (!k.empty() && !v.empty()) {
            page->import_map.emplace_back(std::move(k), std::move(v));
        }
    }
}

std::string resolve_import_map_spec(const GravityPage* page, std::string_view spec) {
    if (page == nullptr || page->import_map.empty() || spec.empty()) return {};
    for (const auto& kv : page->import_map) {
        if (kv.first == spec) return kv.second;
    }
    size_t best_len = 0U;
    std::string best_url;
    for (const auto& kv : page->import_map) {
        if (!kv.first.empty() && kv.first.back() == '/' &&
            spec.starts_with(kv.first) && kv.first.size() > best_len) {
            best_len = kv.first.size();
            best_url = kv.second;
            best_url.append(spec.substr(kv.first.size()));
        }
    }
    return best_url;
}

/* HTML §4.8.4.3.7: Parse an image candidate string list (srcset) and select best URL
   for target device pixel ratio (1.0) and layout width (viewport width fallback). */
std::string select_srcset_candidate(std::string_view srcset,
                                    float target_dpr,
                                    float target_width_px) {
    struct SrcsetCand {
        std::string url;
        float density = 1.0F;
        bool has_width = false;
        float width_px = 0.0F;
    };
    auto is_ws = [](char c) noexcept {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
    };
    std::vector<SrcsetCand> cands;
    size_t p = 0U;
    while (p < srcset.size()) {
        while (p < srcset.size() && (is_ws(srcset[p]) || srcset[p] == ',')) ++p;
        if (p >= srcset.size()) break;
        const size_t u_start = p;
        while (p < srcset.size() && !is_ws(srcset[p])) ++p;
        std::string_view url_sv = srcset.substr(u_start, p - u_start);
        bool ended_comma = false;
        while (!url_sv.empty() && url_sv.back() == ',') {
            url_sv.remove_suffix(1U);
            ended_comma = true;
        }
        if (url_sv.empty()) continue;
        SrcsetCand cand{};
        cand.url.assign(url_sv.data(), url_sv.size());
        if (!ended_comma) {
            int paren_depth = 0;
            const size_t desc_start = p;
            while (p < srcset.size()) {
                if (srcset[p] == '(') ++paren_depth;
                else if (srcset[p] == ')' && paren_depth > 0) --paren_depth;
                else if (srcset[p] == ',' && paren_depth == 0) {
                    ++p;
                    break;
                }
                ++p;
            }
            std::string_view desc = srcset.substr(desc_start, (p > desc_start && srcset[p - 1U] == ',') ? (p - desc_start - 1U) : (p - desc_start));
            size_t dp = 0U;
            while (dp < desc.size()) {
                while (dp < desc.size() && is_ws(desc[dp])) ++dp;
                const size_t tok_s = dp;
                while (dp < desc.size() && !is_ws(desc[dp])) ++dp;
                if (dp > tok_s + 1U) {
                    const std::string_view tok = desc.substr(tok_s, dp - tok_s);
                    const char unit = tok.back();
                    if (unit == 'x' || unit == 'X' || unit == 'w' || unit == 'W') {
                        const std::string num_s(tok.substr(0U, tok.size() - 1U));
                        char* ep = nullptr;
                        const float v = std::strtof(num_s.c_str(), &ep);
                        if (ep != num_s.c_str() && *ep == '\0' && std::isfinite(v) && v > 0.0F) {
                            if (unit == 'x' || unit == 'X') {
                                cand.density = v;
                            } else {
                                cand.has_width = true;
                                cand.width_px = v;
                            }
                        }
                    }
                }
            }
        }
        cands.push_back(std::move(cand));
    }
    if (cands.empty()) return {};
    const float eff_dpr = (target_dpr > 0.0F) ? target_dpr : 1.0F;
    const float eff_w = (target_width_px > 0.0F) ? target_width_px : 1.0F;
    size_t best_idx = 0U;
    float best_score = 1e30F;
    bool found_ge = false;
    for (size_t i = 0U; i < cands.size(); ++i) {
        const float d = cands[i].has_width ? (cands[i].width_px / eff_w) : cands[i].density;
        if (d >= eff_dpr) {
            const float excess = d - eff_dpr;
            if (!found_ge || excess < best_score) {
                found_ge = true;
                best_score = excess;
                best_idx = i;
            }
        } else if (!found_ge) {
            const float deficit = eff_dpr - d;
            if (deficit < best_score) {
                best_score = deficit;
                best_idx = i;
            }
        }
    }
    return cands[best_idx].url;
}

bool is_supported_picture_source_type(std::string_view type_sv) noexcept {
    while (!type_sv.empty() && (type_sv.front() == ' ' || type_sv.front() == '\t')) {
        type_sv.remove_prefix(1U);
    }
    const size_t semi = type_sv.find(';');
    if (semi != std::string_view::npos) type_sv = type_sv.substr(0U, semi);
    while (!type_sv.empty() && (type_sv.back() == ' ' || type_sv.back() == '\t')) {
        type_sv.remove_suffix(1U);
    }
    if (type_sv.empty()) return true;
    auto eq_ci = [](std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) return false;
        for (size_t i = 0U; i < a.size(); ++i) {
            const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] + 32) : a[i];
            if (ca != b[i]) return false;
        }
        return true;
    };
    return eq_ci(type_sv, "image/png") || eq_ci(type_sv, "image/jpeg") ||
           eq_ci(type_sv, "image/jpg") || eq_ci(type_sv, "image/gif") ||
           eq_ci(type_sv, "image/webp") || eq_ci(type_sv, "image/svg+xml") ||
           eq_ci(type_sv, "image/x-icon") || eq_ci(type_sv, "image/vnd.microsoft.icon") ||
           eq_ci(type_sv, "image/bmp");
}

std::string resolve_img_effective_src(const GravityPage* page,
                                      GravityNodeId node,
                                      GravityAtom srcset_atom) {
    if (page == nullptr || page->document == nullptr) return {};
    const GravityDocument* doc = page->document;
    const GravityComputedStyleExt* cext =
        (page->styles != nullptr) ? gravity_css_style_ext_for_node(page->styles, node) : nullptr;
    if (cext != nullptr && cext->content_url[0] != '\0') {
        return std::string(cext->content_url);
    }
    const float vp_w = static_cast<float>(page->config.viewport_width);
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    /* HTML §4.8.4.3.5: If parent is <picture>, inspect preceding <source> siblings first. */
    const GravityNodeId parent = gravity_dom_node_parent(doc, node);
    if (parent != GRAVITY_NODE_INVALID &&
        gravity_dom_node_kind(doc, parent) == GRAVITY_NODE_ELEMENT) {
        const GravityStrSpan ptag = gravity_dom_node_tag_name(doc, parent);
        if (ptag.data != nullptr && ptag.length == 7U &&
            gravity_str_eq_ascii_ci(ptag, {"picture", 7U})) {
            const GravityAtom media_atom = gravity_atom_lookup(atoms, "media", 5U);
            const GravityAtom type_atom = gravity_atom_lookup(atoms, "type", 4U);
            GravityCssResolveOptions mopts = gravity_css_default_resolve_options();
            mopts.viewport_width_px = vp_w;
            mopts.viewport_height_px = static_cast<float>(page->config.viewport_height);
            mopts.prefers_dark_color_scheme = page->config.prefers_dark_color_scheme;
            for (GravityNodeId sib = gravity_dom_node_first_child(doc, parent);
                 sib != GRAVITY_NODE_INVALID && sib != node;
                 sib = gravity_dom_node_next_sibling(doc, sib)) {
                if (gravity_dom_node_kind(doc, sib) != GRAVITY_NODE_ELEMENT) continue;
                const GravityStrSpan stag = gravity_dom_node_tag_name(doc, sib);
                if (stag.data == nullptr || stag.length != 6U ||
                    !gravity_str_eq_ascii_ci(stag, {"source", 6U})) {
                    continue;
                }
                if (type_atom != GRAVITY_ATOM_INVALID) {
                    GravityStrSpan tsp{};
                    if (gravity_dom_element_get_attr(doc, sib, type_atom, &tsp) &&
                        tsp.data != nullptr && tsp.length > 0U &&
                        !is_supported_picture_source_type(std::string_view(tsp.data, tsp.length))) {
                        continue;
                    }
                }
                if (media_atom != GRAVITY_ATOM_INVALID) {
                    GravityStrSpan msp{};
                    if (gravity_dom_element_get_attr(doc, sib, media_atom, &msp) &&
                        msp.data != nullptr && msp.length > 0U &&
                        !gravity_css_eval_media_query(msp.data, msp.length, &mopts)) {
                        continue;
                    }
                }
                if (srcset_atom != GRAVITY_ATOM_INVALID) {
                    GravityStrSpan ssp{};
                    if (gravity_dom_element_get_attr(doc, sib, srcset_atom, &ssp) &&
                        ssp.data != nullptr && ssp.length > 0U) {
                        std::string chosen =
                            select_srcset_candidate(std::string_view(ssp.data, ssp.length), 1.0F, vp_w);
                        if (!chosen.empty()) return chosen;
                    }
                }
            }
        }
    }
    GravityStrSpan src{};
    if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_SRC, &src) &&
        src.data != nullptr && src.length > 0U) {
        return std::string(src.data, src.length);
    }
    if (srcset_atom != GRAVITY_ATOM_INVALID &&
        gravity_dom_element_get_attr(doc, node, srcset_atom, &src) &&
        src.data != nullptr && src.length > 0U) {
        return select_srcset_candidate(std::string_view(src.data, src.length), 1.0F, vp_w);
    }
    return {};
}

int base64_char_val(char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
    if (c >= '0' && c <= '9') return 52 + (c - '0');
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::vector<uint8_t> decode_base64(std::string_view in) {
    std::vector<uint8_t> out;
    uint32_t val = 0U;
    int bits = -8;
    for (const char c : in) {
        if (c == '=') break;
        const int d = base64_char_val(c);
        if (d < 0) continue;
        val = (val << 6U) + static_cast<uint32_t>(d);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((val >> bits) & 0xFFU));
            bits -= 8;
        }
    }
    return out;
}

int hex_digit_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool try_extract_data_uri(std::string_view uri, std::vector<uint8_t>& out_bytes) {
    if (!uri.starts_with("data:")) return false;
    /* WHATWG Fetch §6.1: data: URL processor excludes the #fragment before decoding payload. */
    const size_t hash = uri.find('#');
    if (hash != std::string_view::npos) {
        uri = uri.substr(0U, hash);
    }
    const size_t comma = uri.find(',');
    if (comma == std::string_view::npos) return false;
    const std::string_view meta = uri.substr(5U, comma - 5U);
    const std::string_view payload = uri.substr(comma + 1U);
    if (meta.ends_with(";base64")) {
        out_bytes = decode_base64(payload);
    } else {
        out_bytes.clear();
        out_bytes.reserve(payload.size());
        for (size_t i = 0U; i < payload.size(); ++i) {
            if (payload[i] == '%' && i + 2U < payload.size()) {
                const int hi = hex_digit_val(payload[i + 1U]);
                const int lo = hex_digit_val(payload[i + 2U]);
                if (hi >= 0 && lo >= 0) {
                    out_bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
                    i += 2U;
                    continue;
                }
            }
            out_bytes.push_back(static_cast<uint8_t>(payload[i]));
        }
    }
    return !out_bytes.empty();
}

bool rel_has_token_ci(GravityStrSpan rel, std::string_view needle_lower) noexcept {
    if (rel.data == nullptr || rel.length == 0U) return false;
    const std::string_view sv(rel.data, rel.length);
    size_t i = 0U;
    while (i < sv.size()) {
        while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t' || sv[i] == '\r' || sv[i] == '\n')) {
            ++i;
        }
        const size_t start = i;
        while (i < sv.size() && sv[i] != ' ' && sv[i] != '\t' && sv[i] != '\r' && sv[i] != '\n') {
            ++i;
        }
        if (i > start) {
            const std::string_view tok = sv.substr(start, i - start);
            if (tok.size() == needle_lower.size() &&
                gravity_str_eq_ascii_ci(GravityStrSpan{tok.data(), tok.size()},
                                        GravityStrSpan{needle_lower.data(), needle_lower.size()})) {
                return true;
            }
        }
    }
    return false;
}

bool page_has_opaque_origin(const GravityPage* page) noexcept {
    if (page == nullptr) return true;
    if (page->url != nullptr && gravity_url_origin(page->url).is_opaque) return true;
    const GravityPage* cur = page;
    while (cur != nullptr && cur->parent_page != nullptr &&
           cur->host_iframe_node != GRAVITY_NODE_INVALID && cur->parent_page->document != nullptr) {
        const GravityAtomTable* atoms = gravity_document_atoms_const(cur->parent_page->document);
        const GravityAtom sa = gravity_atom_lookup(atoms, "sandbox", 7U);
        if (sa != GRAVITY_ATOM_INVALID &&
            gravity_dom_element_has_attr(cur->parent_page->document, cur->host_iframe_node, sa)) {
            GravityStrSpan sval{};
            (void)gravity_dom_element_get_attr(cur->parent_page->document, cur->host_iframe_node, sa, &sval);
            if (!rel_has_token_ci(sval, "allow-same-origin")) return true;
        }
        cur = cur->parent_page;
    }
    return false;
}

bool json_extract_str_field(std::string_view json, std::string_view key, std::string& out) {
    const std::string pat = "\"" + std::string(key) + "\":\"";
    const size_t pos = json.find(pat);
    if (pos == std::string_view::npos) return false;
    size_t i = pos + pat.size();
    out.clear();
    while (i < json.size()) {
        const char ch = json[i++];
        if (ch == '\\' && i < json.size()) {
            const char esc = json[i++];
            if (esc == 'n') out.push_back('\n');
            else if (esc == 'r') out.push_back('\r');
            else if (esc == 't') out.push_back('\t');
            else out.push_back(esc);
            continue;
        }
        if (ch == '"') return true;
        out.push_back(ch);
    }
    return false;
}

bool json_extract_u32_field(std::string_view json, std::string_view key, uint32_t& out) noexcept {
    const std::string pat = "\"" + std::string(key) + "\":";
    const size_t pos = json.find(pat);
    if (pos == std::string_view::npos) return false;
    size_t i = pos + pat.size();
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t')) ++i;
    uint32_t v = 0U;
    bool any = false;
    while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
        v = v * 10U + static_cast<uint32_t>(json[i] - '0');
        any = true;
        ++i;
    }
    if (any) out = v;
    return any;
}

std::string build_worker_fetch_res_json(uint32_t cb_id,
                                        bool ok,
                                        uint16_t status,
                                        const uint8_t* body,
                                        size_t body_len) {
    std::string out = "{\"__gw_fetch_res\":{\"id\":";
    out.append(std::to_string(cb_id));
    out.append(",\"ok\":");
    out.append(ok ? "true" : "false");
    out.append(",\"status\":");
    out.append(std::to_string(status));
    out.append(",\"body\":\"");
    constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0U; i < body_len && body != nullptr; ++i) {
        const unsigned char c = body[i];
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(static_cast<char>(c)); }
        else if (c == '\n') out.append("\\n");
        else if (c == '\r') out.append("\\r");
        else if (c == '\t') out.append("\\t");
        else if (c < 0x20U) {
            out.append("\\u00");
            out.push_back(kHex[(c >> 4U) & 0xFU]);
            out.push_back(kHex[c & 0xFU]);
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    out.append("\"}}");
    return out;
}

void append_xml_escaped(std::string& dst, std::string_view src) {
    for (const char ch : src) {
        switch (ch) {
            case '&': dst.append("&amp;"); break;
            case '<': dst.append("&lt;"); break;
            case '>': dst.append("&gt;"); break;
            case '"': dst.append("&quot;"); break;
            default: dst.push_back(ch); break;
        }
    }
}

constexpr size_t kMaxForeignObjectDepth = 1U;
constexpr uint32_t kMaxForeignObjectDim = 2048U;
constexpr size_t kDeflateMaxStoredBlockLen = 65535U;
constexpr uint32_t kAdler32Mod = 65521U;
constexpr uint32_t kCrc32Poly = 0xEDB88320U;

uint32_t png_crc32(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0U; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1U) ? ((crc >> 1U) ^ kCrc32Poly) : (crc >> 1U);
        }
    }
    return ~crc;
}

uint32_t png_adler32(const uint8_t* data, size_t len) noexcept {
    uint32_t a = 1U;
    uint32_t b = 0U;
    for (size_t i = 0U; i < len; ++i) {
        a = (a + data[i]) % kAdler32Mod;
        b = (b + a) % kAdler32Mod;
    }
    return (b << 16U) | a;
}

void png_append_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
}

void png_append_chunk(std::vector<uint8_t>& out, const char tag[4], const uint8_t* data, size_t len) {
    png_append_be32(out, static_cast<uint32_t>(len));
    const size_t crc_start = out.size();
    out.insert(out.end(), tag, tag + 4U);
    if (len > 0U) out.insert(out.end(), data, data + len);
    png_append_be32(out, png_crc32(out.data() + crc_start, out.size() - crc_start));
}

std::vector<uint8_t> encode_rgba_stored_png(const uint8_t* rgba, uint32_t w, uint32_t h) {
    std::vector<uint8_t> out;
    if (rgba == nullptr || w == 0U || h == 0U) return out;
    const size_t row_bytes = static_cast<size_t>(w) * 4U;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(h) * (row_bytes + 1U));
    for (uint32_t y = 0U; y < h; ++y) {
        raw.push_back(0U); /* Filter type 0 (None) */
        const uint8_t* row = rgba + static_cast<size_t>(y) * row_bytes;
        raw.insert(raw.end(), row, row + row_bytes);
    }
    std::vector<uint8_t> zlib;
    zlib.reserve(raw.size() + 32U + (raw.size() / kDeflateMaxStoredBlockLen + 1U) * 5U);
    zlib.push_back(0x78U); /* CMF: DEFLATE, 32K window */
    zlib.push_back(0x01U); /* FLG: no dict, check bits */
    size_t pos = 0U;
    while (pos < raw.size()) {
        const size_t chunk = std::min(kDeflateMaxStoredBlockLen, raw.size() - pos);
        const bool is_last = (pos + chunk == raw.size());
        zlib.push_back(is_last ? 0x01U : 0x00U);
        const uint16_t clen = static_cast<uint16_t>(chunk);
        const uint16_t nlen = static_cast<uint16_t>(~clen);
        zlib.push_back(static_cast<uint8_t>(clen & 0xFFU));
        zlib.push_back(static_cast<uint8_t>((clen >> 8U) & 0xFFU));
        zlib.push_back(static_cast<uint8_t>(nlen & 0xFFU));
        zlib.push_back(static_cast<uint8_t>((nlen >> 8U) & 0xFFU));
        zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                    raw.begin() + static_cast<std::ptrdiff_t>(pos + chunk));
        pos += chunk;
    }
    png_append_be32(zlib, png_adler32(raw.data(), raw.size()));

    static constexpr uint8_t kPngSig[8] = {0x89U, 'P', 'N', 'G', 0x0DU, 0x0AU, 0x1AU, 0x0AU};
    out.reserve(8U + 25U + zlib.size() + 24U);
    out.insert(out.end(), kPngSig, kPngSig + 8U);
    std::array<uint8_t, 13> ihdr{};
    ihdr[0] = static_cast<uint8_t>((w >> 24U) & 0xFFU);
    ihdr[1] = static_cast<uint8_t>((w >> 16U) & 0xFFU);
    ihdr[2] = static_cast<uint8_t>((w >> 8U) & 0xFFU);
    ihdr[3] = static_cast<uint8_t>(w & 0xFFU);
    ihdr[4] = static_cast<uint8_t>((h >> 24U) & 0xFFU);
    ihdr[5] = static_cast<uint8_t>((h >> 16U) & 0xFFU);
    ihdr[6] = static_cast<uint8_t>((h >> 8U) & 0xFFU);
    ihdr[7] = static_cast<uint8_t>(h & 0xFFU);
    ihdr[8] = 8U;  /* bit depth */
    ihdr[9] = 6U;  /* color type RGBA */
    ihdr[10] = 0U; ihdr[11] = 0U; ihdr[12] = 0U;
    png_append_chunk(out, "IHDR", ihdr.data(), ihdr.size());
    png_append_chunk(out, "IDAT", zlib.data(), zlib.size());
    png_append_chunk(out, "IEND", nullptr, 0U);
    return out;
}

std::string encode_base64_str(const uint8_t* data, size_t len) {
    static constexpr char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2U) / 3U) * 4U);
    for (size_t i = 0U; i < len; i += 3U) {
        const uint32_t a = data[i];
        const uint32_t b = (i + 1U < len) ? data[i + 1U] : 0U;
        const uint32_t c = (i + 2U < len) ? data[i + 2U] : 0U;
        const uint32_t n = (a << 16U) | (b << 8U) | c;
        out.push_back(kTbl[(n >> 18U) & 63U]);
        out.push_back(kTbl[(n >> 12U) & 63U]);
        out.push_back((i + 1U < len) ? kTbl[(n >> 6U) & 63U] : '=');
        out.push_back((i + 2U < len) ? kTbl[n & 63U] : '=');
    }
    return out;
}

static GravityNodeId resolve_svg_use_target(const GravityDocument* doc, GravityNodeId use_node);

bool serialize_svg_element_xml(const GravityDocument* doc,
                               const GravityStyleTree* styles,
                               GravityNodeId svg_node,
                               std::vector<uint8_t>& out_bytes,
                               std::string_view extra_css,
                               GravityPage* host_page,
                               size_t fo_depth);

std::string rewrite_fo_svg_masks(const GravityDocument* doc,
                                 const GravityStyleTree* styles,
                                 GravityPage* host_page,
                                 const std::string& inner_html,
                                 uint32_t iw,
                                 uint32_t ih,
                                 size_t fo_depth) {
    if (doc == nullptr || inner_html.find("url(") == std::string::npos) return inner_html;
    if (inner_html.find("mask") == std::string::npos && inner_html.find("MASK") == std::string::npos) {
        return inner_html;
    }
    auto find_host_svg_id = [&](std::string_view tid) -> GravityNodeId {
        std::vector<GravityNodeId> dscan{gravity_document_root(doc)};
        while (!dscan.empty()) {
            const GravityNodeId cn = dscan.back();
            dscan.pop_back();
            if (cn == GRAVITY_NODE_INVALID) continue;
            const GravityNodeKind ck = gravity_dom_node_kind(doc, cn);
            if (ck != GRAVITY_NODE_ELEMENT && ck != GRAVITY_NODE_DOCUMENT) continue;
            const size_t ac = (ck == GRAVITY_NODE_ELEMENT) ? gravity_dom_element_attr_count(doc, cn) : 0U;
            for (size_t ai = 0U; ai < ac; ++ai) {
                GravityAttrView av{};
                if (gravity_dom_element_attr_at(doc, cn, ai, &av) &&
                    gravity_str_eq_ascii_ci(av.name_str, {"id", 2U}) &&
                    av.value.data != nullptr &&
                    std::string_view(av.value.data, av.value.length) == tid) {
                    return cn;
                }
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, cn);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                dscan.push_back(ch);
            }
        }
        return GRAVITY_NODE_INVALID;
    };
    auto has_display_none_ancestor = [&](GravityNodeId nid) -> bool {
        for (GravityNodeId ma = nid; ma != GRAVITY_NODE_INVALID; ma = gravity_dom_node_parent(doc, ma)) {
            if (styles != nullptr) {
                const GravityComputedStyle* mst = gravity_css_style_for_node(styles, ma);
                if (mst != nullptr && mst->display == GRAVITY_DISPLAY_NONE) return true;
            }
            const size_t ana = gravity_dom_element_attr_count(doc, ma);
            for (size_t aai = 0U; aai < ana; ++aai) {
                GravityAttrView aav{};
                if (!gravity_dom_element_attr_at(doc, ma, aai, &aav) || aav.value.data == nullptr) continue;
                const std::string_view vsv(aav.value.data, aav.value.length);
                if (gravity_str_eq_ascii_ci(aav.name_str, {"style", 5U})) {
                    std::string lv(vsv);
                    for (char& ch : lv) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
                    if (lv.find("display:none") != std::string::npos ||
                        lv.find("display: none") != std::string::npos) {
                        return true;
                    }
                } else if (gravity_str_eq_ascii_ci(aav.name_str, {"display", 7U}) &&
                           gravity_str_eq_ascii_ci(aav.value, {"none", 4U})) {
                    return true;
                }
            }
        }
        return false;
    };
    (void)host_page;
    constexpr uint8_t kZeroPx[4] = {0U, 0U, 0U, 0U};
    std::string out;
    out.reserve(inner_html.size());
    size_t i = 0U;
    while (i < inner_html.size()) {
        auto match_prop = [&](std::string_view prop) -> bool {
            if (i + prop.size() > inner_html.size()) return false;
            if (i > 0U) {
                const char prev = inner_html[i - 1U];
                if ((prev >= 'a' && prev <= 'z') || (prev >= 'A' && prev <= 'Z') ||
                    (prev >= '0' && prev <= '9') || prev == '-') {
                    return false;
                }
            }
            for (size_t k = 0U; k < prop.size(); ++k) {
                char c = inner_html[i + k];
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
                if (c != prop[k]) return false;
            }
            return true;
        };
        const bool is_mask_img = match_prop("mask-image:");
        const bool is_mask = !is_mask_img && match_prop("mask:");
        if (is_mask_img || is_mask) {
            const size_t prop_len = is_mask_img ? 11U : 5U;
            size_t end = inner_html.find_first_of(";\"", i + prop_len);
            if (end == std::string::npos) end = inner_html.size();
            const std::string_view val(inner_html.data() + i + prop_len, end - (i + prop_len));
            const size_t up = val.find("url(");
            const size_t cp = (up != std::string_view::npos) ? val.find(')', up + 4U) : std::string_view::npos;
            if (up != std::string_view::npos && cp != std::string_view::npos) {
                std::string_view ref = val.substr(up + 4U, cp - (up + 4U));
                while (!ref.empty() && (ref.front() == ' ' || ref.front() == '\t' || ref.front() == '\'' || ref.front() == '"')) {
                    ref.remove_prefix(1U);
                }
                while (!ref.empty() && (ref.back() == ' ' || ref.back() == '\t' || ref.back() == '\'' || ref.back() == '"')) {
                    ref.remove_suffix(1U);
                }
                if (ref.starts_with("#") && ref.size() > 1U) {
                    const std::string_view tid = ref.substr(1U);
                    const GravityNodeId found = find_host_svg_id(tid);
                    if (found == GRAVITY_NODE_INVALID ||
                        !gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, found), {"mask", 4U})) {
                        /* CSS Masking 1 §7.1: missing/invalid mask image renders transparent black. */
                        const std::vector<uint8_t> png = encode_rgba_stored_png(kZeroPx, 1U, 1U);
                        out.append("mask-image:url(data:image/png;base64,");
                        out.append(encode_base64_str(png.data(), png.size()));
                        out.push_back(')');
                        i = end;
                        continue;
                    }
                    if (has_display_none_ancestor(found)) {
                        /* FXTF css-masking-1 #245: display:none on <mask> (or ancestor) disables masking. */
                        out.append("mask-image:none");
                        i = end;
                        continue;
                    }
                    if (iw > 0U && ih > 0U) {
                        std::vector<uint8_t> sub_bytes;
                        if (serialize_svg_element_xml(doc, nullptr, found, sub_bytes, {}, nullptr, fo_depth + 1U) &&
                            !sub_bytes.empty()) {
                            std::string mxml(reinterpret_cast<const char*>(sub_bytes.data()), sub_bytes.size());
                            const size_t open_end = mxml.find('>');
                            if (open_end != std::string::npos) {
                                /* Ensure mask element keeps id="__gfm" for self-contained SVG data URI (< GRAVITY_CSS_URL_MAX). */
                                std::string open_tag = mxml.substr(0U, open_end + 1U);
                                const size_t id_pos = open_tag.find("id=");
                                if (id_pos != std::string::npos) {
                                    const size_t q0 = open_tag.find_first_of("\"'", id_pos + 3U);
                                    const size_t q1 = (q0 != std::string::npos) ? open_tag.find(open_tag[q0], q0 + 1U) : std::string::npos;
                                    if (q0 != std::string::npos && q1 != std::string::npos) {
                                        open_tag.replace(q0 + 1U, q1 - q0 - 1U, "__gfm");
                                    }
                                } else {
                                    const bool sc = (open_tag.size() >= 2U && open_tag[open_tag.size() - 2U] == '/');
                                    open_tag.insert(sc ? open_tag.size() - 2U : open_tag.size() - 1U, " id=\"__gfm\"");
                                }
                                char hdr[192]{};
                                std::snprintf(hdr, sizeof(hdr),
                                              "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%u\" height=\"%u\"><defs>",
                                              iw, ih);
                                std::string wrap_svg = hdr;
                                wrap_svg.append(open_tag);
                                wrap_svg.append(mxml.data() + open_end + 1U, mxml.size() - (open_end + 1U));
                                wrap_svg.append("</defs><rect width=\"100%\" height=\"100%\" fill=\"#fff\" mask=\"url(#__gfm)\"/></svg>");
                                const std::string b64 = encode_base64_str(
                                    reinterpret_cast<const uint8_t*>(wrap_svg.data()), wrap_svg.size());
                                if (b64.size() + 32U < static_cast<size_t>(GRAVITY_CSS_URL_MAX)) {
                                    out.append("mask-image:url(data:image/svg+xml;base64,");
                                    out.append(b64);
                                    out.push_back(')');
                                    i = end;
                                    continue;
                                }
                            }
                        }
                    }
                }
            }
        }
        out.push_back(inner_html[i++]);
    }
    return out;
}

std::string serialize_dom_children_html(const GravityDocument* doc, GravityNodeId parent) {
    struct Fr { GravityNodeId n; bool closing; };
    std::string html;
    std::vector<Fr> stk;
    std::vector<GravityNodeId> kids;
    for (GravityNodeId c = gravity_dom_node_first_child(doc, parent);
         c != GRAVITY_NODE_INVALID; c = gravity_dom_node_next_sibling(doc, c)) {
        kids.push_back(c);
    }
    for (size_t k = kids.size(); k > 0U; --k) stk.push_back(Fr{kids[k - 1U], false});
    while (!stk.empty() && html.size() < 262144U) {
        const Fr f = stk.back();
        stk.pop_back();
        const GravityNodeKind kd = gravity_dom_node_kind(doc, f.n);
        if (kd == GRAVITY_NODE_TEXT) {
            const GravityStrSpan sp = gravity_dom_node_text(doc, f.n);
            if (sp.data != nullptr && sp.length > 0U) html.append(sp.data, sp.length);
            continue;
        }
        if (kd != GRAVITY_NODE_ELEMENT) continue;
        const GravityStrSpan tn = gravity_dom_node_tag_name(doc, f.n);
        if (tn.data == nullptr || tn.length == 0U) continue;
        std::string_view tag_sv(tn.data, tn.length);
        if (tag_sv.size() > 5U &&
            (tag_sv.substr(0U, 5U) == "html:" || tag_sv.substr(0U, 5U) == "HTML:")) {
            tag_sv.remove_prefix(5U);
        } else if (tag_sv.size() > 6U &&
                   (tag_sv.substr(0U, 6U) == "xhtml:" || tag_sv.substr(0U, 6U) == "XHTML:")) {
            tag_sv.remove_prefix(6U);
        }
        if (f.closing) {
            html.append("</");
            html.append(tag_sv);
            html.push_back('>');
            continue;
        }
        html.push_back('<');
        html.append(tag_sv);
        const size_t na = gravity_dom_element_attr_count(doc, f.n);
        for (size_t ai = 0U; ai < na; ++ai) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, f.n, ai, &av) &&
                av.name_str.data != nullptr && av.name_str.length > 0U) {
                html.push_back(' ');
                html.append(av.name_str.data, av.name_str.length);
                html.append("=\"");
                if (av.value.data != nullptr && av.value.length > 0U) {
                    append_xml_escaped(html, std::string_view(av.value.data, av.value.length));
                }
                html.push_back('"');
            }
        }
        html.push_back('>');
        stk.push_back(Fr{f.n, true});
        kids.clear();
        for (GravityNodeId c = gravity_dom_node_first_child(doc, f.n);
             c != GRAVITY_NODE_INVALID; c = gravity_dom_node_next_sibling(doc, c)) {
            kids.push_back(c);
        }
        for (size_t k = kids.size(); k > 0U; --k) stk.push_back(Fr{kids[k - 1U], false});
    }
    return html;
}

std::string rewrite_fo_svg_masks(const GravityDocument* doc,
                                 const GravityStyleTree* styles,
                                 GravityPage* host_page,
                                 const std::string& inner_html,
                                 uint32_t iw,
                                 uint32_t ih,
                                 size_t fo_depth);

static GravityNodeId resolve_svg_use_target(const GravityDocument* doc, GravityNodeId use_node);

bool serialize_svg_element_xml(const GravityDocument* doc,
                               const GravityStyleTree* styles,
                               GravityNodeId svg_node,
                               std::vector<uint8_t>& out_bytes,
                               std::string_view extra_css = {},
                               GravityPage* host_page = nullptr,
                               size_t fo_depth = 0U) {
    out_bytes.clear();
    if (doc == nullptr || svg_node == GRAVITY_NODE_INVALID) return false;
    float root_fo_w = 300.0F;
    float root_fo_h = 150.0F;
    if (styles != nullptr) {
        if (const GravityComputedStyle* rcst = gravity_css_style_for_node(styles, svg_node)) {
            if (rcst->width.unit == GRAVITY_LEN_PX && rcst->width.value > 0.0F) root_fo_w = rcst->width.value;
            if (rcst->height.unit == GRAVITY_LEN_PX && rcst->height.value > 0.0F) root_fo_h = rcst->height.value;
        }
    }
    {
        const size_t rna = gravity_dom_element_attr_count(doc, svg_node);
        for (size_t ai = 0U; ai < rna; ++ai) {
            GravityAttrView av{};
            if (!gravity_dom_element_attr_at(doc, svg_node, ai, &av) ||
                av.name_str.data == nullptr || av.value.data == nullptr || av.value.length == 0U) continue;
            const std::string vs(av.value.data, av.value.length);
            if (vs.find('%') != std::string::npos) continue;
            char* ep = nullptr;
            const float fv = std::strtof(vs.c_str(), &ep);
            if (ep == vs.c_str() || fv <= 0.0F) continue;
            if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) root_fo_w = fv;
            else if (gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) root_fo_h = fv;
        }
    }
    std::unordered_map<std::string, bool> use_target_ids;
    {
        std::vector<GravityNodeId> scan;
        scan.push_back(svg_node);
        while (!scan.empty()) {
            const GravityNodeId cn = scan.back();
            scan.pop_back();
            if (cn == GRAVITY_NODE_INVALID || gravity_dom_node_kind(doc, cn) != GRAVITY_NODE_ELEMENT) continue;
            const GravityStrSpan nt = gravity_dom_node_tag_name(doc, cn);
            const size_t ac = gravity_dom_element_attr_count(doc, cn);
            if (nt.data != nullptr && gravity_str_eq_ascii_ci(nt, {"use", 3U})) {
                for (size_t ai = 0U; ai < ac; ++ai) {
                    GravityAttrView av{};
                    if (!gravity_dom_element_attr_at(doc, cn, ai, &av)) continue;
                    if (!gravity_str_eq_ascii_ci(av.name_str, {"href", 4U}) &&
                        !gravity_str_eq_ascii_ci(av.name_str, {"xlink:href", 10U})) continue;
                    if (av.value.data == nullptr || av.value.length == 0U) continue;
                    const std::string_view hv(av.value.data, av.value.length);
                    const size_t hash = hv.find('#');
                    if (hash != std::string_view::npos && hash + 1U < hv.size()) {
                        use_target_ids.emplace(std::string(hv.substr(hash + 1U)), true);
                    }
                }
            }
            for (size_t ai = 0U; ai < ac; ++ai) {
                GravityAttrView av{};
                if (!gravity_dom_element_attr_at(doc, cn, ai, &av) ||
                    av.value.data == nullptr || av.value.length == 0U) continue;
                if (gravity_str_eq_ascii_ci(av.name_str, {"mask", 4U}) ||
                    gravity_str_eq_ascii_ci(av.name_str, {"style", 5U})) {
                    const std::string_view mv(av.value.data, av.value.length);
                    const size_t up = mv.find("url(");
                    if (up != std::string_view::npos) {
                        const size_t hp = mv.find('#', up);
                        if (hp != std::string_view::npos && hp + 1U < mv.size()) {
                            size_t he = hp + 1U;
                            while (he < mv.size() && mv[he] != ')' && mv[he] != '\'' && mv[he] != '"' &&
                                   mv[he] != ' ' && mv[he] != '\t' && mv[he] != ';') ++he;
                            if (he > hp + 1U) {
                                use_target_ids.emplace(std::string(mv.substr(hp + 1U, he - hp - 1U)), true);
                            }
                        }
                    }
                }
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, cn);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                scan.push_back(ch);
            }
        }
    }
    struct Frame {
        GravityNodeId node = GRAVITY_NODE_INVALID;
        bool closing = false;
    };
    std::string xml;
    std::vector<Frame> stk;
    stk.push_back(Frame{svg_node, false});
    while (!stk.empty()) {
        const Frame fr = stk.back();
        stk.pop_back();
        if (fr.node == GRAVITY_NODE_INVALID) continue;
        const GravityNodeKind k = gravity_dom_node_kind(doc, fr.node);
        if (k == GRAVITY_NODE_TEXT) {
            const GravityStrSpan sp = gravity_dom_node_text(doc, fr.node);
            if (sp.data != nullptr && sp.length > 0U) {
                const GravityNodeId par = gravity_dom_node_parent(doc, fr.node);
                const bool in_style =
                    (par != GRAVITY_NODE_INVALID &&
                     gravity_dom_node_kind(doc, par) == GRAVITY_NODE_ELEMENT &&
                     gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, par), {"style", 5U}));
                if (in_style) {
                    xml.append(sp.data, sp.length);
                } else {
                    append_xml_escaped(xml, std::string_view(sp.data, sp.length));
                }
            }
            continue;
        }
        if (k != GRAVITY_NODE_ELEMENT) continue;
        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, fr.node);
        if (tsp.data == nullptr || tsp.length == 0U) continue;
        /* SVG 2 §5.1: <script> is non-rendered; omitting it prevents raw template markup from breaking XML serialization. */
        if (gravity_str_eq_ascii_ci(tsp, {"script", 6U})) continue;
        if (!fr.closing && host_page != nullptr && fo_depth < kMaxForeignObjectDepth &&
            gravity_str_eq_ascii_ci(tsp, {"foreignObject", 13U})) {
            float fx = 0.0F, fy = 0.0F, fw = 0.0F, fh = 0.0F;
            std::string fo_id, fo_xf, fo_clip, fo_mask, fo_op, fo_style, fo_ov;
            const size_t na = gravity_dom_element_attr_count(doc, fr.node);
            auto parse_fo_len = [](std::string_view s, float ref_sz, float& out_v) -> bool {
                const std::string str(s);
                char* ep = nullptr;
                const float v = std::strtof(str.c_str(), &ep);
                if (ep == str.c_str() || !std::isfinite(v)) return false;
                out_v = (str.find('%') != std::string::npos) ? (v * 0.01F * ref_sz) : v;
                return true;
            };
            for (size_t ai = 0U; ai < na; ++ai) {
                GravityAttrView av{};
                if (!gravity_dom_element_attr_at(doc, fr.node, ai, &av) ||
                    av.name_str.data == nullptr || av.value.data == nullptr) continue;
                const std::string_view vs(av.value.data, av.value.length);
                if (gravity_str_eq_ascii_ci(av.name_str, {"x", 1U})) (void)parse_fo_len(vs, root_fo_w, fx);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"y", 1U})) (void)parse_fo_len(vs, root_fo_h, fy);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) (void)parse_fo_len(vs, root_fo_w, fw);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) (void)parse_fo_len(vs, root_fo_h, fh);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"id", 2U})) fo_id.assign(vs);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"transform", 9U})) fo_xf.assign(vs);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"clip-path", 9U})) fo_clip.assign(vs);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"mask", 4U})) fo_mask.assign(vs);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"opacity", 7U})) fo_op.assign(vs);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"style", 5U})) fo_style.assign(vs);
                else if (gravity_str_eq_ascii_ci(av.name_str, {"overflow", 8U})) fo_ov.assign(vs);
            }
            if (fw > 0.0F && fh > 0.0F) {
                auto fo_low = [](std::string_view s) {
                    std::string r(s);
                    for (char& ch : r) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
                    return r;
                };
                const std::string fo_st_low = fo_low(fo_style);
                const bool ov_visible =
                    (fo_low(fo_ov) == "visible") ||
                    (fo_st_low.find("overflow:visible") != std::string::npos) ||
                    (fo_st_low.find("overflow: visible") != std::string::npos);
                const float ren_w = ov_visible ? std::max(fw, root_fo_w - fx) : fw;
                const float ren_h = ov_visible ? std::max(fh, root_fo_h - fy) : fh;
                const uint32_t iw = std::clamp<uint32_t>(static_cast<uint32_t>(std::ceil(ren_w)), 1U, kMaxForeignObjectDim);
                const uint32_t ih = std::clamp<uint32_t>(static_cast<uint32_t>(std::ceil(ren_h)), 1U, kMaxForeignObjectDim);
                std::string inner_html = serialize_dom_children_html(doc, fr.node);
                inner_html = rewrite_fo_svg_masks(doc, styles, host_page, inner_html, iw, ih, fo_depth);
                std::string fo_doc = "<!DOCTYPE html><html><head><style>";
                fo_doc.append(extra_css);
                fo_doc.append("html,body{margin:0!important;padding:0!important;width:100%!important;height:100%!important;background:transparent!important;}");
                /* SVG 2 §3.6 / CSS Display: inherit visibility:hidden into foreignObject so visible children paint. */
                bool fo_hidden = false;
                for (GravityNodeId anc = fr.node; anc != GRAVITY_NODE_INVALID;
                     anc = gravity_dom_node_parent(doc, anc)) {
                    if (styles != nullptr) {
                        const GravityComputedStyle* ast = gravity_css_style_for_node(styles, anc);
                        if (ast != nullptr && ast->visibility == GRAVITY_VISIBILITY_HIDDEN) {
                            fo_hidden = true;
                            break;
                        }
                    }
                    const size_t ana = gravity_dom_element_attr_count(doc, anc);
                    for (size_t aai = 0U; aai < ana; ++aai) {
                        GravityAttrView aav{};
                        if (gravity_dom_element_attr_at(doc, anc, aai, &aav) &&
                            gravity_str_eq_ascii_ci(aav.name_str, {"visibility", 10U}) &&
                            aav.value.data != nullptr &&
                            fo_low(std::string_view(aav.value.data, aav.value.length)) == "hidden") {
                            fo_hidden = true;
                            break;
                        }
                    }
                    if (fo_hidden || anc == svg_node) break;
                }
                if (fo_hidden) fo_doc.append("body{visibility:hidden;}");
                fo_doc.append("</style></head><body>");
                fo_doc.append(inner_html);
                fo_doc.append("</body></html>");
                GravityPageConfig fcfg = gravity_page_default_config();
                fcfg.viewport_width = iw;
                fcfg.viewport_height = ih;
                fcfg.image_port = host_page->config.image_port;
                fcfg.glyph_port = host_page->config.glyph_port;
                fcfg.text_port = host_page->config.text_port;
                fcfg.transport = host_page->config.transport;
                GravityPage* fp = gravity_page_create(&fcfg);
                if (fp != nullptr) {
                    /* SVG 2 §3.6: foreignObject renders over a transparent backdrop and inherits document base URL. */
                    fp->transparent_fb = true;
                    const GravityStrSpan hurl = (host_page->url != nullptr)
                                                    ? gravity_url_href(host_page->url)
                                                    : GravityStrSpan{"about:blank", 11U};
                    if (gravity_page_load_html(fp, reinterpret_cast<const uint8_t*>(fo_doc.data()),
                                               fo_doc.size(),
                                               hurl.data != nullptr ? hurl.data : "about:blank",
                                               hurl.data != nullptr ? hurl.length : 11U) == GRAVITY_OK) {
                        size_t fb_len = 0U;
                        const uint8_t* fb = gravity_framebuffer_pixels(gravity_page_framebuffer(fp), &fb_len);
                        const size_t need = static_cast<size_t>(iw) * ih * 4U;
                        if (fb != nullptr && fb_len >= need) {
                            const std::vector<uint8_t> png = encode_rgba_stored_png(fb, iw, ih);
                            if (!png.empty()) {
                                char ibuf[160]{};
                                const bool wrap = (!fo_id.empty() || !fo_xf.empty() || !fo_clip.empty() ||
                                                   !fo_mask.empty() || !fo_op.empty() || !fo_style.empty());
                                if (wrap) {
                                    xml.append("<g");
                                    if (!fo_id.empty()) { xml.append(" id=\""); append_xml_escaped(xml, fo_id); xml.push_back('"'); }
                                    if (!fo_xf.empty()) { xml.append(" transform=\""); append_xml_escaped(xml, fo_xf); xml.push_back('"'); }
                                    if (!fo_clip.empty()) { xml.append(" clip-path=\""); append_xml_escaped(xml, fo_clip); xml.push_back('"'); }
                                    if (!fo_mask.empty()) { xml.append(" mask=\""); append_xml_escaped(xml, fo_mask); xml.push_back('"'); }
                                    if (!fo_op.empty()) { xml.append(" opacity=\""); append_xml_escaped(xml, fo_op); xml.push_back('"'); }
                                    if (!fo_style.empty()) { xml.append(" style=\""); append_xml_escaped(xml, fo_style); xml.push_back('"'); }
                                    xml.push_back('>');
                                }
                                std::snprintf(ibuf, sizeof(ibuf),
                                              "<image x=\"%g\" y=\"%g\" width=\"%g\" height=\"%g\" href=\"data:image/png;base64,",
                                              fx, fy, static_cast<double>(iw), static_cast<double>(ih));
                                xml.append(ibuf);
                                xml.append(encode_base64_str(png.data(), png.size()));
                                xml.append("\"/>");
                                if (wrap) xml.append("</g>");
                            }
                        }
                    }
                    gravity_page_destroy(fp);
                }
            }
            continue;
        }
        if (fr.closing) {
            xml.append("</");
            xml.append(tsp.data, tsp.length);
            xml.push_back('>');
            continue;
        }
        xml.push_back('<');
        xml.append(tsp.data, tsp.length);
        bool has_fill_attr = false;
        bool has_color_attr = false;
        bool has_w_attr = false;
        bool has_h_attr = false;
        float deferred_pct_w = 0.0F;
        float deferred_pct_h = 0.0F;
        bool has_active_fill_tr = false;
        GravityCssColor active_fill_col{};
        if (host_page != nullptr && !host_page->active_svg_fill_transitions.empty()) {
            const auto tit = host_page->active_svg_fill_transitions.find(fr.node);
            if (tit != host_page->active_svg_fill_transitions.end()) {
                const auto& tr = tit->second;
                const float dur = tr.duration_s;
                const float elapsed = (host_page->virtual_clock_ms >= tr.start_ms)
                                          ? static_cast<float>(host_page->virtual_clock_ms - tr.start_ms) * 0.001F
                                          : 0.0F;
                if (dur > 0.0F && elapsed < dur) {
                    const float lin = std::clamp(elapsed / dur, 0.0F, 1.0F);
                    float prog = lin;
                    if (tr.steps_n > 0U) {
                        const float n_f = static_cast<float>(tr.steps_n);
                        prog = tr.jump_start ? std::min(1.0F, (std::floor(lin * n_f) + 1.0F) / n_f)
                                             : std::min(1.0F, std::floor(lin * n_f) / n_f);
                    }
                    auto lerp_u8 = [prog](uint8_t a, uint8_t b) -> uint8_t {
                        return static_cast<uint8_t>(std::clamp(
                            std::lround(static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * prog),
                            0L, 255L));
                    };
                    active_fill_col.r = lerp_u8(tr.from_col.r, tr.to_col.r);
                    active_fill_col.g = lerp_u8(tr.from_col.g, tr.to_col.g);
                    active_fill_col.b = lerp_u8(tr.from_col.b, tr.to_col.b);
                    active_fill_col.a = lerp_u8(tr.from_col.a, tr.to_col.a);
                    has_active_fill_tr = true;
                }
            }
        }
        bool emitted_style_attr = false;
        const size_t nattrs = gravity_dom_element_attr_count(doc, fr.node);
        for (size_t ai = 0U; ai < nattrs; ++ai) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, fr.node, ai, &av) &&
                av.name_str.data != nullptr && av.name_str.length > 0U) {
                const std::string_view aname(av.name_str.data, av.name_str.length);
                /* Outer <svg transform="..."> is applied as a CSS transform on the layout box per SVG 2 §8.5. */
                if (fr.node == svg_node &&
                    gravity_str_eq_ascii_ci(av.name_str, {"transform", 9U})) {
                    continue;
                }
                if (gravity_str_eq_ascii_ci(av.name_str, {"fill", 4U})) has_fill_attr = true;
                if (gravity_str_eq_ascii_ci(av.name_str, {"color", 5U})) has_color_attr = true;
                if (has_active_fill_tr && gravity_str_eq_ascii_ci(av.name_str, {"style", 5U})) {
                    emitted_style_attr = true;
                    xml.append(" style=\"");
                    if (av.value.data != nullptr && av.value.length > 0U) {
                        append_xml_escaped(xml, std::string_view(av.value.data, av.value.length));
                        xml.push_back(';');
                    }
                    char tbuf[48]{};
                    std::snprintf(tbuf, sizeof(tbuf), "fill:#%02x%02x%02x\"",
                                  static_cast<unsigned>(active_fill_col.r),
                                  static_cast<unsigned>(active_fill_col.g),
                                  static_cast<unsigned>(active_fill_col.b));
                    xml.append(tbuf);
                    continue;
                }
                const bool is_pct_root_dim =
                    (fr.node == svg_node && av.value.data != nullptr &&
                     std::string_view(av.value.data, av.value.length).find('%') != std::string_view::npos &&
                     (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U}) ||
                      gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})));
                if (is_pct_root_dim && styles != nullptr) {
                    const std::string pstr(av.value.data, av.value.length);
                    char* pep = nullptr;
                    const float pv = std::strtof(pstr.c_str(), &pep);
                    if (pep != pstr.c_str() && pv > 0.0F) {
                        if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) deferred_pct_w = pv;
                        else deferred_pct_h = pv;
                    }
                    /* Defer percentage root <svg> width/height so resolved CSS px size is emitted below. */
                    continue;
                }
                if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) has_w_attr = true;
                if (gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) has_h_attr = true;
                xml.push_back(' ');
                xml.append(aname);
                xml.append("=\"");
                if (av.value.data != nullptr && av.value.length > 0U) {
                    append_xml_escaped(xml, std::string_view(av.value.data, av.value.length));
                }
                xml.push_back('"');
            }
        }
        if (fr.node == svg_node && styles != nullptr) {
            const GravityComputedStyle* cst = gravity_css_style_for_node(styles, fr.node);
            if (cst != nullptr) {
                const float vp_w = static_cast<float>(host_page != nullptr ? host_page->config.viewport_width : 0U);
                const float vp_h = static_cast<float>(host_page != nullptr ? host_page->config.viewport_height : 0U);
                float cb_w = vp_w;
                float cb_h = vp_h;
                for (GravityNodeId anc = gravity_dom_node_parent(doc, fr.node);
                     anc != GRAVITY_NODE_INVALID;
                     anc = gravity_dom_node_parent(doc, anc)) {
                    const GravityComputedStyle* acst = gravity_css_style_for_node(styles, anc);
                    if (acst == nullptr) continue;
                    if (acst->width.unit == GRAVITY_LEN_PX && acst->width.value > 0.0F) {
                        cb_w = acst->width.value;
                        break;
                    }
                    /* CSS Sizing 4 §4.1: derive containing-block width from definite height and aspect-ratio. */
                    if (const GravityComputedStyleExt* aext = gravity_css_style_ext_for_node(styles, anc);
                        aext != nullptr && aext->has_aspect_ratio && aext->aspect_ratio > 0.0F &&
                        acst->height.unit == GRAVITY_LEN_PX && acst->height.value > 0.0F) {
                        cb_w = acst->height.value * aext->aspect_ratio;
                        break;
                    }
                }
                for (GravityNodeId anc = gravity_dom_node_parent(doc, fr.node);
                     anc != GRAVITY_NODE_INVALID;
                     anc = gravity_dom_node_parent(doc, anc)) {
                    const GravityComputedStyle* acst = gravity_css_style_for_node(styles, anc);
                    if (acst == nullptr) continue;
                    if (acst->height.unit == GRAVITY_LEN_PX && acst->height.value > 0.0F) {
                        cb_h = acst->height.value;
                        break;
                    }
                    /* CSS Sizing 4 §4.1: derive containing-block height from definite width and aspect-ratio. */
                    if (const GravityComputedStyleExt* aext = gravity_css_style_ext_for_node(styles, anc);
                        aext != nullptr && aext->has_aspect_ratio && aext->aspect_ratio > 0.0F &&
                        acst->width.unit == GRAVITY_LEN_PX && acst->width.value > 0.0F) {
                        cb_h = acst->width.value / aext->aspect_ratio;
                        break;
                    }
                }
                auto resolve_root_len = [vp_w, vp_h](const GravityCssLength& l, float cb) -> float {
                    if (l.unit == GRAVITY_LEN_PX && l.value > 0.0F) return l.value;
                    if (l.unit == GRAVITY_LEN_PERCENT && l.value > 0.0F && cb > 0.0F) {
                        return cb * (l.value * 0.01F);
                    }
                    if (l.unit == GRAVITY_LEN_VW && l.value > 0.0F && vp_w > 0.0F) {
                        return vp_w * (l.value * 0.01F);
                    }
                    if (l.unit == GRAVITY_LEN_VH && l.value > 0.0F && vp_h > 0.0F) {
                        return vp_h * (l.value * 0.01F);
                    }
                    if (l.unit == GRAVITY_LEN_VMIN && l.value > 0.0F && vp_w > 0.0F && vp_h > 0.0F) {
                        return std::min(vp_w, vp_h) * (l.value * 0.01F);
                    }
                    if (l.unit == GRAVITY_LEN_VMAX && l.value > 0.0F && vp_w > 0.0F && vp_h > 0.0F) {
                        return std::max(vp_w, vp_h) * (l.value * 0.01F);
                    }
                    return 0.0F;
                };
                float rw_px = resolve_root_len(cst->width, cb_w);
                float rh_px = resolve_root_len(cst->height, cb_h);
                if (rw_px <= 0.0F && deferred_pct_w > 0.0F && cb_w > 0.0F) {
                    rw_px = cb_w * (deferred_pct_w * 0.01F);
                }
                if (rh_px <= 0.0F && deferred_pct_h > 0.0F && cb_h > 0.0F) {
                    rh_px = cb_h * (deferred_pct_h * 0.01F);
                }
                char sbuf[48]{};
                if (!has_w_attr && rw_px > 0.0F) {
                    std::snprintf(sbuf, sizeof(sbuf), " width=\"%g\"", rw_px);
                    xml.append(sbuf);
                }
                if (!has_h_attr && rh_px > 0.0F) {
                    std::snprintf(sbuf, sizeof(sbuf), " height=\"%g\"", rh_px);
                    xml.append(sbuf);
                }
                if (!has_color_attr && cst->color.a > 0U) {
                    char cbuf[64]{};
                    if (cst->color.a >= 255U) {
                        std::snprintf(cbuf, sizeof(cbuf), " color=\"rgb(%u,%u,%u)\"",
                                      static_cast<unsigned>(cst->color.r),
                                      static_cast<unsigned>(cst->color.g),
                                      static_cast<unsigned>(cst->color.b));
                    } else {
                        const float af = static_cast<float>(cst->color.a) / 255.0F;
                        std::snprintf(cbuf, sizeof(cbuf), " color=\"rgba(%u,%u,%u,%.4g)\"",
                                      static_cast<unsigned>(cst->color.r),
                                      static_cast<unsigned>(cst->color.g),
                                      static_cast<unsigned>(cst->color.b), af);
                    }
                    xml.append(cbuf);
                }
            }
        }
        if (has_active_fill_tr) {
            has_fill_attr = true;
            if (!emitted_style_attr) {
                char tbuf[48]{};
                std::snprintf(tbuf, sizeof(tbuf), " style=\"fill:#%02x%02x%02x\"",
                              static_cast<unsigned>(active_fill_col.r),
                              static_cast<unsigned>(active_fill_col.g),
                              static_cast<unsigned>(active_fill_col.b));
                xml.append(tbuf);
            }
        }
        if (!has_fill_attr && styles != nullptr) {
            bool is_use_target_id = false;
            if (!use_target_ids.empty()) {
                const size_t ac2 = gravity_dom_element_attr_count(doc, fr.node);
                for (size_t ai2 = 0U; ai2 < ac2; ++ai2) {
                    GravityAttrView av2{};
                    if (!gravity_dom_element_attr_at(doc, fr.node, ai2, &av2)) continue;
                    if (gravity_str_eq_ascii_ci(av2.name_str, {"id", 2U}) && av2.value.data != nullptr) {
                        is_use_target_id = use_target_ids.find(std::string(av2.value.data, av2.value.length)) != use_target_ids.end();
                        break;
                    }
                }
            }
            const bool is_hovered_use_target =
                is_use_target_id && host_page != nullptr &&
                host_page->hovered_node != GRAVITY_NODE_INVALID &&
                resolve_svg_use_target(doc, host_page->hovered_node) == fr.node;
            if (!is_use_target_id || is_hovered_use_target) {
                const GravityComputedStyleExt* ex = gravity_css_style_ext_for_node(styles, fr.node);
                if (ex != nullptr && ex->has_svg_fill) {
                    char buf[64]{};
                    if (is_hovered_use_target) {
                        /* SVG 2 §5.6: preserve host :hover cascade over unhovered <style> rules. */
                        if (ex->svg_fill.a == 0U) {
                            std::snprintf(buf, sizeof(buf), " style=\"fill:none\"");
                        } else {
                            std::snprintf(buf, sizeof(buf), " style=\"fill:#%02x%02x%02x\"",
                                          static_cast<unsigned>(ex->svg_fill.r),
                                          static_cast<unsigned>(ex->svg_fill.g),
                                          static_cast<unsigned>(ex->svg_fill.b));
                        }
                    } else if (ex->svg_fill.a == 0U) {
                        std::snprintf(buf, sizeof(buf), " fill=\"none\"");
                    } else {
                        std::snprintf(buf, sizeof(buf), " fill=\"#%02x%02x%02x\"",
                                      static_cast<unsigned>(ex->svg_fill.r),
                                      static_cast<unsigned>(ex->svg_fill.g),
                                      static_cast<unsigned>(ex->svg_fill.b));
                    }
                    xml.append(buf);
                }
            }
        }
        if (fr.node == svg_node && !extra_css.empty()) {
            xml.append(" data-gravity-outer=\"1\"");
        }
        if (fr.node == svg_node && host_page != nullptr && host_page->virtual_clock_ms > 0U) {
            bool has_st = false;
            for (size_t ai = 0U; ai < nattrs; ++ai) {
                GravityAttrView av{};
                if (gravity_dom_element_attr_at(doc, fr.node, ai, &av) &&
                    gravity_str_eq_ascii_ci(av.name_str, {"data-gravity-smil-time", 22U})) {
                    has_st = true;
                    break;
                }
            }
            if (!has_st) {
                char tbuf[64]{};
                std::snprintf(tbuf, sizeof(tbuf), " data-gravity-smil-time=\"%.4f\"",
                              static_cast<double>(host_page->virtual_clock_ms) * 0.001);
                xml.append(tbuf);
            }
        }
        xml.push_back('>');
        if (fr.node == svg_node && !extra_css.empty()) {
            xml.append("<style>");
            xml.append(extra_css);
            xml.append("</style>");
        }
        if (fr.node == svg_node && !use_target_ids.empty()) {
            /* Collect ids already defined inside this <svg> subtree. */
            std::unordered_map<std::string, bool> local_ids;
            std::vector<GravityNodeId> iscan{svg_node};
            while (!iscan.empty()) {
                const GravityNodeId cn = iscan.back();
                iscan.pop_back();
                if (cn == GRAVITY_NODE_INVALID || gravity_dom_node_kind(doc, cn) != GRAVITY_NODE_ELEMENT) continue;
                const size_t ac = gravity_dom_element_attr_count(doc, cn);
                for (size_t ai = 0U; ai < ac; ++ai) {
                    GravityAttrView av{};
                    if (gravity_dom_element_attr_at(doc, cn, ai, &av) &&
                        gravity_str_eq_ascii_ci(av.name_str, {"id", 2U}) &&
                        av.value.data != nullptr && av.value.length > 0U) {
                        local_ids.emplace(std::string(av.value.data, av.value.length), true);
                        break;
                    }
                }
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, cn);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    iscan.push_back(ch);
                }
            }
            bool opened_defs = false;
            for (const auto& [tid, _] : use_target_ids) {
                if (local_ids.find(tid) != local_ids.end()) continue;
                /* Search host document for element with id == tid (supports cross-SVG <use> & <mask>). */
                GravityNodeId found = GRAVITY_NODE_INVALID;
                std::vector<GravityNodeId> dscan{gravity_document_root(doc)};
                while (!dscan.empty() && found == GRAVITY_NODE_INVALID) {
                    const GravityNodeId cn = dscan.back();
                    dscan.pop_back();
                    const GravityNodeKind ck = gravity_dom_node_kind(doc, cn);
                    if (cn == GRAVITY_NODE_INVALID ||
                        (ck != GRAVITY_NODE_ELEMENT && ck != GRAVITY_NODE_DOCUMENT)) continue;
                    const size_t ac = (ck == GRAVITY_NODE_ELEMENT) ? gravity_dom_element_attr_count(doc, cn) : 0U;
                    for (size_t ai = 0U; ai < ac; ++ai) {
                        GravityAttrView av{};
                        if (gravity_dom_element_attr_at(doc, cn, ai, &av) &&
                            gravity_str_eq_ascii_ci(av.name_str, {"id", 2U}) &&
                            av.value.data != nullptr &&
                            std::string_view(av.value.data, av.value.length) == tid) {
                            /* SVG 2 §5.6: <use> references elements in the SVG namespace. */
                            if (gravity_dom_node_namespace(doc, cn) == GRAVITY_NS_SVG) {
                                found = cn;
                                break;
                            }
                        }
                    }
                    if (found == GRAVITY_NODE_INVALID) {
                        for (GravityNodeId ch = gravity_dom_node_first_child(doc, cn);
                             ch != GRAVITY_NODE_INVALID;
                             ch = gravity_dom_node_next_sibling(doc, ch)) {
                            dscan.push_back(ch);
                        }
                    }
                }
                if (found == GRAVITY_NODE_INVALID) continue;
                std::vector<uint8_t> sub_bytes;
                if (!serialize_svg_element_xml(doc, nullptr, found, sub_bytes, {}, nullptr, fo_depth + 1U) ||
                    sub_bytes.empty()) {
                    continue;
                }
                /* FXTF css-masking-1 #245: preserve display:none when referenced <mask> lives in a display:none ancestor. */
                if (gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, found), {"mask", 4U})) {
                    bool anc_none = false;
                    for (GravityNodeId ma = gravity_dom_node_parent(doc, found);
                         ma != GRAVITY_NODE_INVALID;
                         ma = gravity_dom_node_parent(doc, ma)) {
                        if (styles != nullptr) {
                            const GravityComputedStyle* mst = gravity_css_style_for_node(styles, ma);
                            if (mst != nullptr && mst->display == GRAVITY_DISPLAY_NONE) {
                                anc_none = true;
                                break;
                            }
                        }
                    }
                    if (anc_none) {
                        std::string mxml(reinterpret_cast<const char*>(sub_bytes.data()), sub_bytes.size());
                        const size_t gt = mxml.find('>');
                        if (gt != std::string::npos && mxml.find("display=") == std::string::npos) {
                            mxml.insert((gt > 0U && mxml[gt - 1U] == '/') ? (gt - 1U) : gt, " display=\"none\"");
                            sub_bytes.assign(mxml.begin(), mxml.end());
                        }
                    }
                }
                if (!opened_defs) {
                    xml.append("<defs>");
                    opened_defs = true;
                }
                xml.append(reinterpret_cast<const char*>(sub_bytes.data()), sub_bytes.size());
            }
            if (opened_defs) xml.append("</defs>");
        }
        stk.push_back(Frame{fr.node, true});
        std::vector<GravityNodeId> rev;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, fr.node);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            rev.push_back(ch);
        }
        for (size_t ri = rev.size(); ri > 0U; --ri) {
            stk.push_back(Frame{rev[ri - 1U], false});
        }
    }
    /* CSS Viewport/Zoom on outermost <svg>: scale canvas & content with effective_zoom (inherited from ancestors). */
    if (styles != nullptr && fo_depth == 0U) {
        const GravityComputedStyleExt* zst = gravity_css_style_ext_for_node(styles, svg_node);
        const float eff_z = (zst != nullptr && zst->effective_zoom > 0.0F) ? zst->effective_zoom : 1.0F;
        if (zst != nullptr && std::fabs(eff_z - 1.0F) > 1e-4F) {
            const size_t open_gt = xml.find('>');
            const size_t close_svg = xml.rfind("</svg>");
            if (open_gt != std::string::npos && close_svg != std::string::npos && close_svg > open_gt) {
                const std::string_view open_sv(xml.data(), open_gt + 1U);
                std::string open_low(open_sv);
                for (char& ch : open_low) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
                const bool has_vb = (open_low.find("viewbox=") != std::string::npos);
                auto scale_root_attr = [&](const char* attr_lc) {
                    const std::string_view cur_sv(xml.data(), xml.find('>') + 1U);
                    std::string cur_low(cur_sv);
                    for (char& ch : cur_low) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
                    const size_t cur_gt = cur_sv.size() - 1U;
                    const size_t p = cur_low.find(std::string(" ") + attr_lc + "=");
                    if (p == std::string::npos) return;
                    const size_t q0 = xml.find('"', p);
                    const size_t q1 = (q0 != std::string::npos && q0 < cur_gt) ? xml.find('"', q0 + 1U) : std::string::npos;
                    if (q0 == std::string::npos || q1 == std::string::npos || q1 > cur_gt) return;
                    const std::string val = xml.substr(q0 + 1U, q1 - q0 - 1U);
                    if (val.find('%') != std::string::npos) return;
                    char* ep = nullptr;
                    const float fv = std::strtof(val.c_str(), &ep);
                    if (ep != val.c_str() && fv > 0.0F) {
                        char nbuf[48]{};
                        std::snprintf(nbuf, sizeof(nbuf), "%g", static_cast<double>(fv * eff_z));
                        xml.replace(q0 + 1U, q1 - q0 - 1U, nbuf);
                    }
                };
                scale_root_attr("height");
                scale_root_attr("width");
                const size_t new_gt = xml.find('>');
                const size_t new_close = xml.rfind("</svg>");
                if (!has_vb) {
                    if (new_gt != std::string::npos && new_close != std::string::npos && new_close > new_gt) {
                        char zbuf[64]{};
                        std::snprintf(zbuf, sizeof(zbuf), "<g transform=\"scale(%g)\">", static_cast<double>(eff_z));
                        xml.insert(new_close, "</g>");
                        xml.insert(new_gt + 1U, zbuf);
                    }
                }
                if (new_gt != std::string::npos) {
                    char zattr[64]{};
                    std::snprintf(zattr, sizeof(zattr), " data-gravity-zoom=\"%g\"", static_cast<double>(eff_z));
                    xml.insert((new_gt > 0U && xml[new_gt - 1U] == '/') ? (new_gt - 1U) : new_gt, zattr);
                }
            }
        }
    }
    out_bytes.assign(xml.begin(), xml.end());
    if (host_page != nullptr &&
        (xml.find("<animate") != std::string::npos || xml.find("<set") != std::string::npos ||
         xml.find("&lt;animate") != std::string::npos || xml.find("&lt;set") != std::string::npos ||
         xml.find("%3Canimate") != std::string::npos || xml.find("%3Cset") != std::string::npos ||
         xml.find("%3canimate") != std::string::npos || xml.find("%3cset") != std::string::npos)) {
        host_page->has_smil_svg = true;
    }
    return !out_bytes.empty();
}

void collect_external_links_scripts_and_imgs(const GravityDocument* doc,
                                             GravityNodeId node,
                                             const GravityCssResolveOptions* media_opts,
                                             std::vector<std::string>& stylesheet_urls,
                                             std::vector<GravityNodeId>& script_nodes,
                                             std::vector<GravityNodeId>& img_nodes) {
    if (node == GRAVITY_NODE_INVALID) return;
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT) {
        const GravityAtom tag = gravity_dom_node_local_name(doc, node);
        if (tag == GRAVITY_ATOM_LINK) {
            GravityStrSpan rel{};
            GravityStrSpan href{};
            if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_REL, &rel) &&
                gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_HREF, &href) &&
                rel_has_token_ci(rel, "stylesheet") && href.data != nullptr && href.length > 0U) {
                bool media_ok = true;
                if (media_opts != nullptr) {
                    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
                    const GravityAtom ma = gravity_atom_lookup(atoms, "media", 5U);
                    GravityStrSpan msp{};
                    if (ma != GRAVITY_ATOM_INVALID &&
                        gravity_dom_element_get_attr(doc, node, ma, &msp) &&
                        msp.data != nullptr && msp.length > 0U) {
                        media_ok = gravity_css_eval_media_query(msp.data, msp.length, media_opts);
                    }
                }
                if (media_ok) {
                    stylesheet_urls.emplace_back(href.data, href.length);
                }
            }
        } else if (tag == GRAVITY_ATOM_SCRIPT) {
            script_nodes.push_back(node);
        } else if (tag == GRAVITY_ATOM_IMG) {
            img_nodes.push_back(node);
        } else if (tag == GRAVITY_ATOM_SVG) {
            img_nodes.push_back(node);
            return;
        } else {
            const GravityStrSpan tnm = gravity_dom_node_tag_name(doc, node);
            if (tnm.data != nullptr && tnm.length == 6U &&
                gravity_str_eq_ascii_ci(tnm, {"object", 6U})) {
                const size_t na = gravity_dom_element_attr_count(doc, node);
                for (size_t ai = 0U; ai < na; ++ai) {
                    GravityAttrView av{};
                    if (gravity_dom_element_attr_at(doc, node, ai, &av) &&
                        gravity_str_eq_ascii_ci(av.name_str, {"data", 4U}) &&
                        av.value.data != nullptr && av.value.length > 0U) {
                        img_nodes.push_back(node);
                        break;
                    }
                }
            }
        }
    }
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT) {
        const GravityNodeId sr = gravity_dom_shadow_root(doc, node);
        if (sr != GRAVITY_NODE_INVALID) {
            collect_external_links_scripts_and_imgs(doc, sr, media_opts, stylesheet_urls,
                                                    script_nodes, img_nodes);
        }
    }
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        collect_external_links_scripts_and_imgs(doc, ch, media_opts, stylesheet_urls, script_nodes,
                                                img_nodes);
    }
}

constexpr uint64_t kPageFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kPageFnvPrime = 1099511628211ULL;
constexpr size_t kMaxIncrementalDirtyLeafSnapshot = 64U;
constexpr float kIncrementalDamagePadPx = 4.0F;
constexpr float kIncrementalPartialRepaintAreaRatio = 0.75F;
constexpr size_t kMaxResampledImagePixels = 4096U * 4096U;
constexpr size_t kMaxDynamicScriptWaves = 4U;

uint64_t fnv1a_mix_bytes(uint64_t h, const void* data, size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0U; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= kPageFnvPrime;
    }
    return h;
}

template <typename T>
uint64_t fnv1a_mix_val(uint64_t h, const T& v) noexcept {
    return fnv1a_mix_bytes(h, &v, sizeof(T));
}

/* Separable premultiplied-alpha high-quality resampler (Lanczos-3 / Mitchell-Netravali / Bilinear). */
float page_resample_kernel_weight(float x, GravityImageResampleFilter filt) noexcept {
    constexpr double kPi = 3.14159265358979323846;
    const float ax = std::fabs(x);
    if (filt == GRAVITY_IMAGE_RESAMPLE_LANCZOS3) {
        constexpr float kSincZeroEps = 1e-6F;
        const float a = static_cast<float>(GRAVITY_IMAGE_RESAMPLE_LANCZOS_A);
        if (ax >= a) return 0.0F;
        if (ax < kSincZeroEps) return 1.0F;
        const double px = kPi * static_cast<double>(ax);
        const double pxa = px / static_cast<double>(a);
        return static_cast<float>((std::sin(px) / px) * (std::sin(pxa) / pxa));
    }
    if (filt == GRAVITY_IMAGE_RESAMPLE_MITCHELL) {
        constexpr float kB = static_cast<float>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_B_NUM) /
                             static_cast<float>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_B_DEN);
        constexpr float kC = static_cast<float>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_C_NUM) /
                             static_cast<float>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_C_DEN);
        if (ax < 1.0F) {
            return (((12.0F - 9.0F * kB - 6.0F * kC) * ax +
                     (-18.0F + 12.0F * kB + 6.0F * kC)) * ax * ax +
                    (6.0F - 2.0F * kB)) / 6.0F;
        }
        if (ax < 2.0F) {
            return ((((-kB - 6.0F * kC) * ax + (6.0F * kB + 30.0F * kC)) * ax +
                     (-12.0F * kB - 48.0F * kC)) * ax + (8.0F * kB + 24.0F * kC)) / 6.0F;
        }
        return 0.0F;
    }
    return (ax < 1.0F) ? (1.0F - ax) : 0.0F;
}

float page_resample_kernel_radius(GravityImageResampleFilter filt) noexcept {
    if (filt == GRAVITY_IMAGE_RESAMPLE_LANCZOS3) {
        return static_cast<float>(GRAVITY_IMAGE_RESAMPLE_LANCZOS_A);
    }
    if (filt == GRAVITY_IMAGE_RESAMPLE_MITCHELL) return 2.0F;
    return 1.0F;
}

bool resample_rgba_surface(const uint8_t* src,
                           uint32_t sw,
                           uint32_t sh,
                           uint32_t dw,
                           uint32_t dh,
                           GravityImageResampleFilter filter,
                           std::vector<uint8_t>& out_rgba) {
    if (src == nullptr || sw == 0U || sh == 0U || dw == 0U || dh == 0U) return false;
    if (static_cast<uint64_t>(dw) * dh > kMaxResampledImagePixels) return false;
    size_t src_px = 0U, src_bytes = 0U, dst_px = 0U, dst_bytes = 0U, tmp_px = 0U, tmp_elems = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(sw), static_cast<size_t>(sh), &src_px) ||
        !gravity_checked_mul_size(src_px, kRgbaStride, &src_bytes) ||
        !gravity_checked_mul_size(static_cast<size_t>(dw), static_cast<size_t>(dh), &dst_px) ||
        !gravity_checked_mul_size(dst_px, kRgbaStride, &dst_bytes) ||
        !gravity_checked_mul_size(static_cast<size_t>(sh), static_cast<size_t>(dw), &tmp_px) ||
        !gravity_checked_mul_size(tmp_px, kRgbaStride, &tmp_elems)) {
        return false;
    }
    if (sw == dw && sh == dh) {
        out_rgba.assign(src, src + src_bytes);
        return true;
    }
    auto resolve_axis = [&](uint32_t in_n, uint32_t out_n) noexcept -> GravityImageResampleFilter {
        if (filter != GRAVITY_IMAGE_RESAMPLE_AUTO) return filter;
        return (out_n < in_n) ? GRAVITY_IMAGE_RESAMPLE_LANCZOS3 : GRAVITY_IMAGE_RESAMPLE_MITCHELL;
    };
    const GravityImageResampleFilter fx = resolve_axis(sw, dw);
    const GravityImageResampleFilter fy = resolve_axis(sh, dh);
    constexpr float kInv255 = 1.0F / static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    constexpr float kChannelMax = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    constexpr float kCenterHalf = 0.5F;
    constexpr float kAlphaEps = 1e-6F;

    struct TapSpan {
        uint32_t start = 0U;
        uint32_t count = 0U;
        size_t w_off = 0U;
    };
    auto build_taps = [](uint32_t in_n, uint32_t out_n, GravityImageResampleFilter flt,
                         std::vector<TapSpan>& spans, std::vector<float>& weights) {
        spans.resize(out_n);
        weights.clear();
        const float ratio = static_cast<float>(in_n) / static_cast<float>(out_n);
        const float scale = (ratio > 1.0F) ? ratio : 1.0F;
        const float radius = page_resample_kernel_radius(flt) * scale;
        const float inv_scale = 1.0F / scale;
        weights.reserve(static_cast<size_t>(out_n) *
                        static_cast<size_t>(std::ceil(radius * 2.0F) + 2.0F));
        for (uint32_t o = 0U; o < out_n; ++o) {
            const float center = (static_cast<float>(o) + kCenterHalf) * ratio - kCenterHalf;
            const int32_t left = std::max<int32_t>(0, static_cast<int32_t>(std::floor(center - radius)));
            const int32_t right = std::min<int32_t>(
                static_cast<int32_t>(in_n) - 1, static_cast<int32_t>(std::ceil(center + radius)));
            const size_t off = weights.size();
            float wsum = 0.0F;
            for (int32_t s = left; s <= right; ++s) {
                const float w = page_resample_kernel_weight((static_cast<float>(s) - center) * inv_scale, flt);
                weights.push_back(w);
                wsum += w;
            }
            const uint32_t cnt = static_cast<uint32_t>(right - left + 1);
            if (std::fabs(wsum) > kAlphaEps) {
                const float inv_sum = 1.0F / wsum;
                for (uint32_t k = 0U; k < cnt; ++k) weights[off + k] *= inv_sum;
            } else if (cnt > 0U) {
                weights[off] = 1.0F;
            }
            spans[o] = TapSpan{static_cast<uint32_t>(left), cnt, off};
        }
    };

    std::vector<TapSpan> x_spans, y_spans;
    std::vector<float> x_w, y_w;
    build_taps(sw, dw, fx, x_spans, x_w);
    build_taps(sh, dh, fy, y_spans, y_w);

    /* Horizontal pass in premultiplied linear-alpha space */
    std::vector<float> tmp(tmp_elems, 0.0F);
    for (uint32_t y = 0U; y < sh; ++y) {
        const uint8_t* srow = src + static_cast<size_t>(y) * sw * kRgbaStride;
        float* drow = tmp.data() + static_cast<size_t>(y) * dw * kRgbaStride;
        for (uint32_t x = 0U; x < dw; ++x) {
            const TapSpan& sp = x_spans[x];
            float r = 0.0F, g = 0.0F, b = 0.0F, a = 0.0F;
            for (uint32_t k = 0U; k < sp.count; ++k) {
                const float w = x_w[sp.w_off + k];
                const uint8_t* p = srow + static_cast<size_t>(sp.start + k) * kRgbaStride;
                const float pa = static_cast<float>(p[3]) * kInv255;
                r += (static_cast<float>(p[0]) * kInv255 * pa) * w;
                g += (static_cast<float>(p[1]) * kInv255 * pa) * w;
                b += (static_cast<float>(p[2]) * kInv255 * pa) * w;
                a += pa * w;
            }
            float* dst = drow + static_cast<size_t>(x) * kRgbaStride;
            dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = a;
        }
    }

    /* Vertical pass + un-premultiply */
    out_rgba.resize(dst_bytes);
    for (uint32_t y = 0U; y < dh; ++y) {
        const TapSpan& sp = y_spans[y];
        uint8_t* drow = out_rgba.data() + static_cast<size_t>(y) * dw * kRgbaStride;
        for (uint32_t x = 0U; x < dw; ++x) {
            float r = 0.0F, g = 0.0F, b = 0.0F, a = 0.0F;
            for (uint32_t k = 0U; k < sp.count; ++k) {
                const float w = y_w[sp.w_off + k];
                const float* p = tmp.data() +
                                 (static_cast<size_t>(sp.start + k) * dw + x) * kRgbaStride;
                r += p[0] * w;
                g += p[1] * w;
                b += p[2] * w;
                a += p[3] * w;
            }
            const float ac = std::clamp(a, 0.0F, 1.0F);
            float ur = 0.0F, ug = 0.0F, ub = 0.0F;
            if (ac > kAlphaEps) {
                const float inv_a = 1.0F / ac;
                ur = std::clamp(r * inv_a, 0.0F, 1.0F);
                ug = std::clamp(g * inv_a, 0.0F, 1.0F);
                ub = std::clamp(b * inv_a, 0.0F, 1.0F);
            }
            uint8_t* dst = drow + static_cast<size_t>(x) * kRgbaStride;
            dst[0] = static_cast<uint8_t>(std::lround(ur * kChannelMax));
            dst[1] = static_cast<uint8_t>(std::lround(ug * kChannelMax));
            dst[2] = static_cast<uint8_t>(std::lround(ub * kChannelMax));
            dst[3] = static_cast<uint8_t>(std::lround(ac * kChannelMax));
        }
    }
    return true;
}

/* WHATWG HTML §4.8.9: standard UA play-button badge overlay for <video controls poster="...">. */
void composite_video_poster_controls_overlay(std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) noexcept {
    constexpr uint32_t kMinVideoBadgeDim = 48U;
    constexpr float kBadgeRadiusFraction = 0.145F;
    constexpr float kBadgeMinRadiusPx = 16.0F;
    constexpr float kBadgeMaxRadiusPx = 28.0F;
    constexpr float kDiscAlpha = 0.68F;
    constexpr float kTriHalfHeightRatio = 0.40F;
    constexpr float kTriLeftRatio = -0.26F;
    constexpr float kTriRightRatio = 0.44F;
    constexpr int kAaSamples = 4;
    constexpr float kAaStep = 1.0F / static_cast<float>(kAaSamples);
    constexpr float kAaInvTotal = 1.0F / static_cast<float>(kAaSamples * kAaSamples);
    constexpr float kChannelMax = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);

    if (w < kMinVideoBadgeDim || h < kMinVideoBadgeDim ||
        rgba.size() < static_cast<size_t>(w) * h * kRgbaStride) {
        return;
    }
    const float cx = static_cast<float>(w) * 0.5F;
    const float cy = static_cast<float>(h) * 0.5F;
    const float r = std::clamp(
        static_cast<float>(std::min(w, h)) * kBadgeRadiusFraction,
        kBadgeMinRadiusPx, kBadgeMaxRadiusPx);
    const float r2 = r * r;
    const float tx0 = cx + r * kTriLeftRatio;
    const float ty0 = cy - r * kTriHalfHeightRatio;
    const float tx1 = cx + r * kTriLeftRatio;
    const float ty1 = cy + r * kTriHalfHeightRatio;
    const float tx2 = cx + r * kTriRightRatio;
    const float ty2 = cy;

    auto edge_fn = [](float ax, float ay, float bx, float by, float px, float py) noexcept {
        return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
    };
    const uint32_t x0 = static_cast<uint32_t>(std::max(0.0F, std::floor(cx - r - 2.0F)));
    const uint32_t x1 = static_cast<uint32_t>(std::min(static_cast<float>(w), std::ceil(cx + r + 2.0F)));
    const uint32_t y0 = static_cast<uint32_t>(std::max(0.0F, std::floor(cy - r - 2.0F)));
    const uint32_t y1 = static_cast<uint32_t>(std::min(static_cast<float>(h), std::ceil(cy + r + 2.0F)));

    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = x0; x < x1; ++x) {
            int disc_hits = 0;
            int tri_hits = 0;
            for (int sy = 0; sy < kAaSamples; ++sy) {
                const float py = static_cast<float>(y) + (static_cast<float>(sy) + 0.5F) * kAaStep;
                const float dy = py - cy;
                for (int sx = 0; sx < kAaSamples; ++sx) {
                    const float px = static_cast<float>(x) + (static_cast<float>(sx) + 0.5F) * kAaStep;
                    const float dx = px - cx;
                    if (dx * dx + dy * dy <= r2) {
                        ++disc_hits;
                        const float e0 = edge_fn(tx0, ty0, tx1, ty1, px, py);
                        const float e1 = edge_fn(tx1, ty1, tx2, ty2, px, py);
                        const float e2 = edge_fn(tx2, ty2, tx0, ty0, px, py);
                        if ((e0 >= 0.0F && e1 >= 0.0F && e2 >= 0.0F) ||
                            (e0 <= 0.0F && e1 <= 0.0F && e2 <= 0.0F)) {
                            ++tri_hits;
                        }
                    }
                }
            }
            if (disc_hits == 0) continue;
            uint8_t* p = rgba.data() + (static_cast<size_t>(y) * w + x) * kRgbaStride;
            const float d_cov = static_cast<float>(disc_hits) * kAaInvTotal * kDiscAlpha;
            const float inv_d = 1.0F - d_cov;
            float cr = static_cast<float>(p[0]) * inv_d;
            float cg = static_cast<float>(p[1]) * inv_d;
            float cb = static_cast<float>(p[2]) * inv_d;
            if (tri_hits > 0) {
                const float t_cov = static_cast<float>(tri_hits) * kAaInvTotal;
                const float inv_t = 1.0F - t_cov;
                cr = cr * inv_t + kChannelMax * t_cov;
                cg = cg * inv_t + kChannelMax * t_cov;
                cb = cb * inv_t + kChannelMax * t_cov;
            }
            p[0] = static_cast<uint8_t>(std::clamp(std::lround(cr), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            p[1] = static_cast<uint8_t>(std::clamp(std::lround(cg), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            p[2] = static_cast<uint8_t>(std::clamp(std::lround(cb), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            p[3] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        }
    }
}

uint64_t fnv1a_mix_rgba_bytes(uint64_t h, const uint8_t* p, uint32_t w, uint32_t h_px) noexcept {
    if (p == nullptr || w == 0U || h_px == 0U) return h;
    size_t px = 0U, nbytes = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(w), static_cast<size_t>(h_px), &px) ||
        !gravity_checked_mul_size(px, kRgbaStride, &nbytes)) {
        return h;
    }
    /* Full 64-bit word-at-a-time FNV-1a mix over entire image (zero striding blind spots). */
    const size_t nwords = nbytes / sizeof(uint64_t);
    for (size_t wi = 0U; wi < nwords; ++wi) {
        uint64_t word = 0ULL;
        std::memcpy(&word, p + wi * sizeof(uint64_t), sizeof(uint64_t));
        h ^= word;
        h *= kPageFnvPrime;
    }
    const size_t tail_off = nwords * sizeof(uint64_t);
    if (tail_off < nbytes) {
        h = fnv1a_mix_bytes(h, p + tail_off, nbytes - tail_off);
    }
    return h;
}

uint64_t hash_paint_command_full(const GravityPaintCommand& cmd) noexcept {
    uint64_t h = kPageFnvOffset;
    h = fnv1a_mix_val(h, cmd.kind);
    h = fnv1a_mix_val(h, cmd.rect);
    h = fnv1a_mix_val(h, cmd.border_widths);
    h = fnv1a_mix_bytes(h, cmd.border_styles, sizeof(cmd.border_styles));
    h = fnv1a_mix_val(h, cmd.radii);
    h = fnv1a_mix_val(h, cmd.color);
    h = fnv1a_mix_bytes(h, cmd.border_colors, sizeof(cmd.border_colors));
    h = fnv1a_mix_val(h, cmd.gradient);
    h = fnv1a_mix_val(h, cmd.box_shadow);
    h = fnv1a_mix_val(h, cmd.transform);
    h = fnv1a_mix_val(h, cmd.opacity);
    h = fnv1a_mix_val(h, cmd.font_size_px);
    h = fnv1a_mix_val(h, cmd.font_weight);
    h = fnv1a_mix_val(h, cmd.font_italic);
    if (cmd.text.data != nullptr && cmd.text.length > 0U) {
        h = fnv1a_mix_bytes(h, cmd.text.data, cmd.text.length);
    }
    if (cmd.font_family.data != nullptr && cmd.font_family.length > 0U) {
        h = fnv1a_mix_bytes(h, cmd.font_family.data, cmd.font_family.length);
    }
    h = fnv1a_mix_val(h, cmd.image_width);
    h = fnv1a_mix_val(h, cmd.image_height);
    h = fnv1a_mix_rgba_bytes(h, cmd.image_rgba, cmd.image_width, cmd.image_height);
    h = fnv1a_mix_val(h, cmd.gradient_repeating);
    h = fnv1a_mix_val(h, cmd.gradient_cx_pct);
    h = fnv1a_mix_val(h, cmd.gradient_cy_pct);
    h = fnv1a_mix_val(h, cmd.shadow_inset);
    h = fnv1a_mix_val(h, cmd.blend_mode);
    h = fnv1a_mix_val(h, cmd.filter);
    h = fnv1a_mix_val(h, cmd.clip_path);
    h = fnv1a_mix_val(h, cmd.transform_3d);
    h = fnv1a_mix_val(h, cmd.has_transform_origin);
    h = fnv1a_mix_val(h, cmd.transform_origin_x);
    h = fnv1a_mix_val(h, cmd.transform_origin_y);
    h = fnv1a_mix_val(h, cmd.text_shadow);
    h = fnv1a_mix_val(h, cmd.text_decoration_line);
    h = fnv1a_mix_val(h, cmd.has_mask);
    if (cmd.has_mask) {
        h = fnv1a_mix_val(h, cmd.mask_gradient);
        h = fnv1a_mix_val(h, cmd.mask_width);
        h = fnv1a_mix_val(h, cmd.mask_height);
        h = fnv1a_mix_rgba_bytes(h, cmd.mask_rgba, cmd.mask_width, cmd.mask_height);
        h = fnv1a_mix_val(h, cmd.mask_repeat);
        h = fnv1a_mix_val(h, cmd.mask_size_kind);
        h = fnv1a_mix_val(h, cmd.mask_pos_x_pct);
        h = fnv1a_mix_val(h, cmd.mask_pos_y_pct);
        h = fnv1a_mix_val(h, cmd.mask_pos_x_px);
        h = fnv1a_mix_val(h, cmd.mask_pos_y_px);
        h = fnv1a_mix_val(h, cmd.mask_pos_x_is_px);
        h = fnv1a_mix_val(h, cmd.mask_pos_y_is_px);
        h = fnv1a_mix_val(h, cmd.mask_size_w);
        h = fnv1a_mix_val(h, cmd.mask_size_h);
        h = fnv1a_mix_val(h, cmd.mask_mode);
        h = fnv1a_mix_val(h, cmd.mask_composite);
        h = fnv1a_mix_val(h, cmd.has_mask_clip);
        h = fnv1a_mix_val(h, cmd.mask_clip);
        h = fnv1a_mix_val(h, cmd.has_mask_origin);
        h = fnv1a_mix_val(h, cmd.mask_origin);
    }
    h = fnv1a_mix_val(h, cmd.bg_repeat);
    h = fnv1a_mix_val(h, cmd.bg_size_kind);
    h = fnv1a_mix_val(h, cmd.bg_pos_x_pct);
    h = fnv1a_mix_val(h, cmd.bg_pos_y_pct);
    h = fnv1a_mix_val(h, cmd.bg_pos_x_px);
    h = fnv1a_mix_val(h, cmd.bg_pos_y_px);
    h = fnv1a_mix_val(h, cmd.bg_pos_x_is_px);
    h = fnv1a_mix_val(h, cmd.bg_pos_y_is_px);
    h = fnv1a_mix_val(h, cmd.bg_size_w_px);
    h = fnv1a_mix_val(h, cmd.bg_size_h_px);
    h = fnv1a_mix_val(h, cmd.bg_repeat_x);
    h = fnv1a_mix_val(h, cmd.bg_repeat_y);
    h = fnv1a_mix_val(h, cmd.bg_clip);
    h = fnv1a_mix_val(h, cmd.has_bg_origin);
    h = fnv1a_mix_val(h, cmd.bg_origin);
    h = fnv1a_mix_val(h, cmd.border_image);
    h = fnv1a_mix_val(h, cmd.vertical_text);
    h = fnv1a_mix_val(h, cmd.vertical_upright);
    h = fnv1a_mix_val(h, cmd.direction);
    h = fnv1a_mix_val(h, cmd.text_stroke_width_px);
    h = fnv1a_mix_val(h, cmd.text_stroke_color);
    h = fnv1a_mix_val(h, cmd.backface_hidden);
    h = fnv1a_mix_val(h, cmd.preserve_3d);
    return h;
}

/* Compute conservative visual ink bounds covering shadow blur/spread, text stroke, and border outset. */
GravityRect compute_paint_command_visual_bounds(const GravityPaintCommand& cmd) noexcept {
    constexpr float kShadowBlurExtentFactor = 3.0F;
    GravityRect r = cmd.rect;
    if (cmd.kind == GRAVITY_PAINT_BOX_SHADOW && cmd.box_shadow.has_shadow && !cmd.shadow_inset) {
        const float blur_ext = std::max(0.0F, cmd.box_shadow.blur_px) * kShadowBlurExtentFactor;
        const float spread = std::max(0.0F, cmd.box_shadow.spread_px);
        const float pad = blur_ext + spread;
        const float sx0 = r.x + cmd.box_shadow.offset_x_px - pad;
        const float sy0 = r.y + cmd.box_shadow.offset_y_px - pad;
        const float sx1 = r.x + r.width + cmd.box_shadow.offset_x_px + pad;
        const float sy1 = r.y + r.height + cmd.box_shadow.offset_y_px + pad;
        const float x0 = std::min(r.x, sx0);
        const float y0 = std::min(r.y, sy0);
        const float x1 = std::max(r.x + r.width, sx1);
        const float y1 = std::max(r.y + r.height, sy1);
        r = GravityRect{x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
    } else if (cmd.kind == GRAVITY_PAINT_TEXT_SHADOW && cmd.text_shadow.has_shadow) {
        const float pad = std::max(0.0F, cmd.text_shadow.blur_px) * kShadowBlurExtentFactor;
        const float sx0 = r.x + cmd.text_shadow.offset_x_px - pad;
        const float sy0 = r.y + cmd.text_shadow.offset_y_px - pad;
        const float sx1 = r.x + r.width + cmd.text_shadow.offset_x_px + pad;
        const float sy1 = r.y + r.height + cmd.text_shadow.offset_y_px + pad;
        const float x0 = std::min(r.x, sx0);
        const float y0 = std::min(r.y, sy0);
        const float x1 = std::max(r.x + r.width, sx1);
        const float y1 = std::max(r.y + r.height, sy1);
        r = GravityRect{x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
    } else if (cmd.kind == GRAVITY_PAINT_DRAW_TEXT && cmd.text_stroke_width_px > 0.0F) {
        const float pad = cmd.text_stroke_width_px;
        r.x -= pad;
        r.y -= pad;
        r.width += pad * 2.0F;
        r.height += pad * 2.0F;
    } else if (cmd.kind == GRAVITY_PAINT_BORDER_IMAGE && cmd.border_image.active) {
        auto outset_px = [&](size_t side, float bw) noexcept -> float {
            const GravityCssLength ol = cmd.border_image.outset[side];
            if (ol.unit == GRAVITY_LEN_PX) return std::max(0.0F, ol.value);
            return std::max(0.0F, cmd.border_image.outset_mult[side] * bw);
        };
        const float ot = outset_px(0U, cmd.border_widths.top);
        const float or_ = outset_px(1U, cmd.border_widths.right);
        const float ob = outset_px(2U, cmd.border_widths.bottom);
        const float ol = outset_px(3U, cmd.border_widths.left);
        r.x -= ol;
        r.y -= ot;
        r.width += ol + or_;
        r.height += ot + ob;
    }
    return r;
}

bool is_scope_stack_paint_op(GravityPaintOpKind k) noexcept {
    return k == GRAVITY_PAINT_PUSH_CLIP || k == GRAVITY_PAINT_POP_CLIP ||
           k == GRAVITY_PAINT_PUSH_OPACITY || k == GRAVITY_PAINT_POP_OPACITY ||
           k == GRAVITY_PAINT_PUSH_TRANSFORM || k == GRAVITY_PAINT_POP_TRANSFORM ||
           k == GRAVITY_PAINT_PUSH_LAYER_FX || k == GRAVITY_PAINT_POP_LAYER_FX ||
           k == GRAVITY_PAINT_PUSH_CLIP_PATH || k == GRAVITY_PAINT_POP_CLIP_PATH ||
           k == GRAVITY_PAINT_PUSH_BACKDROP_FILTER || k == GRAVITY_PAINT_PUSH_PRESERVE_3D ||
           k == GRAVITY_PAINT_POP_PRESERVE_3D;
}

std::string snapshot_key_hex(GravityHttpMethod method, std::string_view href) {
    constexpr uint64_t kSecondFnvSeed = 0x9E3779B97F4A7C15ULL;
    uint64_t h1 = kPageFnvOffset;
    uint64_t h2 = kPageFnvOffset ^ kSecondFnvSeed;
    const uint32_t m = static_cast<uint32_t>(method);
    h1 = fnv1a_mix_val(h1, m);
    h1 = fnv1a_mix_bytes(h1, href.data(), href.size());
    h2 = fnv1a_mix_bytes(h2, href.data(), href.size());
    h2 = fnv1a_mix_val(h2, m);
    constexpr size_t kSnapHexBufCap = 36U;
    char buf[kSnapHexBufCap]{};
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(h1),
                  static_cast<unsigned long long>(h2));
    return std::string(buf);
}

struct SnapshotOwnedResponse {
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<GravityHttpHeaderView> views;
    std::vector<uint8_t> body;
};

void snapshot_release_response(GravityTransportResponse*, void* ctx) {
    delete static_cast<SnapshotOwnedResponse*>(ctx);
}

bool read_u32_le(const std::vector<uint8_t>& buf, size_t& pos, uint32_t& out) noexcept {
    if (pos + 4U > buf.size()) return false;
    out = static_cast<uint32_t>(buf[pos]) |
          (static_cast<uint32_t>(buf[pos + 1U]) << 8U) |
          (static_cast<uint32_t>(buf[pos + 2U]) << 16U) |
          (static_cast<uint32_t>(buf[pos + 3U]) << 24U);
    pos += 4U;
    return true;
}

void append_u32_le(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFU));
    buf.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    buf.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
    buf.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
}

bool load_snapshot_file(const std::filesystem::path& path,
                        uint16_t& out_status,
                        SnapshotOwnedResponse& out_resp) {
    constexpr uint32_t kSnapshotMagic = 0x504E5347U; /* "GSNP" */
    constexpr uint32_t kMaxSnapshotHeaders = 512U;
    constexpr std::streamoff kSnapshotMinFileBytes = 16;
    constexpr uint32_t kHttpStatusMaxValid = 999U;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    ifs.seekg(0, std::ios::end);
    const std::streamoff fsz = ifs.tellg();
    if (fsz < kSnapshotMinFileBytes || static_cast<size_t>(fsz) > kMaxSubresourceCacheBytes) return false;
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(fsz));
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), fsz)) return false;

    size_t pos = 0U;
    uint32_t magic = 0U, status_u32 = 0U, hdr_cnt = 0U, body_len = 0U;
    if (!read_u32_le(raw, pos, magic) || magic != kSnapshotMagic) return false;
    if (!read_u32_le(raw, pos, status_u32) || status_u32 > kHttpStatusMaxValid) return false;
    if (!read_u32_le(raw, pos, hdr_cnt) || hdr_cnt > kMaxSnapshotHeaders) return false;
    out_resp.headers.clear();
    out_resp.headers.reserve(hdr_cnt);
    for (uint32_t i = 0U; i < hdr_cnt; ++i) {
        uint32_t nlen = 0U, vlen = 0U;
        if (!read_u32_le(raw, pos, nlen) || pos + nlen > raw.size()) return false;
        std::string nm(reinterpret_cast<const char*>(raw.data() + pos), nlen);
        pos += nlen;
        if (!read_u32_le(raw, pos, vlen) || pos + vlen > raw.size()) return false;
        std::string vl(reinterpret_cast<const char*>(raw.data() + pos), vlen);
        pos += vlen;
        out_resp.headers.emplace_back(std::move(nm), std::move(vl));
    }
    if (!read_u32_le(raw, pos, body_len) || pos + body_len > raw.size()) return false;
    out_resp.body.assign(raw.begin() + static_cast<ptrdiff_t>(pos),
                         raw.begin() + static_cast<ptrdiff_t>(pos + body_len));
    out_resp.views.clear();
    out_resp.views.reserve(out_resp.headers.size());
    for (const auto& kv : out_resp.headers) {
        out_resp.views.push_back(GravityHttpHeaderView{
            GravityStrSpan{kv.first.data(), kv.first.size()},
            GravityStrSpan{kv.second.data(), kv.second.size()}});
    }
    out_status = static_cast<uint16_t>(status_u32);
    return true;
}

void save_snapshot_file(const std::filesystem::path& path, const GravityTransportResponse& resp) {
    constexpr uint32_t kSnapshotMagic = 0x504E5347U; /* "GSNP" */
    constexpr size_t kSnapshotHeaderReserveBytes = 64U;
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::vector<uint8_t> raw;
    raw.reserve(kSnapshotHeaderReserveBytes + resp.body_len);
    append_u32_le(raw, kSnapshotMagic);
    append_u32_le(raw, static_cast<uint32_t>(resp.status_code));
    append_u32_le(raw, static_cast<uint32_t>(resp.header_count));
    for (size_t i = 0U; i < resp.header_count; ++i) {
        const uint32_t nlen = static_cast<uint32_t>(resp.headers[i].name.length);
        const uint32_t vlen = static_cast<uint32_t>(resp.headers[i].value.length);
        append_u32_le(raw, nlen);
        if (nlen > 0U && resp.headers[i].name.data != nullptr) {
            raw.insert(raw.end(),
                       reinterpret_cast<const uint8_t*>(resp.headers[i].name.data),
                       reinterpret_cast<const uint8_t*>(resp.headers[i].name.data) + nlen);
        }
        append_u32_le(raw, vlen);
        if (vlen > 0U && resp.headers[i].value.data != nullptr) {
            raw.insert(raw.end(),
                       reinterpret_cast<const uint8_t*>(resp.headers[i].value.data),
                       reinterpret_cast<const uint8_t*>(resp.headers[i].value.data) + vlen);
        }
    }
    append_u32_le(raw, static_cast<uint32_t>(resp.body_len));
    if (resp.body != nullptr && resp.body_len > 0U) {
        raw.insert(raw.end(), resp.body, resp.body + resp.body_len);
    }
    /* Serialize snapshot writes and commit via unique temp file + atomic rename so parallel
       subresource fetches for the same URL can never tear or truncate .gsnap files. */
    static std::mutex g_snapshot_io_mu;
    static std::atomic<uint64_t> g_snapshot_tmp_seq{0ULL};
    std::lock_guard<std::mutex> lock(g_snapshot_io_mu);
    const uint64_t seq = g_snapshot_tmp_seq.fetch_add(1ULL, std::memory_order_relaxed);
    std::filesystem::path tmp_path = path;
    tmp_path += ".tmp." + std::to_string(seq);
    bool wrote_ok = false;
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (ofs) {
            ofs.write(reinterpret_cast<const char*>(raw.data()),
                      static_cast<std::streamsize>(raw.size()));
            ofs.flush();
            wrote_ok = ofs.good();
        }
    }
    if (wrote_ok) {
        std::filesystem::rename(tmp_path, path, ec);
        if (ec) {
            /* Windows rename may fail if destination already exists from another worker. */
            std::filesystem::remove(tmp_path, ec);
        }
    } else {
        std::filesystem::remove(tmp_path, ec);
    }
}

GravityStatus snapshot_transport_execute(const GravityTransportRequest* req,
                                         GravityTransportResponse* out_resp,
                                         void* user_ctx) {
    auto* page = static_cast<GravityPage*>(user_ctx);
    if (page == nullptr || req == nullptr || req->url == nullptr || out_resp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravityStrSpan hsp = gravity_url_href(req->url);
    const std::string_view href(hsp.data != nullptr ? hsp.data : "", hsp.length);
    const std::filesystem::path snap_path =
        std::filesystem::path(page->snapshot_dir) / (snapshot_key_hex(req->method, href) + ".gsnap");
    auto* owned = new (std::nothrow) SnapshotOwnedResponse();
    if (owned == nullptr) return GRAVITY_ERR_OOM;
    uint16_t status_code = 0U;
    if (load_snapshot_file(snap_path, status_code, *owned)) {
        std::memset(out_resp, 0, sizeof(*out_resp));
        out_resp->status_code = status_code;
        out_resp->headers = owned->views.empty() ? nullptr : owned->views.data();
        out_resp->header_count = owned->views.size();
        out_resp->body = owned->body.empty() ? nullptr : owned->body.data();
        out_resp->body_len = owned->body.size();
        out_resp->release = &snapshot_release_response;
        out_resp->release_ctx = owned;
        return GRAVITY_OK;
    }
    delete owned;
    if (page->underlying_transport.execute == nullptr) {
        return GRAVITY_ERR_NOT_FOUND;
    }
    const GravityStatus st = page->underlying_transport.execute(
        req, out_resp, page->underlying_transport.user_ctx);
    if (st == GRAVITY_OK) {
        save_snapshot_file(snap_path, *out_resp);
    }
    return st;
}

void clear_pipeline_artifacts(GravityPage* page, bool keep_document_and_url) {
    gravity_display_list_destroy(page->display_list);
    page->display_list = nullptr;

    gravity_css_style_tree_destroy(page->styles);
    page->styles = nullptr;
    page->style_cache_key.valid = false;
    page->fb_rendered_valid = false;
    page->prev_dl_cmd_hashes.clear();
    page->prev_dl_cmd_rects.clear();

    if (!keep_document_and_url) {
        gravity_layout_destroy(page->layout);
        page->layout = nullptr;

        for (GravityCssStylesheet* s : page->external_sheets) {
            gravity_css_stylesheet_destroy(s);
        }
        page->external_sheets.clear();
        page->external_sheet_entries.clear();
        for (const PageCachedInlineSheet& cs : page->inline_sheet_cache) {
            gravity_css_stylesheet_destroy(cs.sheet);
        }
        page->inline_sheet_cache.clear();
        page->inline_sheet_index.clear();
        for (const auto& kv : page->inline_kf_node_cache) {
            gravity_css_stylesheet_destroy(kv.second.sheet);
        }
        page->inline_kf_node_cache.clear();
        page->inline_sheet_next_slot = 0U;
        page->sheet_cache_epoch += 1U;
        page->attempted_import_urls.clear();
        page->import_map.clear();
        page->has_svg_fill_snapshot = false;
        page->prev_svg_fills.clear();
        page->active_svg_fill_transitions.clear();
        page->adopted_sheets.clear();
        for (const auto& kv : page->adopted_sheet_cache) {
            gravity_css_stylesheet_destroy(kv.second.sheet);
        }
        page->adopted_sheet_cache.clear();
        page->fired_link_load_nodes.clear();
        page->fired_script_load_nodes.clear();
        page->last_dyn_script_scan_nodes = 0U;
        page->last_dyn_svg_scan_nodes = 0U;
        page->decoded_images.clear();
        page->subresource_cache.clear();
        page->subresource_cache_bytes = 0U;
        page->decoded_image_url_cache.clear();
        for (PageLoadedFontFace& ff : page->loaded_fonts) {
            if (page->config.font_loader_port.unload_font != nullptr) {
                page->config.font_loader_port.unload_font(&ff.face, page->config.font_loader_port.user_ctx);
            }
        }
        page->loaded_fonts.clear();
        page->loaded_font_metrics.clear();
        page->loaded_font_metric_cache.clear();
        page->loaded_font_spans.clear();
        page->loaded_font_ch_arr.clear();
        page->loaded_font_lh_arr.clear();
        page->attempted_font_keys.clear();

        gravity_html_parser_destroy(page->script_state.open_stream_parser);
        page->script_state.open_stream_parser = nullptr;

        gravity_script_coordinator_destroy(page->scripts);
        page->scripts = nullptr;

        gravity_csp_destroy(page->csp);
        page->csp = nullptr;

        gravity_document_destroy(page->document);
        page->document = nullptr;

        gravity_url_destroy(page->url);
        page->url = nullptr;

        for (PageCanvasBinding& cb : page->canvas_bindings) {
            if (cb.ctx != nullptr && page->config.canvas2d_port.destroy_context != nullptr) {
                page->config.canvas2d_port.destroy_context(cb.ctx, page->config.canvas2d_port.port_ctx);
            }
        }
        page->canvas_bindings.clear();
        for (PageMediaBinding& mb : page->media_bindings) {
            if (mb.player != nullptr && page->config.media_port.destroy_player != nullptr) {
                page->config.media_port.destroy_player(mb.player, page->config.media_port.port_ctx);
            }
        }
        page->media_bindings.clear();
        for (PageWorkerBinding& wb : page->workers) {
            if (wb.handle != nullptr && !wb.terminated && page->config.worker_port.terminate != nullptr) {
                page->config.worker_port.terminate(wb.handle, page->config.worker_port.port_ctx);
                wb.terminated = true;
            }
        }
        page->workers.clear();
        {
            std::lock_guard<std::mutex> lk(page->worker_mu);
            page->worker_inbox.clear();
        }
        for (PageSubframeBinding& sf : page->subframes) {
            gravity_page_destroy(sf.child_page);
            sf.child_page = nullptr;
        }
        page->subframes.clear();
        page->frame_inbox.clear();
        page->timers.clear();
        page->raf_queue.clear();
        page->microtask_callbacks.clear();
        page->pending_fetches.clear();
        page->hovered_node = GRAVITY_NODE_INVALID;
        page->active_node = GRAVITY_NODE_INVALID;
        page->focused_node = GRAVITY_NODE_INVALID;
        page->focus_visible = false;
        page->last_input_keyboard = true;
        page->user_interacted_nodes.clear();
        page->scroll_x_px = 0.0F;
        page->scroll_y_px = 0.0F;
        page->container_scrolls.clear();
        page->animation_time_sec = 0.0F;
        page->load_event_fired = false;
        page->fired_svg_load_hrefs.clear();
        page->fired_animation_end_nodes.clear();
    }
}

uint64_t current_clock_ms(const GravityPage* page) noexcept {
    if (page == nullptr) return 0ULL;
    if (page->config.clock_port.monotonic_ms != nullptr) {
        return page->config.clock_port.monotonic_ms(page->config.clock_port.user_ctx);
    }
    const GravityClockPort* def = gravity_default_clock_port();
    if (def != nullptr && def->monotonic_ms != nullptr) {
        return def->monotonic_ms(def->user_ctx);
    }
    return page->virtual_clock_ms;
}

bool is_node_text_input_like(const GravityDocument* doc, GravityNodeId node) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return false;
    }
    const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, node);
    if (tag_sp.data == nullptr) return false;
    const std::string_view tag(tag_sp.data, tag_sp.length);
    auto eq_ci = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0U; i < a.size(); ++i) {
            unsigned char ca = static_cast<unsigned char>(a[i]);
            unsigned char cb = static_cast<unsigned char>(b[i]);
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + ('a' - 'A'));
            if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + ('a' - 'A'));
            if (ca != cb) return false;
        }
        return true;
    };
    if (eq_ci(tag, "textarea")) return true;
    GravityAtomTable* atoms = gravity_document_atoms(const_cast<GravityDocument*>(doc));
    if (eq_ci(tag, "input")) {
        const GravityAtom type_atom = gravity_atom_lookup(atoms, "type", 4U);
        GravityStrSpan tp_sp{};
        if (type_atom == GRAVITY_ATOM_NONE ||
            !gravity_dom_element_get_attr(doc, node, type_atom, &tp_sp) ||
            tp_sp.data == nullptr || tp_sp.length == 0U) {
            return true;
        }
        const std::string_view tp(tp_sp.data, tp_sp.length);
        return eq_ci(tp, "text") || eq_ci(tp, "search") || eq_ci(tp, "url") ||
               eq_ci(tp, "tel") || eq_ci(tp, "email") || eq_ci(tp, "password") ||
               eq_ci(tp, "number");
    }
    const GravityAtom ce_atom = gravity_atom_lookup(atoms, "contenteditable", 15U);
    GravityStrSpan ce_sp{};
    if (ce_atom != GRAVITY_ATOM_NONE &&
        gravity_dom_element_get_attr(doc, node, ce_atom, &ce_sp) &&
        ce_sp.data != nullptr) {
        const std::string_view ce(ce_sp.data, ce_sp.length);
        return ce.empty() || eq_ci(ce, "true") || eq_ci(ce, "plaintext-only");
    }
    return false;
}

static GravityNodeId resolve_svg_use_target(const GravityDocument* doc, GravityNodeId use_node) {
    if (doc == nullptr || use_node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, use_node) != GRAVITY_NODE_ELEMENT ||
        !gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, use_node), {"use", 3U})) {
        return GRAVITY_NODE_INVALID;
    }
    const size_t ac = gravity_dom_element_attr_count(doc, use_node);
    std::string_view href_sv;
    for (size_t ai = 0U; ai < ac; ++ai) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, use_node, ai, &av) ||
            av.value.data == nullptr || av.value.length == 0U) {
            continue;
        }
        if (gravity_str_eq_ascii_ci(av.name_str, {"href", 4U}) ||
            gravity_str_eq_ascii_ci(av.name_str, {"xlink:href", 10U})) {
            href_sv = std::string_view(av.value.data, av.value.length);
            break;
        }
    }
    const size_t hash = href_sv.find('#');
    if (hash == std::string_view::npos || hash + 1U >= href_sv.size()) return GRAVITY_NODE_INVALID;
    const std::string_view tid = href_sv.substr(hash + 1U);
    const size_t ncnt = gravity_document_node_count(doc);
    for (size_t id = 1U; id <= ncnt; ++id) {
        const GravityNodeId cn = static_cast<GravityNodeId>(id);
        if (gravity_dom_node_kind(doc, cn) != GRAVITY_NODE_ELEMENT) continue;
        if (gravity_dom_node_namespace(doc, cn) != GRAVITY_NS_SVG) continue;
        const size_t cac = gravity_dom_element_attr_count(doc, cn);
        for (size_t ai = 0U; ai < cac; ++ai) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, cn, ai, &av) &&
                gravity_str_eq_ascii_ci(av.name_str, {"id", 2U}) &&
                av.value.data != nullptr &&
                std::string_view(av.value.data, av.value.length) == tid) {
                return cn;
            }
        }
    }
    return GRAVITY_NODE_INVALID;
}

static bool svg_elem_attr_num(const GravityDocument* doc,
                              GravityNodeId el,
                              std::string_view name,
                              float& out_v) {
    const size_t ac = gravity_dom_element_attr_count(doc, el);
    for (size_t ai = 0U; ai < ac; ++ai) {
        GravityAttrView av{};
        if (gravity_dom_element_attr_at(doc, el, ai, &av) &&
            gravity_str_eq_ascii_ci(av.name_str, {name.data(), name.size()}) &&
            av.value.data != nullptr && av.value.length > 0U) {
            const std::string vs(av.value.data, av.value.length);
            char* ep = nullptr;
            const float v = std::strtof(vs.c_str(), &ep);
            if (ep != vs.c_str() && std::isfinite(v)) {
                out_v = v;
                return true;
            }
        }
    }
    return false;
}

static bool svg_shape_hits_point(const GravityDocument* doc,
                                 const GravityStyleTree* styles,
                                 GravityNodeId el,
                                 float lx,
                                 float ly,
                                 size_t depth = 0U) {
    static constexpr size_t kMaxUseHitDepth = 8U;
    if (doc == nullptr || el == GRAVITY_NODE_INVALID || depth > kMaxUseHitDepth ||
        gravity_dom_node_kind(doc, el) != GRAVITY_NODE_ELEMENT) {
        return false;
    }
    const GravityStrSpan tag = gravity_dom_node_tag_name(doc, el);
    if (tag.data == nullptr || tag.length == 0U) return false;
    if (gravity_str_eq_ascii_ci(tag, {"use", 3U})) {
        float ux = 0.0F, uy = 0.0F;
        (void)svg_elem_attr_num(doc, el, "x", ux);
        (void)svg_elem_attr_num(doc, el, "y", uy);
        const GravityNodeId tgt = resolve_svg_use_target(doc, el);
        return tgt != GRAVITY_NODE_INVALID &&
               svg_shape_hits_point(doc, styles, tgt, lx - ux, ly - uy, depth + 1U);
    }
    if (gravity_str_eq_ascii_ci(tag, {"rect", 4U})) {
        float rx = 0.0F, ry = 0.0F, rw = 0.0F, rh = 0.0F;
        (void)svg_elem_attr_num(doc, el, "x", rx);
        (void)svg_elem_attr_num(doc, el, "y", ry);
        const bool hw = svg_elem_attr_num(doc, el, "width", rw);
        const bool hh = svg_elem_attr_num(doc, el, "height", rh);
        if (styles != nullptr) {
            if (const GravityComputedStyle* st = gravity_css_style_for_node(styles, el)) {
                if (!hw && st->width.unit == GRAVITY_LEN_PX && st->width.value > 0.0F) rw = st->width.value;
                if (!hh && st->height.unit == GRAVITY_LEN_PX && st->height.value > 0.0F) rh = st->height.value;
            }
        }
        return rw > 0.0F && rh > 0.0F && lx >= rx && lx < rx + rw && ly >= ry && ly < ry + rh;
    }
    if (gravity_str_eq_ascii_ci(tag, {"circle", 6U})) {
        float cx = 0.0F, cy = 0.0F, r = 0.0F;
        (void)svg_elem_attr_num(doc, el, "cx", cx);
        (void)svg_elem_attr_num(doc, el, "cy", cy);
        (void)svg_elem_attr_num(doc, el, "r", r);
        const float dx = lx - cx, dy = ly - cy;
        return r > 0.0F && (dx * dx + dy * dy) <= r * r;
    }
    if (gravity_str_eq_ascii_ci(tag, {"g", 1U}) || gravity_str_eq_ascii_ci(tag, {"svg", 3U})) {
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, el);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            if (svg_shape_hits_point(doc, styles, ch, lx, ly, depth + 1U)) return true;
        }
    }
    return false;
}

static GravityNodeId hit_test_svg_use_child(const GravityPage* page,
                                            GravityNodeId svg_node,
                                            float x_px,
                                            float y_px) {
    if (page == nullptr || page->document == nullptr || page->layout == nullptr ||
        svg_node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_local_name(page->document, svg_node) != GRAVITY_ATOM_SVG) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityBoxId bid = gravity_layout_box_for_node(page->layout, svg_node);
    GravityLayoutBoxView bv{};
    if (bid == GRAVITY_BOX_INVALID || !gravity_layout_get_box(page->layout, bid, &bv)) {
        return GRAVITY_NODE_INVALID;
    }
    const float lx = x_px - bv.content_box.x;
    const float ly = y_px - bv.content_box.y;
    for (GravityNodeId ch = gravity_dom_node_last_child(page->document, svg_node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_prev_sibling(page->document, ch)) {
        if (gravity_dom_node_kind(page->document, ch) != GRAVITY_NODE_ELEMENT) continue;
        if (gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(page->document, ch), {"use", 3U}) &&
            svg_shape_hits_point(page->document, page->styles, ch, lx, ly)) {
            return ch;
        }
    }
    return GRAVITY_NODE_INVALID;
}

constexpr std::string_view kEventMouseover = "mouseover";
constexpr std::string_view kEventMousemove = "mousemove";
constexpr std::string_view kEventMousedown = "mousedown";
constexpr std::string_view kEventMouseup = "mouseup";
constexpr std::string_view kEventClick = "click";
constexpr std::string_view kEventSubmit = "submit";
constexpr std::string_view kEventInvalid = "invalid";
constexpr std::string_view kAttrOnMouseover = "onmouseover";
constexpr std::string_view kAttrOnSubmit = "onsubmit";
constexpr const char* kEventHandlerCancelHookUrl = "gravity:event-handler-cancel";

/* WHATWG HTML §8.1.8.1.1 step 12 & §6.1.5:
   1. Event handler IDL attributes returning `false` cancel the dispatched event via
      `preventDefault()` while preserving getter identity.
   2. `click()` belongs on `HTMLElement.prototype` (not `Element.prototype`), so SVG inline
      handlers like `<rect onclick="click()">` resolve global `click()` instead of being
      shadowed via `with(this)` per SVG 2 §5.6 / HTML §8.1.8.1. */
constexpr std::string_view kEventHandlerReturnFalseHookJs =
    "(function(){"
    "var ep=globalThis.Element&&globalThis.Element.prototype;"
    "var hp=globalThis.HTMLElement&&globalThis.HTMLElement.prototype;"
    "if(ep&&hp&&Object.prototype.hasOwnProperty.call(ep,'click')){"
    "var cd=Object.getOwnPropertyDescriptor(ep,'click');"
    "if(cd&&cd.configurable){"
    "if(!Object.prototype.hasOwnProperty.call(hp,'click'))Object.defineProperty(hp,'click',cd);"
    "delete ep.click;"
    "}"
    "}"
    "var protos=[];"
    "if(hp)protos.push(hp);"
    "if(globalThis.SVGElement&&globalThis.SVGElement.prototype)protos.push(globalThis.SVGElement.prototype);"
    "if(globalThis.Document&&globalThis.Document.prototype)protos.push(globalThis.Document.prototype);"
    "var names=['submit','reset','click','mousedown','mouseup','mousemove','mouseover'];"
    "for(var pi=0;pi<protos.length;++pi){"
    "var proto=protos[pi];"
    "for(var ni=0;ni<names.length;++ni){"
    "var prop='on'+names[ni];"
    "var desc=Object.getOwnPropertyDescriptor(proto,prop);"
    "if(!desc||!desc.get||!desc.set||!desc.configurable)continue;"
    "(function(p,pr,d){"
    "var origMap=new WeakMap();"
    "Object.defineProperty(p,pr,{"
    "get:function(){return origMap.has(this)?origMap.get(this):d.get.call(this);},"
    "set:function(fn){"
    "if(typeof fn==='function'){"
    "origMap.set(this,fn);"
    "d.set.call(this,function(ev){"
    "var r=fn.call(this,ev);"
    "if(r===false&&ev&&typeof ev.preventDefault==='function')ev.preventDefault();"
    "return r;"
    "});"
    "}else{origMap.delete(this);d.set.call(this,fn);}"
    "},"
    "enumerable:true,configurable:true"
    "});"
    "})(proto,prop,desc);"
    "}}"
    "})();";

static bool script_runtime_binds_dom_event_handlers(const GravityPage* page) noexcept {
    return page != nullptr && page->scripts != nullptr &&
           page->config.script_port.dispatch_window_event != nullptr &&
           page->config.script_port.pump_microtasks != nullptr;
}

static void install_event_handler_cancel_semantics(GravityPage* page) {
    if (!script_runtime_binds_dom_event_handlers(page)) return;
    (void)gravity_script_execute_typed(
        page->scripts, kEventHandlerReturnFalseHookJs.data(), kEventHandlerReturnFalseHookJs.size(),
        kEventHandlerCancelHookUrl, false, false, false);
}

/* W3C UI Events §4.3: resolve text-node hit targets to the nearest enclosing Element. */
static GravityNodeId resolve_pointer_element_target(const GravityDocument* doc,
                                                    GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
    GravityNodeId cur = node;
    while (cur != GRAVITY_NODE_INVALID &&
           gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_TEXT) {
        cur = gravity_dom_node_parent(doc, cur);
    }
    if (cur != GRAVITY_NODE_INVALID &&
        gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT) {
        return cur;
    }
    return node;
}

static bool is_ascii_ident_char(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') || ch == '_' || ch == '$';
}

/* Fallback detector for inline `onsubmit="return false"` / `preventDefault()` when a minimal
   non-DOM-binding GravityScriptRuntimePort is injected without full JS return-value bridging. */
static bool inline_handler_has_cancel_directive(std::string_view code) noexcept {
    constexpr std::string_view kReturnKw = "return";
    constexpr std::string_view kFalseKw = "false";
    constexpr std::string_view kPreventDefaultKw = "preventDefault";
    auto is_ws = [](char ch) noexcept {
        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f';
    };
    const size_t n = code.size();
    for (size_t i = 0U; i < n; ++i) {
        if (i + kPreventDefaultKw.size() <= n &&
            code.substr(i, kPreventDefaultKw.size()) == kPreventDefaultKw &&
            (i == 0U || !is_ascii_ident_char(code[i - 1U])) &&
            (i + kPreventDefaultKw.size() == n ||
             !is_ascii_ident_char(code[i + kPreventDefaultKw.size()]))) {
            return true;
        }
        if (i + kReturnKw.size() <= n && code.substr(i, kReturnKw.size()) == kReturnKw &&
            (i == 0U || !is_ascii_ident_char(code[i - 1U])) &&
            (i + kReturnKw.size() == n || !is_ascii_ident_char(code[i + kReturnKw.size()]))) {
            size_t j = i + kReturnKw.size();
            while (j < n && (is_ws(code[j]) || code[j] == '(')) ++j;
            if (j + kFalseKw.size() <= n && code.substr(j, kFalseKw.size()) == kFalseKw &&
                (j + kFalseKw.size() == n || !is_ascii_ident_char(code[j + kFalseKw.size()]))) {
                return true;
            }
        }
    }
    return false;
}

static GravityDamageRegion make_clamped_damage_region(GravityRect raw_bounds,
                                                      uint32_t viewport_width,
                                                      uint32_t viewport_height) noexcept {
    GravityDamageRegion region{};
    region.is_empty = true;
    if (viewport_width == 0U || viewport_height == 0U ||
        raw_bounds.width <= 0.0F || raw_bounds.height <= 0.0F) {
        return region;
    }
    const float max_w = static_cast<float>(viewport_width);
    const float max_h = static_cast<float>(viewport_height);
    const float x0 = std::clamp(raw_bounds.x, 0.0F, max_w);
    const float y0 = std::clamp(raw_bounds.y, 0.0F, max_h);
    const float x1 = std::clamp(raw_bounds.x + raw_bounds.width, 0.0F, max_w);
    const float y1 = std::clamp(raw_bounds.y + raw_bounds.height, 0.0F, max_h);
    const float w = std::max(0.0F, x1 - x0);
    const float h = std::max(0.0F, y1 - y0);
    if (w <= 0.0F || h <= 0.0F) return region;
    const float tile = static_cast<float>(GRAVITY_PAINT_TILE_SIZE);
    const size_t tx0 = static_cast<size_t>(std::floor(x0 / tile));
    const size_t ty0 = static_cast<size_t>(std::floor(y0 / tile));
    const size_t tx1 = static_cast<size_t>(std::ceil(x1 / tile));
    const size_t ty1 = static_cast<size_t>(std::ceil(y1 / tile));
    region.bounds = GravityRect{x0, y0, w, h};
    region.is_empty = false;
    region.dirty_tile_count = (tx1 > tx0 ? tx1 - tx0 : 1U) * (ty1 > ty0 ? ty1 - ty0 : 1U);
    return region;
}

static void fire_inline_event_attr(GravityPage* page,
                                   GravityNodeId node,
                                   std::string_view attr_name) {
    if (page == nullptr || page->scripts == nullptr || page->document == nullptr ||
        node == GRAVITY_NODE_INVALID) {
        return;
    }
    const GravityNodeId elem = resolve_pointer_element_target(page->document, node);
    if (elem == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(page->document, elem) != GRAVITY_NODE_ELEMENT) {
        return;
    }
    const size_t ac = gravity_dom_element_attr_count(page->document, elem);
    for (size_t ai = 0U; ai < ac; ++ai) {
        GravityAttrView av{};
        if (gravity_dom_element_attr_at(page->document, elem, ai, &av) &&
            gravity_str_eq_ascii_ci(av.name_str, {attr_name.data(), attr_name.size()}) &&
            av.value.data != nullptr && av.value.length > 0U) {
            (void)gravity_script_execute_typed(page->scripts, av.value.data, av.value.length,
                                               nullptr, false, false, false);
            return;
        }
    }
}

std::vector<GravityNodeInteractionState> collect_interaction_states(const GravityPage* page) {
    std::vector<GravityNodeInteractionState> states;
    const GravityDocument* doc = gravity_page_document(page);
    if (page == nullptr || doc == nullptr) return states;

    auto add_bits = [&](GravityNodeId n, uint32_t bits) {
        if (n == GRAVITY_NODE_INVALID || bits == 0U) return;
        for (auto& st : states) {
            if (st.node == n) { st.state_bits |= bits; return; }
        }
        states.push_back(GravityNodeInteractionState{n, bits});
    };

    auto walk_interaction_chain = [&](GravityNodeId start, uint32_t bit) {
        for (GravityNodeId n = start; n != GRAVITY_NODE_INVALID;) {
            const GravityNodeKind nk = gravity_dom_node_kind(doc, n);
            if (nk == GRAVITY_NODE_SHADOW_ROOT) {
                n = gravity_dom_shadow_host(doc, n);
                continue;
            }
            add_bits(n, bit);
            /* SVG 2 §5.6: hovering a <use> instance matches :hover on its referenced target element. */
            if (bit == static_cast<uint32_t>(GRAVITY_STATE_HOVER) && nk == GRAVITY_NODE_ELEMENT &&
                gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, n), {"use", 3U})) {
                const GravityNodeId use_tgt = resolve_svg_use_target(doc, n);
                if (use_tgt != GRAVITY_NODE_INVALID) {
                    add_bits(use_tgt, bit);
                }
            }
            if (nk == GRAVITY_NODE_ELEMENT &&
                (gravity_dom_is_top_layer(doc, n) || gravity_dom_is_popover_open(doc, n))) {
                break;
            }
            n = gravity_dom_node_parent(doc, n);
        }
    };
    walk_interaction_chain(page->hovered_node, GRAVITY_STATE_HOVER);
    walk_interaction_chain(page->active_node, GRAVITY_STATE_ACTIVE);
    if (page->focused_node != GRAVITY_NODE_INVALID) {
        uint32_t fbits = static_cast<uint32_t>(GRAVITY_STATE_FOCUS);
        if (page->focus_visible || is_node_text_input_like(doc, page->focused_node)) {
            fbits |= static_cast<uint32_t>(GRAVITY_STATE_FOCUS_VISIBLE);
        }
        add_bits(page->focused_node, fbits);
    }
    for (GravityNodeId uin : page->user_interacted_nodes) {
        if (uin != GRAVITY_NODE_INVALID) {
            add_bits(uin, GRAVITY_STATE_USER_INTERACTED);
        }
    }

    /* CSS Selectors 4 §9.1 / §12 / §14: :link, :checked, :disabled, and :indeterminate are
       evaluated directly from DOM state in css_selectors.cpp; interaction_states carries only
       dynamic pointer/focus/user-interaction state and truly visited URLs so large pages keep
       interaction_state_count == 0 (preserving incremental style caching and avoiding double cascade). */
    if (page->url != nullptr) {
        const GravityStrSpan page_href = gravity_url_href(page->url);
        const std::string_view page_href_sv(
            page_href.data != nullptr ? page_href.data : "", page_href.length);
        const size_t total = gravity_document_node_count(doc);
        for (size_t id = 1U; id <= total; ++id) {
            const GravityNodeId nid = static_cast<GravityNodeId>(id);
            if (gravity_dom_node_kind(doc, nid) != GRAVITY_NODE_ELEMENT ||
                gravity_dom_node_local_name(doc, nid) != GRAVITY_ATOM_A) {
                continue;
            }
            GravityStrSpan href_sp{};
            if (!gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_HREF, &href_sp)) {
                continue;
            }
            const std::string_view href_sv(
                href_sp.data != nullptr ? href_sp.data : "", href_sp.length);
            if (href_sv.empty()) {
                add_bits(nid, GRAVITY_STATE_VISITED);
                continue;
            }
            if (href_sv[0] == '#') {
                /* Only visited if the current page URL already carries the identical #fragment. */
                const size_t page_hash = page_href_sv.find('#');
                if (page_hash != std::string_view::npos &&
                    page_href_sv.substr(page_hash) == href_sv) {
                    add_bits(nid, GRAVITY_STATE_VISITED);
                }
                continue;
            }
            if (href_sv == page_href_sv) {
                add_bits(nid, GRAVITY_STATE_VISITED);
                continue;
            }
            if (page->session_history.size() > 1U) {
                GravityUrl* resolved = nullptr;
                if (gravity_url_parse(href_sv.data(), href_sv.size(), page->url,
                                      page->allocator, &resolved) == GRAVITY_OK &&
                    resolved != nullptr) {
                    const GravityStrSpan res_href = gravity_url_href(resolved);
                    const std::string_view res_sv(
                        res_href.data != nullptr ? res_href.data : "", res_href.length);
                    for (const auto& he : page->session_history) {
                        if (he.url == res_sv) {
                            add_bits(nid, GRAVITY_STATE_VISITED);
                            break;
                        }
                    }
                    gravity_url_destroy(resolved);
                }
            }
        }
    }
    return states;
}

void collect_page_image_bindings(const GravityPage* page,
                                 std::vector<GravityNodeIntrinsicSize>* out_intr_sizes,
                                 std::vector<GravityNodeImageBinding>* out_img_bindings) {
    if (page == nullptr || out_img_bindings == nullptr) return;
    const size_t total = page->decoded_images.size() + page->canvas_bindings.size() +
                         page->media_bindings.size();
    if (out_intr_sizes != nullptr) out_intr_sizes->reserve(total);
    out_img_bindings->reserve(total);

    for (const auto& di : page->decoded_images) {
        const bool supplies_intrinsic =
            (di.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT) ||
             di.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE) ||
             di.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER));
        if (out_intr_sizes != nullptr && supplies_intrinsic) {
            const uint32_t iw = (di.intrinsic_width > 0U) ? di.intrinsic_width : di.width;
            const uint32_t ih = (di.intrinsic_height > 0U) ? di.intrinsic_height : di.height;
            out_intr_sizes->push_back(GravityNodeIntrinsicSize{
                di.dom_node, static_cast<float>(iw), static_cast<float>(ih),
                di.pseudo_kind});
        }
        out_img_bindings->push_back(GravityNodeImageBinding{
            di.dom_node, di.width, di.height, di.rgba.data(), di.rgba.size(), di.pseudo_kind});
    }
    if (page->config.canvas2d_port.read_rgba != nullptr) {
        for (const auto& cb : page->canvas_bindings) {
            uint32_t cw = 0U, ch = 0U;
            size_t clen = 0U;
            const uint8_t* crgba = page->config.canvas2d_port.read_rgba(
                cb.ctx, &cw, &ch, &clen, page->config.canvas2d_port.port_ctx);
            if (crgba != nullptr && cw > 0U && ch > 0U && clen >= static_cast<size_t>(cw) * ch * 4U) {
                if (out_intr_sizes != nullptr) {
                    out_intr_sizes->push_back(GravityNodeIntrinsicSize{
                        cb.dom_node, static_cast<float>(cw), static_cast<float>(ch),
                        static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)});
                }
                out_img_bindings->push_back(GravityNodeImageBinding{
                    cb.dom_node, cw, ch, crgba, clen,
                    static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)});
            }
        }
    }
    for (const auto& mb : page->media_bindings) {
        if (!mb.last_frame_rgba.empty() && mb.width > 0U && mb.height > 0U) {
            if (out_intr_sizes != nullptr) {
                out_intr_sizes->push_back(GravityNodeIntrinsicSize{
                    mb.dom_node, static_cast<float>(mb.width), static_cast<float>(mb.height),
                    static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)});
            }
            out_img_bindings->push_back(GravityNodeImageBinding{
                mb.dom_node, mb.width, mb.height, mb.last_frame_rgba.data(),
                mb.last_frame_rgba.size(), static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)});
        }
    }
    for (const auto& sf : page->subframes) {
        if (sf.child_page == nullptr || sf.child_page->framebuffer == nullptr) continue;
        const uint32_t sw = gravity_framebuffer_width(sf.child_page->framebuffer);
        const uint32_t sh = gravity_framebuffer_height(sf.child_page->framebuffer);
        size_t sblen = 0U;
        const uint8_t* spx = gravity_framebuffer_pixels(sf.child_page->framebuffer, &sblen);
        if (spx != nullptr && sw > 0U && sh > 0U &&
            sblen >= static_cast<size_t>(sw) * sh * 4U) {
            if (out_intr_sizes != nullptr) {
                out_intr_sizes->push_back(GravityNodeIntrinsicSize{
                    sf.iframe_node, static_cast<float>(sw), static_cast<float>(sh),
                    static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)});
            }
            out_img_bindings->push_back(GravityNodeImageBinding{
                sf.iframe_node, sw, sh, spx, sblen,
                static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)});
        }
    }
}

bool apply_svg_fragment_to_bytes(std::vector<uint8_t>& enc, std::string_view url);

void sync_and_render_subframes(GravityPage* page) {
    GravityDocument* doc =
        (page != nullptr && page->active_parsing_doc != nullptr)
            ? page->active_parsing_doc
            : gravity_page_document_mut(page);
    if (page == nullptr || doc == nullptr ||
        page->subframe_depth >= static_cast<uint32_t>(GRAVITY_MAX_SUBFRAME_DEPTH)) {
        return;
    }
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom srcdoc_atom = gravity_atom_intern_ascii_lower(atoms, "srcdoc", 6U);
    const GravityAtom width_atom = gravity_atom_intern_ascii_lower(atoms, "width", 5U);
    const GravityAtom height_atom = gravity_atom_intern_ascii_lower(atoms, "height", 6U);

    auto parse_dim_attr = [](GravityStrSpan sp, uint32_t def_v) -> uint32_t {
        if (sp.data == nullptr || sp.length == 0U) return def_v;
        uint32_t val = 0U;
        for (size_t i = 0U; i < sp.length; ++i) {
            if (sp.data[i] >= '0' && sp.data[i] <= '9') {
                val = val * 10U + static_cast<uint32_t>(sp.data[i] - '0');
            } else break;
        }
        return val > 0U ? std::min<uint32_t>(val, static_cast<uint32_t>(GRAVITY_DEFAULT_FRAMEBUFFER_MAX_DIM))
                        : def_v;
    };

    std::vector<GravityNodeId> found_iframes;
    std::vector<GravityNodeId> stk{gravity_document_root(doc)};
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (nid == GRAVITY_NODE_INVALID) continue;
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, nid);
            if (tsp.data != nullptr &&
                (gravity_str_eq_ascii_ci(tsp, {"iframe", 6U}) ||
                 gravity_str_eq_ascii_ci(tsp, {"frame", 5U}))) {
                if (found_iframes.size() < static_cast<size_t>(GRAVITY_MAX_SUBFRAMES_PER_PAGE)) {
                    found_iframes.push_back(nid);
                }
                continue;
            }
            const GravityNodeId sr = gravity_dom_shadow_root(doc, nid);
            if (sr != GRAVITY_NODE_INVALID) stk.push_back(sr);
        }
        std::vector<GravityNodeId> kids;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            kids.push_back(ch);
        }
        for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
    }

    /* Drop stale subframes */
    for (auto it = page->subframes.begin(); it != page->subframes.end();) {
        if (std::find(found_iframes.begin(), found_iframes.end(), it->iframe_node) ==
            found_iframes.end()) {
            gravity_page_destroy(it->child_page);
            it = page->subframes.erase(it);
        } else {
            ++it;
        }
    }

    for (const GravityNodeId nid : found_iframes) {
        uint32_t fw = static_cast<uint32_t>(GRAVITY_IFRAME_DEFAULT_WIDTH_PX);
        uint32_t fh = static_cast<uint32_t>(GRAVITY_IFRAME_DEFAULT_HEIGHT_PX);
        GravityStrSpan wsp{}, hsp{};
        if (width_atom != GRAVITY_ATOM_INVALID &&
            gravity_dom_element_get_attr(doc, nid, width_atom, &wsp)) {
            fw = parse_dim_attr(wsp, fw);
        }
        if (height_atom != GRAVITY_ATOM_INVALID &&
            gravity_dom_element_get_attr(doc, nid, height_atom, &hsp)) {
            fh = parse_dim_attr(hsp, fh);
        }
        if (page->layout != nullptr) {
            const GravityBoxId bid = gravity_layout_box_for_node(page->layout, nid);
            GravityLayoutBoxView bv{};
            if (bid != GRAVITY_BOX_INVALID && gravity_layout_get_box(page->layout, bid, &bv)) {
                const uint32_t lw = bv.content_box.width >= 1.0F
                                        ? static_cast<uint32_t>(std::lround(bv.content_box.width))
                                        : 0U;
                const uint32_t lh = bv.content_box.height >= 1.0F
                                        ? static_cast<uint32_t>(std::lround(bv.content_box.height))
                                        : 0U;
                if (lw > 0U && lh > 0U) {
                    fw = std::min<uint32_t>(lw, static_cast<uint32_t>(GRAVITY_DEFAULT_FRAMEBUFFER_MAX_DIM));
                    fh = std::min<uint32_t>(lh, static_cast<uint32_t>(GRAVITY_DEFAULT_FRAMEBUFFER_MAX_DIM));
                }
            }
        }

        GravityStrSpan src_sp{}, sd_sp{};
        const bool has_sd = srcdoc_atom != GRAVITY_ATOM_INVALID &&
                            gravity_dom_element_get_attr(doc, nid, srcdoc_atom, &sd_sp);
        const bool has_src =
            gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_SRC, &src_sp) &&
            src_sp.length > 0U;
        const std::string cur_src(has_src && src_sp.data ? std::string(src_sp.data, src_sp.length)
                                                         : std::string{});
        const std::string cur_sd(has_sd && sd_sp.data ? std::string(sd_sp.data, sd_sp.length)
                                                      : std::string{});

        PageSubframeBinding* binding = nullptr;
        for (auto& existing : page->subframes) {
            if (existing.iframe_node == nid) {
                binding = &existing;
                break;
            }
        }
        bool needs_load = false;
        if (binding == nullptr) {
            GravityPageConfig ccfg = page->config;
            ccfg.viewport_width = fw;
            ccfg.viewport_height = fh;
            ccfg.preload_sink = GravityPreloadSink{nullptr, nullptr};
            GravityPage* child = gravity_page_create(&ccfg);
            if (child == nullptr) continue;
            child->parent_page = page;
            child->host_iframe_node = nid;
            child->subframe_depth = page->subframe_depth + 1U;
            page->subframes.push_back(PageSubframeBinding{nid, child, cur_src, cur_sd});
            binding = &page->subframes.back();
            needs_load = true;
        } else {
            if (binding->child_page != nullptr &&
                (binding->child_page->config.viewport_width != fw ||
                 binding->child_page->config.viewport_height != fh)) {
                (void)gravity_page_resize(binding->child_page, fw, fh);
            }
            if (binding->loaded_src != cur_src || binding->loaded_srcdoc != cur_sd) {
                binding->loaded_src = cur_src;
                binding->loaded_srcdoc = cur_sd;
                needs_load = true;
            }
        }

        if (needs_load && binding->child_page != nullptr) {
            if (has_sd) {
                const GravityStrSpan purl =
                    page->url != nullptr ? gravity_url_href(page->url) : GravityStrSpan{"about:srcdoc", 12U};
                (void)gravity_page_load_html(
                    binding->child_page,
                    reinterpret_cast<const uint8_t*>(cur_sd.data()), cur_sd.size(),
                    purl.data != nullptr ? purl.data : "about:srcdoc",
                    purl.data != nullptr ? purl.length : 12U);
            } else if (has_src) {
                std::vector<uint8_t> data_bytes;
                if (try_extract_data_uri(cur_src, data_bytes)) {
                    (void)gravity_page_load_html(
                        binding->child_page, data_bytes.data(), data_bytes.size(),
                        cur_src.data(), cur_src.size());
                } else if (page->config.transport.execute != nullptr) {
                    GravityUrl* resolved = nullptr;
                    if (gravity_url_parse(cur_src.data(), cur_src.size(), page->url,
                                          page->allocator, &resolved) == GRAVITY_OK) {
                        const GravityStrSpan href = gravity_url_href(resolved);
                        const std::string_view href_sv(href.data != nullptr ? href.data : "", href.length);
                        const size_t hash_p = href_sv.find('#');
                        const std::string_view path_part = (hash_p == std::string_view::npos) ? href_sv : href_sv.substr(0U, hash_p);
                        std::string path_low(path_part);
                        for (char& ch : path_low) {
                            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
                        }
                        const bool is_svg_frag_iframe =
                            hash_p != std::string_view::npos &&
                            path_low.size() >= 4U &&
                            path_low.find(".svg") != std::string::npos;
                        bool loaded_svg_frag = false;
                        if (is_svg_frag_iframe) {
                            GravityTransportRequest req{};
                            req.method = GRAVITY_HTTP_GET;
                            req.url = resolved;
                            GravityTransportResponse resp{};
                            if (page->config.transport.execute(&req, &resp, page->config.transport.user_ctx) == GRAVITY_OK &&
                                resp.status_code >= 200U && resp.status_code < 300U &&
                                resp.body != nullptr && resp.body_len > 0U) {
                                std::vector<uint8_t> sbytes(resp.body, resp.body + resp.body_len);
                                apply_svg_fragment_to_bytes(sbytes, href_sv);
                                std::string wrap =
                                    "<!DOCTYPE html><html><head><style>"
                                    "html,body{margin:0;padding:0;overflow:hidden;width:100%;height:100%;}"
                                    "svg{display:block;width:100%;height:100%;}</style></head><body>";
                                wrap.append(reinterpret_cast<const char*>(sbytes.data()), sbytes.size());
                                wrap.append("</body></html>");
                                loaded_svg_frag = (gravity_page_load_html(
                                                       binding->child_page,
                                                       reinterpret_cast<const uint8_t*>(wrap.data()), wrap.size(),
                                                       href.data, href.length) == GRAVITY_OK);
                            }
                            if (resp.release != nullptr) resp.release(&resp, resp.release_ctx);
                        }
                        if (!loaded_svg_frag) {
                            (void)gravity_page_navigate(binding->child_page, href.data, href.length);
                        }
                        gravity_url_destroy(resolved);
                    }
                }
            } else {
                static constexpr std::string_view kBlankHtml = "<body></body>";
                (void)gravity_page_load_html(
                    binding->child_page,
                    reinterpret_cast<const uint8_t*>(kBlankHtml.data()), kBlankHtml.size(),
                    "about:blank", 11U);
            }
        }
    }
}

void fetch_and_decode_page_images(GravityPage* page, const std::vector<GravityNodeId>& img_nodes);

void fetch_linked_stylesheets(GravityPage* page, const std::vector<std::string>& initial_urls);

static std::string find_active_default_style_set(const GravityDocument* doc) {
    if (doc == nullptr) return {};
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const GravityAtom eq_a = gravity_atom_lookup(atoms, "http-equiv", 10U);
    const GravityAtom ct_a = gravity_atom_lookup(atoms, "content", 7U);
    const GravityAtom meta_a = gravity_atom_lookup(atoms, "meta", 4U);
    if (eq_a == GRAVITY_ATOM_INVALID || ct_a == GRAVITY_ATOM_INVALID || meta_a == GRAVITY_ATOM_INVALID) {
        return {};
    }
    std::vector<GravityNodeId> stk{gravity_document_root(doc)};
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (nid == GRAVITY_NODE_INVALID) continue;
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_local_name(doc, nid) == meta_a &&
            !gravity_dom_is_post_insert_deferred(doc, nid)) {
            GravityStrSpan eq{}, ct{};
            if (gravity_dom_element_get_attr(doc, nid, eq_a, &eq) &&
                gravity_str_eq_ascii_ci(eq, {"default-style", 13U}) &&
                gravity_dom_element_get_attr(doc, nid, ct_a, &ct) &&
                ct.data != nullptr && ct.length > 0U) {
                return std::string(ct.data, ct.length);
            }
        }
        std::vector<GravityNodeId> kids;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            kids.push_back(ch);
        }
        for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
    }
    return {};
}

static bool link_stylesheet_is_active(const GravityDocument* doc,
                                      GravityNodeId link_nid,
                                      GravityStrSpan rel,
                                      const std::string& def_style_set) {
    if (gravity_dom_is_post_insert_deferred(doc, link_nid)) return false;
    if (!rel_has_token_ci(rel, "stylesheet")) return false;
    if (!rel_has_token_ci(rel, "alternate")) return true;
    if (def_style_set.empty()) return false;
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const GravityAtom ta = gravity_atom_lookup(atoms, "title", 5U);
    GravityStrSpan tsp{};
    return ta != GRAVITY_ATOM_INVALID &&
           gravity_dom_element_get_attr(doc, link_nid, ta, &tsp) &&
           tsp.data != nullptr &&
           std::string_view(tsp.data, tsp.length) == def_style_set;
}

void fetch_pending_link_stylesheets(GravityPage* page, GravityDocument* doc) {
    if (page == nullptr || doc == nullptr) return;
    std::vector<std::string> pending_links;
    const std::string def_style_set = find_active_default_style_set(doc);
    const GravityAtomTable* atoms_ro = gravity_document_atoms_const(doc);
    const GravityAtom ma_ro = gravity_atom_lookup(atoms_ro, "media", 5U);
    GravityCssResolveOptions mopts = gravity_css_default_resolve_options();
    mopts.viewport_width_px = static_cast<float>(page->config.viewport_width);
    mopts.viewport_height_px = static_cast<float>(page->config.viewport_height);
    mopts.root_font_px = page->config.root_font_px;
    mopts.prefers_dark_color_scheme = page->config.prefers_dark_color_scheme;

    std::vector<GravityNodeId> lstack{gravity_document_root(doc)};
    while (!lstack.empty()) {
        const GravityNodeId nid = lstack.back();
        lstack.pop_back();
        if (nid == GRAVITY_NODE_INVALID) continue;
        const GravityNodeKind nkind = gravity_dom_node_kind(doc, nid);
        const GravityAtom ntag =
            (nkind == GRAVITY_NODE_ELEMENT) ? gravity_dom_node_local_name(doc, nid)
                                            : GRAVITY_ATOM_INVALID;
        if (ntag == GRAVITY_ATOM_STYLE && !gravity_dom_is_post_insert_deferred(doc, nid)) {
            const std::string css_buf = node_text_concat(doc, nid);
            constexpr std::string_view kAtImportTok = "@import";
            bool has_at_import = false;
            for (size_t ai = 0U; ai + kAtImportTok.size() <= css_buf.size(); ++ai) {
                if (css_buf[ai] == '@' &&
                    gravity_str_eq_ascii_ci(GravityStrSpan{css_buf.data() + ai, kAtImportTok.size()},
                                            GravityStrSpan{kAtImportTok.data(), kAtImportTok.size()})) {
                    has_at_import = true;
                    break;
                }
            }
            if (has_at_import) {
                GravityCssStylesheet* tmp_sh = nullptr;
                if (gravity_css_parse_stylesheet(css_buf.data(), css_buf.size(),
                                                 GRAVITY_CSS_ORIGIN_AUTHOR, page->allocator,
                                                 &tmp_sh) == GRAVITY_OK) {
                    const size_t n_imp = gravity_css_stylesheet_import_count(tmp_sh);
                    for (size_t ii = 0U; ii < n_imp; ++ii) {
                        if (!gravity_css_stylesheet_import_matches(tmp_sh, ii, &mopts)) continue;
                        const GravityStrSpan isp = gravity_css_stylesheet_import_at(tmp_sh, ii);
                        if (isp.data == nullptr || isp.length == 0U) continue;
                        const std::string_view isv(isp.data, isp.length);
                        bool seen = false;
                        for (const auto& e : page->external_sheet_entries) {
                            if (e.first == isv) { seen = true; break; }
                        }
                        if (!seen) {
                            for (const auto& a : page->attempted_import_urls) {
                                if (a == isv) { seen = true; break; }
                            }
                        }
                        if (!seen) {
                            page->attempted_import_urls.emplace_back(isv);
                            pending_links.emplace_back(isv);
                        }
                    }
                    gravity_css_stylesheet_destroy(tmp_sh);
                }
            }
        }
        if (nkind == GRAVITY_NODE_ELEMENT &&
            ntag == GRAVITY_ATOM_LINK) {
            GravityStrSpan rel{}, href{};
            if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_REL, &rel) &&
                gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_HREF, &href) &&
                link_stylesheet_is_active(doc, nid, rel, def_style_set) &&
                href.data != nullptr && href.length > 0U) {
                bool media_ok = true;
                GravityStrSpan msp{};
                if (ma_ro != GRAVITY_ATOM_INVALID &&
                    gravity_dom_element_get_attr(doc, nid, ma_ro, &msp) &&
                    msp.data != nullptr && msp.length > 0U) {
                    media_ok = gravity_css_eval_media_query(msp.data, msp.length, &mopts);
                }
                if (media_ok) {
                    const std::string_view hsv(href.data, href.length);
                    bool already = false;
                    for (const auto& e : page->external_sheet_entries) {
                        if (e.first == hsv) { already = true; break; }
                    }
                    if (!already) pending_links.emplace_back(hsv);
                }
            }
        }
        const GravityNodeId link_sr = gravity_dom_shadow_root(doc, nid);
        if (link_sr != GRAVITY_NODE_INVALID) {
            lstack.push_back(link_sr);
        }
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            lstack.push_back(ch);
        }
    }
    if (!pending_links.empty()) fetch_linked_stylesheets(page, pending_links);
}

GravityStatus resolve_page_styles_only(GravityPage* page,
                                       std::vector<GravityCssStylesheet*>& out_owned_sheets,
                                       std::vector<const GravityCssStylesheet*>& out_ordered_sheets,
                                       std::vector<GravityNodeId>& out_ordered_scopes,
                                       GravityCssResolveOptions& out_copts,
                                       bool* out_styles_recomputed = nullptr) {
    if (out_styles_recomputed != nullptr) *out_styles_recomputed = true;
    GravityDocument* doc =
        (page != nullptr && page->active_parsing_doc != nullptr)
            ? page->active_parsing_doc
            : gravity_page_document_mut(page);
    if (doc == nullptr) return GRAVITY_ERR_INVALID_STATE;
    fetch_pending_link_stylesheets(page, doc);

    const std::vector<GravityNodeInteractionState> inter_states = collect_interaction_states(page);

    out_copts = gravity_css_default_resolve_options();
    out_copts.viewport_width_px = static_cast<float>(page->config.viewport_width);
    out_copts.viewport_height_px = static_cast<float>(page->config.viewport_height);
    out_copts.root_font_px = page->config.root_font_px;
    out_copts.prefers_dark_color_scheme = page->config.prefers_dark_color_scheme;
    out_copts.animation_time_sec = page->animation_time_sec;
    out_copts.interaction_states = inter_states.empty() ? nullptr : inter_states.data();
    out_copts.interaction_state_count = inter_states.size();
    if (page->url != nullptr) {
        out_copts.base_url = gravity_url_href(page->url);
    }
    if (!page->loaded_font_metrics.empty()) {
        page->loaded_font_spans.clear();
        page->loaded_font_ch_arr.clear();
        page->loaded_font_lh_arr.clear();
        page->loaded_font_spans.reserve(page->loaded_font_metrics.size());
        page->loaded_font_ch_arr.reserve(page->loaded_font_metrics.size());
        page->loaded_font_lh_arr.reserve(page->loaded_font_metrics.size());
        for (const auto& lm : page->loaded_font_metrics) {
            page->loaded_font_spans.push_back(GravityStrSpan{lm.family.data(), lm.family.size()});
            page->loaded_font_ch_arr.push_back(lm.ch_ratio);
            page->loaded_font_lh_arr.push_back(lm.lh_ratio);
        }
        out_copts.loaded_font_families = page->loaded_font_spans.data();
        out_copts.loaded_font_ch_ratios = page->loaded_font_ch_arr.data();
        out_copts.loaded_font_lh_ratios = page->loaded_font_lh_arr.data();
        out_copts.loaded_font_count = page->loaded_font_spans.size();
    }
    if (page->config.text_port.measure_text != nullptr) {
        out_copts.measure_ch_px = [](float font_size_px, uint16_t font_weight,
                                     const char* font_family, void* user_ctx) -> float {
            const auto* tp = static_cast<const GravityTextPort*>(user_ctx);
            if (tp == nullptr) return 0.0F;
            if (tp->measure_text_family != nullptr) {
                const size_t flen = (font_family != nullptr) ? std::strlen(font_family) : 0U;
                return tp->measure_text_family("0", 1U, font_size_px, font_weight,
                                               font_family, flen, false, tp->user_ctx).width_px;
            }
            if (tp->measure_text == nullptr) return 0.0F;
            return tp->measure_text("0", 1U, font_size_px, font_weight, tp->user_ctx).width_px;
        };
        out_copts.measure_ch_user_ctx = &page->config.text_port;
        if (page->config.text_port.normal_line_height_family != nullptr) {
            out_copts.measure_normal_lh_px = [](float font_size_px, uint16_t font_weight,
                                                const char* font_family, void* user_ctx) -> float {
                const auto* tp = static_cast<const GravityTextPort*>(user_ctx);
                if (tp == nullptr || tp->normal_line_height_family == nullptr) return 0.0F;
                const size_t flen = (font_family != nullptr) ? std::strlen(font_family) : 0U;
                return tp->normal_line_height_family(font_size_px, font_weight,
                                                     font_family, flen, false, tp->user_ctx);
            };
        }
        if (page->config.text_port.ex_height_family != nullptr) {
            out_copts.measure_ex_px = [](float font_size_px, uint16_t font_weight,
                                         const char* font_family, void* user_ctx) -> float {
                const auto* tp = static_cast<const GravityTextPort*>(user_ctx);
                if (tp == nullptr || tp->ex_height_family == nullptr) return 0.0F;
                const size_t flen = (font_family != nullptr) ? std::strlen(font_family) : 0U;
                return tp->ex_height_family(font_size_px, font_weight,
                                            font_family, flen, false, tp->user_ctx);
            };
        }
        if (page->config.text_port.cap_height_family != nullptr) {
            out_copts.measure_cap_px = [](float font_size_px, uint16_t font_weight,
                                          const char* font_family, void* user_ctx) -> float {
                const auto* tp = static_cast<const GravityTextPort*>(user_ctx);
                if (tp == nullptr || tp->cap_height_family == nullptr) return 0.0F;
                const size_t flen = (font_family != nullptr) ? std::strlen(font_family) : 0U;
                return tp->cap_height_family(font_size_px, font_weight,
                                             font_family, flen, false, tp->user_ctx);
            };
        }
    }

    /* Fall through to the inline-sheet-cached + incremental style resolver even while parsing. */

    auto find_external_sheet = [&](std::string_view href) -> const GravityCssStylesheet* {
        for (const auto& entry : page->external_sheet_entries) {
            if (entry.first == href) return entry.second;
        }
        return nullptr;
    };
    std::vector<const GravityCssStylesheet*> active_imp;
    auto append_with_imports = [&](auto& self_fn, const GravityCssStylesheet* sh,
                                   GravityNodeId scope_sr,
                                   GravityNodeId style_parent_node) -> void {
        if (sh == nullptr) return;
        if (std::find(active_imp.begin(), active_imp.end(), sh) != active_imp.end()) return;
        active_imp.push_back(sh);
        const size_t n_imp = gravity_css_stylesheet_import_count(sh);
        for (size_t ii = 0U; ii < n_imp; ++ii) {
            if (!gravity_css_stylesheet_import_matches(sh, ii, &out_copts)) continue;
            const GravityStrSpan isp = gravity_css_stylesheet_import_at(sh, ii);
            if (isp.data != nullptr && isp.length > 0U) {
                if (const GravityCssStylesheet* imp_sh =
                        find_external_sheet(std::string_view(isp.data, isp.length))) {
                    const GravityCssStylesheet* eff_imp = imp_sh;
                    if (gravity_css_stylesheet_import_has_scope(sh, ii)) {
                        if (GravityCssStylesheet* scoped_clone =
                                gravity_css_stylesheet_clone_with_import_scope(
                                    imp_sh, sh, ii, style_parent_node, page->allocator)) {
                            out_owned_sheets.push_back(scoped_clone);
                            eff_imp = scoped_clone;
                        }
                    }
                    self_fn(self_fn, eff_imp, scope_sr, style_parent_node);
                }
            }
        }
        active_imp.pop_back();
        out_ordered_sheets.push_back(sh);
        out_ordered_scopes.push_back(scope_sr);
    };

    const std::string def_style_set = find_active_default_style_set(doc);
    const GravityAtomTable* doc_atoms = gravity_document_atoms_const(doc);
    const GravityAtom media_atom = gravity_atom_lookup(doc_atoms, "media", 5U);
    auto hash_inline_sheet = [](GravityNodeId owner, std::string_view css) noexcept -> uint64_t {
        /* 64-bit FNV-1a mix with vectorized std::hash<std::string_view> over large sheets. */
        constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
        constexpr uint64_t kFnvPrime = 1099511628211ULL;
        uint64_t h = kFnvOffset;
        h ^= static_cast<uint64_t>(owner);
        h *= kFnvPrime;
        h ^= static_cast<uint64_t>(css.size());
        h *= kFnvPrime;
        h ^= static_cast<uint64_t>(std::hash<std::string_view>{}(css));
        h *= kFnvPrime;
        return h;
    };
    std::string css_buf;
    std::vector<std::pair<GravityNodeId, GravityNodeId>> dom_stack{
        {gravity_document_root(doc), GRAVITY_NODE_INVALID}};
    while (!dom_stack.empty()) {
        const GravityNodeId nid = dom_stack.back().first;
        const GravityNodeId cur_sr = dom_stack.back().second;
        dom_stack.pop_back();
        if (nid == GRAVITY_NODE_INVALID) continue;
        const GravityNodeId next_sr =
            (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_SHADOW_ROOT) ? nid : cur_sr;
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            const GravityAtom ltag = gravity_dom_node_local_name(doc, nid);
            if (ltag == GRAVITY_ATOM_STYLE) {
                bool media_ok = true;
                GravityStrSpan msp{};
                if (media_atom != GRAVITY_ATOM_INVALID &&
                    gravity_dom_element_get_attr(doc, nid, media_atom, &msp) &&
                    msp.data != nullptr && msp.length > 0U) {
                    media_ok = gravity_css_eval_media_query(msp.data, msp.length, &out_copts);
                }
                if (media_ok) {
                    css_buf.clear();
                    for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
                         ch != GRAVITY_NODE_INVALID;
                         ch = gravity_dom_node_next_sibling(doc, ch)) {
                        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT) {
                            const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
                            if (sp.data != nullptr && sp.length > 0U) css_buf.append(sp.data, sp.length);
                        }
                    }
                    /* XML 1.0 §2.7 / SVG 2: unwrap <![CDATA[...]]> sections inside inline SVG <style>. */
                    if (css_buf.find("<![CDATA[") != std::string::npos) {
                        std::string unwrapped;
                        unwrapped.reserve(css_buf.size());
                        size_t pos = 0U;
                        while (pos < css_buf.size()) {
                            const size_t cs = css_buf.find("<![CDATA[", pos);
                            if (cs == std::string::npos) {
                                unwrapped.append(css_buf, pos, css_buf.size() - pos);
                                break;
                            }
                            unwrapped.append(css_buf, pos, cs - pos);
                            const size_t body = cs + 9U;
                            const size_t ce = css_buf.find("]]>", body);
                            if (ce == std::string::npos) {
                                unwrapped.append(css_buf, body, css_buf.size() - body);
                                break;
                            }
                            unwrapped.append(css_buf, body, ce - body);
                            pos = ce + 3U;
                        }
                        css_buf = std::move(unwrapped);
                    }
                    if (!css_buf.empty()) {
                        GravityNodeId style_parent = gravity_dom_node_parent(doc, nid);
                        if (style_parent != GRAVITY_NODE_INVALID &&
                            gravity_dom_node_kind(doc, style_parent) == GRAVITY_NODE_SHADOW_ROOT) {
                            style_parent = gravity_dom_shadow_host(doc, style_parent);
                        }
                        if (style_parent != GRAVITY_NODE_INVALID &&
                            gravity_dom_node_kind(doc, style_parent) != GRAVITY_NODE_ELEMENT) {
                            style_parent = GRAVITY_NODE_INVALID;
                        }
                        const GravityCssStylesheet* kf_cached_sh = nullptr;
                        if (auto kfit = page->inline_kf_node_cache.find(nid);
                            kfit != page->inline_kf_node_cache.end() &&
                            kfit->second.owner_parent == style_parent &&
                            kfit->second.sheet != nullptr &&
                            css_buf.size() >= kfit->second.css.size() &&
                            std::memcmp(css_buf.data(), kfit->second.css.data(),
                                        kfit->second.css.size()) == 0) {
                            if (css_buf.size() == kfit->second.css.size()) {
                                kf_cached_sh = kfit->second.sheet;
                            } else if (gravity_css_stylesheet_try_append_keyframes(
                                           kfit->second.sheet,
                                           css_buf.data() + kfit->second.css.size(),
                                           css_buf.size() - kfit->second.css.size())) {
                                kfit->second.css.append(css_buf, kfit->second.css.size());
                                kf_cached_sh = kfit->second.sheet;
                            }
                        }
                        if (kf_cached_sh != nullptr) {
                            append_with_imports(append_with_imports, kf_cached_sh, next_sr, style_parent);
                            continue;
                        }
                        const uint64_t css_hash = hash_inline_sheet(style_parent, css_buf);
                        const GravityCssStylesheet* cached_sh = nullptr;
                        if (const auto hit = page->inline_sheet_index.find(css_hash);
                            hit != page->inline_sheet_index.end()) {
                            for (const size_t ci : hit->second) {
                                const PageCachedInlineSheet& ce = page->inline_sheet_cache[ci];
                                if (ce.owner_parent == style_parent &&
                                    ce.css.size() == css_buf.size() &&
                                    ce.css == css_buf && ce.sheet != nullptr) {
                                    cached_sh = ce.sheet;
                                    break;
                                }
                            }
                        }
                        if (cached_sh != nullptr) {
                            append_with_imports(append_with_imports, cached_sh, next_sr, style_parent);
                        } else {
                            GravityCssStylesheet* sh = nullptr;
                            if (gravity_css_parse_stylesheet(css_buf.data(), css_buf.size(),
                                                             GRAVITY_CSS_ORIGIN_AUTHOR, page->allocator,
                                                             &sh) == GRAVITY_OK &&
                                sh != nullptr) {
                                if (style_parent != GRAVITY_NODE_INVALID) {
                                    gravity_css_stylesheet_set_implicit_scope_root(sh, style_parent);
                                }
                                if (gravity_css_stylesheet_is_keyframes_only(sh)) {
                                    auto& kfe = page->inline_kf_node_cache[nid];
                                    if (kfe.sheet != nullptr) out_owned_sheets.push_back(kfe.sheet);
                                    kfe = PageKeyframesStyleEntry{style_parent, css_buf, sh};
                                    append_with_imports(append_with_imports, sh, next_sr, style_parent);
                                    continue;
                                }
                                /* Fixed-capacity ring cache with O(1) hash lookup avoids FIFO thrashing
                                 * and O(S^2) scans on pages with hundreds of <style> blocks. */
                                static constexpr size_t kMaxInlineSheetCache = 1024U;
                                size_t slot = 0U;
                                if (page->inline_sheet_cache.size() < kMaxInlineSheetCache) {
                                    slot = page->inline_sheet_cache.size();
                                    page->inline_sheet_cache.push_back(
                                        PageCachedInlineSheet{style_parent, css_hash, css_buf, sh});
                                } else {
                                    slot = page->inline_sheet_next_slot;
                                    page->inline_sheet_next_slot =
                                        (slot + 1U) % kMaxInlineSheetCache;
                                    PageCachedInlineSheet& old = page->inline_sheet_cache[slot];
                                    if (old.sheet != nullptr) out_owned_sheets.push_back(old.sheet);
                                    page->sheet_cache_epoch += 1U;
                                    if (const auto oit = page->inline_sheet_index.find(old.hash);
                                        oit != page->inline_sheet_index.end()) {
                                        auto& vec = oit->second;
                                        vec.erase(std::remove(vec.begin(), vec.end(), slot), vec.end());
                                        if (vec.empty()) page->inline_sheet_index.erase(oit);
                                    }
                                    old = PageCachedInlineSheet{style_parent, css_hash, css_buf, sh};
                                }
                                page->inline_sheet_index[css_hash].push_back(slot);
                                append_with_imports(append_with_imports, sh, next_sr, style_parent);
                            }
                        }
                    }
                }
            } else if (ltag == GRAVITY_ATOM_LINK) {
                GravityStrSpan rel{}, href{};
                if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_REL, &rel) &&
                    gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_HREF, &href) &&
                    link_stylesheet_is_active(doc, nid, rel, def_style_set) &&
                    href.data != nullptr && href.length > 0U) {
                    bool media_ok = true;
                    GravityStrSpan msp{};
                    if (media_atom != GRAVITY_ATOM_INVALID &&
                        gravity_dom_element_get_attr(doc, nid, media_atom, &msp) &&
                        msp.data != nullptr && msp.length > 0U) {
                        media_ok = gravity_css_eval_media_query(msp.data, msp.length, &out_copts);
                    }
                    if (media_ok) {
                        if (const GravityCssStylesheet* sh =
                                find_external_sheet(std::string_view(href.data, href.length))) {
                            append_with_imports(append_with_imports, sh, next_sr,
                                                GRAVITY_NODE_INVALID);
                        }
                    }
                }
            }
            const GravityNodeId own_sr = gravity_dom_shadow_root(doc, nid);
            if (own_sr != GRAVITY_NODE_INVALID) dom_stack.emplace_back(own_sr, own_sr);
        }
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            dom_stack.emplace_back(ch, next_sr);
        }
    }
    for (const auto& ad : page->adopted_sheets) {
        if (ad.second.empty()) continue;
        const uint64_t ad_hash = hash_inline_sheet(ad.first, ad.second);
        const GravityCssStylesheet* cached_ad = nullptr;
        if (const auto ait = page->adopted_sheet_cache.find(ad_hash);
            ait != page->adopted_sheet_cache.end() && ait->second.sheet != nullptr &&
            ait->second.css == ad.second) {
            cached_ad = ait->second.sheet;
        }
        if (cached_ad != nullptr) {
            append_with_imports(append_with_imports, cached_ad, ad.first, GRAVITY_NODE_INVALID);
        } else {
            GravityCssStylesheet* ash = nullptr;
            if (gravity_css_parse_stylesheet(ad.second.data(), ad.second.size(),
                                             GRAVITY_CSS_ORIGIN_AUTHOR, page->allocator,
                                             &ash) == GRAVITY_OK &&
                ash != nullptr) {
                static constexpr size_t kMaxAdoptedSheetCache = 256U;
                if (page->adopted_sheet_cache.size() < kMaxAdoptedSheetCache) {
                    auto& slot = page->adopted_sheet_cache[ad_hash];
                    if (slot.sheet != nullptr) out_owned_sheets.push_back(slot.sheet);
                    slot = PageAdoptedSheetCacheEntry{ad.second, ash};
                } else {
                    out_owned_sheets.push_back(ash);
                }
                append_with_imports(append_with_imports, ash, ad.first, GRAVITY_NODE_INVALID);
            }
        }
    }

    uint64_t lf_hash = kPageFnvOffset;
    for (const auto& lm : page->loaded_font_metrics) {
        lf_hash = fnv1a_mix_bytes(lf_hash, lm.family.data(), lm.family.size());
        lf_hash = fnv1a_mix_val(lf_hash, lm.ch_ratio);
        lf_hash = fnv1a_mix_val(lf_hash, lm.lh_ratio);
    }
    uint64_t inter_hash = kPageFnvOffset;
    for (const auto& ist : inter_states) {
        inter_hash = fnv1a_mix_val(inter_hash, ist.node);
        inter_hash = fnv1a_mix_val(inter_hash, ist.state_bits);
    }
    const uint64_t cur_dom_epoch = gravity_dom_style_epoch(doc);
    const size_t cur_node_count = gravity_document_node_count(doc);
    size_t dirty_leaf_cnt = 0U;
    (void)gravity_dom_style_dirty_leaves(doc, &dirty_leaf_cnt);
    const bool dirty_all = gravity_dom_style_dirty_all(doc);

    if (!page->config.disable_incremental_layout && page->styles != nullptr &&
        page->style_cache_key.valid && out_owned_sheets.empty() &&
        !dirty_all && dirty_leaf_cnt == 0U &&
        page->style_cache_key.doc == doc &&
        page->style_cache_key.dom_style_epoch == cur_dom_epoch &&
        page->style_cache_key.node_count == cur_node_count &&
        page->style_cache_key.sheet_cache_epoch == page->sheet_cache_epoch &&
        page->style_cache_key.loaded_fonts_hash == lf_hash &&
        page->style_cache_key.interaction_hash == inter_hash &&
        page->style_cache_key.viewport_w == out_copts.viewport_width_px &&
        page->style_cache_key.viewport_h == out_copts.viewport_height_px &&
        page->style_cache_key.root_font_px == out_copts.root_font_px &&
        page->style_cache_key.animation_time_sec == out_copts.animation_time_sec &&
        page->style_cache_key.prefers_dark == out_copts.prefers_dark_color_scheme &&
        page->style_cache_key.sheets == out_ordered_sheets &&
        page->style_cache_key.scopes == out_ordered_scopes) {
        if (out_styles_recomputed != nullptr) *out_styles_recomputed = false;
        return GRAVITY_OK;
    }

    gravity_display_list_destroy(page->display_list);
    page->display_list = nullptr;

    GravityStatus rst = GRAVITY_OK;
    if (page->config.disable_incremental_layout || !out_owned_sheets.empty()) {
        gravity_css_style_tree_destroy(page->styles);
        page->styles = nullptr;
        rst = gravity_css_resolve_styles_scoped(
            doc, out_ordered_sheets.empty() ? nullptr : out_ordered_sheets.data(),
            out_ordered_scopes.empty() ? nullptr : out_ordered_scopes.data(),
            out_ordered_sheets.size(), &out_copts, nullptr, 0U, page->allocator, &page->styles);
    } else {
        rst = gravity_css_resolve_styles_incremental(
            doc, out_ordered_sheets.empty() ? nullptr : out_ordered_sheets.data(),
            out_ordered_scopes.empty() ? nullptr : out_ordered_scopes.data(), out_ordered_sheets.size(),
            page->sheet_cache_epoch, &out_copts, page->allocator, &page->styles);
    }
    if (rst == GRAVITY_OK && out_owned_sheets.empty() && page->styles != nullptr) {
        page->style_cache_key.valid = true;
        page->style_cache_key.doc = doc;
        page->style_cache_key.dom_style_epoch = gravity_dom_style_epoch(doc);
        page->style_cache_key.node_count = cur_node_count;
        page->style_cache_key.sheet_cache_epoch = page->sheet_cache_epoch;
        page->style_cache_key.loaded_fonts_hash = lf_hash;
        page->style_cache_key.interaction_hash = inter_hash;
        page->style_cache_key.viewport_w = out_copts.viewport_width_px;
        page->style_cache_key.viewport_h = out_copts.viewport_height_px;
        page->style_cache_key.root_font_px = out_copts.root_font_px;
        page->style_cache_key.animation_time_sec = out_copts.animation_time_sec;
        page->style_cache_key.prefers_dark = out_copts.prefers_dark_color_scheme;
        page->style_cache_key.sheets = out_ordered_sheets;
        page->style_cache_key.scopes = out_ordered_scopes;
    } else {
        page->style_cache_key.valid = false;
    }
    return rst;
}

void fetch_and_load_page_fonts(GravityPage* page);
GravityTextPort page_composite_text_port(GravityPage* page) noexcept;
GravityTextShapingPort page_composite_shaping_port(GravityPage* page) noexcept;
GravityGlyphPort page_composite_glyph_port(GravityPage* page) noexcept;

bool svg_frag_is_ws(char c) noexcept;
std::string svg_frag_lower(std::string_view sv);
std::string_view svg_frag_trim(std::string_view sv) noexcept;
std::string svg_frag_pct_decode(std::string_view sv);

std::string collect_doc_style_text(const GravityDocument* doc) {
    std::string css;
    if (doc == nullptr) return css;
    std::vector<GravityNodeId> stk;
    stk.push_back(gravity_document_root(doc));
    while (!stk.empty()) {
        const GravityNodeId n = stk.back();
        stk.pop_back();
        if (n == GRAVITY_NODE_INVALID) continue;
        if (gravity_dom_node_kind(doc, n) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_local_name(doc, n) == GRAVITY_ATOM_STYLE) {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, n);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT) {
                    const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
                    if (sp.data != nullptr && sp.length > 0U) css.append(sp.data, sp.length);
                }
            }
            css.push_back('\n');
        }
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, n);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }
    return css;
}

bool is_valid_typed_link_param(std::string_view type_tok, std::string_view val, bool& out_is_typed_color) {
    out_is_typed_color = false;
    if (type_tok.empty()) return true;
    const std::string t = svg_frag_lower(svg_frag_trim(type_tok));
    const std::string_view v = svg_frag_trim(val);
    if (v.empty()) return false;
    if (t == "<color>") {
        out_is_typed_color = true;
        if (svg_frag_lower(v) == "currentcolor") return true;
        GravityCssColor c{};
        return gravity_css_parse_color(v.data(), v.size(), &c);
    }
    if (t == "<number>" || t == "<integer>" || t == "<length>" || t == "<percentage>" ||
        t == "<length-percentage>") {
        char* endp = nullptr;
        const std::string vs(v);
        const double dv = std::strtod(vs.c_str(), &endp);
        if (endp == vs.c_str() || !std::isfinite(dv)) return false;
        const std::string suf = svg_frag_lower(svg_frag_trim(std::string_view(endp)));
        if (t == "<integer>") {
            return suf.empty() && vs.find('.') == std::string::npos && vs.find('e') == std::string::npos &&
                   vs.find('E') == std::string::npos;
        }
        if (t == "<number>") return suf.empty();
        if (t == "<percentage>") return suf == "%";
        return suf.empty() || suf == "px" || suf == "em" || suf == "rem" || suf == "pt" ||
               suf == "pc" || suf == "cm" || suf == "mm" || suf == "in" || suf == "q" ||
               suf == "vw" || suf == "vh" || suf == "vmin" || suf == "vmax" ||
               (t == "<length-percentage>" && suf == "%");
    }
    return true;
}

void parse_link_param_list(std::string_view raw,
                           std::vector<std::pair<std::string, std::string>>& out_params,
                           bool overwrite_existing,
                           bool allow_comma_sep = false,
                           std::vector<std::string>* out_typed_color_keys = nullptr) {
    size_t pos = 0U;
    while (pos < raw.size()) {
        const size_t p_idx = raw.find("param(", pos);
        if (p_idx == std::string_view::npos) break;
        size_t i = p_idx + 6U;
        size_t depth = 1U;
        while (i < raw.size() && depth > 0U) {
            if (raw[i] == '(') ++depth;
            else if (raw[i] == ')') --depth;
            ++i;
        }
        if (depth != 0U) break;
        const std::string_view inner = svg_frag_trim(raw.substr(p_idx + 6U, (i - 1U) - (p_idx + 6U)));
        pos = i;
        size_t sep = inner.find(':');
        if (sep == std::string_view::npos && allow_comma_sep) sep = inner.find(',');
        if (sep == std::string_view::npos) continue;
        std::string_view key_part = svg_frag_trim(inner.substr(0U, sep));
        const std::string_view val = svg_frag_trim(inner.substr(sep + 1U));
        std::string_view type_tok;
        if (const size_t lt = key_part.find('<'); lt != std::string_view::npos) {
            type_tok = svg_frag_trim(key_part.substr(lt));
            key_part = svg_frag_trim(key_part.substr(0U, lt));
        }
        if (!key_part.starts_with("--") || key_part.size() <= 2U || val.empty()) continue;
        bool is_typed_color = false;
        if (!is_valid_typed_link_param(type_tok, val, is_typed_color)) continue;
        if (out_typed_color_keys != nullptr) {
            const auto kit = std::find(out_typed_color_keys->begin(), out_typed_color_keys->end(), key_part);
            if (is_typed_color && kit == out_typed_color_keys->end()) {
                out_typed_color_keys->emplace_back(key_part);
            } else if (!is_typed_color && overwrite_existing && kit != out_typed_color_keys->end()) {
                out_typed_color_keys->erase(kit);
            }
        }
        auto it = std::find_if(out_params.begin(), out_params.end(),
                               [&](const auto& kv) { return kv.first == key_part; });
        if (it == out_params.end()) {
            out_params.emplace_back(std::string(key_part), std::string(val));
        } else if (overwrite_existing) {
            it->second.assign(val);
        }
    }
}

void resolve_element_link_params(const GravityDocument* doc,
                                 const GravityStyleTree* styles,
                                 GravityNodeId node,
                                 std::string_view doc_css,
                                 std::string_view url,
                                 std::vector<std::pair<std::string, std::string>>& out_params) {
    out_params.clear();
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return;
    const bool has_doc_lp =
        !doc_css.empty() &&
        (doc_css.find("link-parameters") != std::string_view::npos ||
         doc_css.find("param(") != std::string_view::npos);
    const bool has_url_lp = (url.find(":~:param(") != std::string_view::npos);
    bool has_inline_lp = false;
    {
        GravityStrSpan st_chk{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_STYLE, &st_chk) &&
            st_chk.data != nullptr && st_chk.length > 0U) {
            const std::string_view ssv(st_chk.data, st_chk.length);
            has_inline_lp =
                (ssv.find("link-parameters") != std::string_view::npos ||
                 ssv.find("param(") != std::string_view::npos);
        }
    }
    if (!has_doc_lp && !has_url_lp && !has_inline_lp) return;
    const std::string elem_id = [&]() -> std::string {
        GravityStrSpan sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ID, &sp) &&
            sp.data != nullptr && sp.length > 0U) {
            return std::string(sp.data, sp.length);
        }
        return {};
    }();
    const std::string elem_class = [&]() -> std::string {
        GravityStrSpan sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_CLASS, &sp) &&
            sp.data != nullptr && sp.length > 0U) {
            return std::string(sp.data, sp.length);
        }
        return {};
    }();
    const std::string elem_tag = [&]() -> std::string {
        const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
        return (sp.data != nullptr && sp.length > 0U) ? svg_frag_lower(std::string_view(sp.data, sp.length)) : std::string{};
    }();
    auto has_class = [&](std::string_view cls) -> bool {
        size_t p = 0U;
        while (p < elem_class.size()) {
            while (p < elem_class.size() && svg_frag_is_ws(elem_class[p])) ++p;
            const size_t s = p;
            while (p < elem_class.size() && !svg_frag_is_ws(elem_class[p])) ++p;
            if (p > s && std::string_view(elem_class).substr(s, p - s) == cls) return true;
        }
        return false;
    };
    auto match_simple_sel = [&](std::string_view sel) -> bool {
        sel = svg_frag_trim(sel);
        if (sel.empty()) return false;
        if (sel == "*") return true;
        if (sel.front() == '#') return !elem_id.empty() && sel.substr(1U) == elem_id;
        if (sel.front() == '.') return has_class(sel.substr(1U));
        return svg_frag_lower(sel) == elem_tag;
    };

    std::vector<std::string> typed_color_keys;
    /* 1. Extract link-parameters from matching <style> rules (ordered by specificity: type < class < id). */
    std::vector<std::pair<int, std::string>> url_param_mods;
    if (!doc_css.empty() &&
        (doc_css.find("link-parameters") != std::string_view::npos ||
         doc_css.find("param(") != std::string_view::npos)) {
        std::vector<std::pair<int, std::string>> matched;
        size_t pos = 0U;
        while (pos < doc_css.size()) {
            const size_t lb = doc_css.find('{', pos);
            if (lb == std::string_view::npos) break;
            const size_t rb = doc_css.find('}', lb + 1U);
            if (rb == std::string_view::npos) break;
            const std::string_view sel_list = svg_frag_trim(doc_css.substr(pos, lb - pos));
            const std::string_view body = doc_css.substr(lb + 1U, rb - lb - 1U);
            pos = rb + 1U;
            const size_t lp = body.find("link-parameters");
            std::string_view lp_val;
            if (lp != std::string_view::npos) {
                const size_t colon = body.find(':', lp);
                if (colon != std::string_view::npos) {
                    const size_t semi = body.find(';', colon);
                    lp_val = svg_frag_trim(body.substr(
                        colon + 1U, (semi == std::string_view::npos) ? (body.size() - colon - 1U) : (semi - colon - 1U)));
                }
            }
            const size_t bg_p = body.find("background-image");
            std::string_view bg_val;
            if (bg_p != std::string_view::npos && body.find("param(", bg_p) != std::string_view::npos) {
                const size_t colon = body.find(':', bg_p);
                if (colon != std::string_view::npos) {
                    const size_t semi = body.find(';', colon);
                    const std::string_view bv = svg_frag_trim(body.substr(
                        colon + 1U, (semi == std::string_view::npos) ? (body.size() - colon - 1U) : (semi - colon - 1U)));
                    if (bv.find("url(") != std::string_view::npos && bv.find("param(") != std::string_view::npos) {
                        bg_val = bv;
                    }
                }
            }
            if (lp_val.empty() && bg_val.empty()) continue;
            size_t sc = 0U;
            while (sc < sel_list.size()) {
                const size_t comma = sel_list.find(',', sc);
                const std::string_view sel = svg_frag_trim(
                    sel_list.substr(sc, (comma == std::string_view::npos) ? (sel_list.size() - sc) : (comma - sc)));
                sc = (comma == std::string_view::npos) ? sel_list.size() : (comma + 1U);
                if (!match_simple_sel(sel)) continue;
                const int sp = (!sel.empty() && sel.front() == '#') ? 3 : ((!sel.empty() && sel.front() == '.') ? 2 : 1);
                if (!lp_val.empty()) matched.emplace_back(sp, std::string(lp_val));
                if (!bg_val.empty()) url_param_mods.emplace_back(sp, std::string(bg_val));
            }
        }
        std::stable_sort(matched.begin(), matched.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [sp, val] : matched) {
            (void)sp;
            if (svg_frag_lower(svg_frag_trim(val)) == "none") {
                out_params.clear();
                typed_color_keys.clear();
            } else {
                parse_link_param_list(val, out_params, true, false, &typed_color_keys);
            }
        }
    }

    /* 2. Inline style="link-parameters: ..." overrides stylesheet rules. */
    {
        GravityStrSpan st_sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_STYLE, &st_sp) &&
            st_sp.data != nullptr && st_sp.length > 0U) {
            const std::string_view sv(st_sp.data, st_sp.length);
            const size_t lp = sv.find("link-parameters");
            if (lp != std::string_view::npos) {
                const size_t colon = sv.find(':', lp);
                if (colon != std::string_view::npos) {
                    const size_t semi = sv.find(';', colon);
                    const std::string_view val = svg_frag_trim(sv.substr(
                        colon + 1U, (semi == std::string_view::npos) ? (sv.size() - colon - 1U) : (semi - colon - 1U)));
                    if (svg_frag_lower(val) == "none") {
                        out_params.clear();
                        typed_color_keys.clear();
                    } else {
                        parse_link_param_list(val, out_params, true, false, &typed_color_keys);
                    }
                }
            }
            if (sv.find("background-image") != std::string_view::npos &&
                sv.find("param(") != std::string_view::npos) {
                url_param_mods.emplace_back(100, std::string(sv));
            }
        }
    }

    /* 3. URL fragment directive #:~:param(--k:v) / #:~:param(--k,v) overrides link-parameters. */
    if (const size_t dir = url.find(":~:param("); dir != std::string_view::npos) {
        const std::string dec = svg_frag_pct_decode(url.substr(dir + 3U));
        parse_link_param_list(dec, out_params, true, true, &typed_color_keys);
    }

    /* 4. CSS url("..." param(--k:v)) modifiers take highest precedence per CSS Link Params §2.1. */
    if (!url_param_mods.empty()) {
        std::stable_sort(url_param_mods.begin(), url_param_mods.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [sp, bv] : url_param_mods) {
            (void)sp;
            parse_link_param_list(bv, out_params, true, false, &typed_color_keys);
        }
    }

    /* 5. Expand var(--name) references inside param(...) values from element CSS custom properties. */
    if (!out_params.empty()) {
        std::vector<std::pair<std::string, std::string>> cprops;
        auto set_cp = [&](std::string_view k, std::string_view v) {
            auto it = std::find_if(cprops.begin(), cprops.end(), [&](const auto& kv) { return kv.first == k; });
            if (it == cprops.end()) cprops.emplace_back(std::string(k), std::string(v));
            else it->second.assign(v);
        };
        auto harvest_vars = [&](std::string_view decls) {
            size_t p = 0U;
            while (p < decls.size()) {
                const size_t sc = decls.find(';', p);
                const std::string_view d = decls.substr(p, sc == std::string_view::npos ? decls.size() - p : sc - p);
                const size_t col = d.find(':');
                if (col != std::string_view::npos) {
                    const std::string_view k = svg_frag_trim(d.substr(0U, col));
                    const std::string_view v = svg_frag_trim(d.substr(col + 1U));
                    if (k.starts_with("--") && k.size() > 2U && !v.empty()) set_cp(k, v);
                }
                if (sc == std::string_view::npos) break;
                p = sc + 1U;
            }
        };
        if (!doc_css.empty()) {
            size_t pos = 0U;
            while (pos < doc_css.size()) {
                const size_t lb = doc_css.find('{', pos);
                if (lb == std::string_view::npos) break;
                const size_t rb = doc_css.find('}', lb + 1U);
                if (rb == std::string_view::npos) break;
                const std::string_view sel_list = svg_frag_trim(doc_css.substr(pos, lb - pos));
                const std::string_view body = doc_css.substr(lb + 1U, rb - lb - 1U);
                pos = rb + 1U;
                size_t sc = 0U;
                while (sc < sel_list.size()) {
                    const size_t cm = sel_list.find(',', sc);
                    const std::string_view sel = svg_frag_trim(sel_list.substr(sc, cm == std::string_view::npos ? sel_list.size() - sc : cm - sc));
                    sc = cm == std::string_view::npos ? sel_list.size() : cm + 1U;
                    if (match_simple_sel(sel)) harvest_vars(body);
                }
            }
        }
        {
            GravityStrSpan st_sp{};
            if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_STYLE, &st_sp) &&
                st_sp.data != nullptr && st_sp.length > 0U) {
                harvest_vars(std::string_view(st_sp.data, st_sp.length));
            }
        }
        if (!cprops.empty()) {
            for (auto& kv : out_params) {
                if (kv.second.starts_with("var(") && kv.second.back() == ')') {
                    const std::string_view vname = svg_frag_trim(std::string_view(kv.second).substr(4U, kv.second.size() - 5U));
                    const auto it = std::find_if(cprops.begin(), cprops.end(), [&](const auto& c) { return c.first == vname; });
                    if (it != cprops.end()) kv.second = it->second;
                }
            }
        }
    }

    /* 6. Resolve typed <color> currentColor against host element's computed color; untyped passes through. */
    if (styles != nullptr && !out_params.empty() && !typed_color_keys.empty()) {
        const GravityComputedStyle* cst = gravity_css_style_for_node(styles, node);
        if (cst != nullptr) {
            char cbuf[32]{};
            std::snprintf(cbuf, sizeof(cbuf), "rgb(%u,%u,%u)",
                          static_cast<unsigned>(cst->color.r),
                          static_cast<unsigned>(cst->color.g),
                          static_cast<unsigned>(cst->color.b));
            for (auto& kv : out_params) {
                if (svg_frag_lower(kv.second) == "currentcolor" &&
                    std::find(typed_color_keys.begin(), typed_color_keys.end(), kv.first) != typed_color_keys.end()) {
                    kv.second = cbuf;
                }
            }
        }
    }
}

void apply_svg_env_params_to_bytes(std::vector<uint8_t>& enc,
                                   const std::vector<std::pair<std::string, std::string>>& params) {
    if (enc.size() < 4U) return;
    std::string xml(reinterpret_cast<const char*>(enc.data()), enc.size());
    if (xml.find("env(") == std::string::npos) return;

    std::string out;
    out.reserve(xml.size());
    size_t i = 0U;
    while (i < xml.size()) {
        const size_t e = xml.find("env(", i);
        if (e == std::string::npos) {
            out.append(xml.data() + i, xml.size() - i);
            break;
        }
        out.append(xml.data() + i, e - i);
        size_t j = e + 4U;
        size_t depth = 1U;
        while (j < xml.size() && depth > 0U) {
            if (xml[j] == '(') ++depth;
            else if (xml[j] == ')') --depth;
            ++j;
        }
        if (depth != 0U) {
            out.append(xml.data() + e, xml.size() - e);
            break;
        }
        const std::string_view inner = std::string_view(xml).substr(e + 4U, (j - 1U) - (e + 4U));
        const size_t comma = inner.find(',');
        const std::string_view name = svg_frag_trim((comma == std::string_view::npos) ? inner : inner.substr(0U, comma));
        const std::string_view fb = (comma == std::string_view::npos) ? std::string_view{} : svg_frag_trim(inner.substr(comma + 1U));
        const auto it = std::find_if(params.begin(), params.end(),
                                     [&](const auto& kv) { return kv.first == name; });
        if (it != params.end()) {
            out.append(it->second);
        } else if (!fb.empty()) {
            out.append(fb);
        } else {
            out.append("none");
        }
        i = j;
    }
    enc.assign(out.begin(), out.end());
}

constexpr size_t kMaxExternalSvgInlineDepth = 4U;
constexpr size_t kMaxExternalSvgInlineBytes = 512U * 1024U;
constexpr size_t kMaxExternalSvgInlinedRefs = 64U;

bool extract_svg_elem_by_id(std::string_view xml, std::string_view target_id, std::string& out_elem) {
    out_elem.clear();
    if (target_id.empty()) return false;
    size_t i = 0U;
    while (i < xml.size()) {
        const size_t lt = xml.find('<', i);
        if (lt == std::string_view::npos) break;
        if (xml.substr(lt).starts_with("<!--")) {
            const size_t ce = xml.find("-->", lt + 4U);
            i = (ce == std::string_view::npos) ? xml.size() : (ce + 3U);
            continue;
        }
        if (xml.substr(lt).starts_with("<![CDATA[")) {
            const size_t ce = xml.find("]]>", lt + 9U);
            i = (ce == std::string_view::npos) ? xml.size() : (ce + 3U);
            continue;
        }
        if (lt + 1U < xml.size() && (xml[lt + 1U] == '/' || xml[lt + 1U] == '?' || xml[lt + 1U] == '!')) {
            const size_t gt = xml.find('>', lt + 1U);
            i = (gt == std::string_view::npos) ? xml.size() : (gt + 1U);
            continue;
        }
        size_t gt = lt + 1U;
        char quote = '\0';
        while (gt < xml.size()) {
            const char ch = xml[gt];
            if (quote != '\0') { if (ch == quote) quote = '\0'; }
            else if (ch == '"' || ch == '\'') quote = ch;
            else if (ch == '>') break;
            ++gt;
        }
        if (gt >= xml.size()) break;
        const std::string_view tag_hdr = xml.substr(lt, gt - lt + 1U);
        bool id_match = false;
        size_t p = 1U;
        while (p < tag_hdr.size() && !svg_frag_is_ws(tag_hdr[p]) && tag_hdr[p] != '>' && tag_hdr[p] != '/') ++p;
        while (p < tag_hdr.size()) {
            while (p < tag_hdr.size() && svg_frag_is_ws(tag_hdr[p])) ++p;
            const size_t ns = p;
            while (p < tag_hdr.size() && tag_hdr[p] != '=' && !svg_frag_is_ws(tag_hdr[p]) &&
                   tag_hdr[p] != '>' && tag_hdr[p] != '/') {
                ++p;
            }
            const std::string_view aname = tag_hdr.substr(ns, p - ns);
            while (p < tag_hdr.size() && svg_frag_is_ws(tag_hdr[p])) ++p;
            if (p >= tag_hdr.size() || tag_hdr[p] == '>' || tag_hdr[p] == '/') break;
            if (tag_hdr[p] != '=') { ++p; continue; }
            ++p;
            while (p < tag_hdr.size() && svg_frag_is_ws(tag_hdr[p])) ++p;
            if (p >= tag_hdr.size()) break;
            std::string_view aval;
            if (tag_hdr[p] == '"' || tag_hdr[p] == '\'') {
                const char q = tag_hdr[p++];
                const size_t vs = p;
                while (p < tag_hdr.size() && tag_hdr[p] != q) ++p;
                aval = tag_hdr.substr(vs, p - vs);
                if (p < tag_hdr.size()) ++p;
            } else {
                const size_t vs = p;
                while (p < tag_hdr.size() && !svg_frag_is_ws(tag_hdr[p]) && tag_hdr[p] != '>') ++p;
                aval = tag_hdr.substr(vs, p - vs);
            }
            if (aname == "id" && aval == target_id) {
                id_match = true;
                break;
            }
        }
        const bool self_close = (gt > lt && xml[gt - 1U] == '/');
        if (!id_match) {
            i = gt + 1U;
            continue;
        }
        if (self_close) {
            out_elem.assign(xml.substr(lt, gt - lt + 1U));
            return true;
        }
        size_t depth = 1U;
        size_t j = gt + 1U;
        while (j < xml.size() && depth > 0U) {
            const size_t nlt = xml.find('<', j);
            if (nlt == std::string_view::npos) break;
            if (xml.substr(nlt).starts_with("<!--")) {
                const size_t ce = xml.find("-->", nlt + 4U);
                j = (ce == std::string_view::npos) ? xml.size() : (ce + 3U);
                continue;
            }
            if (xml.substr(nlt).starts_with("<![CDATA[")) {
                const size_t ce = xml.find("]]>", nlt + 9U);
                j = (ce == std::string_view::npos) ? xml.size() : (ce + 3U);
                continue;
            }
            size_t ngt = nlt + 1U;
            char nq = '\0';
            while (ngt < xml.size()) {
                const char ch = xml[ngt];
                if (nq != '\0') { if (ch == nq) nq = '\0'; }
                else if (ch == '"' || ch == '\'') nq = ch;
                else if (ch == '>') break;
                ++ngt;
            }
            if (ngt >= xml.size()) break;
            if (nlt + 1U < xml.size() && xml[nlt + 1U] == '/') {
                --depth;
                if (depth == 0U) {
                    out_elem.assign(xml.substr(lt, ngt - lt + 1U));
                    return true;
                }
            } else if (nlt + 1U < xml.size() && xml[nlt + 1U] != '?' && xml[nlt + 1U] != '!' &&
                       xml[ngt - 1U] != '/') {
                ++depth;
            }
            j = ngt + 1U;
        }
        return false;
    }
    return false;
}

void namespace_svg_fragment_ids(std::string& frag, std::string_view prefix) {
    std::vector<std::string> ids;
    size_t i = 0U;
    while (i < frag.size()) {
        const size_t p = frag.find("id=", i);
        if (p == std::string::npos) break;
        if (p > 0U && !svg_frag_is_ws(frag[p - 1U])) { i = p + 3U; continue; }
        size_t q = p + 3U;
        if (q < frag.size() && (frag[q] == '"' || frag[q] == '\'')) {
            const char qc = frag[q++];
            const size_t vs = q;
            while (q < frag.size() && frag[q] != qc) ++q;
            if (q > vs) {
                const std::string id = frag.substr(vs, q - vs);
                if (!id.starts_with("__gext") && std::find(ids.begin(), ids.end(), id) == ids.end()) {
                    ids.push_back(id);
                }
            }
            i = q + 1U;
        } else {
            i = p + 3U;
        }
    }
    if (ids.empty()) return;
    std::sort(ids.begin(), ids.end(), [](const std::string& a, const std::string& b) {
        return a.size() > b.size();
    });
    auto replace_all = [](std::string& s, const std::string& from, const std::string& to) {
        size_t pos = 0U;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    for (const std::string& id : ids) {
        const std::string nid = std::string(prefix) + id;
        replace_all(frag, "id=\"" + id + "\"", "id=\"" + nid + "\"");
        replace_all(frag, "id='" + id + "'", "id='" + nid + "'");
        replace_all(frag, "\"#" + id + "\"", "\"#" + nid + "\"");
        replace_all(frag, "'#" + id + "'", "'#" + nid + "'");
        replace_all(frag, "url(#" + id + ")", "url(#" + nid + ")");
        replace_all(frag, "url(\"#" + id + "\")", "url(\"#" + nid + "\")");
        replace_all(frag, "url('#" + id + "')", "url('#" + nid + "')");
    }
}

std::string svg_frag_get_attr(std::string_view tag, std::string_view name_lower);
bool apply_svg_fragment_to_bytes(std::vector<uint8_t>& enc, std::string_view url);
bool svg_frag_parse_strict_num(std::string_view s, float& out_v) noexcept;
std::string svg_frag_get_attr(std::string_view tag_hdr, std::string_view name_lc);
std::string svg_frag_set_or_replace_attr(std::string open_tag, std::string_view attr_name, std::string_view attr_val);

void inline_external_svg_refs(GravityPage* page,
                              std::string_view base_url,
                              std::vector<uint8_t>& enc,
                              size_t depth,
                              size_t& ref_counter,
                              std::vector<std::string>& seen_urls) {
    if (page == nullptr || depth >= kMaxExternalSvgInlineDepth || enc.size() < 8U ||
        enc.size() > kMaxExternalSvgInlineBytes) {
        return;
    }
    std::string xml(reinterpret_cast<const char*>(enc.data()), enc.size());
    const bool has_hash = (xml.find('#') != std::string::npos);
    const bool has_use_tag = (xml.find("<use") != std::string::npos);
    const bool has_img_tag = (xml.find("<image") != std::string::npos || xml.find("<feImage") != std::string::npos ||
                              xml.find("<feimage") != std::string::npos);
    if (!has_hash && !has_use_tag && !has_img_tag) return;
    if (xml.find("href=") == std::string::npos && xml.find("url(") == std::string::npos) return;

    auto fetch_ext = [&](std::string_view ext_url, std::vector<uint8_t>& out_b, std::string& out_resolved,
                         bool require_same_origin = false) -> bool {
        out_b.clear();
        out_resolved.clear();
        if (ext_url.starts_with("data:")) {
            if (try_extract_data_uri(ext_url, out_b) && !out_b.empty()) {
                out_resolved.assign(ext_url);
                return true;
            }
            return false;
        }
        if (page->config.transport.execute == nullptr) return false;
        GravityUrl* base_obj = nullptr;
        bool own_base = false;
        if (!base_url.empty()) {
            if (gravity_url_parse(base_url.data(), base_url.size(), page->url,
                                  page->allocator, &base_obj) == GRAVITY_OK) {
                own_base = true;
            }
        }
        GravityUrl* resolved = nullptr;
        const GravityStatus p_st = gravity_url_parse(
            ext_url.data(), ext_url.size(), own_base ? base_obj : page->url,
            page->allocator, &resolved);
        if (own_base) gravity_url_destroy(base_obj);
        if (p_st != GRAVITY_OK) {
            return false;
        }
        bool allowed = (page->csp == nullptr ||
                        gravity_csp_allows_url(page->csp, GRAVITY_CSP_IMG_SRC, resolved));
        bool same_origin = true;
        if (page->url != nullptr) {
            const GravityOrigin doc_o = gravity_url_origin(page->url);
            const GravityOrigin ref_o = gravity_url_origin(resolved);
            if (doc_o.is_opaque || ref_o.is_opaque || doc_o.port != ref_o.port ||
                !gravity_str_eq_ascii_ci(doc_o.scheme, ref_o.scheme) ||
                !gravity_str_eq_ascii_ci(doc_o.host, ref_o.host)) {
                same_origin = false;
            }
        }
        if (allowed && require_same_origin && !same_origin) {
            /* SVG 2 §5.6: external <use> resources must be same-origin. */
            allowed = false;
        }
        bool ok = false;
        if (allowed) {
            const GravityStrSpan href = gravity_url_href(resolved);
            if (href.data != nullptr && href.length > 0U) {
                std::string full_key(href.data, href.length);
                if (const size_t hpos = full_key.find('#'); hpos != std::string::npos) {
                    full_key.resize(hpos);
                }
                if (std::find(seen_urls.begin(), seen_urls.end(), full_key) == seen_urls.end()) {
                    out_resolved = full_key;
                    if (page->subresource_cache.find(full_key) == page->subresource_cache.end()) {
                        std::vector<PrefetchJob> jobs;
                        /* SVG 2 §16.1 / Fetch: cross-origin external SVG paint servers require CORS. */
                        const GravityFetchMode fmode =
                            same_origin ? GRAVITY_FETCH_MODE_NO_CORS : GRAVITY_FETCH_MODE_CORS;
                        jobs.push_back(PrefetchJob{full_key, fmode,
                                                   GRAVITY_CREDENTIALS_SAME_ORIGIN, true});
                        prefetch_subresources_parallel(page, jobs);
                    }
                    const auto cit = page->subresource_cache.find(full_key);
                    if (cit != page->subresource_cache.end() && cit->second.ok &&
                        !cit->second.bytes.empty() && cit->second.bytes.size() <= kMaxExternalSvgInlineBytes) {
                        out_b = cit->second.bytes;
                        ok = true;
                    }
                }
            }
        }
        gravity_url_destroy(resolved);
        return ok;
    };

    std::unordered_map<std::string, std::string> ext_cache;
    std::string appended_defs;
    size_t inlined_count = 0U;

    auto resolve_ref = [&](std::string_view raw_ref, bool is_use_elem) -> std::string {
        raw_ref = svg_frag_trim(raw_ref);
        if (raw_ref.empty() || raw_ref.front() == '#') return {};
        if (is_use_elem && raw_ref.starts_with("data:")) return {};
        const size_t hpos = raw_ref.find('#');
        if (hpos == std::string_view::npos && is_use_elem) {
            /* SVG 2 §5.6: external <use> without fragment references external root <svg>. */
            const std::string map_key = std::string(raw_ref) + "#__root";
            if (const auto mit = ext_cache.find(map_key); mit != ext_cache.end()) return mit->second;
            if (inlined_count >= kMaxExternalSvgInlinedRefs) return {};
            std::vector<uint8_t> ext_bytes;
            std::string resolved_url;
            if (!fetch_ext(raw_ref, ext_bytes, resolved_url, is_use_elem) || ext_bytes.empty()) return {};
            std::string bundle(reinterpret_cast<const char*>(ext_bytes.data()), ext_bytes.size());
            const size_t sp = bundle.find("<svg");
            if (sp == std::string::npos) return {};
            if (sp > 0U) bundle.erase(0U, sp);
            const size_t gt = bundle.find('>');
            if (gt == std::string::npos) return {};
            const std::string prefix = "__gext" + std::to_string(++ref_counter) + "_";
            const std::string root_id = prefix + "root";
            namespace_svg_fragment_ids(bundle, prefix);
            const size_t gt2 = bundle.find('>');
            if (gt2 == std::string::npos) return {};
            bundle.insert(bundle[gt2 - 1U] == '/' ? (gt2 - 1U) : gt2, " id=\"" + root_id + "\"");
            if (xml.size() + appended_defs.size() + bundle.size() > kMaxExternalSvgInlineBytes) return {};
            appended_defs.append(bundle);
            ++inlined_count;
            const std::string new_ref = "#" + root_id;
            ext_cache.emplace(map_key, new_ref);
            return new_ref;
        }
        if (hpos == std::string_view::npos || hpos == 0U || hpos + 1U >= raw_ref.size()) return {};
        const std::string_view ext_url = raw_ref.substr(0U, hpos);
        const std::string_view frag_id = raw_ref.substr(hpos + 1U);
        const std::string map_key = std::string(ext_url) + "#" + std::string(frag_id);
        if (const auto mit = ext_cache.find(map_key); mit != ext_cache.end()) return mit->second;
        if (inlined_count >= kMaxExternalSvgInlinedRefs ||
            xml.size() + appended_defs.size() > kMaxExternalSvgInlineBytes) {
            return {};
        }
        std::vector<uint8_t> ext_bytes;
        std::string resolved_url;
        if (!fetch_ext(ext_url, ext_bytes, resolved_url)) return {};
        seen_urls.push_back(resolved_url);
        inline_external_svg_refs(page, resolved_url, ext_bytes, depth + 1U, ref_counter, seen_urls);
        seen_urls.pop_back();
        const std::string_view ext_xml(reinterpret_cast<const char*>(ext_bytes.data()), ext_bytes.size());
        std::string frag_xml;
        if (!extract_svg_elem_by_id(ext_xml, frag_id, frag_xml)) return {};
        /* Also pull any already-inlined <defs data-gravity-ext="1"> or local <defs> referenced by frag_xml. */
        std::vector<std::string> dep_frags;
        if (frag_xml.find('#') != std::string::npos) {
            size_t dp = 0U;
            while (dp < frag_xml.size() && dep_frags.size() < kMaxExternalSvgInlinedRefs) {
                const size_t hp = frag_xml.find('#', dp);
                if (hp == std::string::npos) break;
                size_t he = hp + 1U;
                while (he < frag_xml.size() && frag_xml[he] != '"' && frag_xml[he] != '\'' &&
                       frag_xml[he] != ')' && !svg_frag_is_ws(frag_xml[he])) {
                    ++he;
                }
                const std::string dep_id = frag_xml.substr(hp + 1U, he - (hp + 1U));
                if (!dep_id.empty() && dep_id != frag_id &&
                    frag_xml.find("id=\"" + dep_id + "\"") == std::string::npos &&
                    frag_xml.find("id='" + dep_id + "'") == std::string::npos) {
                    std::string dep_el;
                    if (extract_svg_elem_by_id(ext_xml, dep_id, dep_el)) {
                        dep_frags.push_back(std::move(dep_el));
                    }
                }
                dp = he;
            }
        }
        std::string bundle;
        for (const std::string& df : dep_frags) bundle.append(df);
        bundle.append(frag_xml);
        const std::string prefix = "__gext" + std::to_string(++ref_counter) + "_";
        namespace_svg_fragment_ids(bundle, prefix);
        if (ext_xml.find(":target") != std::string_view::npos) {
            size_t stp = 0U;
            while ((stp = ext_xml.find("<style", stp)) != std::string_view::npos) {
                const size_t sgt = ext_xml.find('>', stp);
                const size_t se = (sgt != std::string_view::npos) ? ext_xml.find("</style>", sgt + 1U) : std::string_view::npos;
                if (se == std::string_view::npos) break;
                std::string sc(ext_xml.substr(sgt + 1U, se - (sgt + 1U)));
                const std::string tsel = "#" + prefix + std::string(frag_id);
                size_t tp = 0U;
                while ((tp = sc.find(":target", tp)) != std::string::npos) {
                    sc.replace(tp, 7U, tsel);
                    tp += tsel.size();
                }
                bundle.insert(0U, "<style>" + sc + "</style>");
                stp = se + 8U;
            }
        }
        if (xml.size() + appended_defs.size() + bundle.size() > kMaxExternalSvgInlineBytes) return {};
        appended_defs.append(bundle);
        ++inlined_count;
        const std::string new_ref = "#" + prefix + std::string(frag_id);
        ext_cache.emplace(map_key, new_ref);
        return new_ref;
    };

    std::string out;
    out.reserve(xml.size());
    size_t i = 0U;
    while (i < xml.size()) {
        const size_t hpos = xml.find("href=", i);
        const size_t upos = xml.find("url(", i);
        size_t next = std::min(hpos, upos);
        if (next == std::string::npos) {
            out.append(xml.data() + i, xml.size() - i);
            break;
        }
        out.append(xml.data() + i, next - i);
        if (next == hpos) {
            out.append("href=");
            size_t q = hpos + 5U;
            if (q < xml.size() && (xml[q] == '"' || xml[q] == '\'')) {
                const char qc = xml[q++];
                const size_t ve = xml.find(qc, q);
                if (ve != std::string::npos) {
                    const std::string_view val = std::string_view(xml).substr(q, ve - q);
                    const size_t tag_open = xml.rfind('<', hpos);
                    const bool is_use_elem =
                        (tag_open != std::string::npos &&
                         xml.compare(tag_open + 1U, 3U, "use") == 0 &&
                         (tag_open + 4U >= xml.size() || svg_frag_is_ws(xml[tag_open + 4U])));
                    const bool is_img_elem =
                        (tag_open != std::string::npos &&
                         xml.compare(tag_open + 1U, 5U, "image") == 0 &&
                         (tag_open + 6U >= xml.size() || svg_frag_is_ws(xml[tag_open + 6U])));
                    const bool is_feimg_elem =
                        (tag_open != std::string::npos &&
                         (xml.compare(tag_open + 1U, 7U, "feImage") == 0 ||
                          xml.compare(tag_open + 1U, 7U, "feimage") == 0) &&
                         (tag_open + 8U >= xml.size() || svg_frag_is_ws(xml[tag_open + 8U])));
                    std::string repl;
                    if ((is_img_elem || is_feimg_elem) && !val.empty() && !val.starts_with("data:") && !val.starts_with("#")) {
                        std::vector<uint8_t> ib;
                        std::string ires;
                        if (fetch_ext(val, ib, ires) && !ib.empty() &&
                            xml.size() + appended_defs.size() + ib.size() * 2U <= kMaxExternalSvgInlineBytes) {
                            const std::string rlow = svg_frag_lower(val);
                            std::string mime = "image/svg+xml";
                            if (rlow.find(".png") != std::string::npos) mime = "image/png";
                            else if (rlow.find(".jpg") != std::string::npos || rlow.find(".jpeg") != std::string::npos) mime = "image/jpeg";
                            else if (rlow.find(".gif") != std::string::npos) mime = "image/gif";
                            if (mime == "image/svg+xml") {
                                if (is_feimg_elem && tag_open != std::string::npos) {
                                    const size_t t_end = xml.find('>', tag_open);
                                    if (t_end != std::string::npos) {
                                        const std::string_view tag_sv(xml.data() + tag_open, t_end - tag_open + 1U);
                                        const std::string st_attr = svg_frag_get_attr(tag_sv, "style");
                                        if (st_attr.find("link-parameters") != std::string::npos) {
                                            std::vector<std::pair<std::string, std::string>> fparams;
                                            parse_link_param_list(st_attr, fparams, true, true);
                                            apply_svg_env_params_to_bytes(ib, fparams);
                                        }
                                    }
                                }
                                apply_svg_fragment_to_bytes(ib, val);
                            }
                            repl = "data:" + mime + ";base64," + encode_base64_str(ib.data(), ib.size());
                            ++inlined_count;
                        }
                    } else if (!((is_img_elem || is_feimg_elem) && val.starts_with("data:"))) {
                        repl = resolve_ref(val, is_use_elem);
                    }
                    out.push_back(qc);
                    if (!repl.empty()) out.append(repl);
                    else out.append(val);
                    out.push_back(qc);
                    i = ve + 1U;
                    continue;
                }
            }
            i = hpos + 5U;
        } else {
            out.append("url(");
            size_t q = upos + 4U;
            while (q < xml.size() && svg_frag_is_ws(xml[q])) { out.push_back(xml[q++]); }
            char qc = '\0';
            if (q < xml.size() && (xml[q] == '"' || xml[q] == '\'')) { qc = xml[q++]; }
            const size_t ve = (qc != '\0') ? xml.find(qc, q) : xml.find(')', q);
            if (ve != std::string::npos) {
                const std::string_view val = std::string_view(xml).substr(q, ve - q);
                const std::string repl = resolve_ref(val, false);
                if (qc != '\0') out.push_back(qc);
                if (!repl.empty()) out.append(repl);
                else out.append(val);
                if (qc != '\0') { out.push_back(qc); i = ve + 1U; }
                else { i = ve; }
                continue;
            }
            i = upos + 4U;
        }
    }
    if (inlined_count > 0U) {
        if (!appended_defs.empty()) {
            const size_t close_svg = out.rfind("</svg");
            if (close_svg != std::string::npos) {
                out.insert(close_svg, "<defs data-gravity-ext=\"1\">" + appended_defs + "</defs>");
            }
        }
        enc.assign(out.begin(), out.end());
    }
}

bool apply_svg_fragment_to_bytes(std::vector<uint8_t>& enc, std::string_view url);
bool svg_frag_parse_strict_num(std::string_view s, float& out_v) noexcept;
std::string svg_frag_get_attr(std::string_view tag_hdr, std::string_view name_lc);
std::string svg_frag_set_or_replace_attr(std::string open_tag, std::string_view attr_name, std::string_view attr_val);

GravityStatus rebuild_style_and_layout_impl(GravityPage* page,
                                            bool with_paint,
                                            bool reuse_existing_styles = false) {
    GravityDocument* doc =
        (page != nullptr && page->active_parsing_doc != nullptr)
            ? page->active_parsing_doc
            : gravity_page_document_mut(page);
    if (doc == nullptr) return GRAVITY_ERR_INVALID_STATE;

    GravityLayoutTree* prev_layout = page->layout;
    page->layout = nullptr;

    /* Incremental dirty-subtree short-circuit: snapshot dirty leaf computed styles before cascade. */
    struct DirtyLeafStyleSnap {
        GravityNodeId node = GRAVITY_NODE_INVALID;
        GravityComputedStyle style{};
        GravityComputedStyleExt ext{};
    };
    std::vector<DirtyLeafStyleSnap> pre_leaf_snaps;
    const GravityStyleTree* pre_styles_ptr = page->styles;
    const size_t pre_font_count = page->loaded_fonts.size();
    const size_t pre_ext_sheet_count = page->external_sheets.size();
    bool can_check_leaf_noop = false;
    if (!page->config.disable_incremental_layout && !with_paint && !reuse_existing_styles &&
        page->styles != nullptr && prev_layout != nullptr && !page->style_needs_layout) {
        size_t dl_cnt = 0U;
        const GravityNodeId* dl_nodes = gravity_dom_style_dirty_leaves(doc, &dl_cnt);
        if (!gravity_dom_style_dirty_all(doc) && dl_nodes != nullptr &&
            dl_cnt > 0U && dl_cnt <= kMaxIncrementalDirtyLeafSnapshot) {
            can_check_leaf_noop = true;
            pre_leaf_snaps.reserve(dl_cnt);
            for (size_t li = 0U; li < dl_cnt; ++li) {
                const GravityNodeId ln = dl_nodes[li];
                const GravityAtom ltag =
                    (gravity_dom_node_kind(doc, ln) == GRAVITY_NODE_ELEMENT)
                        ? gravity_dom_node_local_name(doc, ln)
                        : GRAVITY_ATOM_INVALID;
                if (ltag == GRAVITY_ATOM_SVG || ltag == GRAVITY_ATOM_IMG ||
                    ltag == GRAVITY_ATOM_STYLE || ltag == GRAVITY_ATOM_LINK ||
                    ltag == GRAVITY_ATOM_INPUT || ltag == GRAVITY_ATOM_TEXTAREA ||
                    ltag == GRAVITY_ATOM_SELECT || ltag == GRAVITY_ATOM_OPTION ||
                    ltag == GRAVITY_ATOM_TD || ltag == GRAVITY_ATOM_TH ||
                    ltag == GRAVITY_ATOM_IFRAME ||
                    gravity_dom_node_namespace(doc, ln) == GRAVITY_NS_SVG ||
                    gravity_css_before_style_ext_for_node(page->styles, ln) != nullptr ||
                    gravity_css_after_style_ext_for_node(page->styles, ln) != nullptr) {
                    can_check_leaf_noop = false;
                    break;
                }
                const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, ln);
                if (tag_sp.data != nullptr &&
                    (gravity_str_eq_ascii_ci(tag_sp, {"canvas", 6U}) ||
                     gravity_str_eq_ascii_ci(tag_sp, {"details", 7U}) ||
                     gravity_str_eq_ascii_ci(tag_sp, {"video", 5U}) ||
                     gravity_str_eq_ascii_ci(tag_sp, {"meter", 5U}) ||
                     gravity_str_eq_ascii_ci(tag_sp, {"progress", 8U}))) {
                    can_check_leaf_noop = false;
                    break;
                }
                const GravityComputedStyle* pcs = gravity_css_style_for_node(page->styles, ln);
                const GravityComputedStyleExt* pex = gravity_css_style_ext_for_node(page->styles, ln);
                if (pcs == nullptr || pex == nullptr) {
                    can_check_leaf_noop = false;
                    break;
                }
                pre_leaf_snaps.push_back(DirtyLeafStyleSnap{ln, *pcs, *pex});
            }
        }
    }

    std::vector<GravityCssStylesheet*> owned_style_sheets;
    std::vector<const GravityCssStylesheet*> ordered_sheets;
    std::vector<GravityNodeId> ordered_scopes;
    GravityCssResolveOptions copts{};
    bool svg_pixels_changed = false;
    if (!reuse_existing_styles || page->styles == nullptr) {
        const GravityStatus st = resolve_page_styles_only(
            page, owned_style_sheets, ordered_sheets, ordered_scopes, copts, nullptr);
        if (st != GRAVITY_OK) {
            for (GravityCssStylesheet* sh : owned_style_sheets) {
                gravity_css_stylesheet_destroy(sh);
            }
            gravity_layout_destroy(prev_layout);
            return st;
        }
        if (can_check_leaf_noop && page->styles == pre_styles_ptr &&
            owned_style_sheets.empty() &&
            page->loaded_fonts.size() == pre_font_count &&
            page->external_sheets.size() == pre_ext_sheet_count &&
            !page->layout_needs_paint &&
            (!with_paint || page->display_list != nullptr)) {
            bool all_same = true;
            for (const DirtyLeafStyleSnap& sn : pre_leaf_snaps) {
                const GravityComputedStyle* ncs = gravity_css_style_for_node(page->styles, sn.node);
                const GravityComputedStyleExt* nex = gravity_css_style_ext_for_node(page->styles, sn.node);
                if (ncs == nullptr || nex == nullptr ||
                    std::memcmp(ncs, &sn.style, sizeof(GravityComputedStyle)) != 0 ||
                    std::memcmp(nex, &sn.ext, sizeof(GravityComputedStyleExt)) != 0) {
                    all_same = false;
                    break;
                }
            }
            if (all_same) {
                page->layout = prev_layout;
                page->last_damage =
                    GravityDamageRegion{GravityRect{0.0F, 0.0F, 0.0F, 0.0F}, true, 0U};
                gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
                if (page->scripts != nullptr) {
                    gravity_script_notify_layout_observers(page->scripts);
                }
                return GRAVITY_OK;
            }
        }
        /* CSS Transitions 1 §3 / CSS Easing 1 §2.3.1: track transitions on SVG fill property. */
        if (page->styles != nullptr && page->document != nullptr) {
            const size_t n_nodes = gravity_document_node_count(page->document);
            auto parse_steps_fn = [](std::string_view raw, uint32_t& out_n, bool& out_jump_start) -> bool {
                const std::string low = svg_frag_lower(svg_frag_trim(raw));
                if (!low.starts_with("steps(") || low.back() != ')') return false;
                const std::string_view inner = std::string_view(low).substr(6U, low.size() - 7U);
                const size_t comma = inner.find(',');
                const std::string_view n_sv = svg_frag_trim(comma == std::string_view::npos ? inner : inner.substr(0U, comma));
                constexpr int kDecimalRadix = 10;
                constexpr unsigned long kMaxStepsCount = 1024UL;
                const std::string n_buf(n_sv);
                char* ep = nullptr;
                const unsigned long nv = std::strtoul(n_buf.c_str(), &ep, kDecimalRadix);
                if (ep == nullptr || *ep != '\0' || nv == 0UL || nv > kMaxStepsCount) return false;
                out_n = static_cast<uint32_t>(nv);
                out_jump_start = false;
                if (comma != std::string_view::npos) {
                    const std::string_view pos_sv = svg_frag_trim(inner.substr(comma + 1U));
                    if (pos_sv == "start" || pos_sv == "jump-start" || pos_sv == "jump-both") {
                        out_jump_start = true;
                    }
                }
                return true;
            };
            auto prop_matches_fill = [](std::string_view prop_list) -> bool {
                const std::string low = svg_frag_lower(svg_frag_trim(prop_list));
                if (low.empty() || low == "all") return true;
                if (low == "none") return false;
                size_t cur = 0U;
                while (cur <= low.size()) {
                    const size_t cm = low.find(',', cur);
                    const std::string_view p = svg_frag_trim(
                        std::string_view(low).substr(cur, cm == std::string_view::npos ? (low.size() - cur) : (cm - cur)));
                    if (p == "fill" || p == "all") return true;
                    if (cm == std::string_view::npos) break;
                    cur = cm + 1U;
                }
                return false;
            };
            for (size_t id = 1U; id <= n_nodes; ++id) {
                const GravityNodeId nid = static_cast<GravityNodeId>(id);
                if (gravity_dom_node_kind(page->document, nid) != GRAVITY_NODE_ELEMENT) continue;
                const GravityComputedStyleExt* ex = gravity_css_style_ext_for_node(page->styles, nid);
                if (ex == nullptr || !ex->has_svg_fill) continue;
                if (page->has_svg_fill_snapshot) {
                    const auto pit = page->prev_svg_fills.find(nid);
                    if (pit != page->prev_svg_fills.end()) {
                        const GravityCssColor& prev_c = pit->second;
                        const GravityCssColor& cur_c = ex->svg_fill;
                        const bool changed = (prev_c.r != cur_c.r || prev_c.g != cur_c.g ||
                                              prev_c.b != cur_c.b || prev_c.a != cur_c.a);
                        if (changed && ex->has_transition_duration && ex->transition_duration_s > 0.0F &&
                            prop_matches_fill(ex->transition_property)) {
                            uint32_t sn = 0U;
                            bool js = false;
                            (void)parse_steps_fn(ex->transition_timing_fn, sn, js);
                            page->active_svg_fill_transitions[nid] = GravityPage::SvgFillTransition{
                                prev_c, cur_c, page->virtual_clock_ms, ex->transition_duration_s, sn, js};
                        }
                    }
                }
                page->prev_svg_fills[nid] = ex->svg_fill;
            }
            page->has_svg_fill_snapshot = true;
        }
        if (page->styles != nullptr && page->active_parsing_doc == nullptr &&
            page->config.font_loader_port.load_font != nullptr &&
            gravity_css_style_tree_font_face_count(page->styles) > 0U) {
            const auto prev_fm = page->loaded_font_metrics;
            fetch_and_load_page_fonts(page);
            bool fm_changed = (page->loaded_font_metrics.size() != prev_fm.size());
            if (!fm_changed) {
                for (size_t fi = 0U; fi < prev_fm.size(); ++fi) {
                    if (prev_fm[fi].family != page->loaded_font_metrics[fi].family ||
                        prev_fm[fi].ch_ratio != page->loaded_font_metrics[fi].ch_ratio ||
                        prev_fm[fi].lh_ratio != page->loaded_font_metrics[fi].lh_ratio) {
                        fm_changed = true;
                        break;
                    }
                }
            }
            if (fm_changed) {
                for (GravityCssStylesheet* sh : owned_style_sheets) {
                    gravity_css_stylesheet_destroy(sh);
                }
                owned_style_sheets.clear();
                ordered_sheets.clear();
                ordered_scopes.clear();
                const GravityStatus st2 = resolve_page_styles_only(
                    page, owned_style_sheets, ordered_sheets, ordered_scopes, copts);
                if (st2 != GRAVITY_OK) {
                    for (GravityCssStylesheet* sh : owned_style_sheets) {
                        gravity_css_stylesheet_destroy(sh);
                    }
                    gravity_layout_destroy(prev_layout);
                    return st2;
                }
            }
        }
    }
    GravityStatus st = GRAVITY_OK;

    if (page->config.image_port.decode_image != nullptr && page->styles != nullptr) {
        struct StyledImgTarget {
            GravityNodeId nid;
            uint8_t role;
            std::string url;
        };
        std::vector<StyledImgTarget> styled_targets;
        auto push_styled_target = [&](GravityNodeId nid, uint8_t role, const char* u) {
            if (u == nullptr || u[0] == '\0') return;
            styled_targets.push_back(StyledImgTarget{nid, role, std::string(u)});
        };
        std::vector<std::pair<GravityNodeId, bool>> img_scan_stk;
        const GravityNodeId root_id = gravity_document_root(doc);
        if (root_id != GRAVITY_NODE_INVALID) img_scan_stk.emplace_back(root_id, false);
        while (!img_scan_stk.empty()) {
            const auto [nid, anc_hidden] = img_scan_stk.back();
            img_scan_stk.pop_back();
            bool cur_hidden = anc_hidden;
            if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
                if (!cur_hidden && page->styles != nullptr) {
                    const GravityComputedStyle* nst = gravity_css_style_for_node(page->styles, nid);
                    if (nst != nullptr && nst->display == GRAVITY_DISPLAY_NONE) {
                        cur_hidden = true;
                    }
                }
                if (!cur_hidden) {
                if (gravity_dom_node_local_name(doc, nid) == GRAVITY_ATOM_IMG) {
                    GravityStrSpan src_sp{};
                    if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_SRC,
                                                     &src_sp) &&
                        src_sp.data != nullptr && src_sp.length > 0U) {
                        const std::string_view src_sv(src_sp.data, src_sp.length);
                        const bool is_data_or_svg =
                            src_sv.starts_with("data:") ||
                            src_sv.find(".svg") != std::string_view::npos ||
                            src_sv.find(".SVG") != std::string_view::npos;
                        if (is_data_or_svg) {
                            push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT),
                                               std::string(src_sv).c_str());
                        } else {
                            /* Dynamic or Shadow DOM <img> (including extensionless endpoints such as /pimg/...):
                               fast-check existing binding before URL resolution to keep JS reflows O(1). */
                            bool bound = false;
                            for (const auto& ex : page->decoded_images) {
                                if (ex.dom_node == nid &&
                                    ex.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT) &&
                                    ex.url_override == src_sv) {
                                    bound = true;
                                    break;
                                }
                            }
                            if (!bound) {
                                std::string resolved_str(src_sv);
                                if (page->url != nullptr) {
                                    GravityUrl* ru = nullptr;
                                    if (gravity_url_parse(src_sv.data(), src_sv.size(), page->url,
                                                          page->allocator, &ru) == GRAVITY_OK &&
                                        ru != nullptr) {
                                        const GravityStrSpan hsp = gravity_url_href(ru);
                                        if (hsp.data != nullptr && hsp.length > 0U) {
                                            resolved_str.assign(hsp.data, hsp.length);
                                        }
                                        gravity_url_destroy(ru);
                                    }
                                }
                                if (const auto cit = page->subresource_cache.find(resolved_str);
                                    cit != page->subresource_cache.end() && !cit->second.ok) {
                                    bound = true;
                                }
                                for (const auto& ex : page->decoded_images) {
                                    if (bound) break;
                                    if (ex.dom_node == nid &&
                                        ex.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT) &&
                                        ex.url_override == resolved_str) {
                                        bound = true;
                                        break;
                                    }
                                }
                                if (!bound) {
                                    push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT),
                                                       resolved_str.c_str());
                                }
                            }
                        }
                    }
                } else {
                    const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, nid);
                    if (gravity_str_eq_ascii_ci(tag_sp, {"video", 5U})) {
                        const GravityAtom poster_a =
                            gravity_atom_lookup(gravity_document_atoms_const(doc), "poster", 6U);
                        GravityStrSpan psp{};
                        if (poster_a != GRAVITY_ATOM_INVALID &&
                            gravity_dom_element_get_attr(doc, nid, poster_a, &psp) &&
                            psp.data != nullptr && psp.length > 0U) {
                            push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT),
                                               std::string(psp.data, psp.length).c_str());
                        }
                    }
                }
                const GravityComputedStyleExt* cext =
                    gravity_css_style_ext_for_node(page->styles, nid);
                if (cext != nullptr) {
                    push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT),
                                       cext->content_url);
                    if (with_paint) {
                        push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BACKGROUND),
                                           cext->background_image_url);
                        push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_MASK),
                                           cext->mask_image_url);
                    }
                }
                push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE),
                                   gravity_css_before_content_url_for_node(page->styles, nid));
                push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER),
                                   gravity_css_after_content_url_for_node(page->styles, nid));
                if (with_paint) {
                    if (const GravityComputedStyleExt* bext =
                            gravity_css_before_style_ext_for_node(page->styles, nid)) {
                        push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE_BACKGROUND),
                                           bext->background_image_url);
                        push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE_MASK),
                                           bext->mask_image_url);
                    }
                    if (const GravityComputedStyleExt* aext =
                            gravity_css_after_style_ext_for_node(page->styles, nid)) {
                        push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER_BACKGROUND),
                                           aext->background_image_url);
                        push_styled_target(nid, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER_MASK),
                                           aext->mask_image_url);
                    }
                }
                } /* if (!cur_hidden) */
            }
            if (cur_hidden) continue;
            const GravityNodeId sr = gravity_dom_shadow_root(doc, nid);
            if (sr != GRAVITY_NODE_INVALID) {
                img_scan_stk.emplace_back(sr, false);
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                img_scan_stk.emplace_back(ch, false);
            }
        }
        if (page->config.transport.execute != nullptr && !styled_targets.empty()) {
            std::vector<PrefetchJob> jobs;
            jobs.reserve(styled_targets.size());
            for (const auto& tgt : styled_targets) {
                if (tgt.url.starts_with("data:")) continue;
                GravityUrl* resolved = nullptr;
                if (gravity_url_parse(tgt.url.data(), tgt.url.size(), page->url, page->allocator,
                                      &resolved) != GRAVITY_OK) {
                    continue;
                }
                const bool allowed =
                    (page->csp == nullptr ||
                     gravity_csp_allows_url(page->csp, GRAVITY_CSP_IMG_SRC, resolved));
                if (allowed) {
                    const GravityStrSpan href = gravity_url_href(resolved);
                    if (href.data != nullptr && href.length > 0U) {
                        jobs.push_back(PrefetchJob{
                            std::string(href.data, href.length),
                            GRAVITY_FETCH_MODE_NO_CORS,
                            GRAVITY_CREDENTIALS_SAME_ORIGIN,
                            true});
                    }
                }
                gravity_url_destroy(resolved);
            }
            prefetch_subresources_parallel(page, jobs);
        }
        auto fetch_styled_or_img_bytes = [&](const std::string& raw_url,
                                             std::vector<uint8_t>& out_enc) -> bool {
            if (try_extract_data_uri(raw_url, out_enc)) return !out_enc.empty();
            if (page->config.transport.execute == nullptr) return false;
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(raw_url.data(), raw_url.size(), page->url, page->allocator,
                                  &resolved) != GRAVITY_OK) {
                return false;
            }
            const bool allowed =
                (page->csp == nullptr ||
                 gravity_csp_allows_url(page->csp, GRAVITY_CSP_IMG_SRC, resolved));
            bool ok = false;
            if (allowed) {
                const GravityStrSpan href = gravity_url_href(resolved);
                const std::string key(href.data != nullptr ? href.data : "", href.length);
                const auto cit = page->subresource_cache.find(key);
                if (cit != page->subresource_cache.end() && cit->second.ok &&
                    !cit->second.bytes.empty()) {
                    out_enc = cit->second.bytes;
                    ok = true;
                }
            }
            gravity_url_destroy(resolved);
            return ok;
        };
        bool need_doc_css_for_params = with_paint;
        if (!need_doc_css_for_params) {
            for (const auto& tgt : styled_targets) {
                if (tgt.url.find('?') != std::string::npos ||
                    tgt.url.find(".svg") != std::string::npos ||
                    tgt.url.find(".SVG") != std::string::npos ||
                    tgt.url.starts_with("data:image/svg")) {
                    need_doc_css_for_params = true;
                    break;
                }
            }
        }
        const std::string doc_css_for_params =
            need_doc_css_for_params ? collect_doc_style_text(doc) : std::string{};
        const bool doc_has_lp_tokens =
            !doc_css_for_params.empty() &&
            (doc_css_for_params.find("link-parameters") != std::string::npos ||
             doc_css_for_params.find("param(") != std::string::npos);
        constexpr size_t kImgBindMapPad = 8U;
        constexpr unsigned int kImgBindRoleShiftBits = 8U;
        std::unordered_map<uint64_t, size_t> bound_img_map;
        bound_img_map.reserve(page->decoded_images.size() + kImgBindMapPad);
        auto img_bind_key = [](GravityNodeId nid, uint8_t role) noexcept -> uint64_t {
            return (static_cast<uint64_t>(nid) << kImgBindRoleShiftBits) | static_cast<uint64_t>(role);
        };
        for (size_t di = 0U; di < page->decoded_images.size(); ++di) {
            bound_img_map[img_bind_key(page->decoded_images[di].dom_node,
                                       page->decoded_images[di].pseudo_kind)] = di;
        }
        std::vector<std::pair<std::string, std::string>> lparams;
        for (const auto& tgt : styled_targets) {
            lparams.clear();
            if (doc_has_lp_tokens || tgt.url.find(":~:param(") != std::string::npos ||
                gravity_dom_element_has_attr(doc, tgt.nid, GRAVITY_ATOM_ATTR_STYLE)) {
                resolve_element_link_params(doc, page->styles, tgt.nid, doc_css_for_params, tgt.url,
                                            lparams);
            }
            std::string cache_key = tgt.url;
            float img_box_w = 0.0F, img_box_h = 0.0F;
            if (tgt.role == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT) &&
                gravity_dom_node_local_name(doc, tgt.nid) == GRAVITY_ATOM_IMG) {
                const GravityComputedStyle* icst_k = gravity_css_style_for_node(page->styles, tgt.nid);
                if (icst_k != nullptr && icst_k->width.unit == GRAVITY_LEN_PX && icst_k->width.value > 0.0F) {
                    img_box_w = icst_k->width.value;
                }
                if (icst_k != nullptr && icst_k->height.unit == GRAVITY_LEN_PX && icst_k->height.value > 0.0F) {
                    img_box_h = icst_k->height.value;
                }
                if (img_box_w > 0.0F && img_box_h > 0.0F) {
                    char szbuf[48]{};
                    std::snprintf(szbuf, sizeof(szbuf), "\x1e%gx%g", img_box_w, img_box_h);
                    cache_key.append(szbuf);
                }
            }
            if (!lparams.empty()) {
                cache_key.push_back('\x1f');
                for (const auto& [pk, pv] : lparams) {
                    cache_key.append(pk).append("=").append(pv).append(";");
                }
            }
            const uint64_t bkey = img_bind_key(tgt.nid, tgt.role);
            const auto dec_it = page->decoded_image_url_cache.find(cache_key);
            if (dec_it != page->decoded_image_url_cache.end() &&
                dec_it->second.width > 0U && dec_it->second.height > 0U &&
                !dec_it->second.rgba.empty()) {
                if (const auto bit = bound_img_map.find(bkey);
                    bit != bound_img_map.end() &&
                    bit->second < page->decoded_images.size() &&
                    page->decoded_images[bit->second].url_override == cache_key) {
                    continue;
                }
                PageDecodedImage pdi;
                pdi.dom_node = tgt.nid;
                pdi.pseudo_kind = tgt.role;
                pdi.url_override = cache_key;
                pdi.width = dec_it->second.width;
                pdi.height = dec_it->second.height;
                pdi.rgba = dec_it->second.rgba;
                if (const auto bit = bound_img_map.find(bkey);
                    bit != bound_img_map.end() && bit->second < page->decoded_images.size()) {
                    page->decoded_images[bit->second] = std::move(pdi);
                } else {
                    bound_img_map[bkey] = page->decoded_images.size();
                    page->decoded_images.push_back(std::move(pdi));
                }
                continue;
            }
            std::vector<uint8_t> enc;
            if (!fetch_styled_or_img_bytes(tgt.url, enc) || enc.empty()) continue;
            /* SVG 2 §3.6: <img>/<object> SVGs containing <foreignObject> are rendered via sub-page
               in fetch_and_decode_page_images; do not overwrite them with raw SVG-only rasterization. */
            if (tgt.role == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)) {
                const GravityStrSpan tnm = gravity_dom_node_tag_name(doc, tgt.nid);
                const bool is_img_el =
                    (tnm.data != nullptr && tnm.length == 3U && gravity_str_eq_ascii_ci(tnm, {"img", 3U}));
                const bool is_obj_el =
                    (tnm.data != nullptr && tnm.length == 6U && gravity_str_eq_ascii_ci(tnm, {"object", 6U}));
                if (is_img_el || is_obj_el) {
                    const std::string_view esv(reinterpret_cast<const char*>(enc.data()), enc.size());
                    const bool has_fo = (esv.find("<foreignObject") != std::string_view::npos ||
                                         esv.find("<foreignobject") != std::string_view::npos);
                    const bool is_obj_styled_svg =
                        is_obj_el &&
                        (esv.find("<svg") != std::string_view::npos ||
                         esv.find("<SVG") != std::string_view::npos) &&
                        (esv.find("<style") != std::string_view::npos ||
                         esv.find("<STYLE") != std::string_view::npos);
                    if (has_fo || is_obj_styled_svg) {
                        continue;
                    }
                }
            }
            const bool frag_applied = apply_svg_fragment_to_bytes(enc, tgt.url);
            if (frag_applied && tgt.url.find("svgView(") != std::string::npos &&
                tgt.role == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT) &&
                gravity_dom_node_local_name(doc, tgt.nid) == GRAVITY_ATOM_IMG &&
                enc.size() >= 4U) {
                float iw_attr = 0.0F, ih_attr = 0.0F;
                const size_t ic_na = gravity_dom_element_attr_count(doc, tgt.nid);
                for (size_t ai = 0U; ai < ic_na; ++ai) {
                    GravityAttrView av{};
                    if (!gravity_dom_element_attr_at(doc, tgt.nid, ai, &av) ||
                        av.name_str.data == nullptr || av.value.data == nullptr || av.value.length == 0U) continue;
                    const std::string_view vs(av.value.data, av.value.length);
                    if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) svg_frag_parse_strict_num(vs, iw_attr);
                    else if (gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) svg_frag_parse_strict_num(vs, ih_attr);
                }
                if (iw_attr > 0.0F && ih_attr > 0.0F) {
                    std::string sxml(reinterpret_cast<const char*>(enc.data()), enc.size());
                    const size_t sp = sxml.find("<svg");
                    const size_t sg = (sp != std::string::npos) ? sxml.find('>', sp) : std::string::npos;
                    if (sp != std::string::npos && sg != std::string::npos) {
                        std::string ot = sxml.substr(sp, sg - sp + 1U);
                        char wb[48]{}, hb[48]{};
                        std::snprintf(wb, sizeof(wb), "%g", iw_attr);
                        std::snprintf(hb, sizeof(hb), "%g", ih_attr);
                        ot = svg_frag_set_or_replace_attr(std::move(ot), "width", wb);
                        ot = svg_frag_set_or_replace_attr(std::move(ot), "height", hb);
                        sxml.replace(sp, sg - sp + 1U, ot);
                        enc.assign(sxml.begin(), sxml.end());
                    }
                }
            }
            if (tgt.role == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT) &&
                gravity_dom_node_local_name(doc, tgt.nid) == GRAVITY_ATOM_IMG &&
                enc.size() >= 4U) {
                /* SVG 2 / Issue #249: synthesize per-axis viewBox when <img> SVG lacks viewBox and uses %/missing dimension. */
                const GravityComputedStyle* icst = gravity_css_style_for_node(page->styles, tgt.nid);
                float iw_box = (icst != nullptr && icst->width.unit == GRAVITY_LEN_PX && icst->width.value > 0.0F)
                                   ? icst->width.value : 0.0F;
                float ih_box = (icst != nullptr && icst->height.unit == GRAVITY_LEN_PX && icst->height.value > 0.0F)
                                   ? icst->height.value : 0.0F;
                if (iw_box <= 0.0F || ih_box <= 0.0F) {
                    const size_t ic_na = gravity_dom_element_attr_count(doc, tgt.nid);
                    for (size_t ai = 0U; ai < ic_na; ++ai) {
                        GravityAttrView av{};
                        if (!gravity_dom_element_attr_at(doc, tgt.nid, ai, &av) ||
                            av.name_str.data == nullptr || av.value.data == nullptr || av.value.length == 0U) continue;
                        const std::string_view vs(av.value.data, av.value.length);
                        if (iw_box <= 0.0F && gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) {
                            svg_frag_parse_strict_num(vs, iw_box);
                        } else if (ih_box <= 0.0F && gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) {
                            svg_frag_parse_strict_num(vs, ih_box);
                        }
                    }
                }
                if (iw_box > 0.0F && ih_box > 0.0F) {
                    std::string sxml(reinterpret_cast<const char*>(enc.data()), enc.size());
                    const size_t sp = sxml.find("<svg");
                    const size_t sg = (sp != std::string::npos) ? sxml.find('>', sp) : std::string::npos;
                    if (sp != std::string::npos && sg != std::string::npos) {
                        std::string ot = sxml.substr(sp, sg - sp + 1U);
                        if (svg_frag_get_attr(ot, "viewbox").empty()) {
                            const std::string sw = svg_frag_get_attr(ot, "width");
                            const std::string sh = svg_frag_get_attr(ot, "height");
                            auto parse_axis = [](std::string_view raw, float box_sz, bool& out_is_synth, float& out_v) -> bool {
                                const std::string_view t = svg_frag_trim(raw);
                                if (t.empty()) { out_is_synth = true; out_v = box_sz; return true; }
                                if (t.back() == '%') {
                                    float pv = 0.0F;
                                    if (!svg_frag_parse_strict_num(t.substr(0U, t.size() - 1U), pv)) return false;
                                    if (pv < 0.0F) {
                                        /* SVG 2: negative width/height is invalid and falls back to auto (100%). */
                                        out_is_synth = true;
                                        out_v = box_sz;
                                        return true;
                                    }
                                    if (pv == 0.0F) return false;
                                    out_is_synth = true;
                                    out_v = box_sz * (pv * 0.01F);
                                    return true;
                                }
                                float lv = 0.0F;
                                if (!svg_frag_parse_strict_num(t, lv)) return false;
                                if (lv < 0.0F) {
                                    /* SVG 2: negative width/height is invalid and falls back to auto (100%). */
                                    out_is_synth = true;
                                    out_v = box_sz;
                                    return true;
                                }
                                if (lv == 0.0F) return false;
                                out_is_synth = false;
                                out_v = lv;
                                return true;
                            };
                            bool synth_w = false, synth_h = false;
                            float vw = 0.0F, vh = 0.0F;
                            const bool ok_w = parse_axis(sw, iw_box, synth_w, vw);
                            const bool ok_h = parse_axis(sh, ih_box, synth_h, vh);
                            if (ok_w && ok_h && (synth_w || synth_h)) {
                                char vbuf[128]{}, wb[48]{}, hb[48]{};
                                std::snprintf(vbuf, sizeof(vbuf), "0 0 %g %g", vw, vh);
                                std::snprintf(wb, sizeof(wb), "%g", iw_box);
                                std::snprintf(hb, sizeof(hb), "%g", ih_box);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "viewBox", vbuf);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "preserveAspectRatio", "none");
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "width", wb);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "height", hb);
                                sxml.replace(sp, sg - sp + 1U, ot);
                                enc.assign(sxml.begin(), sxml.end());
                            } else if (ok_w && ok_h && vw > 0.0F && vh > 0.0F &&
                                       (std::fabs(iw_box - vw) > 1e-3F || std::fabs(ih_box - vh) > 1e-3F) &&
                                       sxml.find("non-scaling-stroke") == std::string::npos) {
                                /* Explicit SVG width/height stretched into a differently-sized <img> box:
                                   rasterize vectorially with explicit viewBox matching its natural size to avoid bitmap blur. */
                                char vbuf[128]{}, wb[48]{}, hb[48]{};
                                std::snprintf(vbuf, sizeof(vbuf), "0 0 %g %g", vw, vh);
                                std::snprintf(wb, sizeof(wb), "%g", iw_box);
                                std::snprintf(hb, sizeof(hb), "%g", ih_box);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "viewBox", vbuf);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "preserveAspectRatio", "none");
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "width", wb);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "height", hb);
                                sxml.replace(sp, sg - sp + 1U, ot);
                                enc.assign(sxml.begin(), sxml.end());
                            } else if (!ok_w || !ok_h) {
                                /* SVG 2 / viewBox synthesis: zero or negative SVG dimension disables viewBox synthesis;
                                   render at <img> CSS viewport with 1:1 user units. */
                                char wb[48]{}, hb[48]{};
                                std::snprintf(wb, sizeof(wb), "%g", iw_box);
                                std::snprintf(hb, sizeof(hb), "%g", ih_box);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "width", wb);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "height", hb);
                                sxml.replace(sp, sg - sp + 1U, ot);
                                enc.assign(sxml.begin(), sxml.end());
                            }
                        } else if (sxml.find("non-scaling-stroke") == std::string::npos) {
                            /* SVG 2 §7.8 / CSS Images 3: for viewBox-only SVGs, or integer-sized <img> boxes
                               whose aspect ratio differs from the SVG's viewBox (avoiding integer-rounding
                               distortion on fractional-pixel sprite sheets), size the SVG viewport to
                               iw_box x ih_box so preserveAspectRatio (xMidYMid meet) centers it vectorially. */
                            const bool no_wh =
                                svg_frag_get_attr(ot, "width").empty() &&
                                svg_frag_get_attr(ot, "height").empty();
                            constexpr float kFracBoxEps = 1e-3F;
                            const bool int_box =
                                std::fabs(iw_box - std::round(iw_box)) <= kFracBoxEps &&
                                std::fabs(ih_box - std::round(ih_box)) <= kFracBoxEps;
                            if (no_wh || int_box) {
                                constexpr size_t kSvgDimFmtBufCap = 48U;
                                char wb[kSvgDimFmtBufCap]{}, hb[kSvgDimFmtBufCap]{};
                                std::snprintf(wb, sizeof(wb), "%g", iw_box);
                                std::snprintf(hb, sizeof(hb), "%g", ih_box);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "width", wb);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "height", hb);
                                sxml.replace(sp, sg - sp + 1U, ot);
                                enc.assign(sxml.begin(), sxml.end());
                            }
                        }
                    }
                }
            }
            apply_svg_env_params_to_bytes(enc, lparams);
            {
                size_t ext_cnt = 0U;
                std::vector<std::string> seen_urls;
                inline_external_svg_refs(page, tgt.url, enc, 0U, ext_cnt, seen_urls);
            }
            uint32_t iw = 0U, ih = 0U;
            uint8_t* rgba = nullptr;
            size_t rgba_len = 0U;
            if (page->config.image_port.decode_image(
                    enc.data(), enc.size(), &iw, &ih, &rgba, &rgba_len,
                    page->config.image_port.user_ctx) == GRAVITY_OK &&
                rgba != nullptr && iw > 0U && ih > 0U &&
                rgba_len >= static_cast<size_t>(iw) * ih * kRgbaStride) {
                const size_t px_bytes = static_cast<size_t>(iw) * ih * kRgbaStride;
                PageDecodedImage pdi;
                pdi.dom_node = tgt.nid;
                pdi.pseudo_kind = tgt.role;
                pdi.url_override = cache_key;
                pdi.width = iw;
                pdi.height = ih;
                /* Preserve intrinsic dimensions & SVG viewBox source bytes only when updating the same URL. */
                for (const auto& ex : page->decoded_images) {
                    if (ex.dom_node == tgt.nid && ex.pseudo_kind == tgt.role &&
                        ex.url_override == cache_key) {
                        pdi.intrinsic_width = (ex.intrinsic_width > 0U) ? ex.intrinsic_width : ex.width;
                        pdi.intrinsic_height = (ex.intrinsic_height > 0U) ? ex.intrinsic_height : ex.height;
                        pdi.is_svg_img_viewbox = ex.is_svg_img_viewbox;
                        pdi.svg_source_bytes = ex.svg_source_bytes;
                        break;
                    }
                }
                pdi.rgba.assign(rgba, rgba + px_bytes);
                if (page->decoded_image_url_cache.size() < kMaxSubresourceCacheEntries &&
                    page->subresource_cache_bytes + px_bytes <= kMaxSubresourceCacheBytes) {
                    page->subresource_cache_bytes += px_bytes;
                    page->decoded_image_url_cache.emplace(
                        cache_key, PageDecodedImageUrlEntry{
                            iw, ih, pdi.rgba, pdi.is_svg_img_viewbox, pdi.svg_source_bytes});
                }
                if (const auto bit = bound_img_map.find(bkey);
                    bit != bound_img_map.end() && bit->second < page->decoded_images.size()) {
                    page->decoded_images[bit->second] = std::move(pdi);
                } else {
                    bound_img_map[bkey] = page->decoded_images.size();
                    page->decoded_images.push_back(std::move(pdi));
                }
            }
            if (rgba != nullptr && page->config.image_port.free_image != nullptr) {
                page->config.image_port.free_image(rgba, rgba_len, page->config.image_port.user_ctx);
            }
        }
        std::vector<PageDecodedImage> extra_ov_images;
        if (with_paint) {
        for (auto& pdi : page->decoded_images) {
            if (pdi.pseudo_kind != static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)) continue;
            if (gravity_dom_node_local_name(doc, pdi.dom_node) != GRAVITY_ATOM_SVG) continue;
            std::vector<uint8_t> encoded;
            if (!serialize_svg_element_xml(doc, page->styles, pdi.dom_node, encoded, doc_css_for_params, page, 0U) ||
                encoded.empty()) {
                continue;
            }
            {
                size_t ext_cnt = 0U;
                std::vector<std::string> seen_urls;
                inline_external_svg_refs(page, {}, encoded, 0U, ext_cnt, seen_urls);
            }
            const uint64_t svg_xml_hash =
                fnv1a_mix_bytes(kPageFnvOffset, reinterpret_cast<const char*>(encoded.data()),
                                encoded.size());
            if (pdi.last_svg_xml_hash == svg_xml_hash && pdi.width > 0U && pdi.height > 0U &&
                !pdi.rgba.empty()) {
                continue;
            }
            uint32_t iw = 0U, ih = 0U;
            uint8_t* rgba = nullptr;
            size_t rgba_len = 0U;
            if (page->config.image_port.decode_image(
                    encoded.data(), encoded.size(), &iw, &ih, &rgba, &rgba_len,
                    page->config.image_port.user_ctx) == GRAVITY_OK &&
                rgba != nullptr && iw > 0U && ih > 0U &&
                rgba_len >= static_cast<size_t>(iw) * ih * kRgbaStride) {
                const size_t px_bytes = static_cast<size_t>(iw) * ih * kRgbaStride;
                if (pdi.width != iw || pdi.height != ih || pdi.rgba.size() != px_bytes ||
                    std::memcmp(pdi.rgba.data(), rgba, px_bytes) != 0) {
                    svg_pixels_changed = true;
                }
                pdi.width = iw;
                pdi.height = ih;
                pdi.last_svg_xml_hash = svg_xml_hash;
                pdi.rgba.assign(rgba, rgba + px_bytes);
            }
            if (rgba != nullptr && page->config.image_port.free_image != nullptr) {
                page->config.image_port.free_image(rgba, rgba_len, page->config.image_port.user_ctx);
            }
            /* SVG 2 §3.6 / CSS Overflow 3: inline <svg overflow:visible> with <foreignObject> exceeding
               the SVG box paints unclipped into an auxiliary overflow image without changing layout size. */
            const GravityComputedStyle* sv_cs = gravity_css_style_for_node(page->styles, pdi.dom_node);
            if (sv_cs != nullptr &&
                sv_cs->overflow_x == GRAVITY_OVERFLOW_VISIBLE &&
                sv_cs->overflow_y == GRAVITY_OVERFLOW_VISIBLE) {
                float max_r = static_cast<float>(pdi.width);
                float max_b = static_cast<float>(pdi.height);
                bool has_fo_child = false;
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, pdi.dom_node);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    if (gravity_dom_node_kind(doc, ch) != GRAVITY_NODE_ELEMENT) continue;
                    const GravityStrSpan ct = gravity_dom_node_tag_name(doc, ch);
                    if (ct.data != nullptr && gravity_str_eq_ascii_ci(ct, {"foreignObject", 13U})) {
                        has_fo_child = true;
                        float fx = 0.0F, fy = 0.0F, fw = 0.0F, fh = 0.0F;
                        const size_t na = gravity_dom_element_attr_count(doc, ch);
                        for (size_t ai = 0U; ai < na; ++ai) {
                            GravityAttrView av{};
                            if (!gravity_dom_element_attr_at(doc, ch, ai, &av) ||
                                av.value.data == nullptr || av.value.length == 0U) continue;
                            const std::string vs(av.value.data, av.value.length);
                            char* ep = nullptr;
                            const float fv = std::strtof(vs.c_str(), &ep);
                            if (ep == vs.c_str() || !std::isfinite(fv)) continue;
                            if (gravity_str_eq_ascii_ci(av.name_str, {"x", 1U})) fx = fv;
                            else if (gravity_str_eq_ascii_ci(av.name_str, {"y", 1U})) fy = fv;
                            else if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) fw = fv;
                            else if (gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) fh = fv;
                        }
                        if (fw > 0.0F && fh > 0.0F) {
                            max_r = std::max(max_r, fx + fw);
                            max_b = std::max(max_b, fy + fh);
                        }
                    }
                }
                const uint32_t ov_w = std::clamp<uint32_t>(
                    static_cast<uint32_t>(std::ceil(max_r)), 1U, kMaxForeignObjectDim);
                const uint32_t ov_h = std::clamp<uint32_t>(
                    static_cast<uint32_t>(std::ceil(max_b)), 1U, kMaxForeignObjectDim);
                if (has_fo_child && (ov_w > pdi.width || ov_h > pdi.height)) {
                    std::string oxml(reinterpret_cast<const char*>(encoded.data()), encoded.size());
                    const size_t sp = oxml.find("<svg");
                    const size_t sg = (sp != std::string::npos) ? oxml.find('>', sp) : std::string::npos;
                    if (sp != std::string::npos && sg != std::string::npos) {
                        std::string ot = oxml.substr(sp, sg - sp + 1U);
                        char wb[32]{}, hb[32]{}, vbb[64]{};
                        std::snprintf(wb, sizeof(wb), "%u", ov_w);
                        std::snprintf(hb, sizeof(hb), "%u", ov_h);
                        std::snprintf(vbb, sizeof(vbb), "0 0 %u %u", ov_w, ov_h);
                        ot = svg_frag_set_or_replace_attr(std::move(ot), "width", wb);
                        ot = svg_frag_set_or_replace_attr(std::move(ot), "height", hb);
                        if (svg_frag_get_attr(ot, "viewbox").empty()) {
                            ot = svg_frag_set_or_replace_attr(std::move(ot), "viewBox", vbb);
                        }
                        oxml.replace(sp, sg - sp + 1U, ot);
                        std::vector<uint8_t> oenc(oxml.begin(), oxml.end());
                        uint32_t riw = 0U, rih = 0U;
                        uint8_t* rrgba = nullptr;
                        size_t rlen = 0U;
                        if (page->config.image_port.decode_image(
                                oenc.data(), oenc.size(), &riw, &rih, &rrgba, &rlen,
                                page->config.image_port.user_ctx) == GRAVITY_OK &&
                            rrgba != nullptr && riw > 0U && rih > 0U &&
                            rlen >= static_cast<size_t>(riw) * rih * kRgbaStride) {
                            PageDecodedImage ovpdi;
                            ovpdi.dom_node = pdi.dom_node;
                            ovpdi.pseudo_kind = static_cast<uint8_t>(GRAVITY_NODE_IMAGE_OVERFLOW_CONTENT);
                            ovpdi.width = riw;
                            ovpdi.height = rih;
                            ovpdi.rgba.assign(rrgba, rrgba + static_cast<size_t>(riw) * rih * kRgbaStride);
                            extra_ov_images.push_back(std::move(ovpdi));
                            svg_pixels_changed = true;
                        }
                        if (rrgba != nullptr && page->config.image_port.free_image != nullptr) {
                            page->config.image_port.free_image(rrgba, rlen, page->config.image_port.user_ctx);
                        }
                    }
                }
            }
            /* SVG 2 §8.5 / CSS Transforms 1: fold pure uniform positive-scale+translate minification
               on an unstyled outermost <svg viewBox> directly into viewBox so thin strokes stay vector-sharp. */
            static constexpr float kBakeEps = 1e-4F;
            static constexpr float kBakeTightEps = 1e-5F;
            static constexpr double kBakeBoundsEps = 1e-3;
            if (sv_cs != nullptr && sv_cs->transform.has_transform &&
                sv_cs->transform.a > 0.0F && sv_cs->transform.a < 1.0F - kBakeEps &&
                std::fabs(sv_cs->transform.a - sv_cs->transform.d) <= kBakeTightEps &&
                std::fabs(sv_cs->transform.b) <= kBakeTightEps &&
                std::fabs(sv_cs->transform.c) <= kBakeTightEps &&
                sv_cs->background_color.a == 0U &&
                sv_cs->border_width.top.value <= 0.0F && sv_cs->border_width.right.value <= 0.0F &&
                sv_cs->border_width.bottom.value <= 0.0F && sv_cs->border_width.left.value <= 0.0F &&
                sv_cs->padding.top.value <= 0.0F && sv_cs->padding.right.value <= 0.0F &&
                sv_cs->padding.bottom.value <= 0.0F && sv_cs->padding.left.value <= 0.0F &&
                sv_cs->opacity >= 1.0F - kBakeEps) {
                const GravityComputedStyleExt* sv_ex = gravity_css_style_ext_for_node(page->styles, pdi.dom_node);
                const bool safe_ex =
                    (sv_ex == nullptr) ||
                    (!sv_ex->transform_3d.has_3d && !sv_ex->transform_3d.has_pct_translate &&
                     sv_ex->background_image_url[0] == '\0' && sv_ex->mask_image_url[0] == '\0' &&
                     sv_ex->clip_path.kind == GRAVITY_CLIP_PATH_NONE &&
                     !sv_ex->has_filter_effect &&
                     sv_ex->outline_style == GRAVITY_BORDER_NONE &&
                     std::fabs(sv_ex->effective_zoom - 1.0F) <= kBakeEps);
                std::string bxml(reinterpret_cast<const char*>(encoded.data()), encoded.size());
                const bool safe_svg =
                    safe_ex &&
                    bxml.find("foreignObject") == std::string::npos &&
                    bxml.find("foreignobject") == std::string::npos &&
                    bxml.find("non-scaling-stroke") == std::string::npos &&
                    bxml.find("<image") == std::string::npos;
                if (safe_svg) {
                    const size_t sp = bxml.find("<svg");
                    const size_t sg = (sp != std::string::npos) ? bxml.find('>', sp) : std::string::npos;
                    if (sp != std::string::npos && sg != std::string::npos) {
                        std::string ot = bxml.substr(sp, sg - sp + 1U);
                        const std::string vb_s = svg_frag_get_attr(ot, "viewbox");
                        const std::string par_s = svg_frag_get_attr(ot, "preserveaspectratio");
                        const float W = static_cast<float>(pdi.width);
                        const float H = static_cast<float>(pdi.height);
                        float vb_vals[4]{0.0F, 0.0F, 0.0F, 0.0F};
                        size_t vb_cnt = 0U;
                        const char* vp = vb_s.c_str();
                        while (vb_cnt < 4U && *vp != '\0') {
                            while (*vp == ' ' || *vp == '\t' || *vp == '\n' || *vp == '\r' || *vp == ',') ++vp;
                            if (*vp == '\0') break;
                            char* vep = nullptr;
                            const float fv = std::strtof(vp, &vep);
                            if (vep == vp || !std::isfinite(fv)) break;
                            vb_vals[vb_cnt++] = fv;
                            vp = vep;
                        }
                        const float vx = vb_vals[0], vy = vb_vals[1], vw = vb_vals[2], vh = vb_vals[3];
                        if (vb_cnt == 4U && par_s.empty() && vw > 0.0F && vh > 0.0F && W > 0.0F && H > 0.0F) {
                            const double a = static_cast<double>(sv_cs->transform.a);
                            const double ox = (sv_ex != nullptr && sv_ex->has_transform_origin)
                                                  ? (static_cast<double>(sv_ex->transform_origin_x_px) +
                                                     static_cast<double>(W) * static_cast<double>(sv_ex->transform_origin_x_pct))
                                                  : static_cast<double>(W) * 0.5;
                            const double oy = (sv_ex != nullptr && sv_ex->has_transform_origin)
                                                  ? (static_cast<double>(sv_ex->transform_origin_y_px) +
                                                     static_cast<double>(H) * static_cast<double>(sv_ex->transform_origin_y_pct))
                                                  : static_cast<double>(H) * 0.5;
                            const double eff_tx = ox - a * ox + static_cast<double>(sv_cs->transform.tx);
                            const double eff_ty = oy - a * oy + static_cast<double>(sv_cs->transform.ty);
                            /* Verify mapped box [0..W]x[0..H] fits strictly inside the SVG viewport box. */
                            if (eff_tx >= -kBakeBoundsEps && eff_ty >= -kBakeBoundsEps &&
                                eff_tx + a * W <= static_cast<double>(W) + kBakeBoundsEps &&
                                eff_ty + a * H <= static_cast<double>(H) + kBakeBoundsEps) {
                                const double s = std::min(static_cast<double>(W) / vw, static_cast<double>(H) / vh);
                                const double ex = (static_cast<double>(W) - vw * s) * 0.5 - vx * s;
                                const double ey = (static_cast<double>(H) - vh * s) * 0.5 - vy * s;
                                const double s2 = a * s;
                                const double nvx = -(a * ex + eff_tx) / s2;
                                const double nvy = -(a * ey + eff_ty) / s2;
                                const double nvw = static_cast<double>(W) / s2;
                                const double nvh = static_cast<double>(H) / s2;
                                char vbb[128]{};
                                std::snprintf(vbb, sizeof(vbb), "%.9g %.9g %.9g %.9g", nvx, nvy, nvw, nvh);
                                ot = svg_frag_set_or_replace_attr(std::move(ot), "viewBox", vbb);
                                bxml.replace(sp, sg - sp + 1U, ot);
                                std::vector<uint8_t> benc(bxml.begin(), bxml.end());
                                uint32_t biw = 0U, bih = 0U;
                                uint8_t* brgba = nullptr;
                                size_t blen = 0U;
                                if (page->config.image_port.decode_image(
                                        benc.data(), benc.size(), &biw, &bih, &brgba, &blen,
                                        page->config.image_port.user_ctx) == GRAVITY_OK &&
                                    brgba != nullptr && biw > 0U && bih > 0U &&
                                    blen >= static_cast<size_t>(biw) * bih * kRgbaStride) {
                                    PageDecodedImage bpdi;
                                    bpdi.dom_node = pdi.dom_node;
                                    bpdi.pseudo_kind = static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT_BAKED_TRANSFORM);
                                    bpdi.width = biw;
                                    bpdi.height = bih;
                                    bpdi.rgba.assign(brgba, brgba + static_cast<size_t>(biw) * bih * kRgbaStride);
                                    extra_ov_images.push_back(std::move(bpdi));
                                    svg_pixels_changed = true;
                                }
                                if (brgba != nullptr && page->config.image_port.free_image != nullptr) {
                                    page->config.image_port.free_image(brgba, blen, page->config.image_port.user_ctx);
                                }
                            }
                        }
                    }
                }
            }
        }
        for (auto& ovp : extra_ov_images) {
            page->decoded_images.erase(
                std::remove_if(page->decoded_images.begin(), page->decoded_images.end(),
                               [&](const PageDecodedImage& ex) {
                                   return ex.dom_node == ovp.dom_node &&
                                          ex.pseudo_kind == ovp.pseudo_kind;
                               }),
                page->decoded_images.end());
            page->decoded_images.push_back(std::move(ovp));
        }
        /* SVG 2 §5.1: rasterize dynamically inserted, revealed (display:none -> visible), or promoted
           outermost <svg> elements. Re-scan whenever DOM mutates, styles recompute, or node count changes. */
        constexpr unsigned int kDynSvgNodeCountShiftBits = 32U;
        const uint64_t dyn_svg_epoch =
            (static_cast<uint64_t>(gravity_document_node_count(doc)) << kDynSvgNodeCountShiftBits) ^
            gravity_dom_style_epoch(doc);
        if (!reuse_existing_styles || dyn_svg_epoch != page->last_dyn_svg_scan_nodes) {
            page->last_dyn_svg_scan_nodes = static_cast<size_t>(dyn_svg_epoch);
            std::unordered_set<GravityNodeId> existing_svgs;
            for (const auto& pdi : page->decoded_images) {
                if (gravity_dom_node_local_name(doc, pdi.dom_node) == GRAVITY_ATOM_SVG) {
                    existing_svgs.insert(pdi.dom_node);
                }
            }
            const GravityNodeId r0 = gravity_document_root(doc);
            std::vector<GravityNodeId> svg_stk;
            if (r0 != GRAVITY_NODE_INVALID) svg_stk.push_back(r0);
            constexpr size_t kMaxDynamicSvgScan = 16384U;
            size_t scanned = 0U;
            while (!svg_stk.empty() && scanned < kMaxDynamicSvgScan) {
                const GravityNodeId n = svg_stk.back();
                svg_stk.pop_back();
                ++scanned;
                if (gravity_dom_node_kind(doc, n) == GRAVITY_NODE_ELEMENT) {
                    const GravityComputedStyle* scs =
                        (page->styles != nullptr) ? gravity_css_style_for_node(page->styles, n) : nullptr;
                    if (scs != nullptr && scs->display == GRAVITY_DISPLAY_NONE) {
                        continue;
                    }
                }
                if (gravity_dom_node_kind(doc, n) == GRAVITY_NODE_ELEMENT &&
                    gravity_dom_node_local_name(doc, n) == GRAVITY_ATOM_SVG) {
                    const GravityNodeId par = gravity_dom_node_parent(doc, n);
                    const bool is_outer =
                        (par == GRAVITY_NODE_INVALID ||
                         gravity_dom_node_namespace(doc, par) != GRAVITY_NS_SVG);
                    if (is_outer && existing_svgs.find(n) == existing_svgs.end()) {
                        std::vector<uint8_t> encoded;
                        if (serialize_svg_element_xml(doc, page->styles, n, encoded,
                                                      doc_css_for_params, page, 0U) &&
                            !encoded.empty()) {
                            size_t ext_cnt = 0U;
                            std::vector<std::string> seen_urls;
                            inline_external_svg_refs(page, {}, encoded, 0U, ext_cnt, seen_urls);
                            uint32_t iw = 0U, ih = 0U;
                            uint8_t* rgba = nullptr;
                            size_t rgba_len = 0U;
                            if (page->config.image_port.decode_image(
                                    encoded.data(), encoded.size(), &iw, &ih, &rgba, &rgba_len,
                                    page->config.image_port.user_ctx) == GRAVITY_OK &&
                                rgba != nullptr && iw > 0U && ih > 0U &&
                                rgba_len >= static_cast<size_t>(iw) * ih * kRgbaStride) {
                                const size_t px_bytes = static_cast<size_t>(iw) * ih * kRgbaStride;
                                PageDecodedImage pdi;
                                pdi.dom_node = n;
                                pdi.width = iw;
                                pdi.height = ih;
                                pdi.last_svg_xml_hash = fnv1a_mix_bytes(
                                    kPageFnvOffset, reinterpret_cast<const char*>(encoded.data()),
                                    encoded.size());
                                pdi.rgba.assign(rgba, rgba + px_bytes);
                                page->decoded_images.push_back(std::move(pdi));
                                existing_svgs.insert(n);
                                svg_pixels_changed = true;
                            }
                            if (rgba != nullptr && page->config.image_port.free_image != nullptr) {
                                page->config.image_port.free_image(rgba, rgba_len, page->config.image_port.user_ctx);
                            }
                        }
                    }
                    continue;
                }
                const GravityNodeId svg_sr = gravity_dom_shadow_root(doc, n);
                if (svg_sr != GRAVITY_NODE_INVALID) {
                    svg_stk.push_back(svg_sr);
                }
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, n);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    svg_stk.push_back(ch);
                }
            }
        }
        } /* if (with_paint) */
    }

    std::vector<GravityNodeIntrinsicSize> intr_sizes;
    std::vector<GravityNodeImageBinding> img_bindings;
    collect_page_image_bindings(page, &intr_sizes, &img_bindings);

    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = static_cast<float>(page->config.viewport_width);
    lopts.viewport_height_px = static_cast<float>(page->config.viewport_height);
    lopts.scroll_x_px = page->scroll_x_px;
    lopts.scroll_y_px = page->scroll_y_px;
    lopts.scroll_offsets = page->container_scrolls.empty() ? nullptr : page->container_scrolls.data();
    lopts.scroll_offset_count = page->container_scrolls.size();
    lopts.text_port = page->config.text_port;
    lopts.shaping_port = page->config.shaping_port;
    if (!page->loaded_fonts.empty()) {
        lopts.text_port = page_composite_text_port(page);
        lopts.shaping_port = page_composite_shaping_port(page);
    }
    if (!intr_sizes.empty()) {
        lopts.intrinsic_sizes = intr_sizes.data();
        lopts.intrinsic_size_count = intr_sizes.size();
    }
    float custom_sb_w = 0.0F;
    float custom_sb_h = 0.0F;
    if (gravity_css_style_tree_custom_scrollbar_size(page->styles, &custom_sb_w, &custom_sb_h)) {
        lopts.scrollbar_width_px = custom_sb_w;
        lopts.scrollbar_height_px = custom_sb_h;
    }

    const bool reuse_existing_layout =
        (with_paint && reuse_existing_styles && prev_layout != nullptr &&
         !page->style_needs_layout &&
         (gravity_dom_node_dirty_flags(doc, gravity_document_root(doc)) &
          (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) == 0U &&
         !svg_pixels_changed);
    if (reuse_existing_layout) {
        page->layout = prev_layout;
        prev_layout = nullptr;
        st = GRAVITY_OK;
    } else {
        st = gravity_layout_compute(doc, page->styles, &lopts, page->allocator, &page->layout);
    }
    if (!reuse_existing_layout && st == GRAVITY_OK &&
        gravity_css_has_container_queries(page->styles)) {
        std::vector<GravityCssContainerSizeEntry> cq_entries;
        const size_t n_boxes = gravity_layout_box_count(page->layout);
        for (size_t bi = 1U; bi <= n_boxes; ++bi) {
            GravityLayoutBoxView bv{};
            if (!gravity_layout_get_box(page->layout, static_cast<GravityBoxId>(bi), &bv) ||
                bv.dom_node == GRAVITY_NODE_INVALID) {
                continue;
            }
            const GravityComputedStyleExt* cext =
                gravity_css_style_ext_for_node(page->styles, bv.dom_node);
            if (cext != nullptr &&
                (cext->container_type == GRAVITY_CONTAINER_INLINE_SIZE ||
                 cext->container_type == GRAVITY_CONTAINER_SIZE)) {
                GravityCssContainerSizeEntry ce{};
                ce.container_node = bv.dom_node;
                ce.width_px = bv.content_box.width;
                ce.height_px = bv.content_box.height;
                ce.vertical_writing_mode = (cext->writing_mode != GRAVITY_WM_HORIZONTAL_TB);
                cq_entries.push_back(ce);
            }
        }
        if (!cq_entries.empty()) {
            GravityStyleTree* cq_styles = nullptr;
            const GravityCssStylesheet* const* sh_ptr =
                ordered_sheets.empty() ? nullptr : ordered_sheets.data();
            const GravityNodeId* sc_ptr = ordered_scopes.empty() ? nullptr : ordered_scopes.data();
            const size_t sh_cnt = ordered_sheets.size();
            const GravityStatus cq_st =
                (sc_ptr != nullptr)
                    ? gravity_css_resolve_styles_scoped(
                          doc, sh_ptr, sc_ptr, sh_cnt, &copts, cq_entries.data(),
                          cq_entries.size(), page->allocator, &cq_styles)
                    : gravity_css_resolve_styles_with_containers(
                          doc, sh_ptr, sh_cnt, &copts, cq_entries.data(),
                          cq_entries.size(), page->allocator, &cq_styles);
            if (cq_st == GRAVITY_OK && cq_styles != nullptr) {
                gravity_css_style_tree_destroy(page->styles);
                page->styles = cq_styles;
                gravity_layout_destroy(page->layout);
                page->layout = nullptr;
                st = gravity_layout_compute(
                    doc, page->styles, &lopts, page->allocator, &page->layout);
            }
        }
    }
    for (GravityCssStylesheet* sh : owned_style_sheets) {
        gravity_css_stylesheet_destroy(sh);
    }
    if (st != GRAVITY_OK) {
        gravity_layout_destroy(prev_layout);
        return st;
    }

    if (svg_pixels_changed) {
        ++page->image_content_epoch;
    }
    if (reuse_existing_layout) {
        if (svg_pixels_changed || page->last_damage.is_empty) {
            page->last_damage = GravityDamageRegion{
                GravityRect{0.0F, 0.0F, static_cast<float>(page->config.viewport_width),
                            static_cast<float>(page->config.viewport_height)},
                false, 1U};
        }
    } else {
        page->last_damage = gravity_paint_compute_damage(
            svg_pixels_changed ? nullptr : prev_layout, page->layout,
            page->config.viewport_width, page->config.viewport_height);
        gravity_layout_destroy(prev_layout);
    }
    page->style_needs_layout = false;

    auto rebuild_dl_only = [&]() -> GravityStatus {
        gravity_display_list_destroy(page->display_list);
        page->display_list = nullptr;
        std::vector<GravityNodeImageBinding> dl_imgs;
        collect_page_image_bindings(page, nullptr, &dl_imgs);
        return gravity_paint_build_display_list_chrome(
            page->layout, dl_imgs.empty() ? nullptr : dl_imgs.data(), dl_imgs.size(),
            page->config.enable_scrollbar_chrome, page->allocator, &page->display_list);
    };
    if (with_paint) {
        /* SVG 2 §7.8 & §8.2 / CSS Sizing 3 §5.1: re-rasterize viewBox SVG <img> and abspos viewBox-only
           <svg> directly at their resolved layout box so preserveAspectRatio (xMidYMid meet) and vector AA match. */
        bool rescaled_abspos_svg = false;
        if (page->layout != nullptr && page->styles != nullptr &&
            page->config.image_port.decode_image != nullptr) {
            const std::string doc_css_ap = collect_doc_style_text(doc);
            for (auto& pdi : page->decoded_images) {
                if (pdi.is_svg_img_viewbox && !pdi.svg_source_bytes.empty() &&
                    pdi.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)) {
                    const GravityBoxId bid = gravity_layout_box_for_node(page->layout, pdi.dom_node);
                    GravityLayoutBoxView bv{};
                    if (bid == GRAVITY_BOX_INVALID || !gravity_layout_get_box(page->layout, bid, &bv)) {
                        continue;
                    }
                    constexpr float kFracBoxEps = 1e-3F;
                    const bool is_frac_box =
                        std::fabs(bv.content_box.width - std::round(bv.content_box.width)) > kFracBoxEps ||
                        std::fabs(bv.content_box.height - std::round(bv.content_box.height)) > kFracBoxEps;
                    const uint32_t lw = static_cast<uint32_t>(std::lround(bv.content_box.width));
                    const uint32_t lh = static_cast<uint32_t>(std::lround(bv.content_box.height));
                    if (is_frac_box || lw == 0U || lh == 0U || (lw == pdi.width && lh == pdi.height) ||
                        lw > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                        lh > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM)) {
                        continue;
                    }
                    std::string sxml(
                        reinterpret_cast<const char*>(pdi.svg_source_bytes.data()),
                        pdi.svg_source_bytes.size());
                    /* SVG 2 §13.5.4: vector-effect="non-scaling-stroke" depends on the outer zoom/transform
                       scaling factor relative to the intrinsic SVG coordinate system; preserve original decode. */
                    if (sxml.find("non-scaling-stroke") != std::string::npos) {
                        continue;
                    }
                    size_t sp = std::string::npos;
                    for (size_t k = 0U; k + 4U <= sxml.size(); ++k) {
                        if (sxml[k] == '<' &&
                            (sxml[k + 1U] == 's' || sxml[k + 1U] == 'S') &&
                            (sxml[k + 2U] == 'v' || sxml[k + 2U] == 'V') &&
                            (sxml[k + 3U] == 'g' || sxml[k + 3U] == 'G') &&
                            (k + 4U == sxml.size() || sxml[k + 4U] == ' ' || sxml[k + 4U] == '\t' ||
                             sxml[k + 4U] == '\r' || sxml[k + 4U] == '\n' || sxml[k + 4U] == '>')) {
                            sp = k;
                            break;
                        }
                    }
                    const size_t sg = (sp != std::string::npos) ? sxml.find('>', sp) : std::string::npos;
                    if (sp == std::string::npos || sg == std::string::npos) continue;
                    std::string ot = sxml.substr(sp, sg - sp + 1U);
                    char wb[32]{}, hb[32]{};
                    std::snprintf(wb, sizeof(wb), "%u", lw);
                    std::snprintf(hb, sizeof(hb), "%u", lh);
                    ot = svg_frag_set_or_replace_attr(std::move(ot), "width", wb);
                    ot = svg_frag_set_or_replace_attr(std::move(ot), "height", hb);
                    sxml.replace(sp, sg - sp + 1U, ot);
                    uint32_t iw = 0U, ih = 0U;
                    uint8_t* rgba = nullptr;
                    size_t rgba_len = 0U;
                    if (page->config.image_port.decode_image(
                            reinterpret_cast<const uint8_t*>(sxml.data()), sxml.size(),
                            &iw, &ih, &rgba, &rgba_len, page->config.image_port.user_ctx) == GRAVITY_OK &&
                        rgba != nullptr && iw > 0U && ih > 0U &&
                        rgba_len >= static_cast<size_t>(iw) * ih * kRgbaStride) {
                        if (pdi.intrinsic_width == 0U) pdi.intrinsic_width = pdi.width;
                        if (pdi.intrinsic_height == 0U) pdi.intrinsic_height = pdi.height;
                        pdi.width = iw;
                        pdi.height = ih;
                        pdi.rgba.assign(rgba, rgba + static_cast<size_t>(iw) * ih * kRgbaStride);
                        rescaled_abspos_svg = true;
                    }
                    if (rgba != nullptr && page->config.image_port.free_image != nullptr) {
                        page->config.image_port.free_image(rgba, rgba_len, page->config.image_port.user_ctx);
                    }
                    continue;
                }
                /* WHATWG HTML §4.8.9: composite standard UA play-button badge on <video controls poster>. */
                if (pdi.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT) &&
                    !pdi.is_video_poster_composited && pdi.dom_node != GRAVITY_NODE_INVALID &&
                    gravity_dom_node_kind(doc, pdi.dom_node) == GRAVITY_NODE_ELEMENT &&
                    gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, pdi.dom_node), {"video", 5U})) {
                    const GravityAtom ctrl_atom =
                        gravity_atom_lookup(gravity_document_atoms_const(doc), "controls", 8U);
                    if (ctrl_atom != GRAVITY_ATOM_INVALID &&
                        gravity_dom_element_has_attr(doc, pdi.dom_node, ctrl_atom)) {
                        composite_video_poster_controls_overlay(pdi.rgba, pdi.width, pdi.height);
                        pdi.is_video_poster_composited = true;
                        rescaled_abspos_svg = true;
                    }
                }
                /* Track 1F: high-quality Lanczos-3 / Mitchell-Netravali layout-box resampling for scaled raster <img>. */
                if (!pdi.is_svg_img_viewbox &&
                    pdi.pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT) &&
                    page->config.image_resample_filter != GRAVITY_IMAGE_RESAMPLE_BILINEAR &&
                    pdi.dom_node != GRAVITY_NODE_INVALID &&
                    gravity_dom_node_local_name(doc, pdi.dom_node) == GRAVITY_ATOM_IMG &&
                    !pdi.rgba.empty()) {
                    const GravityBoxId bid = gravity_layout_box_for_node(page->layout, pdi.dom_node);
                    GravityLayoutBoxView bv{};
                    if (bid != GRAVITY_BOX_INVALID && gravity_layout_get_box(page->layout, bid, &bv)) {
                        const uint32_t lw = static_cast<uint32_t>(std::lround(bv.content_box.width));
                        const uint32_t lh = static_cast<uint32_t>(std::lround(bv.content_box.height));
                        if (lw > 0U && lh > 0U && (lw != pdi.width || lh != pdi.height) &&
                            lw <= static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) &&
                            lh <= static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) &&
                            static_cast<uint64_t>(lw) * lh <= kMaxResampledImagePixels) {
                            if (pdi.source_rgba.empty()) {
                                pdi.source_rgba = pdi.rgba;
                                pdi.source_width = pdi.width;
                                pdi.source_height = pdi.height;
                            }
                            if (pdi.intrinsic_width == 0U) pdi.intrinsic_width = pdi.source_width;
                            if (pdi.intrinsic_height == 0U) pdi.intrinsic_height = pdi.source_height;
                            std::vector<uint8_t> resampled;
                            if (resample_rgba_surface(
                                    pdi.source_rgba.data(), pdi.source_width, pdi.source_height,
                                    lw, lh, page->config.image_resample_filter, resampled)) {
                                pdi.width = lw;
                                pdi.height = lh;
                                pdi.rgba = std::move(resampled);
                                rescaled_abspos_svg = true;
                            }
                        }
                    }
                }
                if (gravity_dom_node_local_name(doc, pdi.dom_node) != GRAVITY_ATOM_SVG) continue;
                const GravityComputedStyle* cs = gravity_css_style_for_node(page->styles, pdi.dom_node);
                if (cs == nullptr ||
                    (cs->position != GRAVITY_POSITION_ABSOLUTE && cs->position != GRAVITY_POSITION_FIXED) ||
                    cs->width.unit != GRAVITY_LEN_AUTO || cs->height.unit != GRAVITY_LEN_AUTO) {
                    continue;
                }
                bool has_vb = false, has_wh_attr = false;
                const size_t na = gravity_dom_element_attr_count(doc, pdi.dom_node);
                for (size_t ai = 0U; ai < na; ++ai) {
                    GravityAttrView av{};
                    if (!gravity_dom_element_attr_at(doc, pdi.dom_node, ai, &av)) continue;
                    if (gravity_str_eq_ascii_ci(av.name_str, {"viewbox", 7U}) && av.value.length > 0U) has_vb = true;
                    if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U}) ||
                        gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) {
                        has_wh_attr = true;
                    }
                }
                if (!has_vb || has_wh_attr) continue;
                const GravityBoxId bid = gravity_layout_box_for_node(page->layout, pdi.dom_node);
                GravityLayoutBoxView bv{};
                if (bid == GRAVITY_BOX_INVALID || !gravity_layout_get_box(page->layout, bid, &bv)) continue;
                const uint32_t lw = static_cast<uint32_t>(std::lround(bv.content_box.width));
                const uint32_t lh = static_cast<uint32_t>(std::lround(bv.content_box.height));
                if (lw == 0U || lh == 0U || (lw == pdi.width && lh == pdi.height) ||
                    lw > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                    lh > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM)) {
                    continue;
                }
                std::vector<uint8_t> enc;
                if (!serialize_svg_element_xml(doc, page->styles, pdi.dom_node, enc, doc_css_ap, page, 0U) ||
                    enc.empty()) {
                    continue;
                }
                std::string xml(reinterpret_cast<const char*>(enc.data()), enc.size());
                const size_t gt = xml.find('>');
                if (gt == std::string::npos) continue;
                char whbuf[96]{};
                std::snprintf(whbuf, sizeof(whbuf), " width=\"%u\" height=\"%u\"", lw, lh);
                xml.insert((gt > 0U && xml[gt - 1U] == '/') ? (gt - 1U) : gt, whbuf);
                uint32_t iw = 0U, ih = 0U;
                uint8_t* rgba = nullptr;
                size_t rgba_len = 0U;
                if (page->config.image_port.decode_image(
                        reinterpret_cast<const uint8_t*>(xml.data()), xml.size(),
                        &iw, &ih, &rgba, &rgba_len, page->config.image_port.user_ctx) == GRAVITY_OK &&
                    rgba != nullptr && iw > 0U && ih > 0U &&
                    rgba_len >= static_cast<size_t>(iw) * ih * kRgbaStride) {
                    pdi.width = iw;
                    pdi.height = ih;
                    pdi.rgba.assign(rgba, rgba + static_cast<size_t>(iw) * ih * kRgbaStride);
                    rescaled_abspos_svg = true;
                }
                if (rgba != nullptr && page->config.image_port.free_image != nullptr) {
                    page->config.image_port.free_image(rgba, rgba_len, page->config.image_port.user_ctx);
                }
            }
        }
        if (rescaled_abspos_svg) {
            ++page->image_content_epoch;
        }
        const bool had_subframes = !page->subframes.empty();
        sync_and_render_subframes(page);
        if (!rescaled_abspos_svg && !had_subframes && page->subframes.empty()) {
            gravity_display_list_destroy(page->display_list);
            page->display_list = nullptr;
            st = gravity_paint_build_display_list_chrome(
                page->layout, img_bindings.empty() ? nullptr : img_bindings.data(), img_bindings.size(),
                page->config.enable_scrollbar_chrome, page->allocator, &page->display_list);
        } else {
            st = rebuild_dl_only();
        }
        page->layout_needs_paint = false;
    } else {
        page->layout_needs_paint = true;
    }
    if (st == GRAVITY_OK) {
        gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
        if (page->scripts != nullptr && !reuse_existing_layout) {
            gravity_script_notify_layout_observers(page->scripts);
        }
    }
    return st;
}

GravityStatus rebuild_style_and_layout(GravityPage* page) {
    return rebuild_style_and_layout_impl(page, true);
}

void fetch_linked_stylesheets(GravityPage* page, const std::vector<std::string>& initial_urls) {
    GravityCssResolveOptions mopts = gravity_css_default_resolve_options();
    mopts.viewport_width_px = static_cast<float>(page->config.viewport_width);
    mopts.viewport_height_px = static_cast<float>(page->config.viewport_height);
    mopts.root_font_px = page->config.root_font_px;
    mopts.prefers_dark_color_scheme = page->config.prefers_dark_color_scheme;

    struct SheetQueueItem {
        std::string raw_url;
        std::string base_url;
    };
    std::string page_base_url;
    if (page->url != nullptr) {
        const GravityStrSpan sp = gravity_url_href(page->url);
        if (sp.data != nullptr && sp.length > 0U) page_base_url.assign(sp.data, sp.length);
    }
    std::vector<SheetQueueItem> wave;
    wave.reserve(initial_urls.size());
    for (const std::string& u : initial_urls) {
        wave.push_back(SheetQueueItem{u, page_base_url});
    }
    /* Also scan inline <style> elements for matching @import URLs */
    if (page->document != nullptr) {
        std::vector<GravityNodeId> stk{gravity_document_root(page->document)};
        while (!stk.empty()) {
            const GravityNodeId nid = stk.back();
            stk.pop_back();
            if (nid == GRAVITY_NODE_INVALID) continue;
            if (gravity_dom_node_kind(page->document, nid) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_local_name(page->document, nid) == GRAVITY_ATOM_STYLE) {
                bool media_ok = true;
                const GravityAtomTable* atoms = gravity_document_atoms_const(page->document);
                const GravityAtom ma = gravity_atom_lookup(atoms, "media", 5U);
                GravityStrSpan msp{};
                if (ma != GRAVITY_ATOM_INVALID &&
                    gravity_dom_element_get_attr(page->document, nid, ma, &msp) &&
                    msp.data != nullptr && msp.length > 0U) {
                    media_ok = gravity_css_eval_media_query(msp.data, msp.length, &mopts);
                }
                std::string css_buf;
                for (GravityNodeId ch = gravity_dom_node_first_child(page->document, nid);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(page->document, ch)) {
                    if (gravity_dom_node_kind(page->document, ch) == GRAVITY_NODE_TEXT) {
                        const GravityStrSpan sp = gravity_dom_node_text(page->document, ch);
                        if (sp.data != nullptr && sp.length > 0U) css_buf.append(sp.data, sp.length);
                    }
                }
                if (media_ok && !css_buf.empty()) {
                    GravityCssStylesheet* tmp_sh = nullptr;
                    if (gravity_css_parse_stylesheet(css_buf.data(), css_buf.size(),
                                                     GRAVITY_CSS_ORIGIN_AUTHOR, page->allocator,
                                                     &tmp_sh) == GRAVITY_OK) {
                        const size_t n_imp = gravity_css_stylesheet_import_count(tmp_sh);
                        for (size_t ii = 0U; ii < n_imp; ++ii) {
                            if (!gravity_css_stylesheet_import_matches(tmp_sh, ii, &mopts)) continue;
                            const GravityStrSpan isp = gravity_css_stylesheet_import_at(tmp_sh, ii);
                            if (isp.data != nullptr && isp.length > 0U) {
                                wave.push_back(SheetQueueItem{
                                    std::string(isp.data, isp.length), page_base_url});
                            }
                        }
                        gravity_css_stylesheet_destroy(tmp_sh);
                    }
                }
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(page->document, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(page->document, ch)) {
                stk.push_back(ch);
            }
        }
    }
    std::vector<std::string> visited;
    while (!wave.empty() && page->external_sheets.size() < kMaxExternalStylesheets) {
        std::vector<SheetQueueItem> next_wave;
        struct ResolvedSheet {
            std::string raw_key;
            std::string href;
            bool is_data = false;
            std::vector<uint8_t> data_bytes;
        };
        std::vector<ResolvedSheet> batch;
        std::vector<PrefetchJob> jobs;
        for (const SheetQueueItem& item : wave) {
            if (batch.size() + page->external_sheets.size() >= kMaxExternalStylesheets) break;
            if (std::find(visited.begin(), visited.end(), item.raw_url) != visited.end()) continue;
            visited.push_back(item.raw_url);
            bool already_loaded = false;
            for (const auto& e : page->external_sheet_entries) {
                if (e.first == item.raw_url) { already_loaded = true; break; }
            }
            if (already_loaded) continue;

            std::vector<uint8_t> dbytes;
            if (try_extract_data_uri(item.raw_url, dbytes)) {
                batch.push_back(ResolvedSheet{item.raw_url, {}, true, std::move(dbytes)});
                continue;
            }
            if (page->config.transport.execute == nullptr) continue;
            GravityUrl* base_u = page->url;
            GravityUrl* tmp_base = nullptr;
            if (!item.base_url.empty() && item.base_url != page_base_url &&
                gravity_url_parse(item.base_url.data(), item.base_url.size(), page->url,
                                  page->allocator, &tmp_base) == GRAVITY_OK) {
                base_u = tmp_base;
            }
            GravityUrl* resolved = nullptr;
            const GravityStatus pst = gravity_url_parse(
                item.raw_url.data(), item.raw_url.size(), base_u, page->allocator, &resolved);
            gravity_url_destroy(tmp_base);
            if (pst != GRAVITY_OK || resolved == nullptr) continue;
            if (page->csp == nullptr ||
                gravity_csp_allows_url(page->csp, GRAVITY_CSP_STYLE_SRC, resolved)) {
                const GravityStrSpan href = gravity_url_href(resolved);
                if (href.data != nullptr && href.length > 0U) {
                    std::string href_s(href.data, href.length);
                    jobs.push_back(PrefetchJob{
                        href_s, GRAVITY_FETCH_MODE_NO_CORS, GRAVITY_CREDENTIALS_SAME_ORIGIN, true});
                    batch.push_back(ResolvedSheet{item.raw_url, std::move(href_s), false, {}});
                }
            }
            gravity_url_destroy(resolved);
        }
        prefetch_subresources_parallel(page, jobs);

        for (const ResolvedSheet& rs : batch) {
            if (page->external_sheets.size() >= kMaxExternalStylesheets) break;
            const uint8_t* body = nullptr;
            size_t body_len = 0U;
            if (rs.is_data) {
                body = rs.data_bytes.data();
                body_len = rs.data_bytes.size();
            } else {
                const auto cit = page->subresource_cache.find(rs.href);
                if (cit != page->subresource_cache.end() && cit->second.ok &&
                    !cit->second.bytes.empty()) {
                    body = cit->second.bytes.data();
                    body_len = cit->second.bytes.size();
                }
            }
            GravityCssStylesheet* sheet = nullptr;
            if (body != nullptr && body_len > 0U &&
                gravity_css_parse_stylesheet(reinterpret_cast<const char*>(body), body_len,
                                             GRAVITY_CSS_ORIGIN_AUTHOR, page->allocator,
                                             &sheet) == GRAVITY_OK) {
                if (!rs.href.empty()) {
                    gravity_css_stylesheet_set_base_url(sheet, rs.href.data(), rs.href.size());
                }
                const size_t n_imp = gravity_css_stylesheet_import_count(sheet);
                for (size_t ii = 0U; ii < n_imp; ++ii) {
                    if (!gravity_css_stylesheet_import_matches(sheet, ii, &mopts)) continue;
                    const GravityStrSpan isp = gravity_css_stylesheet_import_at(sheet, ii);
                    if (isp.data != nullptr && isp.length > 0U) {
                        next_wave.push_back(SheetQueueItem{
                            std::string(isp.data, isp.length), rs.href});
                    }
                }
                page->external_sheets.push_back(sheet);
                page->external_sheet_entries.emplace_back(rs.raw_key, sheet);
            }
        }
        wave = std::move(next_wave);
    }
}

bool svg_frag_is_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

std::string svg_frag_lower(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
    return out;
}

std::string_view svg_frag_trim(std::string_view sv) noexcept {
    while (!sv.empty() && svg_frag_is_ws(sv.front())) sv.remove_prefix(1U);
    while (!sv.empty() && svg_frag_is_ws(sv.back())) sv.remove_suffix(1U);
    return sv;
}

std::string svg_frag_pct_decode(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (size_t i = 0U; i < sv.size(); ++i) {
        if (sv[i] == '%' && i + 2U < sv.size()) {
            auto hex_v = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return -1;
            };
            const int h = hex_v(sv[i + 1U]);
            const int l = hex_v(sv[i + 2U]);
            if (h >= 0 && l >= 0) {
                out.push_back(static_cast<char>((h << 4) | l));
                i += 2U;
                continue;
            }
        }
        out.push_back(sv[i]);
    }
    return out;
}

bool svg_frag_parse_strict_num(std::string_view tok, float& out) noexcept {
    tok = svg_frag_trim(tok);
    if (tok.empty()) return false;
    bool seen_digit = false;
    bool seen_dot = false;
    size_t i = 0U;
    if (tok[i] == '+' || tok[i] == '-') ++i;
    for (; i < tok.size(); ++i) {
        const char ch = tok[i];
        if (ch >= '0' && ch <= '9') seen_digit = true;
        else if (ch == '.' && !seen_dot) seen_dot = true;
        else return false;
    }
    if (!seen_digit) return false;
    const std::string tmp(tok);
    char* endp = nullptr;
    const float v = std::strtof(tmp.c_str(), &endp);
    if (endp != tmp.c_str() + tmp.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

std::string svg_frag_get_attr(std::string_view open_tag, std::string_view attr_lower) {
    size_t pos = 0U;
    while (pos < open_tag.size() && open_tag[pos] != ' ' && !svg_frag_is_ws(open_tag[pos]) &&
           open_tag[pos] != '>' && open_tag[pos] != '/') {
        ++pos;
    }
    while (pos < open_tag.size() && open_tag[pos] != '>') {
        while (pos < open_tag.size() && (svg_frag_is_ws(open_tag[pos]) || open_tag[pos] == '/')) ++pos;
        if (pos >= open_tag.size() || open_tag[pos] == '>') break;
        const size_t ns = pos;
        while (pos < open_tag.size() && !svg_frag_is_ws(open_tag[pos]) &&
               open_tag[pos] != '=' && open_tag[pos] != '>' && open_tag[pos] != '/') {
            ++pos;
        }
        const std::string_view name = open_tag.substr(ns, pos - ns);
        while (pos < open_tag.size() && svg_frag_is_ws(open_tag[pos])) ++pos;
        std::string val;
        if (pos < open_tag.size() && open_tag[pos] == '=') {
            ++pos;
            while (pos < open_tag.size() && svg_frag_is_ws(open_tag[pos])) ++pos;
            if (pos < open_tag.size() && (open_tag[pos] == '"' || open_tag[pos] == '\'')) {
                const char q = open_tag[pos++];
                const size_t vs = pos;
                while (pos < open_tag.size() && open_tag[pos] != q) ++pos;
                val.assign(open_tag.substr(vs, pos - vs));
                if (pos < open_tag.size()) ++pos;
            } else {
                const size_t vs = pos;
                while (pos < open_tag.size() && !svg_frag_is_ws(open_tag[pos]) && open_tag[pos] != '>') ++pos;
                val.assign(open_tag.substr(vs, pos - vs));
            }
        }
        if (svg_frag_lower(name) == attr_lower) return val;
    }
    return {};
}

std::string svg_frag_set_or_replace_attr(std::string open_tag,
                                         std::string_view attr_name,
                                         std::string_view new_val) {
    const std::string target_low = svg_frag_lower(attr_name);
    size_t pos = 0U;
    while (pos < open_tag.size() && !svg_frag_is_ws(open_tag[pos]) && open_tag[pos] != '>') ++pos;
    while (pos < open_tag.size() && open_tag[pos] != '>') {
        while (pos < open_tag.size() && (svg_frag_is_ws(open_tag[pos]) || open_tag[pos] == '/')) ++pos;
        if (pos >= open_tag.size() || open_tag[pos] == '>') break;
        const size_t ns = pos;
        while (pos < open_tag.size() && !svg_frag_is_ws(open_tag[pos]) &&
               open_tag[pos] != '=' && open_tag[pos] != '>' && open_tag[pos] != '/') {
            ++pos;
        }
        const std::string_view name = std::string_view(open_tag).substr(ns, pos - ns);
        while (pos < open_tag.size() && svg_frag_is_ws(open_tag[pos])) ++pos;
        size_t val_end = pos;
        if (pos < open_tag.size() && open_tag[pos] == '=') {
            ++pos;
            while (pos < open_tag.size() && svg_frag_is_ws(open_tag[pos])) ++pos;
            if (pos < open_tag.size() && (open_tag[pos] == '"' || open_tag[pos] == '\'')) {
                const char q = open_tag[pos++];
                while (pos < open_tag.size() && open_tag[pos] != q) ++pos;
                if (pos < open_tag.size()) ++pos;
                val_end = pos;
            } else {
                while (pos < open_tag.size() && !svg_frag_is_ws(open_tag[pos]) && open_tag[pos] != '>') ++pos;
                val_end = pos;
            }
        }
        if (svg_frag_lower(name) == target_low) {
            std::string rep;
            rep.append(attr_name);
            rep.append("=\"");
            rep.append(new_val);
            rep.push_back('"');
            open_tag.replace(ns, val_end - ns, rep);
            return open_tag;
        }
    }
    const bool self_close = open_tag.size() >= 2U && open_tag[open_tag.size() - 2U] == '/';
    const size_t ins = self_close ? (open_tag.size() - 2U) : (open_tag.size() - 1U);
    std::string add(" ");
    add.append(attr_name);
    add.append("=\"");
    add.append(new_val);
    add.push_back('"');
    open_tag.insert(ins, add);
    return open_tag;
}

bool svg_frag_parse_uint_strict(std::string_view tok, float& out) noexcept {
    /* W3C Media Fragments 1.0 §4.2.1: each number in xywh= is strictly 1*DIGIT (no sign, dot, or space). */
    if (tok.empty()) return false;
    uint64_t acc = 0U;
    for (char ch : tok) {
        if (ch < '0' || ch > '9') return false;
        acc = acc * 10U + static_cast<uint64_t>(ch - '0');
        if (acc > 100000000U) return false;
    }
    out = static_cast<float>(acc);
    return true;
}

bool svg_frag_parse_xywh(std::string_view raw,
                         bool& out_pct,
                         float& ox,
                         float& oy,
                         float& ow,
                         float& oh) noexcept {
    out_pct = false;
    if (raw.starts_with("percent:")) {
        out_pct = true;
        raw.remove_prefix(8U);
    } else if (raw.starts_with("pixel:")) {
        raw.remove_prefix(6U);
    }
    float vals[4]{};
    size_t count = 0U;
    size_t cur = 0U;
    while (cur <= raw.size()) {
        const size_t comma = raw.find(',', cur);
        const std::string_view part =
            raw.substr(cur, (comma == std::string_view::npos) ? (raw.size() - cur) : (comma - cur));
        if (count >= 4U || !svg_frag_parse_uint_strict(part, vals[count])) return false;
        ++count;
        if (comma == std::string_view::npos) break;
        cur = comma + 1U;
    }
    if (count != 4U) return false;
    if (vals[2] <= 0.0F || vals[3] <= 0.0F) return false;
    if (out_pct && (vals[0] > 100.0F || vals[1] > 100.0F ||
                    vals[2] > 100.0F || vals[3] > 100.0F ||
                    (vals[0] + vals[2]) > 100.0F || (vals[1] + vals[3]) > 100.0F)) {
        return false;
    }
    ox = vals[0]; oy = vals[1]; ow = vals[2]; oh = vals[3];
    return true;
}

bool svg_frag_parse_4nums(std::string_view s, float out[4]) noexcept {
    size_t i = 0U;
    for (int k = 0; k < 4; ++k) {
        while (i < s.size() && (svg_frag_is_ws(s[i]) || s[i] == ',')) ++i;
        const size_t st = i;
        while (i < s.size() && !svg_frag_is_ws(s[i]) && s[i] != ',') ++i;
        if (!svg_frag_parse_strict_num(s.substr(st, i - st), out[k])) return false;
    }
    while (i < s.size() && (svg_frag_is_ws(s[i]) || s[i] == ',')) ++i;
    return i == s.size();
}

bool apply_svg_fragment_to_bytes(std::vector<uint8_t>& enc, std::string_view url) {
    const size_t hash_pos = url.find('#');
    if (hash_pos == std::string_view::npos || hash_pos + 1U >= url.size() || enc.size() < 4U) return false;
    std::string xml(reinterpret_cast<const char*>(enc.data()), enc.size());
    const size_t svg_pos = xml.find("<svg");
    if (svg_pos == std::string::npos) return false;
    const size_t svg_gt = xml.find('>', svg_pos);
    if (svg_gt == std::string::npos) return false;

    const std::string frag = svg_frag_pct_decode(url.substr(hash_pos + 1U));
    std::string_view fsv = frag;
    if (const size_t fdir = fsv.find(":~:"); fdir != std::string_view::npos) {
        fsv = fsv.substr(0U, fdir);
    }
    if (fsv.empty()) return false;

    /* Permit optional trailing &t=... time segment after svgView(...). */
    if (fsv.starts_with("svgView(")) {
        if (const size_t amp = fsv.find('&'); amp != std::string_view::npos) {
            const std::string_view tail = fsv.substr(amp + 1U);
            if (tail.starts_with("t=")) {
                fsv = fsv.substr(0U, amp);
            }
        }
    }

    std::string open_tag = xml.substr(svg_pos, svg_gt - svg_pos + 1U);
    bool has_vb_override = false;
    std::string vb_override;
    bool has_par_override = false;
    std::string par_override;
    bool has_xf_override = false;
    std::string xf_override;
    bool has_time_override = false;

    if (fsv.starts_with("svgView(") && fsv.back() == ')') {
        const std::string_view inner = fsv.substr(8U, fsv.size() - 9U);
        /* SVG 2 §16.2: spaces are not allowed immediately inside svgView() or around ';'. */
        if (inner.empty() || svg_frag_is_ws(inner.front()) || svg_frag_is_ws(inner.back())) {
            return false;
        }
        bool syntax_ok = true;
        size_t i = 0U;
        while (i < inner.size()) {
            size_t depth = 0U;
            const size_t st = i;
            while (i < inner.size()) {
                if (inner[i] == '(') ++depth;
                else if (inner[i] == ')' && depth > 0U) --depth;
                else if (inner[i] == ';' && depth == 0U) break;
                ++i;
            }
            const std::string_view seg = inner.substr(st, i - st);
            if (i < inner.size() && inner[i] == ';') ++i;
            if (seg.empty() || svg_frag_is_ws(seg.front()) || svg_frag_is_ws(seg.back())) {
                syntax_ok = false;
                break;
            }
            if (seg.starts_with("viewBox(") && seg.back() == ')') {
                float nums[4]{};
                if (svg_frag_parse_4nums(seg.substr(8U, seg.size() - 9U), nums) &&
                    nums[2] >= 0.0F && nums[3] >= 0.0F) {
                    char buf[128]{};
                    std::snprintf(buf, sizeof(buf), "%g %g %g %g", nums[0], nums[1], nums[2], nums[3]);
                    vb_override = buf;
                    has_vb_override = true;
                } else {
                    syntax_ok = false;
                    break;
                }
            } else if (seg.starts_with("preserveAspectRatio(") && seg.back() == ')') {
                par_override = std::string(svg_frag_trim(seg.substr(20U, seg.size() - 21U)));
                has_par_override = !par_override.empty();
            } else if (seg.starts_with("transform(") && seg.back() == ')') {
                xf_override = std::string(svg_frag_trim(seg.substr(10U, seg.size() - 11U)));
                has_xf_override = !xf_override.empty();
            }
        }
        if (!syntax_ok) {
            has_vb_override = has_par_override = has_xf_override = false;
        }
    } else if (fsv.find('=') != std::string_view::npos) {
        /* W3C Media Fragments 1.0 + SVG 2 Issue #1112: ignore entire fragment if any BareName mixes with xywh=. */
        bool has_xywh = false;
        bool xywh_pct = false;
        float qx = 0.0F, qy = 0.0F, qw = 0.0F, qh = 0.0F;
        bool saw_invalid_mix = false;
        size_t cur = 0U;
        while (cur <= fsv.size()) {
            const size_t amp = fsv.find('&', cur);
            const std::string_view seg =
                fsv.substr(cur, (amp == std::string_view::npos) ? (fsv.size() - cur) : (amp - cur));
            if (!seg.empty()) {
                if (seg.starts_with("xywh=")) {
                    float tx = 0.0F, ty = 0.0F, tw = 0.0F, th = 0.0F;
                    bool tp = false;
                    if (svg_frag_parse_xywh(seg.substr(5U), tp, tx, ty, tw, th)) {
                        has_xywh = true;
                        xywh_pct = tp;
                        qx = tx; qy = ty; qw = tw; qh = th;
                    }
                } else if (seg.starts_with("t=")) {
                    /* W3C Media Fragments 1.0 §4.2.1: pass npt start time to SMIL static evaluator. */
                    std::string_view tv = seg.substr(2U);
                    if (tv.starts_with("npt:")) tv.remove_prefix(4U);
                    const size_t comma = tv.find(',');
                    if (comma != std::string_view::npos) tv = tv.substr(0U, comma);
                    float ts = 0.0F;
                    if (!tv.empty() && svg_frag_parse_strict_num(tv, ts) && ts >= 0.0F) {
                        char tbuf[48]{};
                        std::snprintf(tbuf, sizeof(tbuf), "%g", ts);
                        open_tag = svg_frag_set_or_replace_attr(std::move(open_tag), "data-gravity-smil-time", tbuf);
                        has_time_override = true;
                    }
                } else {
                    saw_invalid_mix = true;
                    break;
                }
            }
            if (amp == std::string_view::npos) break;
            cur = amp + 1U;
        }
        if (has_xywh && !saw_invalid_mix) {
            float nat_x = 0.0F, nat_y = 0.0F, nat_w = 0.0F, nat_h = 0.0F;
            const std::string vb_cur = svg_frag_get_attr(open_tag, "viewbox");
            float vb4[4]{};
            bool has_nat = false;
            if (!vb_cur.empty() && svg_frag_parse_4nums(vb_cur, vb4) && vb4[2] > 0.0F && vb4[3] > 0.0F) {
                nat_x = vb4[0]; nat_y = vb4[1]; nat_w = vb4[2]; nat_h = vb4[3];
                has_nat = true;
            } else {
                const std::string ws = svg_frag_get_attr(open_tag, "width");
                const std::string hs = svg_frag_get_attr(open_tag, "height");
                if (svg_frag_parse_strict_num(ws, nat_w) && svg_frag_parse_strict_num(hs, nat_h) &&
                    nat_w > 0.0F && nat_h > 0.0F) {
                    has_nat = true;
                }
            }
            if (!has_nat) {
                /* CSS Sizing 3 §5.3 / SVG 2: default concrete object size when SVG has no viewBox/width/height. */
                nat_w = 300.0F;
                nat_h = 150.0F;
                has_nat = true;
            }
            if (has_nat) {
                float fx = qx, fy = qy, fw = qw, fh = qh;
                if (xywh_pct) {
                    fx = nat_x + (qx * 0.01F) * nat_w;
                    fy = nat_y + (qy * 0.01F) * nat_h;
                    fw = (qw * 0.01F) * nat_w;
                    fh = (qh * 0.01F) * nat_h;
                } else {
                    fx = nat_x + qx;
                    fy = nat_y + qy;
                }
                const float cx0 = std::clamp(fx, nat_x, nat_x + nat_w);
                const float cy0 = std::clamp(fy, nat_y, nat_y + nat_h);
                const float cx1 = std::clamp(fx + fw, nat_x, nat_x + nat_w);
                const float cy1 = std::clamp(fy + fh, nat_y, nat_y + nat_h);
                if (cx1 > cx0 && cy1 > cy0) {
                    char buf[128]{};
                    std::snprintf(buf, sizeof(buf), "%g %g %g %g", cx0, cy0, cx1 - cx0, cy1 - cy0);
                    vb_override = buf;
                    has_vb_override = true;
                    par_override = "none";
                    has_par_override = true;
                }
            }
        }
    } else {
        /* BareName reference to <view id="..."> */
        size_t vp = 0U;
        while (vp < xml.size()) {
            const size_t vtag = xml.find("<view", vp);
            if (vtag == std::string::npos) break;
            const size_t vgt = xml.find('>', vtag);
            if (vgt == std::string::npos) break;
            const std::string_view tag_sv = std::string_view(xml).substr(vtag, vgt - vtag + 1U);
            if (svg_frag_get_attr(tag_sv, "id") == fsv) {
                const std::string vvb = svg_frag_get_attr(tag_sv, "viewbox");
                const std::string vpar = svg_frag_get_attr(tag_sv, "preserveaspectratio");
                float vnums[4]{};
                if (!vvb.empty() && svg_frag_parse_4nums(vvb, vnums) &&
                    vnums[2] >= 0.0F && vnums[3] >= 0.0F) {
                    vb_override = vvb;
                    has_vb_override = true;
                }
                if (!vpar.empty()) { par_override = vpar; has_par_override = true; }
                break;
            }
            vp = vgt + 1U;
        }
    }

    bool has_target_rewrite = false;
    if (fsv.find('=') == std::string_view::npos && !fsv.starts_with("svgView(")) {
        /* Activate CSS :target matching for bare element ID fragment (e.g. #box:target). */
        const std::string tpat = "#" + std::string(fsv) + ":target";
        size_t tp = 0U;
        while ((tp = xml.find(tpat, tp)) != std::string::npos) {
            xml.erase(tp + 1U + fsv.size(), 7U);
            has_target_rewrite = true;
        }
    }
    if (!has_vb_override && !has_par_override && !has_xf_override && !has_target_rewrite && !has_time_override) return false;
    if (has_vb_override) open_tag = svg_frag_set_or_replace_attr(std::move(open_tag), "viewBox", vb_override);
    if (has_par_override) open_tag = svg_frag_set_or_replace_attr(std::move(open_tag), "preserveAspectRatio", par_override);

    xml.replace(svg_pos, svg_gt - svg_pos + 1U, open_tag);
    if (has_xf_override) {
        const size_t new_gt = svg_pos + open_tag.size();
        const size_t close_svg = xml.rfind("</svg>");
        if (close_svg != std::string::npos && close_svg > new_gt) {
            std::string wrap_open("<g transform=\"");
            wrap_open.append(xf_override);
            wrap_open.append("\">");
            xml.insert(close_svg, "</g>");
            xml.insert(new_gt, wrap_open);
        }
    }
    enc.assign(xml.begin(), xml.end());
    return true;
}

void fetch_and_decode_page_images(GravityPage* page, const std::vector<GravityNodeId>& img_nodes) {
    if (page == nullptr || page->document == nullptr ||
        page->config.image_port.decode_image == nullptr) {
        return;
    }
    const GravityAtomTable* atoms = gravity_document_atoms_const(page->document);
    const GravityAtom srcset_atom = gravity_atom_lookup(atoms, "srcset", 6U);
    if (page->config.transport.execute != nullptr && !img_nodes.empty()) {
        std::vector<PrefetchJob> jobs;
        for (const GravityNodeId node : img_nodes) {
            if (gravity_dom_node_local_name(page->document, node) == GRAVITY_ATOM_SVG) continue;
            std::string raw_src = resolve_img_effective_src(page, node, srcset_atom);
            if (raw_src.empty()) {
                const GravityStrSpan tnm = gravity_dom_node_tag_name(page->document, node);
                if (tnm.data != nullptr && tnm.length == 6U &&
                    gravity_str_eq_ascii_ci(tnm, {"object", 6U})) {
                    const size_t na = gravity_dom_element_attr_count(page->document, node);
                    for (size_t ai = 0U; ai < na; ++ai) {
                        GravityAttrView av{};
                        if (gravity_dom_element_attr_at(page->document, node, ai, &av) &&
                            gravity_str_eq_ascii_ci(av.name_str, {"data", 4U}) &&
                            av.value.data != nullptr && av.value.length > 0U) {
                            raw_src.assign(av.value.data, av.value.length);
                            break;
                        }
                    }
                }
            }
            if (raw_src.empty() || raw_src.starts_with("data:")) continue;
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(raw_src.data(), raw_src.size(), page->url, page->allocator,
                                  &resolved) != GRAVITY_OK) {
                continue;
            }
            if (page->csp == nullptr ||
                gravity_csp_allows_url(page->csp, GRAVITY_CSP_IMG_SRC, resolved)) {
                const GravityStrSpan href = gravity_url_href(resolved);
                if (href.data != nullptr && href.length > 0U) {
                    jobs.push_back(PrefetchJob{
                        std::string(href.data, href.length),
                        GRAVITY_FETCH_MODE_NO_CORS,
                        GRAVITY_CREDENTIALS_SAME_ORIGIN,
                        true});
                }
            }
            gravity_url_destroy(resolved);
        }
        prefetch_subresources_parallel(page, jobs);
    }
    const std::string cached_doc_css =
        img_nodes.empty() ? std::string{} : collect_doc_style_text(page->document);
    for (const GravityNodeId node : img_nodes) {
        std::vector<uint8_t> encoded;
        std::string url_override_str;
        if (gravity_dom_node_local_name(page->document, node) == GRAVITY_ATOM_SVG) {
            if (!serialize_svg_element_xml(page->document, page->styles, node, encoded,
                                           cached_doc_css, page, 0U)) {
                continue;
            }
        } else {
            std::string_view src_sv;
            std::string resolved_img_src = resolve_img_effective_src(page, node, srcset_atom);
            GravityStrSpan src{};
            if (!resolved_img_src.empty()) {
                src_sv = resolved_img_src;
                src = GravityStrSpan{src_sv.data(), src_sv.size()};
            } else {
                const GravityStrSpan tnm = gravity_dom_node_tag_name(page->document, node);
                bool got_obj_data = false;
                if (tnm.data != nullptr && tnm.length == 6U &&
                    gravity_str_eq_ascii_ci(tnm, {"object", 6U})) {
                    const size_t na = gravity_dom_element_attr_count(page->document, node);
                    for (size_t ai = 0U; ai < na; ++ai) {
                        GravityAttrView av{};
                        if (gravity_dom_element_attr_at(page->document, node, ai, &av) &&
                            gravity_str_eq_ascii_ci(av.name_str, {"data", 4U}) &&
                            av.value.data != nullptr && av.value.length > 0U) {
                            src = av.value;
                            src_sv = std::string_view(src.data, src.length);
                            got_obj_data = true;
                            break;
                        }
                    }
                }
                if (!got_obj_data) continue;
            }
            url_override_str.assign(src_sv.data(), src_sv.size());
            std::vector<std::pair<std::string, std::string>> img_lparams;
            if (!cached_doc_css.empty() || url_override_str.find(":~:param(") != std::string::npos ||
                gravity_dom_element_has_attr(page->document, node, GRAVITY_ATOM_ATTR_STYLE)) {
                resolve_element_link_params(page->document, page->styles, node, cached_doc_css, url_override_str, img_lparams);
            }
            std::string img_cache_key = url_override_str;
            if (!img_lparams.empty()) {
                img_cache_key.push_back('\x1f');
                for (const auto& [pk, pv] : img_lparams) {
                    img_cache_key.append(pk).append("=").append(pv).append(";");
                }
            }
            const auto dec_it = page->decoded_image_url_cache.find(img_cache_key);
            if (dec_it != page->decoded_image_url_cache.end() &&
                dec_it->second.width > 0U && dec_it->second.height > 0U &&
                !dec_it->second.rgba.empty()) {
                PageDecodedImage pdi;
                pdi.dom_node = node;
                pdi.url_override = img_cache_key;
                pdi.width = dec_it->second.width;
                pdi.height = dec_it->second.height;
                pdi.is_svg_img_viewbox = dec_it->second.is_svg_img_viewbox;
                if (pdi.is_svg_img_viewbox) {
                    pdi.intrinsic_width = dec_it->second.width;
                    pdi.intrinsic_height = dec_it->second.height;
                    pdi.svg_source_bytes = dec_it->second.svg_source_bytes;
                }
                pdi.rgba = dec_it->second.rgba;
                page->decoded_images.push_back(std::move(pdi));
                continue;
            }
            if (!try_extract_data_uri(src_sv, encoded)) {
                if (page->config.transport.execute == nullptr) continue;
                GravityUrl* resolved = nullptr;
                if (gravity_url_parse(src.data, src.length, page->url, page->allocator, &resolved) !=
                    GRAVITY_OK) {
                    continue;
                }
                if (page->csp == nullptr ||
                    gravity_csp_allows_url(page->csp, GRAVITY_CSP_IMG_SRC, resolved)) {
                    const GravityStrSpan href = gravity_url_href(resolved);
                    const std::string key(href.data != nullptr ? href.data : "", href.length);
                    const auto cit = page->subresource_cache.find(key);
                    if (cit != page->subresource_cache.end() && cit->second.ok &&
                        !cit->second.bytes.empty()) {
                        encoded = cit->second.bytes;
                    }
                }
                gravity_url_destroy(resolved);
            }
        }

        if (encoded.empty()) continue;
        {
            const GravityStrSpan tnm = gravity_dom_node_tag_name(page->document, node);
            const bool is_obj = (tnm.data != nullptr && tnm.length == 6U &&
                                 gravity_str_eq_ascii_ci(tnm, {"object", 6U}));
            const bool is_img_el = (tnm.data != nullptr && tnm.length == 3U &&
                                    gravity_str_eq_ascii_ci(tnm, {"img", 3U}));
            if (is_obj || is_img_el) {
                const std::string_view esv(reinterpret_cast<const char*>(encoded.data()), encoded.size());
                const bool has_fo = (esv.find("<foreignObject") != std::string_view::npos ||
                                     esv.find("<foreignobject") != std::string_view::npos);
                const bool is_obj_styled_svg =
                    is_obj &&
                    (esv.find("<svg") != std::string_view::npos ||
                     esv.find("<SVG") != std::string_view::npos) &&
                    (esv.find("<style") != std::string_view::npos ||
                     esv.find("<STYLE") != std::string_view::npos);
                if (has_fo || is_obj_styled_svg) {
                    apply_svg_fragment_to_bytes(encoded, url_override_str);
                    std::string obj_doc =
                        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head>"
                        "<body style='margin:0;padding:0;background:transparent;'>";
                    obj_doc.append(reinterpret_cast<const char*>(encoded.data()), encoded.size());
                    obj_doc.append("</body></html>");
                    GravityPageConfig ocfg = gravity_page_default_config();
                    ocfg.viewport_width = 300U;
                    ocfg.viewport_height = 150U;
                    {
                        const GravityComputedStyle* ist =
                            (page->styles != nullptr) ? gravity_css_style_for_node(page->styles, node) : nullptr;
                        if (ist != nullptr && ist->width.unit == GRAVITY_LEN_PX && ist->width.value >= 1.0F &&
                            ist->height.unit == GRAVITY_LEN_PX && ist->height.value >= 1.0F) {
                            ocfg.viewport_width = std::clamp<uint32_t>(
                                static_cast<uint32_t>(std::lround(ist->width.value)), 1U, kMaxForeignObjectDim);
                            ocfg.viewport_height = std::clamp<uint32_t>(
                                static_cast<uint32_t>(std::lround(ist->height.value)), 1U, kMaxForeignObjectDim);
                        } else {
                            double wv = 0.0, hv = 0.0;
                            const size_t na = gravity_dom_element_attr_count(page->document, node);
                            for (size_t ai = 0U; ai < na; ++ai) {
                                GravityAttrView av{};
                                if (!gravity_dom_element_attr_at(page->document, node, ai, &av) ||
                                    av.name_str.data == nullptr || av.value.data == nullptr) continue;
                                const std::string vs(av.value.data, av.value.length);
                                if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) wv = std::strtod(vs.c_str(), nullptr);
                                else if (gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) hv = std::strtod(vs.c_str(), nullptr);
                            }
                            if (wv >= 1.0 && hv >= 1.0) {
                                ocfg.viewport_width = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(wv)), 1U, kMaxForeignObjectDim);
                                ocfg.viewport_height = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(hv)), 1U, kMaxForeignObjectDim);
                            }
                        }
                    }
                    ocfg.image_port = page->config.image_port;
                    ocfg.glyph_port = page->config.glyph_port;
                    ocfg.text_port = page->config.text_port;
                    /* SVG 2 §2.3: SVG loaded via <img> must not fetch external resources. */
                    if (is_obj) ocfg.transport = page->config.transport;
                    std::string obj_base_url;
                    if (!url_override_str.empty()) {
                        GravityUrl* r_obj = nullptr;
                        if (gravity_url_parse(url_override_str.data(), url_override_str.size(),
                                              page->url, page->allocator, &r_obj) == GRAVITY_OK &&
                            r_obj != nullptr) {
                            const GravityStrSpan rhref = gravity_url_href(r_obj);
                            if (rhref.data != nullptr && rhref.length > 0U) {
                                obj_base_url.assign(rhref.data, rhref.length);
                            }
                            gravity_url_destroy(r_obj);
                        }
                    }
                    if (obj_base_url.empty()) {
                        const GravityStrSpan purl = (page->url != nullptr) ? gravity_url_href(page->url)
                                                                           : GravityStrSpan{"about:blank", 11U};
                        obj_base_url.assign(purl.data != nullptr ? purl.data : "about:blank",
                                            purl.data != nullptr ? purl.length : 11U);
                    }
                    if (GravityPage* op = gravity_page_create(&ocfg); op != nullptr) {
                        op->transparent_fb = true;
                        if (gravity_page_load_html(op, reinterpret_cast<const uint8_t*>(obj_doc.data()),
                                                   obj_doc.size(),
                                                   obj_base_url.data(), obj_base_url.size()) == GRAVITY_OK) {
                            /* Extract rendered SVG box dimensions if present, else copy top-left intrinsic rect. */
                            uint32_t ow = ocfg.viewport_width, oh = ocfg.viewport_height;
                            if (const GravityLayoutTree* olt = gravity_page_layout(op); olt != nullptr) {
                                const GravityDocument* odoc = gravity_page_document(op);
                                const GravityNodeId obody = gravity_dom_node_last_child(odoc, gravity_document_root(odoc));
                                GravityNodeId sroot = gravity_dom_node_first_child(odoc, obody);
                                while (sroot != GRAVITY_NODE_INVALID &&
                                       gravity_dom_node_kind(odoc, sroot) != GRAVITY_NODE_ELEMENT) {
                                    sroot = gravity_dom_node_next_sibling(odoc, sroot);
                                }
                                GravityLayoutBoxView sbv{};
                                if (sroot != GRAVITY_NODE_INVALID &&
                                    gravity_layout_get_box(olt, gravity_layout_box_for_node(olt, sroot), &sbv) &&
                                    sbv.border_box.width >= 1.0F && sbv.border_box.height >= 1.0F) {
                                    ow = std::min<uint32_t>(static_cast<uint32_t>(std::lround(sbv.border_box.width)), ocfg.viewport_width);
                                    oh = std::min<uint32_t>(static_cast<uint32_t>(std::lround(sbv.border_box.height)), ocfg.viewport_height);
                                }
                            }
                            size_t fb_len = 0U;
                            const uint8_t* fb = gravity_framebuffer_pixels(gravity_page_framebuffer(op), &fb_len);
                            if (fb != nullptr && fb_len >= static_cast<size_t>(ocfg.viewport_width) * ocfg.viewport_height * kRgbaStride) {
                                PageDecodedImage pdi;
                                pdi.dom_node = node;
                                pdi.url_override = url_override_str;
                                pdi.width = ow;
                                pdi.height = oh;
                                pdi.rgba.resize(static_cast<size_t>(ow) * oh * kRgbaStride);
                                for (uint32_t y = 0U; y < oh; ++y) {
                                    std::memcpy(pdi.rgba.data() + static_cast<size_t>(y) * ow * kRgbaStride,
                                                fb + static_cast<size_t>(y) * ocfg.viewport_width * kRgbaStride,
                                                static_cast<size_t>(ow) * kRgbaStride);
                                }
                                page->decoded_images.push_back(std::move(pdi));
                                gravity_page_destroy(op);
                                continue;
                            }
                        }
                        gravity_page_destroy(op);
                    }
                }
            }
        }
        std::string store_cache_key = url_override_str;
        if (!url_override_str.empty()) {
            const bool frag_applied_img = apply_svg_fragment_to_bytes(encoded, url_override_str);
            if (frag_applied_img && url_override_str.find("svgView(") != std::string::npos &&
                gravity_dom_node_local_name(page->document, node) == GRAVITY_ATOM_IMG &&
                encoded.size() >= 4U) {
                float iw_attr = 0.0F, ih_attr = 0.0F;
                const size_t na = gravity_dom_element_attr_count(page->document, node);
                for (size_t ai = 0U; ai < na; ++ai) {
                    GravityAttrView av{};
                    if (!gravity_dom_element_attr_at(page->document, node, ai, &av) ||
                        av.name_str.data == nullptr || av.value.data == nullptr || av.value.length == 0U) continue;
                    const std::string_view vs(av.value.data, av.value.length);
                    if (gravity_str_eq_ascii_ci(av.name_str, {"width", 5U})) svg_frag_parse_strict_num(vs, iw_attr);
                    else if (gravity_str_eq_ascii_ci(av.name_str, {"height", 6U})) svg_frag_parse_strict_num(vs, ih_attr);
                }
                if (iw_attr > 0.0F && ih_attr > 0.0F) {
                    std::string sxml(reinterpret_cast<const char*>(encoded.data()), encoded.size());
                    const size_t sp = sxml.find("<svg");
                    const size_t sg = (sp != std::string::npos) ? sxml.find('>', sp) : std::string::npos;
                    if (sp != std::string::npos && sg != std::string::npos) {
                        std::string ot = sxml.substr(sp, sg - sp + 1U);
                        char wb[48]{}, hb[48]{};
                        std::snprintf(wb, sizeof(wb), "%g", iw_attr);
                        std::snprintf(hb, sizeof(hb), "%g", ih_attr);
                        ot = svg_frag_set_or_replace_attr(std::move(ot), "width", wb);
                        ot = svg_frag_set_or_replace_attr(std::move(ot), "height", hb);
                        sxml.replace(sp, sg - sp + 1U, ot);
                        encoded.assign(sxml.begin(), sxml.end());
                    }
                }
            }
            if (gravity_dom_node_local_name(page->document, node) != GRAVITY_ATOM_SVG) {
                const std::string doc_css = collect_doc_style_text(page->document);
                std::vector<std::pair<std::string, std::string>> img_lparams;
                resolve_element_link_params(page->document, page->styles, node, doc_css, url_override_str, img_lparams);
                if (!img_lparams.empty()) {
                    store_cache_key.push_back('\x1f');
                    for (const auto& [pk, pv] : img_lparams) {
                        store_cache_key.append(pk).append("=").append(pv).append(";");
                    }
                }
                apply_svg_env_params_to_bytes(encoded, img_lparams);
            }
            {
                size_t ext_cnt = 0U;
                std::vector<std::string> seen_urls;
                inline_external_svg_refs(page, url_override_str, encoded, 0U, ext_cnt, seen_urls);
            }
        }
        uint32_t iw = 0U, ih = 0U;
        uint8_t* rgba = nullptr;
        size_t rgba_len = 0U;
        if (page->config.image_port.decode_image(
                encoded.data(), encoded.size(), &iw, &ih, &rgba, &rgba_len,
                page->config.image_port.user_ctx) == GRAVITY_OK &&
            rgba != nullptr && iw > 0U && ih > 0U &&
            rgba_len >= static_cast<size_t>(iw) * ih * kRgbaStride) {
            const size_t px_bytes = static_cast<size_t>(iw) * ih * kRgbaStride;
            PageDecodedImage pdi;
            pdi.dom_node = node;
            pdi.url_override = store_cache_key;
            pdi.width = iw;
            pdi.height = ih;
            if (gravity_dom_node_local_name(page->document, node) == GRAVITY_ATOM_IMG &&
                encoded.size() >= 16U) {
                const std::string_view esv(reinterpret_cast<const char*>(encoded.data()), encoded.size());
                size_t svg_pos = std::string_view::npos;
                for (size_t k = 0U; k + 4U <= esv.size(); ++k) {
                    if (esv[k] == '<' &&
                        (esv[k + 1U] == 's' || esv[k + 1U] == 'S') &&
                        (esv[k + 2U] == 'v' || esv[k + 2U] == 'V') &&
                        (esv[k + 3U] == 'g' || esv[k + 3U] == 'G')) {
                        svg_pos = k;
                        break;
                    }
                }
                if (svg_pos != std::string_view::npos) {
                    const size_t gt_pos = esv.find('>', svg_pos);
                    if (gt_pos != std::string_view::npos) {
                        const std::string_view head_tag = esv.substr(svg_pos, gt_pos - svg_pos);
                        for (size_t k = 0U; k + 7U <= head_tag.size(); ++k) {
                            if (gravity_str_eq_ascii_ci(
                                    GravityStrSpan{head_tag.data() + k, 7U}, {"viewbox", 7U})) {
                                pdi.is_svg_img_viewbox = true;
                                pdi.intrinsic_width = iw;
                                pdi.intrinsic_height = ih;
                                pdi.svg_source_bytes = encoded;
                                break;
                            }
                        }
                    }
                }
            }
            pdi.rgba.assign(rgba, rgba + px_bytes);
            if (!store_cache_key.empty() &&
                (page->styles != nullptr || store_cache_key == url_override_str) &&
                page->decoded_image_url_cache.size() < kMaxSubresourceCacheEntries &&
                page->subresource_cache_bytes + px_bytes <= kMaxSubresourceCacheBytes) {
                page->subresource_cache_bytes += px_bytes;
                page->decoded_image_url_cache.emplace(
                    store_cache_key,
                    PageDecodedImageUrlEntry{
                        iw, ih, pdi.rgba, pdi.is_svg_img_viewbox, pdi.svg_source_bytes});
            }
            page->decoded_images.push_back(std::move(pdi));
        }
        if (rgba != nullptr && page->config.image_port.free_image != nullptr) {
            page->config.image_port.free_image(rgba, rgba_len, page->config.image_port.user_ctx);
        }
    }
}

/* CSS Fonts 4 §4.5: parse unicode-range descriptor (e.g. "U+0000-00FF, U+0131, U+20??"). */
void parse_css_unicode_ranges(std::string_view raw, std::vector<PageUnicodeRange>& out) {
    out.clear();
    constexpr uint32_t kHexBase = static_cast<uint32_t>(GRAVITY_RADIX_HEXADECIMAL);
    constexpr uint32_t kMaxCp = static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT);
    auto hex_val = [](char ch) noexcept -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
        if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
        return -1;
    };
    size_t pos = 0U;
    const bool maybe_truncated = (raw.size() >= static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
    while (pos < raw.size()) {
        while (pos < raw.size() && (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == ',')) ++pos;
        if (pos >= raw.size()) break;
        size_t end = pos;
        while (end < raw.size() && raw[end] != ',') ++end;
        if (maybe_truncated && end == raw.size() && !out.empty()) break;
        std::string_view item = raw.substr(pos, end - pos);
        pos = end;
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.remove_suffix(1U);
        if (item.size() < 3U || (item[0] != 'U' && item[0] != 'u') || item[1] != '+') continue;
        item.remove_prefix(2U);
        const size_t dash = item.find('-');
        if (dash != std::string_view::npos) {
            const std::string_view s_lo = item.substr(0U, dash);
            const std::string_view s_hi = item.substr(dash + 1U);
            if (s_lo.empty() || s_hi.empty()) continue;
            uint32_t lo = 0U, hi = 0U;
            bool ok = true;
            for (char c : s_lo) {
                const int d = hex_val(c);
                if (d < 0) { ok = false; break; }
                lo = lo * kHexBase + static_cast<uint32_t>(d);
            }
            for (char c : s_hi) {
                const int d = hex_val(c);
                if (d < 0) { ok = false; break; }
                hi = hi * kHexBase + static_cast<uint32_t>(d);
            }
            if (ok && lo <= hi && lo <= kMaxCp) {
                out.push_back(PageUnicodeRange{lo, std::min(hi, kMaxCp)});
            }
        } else {
            uint32_t lo = 0U, hi = 0U;
            bool ok = !item.empty();
            for (char c : item) {
                if (c == '?') {
                    lo = lo * kHexBase;
                    hi = hi * kHexBase + (kHexBase - 1U);
                } else {
                    const int d = hex_val(c);
                    if (d < 0) { ok = false; break; }
                    lo = lo * kHexBase + static_cast<uint32_t>(d);
                    hi = hi * kHexBase + static_cast<uint32_t>(d);
                }
            }
            if (ok && lo <= hi && lo <= kMaxCp) {
                out.push_back(PageUnicodeRange{lo, std::min(hi, kMaxCp)});
            }
        }
    }
}

bool page_unicode_ranges_cover_cp(const std::vector<PageUnicodeRange>& ranges, uint32_t cp) noexcept {
    if (ranges.empty()) return true;
    for (const PageUnicodeRange& r : ranges) {
        if (cp >= r.lo && cp <= r.hi) return true;
    }
    return false;
}

uint32_t page_decode_utf8_cp(const char* s, size_t len, size_t& i) noexcept {
    const uint8_t b = static_cast<uint8_t>(s[i++]);
    if (b < 0x80U) return b;
    if ((b & 0xE0U) == 0xC0U && i < len) {
        return ((b & 0x1FU) << 6U) | (static_cast<uint8_t>(s[i++]) & 0x3FU);
    }
    if ((b & 0xF0U) == 0xE0U && i + 1U < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        const uint8_t b2 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
    }
    if ((b & 0xF8U) == 0xF0U && i + 2U < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        const uint8_t b2 = static_cast<uint8_t>(s[i++]);
        const uint8_t b3 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
    }
    return static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
}

std::string page_normalize_family_token(std::string_view raw) {
    size_t s = 0U;
    size_t e = raw.size();
    while (s < e && (raw[s] == ' ' || raw[s] == '\t' || raw[s] == '\r' || raw[s] == '\n')) ++s;
    while (e > s && (raw[e - 1U] == ' ' || raw[e - 1U] == '\t' || raw[e - 1U] == '\r' || raw[e - 1U] == '\n')) --e;
    if (e >= s + 2U && ((raw[s] == '"' && raw[e - 1U] == '"') || (raw[s] == '\'' && raw[e - 1U] == '\''))) {
        ++s;
        --e;
    }
    std::string out;
    out.reserve(e - s);
    bool prev_ws = false;
    for (size_t i = s; i < e; ++i) {
        char ch = raw[i];
        if (ch == ' ' || ch == '\t') {
            if (!out.empty() && !prev_ws) out.push_back(' ');
            prev_ws = true;
            continue;
        }
        prev_ws = false;
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
        out.push_back(ch);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool page_is_standard_system_family(std::string_view fam_lower) noexcept {
    return fam_lower == "sans-serif" || fam_lower == "serif" || fam_lower == "monospace" ||
           fam_lower == "system-ui" || fam_lower == "-apple-system" || fam_lower == "blinkmacsystemfont" ||
           fam_lower == "ui-sans-serif" || fam_lower == "ui-serif" || fam_lower == "ui-monospace" ||
           fam_lower == "arial" || fam_lower == "verdana" || fam_lower == "segoe ui" ||
           fam_lower == "times new roman" || fam_lower == "times" || fam_lower == "georgia" ||
           fam_lower == "consolas" || fam_lower == "courier new" || fam_lower == "courier" ||
           fam_lower == "helvetica" || fam_lower == "helvetica neue" || fam_lower == "trebuchet ms";
}

/* CSS Fonts 4 §5.2: select best matching page @font-face covering cp/run; nullptr falls back to config port. */
const PageLoadedFontFace* page_select_web_font_for_run(const GravityPage* page,
                                                       const char* fam_utf8,
                                                       size_t fam_len,
                                                       uint16_t weight,
                                                       bool italic,
                                                       const char* utf8,
                                                       size_t utf8_len,
                                                       uint32_t single_cp) {
    if (page == nullptr || page->loaded_fonts.empty()) return nullptr;
    const bool has_fallback = (page->config.text_port.measure_text != nullptr ||
                               page->config.glyph_port.rasterize_codepoint != nullptr);
    if (fam_utf8 == nullptr || fam_len == 0U) {
        return has_fallback ? nullptr : &page->loaded_fonts[0];
    }
    const uint16_t target_w =
        weight > 0U ? weight : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    constexpr uint16_t kBoldThresh = 600U;
    constexpr int kBoldPen = 1000;
    constexpr int kItalPen = 5000;
    const bool want_bold = (target_w >= kBoldThresh);

    std::vector<uint32_t> check_cps;
    if (utf8 != nullptr && utf8_len > 0U) {
        size_t i = 0U;
        while (i < utf8_len) {
            const uint32_t cp = page_decode_utf8_cp(utf8, utf8_len, i);
            if (cp > 0x20U) check_cps.push_back(cp);
        }
        if (check_cps.empty()) check_cps.push_back(static_cast<uint32_t>(' '));
    } else if (single_cp > 0U) {
        check_cps.push_back(single_cp);
    }

    const std::string_view fam_sv(fam_utf8, fam_len);
    size_t pos = 0U;
    while (pos < fam_sv.size()) {
        bool in_sq = false, in_dq = false;
        size_t end = pos;
        while (end < fam_sv.size()) {
            const char ch = fam_sv[end];
            if (ch == '\'' && !in_dq) in_sq = !in_sq;
            else if (ch == '"' && !in_sq) in_dq = !in_dq;
            else if (ch == ',' && !in_sq && !in_dq) break;
            ++end;
        }
        const std::string tok = page_normalize_family_token(fam_sv.substr(pos, end - pos));
        pos = (end < fam_sv.size()) ? (end + 1U) : fam_sv.size();
        if (tok.empty()) continue;

        const PageLoadedFontFace* best = nullptr;
        int best_score = 0x7FFFFFFF;
        for (const PageLoadedFontFace& ff : page->loaded_fonts) {
            if (ff.family_lower != tok) continue;
            bool all_covered = true;
            for (const uint32_t cp : check_cps) {
                if (!page_unicode_ranges_cover_cp(ff.ranges, cp)) {
                    all_covered = false;
                    break;
                }
                if (cp > static_cast<uint32_t>(GRAVITY_UNICODE_SPACE) &&
                    ff.face.glyph_port.has_glyph != nullptr &&
                    !ff.face.glyph_port.has_glyph(cp, ff.face.glyph_port.user_ctx)) {
                    all_covered = false;
                    break;
                }
            }
            if (!all_covered) continue;
            const bool in_range = (target_w >= ff.weight_min && target_w <= ff.weight_max);
            const uint16_t nearest_w =
                in_range ? target_w
                         : ((target_w < ff.weight_min) ? ff.weight_min : ff.weight_max);
            const bool face_bold = (nearest_w >= kBoldThresh);
            const int sc = ((italic != ff.italic) ? kItalPen : 0) +
                           ((!in_range && want_bold != face_bold) ? kBoldPen : 0) +
                           std::abs(static_cast<int>(nearest_w) - static_cast<int>(target_w));
            if (best == nullptr || sc < best_score) {
                best = &ff;
                best_score = sc;
            }
        }
        if (best != nullptr) return best;
        if (has_fallback && page_is_standard_system_family(tok)) return nullptr;
    }
    return has_fallback ? nullptr : &page->loaded_fonts[0];
}

struct CompositePortToken {
    void* inner_tok = nullptr;
    void (*free_fn)(void*, void*) = nullptr;
    void* free_ctx = nullptr;
    std::vector<GravityShapedGlyph> merged_glyphs;
    std::vector<CompositePortToken> merged_children;

    CompositePortToken() = default;
    CompositePortToken(void* t, void (*f)(void*, void*), void* c) noexcept
        : inner_tok(t), free_fn(f), free_ctx(c) {}
    CompositePortToken(CompositePortToken&& o) noexcept
        : inner_tok(o.inner_tok), free_fn(o.free_fn), free_ctx(o.free_ctx),
          merged_glyphs(std::move(o.merged_glyphs)),
          merged_children(std::move(o.merged_children)) {
        o.inner_tok = nullptr;
        o.free_fn = nullptr;
        o.free_ctx = nullptr;
    }
    CompositePortToken(const CompositePortToken&) = delete;
    CompositePortToken& operator=(const CompositePortToken&) = delete;
    CompositePortToken& operator=(CompositePortToken&&) = delete;
    ~CompositePortToken() {
        merged_children.clear();
        if (free_fn != nullptr && inner_tok != nullptr) {
            free_fn(inner_tok, free_ctx);
            inner_tok = nullptr;
        }
    }
};

struct WebFontRunSegment {
    size_t offset = 0U;
    size_t length = 0U;
    const PageLoadedFontFace* wf = nullptr;
};

/* CSS Fonts 4 §5.2: fast check whether fam_utf8 mentions any loaded @font-face before a standard family. */
bool page_family_references_loaded_web_font(const GravityPage* page,
                                            const char* fam_utf8,
                                            size_t fam_len) {
    if (page == nullptr || page->loaded_fonts.empty() || fam_utf8 == nullptr || fam_len == 0U) {
        return false;
    }
    const std::string_view fam_sv(fam_utf8, fam_len);
    size_t pos = 0U;
    while (pos < fam_sv.size()) {
        bool in_sq = false, in_dq = false;
        size_t end = pos;
        while (end < fam_sv.size()) {
            const char ch = fam_sv[end];
            if (ch == '\'' && !in_dq) in_sq = !in_sq;
            else if (ch == '"' && !in_sq) in_dq = !in_dq;
            else if (ch == ',' && !in_sq && !in_dq) break;
            ++end;
        }
        const std::string tok = page_normalize_family_token(fam_sv.substr(pos, end - pos));
        pos = (end < fam_sv.size()) ? (end + 1U) : fam_sv.size();
        if (tok.empty()) continue;
        for (const PageLoadedFontFace& ff : page->loaded_fonts) {
            if (ff.family_lower == tok) return true;
        }
        if (page_is_standard_system_family(tok)) return false;
    }
    return false;
}

/* CSS Fonts 4 §5.2 per-codepoint segmentation when a run mixes webfont-covered & fallback glyphs (e.g. emoji). */
bool page_segment_mixed_web_font_run(const GravityPage* page,
                                     const char* fam_utf8,
                                     size_t fam_len,
                                     uint16_t weight,
                                     bool italic,
                                     const char* utf8,
                                     size_t utf8_len,
                                     std::vector<WebFontRunSegment>& out_segs) {
    out_segs.clear();
    if (utf8 == nullptr || utf8_len == 0U ||
        !page_family_references_loaded_web_font(page, fam_utf8, fam_len)) {
        return false;
    }
    bool any_web = false;
    size_t i = 0U;
    while (i < utf8_len) {
        const size_t cp_start = i;
        const uint32_t cp = page_decode_utf8_cp(utf8, utf8_len, i);
        const size_t cp_len = i - cp_start;
        const bool is_ws = (cp <= static_cast<uint32_t>(GRAVITY_UNICODE_SPACE));
        const PageLoadedFontFace* cp_wf = nullptr;
        if (is_ws && !out_segs.empty()) {
            cp_wf = out_segs.back().wf;
        } else if (!is_ws) {
            cp_wf = page_select_web_font_for_run(
                page, fam_utf8, fam_len, weight, italic, nullptr, 0U, cp);
            if (cp_wf != nullptr) any_web = true;
            if (out_segs.size() == 1U && out_segs[0].wf == nullptr) {
                /* Leading whitespace before first graphic char inherits its resolved face. */
                bool all_lead_ws = true;
                size_t wi = out_segs[0].offset;
                const size_t wend = out_segs[0].offset + out_segs[0].length;
                while (wi < wend) {
                    if (page_decode_utf8_cp(utf8, utf8_len, wi) >
                        static_cast<uint32_t>(GRAVITY_UNICODE_SPACE)) {
                        all_lead_ws = false;
                        break;
                    }
                }
                if (all_lead_ws) out_segs[0].wf = cp_wf;
            }
        }
        if (!out_segs.empty() && out_segs.back().wf == cp_wf) {
            out_segs.back().length += cp_len;
        } else {
            out_segs.push_back(WebFontRunSegment{cp_start, cp_len, cp_wf});
        }
    }
    return any_web && !out_segs.empty();
}

const PageLoadedFontFace* page_select_primary_web_font_for_metrics(const GravityPage* page,
                                                                   const char* fam_utf8,
                                                                   size_t fam_len,
                                                                   uint16_t weight,
                                                                   bool italic) {
    /* CSS Fonts 4 §5.2: prefer first font matching 'x', then U+0020 (space), so icon/symbol
       unicode-range subsets do not override primary latin font metrics. */
    const PageLoadedFontFace* wf = page_select_web_font_for_run(
        page, fam_utf8, fam_len, weight, italic, nullptr, 0U, static_cast<uint32_t>('x'));
    if (wf == nullptr) {
        wf = page_select_web_font_for_run(
            page, fam_utf8, fam_len, weight, italic, nullptr, 0U,
            static_cast<uint32_t>(GRAVITY_UNICODE_SPACE));
    }
    return wf;
}

GravityTextPort page_composite_text_port(GravityPage* page) noexcept {
    GravityTextPort port{};
    port.user_ctx = page;
    port.measure_text = [](const char* utf8, size_t len, float fs, uint16_t weight,
                           void* ctx) -> GravityTextMetrics {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return gravity_layout_default_measure_text(utf8, len, fs, weight);
        if (p->config.text_port.measure_text != nullptr) {
            return p->config.text_port.measure_text(utf8, len, fs, weight, p->config.text_port.user_ctx);
        }
        if (!p->loaded_fonts.empty() && p->loaded_fonts[0].face.text_port.measure_text != nullptr) {
            return p->loaded_fonts[0].face.text_port.measure_text(
                utf8, len, fs, weight, p->loaded_fonts[0].face.text_port.user_ctx);
        }
        return gravity_layout_default_measure_text(utf8, len, fs, weight);
    };
    port.measure_text_family = [](const char* utf8, size_t len, float fs, uint16_t weight,
                                  const char* fam, size_t fam_len, bool italic,
                                  void* ctx) -> GravityTextMetrics {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return gravity_layout_default_measure_text(utf8, len, fs, weight);
        if (const PageLoadedFontFace* wf =
                page_select_web_font_for_run(p, fam, fam_len, weight, italic, utf8, len, 0U)) {
            if (wf->face.text_port.measure_text != nullptr) {
                return wf->face.text_port.measure_text(
                    utf8, len, fs, weight, wf->face.text_port.user_ctx);
            }
        }
        std::vector<WebFontRunSegment> segs;
        if (page_segment_mixed_web_font_run(p, fam, fam_len, weight, italic, utf8, len, segs)) {
            GravityTextMetrics acc{};
            for (const WebFontRunSegment& seg : segs) {
                GravityTextMetrics sm{};
                if (seg.wf != nullptr && seg.wf->face.text_port.measure_text != nullptr) {
                    sm = seg.wf->face.text_port.measure_text(
                        utf8 + seg.offset, seg.length, fs, weight, seg.wf->face.text_port.user_ctx);
                } else if (p->config.text_port.measure_text_family != nullptr) {
                    sm = p->config.text_port.measure_text_family(
                        utf8 + seg.offset, seg.length, fs, weight, fam, fam_len, italic,
                        p->config.text_port.user_ctx);
                } else if (p->config.text_port.measure_text != nullptr) {
                    sm = p->config.text_port.measure_text(
                        utf8 + seg.offset, seg.length, fs, weight, p->config.text_port.user_ctx);
                } else {
                    sm = gravity_layout_default_measure_text(utf8 + seg.offset, seg.length, fs, weight);
                }
                acc.width_px += sm.width_px;
                acc.ascent_px = std::max(acc.ascent_px, sm.ascent_px);
                acc.descent_px = std::max(acc.descent_px, sm.descent_px);
            }
            return acc;
        }
        if (p->config.text_port.measure_text_family != nullptr) {
            return p->config.text_port.measure_text_family(
                utf8, len, fs, weight, fam, fam_len, italic, p->config.text_port.user_ctx);
        }
        if (p->config.text_port.measure_text != nullptr) {
            return p->config.text_port.measure_text(utf8, len, fs, weight, p->config.text_port.user_ctx);
        }
        return gravity_layout_default_measure_text(utf8, len, fs, weight);
    };
    port.normal_line_height_family = [](float fs, uint16_t weight, const char* fam, size_t fam_len,
                                        bool italic, void* ctx) -> float {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return 0.0F;
        if (const PageLoadedFontFace* wf =
                page_select_primary_web_font_for_metrics(p, fam, fam_len, weight, italic)) {
            if (wf->face.text_port.normal_line_height_family != nullptr) {
                const float lh = wf->face.text_port.normal_line_height_family(
                    fs, weight, fam, fam_len, italic, wf->face.text_port.user_ctx);
                if (lh > 0.0F) return lh;
            }
        }
        if (p->config.text_port.normal_line_height_family != nullptr) {
            return p->config.text_port.normal_line_height_family(
                fs, weight, fam, fam_len, italic, p->config.text_port.user_ctx);
        }
        return 0.0F;
    };
    port.ex_height_family = [](float fs, uint16_t weight, const char* fam, size_t fam_len,
                               bool italic, void* ctx) -> float {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return 0.0F;
        if (const PageLoadedFontFace* wf =
                page_select_primary_web_font_for_metrics(p, fam, fam_len, weight, italic)) {
            if (wf->face.text_port.ex_height_family != nullptr) {
                const float ex = wf->face.text_port.ex_height_family(
                    fs, weight, fam, fam_len, italic, wf->face.text_port.user_ctx);
                if (ex > 0.0F) return ex;
            }
        }
        if (p->config.text_port.ex_height_family != nullptr) {
            return p->config.text_port.ex_height_family(
                fs, weight, fam, fam_len, italic, p->config.text_port.user_ctx);
        }
        return 0.0F;
    };
    port.cap_height_family = [](float fs, uint16_t weight, const char* fam, size_t fam_len,
                                bool italic, void* ctx) -> float {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return 0.0F;
        if (const PageLoadedFontFace* wf =
                page_select_primary_web_font_for_metrics(p, fam, fam_len, weight, italic)) {
            if (wf->face.text_port.cap_height_family != nullptr) {
                const float cap = wf->face.text_port.cap_height_family(
                    fs, weight, fam, fam_len, italic, wf->face.text_port.user_ctx);
                if (cap > 0.0F) return cap;
            }
        }
        if (p->config.text_port.cap_height_family != nullptr) {
            return p->config.text_port.cap_height_family(
                fs, weight, fam, fam_len, italic, p->config.text_port.user_ctx);
        }
        return 0.0F;
    };
    return port;
}

GravityTextShapingPort page_composite_shaping_port(GravityPage* page) noexcept {
    GravityTextShapingPort port{};
    port.user_ctx = page;
    port.shape_run = [](const char* utf8, size_t len, float fs, uint16_t weight,
                        GravityCssDirection dir, float* out_w, void* ctx) {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr || out_w == nullptr) return;
        if (p->config.shaping_port.shape_run != nullptr) {
            p->config.shaping_port.shape_run(utf8, len, fs, weight, dir, out_w, p->config.shaping_port.user_ctx);
            return;
        }
        if (!p->loaded_fonts.empty() && p->loaded_fonts[0].face.shaping_port.shape_run != nullptr) {
            p->loaded_fonts[0].face.shaping_port.shape_run(
                utf8, len, fs, weight, dir, out_w, p->loaded_fonts[0].face.shaping_port.user_ctx);
        }
    };
    port.shape_run_family = [](const char* utf8, size_t len, float fs, uint16_t weight,
                               GravityCssDirection dir, const char* fam, size_t fam_len, bool italic,
                               float* out_w, void* ctx) {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr || out_w == nullptr) return;
        if (const PageLoadedFontFace* wf =
                page_select_web_font_for_run(p, fam, fam_len, weight, italic, utf8, len, 0U)) {
            if (wf->face.shaping_port.shape_run != nullptr) {
                wf->face.shaping_port.shape_run(
                    utf8, len, fs, weight, dir, out_w, wf->face.shaping_port.user_ctx);
                return;
            }
        }
        std::vector<WebFontRunSegment> segs;
        if (page_segment_mixed_web_font_run(p, fam, fam_len, weight, italic, utf8, len, segs)) {
            float total_w = 0.0F;
            for (const WebFontRunSegment& seg : segs) {
                float sw = 0.0F;
                if (seg.wf != nullptr && seg.wf->face.shaping_port.shape_run != nullptr) {
                    seg.wf->face.shaping_port.shape_run(
                        utf8 + seg.offset, seg.length, fs, weight, dir, &sw,
                        seg.wf->face.shaping_port.user_ctx);
                } else if (p->config.shaping_port.shape_run_family != nullptr) {
                    p->config.shaping_port.shape_run_family(
                        utf8 + seg.offset, seg.length, fs, weight, dir, fam, fam_len, italic, &sw,
                        p->config.shaping_port.user_ctx);
                } else if (p->config.shaping_port.shape_run != nullptr) {
                    p->config.shaping_port.shape_run(
                        utf8 + seg.offset, seg.length, fs, weight, dir, &sw,
                        p->config.shaping_port.user_ctx);
                } else {
                    sw = gravity_layout_default_measure_text(utf8 + seg.offset, seg.length, fs, weight).width_px;
                }
                total_w += sw;
            }
            *out_w = total_w;
            return;
        }
        if (p->config.shaping_port.shape_run_family != nullptr) {
            p->config.shaping_port.shape_run_family(
                utf8, len, fs, weight, dir, fam, fam_len, italic, out_w, p->config.shaping_port.user_ctx);
            return;
        }
        if (p->config.shaping_port.shape_run != nullptr) {
            p->config.shaping_port.shape_run(utf8, len, fs, weight, dir, out_w, p->config.shaping_port.user_ctx);
            return;
        }
        *out_w = gravity_layout_default_measure_text(utf8, len, fs, weight).width_px;
    };
    return port;
}

bool page_rasterize_mixed_run_impl(const GravityPage* p,
                                   const char* utf8,
                                   size_t utf8_len,
                                   float fs,
                                   uint16_t weight,
                                   uint8_t direction,
                                   const char* fam,
                                   size_t fam_len,
                                   bool italic,
                                   bool use_subpixel,
                                   float origin_x_subpixel,
                                   const GravityShapedGlyph** out_glyphs,
                                   size_t* out_count,
                                   void** out_run_token) {
    if (p == nullptr || out_glyphs == nullptr || out_count == nullptr || out_run_token == nullptr ||
        direction == static_cast<uint8_t>(GRAVITY_DIRECTION_RTL)) {
        return false;
    }
    std::vector<WebFontRunSegment> segs;
    if (!page_segment_mixed_web_font_run(p, fam, fam_len, weight, italic, utf8, utf8_len, segs)) {
        return false;
    }
    auto merged = std::make_unique<CompositePortToken>();
    float cur_x = origin_x_subpixel;
    for (const WebFontRunSegment& seg : segs) {
        const GravityShapedGlyph* sg = nullptr;
        size_t sc = 0U;
        void* inner = nullptr;
        void (*free_fn)(void*, void*) = nullptr;
        void* free_ctx = nullptr;
        bool ok = false;
        const float seg_sub = cur_x - std::floor(cur_x);
        if (seg.wf != nullptr) {
            const GravityGlyphPort& gp = seg.wf->face.glyph_port;
            free_fn = gp.free_shaped_run;
            free_ctx = gp.user_ctx;
            if (use_subpixel && gp.rasterize_shaped_run_subpixel != nullptr) {
                ok = gp.rasterize_shaped_run_subpixel(
                    utf8 + seg.offset, seg.length, fs, weight, direction, fam, fam_len, italic,
                    seg_sub, &sg, &sc, &inner, gp.user_ctx);
            } else if (gp.rasterize_shaped_run != nullptr) {
                ok = gp.rasterize_shaped_run(
                    utf8 + seg.offset, seg.length, fs, weight, direction,
                    &sg, &sc, &inner, gp.user_ctx);
            }
        } else {
            const GravityGlyphPort& cfg_gp = p->config.glyph_port;
            free_fn = cfg_gp.free_shaped_run;
            free_ctx = cfg_gp.user_ctx;
            if (use_subpixel && cfg_gp.rasterize_shaped_run_subpixel != nullptr) {
                ok = cfg_gp.rasterize_shaped_run_subpixel(
                    utf8 + seg.offset, seg.length, fs, weight, direction, fam, fam_len, italic,
                    seg_sub, &sg, &sc, &inner, cfg_gp.user_ctx);
            } else if (cfg_gp.rasterize_shaped_run_family != nullptr) {
                ok = cfg_gp.rasterize_shaped_run_family(
                    utf8 + seg.offset, seg.length, fs, weight, direction, fam, fam_len, italic,
                    &sg, &sc, &inner, cfg_gp.user_ctx);
            } else if (cfg_gp.rasterize_shaped_run != nullptr) {
                ok = cfg_gp.rasterize_shaped_run(
                    utf8 + seg.offset, seg.length, fs, weight, direction,
                    &sg, &sc, &inner, cfg_gp.user_ctx);
            }
        }
        if (!ok) {
            return false;
        }
        if (inner != nullptr && free_fn != nullptr) {
            merged->merged_children.emplace_back(inner, free_fn, free_ctx);
        }
        if (sg != nullptr && sc > 0U) {
            merged->merged_glyphs.insert(merged->merged_glyphs.end(), sg, sg + sc);
            for (size_t gi = 0U; gi < sc; ++gi) {
                cur_x += sg[gi].advance_px;
            }
        }
    }
    if (merged->merged_glyphs.empty()) return false;
    *out_glyphs = merged->merged_glyphs.data();
    *out_count = merged->merged_glyphs.size();
    *out_run_token = merged.release();
    return true;
}

GravityGlyphPort page_composite_glyph_port(GravityPage* page) noexcept {
    GravityGlyphPort port{};
    port.user_ctx = page;
    port.rasterize_codepoint = [](uint32_t cp, float fs, uint16_t weight,
                                  GravityGlyphBitmap* out_bmp, void** out_tok,
                                  void* ctx) -> bool {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return false;
        const GravityGlyphPort* gp =
            (p->config.glyph_port.rasterize_codepoint != nullptr)
                ? &p->config.glyph_port
                : (!p->loaded_fonts.empty() ? &p->loaded_fonts[0].face.glyph_port : nullptr);
        if (gp == nullptr || gp->rasterize_codepoint == nullptr) return false;
        void* inner = nullptr;
        if (!gp->rasterize_codepoint(cp, fs, weight, out_bmp, &inner, gp->user_ctx)) return false;
        if (out_tok != nullptr) {
            *out_tok = (inner != nullptr && gp->free_glyph != nullptr)
                           ? new (std::nothrow) CompositePortToken(inner, gp->free_glyph, gp->user_ctx)
                           : nullptr;
        }
        return true;
    };
    port.free_glyph = [](void* tok, void*) {
        delete static_cast<CompositePortToken*>(tok);
    };
    port.rasterize_codepoint_family = [](uint32_t cp, float fs, uint16_t weight,
                                         const char* fam, size_t fam_len, bool italic,
                                         GravityGlyphBitmap* out_bmp, void** out_tok,
                                         void* ctx) -> bool {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return false;
        if (const PageLoadedFontFace* wf =
                page_select_web_font_for_run(p, fam, fam_len, weight, italic, nullptr, 0U, cp)) {
            const GravityGlyphPort& gp = wf->face.glyph_port;
            if (gp.rasterize_codepoint != nullptr) {
                void* inner = nullptr;
                if (gp.rasterize_codepoint(cp, fs, weight, out_bmp, &inner, gp.user_ctx)) {
                    if (out_tok != nullptr) {
                        *out_tok = (inner != nullptr && gp.free_glyph != nullptr)
                                       ? new (std::nothrow) CompositePortToken(inner, gp.free_glyph, gp.user_ctx)
                                       : nullptr;
                    }
                    return true;
                }
            }
        }
        const GravityGlyphPort& cfg_gp = p->config.glyph_port;
        void* inner = nullptr;
        bool ok = false;
        if (cfg_gp.rasterize_codepoint_family != nullptr) {
            ok = cfg_gp.rasterize_codepoint_family(
                cp, fs, weight, fam, fam_len, italic, out_bmp, &inner, cfg_gp.user_ctx);
        } else if (cfg_gp.rasterize_codepoint != nullptr) {
            ok = cfg_gp.rasterize_codepoint(cp, fs, weight, out_bmp, &inner, cfg_gp.user_ctx);
        }
        if (ok && out_tok != nullptr) {
            *out_tok = (inner != nullptr && cfg_gp.free_glyph != nullptr)
                           ? new (std::nothrow) CompositePortToken(inner, cfg_gp.free_glyph, cfg_gp.user_ctx)
                           : nullptr;
        }
        return ok;
    };
    port.rasterize_shaped_run_family = [](const char* utf8, size_t utf8_len, float fs, uint16_t weight,
                                          uint8_t direction, const char* fam, size_t fam_len, bool italic,
                                          const GravityShapedGlyph** out_glyphs, size_t* out_count,
                                          void** out_run_token, void* ctx) -> bool {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return false;
        if (const PageLoadedFontFace* wf =
                page_select_web_font_for_run(p, fam, fam_len, weight, italic, utf8, utf8_len, 0U)) {
            const GravityGlyphPort& gp = wf->face.glyph_port;
            if (gp.rasterize_shaped_run != nullptr) {
                void* inner = nullptr;
                if (gp.rasterize_shaped_run(utf8, utf8_len, fs, weight, direction,
                                            out_glyphs, out_count, &inner, gp.user_ctx)) {
                    if (out_run_token != nullptr) {
                        *out_run_token =
                            (inner != nullptr && gp.free_shaped_run != nullptr)
                                ? new (std::nothrow) CompositePortToken(inner, gp.free_shaped_run, gp.user_ctx)
                                : nullptr;
                    }
                    return true;
                }
            }
        }
        if (page_rasterize_mixed_run_impl(p, utf8, utf8_len, fs, weight, direction, fam, fam_len,
                                          italic, false, 0.0F, out_glyphs, out_count, out_run_token)) {
            return true;
        }
        const GravityGlyphPort& cfg_gp = p->config.glyph_port;
        void* inner = nullptr;
        bool ok = false;
        if (cfg_gp.rasterize_shaped_run_family != nullptr) {
            ok = cfg_gp.rasterize_shaped_run_family(
                utf8, utf8_len, fs, weight, direction, fam, fam_len, italic,
                out_glyphs, out_count, &inner, cfg_gp.user_ctx);
        } else if (cfg_gp.rasterize_shaped_run != nullptr) {
            ok = cfg_gp.rasterize_shaped_run(
                utf8, utf8_len, fs, weight, direction, out_glyphs, out_count, &inner, cfg_gp.user_ctx);
        }
        if (ok && out_run_token != nullptr) {
            *out_run_token =
                (inner != nullptr && cfg_gp.free_shaped_run != nullptr)
                    ? new (std::nothrow) CompositePortToken(inner, cfg_gp.free_shaped_run, cfg_gp.user_ctx)
                    : nullptr;
        }
        return ok;
    };
    port.free_shaped_run = [](void* tok, void*) {
        delete static_cast<CompositePortToken*>(tok);
    };
    port.has_glyph = [](uint32_t cp, void* ctx) -> bool {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return false;
        if (p->config.glyph_port.has_glyph != nullptr &&
            p->config.glyph_port.has_glyph(cp, p->config.glyph_port.user_ctx)) {
            return true;
        }
        for (const PageLoadedFontFace& ff : p->loaded_fonts) {
            if (ff.face.glyph_port.has_glyph != nullptr &&
                ff.face.glyph_port.has_glyph(cp, ff.face.glyph_port.user_ctx)) {
                return true;
            }
        }
        return false;
    };
    port.rasterize_shaped_run_subpixel =
        [](const char* utf8, size_t utf8_len, float fs, uint16_t weight, uint8_t direction,
           const char* fam, size_t fam_len, bool italic, float origin_x_subpixel,
           const GravityShapedGlyph** out_glyphs, size_t* out_count, void** out_run_token,
           void* ctx) -> bool {
        const auto* p = static_cast<const GravityPage*>(ctx);
        if (p == nullptr) return false;
        if (const PageLoadedFontFace* wf =
                page_select_web_font_for_run(p, fam, fam_len, weight, italic, utf8, utf8_len, 0U)) {
            const GravityGlyphPort& gp = wf->face.glyph_port;
            void* inner = nullptr;
            bool ok = false;
            if (gp.rasterize_shaped_run_subpixel != nullptr) {
                ok = gp.rasterize_shaped_run_subpixel(
                    utf8, utf8_len, fs, weight, direction, fam, fam_len, italic, origin_x_subpixel,
                    out_glyphs, out_count, &inner, gp.user_ctx);
            } else if (gp.rasterize_shaped_run != nullptr) {
                ok = gp.rasterize_shaped_run(
                    utf8, utf8_len, fs, weight, direction, out_glyphs, out_count, &inner, gp.user_ctx);
            }
            if (ok) {
                if (out_run_token != nullptr) {
                    *out_run_token =
                        (inner != nullptr && gp.free_shaped_run != nullptr)
                            ? new (std::nothrow) CompositePortToken(inner, gp.free_shaped_run, gp.user_ctx)
                            : nullptr;
                }
                return true;
            }
        }
        if (page_rasterize_mixed_run_impl(p, utf8, utf8_len, fs, weight, direction, fam, fam_len,
                                          italic, true, origin_x_subpixel, out_glyphs, out_count,
                                          out_run_token)) {
            return true;
        }
        const GravityGlyphPort& cfg_gp = p->config.glyph_port;
        void* inner = nullptr;
        bool ok = false;
        if (cfg_gp.rasterize_shaped_run_subpixel != nullptr) {
            ok = cfg_gp.rasterize_shaped_run_subpixel(
                utf8, utf8_len, fs, weight, direction, fam, fam_len, italic, origin_x_subpixel,
                out_glyphs, out_count, &inner, cfg_gp.user_ctx);
        } else if (cfg_gp.rasterize_shaped_run_family != nullptr) {
            ok = cfg_gp.rasterize_shaped_run_family(
                utf8, utf8_len, fs, weight, direction, fam, fam_len, italic,
                out_glyphs, out_count, &inner, cfg_gp.user_ctx);
        } else if (cfg_gp.rasterize_shaped_run != nullptr) {
            ok = cfg_gp.rasterize_shaped_run(
                utf8, utf8_len, fs, weight, direction, out_glyphs, out_count, &inner, cfg_gp.user_ctx);
        }
        if (ok && out_run_token != nullptr) {
            *out_run_token =
                (inner != nullptr && cfg_gp.free_shaped_run != nullptr)
                    ? new (std::nothrow) CompositePortToken(inner, cfg_gp.free_shaped_run, cfg_gp.user_ctx)
                    : nullptr;
        }
        return ok;
    };
    return port;
}

bool load_and_register_page_font(GravityPage* page,
                                 std::string_view family,
                                 const uint8_t* bytes,
                                 size_t byte_len,
                                 uint16_t weight,
                                 std::string_view integrity,
                                 float* out_ch_ratio,
                                 float* out_lh_ratio,
                                 bool italic = false,
                                 std::string_view unicode_range = {},
                                 uint16_t weight_min = 0U,
                                 uint16_t weight_max = 0U) {
    if (out_ch_ratio != nullptr) *out_ch_ratio = 0.0F;
    if (out_lh_ratio != nullptr) *out_lh_ratio = 0.0F;
    if (page == nullptr || page->config.font_loader_port.load_font == nullptr ||
        bytes == nullptr || byte_len == 0U || family.empty()) {
        return false;
    }
    if (!integrity.empty() &&
        !gravity_net_verify_integrity(integrity.data(), integrity.size(), bytes, byte_len)) {
        return false;
    }
    GravityFontFaceData face{};
    if (page->config.font_loader_port.load_font(
            bytes, byte_len, &face, page->config.font_loader_port.user_ctx) != GRAVITY_OK) {
        return false;
    }
    constexpr float kFontMetricSamplePx = 100.0F;
    float ch_r = 0.0F;
    float lh_r = 0.0F;
    if (face.text_port.measure_text != nullptr) {
        const GravityTextMetrics tm =
            face.text_port.measure_text("0", 1U, kFontMetricSamplePx,
                                        weight > 0U ? weight : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL),
                                        face.text_port.user_ctx);
        if (tm.width_px > 0.0F && std::isfinite(tm.width_px)) {
            ch_r = tm.width_px / kFontMetricSamplePx;
        }
        float lh_px = 0.0F;
        if (face.text_port.normal_line_height_family != nullptr) {
            lh_px = face.text_port.normal_line_height_family(
                kFontMetricSamplePx,
                weight > 0U ? weight : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL),
                nullptr, 0U, italic, face.text_port.user_ctx);
        }
        if (!(lh_px > 0.0F && std::isfinite(lh_px))) {
            lh_px = tm.ascent_px + tm.descent_px;
        }
        if (lh_px > 0.0F && std::isfinite(lh_px)) {
            lh_r = lh_px / kFontMetricSamplePx;
        }
    }
    if (out_ch_ratio != nullptr) *out_ch_ratio = ch_r;
    if (out_lh_ratio != nullptr) *out_lh_ratio = lh_r;
    std::string fam_l = page_normalize_family_token(family);
    PageLoadedFontFace entry{};
    entry.face = face;
    entry.family_lower = fam_l;
    entry.weight = weight > 0U ? weight : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    entry.weight_min = (weight_min > 0U) ? weight_min : entry.weight;
    entry.weight_max = (weight_max >= entry.weight_min) ? weight_max : entry.weight;
    entry.italic = italic;
    if (!unicode_range.empty()) {
        parse_css_unicode_ranges(unicode_range, entry.ranges);
        /* CSS Fonts 4 §4.5: if a non-empty unicode-range descriptor parses to zero valid ranges,
           reject this face instead of letting an empty range list match every codepoint. */
        if (entry.ranges.empty()) {
            if (page->config.font_loader_port.unload_font != nullptr) {
                page->config.font_loader_port.unload_font(&face, page->config.font_loader_port.user_ctx);
            }
            return false;
        }
    }
    page->loaded_fonts.push_back(std::move(entry));
    bool updated = false;
    for (auto& lm : page->loaded_font_metrics) {
        if (lm.family == fam_l) {
            if (ch_r > 0.0F) lm.ch_ratio = ch_r;
            if (lh_r > 0.0F) lm.lh_ratio = lh_r;
            updated = true;
            break;
        }
    }
    if (!updated) {
        page->loaded_font_metrics.push_back(PageLoadedWebFontMetric{std::move(fam_l), ch_r, lh_r});
    }
    return true;
}

void fetch_and_load_page_fonts(GravityPage* page) {
    if (page == nullptr || page->styles == nullptr ||
        page->config.font_loader_port.load_font == nullptr) {
        return;
    }
    const size_t n_ff = gravity_css_style_tree_font_face_count(page->styles);
    if (n_ff == 0U) return;
    /* Fast path: if every @font-face rule key is already cached or attempted, avoid rescanning DOM. */
    bool any_pending_font = false;
    for (size_t i = 0U; i < n_ff; ++i) {
        GravityCssFontFaceRule rule{};
        if (!gravity_css_style_tree_font_face_at(page->styles, i, &rule) || !rule.has_src) continue;
        const GravityStrSpan full_sp = gravity_css_style_tree_font_face_src_url(page->styles, i);
        const std::string_view src_sv =
            (full_sp.data != nullptr && full_sp.length > 0U)
                ? std::string_view(full_sp.data, full_sp.length)
                : std::string_view(rule.src_url);
        std::string key(rule.font_family);
        key.push_back('\n');
        key.append(src_sv.substr(0U, std::min<size_t>(src_sv.size(), 256U)));
        key.push_back('\n');
        key.append(std::to_string(src_sv.size()));
        key.push_back('\n');
        key.append(rule.integrity);
        if (page->loaded_font_metric_cache.find(key) == page->loaded_font_metric_cache.end() &&
            std::find(page->attempted_font_keys.begin(), page->attempted_font_keys.end(), key) ==
                page->attempted_font_keys.end()) {
            any_pending_font = true;
            break;
        }
    }
    if (!any_pending_font) return;
    /* Collect non-ASCII codepoints actually used in the document so unused unicode-range subsets
       (e.g. cyrillic-ext/greek/vietnamese on Latin pages) are skipped per CSS Fonts 4 §4.5. */
    std::unordered_set<uint32_t> doc_non_ascii_cps;
    if (GravityDocument* doc = gravity_page_document_mut(page)) {
        std::vector<GravityNodeId> stk;
        const GravityNodeId root = gravity_document_root(doc);
        if (root != GRAVITY_NODE_INVALID) stk.push_back(root);
        constexpr size_t kMaxFontScanNodes = 16384U;
        size_t visited = 0U;
        while (!stk.empty() && visited < kMaxFontScanNodes) {
            const GravityNodeId nid = stk.back();
            stk.pop_back();
            ++visited;
            if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_TEXT) {
                const GravityStrSpan ts = gravity_dom_node_text(doc, nid);
                if (ts.data != nullptr && ts.length > 0U) {
                    size_t ti = 0U;
                    while (ti < ts.length) {
                        const uint32_t cp = page_decode_utf8_cp(ts.data, ts.length, ti);
                        if (cp >= 0x80U) doc_non_ascii_cps.insert(cp);
                    }
                }
            }
            const GravityNodeId sr = gravity_dom_shadow_root(doc, nid);
            if (sr != GRAVITY_NODE_INVALID) stk.push_back(sr);
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                stk.push_back(ch);
            }
        }
    }
    auto unicode_range_needed = [&](const char* ur_str) -> bool {
        if (ur_str == nullptr || ur_str[0] == '\0') return true;
        std::vector<PageUnicodeRange> ranges;
        parse_css_unicode_ranges(std::string_view(ur_str), ranges);
        if (ranges.empty()) return true;
        constexpr uint32_t kAsciiPrintableLo = 0x20U;
        constexpr uint32_t kAsciiPrintableHi = 0x7EU;
        for (const PageUnicodeRange& r : ranges) {
            if (r.lo <= kAsciiPrintableHi && r.hi >= kAsciiPrintableLo) return true;
        }
        for (const uint32_t cp : doc_non_ascii_cps) {
            if (page_unicode_ranges_cover_cp(ranges, cp)) return true;
        }
        return false;
    };

    if (page->config.transport.execute != nullptr && n_ff > 0U && !page_subresource_budget_exceeded(page)) {
        std::vector<PrefetchJob> font_jobs;
        for (size_t i = 0U; i < n_ff; ++i) {
            GravityCssFontFaceRule rule{};
            if (!gravity_css_style_tree_font_face_at(page->styles, i, &rule) || !rule.has_src) {
                continue;
            }
            if (!unicode_range_needed(rule.unicode_range)) continue;
            const GravityStrSpan full_sp = gravity_css_style_tree_font_face_src_url(page->styles, i);
            const std::string_view src_sv =
                (full_sp.data != nullptr && full_sp.length > 0U)
                    ? std::string_view(full_sp.data, full_sp.length)
                    : std::string_view(rule.src_url);
            if (src_sv.empty() || src_sv.starts_with("data:")) continue;
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(src_sv.data(), src_sv.size(), page->url, page->allocator,
                                  &resolved) != GRAVITY_OK) {
                continue;
            }
            if (page->csp == nullptr ||
                gravity_csp_allows_url(page->csp, GRAVITY_CSP_FONT_SRC, resolved)) {
                const GravityStrSpan href = gravity_url_href(resolved);
                if (href.data != nullptr && href.length > 0U) {
                    const GravityCredentialsMode cm =
                        (rule.credentials_mode == static_cast<uint8_t>(GRAVITY_CREDENTIALS_INCLUDE))
                            ? GRAVITY_CREDENTIALS_INCLUDE
                            : GRAVITY_CREDENTIALS_SAME_ORIGIN;
                    font_jobs.push_back(PrefetchJob{
                        std::string(href.data, href.length), GRAVITY_FETCH_MODE_CORS, cm, false});
                }
            }
            gravity_url_destroy(resolved);
        }
        prefetch_subresources_parallel(page, font_jobs);
    }
    for (size_t i = 0U; i < n_ff; ++i) {
        GravityCssFontFaceRule rule{};
        if (!gravity_css_style_tree_font_face_at(page->styles, i, &rule) || !rule.has_src) {
            continue;
        }
        if (!unicode_range_needed(rule.unicode_range)) continue;
        const std::string_view fam_sv(rule.font_family);
        const GravityStrSpan full_sp = gravity_css_style_tree_font_face_src_url(page->styles, i);
        const std::string_view src_sv =
            (full_sp.data != nullptr && full_sp.length > 0U)
                ? std::string_view(full_sp.data, full_sp.length)
                : std::string_view(rule.src_url);
        const std::string_view int_sv(rule.integrity);
        uint16_t w_min = rule.font_weight;
        uint16_t w_max = rule.font_weight;
        (void)gravity_css_style_tree_font_face_weight_range(page->styles, i, &w_min, &w_max);
        std::string key(fam_sv);
        key.push_back('\n');
        key.append(src_sv.substr(0U, std::min<size_t>(src_sv.size(), 256U)));
        key.push_back('\n');
        key.append(std::to_string(src_sv.size()));
        key.push_back('\n');
        key.append(int_sv);
        if (auto cit = page->loaded_font_metric_cache.find(key);
            cit != page->loaded_font_metric_cache.end()) {
            std::string fam_l = page_normalize_family_token(fam_sv);
            bool updated = false;
            for (auto& lm : page->loaded_font_metrics) {
                if (lm.family == fam_l) {
                    lm.ch_ratio = cit->second.first;
                    lm.lh_ratio = cit->second.second;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                page->loaded_font_metrics.push_back(
                    PageLoadedWebFontMetric{std::move(fam_l), cit->second.first, cit->second.second});
            }
            continue;
        }
        if (std::find(page->attempted_font_keys.begin(), page->attempted_font_keys.end(), key) !=
            page->attempted_font_keys.end()) {
            continue;
        }
        page->attempted_font_keys.push_back(key);
        std::vector<uint8_t> font_bytes;
        if (!try_extract_data_uri(src_sv, font_bytes)) {
            if (page->config.transport.execute == nullptr) continue;
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(src_sv.data(), src_sv.size(), page->url, page->allocator,
                                  &resolved) != GRAVITY_OK) {
                continue;
            }
            const bool allowed =
                (page->csp == nullptr ||
                 gravity_csp_allows_url(page->csp, GRAVITY_CSP_FONT_SRC, resolved));
            if (allowed) {
                const GravityStrSpan href = gravity_url_href(resolved);
                const std::string fkey(href.data != nullptr ? href.data : "", href.length);
                const auto fcit = page->subresource_cache.find(fkey);
                if (fcit != page->subresource_cache.end()) {
                    if (fcit->second.ok && !fcit->second.bytes.empty()) {
                        font_bytes = fcit->second.bytes;
                    }
                } else if (!page_subresource_budget_exceeded(page)) {
                    GravityHttpRequest* req = nullptr;
                    if (gravity_net_request_create(GRAVITY_HTTP_GET, href.data, href.length,
                                                   page->allocator, &req) == GRAVITY_OK) {
                        if (page->url != nullptr) {
                            gravity_net_request_set_origin(req, page->url);
                            gravity_net_request_set_referrer_url(req, page->url);
                            gravity_net_request_set_referrer_policy(req, page->referrer_policy);
                        }
                        const GravityCredentialsMode cm =
                            (rule.credentials_mode == static_cast<uint8_t>(GRAVITY_CREDENTIALS_INCLUDE))
                                ? GRAVITY_CREDENTIALS_INCLUDE
                                : GRAVITY_CREDENTIALS_SAME_ORIGIN;
                        gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_CORS, cm);
                        gravity_net_request_set_security_policies(
                            req, nullptr, true,
                            int_sv.empty() ? nullptr : int_sv.data(), int_sv.size());
                        GravityHttpResponse* resp = nullptr;
                        if (gravity_net_fetch(req, &page->config.transport, page->allocator, &resp) ==
                            GRAVITY_OK) {
                            if (gravity_net_response_status(resp) >= GRAVITY_HTTP_STATUS_OK &&
                                gravity_net_response_status(resp) < 300U) {
                                size_t bl = 0U;
                                const uint8_t* bd = gravity_net_response_body(resp, &bl);
                                if (bd != nullptr && bl > 0U) font_bytes.assign(bd, bd + bl);
                            }
                            gravity_net_response_destroy(resp);
                        }
                        gravity_net_request_destroy(req);
                    }
                }
            }
            gravity_url_destroy(resolved);
        }
        if (font_bytes.empty()) continue;
        float out_ch = 0.0F;
        float out_lh = 0.0F;
        if (load_and_register_page_font(
                page, fam_sv, font_bytes.data(), font_bytes.size(),
                rule.font_weight, int_sv, &out_ch, &out_lh, rule.italic,
                std::string_view(rule.unicode_range), w_min, w_max)) {
            page->loaded_font_metric_cache[key] = std::make_pair(out_ch, out_lh);
        }
    }
}

constexpr std::string_view kDeferAttr = "defer";
constexpr std::string_view kAsyncAttr = "async";
constexpr std::string_view kBodySelector = "body";
constexpr std::string_view kDomContentLoadedEvent = "DOMContentLoaded";
constexpr size_t kOwnedBufferInitialCapacity = 64U;
constexpr size_t kOwnedBufferGrowthFactor = 2U;

void run_single_script_node(GravityPage* page,
                            GravityDocument* doc,
                            GravityNodeId sn,
                            const char* inline_text,
                            size_t inline_len,
                            GravityOwnedBuffer* reentrant_write_target) {
    if (page == nullptr || page->scripts == nullptr || doc == nullptr ||
        sn == GRAVITY_NODE_INVALID ||
        gravity_dom_tree_root(doc, sn) != gravity_document_root(doc) ||
        gravity_dom_is_script_started(doc, sn)) {
        return;
    }
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom defer_atom =
        gravity_atom_lookup(atoms, kDeferAttr.data(), kDeferAttr.size()) != GRAVITY_ATOM_INVALID
            ? gravity_atom_lookup(atoms, kDeferAttr.data(), kDeferAttr.size())
            : gravity_atom_intern(atoms, kDeferAttr.data(), kDeferAttr.size());
    const GravityAtom async_atom =
        gravity_atom_lookup(atoms, kAsyncAttr.data(), kAsyncAttr.size()) != GRAVITY_ATOM_INVALID
            ? gravity_atom_lookup(atoms, kAsyncAttr.data(), kAsyncAttr.size())
            : gravity_atom_intern(atoms, kAsyncAttr.data(), kAsyncAttr.size());

    const GravityAtom type_atom =
        gravity_atom_lookup(atoms, "type", 4U) != GRAVITY_ATOM_INVALID
            ? gravity_atom_lookup(atoms, "type", 4U)
            : gravity_atom_intern(atoms, "type", 4U);

    GravityStrSpan sp{};
    const bool is_defer = gravity_dom_element_get_attr(doc, sn, defer_atom, &sp);
    const bool is_async = gravity_dom_element_get_attr(doc, sn, async_atom, &sp);
    GravityStrSpan type_sp{};
    const bool has_type_attr = gravity_dom_element_get_attr(doc, sn, type_atom, &type_sp);
    const bool is_import_map =
        has_type_attr && gravity_str_eq_ascii_ci(type_sp, {"importmap", 9U});
    if (is_import_map) {
        const std::string json_txt = (inline_text != nullptr && inline_len > 0U)
                                         ? std::string(inline_text, inline_len)
                                         : node_text_concat(doc, sn);
        parse_import_map_into_page(page, json_txt);
        gravity_dom_mark_script_started(doc, sn);
        return;
    }
    const bool is_module =
        has_type_attr && gravity_str_eq_ascii_ci(type_sp, {"module", 6U});
    if (has_type_attr && !is_module && type_sp.data != nullptr && type_sp.length > 0U) {
        std::string_view tv(type_sp.data, type_sp.length);
        const size_t semi = tv.find(';');
        if (semi != std::string_view::npos) tv = tv.substr(0U, semi);
        while (!tv.empty() && (tv.front() == ' ' || tv.front() == '\t')) tv.remove_prefix(1U);
        while (!tv.empty() && (tv.back() == ' ' || tv.back() == '\t')) tv.remove_suffix(1U);
        auto eq_ci = [](std::string_view a, std::string_view b) noexcept {
            if (a.size() != b.size()) return false;
            for (size_t i = 0U; i < a.size(); ++i) {
                const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] + 32) : a[i];
                if (ca != b[i]) return false;
            }
            return true;
        };
        const bool is_js_mime =
            tv.empty() || eq_ci(tv, "text/javascript") || eq_ci(tv, "application/javascript") ||
            eq_ci(tv, "text/ecmascript") || eq_ci(tv, "application/ecmascript") ||
            eq_ci(tv, "text/jscript") || eq_ci(tv, "text/x-javascript") ||
            eq_ci(tv, "application/x-javascript") || eq_ci(tv, "text/javascript1.0") ||
            eq_ci(tv, "text/javascript1.2") || eq_ci(tv, "text/javascript1.3") ||
            eq_ci(tv, "text/javascript1.5");
        if (!is_js_mime) {
            /* HTML §4.12.1.1: non-JS data blocks (e.g. application/ld+json, speculationrules, application/json) */
            gravity_dom_mark_script_started(doc, sn);
            return;
        }
    }

    GravityStrSpan src{};
    std::string source_code;
    std::string source_url;
    const bool is_svg_script =
        (gravity_dom_node_namespace(doc, sn) == GRAVITY_NS_SVG);
    bool has_script_url =
        gravity_dom_element_get_attr(doc, sn, GRAVITY_ATOM_ATTR_SRC, &src) &&
        src.length > 0U && src.data != nullptr;
    if (!has_script_url && is_svg_script) {
        const GravityAtom href_atom =
            gravity_atom_intern_ascii_lower(gravity_document_atoms(doc), "href", 4U);
        has_script_url =
            gravity_dom_element_get_attr(doc, sn, href_atom, &src) &&
            src.length > 0U && src.data != nullptr;
    }
    if (has_script_url) {
        const std::string_view src_sv(src.data, src.length);
        std::vector<uint8_t> data_bytes;
        if (src_sv.starts_with("data:") && try_extract_data_uri(src_sv, data_bytes)) {
            source_code.assign(reinterpret_cast<const char*>(data_bytes.data()), data_bytes.size());
            source_url.assign(src_sv.data(), src_sv.size());
        } else if (page->config.transport.execute != nullptr) {
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(src.data, src.length, page->url, page->allocator, &resolved) ==
                GRAVITY_OK) {
                const bool allowed =
                    (page->csp == nullptr ||
                     gravity_csp_allows_url(page->csp, GRAVITY_CSP_SCRIPT_SRC, resolved));
                if (allowed) {
                    const GravityStrSpan href = gravity_url_href(resolved);
                    source_url.assign(href.data, href.length);
                    const auto scit = page->subresource_cache.find(source_url);
                    if (scit != page->subresource_cache.end()) {
                        if (scit->second.ok && !scit->second.bytes.empty()) {
                            source_code.assign(reinterpret_cast<const char*>(scit->second.bytes.data()),
                                               scit->second.bytes.size());
                        }
                    } else if (!page_subresource_budget_exceeded(page)) {
                        GravityHttpRequest* req = nullptr;
                        if (gravity_net_request_create(GRAVITY_HTTP_GET, href.data, href.length,
                                                       page->allocator, &req) == GRAVITY_OK) {
                            if (page->url != nullptr) {
                                gravity_net_request_set_origin(req, page->url);
                                gravity_net_request_set_referrer_url(req, page->url);
                                gravity_net_request_set_referrer_policy(req, page->referrer_policy);
                            }
                            gravity_net_request_set_mode(
                                req, is_module ? GRAVITY_FETCH_MODE_CORS : GRAVITY_FETCH_MODE_NO_CORS,
                                GRAVITY_CREDENTIALS_SAME_ORIGIN);
                            gravity_net_request_set_internal_subresource(req, !is_module);
                            const GravityAtom int_atom = gravity_atom_intern_ascii_lower(
                                gravity_document_atoms(doc), "integrity", 9U);
                            GravityStrSpan int_sp{};
                            (void)gravity_dom_element_get_attr(doc, sn, int_atom, &int_sp);
                            gravity_net_request_set_security_policies(
                                req, nullptr, true, int_sp.data, int_sp.length);
                            GravityHttpResponse* resp = nullptr;
                            if (gravity_net_fetch(req, &page->config.transport, page->allocator, &resp) ==
                                GRAVITY_OK) {
                                const uint16_t hst = gravity_net_response_status(resp);
                                size_t bl = 0U;
                                const uint8_t* bd = gravity_net_response_body(resp, &bl);
                                constexpr uint16_t kHttpStatusRedirectMin = 300U;
                                const bool ok_body =
                                    (hst >= GRAVITY_HTTP_STATUS_OK && hst < kHttpStatusRedirectMin &&
                                     bd != nullptr && bl > 0U);
                                if (ok_body) {
                                    source_code.assign(reinterpret_cast<const char*>(bd), bl);
                                    if (page->subresource_cache.size() < kMaxSubresourceCacheEntries &&
                                        page->subresource_cache_bytes + bl <= kMaxSubresourceCacheBytes) {
                                        page->subresource_cache_bytes += bl;
                                        page->subresource_cache.emplace(
                                            source_url,
                                            PageSubresourceCacheEntry{true, std::vector<uint8_t>(bd, bd + bl)});
                                    }
                                } else if (page->subresource_cache.size() < kMaxSubresourceCacheEntries) {
                                    page->subresource_cache.emplace(
                                        source_url, PageSubresourceCacheEntry{false, {}});
                                }
                                gravity_net_response_destroy(resp);
                            }
                            gravity_net_request_destroy(req);
                        }
                    }
                }
                gravity_url_destroy(resolved);
            }
        }
    } else if (inline_text != nullptr && inline_len > 0U) {
        source_code.assign(inline_text, inline_len);
    } else {
        source_code = node_text_concat(doc, sn);
    }

    if (!has_script_url && source_code.empty()) return;
    gravity_dom_mark_script_started(doc, sn);
    if (source_code.empty()) return;

    if (!is_defer && !is_module) {
        page->script_state.reentrant_write_target = reentrant_write_target;
    }
    if (is_async && reentrant_write_target == nullptr) {
        page->script_state.ignore_destructive_writes += 1;
    }
    const GravityNodeId prev_script = page->script_state.current_script_node;
    page->script_state.current_script_node = sn;
    gravity_script_execute_typed(
        page->scripts, source_code.data(), source_code.size(),
        source_url.empty() ? nullptr : source_url.c_str(), is_defer, is_async, is_module);
    page->script_state.current_script_node = prev_script;
    if (is_async && reentrant_write_target == nullptr &&
        page->script_state.ignore_destructive_writes > 0) {
        page->script_state.ignore_destructive_writes -= 1;
    }
    page->script_state.reentrant_write_target = nullptr;
}

GravityStatus append_owned_buffer_utf8(const GravityAllocator* alloc,
                                       GravityOwnedBuffer* buf,
                                       const char* data,
                                       size_t len) {
    if (buf == nullptr || data == nullptr || len == 0U) return GRAVITY_OK;
    size_t new_len = 0U;
    size_t needed_cap = 0U;
    if (!gravity_checked_add_size(buf->length, len, &new_len) ||
        !gravity_checked_add_size(new_len, 1U, &needed_cap)) {
        return GRAVITY_ERR_OVERFLOW;
    }
    if (needed_cap > buf->capacity) {
        size_t next_cap = buf->capacity == 0U ? kOwnedBufferInitialCapacity : buf->capacity;
        while (next_cap < needed_cap) {
            size_t doubled = 0U;
            if (!gravity_checked_mul_size(next_cap, kOwnedBufferGrowthFactor, &doubled)) {
                next_cap = needed_cap;
                break;
            }
            next_cap = doubled;
        }
        uint8_t* grown = static_cast<uint8_t*>(gravity_realloc_aligned(
            alloc, buf->data, buf->capacity, next_cap, alignof(uint8_t)));
        if (grown == nullptr) return GRAVITY_ERR_OOM;
        buf->data = grown;
        buf->capacity = next_cap;
        buf->allocator = alloc;
    }
    std::memcpy(buf->data + buf->length, data, len);
    buf->length = new_len;
    buf->data[buf->length] = '\0';
    return GRAVITY_OK;
}

GravityPage* find_page_for_document(GravityPage* root, const GravityDocument* doc) {
    if (root == nullptr || doc == nullptr) return nullptr;
    std::vector<GravityPage*> stack;
    stack.push_back(root);
    while (!stack.empty()) {
        GravityPage* p = stack.back();
        stack.pop_back();
        if (p == nullptr) continue;
        if (p->document == doc || p->active_parsing_doc == doc) return p;
        for (const PageSubframeBinding& sb : p->subframes) {
            if (sb.child_page != nullptr) stack.push_back(sb.child_page);
        }
    }
    return nullptr;
}

bool compute_and_serialize_node_style_ex(GravityPage* target,
                                         GravityNodeId node,
                                         const char* pseudo_utf8,
                                         size_t pseudo_len,
                                         char* out_buf,
                                         size_t cap,
                                         size_t* out_len) {
    if (target == nullptr || out_buf == nullptr) return false;
    if (target->parent_page != nullptr && !target->parent_page->is_flushing_layout) {
        GravityPage* ppage = target->parent_page;
        GravityDocument* pdoc = gravity_page_document_mut(ppage);
        const uint32_t pdirty = (pdoc != nullptr)
                                    ? gravity_dom_node_dirty_flags(pdoc, gravity_document_root(pdoc))
                                    : GRAVITY_DIRTY_NONE;
        if (pdoc != nullptr &&
            (ppage->layout == nullptr || ppage->style_needs_layout ||
             (pdirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)) {
            ppage->is_flushing_layout = true;
            if (rebuild_style_and_layout_impl(ppage, false, false) == GRAVITY_OK) {
                gravity_dom_clear_dirty_subtree(pdoc, gravity_document_root(pdoc));
            }
            ppage->is_flushing_layout = false;
            sync_and_render_subframes(ppage);
        }
    }
    GravityDocument* doc = gravity_page_document_mut(target);
    const uint32_t dirty = (doc != nullptr)
                               ? gravity_dom_node_dirty_flags(doc, gravity_document_root(doc))
                               : GRAVITY_DIRTY_NONE;
    const bool resolved_here =
        (!target->is_flushing_layout && doc != nullptr &&
         (target->styles == nullptr || (dirty & GRAVITY_DIRTY_STYLE) != 0U));
    if (resolved_here) {
        target->is_flushing_layout = true;
        std::vector<GravityCssStylesheet*> owned_sh;
        std::vector<const GravityCssStylesheet*> ordered_sh;
        std::vector<GravityNodeId> ordered_sc;
        GravityCssResolveOptions copts{};
        bool styles_recomputed = true;
        if (resolve_page_styles_only(target, owned_sh, ordered_sh, ordered_sc, copts,
                                     &styles_recomputed) == GRAVITY_OK) {
            if (styles_recomputed) {
                target->style_needs_layout = true;
            }
            gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
        }
        for (GravityCssStylesheet* sh : owned_sh) gravity_css_stylesheet_destroy(sh);
        target->is_flushing_layout = false;
    }
    if (target->styles == nullptr) return false;
    const GravityComputedStyle* st = gravity_css_style_for_node(target->styles, node);
    const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(target->styles, node);
    auto needs_used_box_dim = [](GravityCssLength len) noexcept -> bool {
        return len.unit == GRAVITY_LEN_AUTO || len.unit == GRAVITY_LEN_PERCENT ||
               len.unit == GRAVITY_LEN_FIT_CONTENT || len.unit == GRAVITY_LEN_STRETCH ||
               len.unit == GRAVITY_LEN_MIN_CONTENT || len.unit == GRAVITY_LEN_MAX_CONTENT ||
               len.unit == GRAVITY_LEN_CALC;
    };
    const GravityNodeId pnode =
        (doc != nullptr && node != GRAVITY_NODE_INVALID) ? gravity_dom_flat_parent(doc, node) : GRAVITY_NODE_INVALID;
    const GravityComputedStyle* pst =
        (pnode != GRAVITY_NODE_INVALID) ? gravity_css_style_for_node(target->styles, pnode) : nullptr;
    const bool parent_is_layout_override =
        pst != nullptr &&
        (pst->display == GRAVITY_DISPLAY_FLEX || pst->display == GRAVITY_DISPLAY_INLINE_FLEX ||
         pst->display == GRAVITY_DISPLAY_GRID || pst->display == GRAVITY_DISPLAY_INLINE_GRID ||
         pst->display == GRAVITY_DISPLAY_TABLE || pst->display == GRAVITY_DISPLAY_INLINE_TABLE ||
         pst->display == GRAVITY_DISPLAY_TABLE_ROW || pst->display == GRAVITY_DISPLAY_TABLE_ROW_GROUP);
    const bool needs_layout_for_computed =
        st != nullptr &&
        (st->display == GRAVITY_DISPLAY_GRID || st->display == GRAVITY_DISPLAY_INLINE_GRID ||
         st->display == GRAVITY_DISPLAY_TABLE || st->display == GRAVITY_DISPLAY_TABLE_CELL ||
         st->position == GRAVITY_POSITION_STICKY || parent_is_layout_override ||
         (ext != nullptr && ext->calc_size_mask != 0U) ||
         (target->styles != nullptr && gravity_css_has_container_queries(target->styles)) ||
         (st->display != GRAVITY_DISPLAY_INLINE && st->display != GRAVITY_DISPLAY_CONTENTS &&
          (needs_used_box_dim(st->width) || needs_used_box_dim(st->height) ||
           needs_used_box_dim(st->margin.top) || needs_used_box_dim(st->margin.right) ||
           needs_used_box_dim(st->margin.bottom) || needs_used_box_dim(st->margin.left) ||
           needs_used_box_dim(st->padding.top) || needs_used_box_dim(st->padding.right) ||
           needs_used_box_dim(st->padding.bottom) || needs_used_box_dim(st->padding.left))));
    const bool node_connected =
        (doc != nullptr && node != GRAVITY_NODE_INVALID &&
         gravity_dom_tree_root(doc, node) == gravity_document_root(doc));
    if (st != nullptr && st->display != GRAVITY_DISPLAY_NONE && node_connected &&
        !target->is_flushing_layout && doc != nullptr &&
        (target->layout == nullptr ||
         (needs_layout_for_computed &&
          (target->style_needs_layout ||
           (dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)))) {
        target->is_flushing_layout = true;
        const bool can_reuse =
            resolved_here && target->styles != nullptr &&
            !gravity_css_has_container_queries(target->styles);
        if (rebuild_style_and_layout_impl(target, false, can_reuse) == GRAVITY_OK) {
            gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
        }
        target->is_flushing_layout = false;
        /* rebuild_style_and_layout_impl replaces target->styles; re-acquire st to avoid UAF */
        st = (target->styles != nullptr) ? gravity_css_style_for_node(target->styles, node) : nullptr;
    }
    const uint32_t post_dirty = (doc != nullptr)
                                    ? gravity_dom_node_dirty_flags(doc, gravity_document_root(doc))
                                    : GRAVITY_DIRTY_NONE;
    const bool layout_fresh =
        (target->layout != nullptr && !target->style_needs_layout &&
         (post_dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) == 0U);
    const float* r_cols = nullptr;
    size_t r_col_cnt = 0U;
    const float* r_rows = nullptr;
    size_t r_row_cnt = 0U;
    float used_w = 0.0F;
    float used_h = 0.0F;
    bool has_used_w = false;
    bool has_used_h = false;
    float inset_basis_w = 0.0F;
    float inset_basis_h = 0.0F;
    bool has_inset_basis = false;
    float used_margin_trbl[4] = {};
    float used_padding_trbl[4] = {};
    bool has_used_box_edges = false;
    size_t r_col_off = 0U;
    size_t r_col_exp_cnt = 0U;
    size_t r_row_off = 0U;
    size_t r_row_exp_cnt = 0U;
    if (layout_fresh) {
        const GravityBoxId bid = gravity_layout_box_for_node(target->layout, node);
        if (bid != GRAVITY_BOX_INVALID) {
            (void)gravity_layout_grid_resolved_tracks(target->layout, bid, &r_cols, &r_col_cnt,
                                                      &r_rows, &r_row_cnt);
            (void)gravity_layout_grid_resolved_track_bounds(target->layout, bid,
                                                            &r_col_off, &r_col_exp_cnt,
                                                            &r_row_off, &r_row_exp_cnt);
            GravityLayoutBoxView bv{};
            if (gravity_layout_get_box(target->layout, bid, &bv) &&
                bv.style.display != GRAVITY_DISPLAY_NONE &&
                bv.style.display != GRAVITY_DISPLAY_INLINE &&
                bv.style.display != GRAVITY_DISPLAY_CONTENTS) {
                const bool bbx = (bv.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
                used_w = bbx ? bv.border_box.width : bv.content_box.width;
                used_h = bbx ? bv.border_box.height : bv.content_box.height;
                has_used_w = true;
                has_used_h = true;
                used_margin_trbl[0] = bv.margin.top;
                used_margin_trbl[1] = bv.margin.right;
                used_margin_trbl[2] = bv.margin.bottom;
                used_margin_trbl[3] = bv.margin.left;
                used_padding_trbl[0] = bv.padding.top;
                used_padding_trbl[1] = bv.padding.right;
                used_padding_trbl[2] = bv.padding.bottom;
                used_padding_trbl[3] = bv.padding.left;
                has_used_box_edges = true;
            }
            if (st != nullptr && st->position == GRAVITY_POSITION_STICKY) {
                if (gravity_layout_box_sticky_metrics(target->layout, bid, nullptr, nullptr,
                                                      &inset_basis_w, &inset_basis_h)) {
                    has_inset_basis = true;
                }
            } else if (st != nullptr && st->position == GRAVITY_POSITION_ABSOLUTE && doc != nullptr) {
                for (GravityNodeId anc = gravity_dom_flat_parent(doc, node);
                     anc != GRAVITY_NODE_INVALID;
                     anc = gravity_dom_flat_parent(doc, anc)) {
                    const GravityComputedStyle* ast = gravity_css_style_for_node(target->styles, anc);
                    if (ast != nullptr && ast->position != GRAVITY_POSITION_STATIC) {
                        const GravityBoxId abid = gravity_layout_box_for_node(target->layout, anc);
                        GravityLayoutBoxView abv{};
                        if (abid != GRAVITY_BOX_INVALID &&
                            gravity_layout_get_box(target->layout, abid, &abv)) {
                            inset_basis_w = abv.content_box.width + abv.padding.left + abv.padding.right;
                            inset_basis_h = abv.content_box.height + abv.padding.top + abv.padding.bottom;
                            has_inset_basis = true;
                        }
                        break;
                    }
                }
            }
        }
    }
    if (pseudo_utf8 != nullptr && pseudo_len > 0U) {
        return gravity_css_serialize_pseudo_computed_style(
                   target->styles, node, pseudo_utf8, pseudo_len, out_buf, cap, out_len) ==
               GRAVITY_OK;
    }
    return gravity_css_serialize_node_pre_anim_computed_style_with_grid_bounds(
               target->styles, node, r_cols, r_col_cnt, r_rows, r_row_cnt,
               r_col_off, r_col_exp_cnt, r_row_off, r_row_exp_cnt, used_w, used_h,
               has_used_w, has_used_h, inset_basis_w, inset_basis_h, has_inset_basis,
               has_used_box_edges ? used_margin_trbl : nullptr,
               has_used_box_edges ? used_padding_trbl : nullptr,
               out_buf, cap, out_len) ==
           GRAVITY_OK;
}

bool compute_and_serialize_node_style(GravityPage* target,
                                      GravityNodeId node,
                                      char* out_buf,
                                      size_t cap,
                                      size_t* out_len) {
    return compute_and_serialize_node_style_ex(target, node, nullptr, 0U, out_buf, cap, out_len);
}

GravityStatus on_page_script_end(GravityDocument* doc,
                                 GravityNodeId script_elem,
                                 const char* text,
                                 size_t text_len,
                                 GravityOwnedBuffer* out_document_write,
                                 void* user_ctx);
void on_page_element_created(GravityDocument* doc,
                             GravityNodeId elem,
                             const char* tag_utf8,
                             size_t tag_len,
                             void* user_ctx);

bool compute_scroll_client_metrics_impl(GravityPage* page, GravityNodeId node, float out_m[8]) {
    if (out_m == nullptr) return false;
    for (int i = 0; i < 8; ++i) out_m[i] = 0.0F;
    if (page == nullptr) return false;
    GravityDocument* doc =
        (page != nullptr && page->active_parsing_doc != nullptr)
            ? page->active_parsing_doc
            : gravity_page_document_mut(page);
    const uint32_t dirty = (doc != nullptr)
                               ? gravity_dom_node_dirty_flags(doc, gravity_document_root(doc))
                               : GRAVITY_DIRTY_NONE;
    if (!page->is_flushing_layout && doc != nullptr &&
        (page->layout == nullptr || page->style_needs_layout ||
         (dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)) {
        page->is_flushing_layout = true;
        if (rebuild_style_and_layout_impl(page, false) == GRAVITY_OK) {
            gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
        }
        page->is_flushing_layout = false;
    }
    if (page->layout == nullptr) return false;
    const GravityBoxId bid = gravity_layout_box_for_node(page->layout, node);
    GravityLayoutBoxView bv{};
    if (bid == GRAVITY_BOX_INVALID || !gravity_layout_get_box(page->layout, bid, &bv) ||
        bv.style.display == GRAVITY_DISPLAY_NONE) {
        return true;
    }
    const float cl = bv.border.left;
    const float ct = bv.border.top;
    const float pad_x = bv.border_box.x + bv.border.left;
    const float pad_y = bv.border_box.y + bv.border.top;
    const float pad_w = std::max(0.0F, bv.border_box.width - bv.border.left - bv.border.right);
    const float pad_h = std::max(0.0F, bv.border_box.height - bv.border.top - bv.border.bottom);
    float in_min_x = pad_x + pad_w;
    float in_max_r = pad_x;
    float in_min_y = pad_y + pad_h;
    float in_max_b = pad_y;
    float oof_min_x = pad_x + pad_w;
    float oof_max_r = pad_x;
    float oof_min_y = pad_y + pad_h;
    float oof_max_b = pad_y;
    bool any_inflow = false;

    const GravityComputedStyleExt* ex =
        (page->styles != nullptr) ? gravity_css_style_ext_for_node(page->styles, node) : nullptr;
    const GravityCssWritingMode wm = (ex != nullptr) ? ex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const bool vert_wm = (wm != GRAVITY_WM_HORIZONTAL_TB);
    const bool base_x_neg = vert_wm
                                ? (wm == GRAVITY_WM_VERTICAL_RL || wm == GRAVITY_WM_SIDEWAYS_RL)
                                : (bv.style.direction == GRAVITY_DIRECTION_RTL);
    const bool base_y_neg =
        vert_wm ? ((wm == GRAVITY_WM_SIDEWAYS_LR) != (bv.style.direction == GRAVITY_DIRECTION_RTL))
                : false;
    bool x_neg_scroll = base_x_neg;
    bool y_neg_scroll = base_y_neg;
    if (bv.kind == GRAVITY_BOX_FLEX) {
        const bool raw_is_row = (bv.style.flex_direction == GRAVITY_FLEX_ROW ||
                                 bv.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
        const bool raw_is_rev = (bv.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE ||
                                 bv.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE);
        const bool wrap_rev = (bv.style.flex_wrap == GRAVITY_FLEX_WRAP_REVERSE);
        const bool is_row_phys = (vert_wm != raw_is_row);
        x_neg_scroll = is_row_phys ? (base_x_neg != raw_is_rev) : (base_x_neg != wrap_rev);
        y_neg_scroll = is_row_phys ? (base_y_neg != wrap_rev) : (base_y_neg != raw_is_rev);
    }

    struct Affine2D {
        float a = 1.0F;
        float b = 0.0F;
        float c = 0.0F;
        float d = 1.0F;
        float tx = 0.0F;
        float ty = 0.0F;
        bool is_identity = true;
    };
    auto mul_affine = [](const Affine2D& lhs, const Affine2D& rhs) noexcept -> Affine2D {
        if (lhs.is_identity) return rhs;
        if (rhs.is_identity) return lhs;
        Affine2D r{};
        r.a = lhs.a * rhs.a + lhs.c * rhs.b;
        r.b = lhs.b * rhs.a + lhs.d * rhs.b;
        r.c = lhs.a * rhs.c + lhs.c * rhs.d;
        r.d = lhs.b * rhs.c + lhs.d * rhs.d;
        r.tx = lhs.a * rhs.tx + lhs.c * rhs.ty + lhs.tx;
        r.ty = lhs.b * rhs.tx + lhs.d * rhs.ty + lhs.ty;
        r.is_identity = false;
        return r;
    };
    auto local_box_affine = [&](const GravityLayoutBoxView& cbv) noexcept -> Affine2D {
        const GravityComputedStyleExt* cex =
            (page->styles != nullptr && cbv.dom_node != GRAVITY_NODE_INVALID)
                ? gravity_css_style_ext_for_node(page->styles, cbv.dom_node)
                : nullptr;
        const bool has_tf = cbv.style.transform.has_transform;
        const bool has_pct = (cex != nullptr && cex->transform_3d.has_pct_translate);
        const bool has_sc = (cex != nullptr && cex->has_scale);
        const bool has_rot = (cex != nullptr && cex->has_rotate);
        if (!has_tf && !has_pct && !has_sc && !has_rot) return Affine2D{};

        constexpr float kDefaultOriginRatio = 0.5F;
        constexpr float kDegToRad = 0.017453292519943295F;
        const float w = cbv.border_box.width;
        const float h = cbv.border_box.height;
        const float ox = cbv.border_box.x +
                         ((cex != nullptr && cex->has_transform_origin)
                              ? (cex->transform_origin_x_px + w * cex->transform_origin_x_pct)
                              : (w * kDefaultOriginRatio));
        const float oy = cbv.border_box.y +
                         ((cex != nullptr && cex->has_transform_origin)
                              ? (cex->transform_origin_y_px + h * cex->transform_origin_y_pct)
                              : (h * kDefaultOriginRatio));
        Affine2D m{};
        if (has_rot) {
            const float rad = cex->rotate_angle_deg * kDegToRad;
            const float cs = std::cos(rad);
            const float sn = std::sin(rad);
            m = mul_affine(m, Affine2D{cs, sn, -sn, cs, 0.0F, 0.0F, false});
        }
        if (has_sc) {
            m = mul_affine(m, Affine2D{cex->scale_x, 0.0F, 0.0F, cex->scale_y, 0.0F, 0.0F, false});
        }
        if (has_tf) {
            const GravityCssTransform2D& tf = cbv.style.transform;
            m = mul_affine(m, Affine2D{tf.a, tf.b, tf.c, tf.d, tf.tx, tf.ty, false});
        }
        if (has_pct) {
            const float ptx = w * cex->transform_3d.pct_w_col[0] + h * cex->transform_3d.pct_h_col[0];
            const float pty = w * cex->transform_3d.pct_w_col[1] + h * cex->transform_3d.pct_h_col[1];
            m.tx += ptx;
            m.ty += pty;
            m.is_identity = false;
        }
        /* Conjugate around transform-origin (ox, oy): T(ox,oy) * M * T(-ox,-oy). */
        Affine2D out{};
        out.a = m.a;
        out.b = m.b;
        out.c = m.c;
        out.d = m.d;
        out.tx = ox + m.tx - (m.a * ox + m.c * oy);
        out.ty = oy + m.ty - (m.b * ox + m.d * oy);
        out.is_identity = false;
        return out;
    };

    bool any_transformed_desc = false;
    struct ScrollWalkNode {
        GravityBoxId id = GRAVITY_BOX_INVALID;
        bool in_oof_subtree = false;
        Affine2D accum{};
    };
    std::vector<ScrollWalkNode> stk;
    for (GravityBoxId ch = bv.first_child; ch != GRAVITY_BOX_INVALID;) {
        stk.push_back(ScrollWalkNode{ch, false, Affine2D{}});
        GravityLayoutBoxView cbv{};
        if (!gravity_layout_get_box(page->layout, ch, &cbv)) break;
        ch = cbv.next_sibling;
    }
    while (!stk.empty()) {
        const ScrollWalkNode cur = stk.back();
        stk.pop_back();
        GravityLayoutBoxView cbv{};
        if (!gravity_layout_get_box(page->layout, cur.id, &cbv) ||
            cbv.style.display == GRAVITY_DISPLAY_NONE) {
            continue;
        }
        const bool is_oof = cur.in_oof_subtree ||
                            cbv.style.position == GRAVITY_POSITION_ABSOLUTE ||
                            cbv.style.position == GRAVITY_POSITION_FIXED;
        const Affine2D local_m = local_box_affine(cbv);
        const Affine2D total_m = mul_affine(cur.accum, local_m);
        if (!total_m.is_identity) any_transformed_desc = true;

        float bx0 = cbv.border_box.x;
        float bx1 = cbv.border_box.x + cbv.border_box.width;
        float by0 = cbv.border_box.y;
        float by1 = cbv.border_box.y + cbv.border_box.height;
        if (!total_m.is_identity) {
            const float xs[2] = {bx0, bx1};
            const float ys[2] = {by0, by1};
            bx0 = 1.0e30F;
            bx1 = -1.0e30F;
            by0 = 1.0e30F;
            by1 = -1.0e30F;
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    const float px = total_m.a * xs[ix] + total_m.c * ys[iy] + total_m.tx;
                    const float py = total_m.b * xs[ix] + total_m.d * ys[iy] + total_m.ty;
                    bx0 = std::min(bx0, px);
                    bx1 = std::max(bx1, px);
                    by0 = std::min(by0, py);
                    by1 = std::max(by1, py);
                }
            }
        }
        /* CSS Overflow 3 §2.2: exclude boxes wholly inside the unreachable overflow region. */
        constexpr float kReachEps = 1.0e-3F;
        const bool unreachable_x =
            x_neg_scroll ? (bx0 >= pad_x + pad_w - kReachEps) : (bx1 <= pad_x + kReachEps);
        const bool unreachable_y =
            y_neg_scroll ? (by0 >= pad_y + pad_h - kReachEps) : (by1 <= pad_y + kReachEps);
        const bool box_in_unreachable =
            (!total_m.is_identity) && (unreachable_x || unreachable_y);
        if (!box_in_unreachable) {
            if (is_oof) {
                oof_min_x = std::min(oof_min_x, bx0);
                oof_max_r = std::max(oof_max_r, bx1);
                oof_min_y = std::min(oof_min_y, by0);
                oof_max_b = std::max(oof_max_b, by1);
            } else {
                any_inflow = true;
                in_min_x = std::min(in_min_x, bx0);
                in_max_r = std::max(in_max_r, bx1);
                in_min_y = std::min(in_min_y, by0);
                in_max_b = std::max(in_max_b, by1);
            }
        }
        /* CSS Overflow 3 §2.2: a child that clips its own overflow does not expose its
           internal scrollable overflow to an ancestor scroll container. */
        const bool child_clips_overflow =
            (cbv.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
             cbv.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
        if (!child_clips_overflow) {
            for (GravityBoxId ch = cbv.first_child; ch != GRAVITY_BOX_INVALID;) {
                stk.push_back(ScrollWalkNode{ch, is_oof, total_m});
                GravityLayoutBoxView gbv{};
                if (!gravity_layout_get_box(page->layout, ch, &gbv)) break;
                ch = gbv.next_sibling;
            }
        }
    }
    const float trail_r = any_inflow ? (in_max_r + bv.padding.right) : pad_x;
    const float trail_l = any_inflow ? (in_min_x - bv.padding.left) : (pad_x + pad_w);
    const float trail_b = any_inflow ? (in_max_b + bv.padding.bottom) : pad_y;
    const float trail_t = any_inflow ? (in_min_y - bv.padding.top) : (pad_y + pad_h);
    float sw = std::max(pad_w, x_neg_scroll ? (pad_x + pad_w - std::min(trail_l, oof_min_x))
                                            : (std::max(trail_r, oof_max_r) - pad_x));
    float sh = std::max(pad_h, y_neg_scroll ? (pad_y + pad_h - std::min(trail_t, oof_min_y))
                                            : (std::max(trail_b, oof_max_b) - pad_y));
    float raw_sw = 0.0F, raw_sh = 0.0F;
    const bool gl_rtl_scroll = (ex != nullptr && ex->is_grid_lanes && bv.kind == GRAVITY_BOX_GRID);
    if (!any_transformed_desc && gravity_layout_box_scroll_size(page->layout, bid, &raw_sw, &raw_sh)) {
        if ((!x_neg_scroll || gl_rtl_scroll) && bv.kind != GRAVITY_BOX_FLEX) {
            sw = std::max(sw, raw_sw + bv.padding.left + bv.padding.right);
        }
        if ((!y_neg_scroll || gl_rtl_scroll) && bv.kind != GRAVITY_BOX_FLEX) {
            sh = std::max(sh, raw_sh + bv.padding.top + bv.padding.bottom);
        }
    }
    float cw_res = pad_w;
    float ch_res = pad_h;
    float sb_w = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
    float sb_h = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
    const bool has_custom_sb =
        gravity_css_style_tree_custom_scrollbar_size(page->styles, &sb_w, &sb_h);
    if (!has_custom_sb) {
        sb_w = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
        sb_h = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
    }
    if (node == gravity_document_element(doc)) {
        cw_res = static_cast<float>(page->config.viewport_width);
        ch_res = static_cast<float>(page->config.viewport_height);
        if (bv.style.overflow_y == GRAVITY_OVERFLOW_SCROLL) cw_res = std::max(0.0F, cw_res - sb_w);
        if (bv.style.overflow_x == GRAVITY_OVERFLOW_SCROLL) ch_res = std::max(0.0F, ch_res - sb_h);
    } else if (page->config.enable_scrollbar_chrome || has_custom_sb) {
        constexpr float kSbOverflowEps = 0.5F;
        const bool has_v_sb =
            (bv.style.overflow_y == GRAVITY_OVERFLOW_SCROLL) ||
            (bv.style.overflow_y == GRAVITY_OVERFLOW_AUTO && sh > pad_h + kSbOverflowEps);
        const bool has_h_sb =
            (bv.style.overflow_x == GRAVITY_OVERFLOW_SCROLL) ||
            (bv.style.overflow_x == GRAVITY_OVERFLOW_AUTO && sw > pad_w + kSbOverflowEps);
        if (has_v_sb) cw_res = std::max(0.0F, cw_res - sb_w);
        if (has_h_sb) ch_res = std::max(0.0F, ch_res - sb_h);
    }
    out_m[0] = std::round(cl);
    out_m[1] = std::round(ct);
    out_m[2] = std::round(cw_res);
    out_m[3] = std::round(ch_res);
    out_m[4] = std::round(sw);
    out_m[5] = std::round(sh);
    return true;
}

void ensure_root_and_subframes_synced(GravityPage* root_page) {
    if (root_page == nullptr) return;
    GravityDocument* doc = gravity_page_document_mut(root_page);
    const uint32_t dirty = (doc != nullptr)
                               ? gravity_dom_node_dirty_flags(doc, gravity_document_root(doc))
                               : GRAVITY_DIRTY_NONE;
    if (!root_page->is_flushing_layout && doc != nullptr &&
        (root_page->layout == nullptr || root_page->style_needs_layout ||
         (dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)) {
        root_page->is_flushing_layout = true;
        if (rebuild_style_and_layout_impl(root_page, false) == GRAVITY_OK) {
            gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
        }
        root_page->is_flushing_layout = false;
    }
    if (!root_page->subframes.empty()) {
        sync_and_render_subframes(root_page);
    }
}

bool compute_page_node_rect_f64(GravityPage* target, GravityNodeId node, double out_xywh[4]) {
    if (target == nullptr || out_xywh == nullptr) return false;
    GravityDocument* doc =
        (target->active_parsing_doc != nullptr)
            ? target->active_parsing_doc
            : gravity_page_document_mut(target);
    const uint32_t dirty = (doc != nullptr)
                               ? gravity_dom_node_dirty_flags(doc, gravity_document_root(doc))
                               : GRAVITY_DIRTY_NONE;
    if (!target->is_flushing_layout && doc != nullptr &&
        (target->layout == nullptr || target->style_needs_layout ||
         (dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)) {
        target->is_flushing_layout = true;
        if (rebuild_style_and_layout_impl(target, false) == GRAVITY_OK) {
            gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
        }
        target->is_flushing_layout = false;
    }
    if (target->layout == nullptr) return false;
    const GravityBoxId bid = gravity_layout_box_for_node(target->layout, node);
    GravityLayoutBoxView bv{};
    if (bid == GRAVITY_BOX_INVALID || !gravity_layout_get_box(target->layout, bid, &bv)) {
        return false;
    }
    double sx = 0.0;
    double sy = 0.0;
    if (bv.style.position != GRAVITY_POSITION_FIXED) {
        sx += static_cast<double>(target->scroll_x_px);
        sy += static_cast<double>(target->scroll_y_px);
        if (!target->container_scrolls.empty()) {
            for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
                 anc != GRAVITY_NODE_INVALID;
                 anc = gravity_dom_node_parent(doc, anc)) {
                for (const auto& ce : target->container_scrolls) {
                    if (ce.scroll_container == anc) {
                        sx += static_cast<double>(ce.scroll_x_px);
                        sy += static_cast<double>(ce.scroll_y_px);
                        break;
                    }
                }
            }
        }
    }
    static constexpr float kOriginHalf = 0.5F;
    static constexpr float kWMinEps = 1e-6F;
    static constexpr float kDegToRad = 3.14159265358979323846F / 180.0F;
    GravityRect io_rect = bv.border_box;
    float cx[4]{io_rect.x, io_rect.x + io_rect.width, io_rect.x + io_rect.width, io_rect.x};
    float cy[4]{io_rect.y, io_rect.y, io_rect.y + io_rect.height, io_rect.y + io_rect.height};
    bool any_xf = false;
    GravityLayoutBoxView av{};
    for (GravityBoxId anc = bid;
         anc != GRAVITY_BOX_INVALID && gravity_layout_get_box(target->layout, anc, &av);
         anc = av.parent) {
        const GravityComputedStyleExt* aex = gravity_layout_box_style_ext(target->layout, anc);
        const bool has_tf = av.style.transform.has_transform ||
                            (aex != nullptr &&
                             (aex->transform_3d.has_3d || aex->transform_3d.has_pct_translate));
        const bool has_sc = (aex != nullptr && aex->has_scale);
        const bool has_rot = (aex != nullptr && aex->has_rotate);
        if (!has_tf && !has_sc && !has_rot) continue;
        any_xf = true;
        const float ox = av.border_box.x + av.border_box.width * kOriginHalf;
        const float oy = av.border_box.y + av.border_box.height * kOriginHalf;
        const float bw = av.border_box.width;
        const float bh = av.border_box.height;
        for (int k = 0; k < 4; ++k) {
            float dx = cx[k] - ox;
            float dy = cy[k] - oy;
            if (has_tf) {
                if (aex != nullptr) {
                    const float* m = aex->transform_3d.m;
                    const float pw_x = aex->transform_3d.has_pct_translate
                                           ? (bw * aex->transform_3d.pct_w_col[0] +
                                              bh * aex->transform_3d.pct_h_col[0])
                                           : 0.0F;
                    const float pw_y = aex->transform_3d.has_pct_translate
                                           ? (bw * aex->transform_3d.pct_w_col[1] +
                                              bh * aex->transform_3d.pct_h_col[1])
                                           : 0.0F;
                    const float pw_w = aex->transform_3d.has_pct_translate
                                           ? (bw * aex->transform_3d.pct_w_col[3] +
                                              bh * aex->transform_3d.pct_h_col[3])
                                           : 0.0F;
                    const float denom = m[12] * dx + m[13] * dy + m[15] + pw_w;
                    const float w_div = (std::fabs(denom) > kWMinEps) ? denom : kWMinEps;
                    const float nx = (m[0] * dx + m[1] * dy + m[3] + pw_x) / w_div;
                    const float ny = (m[4] * dx + m[5] * dy + m[7] + pw_y) / w_div;
                    dx = nx;
                    dy = ny;
                } else {
                    const GravityCssTransform2D& xf = av.style.transform;
                    const float nx = xf.tx + xf.a * dx + xf.c * dy;
                    const float ny = xf.ty + xf.b * dx + xf.d * dy;
                    dx = nx;
                    dy = ny;
                }
            }
            if (has_sc) {
                dx *= aex->scale_x;
                dy *= aex->scale_y;
            }
            if (has_rot) {
                const float rad = aex->rotate_angle_deg * kDegToRad;
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                const float rx = dx * cs - dy * sn;
                const float ry = dx * sn + dy * cs;
                dx = rx;
                dy = ry;
            }
            cx[k] = ox + dx;
            cy[k] = oy + dy;
        }
    }
    if (any_xf) {
        float min_x = cx[0], max_x = cx[0], min_y = cy[0], max_y = cy[0];
        for (int k = 1; k < 4; ++k) {
            min_x = std::min(min_x, cx[k]);
            max_x = std::max(max_x, cx[k]);
            min_y = std::min(min_y, cy[k]);
            max_y = std::max(max_y, cy[k]);
        }
        io_rect = GravityRect{min_x, min_y, std::max(0.0F, max_x - min_x),
                              std::max(0.0F, max_y - min_y)};
    }
    double precise_h = static_cast<double>(io_rect.height);
    if (!any_xf) (void)gravity_layout_get_precise_height(target->layout, bid, &precise_h);
    out_xywh[0] = static_cast<double>(io_rect.x) - sx;
    out_xywh[1] = static_cast<double>(io_rect.y) - sy;
    out_xywh[2] = static_cast<double>(io_rect.width);
    out_xywh[3] = precise_h;
    return true;
}

GravityReferrerPolicy compute_effective_referrer_policy(const GravityPage* page) {
    if (page == nullptr) return GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    GravityReferrerPolicy eff = page->referrer_policy;
    const GravityDocument* rdoc =
        page->active_parsing_doc != nullptr ? page->active_parsing_doc : page->document;
    if (rdoc == nullptr) return eff;
    std::vector<GravityNodeId> mstk{gravity_document_root(rdoc)};
    while (!mstk.empty()) {
        const GravityNodeId mn = mstk.back();
        mstk.pop_back();
        if (gravity_dom_node_kind(rdoc, mn) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_namespace(rdoc, mn) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(rdoc, mn) == GRAVITY_ATOM_META &&
            !gravity_dom_is_post_insert_deferred(rdoc, mn)) {
            GravityStrSpan nm{}, ct{};
            if (gravity_dom_element_get_attr(rdoc, mn, GRAVITY_ATOM_ATTR_NAME, &nm) &&
                gravity_str_eq_ascii_ci(nm, {"referrer", 8U}) &&
                gravity_dom_element_get_attr(rdoc, mn, GRAVITY_ATOM_ATTR_CONTENT, &ct) &&
                ct.data != nullptr) {
                eff = gravity_net_referrer_policy_from_header(ct.data, ct.length);
            }
        }
        std::vector<GravityNodeId> mk;
        for (GravityNodeId c = gravity_dom_node_first_child(rdoc, mn);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(rdoc, c)) {
            mk.push_back(c);
        }
        for (size_t i = mk.size(); i > 0U; --i) mstk.push_back(mk[i - 1U]);
    }
    return eff;
}

void apply_scroll_snap_target(GravityPage* page,
                            GravityNodeId scroller_node,
                            float view_w,
                            float view_h,
                            float max_x,
                            float max_y,
                            float* io_x,
                            float* io_y) {
    constexpr float kScrollSnapProximityThresholdPx = 100.0F;
    constexpr float kHalfDivisor = 2.0F;
    if (page == nullptr || page->styles == nullptr || page->layout == nullptr ||
        io_x == nullptr || io_y == nullptr || scroller_node == GRAVITY_NODE_INVALID) {
        return;
    }
    const GravityComputedStyleExt* sc_ext =
        gravity_css_style_ext_for_node(page->styles, scroller_node);
    if (sc_ext == nullptr || sc_ext->scroll_snap_axis == GRAVITY_SCROLL_SNAP_AXIS_NONE) return;
    const GravityBoxId sc_box = gravity_layout_box_for_node(page->layout, scroller_node);
    GravityLayoutBoxView sbv{};
    if (sc_box == GRAVITY_BOX_INVALID || !gravity_layout_get_box(page->layout, sc_box, &sbv)) return;

    const float pad_x = sbv.border_box.x + sbv.border.left;
    const float pad_y = sbv.border_box.y + sbv.border.top;
    const bool snap_x = (sc_ext->scroll_snap_axis & GRAVITY_SCROLL_SNAP_AXIS_X) != 0U;
    const bool snap_y = (sc_ext->scroll_snap_axis & GRAVITY_SCROLL_SNAP_AXIS_Y) != 0U;
    const bool mandatory =
        sc_ext->scroll_snap_strictness == static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_STRICT_MANDATORY);

    bool has_best_x = false;
    bool has_best_y = false;
    float best_x = *io_x;
    float best_y = *io_y;
    float best_dx = std::numeric_limits<float>::infinity();
    float best_dy = std::numeric_limits<float>::infinity();

    std::vector<GravityBoxId> stk;
    for (GravityBoxId ch = sbv.first_child; ch != GRAVITY_BOX_INVALID;) {
        stk.push_back(ch);
        GravityLayoutBoxView cbv{};
        if (!gravity_layout_get_box(page->layout, ch, &cbv)) break;
        ch = cbv.next_sibling;
    }
    while (!stk.empty()) {
        const GravityBoxId cur = stk.back();
        stk.pop_back();
        GravityLayoutBoxView cbv{};
        if (!gravity_layout_get_box(page->layout, cur, &cbv) ||
            cbv.style.display == GRAVITY_DISPLAY_NONE) {
            continue;
        }
        if (cbv.dom_node != GRAVITY_NODE_INVALID) {
            const GravityComputedStyleExt* cex =
                gravity_css_style_ext_for_node(page->styles, cbv.dom_node);
            if (cex != nullptr) {
                auto snap_axis = [&](uint8_t align, float pos, float sz, float pad_o,
                                     float view_s, float max_s, float cur_t,
                                     bool& has_best, float& best_v, float& best_d) {
                    if (align == static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_NONE)) return;
                    float cand = 0.0F;
                    if (align == static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_START)) {
                        cand = pos - pad_o;
                    } else if (align == static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_CENTER)) {
                        cand = (pos + sz / kHalfDivisor) - (pad_o + view_s / kHalfDivisor);
                    } else {
                        cand = (pos + sz) - (pad_o + view_s);
                    }
                    cand = std::min(max_s, std::max(0.0F, cand));
                    const float d = std::fabs(cand - cur_t);
                    if (!has_best || d < best_d) {
                        has_best = true;
                        best_v = cand;
                        best_d = d;
                    }
                };
                if (snap_x) {
                    snap_axis(cex->scroll_snap_align_x, cbv.border_box.x, cbv.border_box.width,
                              pad_x, view_w, max_x, *io_x, has_best_x, best_x, best_dx);
                }
                if (snap_y) {
                    snap_axis(cex->scroll_snap_align_y, cbv.border_box.y, cbv.border_box.height,
                              pad_y, view_h, max_y, *io_y, has_best_y, best_y, best_dy);
                }
            }
        }
        for (GravityBoxId ch = cbv.first_child; ch != GRAVITY_BOX_INVALID;) {
            stk.push_back(ch);
            GravityLayoutBoxView gbv{};
            if (!gravity_layout_get_box(page->layout, ch, &gbv)) break;
            ch = gbv.next_sibling;
        }
    }
    if (snap_x && has_best_x && (mandatory || best_dx <= kScrollSnapProximityThresholdPx)) {
        *io_x = best_x;
    }
    if (snap_y && has_best_y && (mandatory || best_dy <= kScrollSnapProximityThresholdPx)) {
        *io_y = best_y;
    }
}

bool scroll_node_unshifted_into_view(GravityPage* pg,
                                     GravityNodeId node,
                                     bool align_top) noexcept {
    if (pg == nullptr || node == GRAVITY_NODE_INVALID) return false;
    GravityDocument* doc = gravity_page_document_mut(pg);
    if (doc == nullptr) return false;
    const uint32_t dirty = gravity_dom_node_dirty_flags(doc, gravity_document_root(doc));
    if (!pg->is_flushing_layout &&
        (pg->layout == nullptr || pg->style_needs_layout ||
         (dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)) {
        pg->is_flushing_layout = true;
        if (rebuild_style_and_layout_impl(pg, false) == GRAVITY_OK) {
            gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
        }
        pg->is_flushing_layout = false;
    }
    if (pg->layout == nullptr) return false;
    const GravityBoxId bid = gravity_layout_box_for_node(pg->layout, node);
    GravityLayoutBoxView bv{};
    if (bid == GRAVITY_BOX_INVALID || !gravity_layout_get_box(pg->layout, bid, &bv) ||
        bv.style.display == GRAVITY_DISPLAY_NONE) {
        return false;
    }
    float sdx = 0.0F;
    float sdy = 0.0F;
    (void)gravity_layout_box_sticky_metrics(pg->layout, bid, &sdx, &sdy, nullptr, nullptr);
    const float uy = bv.border_box.y - sdy;
    const float uh = bv.border_box.height;
    const float ux = bv.border_box.x - sdx;
    const float uw = bv.border_box.width;
    const float vpw = static_cast<float>(pg->config.viewport_width);
    const float vph = static_cast<float>(pg->config.viewport_height);
    float max_sx = std::numeric_limits<float>::infinity();
    float max_sy = std::numeric_limits<float>::infinity();
    const GravityNodeId doc_elem = gravity_document_element(doc);
    float metrics[8]{};
    if (doc_elem != GRAVITY_NODE_INVALID &&
        compute_scroll_client_metrics_impl(pg, doc_elem, metrics)) {
        max_sx = std::max(0.0F, metrics[4] - vpw);
        max_sy = std::max(0.0F, metrics[5] - vph);
    }
    if (align_top) {
        const float nx = std::min(max_sx, std::max(0.0F, ux));
        const float ny = std::min(max_sy, std::max(0.0F, uy));
        if (nx != pg->scroll_x_px || ny != pg->scroll_y_px) {
            pg->scroll_x_px = nx;
            pg->scroll_y_px = ny;
            gravity_dom_mark_dirty(doc, gravity_document_root(doc), GRAVITY_DIRTY_LAYOUT);
        }
        return true;
    }
    const float cur_x = pg->scroll_x_px;
    const float cur_y = pg->scroll_y_px;
    float new_x = cur_x;
    float new_y = cur_y;
    static constexpr float kCenterHalf = 0.5F;
    if (uy < cur_y || uy + uh > cur_y + vph) {
        new_y = std::min(max_sy, std::max(0.0F, (uy + uh * kCenterHalf) - vph * kCenterHalf));
    }
    if (ux < cur_x || ux + uw > cur_x + vpw) {
        new_x = std::min(max_sx, std::max(0.0F, (ux + uw * kCenterHalf) - vpw * kCenterHalf));
    }
    if (new_x != cur_x || new_y != cur_y) {
        pg->scroll_x_px = new_x;
        pg->scroll_y_px = new_y;
        gravity_dom_mark_dirty(doc, gravity_document_root(doc), GRAVITY_DIRTY_LAYOUT);
    }
    return true;
}

void ensure_page_script_coordinator(GravityPage* page) {
    if (page == nullptr || !page->config.enable_scripting ||
        page->config.script_port.create_vm == nullptr || page->scripts != nullptr) {
        return;
    }
    page->script_state.page = page;
    page->script_state.reentrant_write_target = nullptr;
    page->script_state.post_parse_document_write.clear();
    page->script_state.handled_scripts.clear();
    page->script_state.ignore_destructive_writes = 0;
    page->script_state.document_open_active = false;
    page->script_state.open_stream_html.clear();

    GravityScriptHostCallbacks host{};
    host.host_ctx = &page->script_state;
    host.document_open = [](void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GRAVITY_ERR_INVALID_ARG;
        if (hs->ignore_destructive_writes > 0) return GRAVITY_OK;
        hs->document_open_active = true;
        hs->open_stream_html.clear();
        hs->post_parse_document_write.clear();
        if (hs->page->document != nullptr) {
            const GravityNodeId root = gravity_document_root(hs->page->document);
            while (true) {
                const GravityNodeId ch = gravity_dom_node_first_child(hs->page->document, root);
                if (ch == GRAVITY_NODE_INVALID) break;
                gravity_dom_remove_child(hs->page->document, ch);
            }
        }
        return GRAVITY_OK;
    };
    host.document_write = [](const char* html, size_t len, void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || html == nullptr || len == 0U) return GRAVITY_OK;
        if (hs->ignore_destructive_writes > 0) return GRAVITY_OK;
        if (hs->reentrant_write_target != nullptr && hs->page != nullptr) {
            return append_owned_buffer_utf8(
                hs->page->allocator, hs->reentrant_write_target, html, len);
        }
        if (hs->document_open_active) {
            hs->open_stream_html.append(html, len);
            return GRAVITY_OK;
        }
        hs->post_parse_document_write.append(html, len);
        return GRAVITY_OK;
    };
    host.document_close = [](void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || !hs->document_open_active) return GRAVITY_OK;
        hs->document_open_active = false;
        GravityHtmlParseOptions hopts = gravity_html_default_options();
        hopts.allocator = hs->page->allocator;
        hopts.scripting_enabled = hs->page->config.enable_scripting;
        GravityDocument* next_doc = nullptr;
        const GravityStatus pst = gravity_html_parse_utf8(
            hs->open_stream_html.data(), hs->open_stream_html.size(), &hopts, &next_doc);
        hs->open_stream_html.clear();
        if (pst != GRAVITY_OK) return pst;
        if (hs->page->document != nullptr) {
            gravity_document_destroy(hs->page->document);
        }
        hs->page->document = next_doc;
        return gravity_page_invalidate_and_relayout(hs->page);
    };
    host.query_selector = [](const char* sel, size_t len, void* ctx) -> GravityNodeId {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        return (hs != nullptr && hs->page != nullptr)
                   ? gravity_page_query_selector(hs->page, sel, len)
                   : GRAVITY_NODE_INVALID;
    };
    host.get_document = [](void* ctx) -> GravityDocument* {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return nullptr;
        return hs->page->active_parsing_doc != nullptr ? hs->page->active_parsing_doc
                                                        : hs->page->document;
    };
    host.fetch_url = [](const char* url_utf8,
                        size_t url_len,
                        const char* method_utf8,
                        size_t method_len,
                        const uint8_t* body,
                        size_t body_len,
                        uint16_t* out_status,
                        const GravityAllocator* alloc,
                        GravityOwnedBuffer* out_body,
                        void* ctx) -> GravityStatus {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || url_utf8 == nullptr || url_len == 0U ||
            out_body == nullptr) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        if (hs->page->config.transport.execute == nullptr) {
            return GRAVITY_ERR_INVALID_STATE;
        }
        GravityUrl* resolved = nullptr;
        GravityStatus st =
            gravity_url_parse(url_utf8, url_len, hs->page->url, hs->page->allocator, &resolved);
        if (st != GRAVITY_OK) return st;

        constexpr std::string_view kMediaRangeProbeMethod = "\x1F" "MEDIA-SNIFF";
        constexpr std::string_view kMediaRangeHeaderName = "Range";
        constexpr std::string_view kMediaRangeHeaderVal = "bytes=0-65535";
        GravityHttpMethod method = GRAVITY_HTTP_GET;
        bool is_media_range_probe = false;
        if (method_utf8 != nullptr && method_len > 0U) {
            const std::string_view ms(method_utf8, method_len);
            if (ms == kMediaRangeProbeMethod) {
                method = GRAVITY_HTTP_GET;
                is_media_range_probe = true;
            } else {
                /* RFC 9110 §5.6.2: reject control characters / non-token bytes in JS-supplied methods. */
                for (const char ch : ms) {
                    const unsigned char u = static_cast<unsigned char>(ch);
                    const bool alnum = (u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') ||
                                       (u >= 'a' && u <= 'z');
                    const bool tchar_punct =
                        (u == '!' || u == '#' || u == '$' || u == '%' || u == '&' || u == '\'' ||
                         u == '*' || u == '+' || u == '-' || u == '.' || u == '^' || u == '_' ||
                         u == '`' || u == '|' || u == '~');
                    if (!alnum && !tchar_punct) {
                        gravity_url_destroy(resolved);
                        return GRAVITY_ERR_INVALID_ARG;
                    }
                }
                if (ms == "POST" || ms == "post") method = GRAVITY_HTTP_POST;
                else if (ms == "PUT" || ms == "put") method = GRAVITY_HTTP_PUT;
                else if (ms == "DELETE" || ms == "delete") method = GRAVITY_HTTP_DELETE;
                else if (ms == "HEAD" || ms == "head") method = GRAVITY_HTTP_HEAD;
                else if (ms == "OPTIONS" || ms == "options") method = GRAVITY_HTTP_OPTIONS;
                else if (ms == "PATCH" || ms == "patch") method = GRAVITY_HTTP_PATCH;
            }
        }

        /* CSP3 §6.1: media-src falls back to default-src when no separate media-src directive exists. */
        const GravityCspDirectiveKind csp_dir =
            is_media_range_probe ? GRAVITY_CSP_DEFAULT_SRC : GRAVITY_CSP_CONNECT_SRC;
        if (hs->page->csp != nullptr &&
            !gravity_csp_allows_url(hs->page->csp, csp_dir, resolved)) {
            gravity_url_destroy(resolved);
            return GRAVITY_ERR_SECURITY_BLOCKED;
        }

        const GravityStrSpan href = gravity_url_href(resolved);
        const std::string href_copy(href.data != nullptr ? href.data : "", href.length);
        GravityHttpRequest* req = nullptr;
        st = gravity_net_request_create(method, href_copy.data(), href_copy.size(), hs->page->allocator, &req);
        gravity_url_destroy(resolved);
        if (st != GRAVITY_OK) return st;

        if (is_media_range_probe) {
            /* RFC 9110 §14.2 / HTML §4.8.11.5: bounded range sniff for media container detection
               without triggering a CORS preflight or downloading multi-MB streams. */
            if (hs->page->url != nullptr) {
                const GravityReferrerPolicy eff_ref_policy =
                    compute_effective_referrer_policy(hs->page);
                gravity_net_request_set_origin(req, hs->page->url);
                gravity_net_request_set_referrer_url(req, hs->page->url);
                gravity_net_request_set_referrer_policy(req, eff_ref_policy);
            }
            gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_NO_CORS,
                                         GRAVITY_CREDENTIALS_SAME_ORIGIN);
            gravity_net_request_set_internal_subresource(req, true);
            gravity_net_request_set_security_policies(req, nullptr, true, nullptr, 0U);
            (void)gravity_net_request_set_header(
                req, kMediaRangeHeaderName.data(), kMediaRangeHeaderName.size(),
                kMediaRangeHeaderVal.data(), kMediaRangeHeaderVal.size());
        } else if (hs->page->url != nullptr) {
            const GravityReferrerPolicy eff_ref_policy =
                compute_effective_referrer_policy(hs->page);
            gravity_net_request_set_origin(req, hs->page->url);
            gravity_net_request_set_referrer_url(req, hs->page->url);
            gravity_net_request_set_referrer_policy(req, eff_ref_policy);
            gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_CORS,
                                         GRAVITY_CREDENTIALS_SAME_ORIGIN);
            gravity_net_request_set_security_policies(req, nullptr, true, nullptr, 0U);
        }
        if (body != nullptr && body_len > 0U) {
            (void)gravity_net_request_set_body(
                req, reinterpret_cast<const uint8_t*>(body), body_len);
        }

        GravityHttpResponse* resp = nullptr;
        st = page_subresource_budget_exceeded(hs->page)
                 ? GRAVITY_ERR_IO
                 : gravity_net_fetch(req, &hs->page->config.transport, hs->page->allocator, &resp);
        gravity_net_request_destroy(req);
        if (st != GRAVITY_OK) return st;

        if (out_status != nullptr) {
            *out_status = gravity_net_response_status(resp);
        }
        size_t rlen = 0U;
        const uint8_t* rbytes = gravity_net_response_body(resp, &rlen);
        const GravityAllocator* dst_alloc =
            alloc != nullptr ? alloc : hs->page->allocator;
        std::memset(out_body, 0, sizeof(*out_body));
        const GravityStatus ast = append_owned_buffer_utf8(
            dst_alloc, out_body, reinterpret_cast<const char*>(rbytes), rlen);
        gravity_net_response_destroy(resp);
        return ast;
    };
    host.invalidate_layout = [](void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GRAVITY_ERR_INVALID_ARG;
        GravityDocument* doc =
            (hs->page->active_parsing_doc != nullptr)
                ? hs->page->active_parsing_doc
                : gravity_page_document_mut(hs->page);
        if (doc == nullptr) return GRAVITY_OK;
        const GravityNodeId root = gravity_document_root(doc);
        const uint32_t dirty = gravity_dom_node_dirty_flags(doc, root);
        if ((dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) == 0U &&
            !hs->page->style_needs_layout &&
            hs->page->styles != nullptr && hs->page->layout != nullptr) {
            return GRAVITY_OK;
        }
        /* JS style/layout reads (offsetWidth, getComputedStyle, etc.) only require fresh style
           and layout geometry — defer display list & software rasterization until paint, and clear
           DOM dirty bits so consecutive layout reads do not redundantly rebuild the entire tree. */
        const GravityStatus rst = rebuild_style_and_layout_impl(hs->page, false);
        if (rst == GRAVITY_OK) {
            gravity_dom_clear_dirty_subtree(doc, root);
        }
        return rst;
    };
    host.now_ms = [](void* ctx) -> uint64_t {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        return (hs != nullptr && hs->page != nullptr) ? current_clock_ms(hs->page) : 0ULL;
    };
    host.set_timer = [](uint64_t delay_ms, bool repeat, uint32_t cb_id, void* ctx) -> uint32_t {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr ||
            hs->page->timers.size() >= static_cast<size_t>(GRAVITY_EVENT_LOOP_MAX_TIMERS)) {
            return 0U;
        }
        const uint32_t id = hs->page->next_timer_id++;
        const uint64_t now = current_clock_ms(hs->page);
        hs->page->timers.push_back(PageTimerTask{
            id, cb_id, now + delay_ms, repeat ? std::max<uint64_t>(1ULL, delay_ms) : 0ULL, repeat, false});
        return id;
    };
    host.clear_timer = [](uint32_t id, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return;
        for (auto& t : hs->page->timers) {
            if (t.id == id) { t.canceled = true; break; }
        }
    };
    host.request_animation_frame = [](uint32_t cb_id, void* ctx) -> uint32_t {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr ||
            hs->page->raf_queue.size() >= static_cast<size_t>(GRAVITY_EVENT_LOOP_MAX_TIMERS)) {
            return 0U;
        }
        const uint32_t id = hs->page->next_raf_id++;
        hs->page->raf_queue.push_back(PageRafTask{id, cb_id, false});
        return id;
    };
    host.cancel_animation_frame = [](uint32_t id, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return;
        for (auto& r : hs->page->raf_queue) {
            if (r.id == id) { r.canceled = true; break; }
        }
    };
    host.queue_microtask = [](uint32_t cb_id, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs != nullptr && hs->page != nullptr &&
            hs->page->microtask_callbacks.size() < static_cast<size_t>(GRAVITY_EVENT_LOOP_MAX_TIMERS)) {
            hs->page->microtask_callbacks.push_back(cb_id);
        }
    };
    host.begin_async_fetch = [](const char* url_utf8, size_t url_len, const char* method_utf8,
                                size_t method_len, const uint8_t* body, size_t body_len,
                                uint32_t cb_id, void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || url_utf8 == nullptr || url_len == 0U) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        if (hs->page->pending_fetches.size() >= static_cast<size_t>(GRAVITY_MAX_FETCH_PENDING)) {
            return GRAVITY_ERR_BUDGET_EXCEEDED;
        }
        PagePendingFetch pf;
        pf.callback_id = cb_id;
        pf.url.assign(url_utf8, url_len);
        pf.method.assign(method_utf8 != nullptr && method_len > 0U ? method_utf8 : "GET",
                         method_utf8 != nullptr && method_len > 0U ? method_len : 3U);
        pf.has_referrer_policy = true;
        pf.referrer_policy = compute_effective_referrer_policy(hs->page);
        if (body != nullptr && body_len > 0U) pf.req_body.assign(body, body + body_len);
        hs->page->pending_fetches.push_back(std::move(pf));
        return GRAVITY_OK;
    };
    host.begin_async_fetch_opts = [](const char* url_utf8, size_t url_len, const char* method_utf8,
                                     size_t method_len, const char* req_headers_utf8,
                                     size_t req_headers_len, const uint8_t* body, size_t body_len,
                                     uint8_t credentials_mode, uint32_t cb_id,
                                     void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || url_utf8 == nullptr || url_len == 0U) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        if (hs->page->pending_fetches.size() >= static_cast<size_t>(GRAVITY_MAX_FETCH_PENDING)) {
            return GRAVITY_ERR_BUDGET_EXCEEDED;
        }
        PagePendingFetch pf;
        pf.callback_id = cb_id;
        pf.url.assign(url_utf8, url_len);
        pf.method.assign(method_utf8 != nullptr && method_len > 0U ? method_utf8 : "GET",
                         method_utf8 != nullptr && method_len > 0U ? method_len : 3U);
        if (req_headers_utf8 != nullptr && req_headers_len > 0U) {
            pf.req_headers.assign(req_headers_utf8, req_headers_len);
        }
        pf.credentials_mode = credentials_mode;
        pf.has_referrer_policy = true;
        pf.referrer_policy = compute_effective_referrer_policy(hs->page);
        if (body != nullptr && body_len > 0U) pf.req_body.assign(body, body + body_len);
        hs->page->pending_fetches.push_back(std::move(pf));
        return GRAVITY_OK;
    };
    host.register_font_bytes = [](const char* family_utf8, size_t family_len,
                                  const uint8_t* bytes, size_t byte_len,
                                  const char* style_utf8, size_t style_len,
                                  int32_t weight, const char* integrity_utf8,
                                  size_t integrity_len, float* out_ch_ratio,
                                  float* out_lh_ratio, void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || family_utf8 == nullptr || family_len == 0U) {
            return false;
        }
        const uint16_t w16 = static_cast<uint16_t>(
            std::clamp<int32_t>(weight > 0 ? weight : GRAVITY_CSS_FONT_WEIGHT_NORMAL, 1, 1000));
        bool is_italic = false;
        if (style_utf8 != nullptr && style_len > 0U) {
            const std::string st_low = page_normalize_family_token(std::string_view(style_utf8, style_len));
            is_italic = (st_low.find("italic") != std::string::npos ||
                         st_low.find("oblique") != std::string::npos);
        }
        const bool ok = load_and_register_page_font(
            hs->page, std::string_view(family_utf8, family_len), bytes, byte_len, w16,
            (integrity_utf8 != nullptr && integrity_len > 0U)
                ? std::string_view(integrity_utf8, integrity_len)
                : std::string_view{},
            out_ch_ratio, out_lh_ratio, is_italic);
        if (ok) {
            if (GravityDocument* doc = gravity_page_document_mut(hs->page)) {
                gravity_dom_mark_dirty(doc, gravity_document_root(doc),
                                       GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
            }
            hs->page->style_needs_layout = true;
        }
        return ok;
    };
    static auto* const kComputeRectF64 = +[](GravityNodeId node, double out_xywh[4], void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return false;
        return compute_page_node_rect_f64(hs->page, node, out_xywh);
    };
    host.get_bounding_rect_f64 = kComputeRectF64;
    host.get_doc_bounding_rect_f64 = [](const GravityDocument* doc, GravityNodeId node,
                                        double out_xywh[4], void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return false;
        ensure_root_and_subframes_synced(hs->page);
        GravityPage* target = (doc != nullptr) ? find_page_for_document(hs->page, doc) : hs->page;
        return compute_page_node_rect_f64(target, node, out_xywh);
    };
    host.get_doc_scroll_client_metrics = [](const GravityDocument* doc, GravityNodeId node,
                                            float out_m[8], void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return false;
        ensure_root_and_subframes_synced(hs->page);
        GravityPage* target = (doc != nullptr) ? find_page_for_document(hs->page, doc) : hs->page;
        return target != nullptr ? compute_scroll_client_metrics_impl(target, node, out_m) : false;
    };
    host.hit_test = [](double x_px, double y_px, void* ctx) -> GravityNodeId {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || !std::isfinite(x_px) || !std::isfinite(y_px)) {
            return GRAVITY_NODE_INVALID;
        }
        const double vp_w = static_cast<double>(hs->page->config.viewport_width);
        const double vp_h = static_cast<double>(hs->page->config.viewport_height);
        if (x_px < 0.0 || y_px < 0.0 || x_px >= vp_w || y_px >= vp_h) {
            return GRAVITY_NODE_INVALID;
        }
        GravityDocument* doc = gravity_page_document_mut(hs->page);
        const uint32_t dirty = (doc != nullptr)
                                   ? gravity_dom_node_dirty_flags(doc, gravity_document_root(doc))
                                   : GRAVITY_DIRTY_NONE;
        if (!hs->page->is_flushing_layout && doc != nullptr &&
            (hs->page->layout == nullptr || hs->page->style_needs_layout ||
             (dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)) {
            hs->page->is_flushing_layout = true;
            if (rebuild_style_and_layout_impl(hs->page, false) == GRAVITY_OK) {
                gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
            }
            hs->page->is_flushing_layout = false;
        }
        if (hs->page->layout == nullptr) return GRAVITY_NODE_INVALID;
        return gravity_page_hit_test(hs->page,
                                     static_cast<float>(x_px) + hs->page->scroll_x_px,
                                     static_cast<float>(y_px) + hs->page->scroll_y_px);
    };
    host.get_bounding_rect = [](GravityNodeId node, float out_xywh[4], void* ctx) -> bool {
        if (out_xywh == nullptr) return false;
        double d_xywh[4]{};
        if (!kComputeRectF64(node, d_xywh, ctx)) return false;
        for (size_t i = 0U; i < 4U; ++i) out_xywh[i] = static_cast<float>(d_xywh[i]);
        return true;
    };
    host.get_client_rects = [](GravityNodeId node,
                               float* out_xywh_quads,
                               size_t max_rects,
                               void* ctx) -> size_t {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || node == GRAVITY_NODE_INVALID) {
            return 0U;
        }
        GravityDocument* doc = gravity_page_document_mut(hs->page);
        const uint32_t dirty = (doc != nullptr)
                                   ? gravity_dom_node_dirty_flags(doc, gravity_document_root(doc))
                                   : GRAVITY_DIRTY_NONE;
        if (!hs->page->is_flushing_layout && doc != nullptr &&
            (hs->page->layout == nullptr || hs->page->style_needs_layout ||
             (dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)) {
            hs->page->is_flushing_layout = true;
            if (rebuild_style_and_layout_impl(hs->page, false) == GRAVITY_OK) {
                gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
            }
            hs->page->is_flushing_layout = false;
        }
        if (hs->page->layout == nullptr) return 0U;
        const GravityBoxId bid = gravity_layout_box_for_node(hs->page->layout, node);
        GravityLayoutBoxView bv{};
        if (bid == GRAVITY_BOX_INVALID || !gravity_layout_get_box(hs->page->layout, bid, &bv)) {
            return 0U;
        }
        float sx = 0.0F;
        float sy = 0.0F;
        if (bv.style.position != GRAVITY_POSITION_FIXED) {
            sx += hs->page->scroll_x_px;
            sy += hs->page->scroll_y_px;
            if (!hs->page->container_scrolls.empty()) {
                for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
                     anc != GRAVITY_NODE_INVALID;
                     anc = gravity_dom_node_parent(doc, anc)) {
                    for (const auto& ce : hs->page->container_scrolls) {
                        if (ce.scroll_container == anc) {
                            sx += ce.scroll_x_px;
                            sy += ce.scroll_y_px;
                            break;
                        }
                    }
                }
            }
        }
        const size_t n_total = gravity_layout_node_client_rects(hs->page->layout, node, nullptr, 0U);
        if (n_total == 0U || out_xywh_quads == nullptr || max_rects == 0U) return n_total;
        std::vector<GravityRect> rects(n_total);
        const size_t n_got =
            gravity_layout_node_client_rects(hs->page->layout, node, rects.data(), n_total);
        const size_t out_n = std::min(max_rects, n_got);
        for (size_t i = 0U; i < out_n; ++i) {
            out_xywh_quads[i * 4U + 0U] = rects[i].x - sx;
            out_xywh_quads[i * 4U + 1U] = rects[i].y - sy;
            out_xywh_quads[i * 4U + 2U] = rects[i].width;
            out_xywh_quads[i * 4U + 3U] = rects[i].height;
        }
        return n_got;
    };
    host.get_offset_metrics = [](GravityNodeId node,
                                 GravityNodeId* out_offset_parent,
                                 float out_ltwh[4],
                                 void* ctx) -> bool {
        if (out_offset_parent != nullptr) *out_offset_parent = GRAVITY_NODE_INVALID;
        if (out_ltwh == nullptr) return false;
        std::memset(out_ltwh, 0, sizeof(float) * 4U);
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || node == GRAVITY_NODE_INVALID) return false;
        GravityDocument* doc = gravity_page_document_mut(hs->page);
        const uint32_t dirty = (doc != nullptr)
                                   ? gravity_dom_node_dirty_flags(doc, gravity_document_root(doc))
                                   : GRAVITY_DIRTY_NONE;
        if (!hs->page->is_flushing_layout && doc != nullptr &&
            (hs->page->layout == nullptr || hs->page->style_needs_layout ||
             (dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U)) {
            hs->page->is_flushing_layout = true;
            if (rebuild_style_and_layout_impl(hs->page, false) == GRAVITY_OK) {
                gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
            }
            hs->page->is_flushing_layout = false;
        }
        if (doc == nullptr || hs->page->layout == nullptr) return false;
        const GravityBoxId bid = gravity_layout_box_for_node(hs->page->layout, node);
        GravityLayoutBoxView bv{};
        if (bid == GRAVITY_BOX_INVALID || !gravity_layout_get_box(hs->page->layout, bid, &bv) ||
            bv.style.display == GRAVITY_DISPLAY_NONE) {
            return true;
        }
        const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, node);
        const std::string_view tag(tag_sp.data != nullptr ? tag_sp.data : "", tag_sp.length);
        if (tag == "html" || tag == "body") {
            out_ltwh[0] = std::round(bv.border_box.x);
            out_ltwh[1] = std::round(bv.border_box.y);
            out_ltwh[2] = bv.border_box.width;
            out_ltwh[3] = bv.border_box.height;
            return true;
        }
        const bool is_fixed_pos = (bv.style.position == GRAVITY_POSITION_FIXED);
        GravityNodeId op = GRAVITY_NODE_INVALID;
        GravityLayoutBoxView op_bv{};
        bool op_is_static_body = false;
        for (GravityNodeId cur = gravity_dom_node_parent(doc, node);
             cur != GRAVITY_NODE_INVALID &&
             gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT;
             cur = gravity_dom_node_parent(doc, cur)) {
            const GravityStrSpan ctag_sp = gravity_dom_node_tag_name(doc, cur);
            const std::string_view ctag(ctag_sp.data != nullptr ? ctag_sp.data : "", ctag_sp.length);
            const GravityBoxId cbid = gravity_layout_box_for_node(hs->page->layout, cur);
            GravityLayoutBoxView cbv{};
            const bool has_box =
                (cbid != GRAVITY_BOX_INVALID && gravity_layout_get_box(hs->page->layout, cbid, &cbv));
            const GravityComputedStyleExt* c_ext =
                gravity_css_style_ext_for_node(hs->page->styles, cur);
            const bool fixed_cb =
                has_box &&
                (cbv.style.transform.has_transform ||
                 (c_ext != nullptr &&
                  (c_ext->transform_3d.has_3d || c_ext->transform_3d.has_pct_translate ||
                   c_ext->has_scale || c_ext->has_rotate || c_ext->will_change_cb ||
                   c_ext->has_filter_effect ||
                   (c_ext->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U)));
            if (is_fixed_pos) {
                if (fixed_cb) {
                    op = cur;
                    op_bv = cbv;
                    break;
                }
                continue;
            }
            const bool positioned = (has_box && cbv.style.position != GRAVITY_POSITION_STATIC);
            const bool static_table_anc =
                (bv.style.position == GRAVITY_POSITION_STATIC &&
                 (ctag == "td" || ctag == "th" || ctag == "table"));
            if (positioned || fixed_cb || ctag == "body" || static_table_anc) {
                op = cur;
                op_bv = cbv;
                op_is_static_body = (ctag == "body" && !positioned && !fixed_cb);
                break;
            }
        }
        if (is_fixed_pos && op == GRAVITY_NODE_INVALID) {
            out_ltwh[0] = std::round(bv.border_box.x);
            out_ltwh[1] = std::round(bv.border_box.y);
            out_ltwh[2] = bv.border_box.width;
            out_ltwh[3] = bv.border_box.height;
            return true;
        }
        if (out_offset_parent != nullptr) *out_offset_parent = is_fixed_pos ? GRAVITY_NODE_INVALID : op;
        float rel_x = bv.border_box.x;
        float rel_y = bv.border_box.y;
        if (op != GRAVITY_NODE_INVALID && !op_is_static_body) {
            rel_x -= (op_bv.border_box.x + op_bv.border.left);
            rel_y -= (op_bv.border_box.y + op_bv.border.top);
        }
        out_ltwh[0] = std::round(rel_x);
        out_ltwh[1] = std::round(rel_y);
        out_ltwh[2] = std::round(bv.border_box.width);
        out_ltwh[3] = std::round(bv.border_box.height);
        return true;
    };
    host.get_scroll_client_metrics = [](GravityNodeId node, float out_m[8], void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return false;
        return compute_scroll_client_metrics_impl(hs->page, node, out_m);
    };
    host.get_computed_style_text = [](GravityNodeId node, char* out_buf, size_t cap,
                                      size_t* out_len, void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return false;
        return compute_and_serialize_node_style(hs->page, node, out_buf, cap, out_len);
    };
    host.get_doc_computed_style_text = [](GravityDocument* doc, GravityNodeId node, char* out_buf,
                                          size_t cap, size_t* out_len, void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return false;
        GravityPage* target = find_page_for_document(hs->page, doc);
        if (target == nullptr) {
            ensure_root_and_subframes_synced(hs->page);
            target = find_page_for_document(hs->page, doc);
        }
        return target != nullptr
                   ? compute_and_serialize_node_style(target, node, out_buf, cap, out_len)
                   : false;
    };
    host.get_pseudo_computed_style_text = [](GravityDocument* doc, GravityNodeId node,
                                             const char* pseudo_utf8, size_t pseudo_len,
                                             char* out_buf, size_t cap, size_t* out_len,
                                             void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return false;
        GravityPage* target = find_page_for_document(hs->page, doc);
        if (target == nullptr) {
            ensure_root_and_subframes_synced(hs->page);
            target = find_page_for_document(hs->page, doc);
        }
        return target != nullptr
                   ? compute_and_serialize_node_style_ex(
                         target, node, pseudo_utf8, pseudo_len, out_buf, cap, out_len)
                   : false;
    };
    host.get_style_epoch = [](GravityDocument* doc, void* ctx) -> uint64_t {
        if (doc != nullptr) return gravity_dom_style_epoch(doc);
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || hs->page->document == nullptr) return 0ULL;
        return gravity_dom_style_epoch(hs->page->document);
    };
    host.get_computed_size_keyword = [](GravityDocument* doc, GravityNodeId node,
                                        const char* prop_utf8, size_t prop_len,
                                        void* ctx) -> const char* {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || node == GRAVITY_NODE_INVALID ||
            prop_utf8 == nullptr || prop_len == 0U) {
            return nullptr;
        }
        GravityPage* target = find_page_for_document(hs->page, doc);
        if (target == nullptr || target->styles == nullptr) return nullptr;
        const GravityComputedStyle* st = gravity_css_style_for_node(target->styles, node);
        if (st == nullptr) return nullptr;
        const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(target->styles, node);
        const bool is_vert = (ext != nullptr && ext->writing_mode != GRAVITY_WM_HORIZONTAL_TB);
        const std::string_view p(prop_utf8, prop_len);
        const GravityCssLength* len = nullptr;
        int cs_slot = -1;
        if (p == "width" || (p == "inline-size" && !is_vert) || (p == "block-size" && is_vert)) {
            len = &st->width; cs_slot = GRAVITY_CALCSIZE_SLOT_WIDTH;
        } else if (p == "height" || (p == "block-size" && !is_vert) || (p == "inline-size" && is_vert)) {
            len = &st->height; cs_slot = GRAVITY_CALCSIZE_SLOT_HEIGHT;
        } else if (p == "min-width" || (p == "min-inline-size" && !is_vert) || (p == "min-block-size" && is_vert)) {
            len = &st->min_width; cs_slot = GRAVITY_CALCSIZE_SLOT_MIN_WIDTH;
        } else if (p == "max-width" || (p == "max-inline-size" && !is_vert) || (p == "max-block-size" && is_vert)) {
            len = &st->max_width; cs_slot = GRAVITY_CALCSIZE_SLOT_MAX_WIDTH;
        } else if (p == "min-height" || (p == "min-block-size" && !is_vert) || (p == "min-inline-size" && is_vert)) {
            len = &st->min_height; cs_slot = GRAVITY_CALCSIZE_SLOT_MIN_HEIGHT;
        } else if (p == "max-height" || (p == "max-block-size" && !is_vert) || (p == "max-inline-size" && is_vert)) {
            len = &st->max_height; cs_slot = GRAVITY_CALCSIZE_SLOT_MAX_HEIGHT;
        } else if (p == "flex-basis") {
            len = &st->flex_basis; cs_slot = GRAVITY_CALCSIZE_SLOT_FLEX_BASIS;
        }
        if (len == nullptr) return nullptr;
        if (ext != nullptr && cs_slot >= 0 &&
            (ext->calc_size_mask & static_cast<uint8_t>(1U << cs_slot)) != 0U) {
            return nullptr;
        }
        if (len == &st->min_width && len->unit == GRAVITY_LEN_PX && len->value == 0.0F &&
            (ext == nullptr || !ext->has_explicit_min_width)) {
            return "auto";
        }
        if (len == &st->min_height && len->unit == GRAVITY_LEN_PX && len->value == 0.0F &&
            (ext == nullptr || !ext->has_explicit_min_height)) {
            return "auto";
        }
        switch (len->unit) {
            case GRAVITY_LEN_AUTO: return "auto";
            case GRAVITY_LEN_MIN_CONTENT: return "min-content";
            case GRAVITY_LEN_MAX_CONTENT: return "max-content";
            case GRAVITY_LEN_FIT_CONTENT: return "fit-content";
            case GRAVITY_LEN_STRETCH: return "stretch";
            default: return nullptr;
        }
    };
    host.node_may_have_transition = [](GravityDocument* doc, GravityNodeId node,
                                       void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || node == GRAVITY_NODE_INVALID) return false;
        GravityPage* target =
            (doc != nullptr) ? find_page_for_document(hs->page, doc) : hs->page;
        if (target == nullptr) return false;
        /* CSS Transitions 1 §3: transitions require a prior before-change style computation. */
        if (target->styles == nullptr) return false;
        const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(target->styles, node);
        if (ext != nullptr && ext->has_transition_duration && ext->transition_duration_s > 0.0F) {
            return true;
        }
        const GravityComputedStyleExt* bext =
            gravity_css_before_style_ext_for_node(target->styles, node);
        if (bext != nullptr && bext->has_transition_duration && bext->transition_duration_s > 0.0F) {
            return true;
        }
        const GravityComputedStyleExt* aext =
            gravity_css_after_style_ext_for_node(target->styles, node);
        return aext != nullptr && aext->has_transition_duration && aext->transition_duration_s > 0.0F;
    };
    host.set_adopted_stylesheets = [](GravityDocument* doc, GravityNodeId scope_node,
                                      const char* const* css_texts, const size_t* css_lens,
                                      size_t count, void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GRAVITY_ERR_INVALID_ARG;
        GravityPage* target = (doc != nullptr) ? find_page_for_document(hs->page, doc) : hs->page;
        if (target == nullptr) return GRAVITY_ERR_INVALID_STATE;
        target->adopted_sheets.erase(
            std::remove_if(target->adopted_sheets.begin(), target->adopted_sheets.end(),
                           [&](const auto& item) { return item.first == scope_node; }),
            target->adopted_sheets.end());
        for (size_t i = 0U; i < count; ++i) {
            if (css_texts != nullptr && css_texts[i] != nullptr) {
                const size_t len = (css_lens != nullptr) ? css_lens[i] : std::strlen(css_texts[i]);
                target->adopted_sheets.emplace_back(scope_node, std::string(css_texts[i], len));
            }
        }
        GravityDocument* tdoc = (doc != nullptr) ? doc : gravity_page_document_mut(target);
        if (tdoc != nullptr) {
            const GravityNodeId root = gravity_document_root(tdoc);
            if (root != GRAVITY_NODE_INVALID) {
                gravity_dom_mark_dirty(tdoc, root, GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
            }
        }
        target->style_needs_layout = true;
        return GRAVITY_OK;
    };
    host.get_ua_default_style_text = [](GravityDocument* doc, GravityNodeId node,
                                        char* out_buf, size_t cap, size_t* out_len,
                                        void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || node == GRAVITY_NODE_INVALID) return false;
        GravityPage* target = (doc != nullptr) ? find_page_for_document(hs->page, doc) : hs->page;
        if (target == nullptr) return false;
        GravityDocument* tdoc = (doc != nullptr) ? doc : gravity_page_document_mut(target);
        if (tdoc == nullptr) return false;
        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = static_cast<float>(target->config.viewport_width);
        copts.viewport_height_px = static_cast<float>(target->config.viewport_height);
        copts.root_font_px = target->config.root_font_px;
        copts.prefers_dark_color_scheme = target->config.prefers_dark_color_scheme;
        GravityStyleTree* ua_tree = nullptr;
        if (gravity_css_resolve_styles_scoped(tdoc, nullptr, nullptr, 0U, &copts, nullptr, 0U,
                                              target->allocator, &ua_tree) != GRAVITY_OK ||
            ua_tree == nullptr) {
            return false;
        }
        const bool ok =
            (gravity_css_serialize_node_computed_style(ua_tree, node, out_buf, cap, out_len) == GRAVITY_OK);
        gravity_css_style_tree_destroy(ua_tree);
        return ok;
    };
    host.get_viewport_size = [](uint32_t* ow, uint32_t* oh, void* ctx) {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return;
        if (ow != nullptr) *ow = hs->page->config.viewport_width;
        if (oh != nullptr) *oh = hs->page->config.viewport_height;
    };
    host.get_scroll_offset = [](float* ox, float* oy, void* ctx) {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return;
        if (ox != nullptr) *ox = hs->page->scroll_x_px;
        if (oy != nullptr) *oy = hs->page->scroll_y_px;
    };
    host.scroll_to = [](float x, float y, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs != nullptr && hs->page != nullptr) {
            hs->page->scroll_x_px = std::max(0.0F, x);
            hs->page->scroll_y_px = std::max(0.0F, y);
            if (GravityDocument* doc = gravity_page_document_mut(hs->page)) {
                gravity_dom_mark_dirty(doc, gravity_document_root(doc), GRAVITY_DIRTY_LAYOUT);
            }
        }
    };
    host.scroll_element = [](GravityNodeId node, bool is_set, float* io_x, float* io_y,
                             void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || io_x == nullptr || io_y == nullptr) return false;
        GravityDocument* doc = gravity_page_document_mut(hs->page);
        if (doc == nullptr) return false;
        const GravityNodeId doc_elem = gravity_document_element(doc);
        const bool is_root_scroller = (node == GRAVITY_NODE_INVALID || node == doc_elem ||
                                       node == gravity_document_root(doc));
        float metrics[8]{};
        const GravityNodeId metric_node = is_root_scroller ? doc_elem : node;
        const bool have_metrics =
            (metric_node != GRAVITY_NODE_INVALID) &&
            compute_scroll_client_metrics_impl(hs->page, metric_node, metrics);
        float max_x = std::numeric_limits<float>::infinity();
        float max_y = std::numeric_limits<float>::infinity();
        if (have_metrics) {
            if (is_root_scroller) {
                const float vpw = static_cast<float>(hs->page->config.viewport_width);
                const float vph = static_cast<float>(hs->page->config.viewport_height);
                max_x = std::max(0.0F, metrics[4] - vpw);
                max_y = std::max(0.0F, metrics[5] - vph);
            } else {
                max_x = std::max(0.0F, metrics[4] - metrics[2]);
                max_y = std::max(0.0F, metrics[5] - metrics[3]);
            }
        }
        if (is_set && metric_node != GRAVITY_NODE_INVALID) {
            const float vw = is_root_scroller
                                 ? static_cast<float>(hs->page->config.viewport_width)
                                 : metrics[2];
            const float vh = is_root_scroller
                                 ? static_cast<float>(hs->page->config.viewport_height)
                                 : metrics[3];
            apply_scroll_snap_target(hs->page, metric_node, vw, vh, max_x, max_y, io_x, io_y);
        }
        if (is_root_scroller) {
            if (is_set) {
                hs->page->scroll_x_px = std::min(max_x, std::max(0.0F, *io_x));
                hs->page->scroll_y_px = std::min(max_y, std::max(0.0F, *io_y));
                gravity_dom_mark_dirty(doc, gravity_document_root(doc), GRAVITY_DIRTY_LAYOUT);
            } else {
                hs->page->scroll_x_px = std::min(max_x, std::max(0.0F, hs->page->scroll_x_px));
                hs->page->scroll_y_px = std::min(max_y, std::max(0.0F, hs->page->scroll_y_px));
            }
            *io_x = hs->page->scroll_x_px;
            *io_y = hs->page->scroll_y_px;
            return true;
        }
        GravityScrollOffsetEntry* found = nullptr;
        for (auto& ce : hs->page->container_scrolls) {
            if (ce.scroll_container == node) { found = &ce; break; }
        }
        if (is_set) {
            if (found == nullptr) {
                hs->page->container_scrolls.push_back(GravityScrollOffsetEntry{node, 0.0F, 0.0F});
                found = &hs->page->container_scrolls.back();
            }
            found->scroll_x_px = std::min(max_x, std::max(0.0F, *io_x));
            found->scroll_y_px = std::min(max_y, std::max(0.0F, *io_y));
            gravity_dom_mark_dirty(doc, gravity_document_root(doc), GRAVITY_DIRTY_LAYOUT);
        } else if (found != nullptr) {
            found->scroll_x_px = std::min(max_x, std::max(0.0F, found->scroll_x_px));
            found->scroll_y_px = std::min(max_y, std::max(0.0F, found->scroll_y_px));
        }
        *io_x = (found != nullptr) ? found->scroll_x_px : 0.0F;
        *io_y = (found != nullptr) ? found->scroll_y_px : 0.0F;
        return true;
    };
    host.get_page_url = [](void* ctx) -> GravityStrSpan {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs != nullptr && hs->page != nullptr && hs->page->url != nullptr) {
            return gravity_url_href(hs->page->url);
        }
        return GravityStrSpan{"about:blank", 11U};
    };
    host.dispatch_form_submit = [](GravityNodeId form_node, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        GravityDocument* doc =
            (hs != nullptr && hs->page != nullptr)
                ? (hs->page->active_parsing_doc != nullptr ? hs->page->active_parsing_doc
                                                           : hs->page->document)
                : nullptr;
        if (doc != nullptr && form_node != GRAVITY_NODE_INVALID) {
            GravityDomEvent sub{};
            sub.type = "submit"; sub.type_len = 6U;
            sub.bubbles = true; sub.cancelable = true;
            gravity_dom_dispatch_event(doc, form_node, &sub);
        }
    };
    host.scroll_node_into_view = [](GravityNodeId node, bool align_top, void* ctx) -> bool {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        return (hs != nullptr && hs->page != nullptr)
                   ? scroll_node_unshifted_into_view(hs->page, node, align_top)
                   : false;
    };
    host.set_focus_node = [](GravityNodeId node, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return;
        const GravityNodeId prev = hs->page->focused_node;
        if (prev == node) return;
        hs->page->focused_node = node;
        GravityDocument* doc =
            (hs->page->active_parsing_doc != nullptr) ? hs->page->active_parsing_doc
                                                      : hs->page->document;
        bool next_fv = false;
        if (node != GRAVITY_NODE_INVALID) {
            next_fv = hs->page->last_input_keyboard || is_node_text_input_like(doc, node);
        }
        hs->page->focus_visible = next_fv;
        if (node != GRAVITY_NODE_INVALID && hs->page->parent_page != nullptr) {
            for (GravityPage* pp = hs->page->parent_page; pp != nullptr; pp = pp->parent_page) {
                const GravityNodeId p_prev = pp->focused_node;
                if (p_prev != GRAVITY_NODE_INVALID) {
                    pp->focused_node = GRAVITY_NODE_INVALID;
                    GravityDocument* pdoc =
                        (pp->active_parsing_doc != nullptr) ? pp->active_parsing_doc : pp->document;
                    if (pdoc != nullptr) {
                        gravity_dom_set_focused_node(pdoc, GRAVITY_NODE_INVALID);
                        gravity_dom_set_focus_visible(pdoc, false);
                        gravity_dom_mark_dirty(pdoc, gravity_document_root(pdoc), GRAVITY_DIRTY_STYLE);
                    }
                    if (pp->scripts != nullptr) {
                        (void)gravity_script_dispatch_dom_event(pp->scripts, "blur", p_prev);
                        (void)gravity_script_dispatch_dom_event(pp->scripts, "focusout", p_prev);
                    }
                }
            }
        }
        if (node != GRAVITY_NODE_INVALID) {
            (void)scroll_node_unshifted_into_view(hs->page, node, false);
        }
        if (doc != nullptr) {
            gravity_dom_set_focused_node(doc, node);
            gravity_dom_set_focus_visible(doc, next_fv);
            gravity_dom_mark_dirty(doc, gravity_document_root(doc), GRAVITY_DIRTY_STYLE);
        }
    };
    host.get_focus_node = [](void* ctx) -> GravityNodeId {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        return (hs != nullptr && hs->page != nullptr) ? hs->page->focused_node : GRAVITY_NODE_INVALID;
    };
    host.set_interaction_state = [](GravityNodeId node, uint32_t kind, bool active, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return;
        GravityPage* pg = hs->page;
        GravityDocument* doc =
            (pg->active_parsing_doc != nullptr) ? pg->active_parsing_doc : pg->document;
        bool dirty = false;
        switch (kind) {
            case GRAVITY_INTERACTION_HOVER: {
                const GravityNodeId next = active ? node : GRAVITY_NODE_INVALID;
                if (pg->hovered_node != next) {
                    pg->hovered_node = next;
                    dirty = true;
                }
                break;
            }
            case GRAVITY_INTERACTION_ACTIVE: {
                const GravityNodeId next = active ? node : GRAVITY_NODE_INVALID;
                if (pg->active_node != next) {
                    pg->active_node = next;
                    dirty = true;
                }
                break;
            }
            case GRAVITY_INTERACTION_FOCUS: {
                const GravityNodeId next = active ? node : GRAVITY_NODE_INVALID;
                if (pg->focused_node != next) {
                    pg->focused_node = next;
                    if (doc != nullptr) gravity_dom_set_focused_node(doc, next);
                    if (next == GRAVITY_NODE_INVALID) {
                        pg->focus_visible = false;
                        if (doc != nullptr) gravity_dom_set_focus_visible(doc, false);
                    }
                    dirty = true;
                }
                break;
            }
            case GRAVITY_INTERACTION_FOCUS_VISIBLE: {
                if (pg->focus_visible != active) {
                    pg->focus_visible = active;
                    if (doc != nullptr) gravity_dom_set_focus_visible(doc, active);
                    dirty = true;
                }
                break;
            }
            case GRAVITY_INTERACTION_KEYBOARD_MODALITY: {
                pg->last_input_keyboard = active;
                break;
            }
            case GRAVITY_INTERACTION_USER_INTERACTED: {
                if (node == GRAVITY_NODE_INVALID) break;
                auto it = std::find(pg->user_interacted_nodes.begin(),
                                    pg->user_interacted_nodes.end(), node);
                if (active) {
                    if (it == pg->user_interacted_nodes.end()) {
                        pg->user_interacted_nodes.push_back(node);
                        dirty = true;
                    }
                } else if (it != pg->user_interacted_nodes.end()) {
                    pg->user_interacted_nodes.erase(it);
                    dirty = true;
                }
                break;
            }
            case GRAVITY_INTERACTION_CLEAR_ALL: {
                pg->hovered_node = GRAVITY_NODE_INVALID;
                pg->active_node = GRAVITY_NODE_INVALID;
                pg->focused_node = GRAVITY_NODE_INVALID;
                pg->focus_visible = false;
                pg->last_input_keyboard = true;
                pg->user_interacted_nodes.clear();
                if (doc != nullptr) {
                    gravity_dom_set_focused_node(doc, GRAVITY_NODE_INVALID);
                    gravity_dom_set_focus_visible(doc, false);
                }
                dirty = true;
                break;
            }
            default:
                break;
        }
        if (dirty && doc != nullptr) {
            gravity_dom_mark_dirty(doc, gravity_document_root(doc), GRAVITY_DIRTY_STYLE);
        }
    };
    host.get_interaction_states = [](GravityNodeId* out_nodes,
                                     uint32_t* out_bits,
                                     size_t max_count,
                                     void* ctx) -> size_t {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || out_nodes == nullptr ||
            out_bits == nullptr || max_count == 0U) {
            return 0U;
        }
        const std::vector<GravityNodeInteractionState> states = collect_interaction_states(hs->page);
        const size_t n = std::min(states.size(), max_count);
        for (size_t i = 0U; i < n; ++i) {
            out_nodes[i] = states[i].node;
            out_bits[i] = states[i].state_bits;
        }
        return n;
    };
    host.get_canvas_2d = [](GravityNodeId canvas_elem, void** out_ctx_handle, void* ctx)
        -> const GravityCanvas2DPort* {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr ||
            hs->page->config.canvas2d_port.create_context == nullptr || out_ctx_handle == nullptr) {
            return nullptr;
        }
        for (auto& cb : hs->page->canvas_bindings) {
            if (cb.dom_node == canvas_elem) {
                *out_ctx_handle = cb.ctx;
                return &hs->page->config.canvas2d_port;
            }
        }
        uint32_t cw = static_cast<uint32_t>(GRAVITY_LAYOUT_SVG_DEFAULT_WIDTH);
        uint32_t ch = static_cast<uint32_t>(GRAVITY_LAYOUT_SVG_DEFAULT_HEIGHT);
        if (hs->page->document != nullptr) {
            GravityAtomTable* atoms = gravity_document_atoms(hs->page->document);
            const GravityAtom wa = gravity_atom_lookup(atoms, "width", 5U);
            const GravityAtom ha = gravity_atom_lookup(atoms, "height", 6U);
            GravityStrSpan ws{}, hs_attr{};
            auto parse_dim = [](GravityStrSpan sp, uint32_t& out) {
                if (sp.data != nullptr && sp.length > 0U) {
                    uint32_t val = 0U;
                    for (size_t i = 0U; i < sp.length; ++i) {
                        if (sp.data[i] >= '0' && sp.data[i] <= '9') {
                            val = val * 10U + static_cast<uint32_t>(sp.data[i] - '0');
                        } else break;
                    }
                    if (val > 0U) out = val;
                }
            };
            if (wa != GRAVITY_ATOM_INVALID &&
                gravity_dom_element_get_attr(hs->page->document, canvas_elem, wa, &ws)) {
                parse_dim(ws, cw);
            }
            if (ha != GRAVITY_ATOM_INVALID &&
                gravity_dom_element_get_attr(hs->page->document, canvas_elem, ha, &hs_attr)) {
                parse_dim(hs_attr, ch);
            }
        }
        void* cctx = hs->page->config.canvas2d_port.create_context(
            cw, ch, hs->page->config.canvas2d_port.port_ctx);
        if (cctx == nullptr) return nullptr;
        hs->page->canvas_bindings.push_back(PageCanvasBinding{canvas_elem, cctx});
        *out_ctx_handle = cctx;
        return &hs->page->config.canvas2d_port;
    };
    host.get_wasm_port = [](void* ctx) -> const GravityWasmPort* {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || hs->page->config.wasm_port.instantiate == nullptr) {
            return nullptr;
        }
        return &hs->page->config.wasm_port;
    };
    host.get_websocket_port = [](void* ctx) -> const GravityWebSocketPort* {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || hs->page->config.websocket_port.connect == nullptr) {
            return nullptr;
        }
        return &hs->page->config.websocket_port;
    };
    host.resolve_module = [](const char* spec, size_t spec_len, const char* ref_url, size_t ref_len,
                             const GravityAllocator* alloc, GravityOwnedBuffer* out_src,
                             GravityOwnedBuffer* out_url, void* ctx) -> GravityStatus {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || spec == nullptr || spec_len == 0U ||
            out_src == nullptr || out_url == nullptr) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        std::string mapped_spec = resolve_import_map_spec(hs->page, std::string_view(spec, spec_len));
        const std::string_view eff_spec = mapped_spec.empty()
                                              ? std::string_view(spec, spec_len)
                                              : std::string_view(mapped_spec);
        const GravityAllocator* da = alloc != nullptr ? alloc : hs->page->allocator;
        std::memset(out_src, 0, sizeof(*out_src));
        std::memset(out_url, 0, sizeof(*out_url));
        if (eff_spec.starts_with("data:")) {
            std::vector<uint8_t> dbytes;
            if (!try_extract_data_uri(eff_spec, dbytes)) return GRAVITY_ERR_SYNTAX;
            GravityStatus dst = append_owned_buffer_utf8(
                da, out_src, reinterpret_cast<const char*>(dbytes.data()), dbytes.size());
            if (dst == GRAVITY_OK) {
                dst = append_owned_buffer_utf8(da, out_url, eff_spec.data(), eff_spec.size());
            }
            return dst;
        }
        if (hs->page->config.transport.execute == nullptr) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        GravityUrl* base = hs->page->url;
        GravityUrl* ref_parsed = nullptr;
        if (ref_url != nullptr && ref_len > 0U &&
            gravity_url_parse(ref_url, ref_len, hs->page->url, hs->page->allocator, &ref_parsed) == GRAVITY_OK) {
            base = ref_parsed;
        }
        GravityUrl* resolved = nullptr;
        GravityStatus st = gravity_url_parse(
            eff_spec.data(), eff_spec.size(), base, hs->page->allocator, &resolved);
        gravity_url_destroy(ref_parsed);
        if (st != GRAVITY_OK) return st;

        if (hs->page->csp != nullptr &&
            !gravity_csp_allows_url(hs->page->csp, GRAVITY_CSP_SCRIPT_SRC, resolved)) {
            gravity_url_destroy(resolved);
            return GRAVITY_ERR_SECURITY_BLOCKED;
        }
        const GravityStrSpan href = gravity_url_href(resolved);
        const std::string key(href.data != nullptr ? href.data : "", href.length);
        const auto cit = hs->page->subresource_cache.find(key);
        if (cit != hs->page->subresource_cache.end()) {
            if (!cit->second.ok) {
                gravity_url_destroy(resolved);
                return GRAVITY_ERR_NOT_FOUND;
            }
            st = append_owned_buffer_utf8(
                da, out_src, reinterpret_cast<const char*>(cit->second.bytes.data()),
                cit->second.bytes.size());
            if (st == GRAVITY_OK) {
                st = append_owned_buffer_utf8(da, out_url, href.data, href.length);
            }
            gravity_url_destroy(resolved);
            return st;
        }
        GravityHttpRequest* req = nullptr;
        st = gravity_net_request_create(GRAVITY_HTTP_GET, href.data, href.length, hs->page->allocator, &req);
        if (st != GRAVITY_OK) { gravity_url_destroy(resolved); return st; }
        if (hs->page->url != nullptr) {
            gravity_net_request_set_origin(req, hs->page->url);
            gravity_net_request_set_referrer_url(req, hs->page->url);
            gravity_net_request_set_referrer_policy(req, hs->page->referrer_policy);
        }
        gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_NO_CORS, GRAVITY_CREDENTIALS_SAME_ORIGIN);
        gravity_net_request_set_internal_subresource(req, true);
        GravityHttpResponse* resp = nullptr;
        st = page_subresource_budget_exceeded(hs->page)
                 ? GRAVITY_ERR_IO
                 : gravity_net_fetch(req, &hs->page->config.transport, hs->page->allocator, &resp);
        gravity_net_request_destroy(req);
        if (st != GRAVITY_OK) { gravity_url_destroy(resolved); return st; }

        const uint16_t hst = gravity_net_response_status(resp);
        if (hst < GRAVITY_HTTP_STATUS_OK || hst >= 300U) {
            gravity_net_response_destroy(resp);
            gravity_url_destroy(resolved);
            return GRAVITY_ERR_NOT_FOUND;
        }
        size_t bl = 0U;
        const uint8_t* bd = gravity_net_response_body(resp, &bl);
        st = append_owned_buffer_utf8(da, out_src, reinterpret_cast<const char*>(bd), bl);
        if (st == GRAVITY_OK) {
            st = append_owned_buffer_utf8(da, out_url, href.data, href.length);
        }
        gravity_net_response_destroy(resp);
        gravity_url_destroy(resolved);
        return st;
    };

    host.history_length = [](void* ctx) -> size_t {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        return (hs != nullptr && hs->page != nullptr) ? gravity_page_history_length(hs->page) : 0U;
    };
    host.history_state = [](void* ctx) -> GravityStrSpan {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        return (hs != nullptr && hs->page != nullptr)
                   ? gravity_page_history_current_state(hs->page)
                   : GravityStrSpan{"null", 4U};
    };
    host.history_push_state = [](const char* st_json, size_t st_len, const char* u, size_t ulen,
                                 void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GRAVITY_ERR_INVALID_ARG;
        return gravity_page_history_push_state(hs->page, st_json, st_len, u, ulen);
    };
    host.history_replace_state = [](const char* st_json, size_t st_len, const char* u, size_t ulen,
                                    void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GRAVITY_ERR_INVALID_ARG;
        return gravity_page_history_replace_state(hs->page, st_json, st_len, u, ulen);
    };
    host.history_go = [](int32_t delta, void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GRAVITY_ERR_INVALID_ARG;
        return gravity_page_history_go(hs->page, delta);
    };
    host.post_frame_message = [](GravityNodeId iframe_node,
                                 bool to_parent,
                                 const char* msg_json,
                                 size_t msg_len,
                                 const char* target_origin,
                                 size_t target_origin_len,
                                 void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || msg_json == nullptr) return GRAVITY_ERR_INVALID_ARG;
        if (!to_parent && gravity_page_subframe_for_node(hs->page, iframe_node) == nullptr) {
            sync_and_render_subframes(hs->page);
        }
        GravityPage* target = to_parent ? hs->page->parent_page
                                        : gravity_page_subframe_for_node(hs->page, iframe_node);
        if (target == nullptr) return GRAVITY_ERR_NOT_FOUND;
        auto format_origin_str = [](const GravityUrl* u) -> std::string {
            if (u == nullptr) return "null";
            const GravityOrigin orig = gravity_url_origin(u);
            if (orig.is_opaque || orig.scheme.data == nullptr || orig.scheme.length == 0U) {
                return "null";
            }
            std::string out(orig.scheme.data, orig.scheme.length);
            out.append("://");
            if (orig.host.data != nullptr && orig.host.length > 0U) {
                out.append(orig.host.data, orig.host.length);
            }
            if (orig.port != GRAVITY_URL_DEFAULT_PORT_NONE) {
                out.push_back(':');
                out.append(std::to_string(orig.port));
            }
            return out;
        };
        const std::string sender_origin = format_origin_str(hs->page->url);
        if (target_origin != nullptr && target_origin_len > 0U) {
            const std::string_view to_sv(target_origin, target_origin_len);
            if (to_sv != "*") {
                const std::string recv_origin = format_origin_str(target->url);
                if (recv_origin != to_sv) return GRAVITY_OK;
            }
        }
        const uint32_t src_node = to_parent ? static_cast<uint32_t>(hs->page->host_iframe_node) : 0U;
        target->frame_inbox.push_back(PageFrameMsg{
            std::string(msg_json, msg_len), sender_origin, src_node});
        return GRAVITY_OK;
    };
    host.iframe_url = [](GravityNodeId iframe_node, void* ctx) -> GravityStrSpan {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GravityStrSpan{"about:blank", 11U};
        const GravityPage* sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        if (sub != nullptr && sub->url != nullptr) return gravity_url_href(sub->url);
        return GravityStrSpan{"about:blank", 11U};
    };
    host.iframe_set_srcdoc = [](GravityNodeId iframe_node,
                                const char* html_utf8,
                                size_t html_len,
                                void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || hs->page->document == nullptr ||
            iframe_node == GRAVITY_NODE_INVALID) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        GravityAtomTable* atoms = gravity_document_atoms(hs->page->document);
        const GravityAtom sda = gravity_atom_intern_ascii_lower(atoms, "srcdoc", 6U);
        if (sda != GRAVITY_ATOM_INVALID) {
            gravity_dom_element_set_attr(hs->page->document, iframe_node, GRAVITY_NS_NONE,
                                         GRAVITY_ATOM_INVALID, sda,
                                         html_utf8 != nullptr ? html_utf8 : "", html_len);
        }
        sync_and_render_subframes(hs->page);
        return GRAVITY_OK;
    };
    host.notify_iframe_detach = [](GravityNodeId iframe_node, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || iframe_node == GRAVITY_NODE_INVALID) return;
        GravityPage* sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        if (sub != nullptr && sub->scripts != nullptr) {
            (void)gravity_script_dispatch_dom_event(sub->scripts, "pagehide", GRAVITY_NODE_INVALID);
        }
    };
    host.spawn_worker = [](const char* script_or_url_utf8,
                           size_t len,
                           const char* name_utf8,
                           size_t name_len,
                           void* ctx) -> uint32_t {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || script_or_url_utf8 == nullptr || len == 0U ||
            hs->page->config.worker_port.spawn == nullptr ||
            hs->page->workers.size() >= static_cast<size_t>(GRAVITY_MAX_WORKER_INSTANCES)) {
            return 0U;
        }
        std::string code;
        std::string_view sv(script_or_url_utf8, len);
        constexpr std::string_view kSharedPrefix = "__SHARED_WORKER__:";
        const bool is_shared_worker = sv.starts_with(kSharedPrefix);
        if (is_shared_worker) sv = sv.substr(kSharedPrefix.size());
        bool is_opaque_worker = false;
        std::string worker_origin_url;
        if (hs->page->url != nullptr) {
            const GravityStrSpan hu = gravity_url_href(hs->page->url);
            if (hu.data != nullptr) worker_origin_url.assign(hu.data, hu.length);
            if (gravity_url_origin(hs->page->url).is_opaque) is_opaque_worker = true;
        }
        std::vector<uint8_t> data_bytes;
        if (try_extract_data_uri(sv, data_bytes)) {
            code.assign(reinterpret_cast<const char*>(data_bytes.data()), data_bytes.size());
            is_opaque_worker = true;
        } else if (sv.find(';') == std::string_view::npos &&
                   sv.find(' ') == std::string_view::npos &&
                   hs->page->config.transport.execute != nullptr) {
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(sv.data(), sv.size(), hs->page->url, hs->page->allocator, &resolved) ==
                GRAVITY_OK) {
                const GravityStrSpan href = gravity_url_href(resolved);
                if (href.data != nullptr) worker_origin_url.assign(href.data, href.length);
                if (gravity_url_origin(resolved).is_opaque) is_opaque_worker = true;
                GravityHttpRequest* req = nullptr;
                if (gravity_net_request_create(GRAVITY_HTTP_GET, href.data, href.length,
                                               hs->page->allocator, &req) == GRAVITY_OK) {
                    GravityHttpResponse* resp = nullptr;
                    if (gravity_net_fetch(req, &hs->page->config.transport, hs->page->allocator, &resp) ==
                        GRAVITY_OK) {
                        size_t bl = 0U;
                        const uint8_t* bd = gravity_net_response_body(resp, &bl);
                        if (bd != nullptr && bl > 0U) {
                            code.assign(reinterpret_cast<const char*>(bd), bl);
                        }
                        gravity_net_response_destroy(resp);
                    }
                    gravity_net_request_destroy(req);
                }
                gravity_url_destroy(resolved);
            }
        }
        if (code.empty()) code.assign(sv.data(), sv.size());
        if (is_shared_worker) {
            std::string wrapped = "globalThis.onconnect = null;\n";
            wrapped.append(code);
            wrapped.append(
                "\nqueueMicrotask(() => { if (typeof globalThis.onconnect === 'function') { "
                "const p = { postMessage(m){ globalThis._gravityWorkerSelfPost(m); }, start(){}, close(){} }; "
                "globalThis.onconnect({ ports: [p] }); } });\n");
            code = std::move(wrapped);
        }

        const uint32_t wid = hs->page->next_worker_id++;
        auto on_msg = [](uint32_t w_id, const char* m_json, size_t m_len, void* uctx) {
            auto* pg = static_cast<GravityPage*>(uctx);
            if (pg == nullptr || m_json == nullptr) return;
            std::lock_guard<std::mutex> lk(pg->worker_mu);
            pg->worker_inbox.push_back(PageWorkerInboxMsg{w_id, std::string(m_json, m_len)});
        };
        void* handle = hs->page->config.worker_port.spawn(
            code.data(), code.size(), name_utf8, name_len, wid, on_msg, hs->page,
            hs->page->config.worker_port.port_ctx);
        if (handle == nullptr) return 0U;
        hs->page->workers.push_back(
            PageWorkerBinding{wid, handle, false, is_opaque_worker, std::move(worker_origin_url)});
        return wid;
    };
    host.post_worker_message = [](uint32_t wid,
                                  const char* msg_json,
                                  size_t msg_len,
                                  void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr ||
            hs->page->config.worker_port.post_message == nullptr) {
            return GRAVITY_ERR_INVALID_STATE;
        }
        for (const auto& wb : hs->page->workers) {
            if (wb.worker_id == wid && !wb.terminated && wb.handle != nullptr) {
                hs->page->config.worker_port.post_message(
                    wb.handle, msg_json != nullptr ? msg_json : "null", msg_len,
                    hs->page->config.worker_port.port_ctx);
                return GRAVITY_OK;
            }
        }
        return GRAVITY_ERR_NOT_FOUND;
    };
    host.terminate_worker = [](uint32_t wid, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr ||
            hs->page->config.worker_port.terminate == nullptr) {
            return;
        }
        for (auto& wb : hs->page->workers) {
            if (wb.worker_id == wid && !wb.terminated && wb.handle != nullptr) {
                hs->page->config.worker_port.terminate(wb.handle, hs->page->config.worker_port.port_ctx);
                wb.handle = nullptr;
                wb.terminated = true;
                break;
            }
        }
    };
    host.get_current_script = [](void* ctx) -> GravityNodeId {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        return hs != nullptr ? hs->current_script_node : GRAVITY_NODE_INVALID;
    };
    host.set_current_script = [](GravityNodeId sn, void* ctx) {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs != nullptr) hs->current_script_node = sn;
    };
    host.get_ready_state = [](void* ctx) -> GravityStrSpan {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr) return GravityStrSpan{"complete", 8U};
        switch (hs->page->ready_state) {
            case PageReadyState::Loading: return GravityStrSpan{"loading", 7U};
            case PageReadyState::Interactive: return GravityStrSpan{"interactive", 11U};
            case PageReadyState::Complete:
            default: return GravityStrSpan{"complete", 8U};
        }
    };
    host.list_font_faces = [](const GravityAllocator* alloc,
                              GravityOwnedBuffer* out_json,
                              void* ctx) -> GravityStatus {
        if (out_json == nullptr) return GRAVITY_ERR_INVALID_ARG;
        std::memset(out_json, 0, sizeof(*out_json));
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        const GravityAllocator* dst_alloc =
            alloc != nullptr
                ? alloc
                : (hs != nullptr && hs->page != nullptr ? hs->page->allocator
                                                        : gravity_default_allocator());
        if (hs == nullptr || hs->page == nullptr) {
            return append_owned_buffer_utf8(dst_alloc, out_json, "[]", 2U);
        }
        const GravityPage* pg = hs->page;
        auto json_esc = [](std::string_view s) -> std::string {
            std::string o;
            o.reserve(s.size() + 4U);
            for (const char ch : s) {
                if (ch == '"' || ch == '\\') {
                    o.push_back('\\');
                    o.push_back(ch);
                } else if (static_cast<unsigned char>(ch) >= 0x20U) {
                    o.push_back(ch);
                }
            }
            return o;
        };
        std::string out = "[";
        bool first = true;
        auto emit_face = [&](std::string_view fam, std::string_view url_sv,
                             uint16_t wt, bool ital, uint8_t cred_m, std::string_view integ) {
            if (fam.empty() || url_sv.empty()) return;
            const uint16_t eff_wt =
                wt > 0U ? wt : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
            const std::string fam_norm = page_normalize_family_token(fam);
            bool already_loaded = false;
            for (const PageLoadedFontFace& lf : pg->loaded_fonts) {
                if (lf.family_lower == fam_norm && lf.italic == ital &&
                    eff_wt >= lf.weight_min && eff_wt <= lf.weight_max) {
                    already_loaded = true;
                    break;
                }
            }
            if (!first) out.push_back(',');
            first = false;
            out.append("{\"fam\":\"");
            out.append(json_esc(fam));
            out.append("\",\"srcUrl\":\"");
            out.append(json_esc(url_sv));
            out.append("\",\"wt\":\"");
            out.append(std::to_string(eff_wt));
            out.append("\",\"st\":\"");
            out.append(ital ? "italic" : "normal");
            out.append("\",\"cred\":\"");
            out.append(cred_m == static_cast<uint8_t>(GRAVITY_CREDENTIALS_INCLUDE)
                           ? "include"
                           : "same-origin");
            out.append("\",\"integ\":\"");
            out.append(json_esc(integ));
            out.append("\",\"loaded\":");
            out.append(already_loaded ? "true" : "false");
            out.append("}");
        };
        if (pg->styles != nullptr && gravity_css_style_tree_font_face_count(pg->styles) > 0U) {
            const size_t n = gravity_css_style_tree_font_face_count(pg->styles);
            for (size_t i = 0U; i < n; ++i) {
                GravityCssFontFaceRule r{};
                if (!gravity_css_style_tree_font_face_at(pg->styles, i, &r) || !r.has_src) continue;
                const GravityStrSpan fsp = gravity_css_style_tree_font_face_src_url(pg->styles, i);
                const std::string_view sv =
                    (fsp.data != nullptr && fsp.length > 0U)
                        ? std::string_view(fsp.data, fsp.length)
                        : std::string_view(r.src_url);
                std::string resolved_href(sv);
                if (!sv.starts_with("data:")) {
                    GravityUrl* u = nullptr;
                    if (gravity_url_parse(sv.data(), sv.size(), pg->url, pg->allocator, &u) ==
                        GRAVITY_OK) {
                        const GravityStrSpan h = gravity_url_href(u);
                        if (h.data != nullptr && h.length > 0U) resolved_href.assign(h.data, h.length);
                        gravity_url_destroy(u);
                    }
                }
                emit_face(r.font_family, resolved_href, r.font_weight, r.italic,
                          r.credentials_mode, r.integrity);
            }
        } else {
            for (const auto& entry : pg->external_sheet_entries) {
                const GravityCssStylesheet* sh = entry.second;
                if (sh == nullptr) continue;
                const size_t n = gravity_css_stylesheet_font_face_count(sh);
                if (n == 0U) continue;
                GravityUrl* sh_url = nullptr;
                if (!entry.first.empty()) {
                    (void)gravity_url_parse(entry.first.data(), entry.first.size(), pg->url,
                                            pg->allocator, &sh_url);
                }
                const GravityUrl* base_u = sh_url != nullptr ? sh_url : pg->url;
                for (size_t i = 0U; i < n; ++i) {
                    GravityCssFontFaceRule r{};
                    if (!gravity_css_stylesheet_font_face_at(sh, i, &r) || !r.has_src) continue;
                    const std::string_view sv(r.src_url);
                    std::string resolved_href(sv);
                    if (!sv.starts_with("data:")) {
                        GravityUrl* u = nullptr;
                        if (gravity_url_parse(sv.data(), sv.size(), base_u, pg->allocator, &u) ==
                            GRAVITY_OK) {
                            const GravityStrSpan h = gravity_url_href(u);
                            if (h.data != nullptr && h.length > 0U) {
                                resolved_href.assign(h.data, h.length);
                            }
                            gravity_url_destroy(u);
                        }
                    }
                    emit_face(r.font_family, resolved_href, r.font_weight, r.italic,
                              r.credentials_mode, r.integrity);
                }
                if (sh_url != nullptr) gravity_url_destroy(sh_url);
            }
        }
        out.push_back(']');
        return append_owned_buffer_utf8(dst_alloc, out_json, out.data(), out.size());
    };
    host.get_iframe_document = [](GravityNodeId iframe_node, void* ctx) -> GravityDocument* {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || iframe_node == GRAVITY_NODE_INVALID) return nullptr;
        GravityPage* sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        if (sub == nullptr) {
            sync_and_render_subframes(hs->page);
            sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        }
        return sub != nullptr ? gravity_page_document_mut(sub) : nullptr;
    };
    host.iframe_doc_open = [](GravityNodeId iframe_node, void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || iframe_node == GRAVITY_NODE_INVALID) return GRAVITY_ERR_INVALID_ARG;
        GravityPage* sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        if (sub == nullptr) {
            sync_and_render_subframes(hs->page);
            sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        }
        if (sub == nullptr) return GRAVITY_ERR_NOT_FOUND;
        if (sub->document == nullptr) {
            sub->document = gravity_document_create(sub->allocator, 0U);
        }
        if (sub->document == nullptr) return GRAVITY_ERR_OOM;
        const GravityNodeId doc_root = gravity_document_root(sub->document);
        while (true) {
            const GravityNodeId ch = gravity_dom_node_first_child(sub->document, doc_root);
            if (ch == GRAVITY_NODE_INVALID) break;
            (void)gravity_dom_remove_child(sub->document, ch);
        }
        gravity_html_parser_destroy(sub->script_state.open_stream_parser);
        sub->script_state.open_stream_parser = nullptr;
        sub->script_state.document_open_active = true;
        sub->script_state.open_stream_html.clear();
        ensure_page_script_coordinator(hs->page);
        GravityHtmlParseOptions hopts = gravity_html_default_options();
        hopts.allocator = sub->allocator;
        hopts.scripting_enabled = sub->config.enable_scripting;
        if (hs->page->scripts != nullptr) {
            hopts.on_script_end = &on_page_script_end;
            hopts.on_element_created = &on_page_element_created;
            hopts.script_ctx = hs->page;
        }
        sub->script_state.open_stream_parser =
            gravity_html_parser_create_for_document(sub->document, &hopts);
        return (sub->script_state.open_stream_parser != nullptr) ? GRAVITY_OK : GRAVITY_ERR_OOM;
    };
    host.iframe_doc_write = [](GravityNodeId iframe_node, const char* html, size_t len, void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || iframe_node == GRAVITY_NODE_INVALID) return GRAVITY_ERR_INVALID_ARG;
        GravityPage* sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        if (sub == nullptr || html == nullptr) return GRAVITY_ERR_NOT_FOUND;
        if (sub->script_state.open_stream_parser == nullptr) {
            ensure_page_script_coordinator(hs->page);
            GravityHtmlParseOptions hopts = gravity_html_default_options();
            hopts.allocator = sub->allocator;
            hopts.scripting_enabled = sub->config.enable_scripting;
            if (hs->page->scripts != nullptr) {
                hopts.on_script_end = &on_page_script_end;
                hopts.on_element_created = &on_page_element_created;
                hopts.script_ctx = hs->page;
            }
            if (sub->document == nullptr) sub->document = gravity_document_create(sub->allocator, 0U);
            const GravityNodeId doc_root = gravity_document_root(sub->document);
            while (true) {
                const GravityNodeId ch = gravity_dom_node_first_child(sub->document, doc_root);
                if (ch == GRAVITY_NODE_INVALID) break;
                (void)gravity_dom_remove_child(sub->document, ch);
            }
            sub->script_state.document_open_active = true;
            sub->script_state.open_stream_parser =
                gravity_html_parser_create_for_document(sub->document, &hopts);
            if (sub->script_state.open_stream_parser == nullptr) return GRAVITY_ERR_OOM;
        }
        return gravity_html_parser_feed(
            sub->script_state.open_stream_parser, reinterpret_cast<const uint8_t*>(html), len);
    };
    host.iframe_doc_close = [](GravityNodeId iframe_node, void* ctx) -> GravityStatus {
        auto* hs = static_cast<PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || iframe_node == GRAVITY_NODE_INVALID) return GRAVITY_ERR_INVALID_ARG;
        GravityPage* sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        if (sub == nullptr) return GRAVITY_ERR_NOT_FOUND;
        sub->script_state.document_open_active = false;
        if (sub->script_state.open_stream_parser != nullptr) {
            (void)gravity_html_parser_finish_attached(sub->script_state.open_stream_parser);
            gravity_html_parser_destroy(sub->script_state.open_stream_parser);
            sub->script_state.open_stream_parser = nullptr;
        }
        sub->script_state.open_stream_html.clear();
        return gravity_page_invalidate_and_relayout(sub);
    };
    host.iframe_content_type = [](GravityNodeId iframe_node, void* ctx) -> GravityStrSpan {
        const auto* hs = static_cast<const PageScriptHostState*>(ctx);
        if (hs == nullptr || hs->page == nullptr || iframe_node == GRAVITY_NODE_INVALID) {
            return GravityStrSpan{"text/html", 9U};
        }
        const GravityPage* sub = gravity_page_subframe_for_node(hs->page, iframe_node);
        if (sub == nullptr || sub->document_content_type.empty()) {
            return GravityStrSpan{"text/html", 9U};
        }
        return GravityStrSpan{sub->document_content_type.data(), sub->document_content_type.size()};
    };

    gravity_script_coordinator_create(
        &page->config.script_port, &host, page->allocator, &page->scripts);
    install_event_handler_cancel_semantics(page);
    if (page->scripts != nullptr && page->config.has_deterministic_random_seed) {
        /* Mulberry32 deterministic PRNG bootstrap seeded from 64-bit SplitMix64 of configured seed. */
        constexpr uint64_t kSplitMixIncrement = 0x9E3779B97F4A7C15ULL;
        constexpr uint64_t kSplitMixMul1 = 0xBF58476D1CE4E5B9ULL;
        constexpr uint64_t kSplitMixMul2 = 0x94D049BB133111EBULL;
        constexpr uint32_t kSplitMixShift1 = 30U;
        constexpr uint32_t kSplitMixShift2 = 27U;
        constexpr uint32_t kSplitMixShift3 = 31U;
        constexpr uint64_t kLow32Mask = 0xFFFFFFFFULL;
        constexpr size_t kPrngBootstrapBufCap = 384U;
        const uint64_t z0 = page->config.deterministic_random_seed + kSplitMixIncrement;
        const uint64_t z1 = (z0 ^ (z0 >> kSplitMixShift1)) * kSplitMixMul1;
        const uint64_t z2 = (z1 ^ (z1 >> kSplitMixShift2)) * kSplitMixMul2;
        const uint32_t s32 = static_cast<uint32_t>((z2 ^ (z2 >> kSplitMixShift3)) & kLow32Mask);
        char prng_js[kPrngBootstrapBufCap]{};
        std::snprintf(
            prng_js, sizeof(prng_js),
            "(function(){var a=%u>>>0;Math.random=function(){"
            "a=(a+0x6D2B79F5)>>>0;var t=Math.imul(a^(a>>>15),1|a);"
            "t=(t+Math.imul(t^(t>>>7),61|t))^t;return((t^(t>>>14))>>>0)/4294967296;};})();",
            s32);
        (void)gravity_script_execute_typed(
            page->scripts, prng_js, std::strlen(prng_js), "gravity:seed-random", false, false, false);
    }
}

/* WHATWG HTML §4.12.1.1 & §4.2.4: parallel-prefetch and execute dynamically inserted <script>
   elements and fetch newly inserted <link rel="stylesheet"> elements, dispatching 'load' events. */
bool execute_dynamic_scripts_and_links(GravityPage* page) {
    if (page == nullptr || page->document == nullptr) return false;
    GravityDocument* doc = page->document;
    page->last_dyn_script_scan_nodes = gravity_document_node_count(doc);
    bool did_work = false;

    /* 1. Scan connected <link rel="stylesheet"> and unstarted <script> elements in document order. */
    std::vector<std::pair<GravityNodeId, std::string>> new_links;
    std::vector<GravityNodeId> pending_scripts;
    const std::string def_style_set = find_active_default_style_set(doc);
    const GravityAtomTable* atoms_ro = gravity_document_atoms_const(doc);
    const GravityAtom ma_ro = gravity_atom_lookup(atoms_ro, "media", 5U);
    GravityCssResolveOptions mopts = gravity_css_default_resolve_options();
    mopts.viewport_width_px = static_cast<float>(page->config.viewport_width);
    mopts.viewport_height_px = static_cast<float>(page->config.viewport_height);
    mopts.root_font_px = page->config.root_font_px;
    mopts.prefers_dark_color_scheme = page->config.prefers_dark_color_scheme;

    std::vector<GravityNodeId> stk;
    const GravityNodeId root = gravity_document_root(doc);
    if (root != GRAVITY_NODE_INVALID) stk.push_back(root);
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            const GravityAtom ltag = gravity_dom_node_local_name(doc, nid);
            if (ltag == GRAVITY_ATOM_LINK &&
                page->fired_link_load_nodes.find(nid) == page->fired_link_load_nodes.end()) {
                GravityStrSpan rel{}, href{};
                if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_REL, &rel) &&
                    gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_HREF, &href) &&
                    link_stylesheet_is_active(doc, nid, rel, def_style_set) &&
                    href.data != nullptr && href.length > 0U) {
                    bool media_ok = true;
                    GravityStrSpan msp{};
                    if (ma_ro != GRAVITY_ATOM_INVALID &&
                        gravity_dom_element_get_attr(doc, nid, ma_ro, &msp) &&
                        msp.data != nullptr && msp.length > 0U) {
                        media_ok = gravity_css_eval_media_query(msp.data, msp.length, &mopts);
                    }
                    if (media_ok) {
                        new_links.emplace_back(nid, std::string(href.data, href.length));
                    }
                }
            } else if (ltag == GRAVITY_ATOM_SCRIPT &&
                       page->scripts != nullptr &&
                       !gravity_dom_is_script_started(doc, nid)) {
                pending_scripts.push_back(nid);
            }
        }
        for (GravityNodeId ch = gravity_dom_node_last_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_prev_sibling(doc, ch)) {
            stk.push_back(ch);
        }
    }

    if (!new_links.empty()) {
        std::vector<std::string> link_urls;
        link_urls.reserve(new_links.size());
        for (const auto& [lnid, lhref] : new_links) {
            bool already_loaded = false;
            for (const auto& e : page->external_sheet_entries) {
                if (e.first == lhref) { already_loaded = true; break; }
            }
            if (!already_loaded) link_urls.push_back(lhref);
            (void)lnid;
        }
        if (!link_urls.empty()) {
            fetch_linked_stylesheets(page, link_urls);
            gravity_dom_mark_dirty(doc, root, GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
            did_work = true;
        }
        for (const auto& [lnid, lhref] : new_links) {
            page->fired_link_load_nodes.insert(lnid);
            if (page->scripts != nullptr) {
                (void)gravity_script_dispatch_dom_event(page->scripts, "load", lnid);
            }
            (void)lhref;
        }
    }

    if (!pending_scripts.empty() && page->scripts != nullptr) {
        /* Parallel prefetch all uncached external script URLs in this wave. */
        if (page->config.transport.execute != nullptr && !page_subresource_budget_exceeded(page)) {
            std::vector<PrefetchJob> sjobs;
            for (const GravityNodeId sn : pending_scripts) {
                GravityStrSpan src{};
                if (!gravity_dom_element_get_attr(doc, sn, GRAVITY_ATOM_ATTR_SRC, &src) ||
                    src.data == nullptr || src.length == 0U) {
                    continue;
                }
                const std::string_view sv(src.data, src.length);
                if (sv.starts_with("data:") || sv.starts_with("javascript:") || sv.starts_with("blob:")) {
                    continue;
                }
                GravityUrl* resolved = nullptr;
                if (gravity_url_parse(sv.data(), sv.size(), page->url, page->allocator, &resolved) ==
                        GRAVITY_OK &&
                    resolved != nullptr) {
                    const bool allowed =
                        (page->csp == nullptr ||
                         gravity_csp_allows_url(page->csp, GRAVITY_CSP_SCRIPT_SRC, resolved));
                    if (allowed) {
                        const GravityStrSpan href = gravity_url_href(resolved);
                        if (href.data != nullptr && href.length > 0U) {
                            sjobs.push_back(PrefetchJob{
                                std::string(href.data, href.length),
                                GRAVITY_FETCH_MODE_NO_CORS,
                                GRAVITY_CREDENTIALS_SAME_ORIGIN,
                                true});
                        }
                    }
                    gravity_url_destroy(resolved);
                }
            }
            if (!sjobs.empty()) {
                prefetch_subresources_parallel(page, sjobs);
            }
        }
        for (const GravityNodeId sn : pending_scripts) {
            if (gravity_dom_is_script_started(doc, sn)) continue;
            GravityStrSpan src{};
            const bool has_src =
                gravity_dom_element_get_attr(doc, sn, GRAVITY_ATOM_ATTR_SRC, &src) &&
                src.data != nullptr && src.length > 0U;
            page->script_state.handled_scripts.push_back(sn);
            run_single_script_node(page, doc, sn, nullptr, 0U, nullptr);
            did_work = true;
            if (has_src && page->fired_script_load_nodes.insert(sn).second) {
                (void)gravity_script_dispatch_dom_event(page->scripts, "load", sn);
            }
        }
        gravity_script_pump_microtasks(page->scripts);
    }
    return did_work;
}

void on_page_element_created(GravityDocument* doc,
                             GravityNodeId elem,
                             const char*,
                             size_t,
                             void* user_ctx) {
    auto* page = static_cast<GravityPage*>(user_ctx);
    if (page == nullptr || page->scripts == nullptr || doc == nullptr ||
        elem == GRAVITY_NODE_INVALID) {
        return;
    }
    const bool is_main_doc =
        (page->document != nullptr) ? (doc == page->document)
                                    : (page->active_parsing_doc == nullptr || doc == page->active_parsing_doc);
    if (is_main_doc && doc == page->active_parsing_doc && page->styles != nullptr) {
        gravity_dom_mark_dirty(doc, gravity_document_root(doc),
                               GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
    }
    GravityDocument* prev = page->active_parsing_doc;
    if (is_main_doc) {
        page->active_parsing_doc = doc;
    }
    gravity_script_upgrade_custom_element(page->scripts, doc, elem);
    if (is_main_doc) {
        page->active_parsing_doc = prev;
    }
}

GravityStatus on_page_script_end(GravityDocument* doc,
                                 GravityNodeId script_elem,
                                 const char* text,
                                 size_t text_len,
                                 GravityOwnedBuffer* out_document_write,
                                 void* user_ctx) {
    auto* page = static_cast<GravityPage*>(user_ctx);
    if (page == nullptr || page->scripts == nullptr || doc == nullptr ||
        gravity_dom_tree_root(doc, script_elem) != gravity_document_root(doc)) {
        return GRAVITY_OK;
    }
    page->script_state.handled_scripts.push_back(script_elem);
    if (doc == page->active_parsing_doc && page->styles != nullptr) {
        gravity_dom_mark_dirty(doc, gravity_document_root(doc),
                               GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
    }
    GravityDocument* prev = page->active_parsing_doc;
    page->active_parsing_doc = doc;
    if (page != nullptr && doc != nullptr && page->scripts != nullptr) {
        gravity_script_pump_microtasks(page->scripts);
    }
    run_single_script_node(page, doc, script_elem, text, text_len, out_document_write);
    page->active_parsing_doc = prev;
    if (page != nullptr && page->scripts != nullptr) {
        gravity_script_pump_microtasks(page->scripts);
    }
    return GRAVITY_OK;
}

void run_page_scripts(GravityPage* page, const std::vector<GravityNodeId>& script_nodes) {
    if (page == nullptr || !page->config.enable_scripting ||
        page->config.script_port.create_vm == nullptr || page->document == nullptr) {
        return;
    }
    ensure_page_script_coordinator(page);
    if (page->scripts == nullptr) return;

    /* Parallel prefetch any external <script src> not yet in subresource_cache. */
    if (page->config.transport.execute != nullptr && !script_nodes.empty() &&
        !page_subresource_budget_exceeded(page)) {
        std::vector<PrefetchJob> sjobs;
        for (const GravityNodeId sn : script_nodes) {
            if (gravity_dom_is_script_started(page->document, sn)) continue;
            GravityStrSpan src{};
            if (!gravity_dom_element_get_attr(page->document, sn, GRAVITY_ATOM_ATTR_SRC, &src) ||
                src.data == nullptr || src.length == 0U) {
                continue;
            }
            const std::string_view sv(src.data, src.length);
            if (sv.starts_with("data:") || sv.starts_with("javascript:") || sv.starts_with("blob:")) {
                continue;
            }
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(sv.data(), sv.size(), page->url, page->allocator, &resolved) ==
                    GRAVITY_OK &&
                resolved != nullptr) {
                const bool allowed =
                    (page->csp == nullptr ||
                     gravity_csp_allows_url(page->csp, GRAVITY_CSP_SCRIPT_SRC, resolved));
                if (allowed) {
                    const GravityStrSpan href = gravity_url_href(resolved);
                    if (href.data != nullptr && href.length > 0U) {
                        sjobs.push_back(PrefetchJob{
                            std::string(href.data, href.length),
                            GRAVITY_FETCH_MODE_NO_CORS,
                            GRAVITY_CREDENTIALS_SAME_ORIGIN,
                            true});
                    }
                }
                gravity_url_destroy(resolved);
            }
        }
        if (!sjobs.empty()) {
            prefetch_subresources_parallel(page, sjobs);
        }
    }

    for (const GravityNodeId sn : script_nodes) {
        if (gravity_dom_is_script_started(page->document, sn) ||
            std::find(page->script_state.handled_scripts.begin(),
                      page->script_state.handled_scripts.end(),
                      sn) != page->script_state.handled_scripts.end()) {
            continue;
        }
        page->script_state.handled_scripts.push_back(sn);
        run_single_script_node(page, page->document, sn, nullptr, 0U, nullptr);
    }

    /* HTML §13.2.7: transition readiness to "interactive" and fire readystatechange before defer/DOMContentLoaded. */
    page->ready_state = PageReadyState::Interactive;
    if (const GravityNodeId rs_target = gravity_document_root(page->document);
        rs_target != GRAVITY_NODE_INVALID) {
        GravityDomEvent rs_ev{};
        rs_ev.type = "readystatechange";
        rs_ev.type_len = 16U;
        rs_ev.bubbles = false;
        rs_ev.cancelable = false;
        gravity_dom_dispatch_event(page->document, rs_target, &rs_ev);
    }

    gravity_script_flush_deferred_and_dom_ready(page->scripts, page->document);

    {
        const uint64_t now = current_clock_ms(page);
        std::vector<uint32_t> due_cbs;
        for (PageTimerTask& tt : page->timers) {
            if (!tt.canceled && !tt.repeat && tt.fire_at_ms <= now) {
                due_cbs.push_back(tt.callback_id);
                tt.canceled = true;
            }
        }
        for (const uint32_t cbid : due_cbs) {
            gravity_script_invoke_callback(page->scripts, cbid, static_cast<double>(now));
        }
        gravity_script_pump_microtasks(page->scripts);
    }

    const GravityNodeId ready_target = gravity_document_root(page->document);
    if (ready_target != GRAVITY_NODE_INVALID) {
        GravityDomEvent ready_ev{};
        ready_ev.type = kDomContentLoadedEvent.data();
        ready_ev.type_len = kDomContentLoadedEvent.size();
        ready_ev.bubbles = true;
        ready_ev.cancelable = false;
        gravity_dom_dispatch_event(page->document, ready_target, &ready_ev);
    }

    if (!page->script_state.post_parse_document_write.empty()) {
        const GravityNodeId body =
            gravity_page_query_selector(page, kBodySelector.data(), kBodySelector.size());
        if (body != GRAVITY_NODE_INVALID) {
            GravityNodeId frag = GRAVITY_NODE_INVALID;
            if (gravity_html_parse_fragment_utf8(
                    page->document, body, page->script_state.post_parse_document_write.data(),
                    page->script_state.post_parse_document_write.size(), nullptr, &frag) ==
                    GRAVITY_OK &&
                frag != GRAVITY_NODE_INVALID) {
                GravityNodeId ch = gravity_dom_node_first_child(page->document, frag);
                while (ch != GRAVITY_NODE_INVALID) {
                    const GravityNodeId next = gravity_dom_node_next_sibling(page->document, ch);
                    gravity_dom_append_child(page->document, body, ch);
                    ch = next;
                }
            }
        }
        page->script_state.post_parse_document_write.clear();
    }

    /* Execute dynamically injected <script> and <link rel="stylesheet"> waves (e.g. module loaders). */
    for (size_t wave = 0U; wave < kMaxDynamicScriptWaves; ++wave) {
        if (page_subresource_budget_exceeded(page)) break;
        if (!execute_dynamic_scripts_and_links(page)) break;
    }
}

} /* namespace */

extern "C" {

GravityPageConfig gravity_page_default_config(void) {
    GravityPageConfig cfg{};
    cfg.viewport_width = GRAVITY_DEFAULT_VIEWPORT_WIDTH;
    cfg.viewport_height = GRAVITY_DEFAULT_VIEWPORT_HEIGHT;
    cfg.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    cfg.prefers_dark_color_scheme = false;
    cfg.enable_scripting = true;
    cfg.subresource_budget_ms =
        static_cast<uint32_t>(GRAVITY_PAGE_DEFAULT_SUBRESOURCE_BUDGET_MS);
    cfg.max_subresource_workers =
        static_cast<uint32_t>(GRAVITY_PAGE_DEFAULT_MAX_SUBRESOURCE_WORKERS);
    return cfg;
}

GravityPage* gravity_page_create(const GravityPageConfig* config) {
    const GravityPageConfig cfg = config != nullptr ? *config : gravity_page_default_config();
    const GravityAllocator* alloc =
        cfg.allocator != nullptr ? cfg.allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityPage), alignof(GravityPage));
    if (mem == nullptr) return nullptr;

    auto* page = new (mem) GravityPage();
    page->allocator = alloc;
    page->config = cfg;
    if (cfg.snapshot_dir_utf8 != nullptr && cfg.snapshot_dir_utf8[0] != '\0') {
        page->snapshot_dir.assign(cfg.snapshot_dir_utf8);
        page->underlying_transport = cfg.transport;
        page->snapshot_transport_active = true;
        page->config.transport = GravityTransportPort{};
        page->config.transport.execute = &snapshot_transport_execute;
        page->config.transport.user_ctx = page;
        page->config.snapshot_dir_utf8 = page->snapshot_dir.c_str();
    }
    if (page->config.viewport_width == 0U) page->config.viewport_width = GRAVITY_DEFAULT_VIEWPORT_WIDTH;
    if (page->config.viewport_height == 0U) page->config.viewport_height = GRAVITY_DEFAULT_VIEWPORT_HEIGHT;
    if (page->config.root_font_px <= 0.0F) {
        page->config.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    }

    if (gravity_framebuffer_create(page->config.viewport_width, page->config.viewport_height, alloc,
                                   &page->framebuffer) != GRAVITY_OK) {
        gravity_page_destroy(page);
        return nullptr;
    }
    return page;
}

void gravity_page_destroy(GravityPage* page) {
    if (page == nullptr) return;
    clear_pipeline_artifacts(page, false);
    gravity_framebuffer_destroy(page->framebuffer);
    page->framebuffer = nullptr;

    const GravityAllocator* alloc = page->allocator;
    page->~GravityPage();
    gravity_free_aligned(alloc, page, sizeof(GravityPage), alignof(GravityPage));
}

} /* extern "C" */

namespace {

bool is_xml_mime_sv(std::string_view mime) noexcept {
    return mime == "application/xml" || mime == "text/xml" ||
           mime == "application/xhtml+xml" || mime == "image/svg+xml" ||
           mime.ends_with("+xml");
}

std::string normalize_mime_sv(std::string_view raw) {
    const size_t semi = raw.find(';');
    std::string_view base = (semi != std::string_view::npos) ? raw.substr(0U, semi) : raw;
    while (!base.empty() && (base.front() == ' ' || base.front() == '\t')) base.remove_prefix(1U);
    while (!base.empty() && (base.back() == ' ' || base.back() == '\t')) base.remove_suffix(1U);
    std::string out;
    out.reserve(base.size());
    for (const char ch : base) {
        out.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch);
    }
    return out;
}

} /* namespace */

static GravityStatus load_page_bytes_with_mime(GravityPage* page,
                                               const uint8_t* html_bytes,
                                               size_t html_len,
                                               const char* base_url_utf8,
                                               size_t base_url_len,
                                               std::string_view content_type,
                                               std::string_view transport_charset = {}) {
    if (page == nullptr || (html_bytes == nullptr && html_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    GravityCspPolicy* preserved_csp = page->csp;
    page->csp = nullptr;
    clear_pipeline_artifacts(page, false);
    page->csp = preserved_csp;
    reset_page_load_deadline(page);
    page->document_content_type = content_type.empty() ? std::string("text/html") : std::string(content_type);

    if (base_url_utf8 != nullptr && base_url_len > 0U) {
        const GravityStatus ust = gravity_url_parse(base_url_utf8, base_url_len, nullptr,
                                                    page->allocator, &page->url);
        if (ust != GRAVITY_OK) return ust;
    }

    if (!page->navigating_history) {
        if (!page->session_history.empty() && page->history_index + 1U < page->session_history.size()) {
            page->session_history.erase(
                page->session_history.begin() + static_cast<ptrdiff_t>(page->history_index + 1U),
                page->session_history.end());
        }
        if (page->session_history.size() >= static_cast<size_t>(GRAVITY_MAX_SESSION_HISTORY_ENTRIES)) {
            page->session_history.erase(page->session_history.begin());
        }
        PageSessionHistoryEntry entry;
        if (page->url != nullptr) {
            const GravityStrSpan hsp = gravity_url_href(page->url);
            if (hsp.data != nullptr && hsp.length > 0U) entry.url.assign(hsp.data, hsp.length);
        } else if (base_url_utf8 != nullptr && base_url_len > 0U) {
            entry.url.assign(base_url_utf8, base_url_len);
        } else {
            entry.url = "about:blank";
        }
        if (html_bytes != nullptr && html_len > 0U) {
            entry.html_snapshot.assign(html_bytes, html_bytes + html_len);
        }
        page->session_history.push_back(std::move(entry));
        page->history_index = page->session_history.size() - 1U;
    }

    const bool use_xml = is_xml_mime_sv(page->document_content_type);
    const GravityStrSpan transport_label_sp{
        transport_charset.empty() ? nullptr : transport_charset.data(),
        transport_charset.size()};
    if (!use_xml && page->config.preload_sink.emit != nullptr && html_bytes != nullptr && html_len > 0U) {
        gravity_html_speculative_scan_bytes(html_bytes, html_len,
                                            transport_label_sp,
                                            GRAVITY_ENC_WINDOWS_1252,
                                            page->config.enable_scripting,
                                            &page->config.preload_sink);
    }
    /* WHATWG HTML §13.2.8: speculatively prefetch stylesheets, scripts, and images in parallel
       before blocking parser script execution so slow scripts cannot starve images or budget. */
    if (!use_xml && page->config.transport.execute != nullptr && page->url != nullptr &&
        html_bytes != nullptr && html_len > 0U && !page_subresource_budget_exceeded(page)) {
        struct PreloadCollector {
            GravityPage* page = nullptr;
            std::vector<PrefetchJob> jobs;
            std::unordered_set<std::string> seen;
        } pc{page, {}, {}};
        GravityPreloadSink psink{};
        psink.user_ctx = &pc;
        psink.emit = [](const GravityPreloadHint* hint, void* uctx) {
            auto* c = static_cast<PreloadCollector*>(uctx);
            if (c == nullptr || c->page == nullptr || hint == nullptr ||
                hint->url.data == nullptr || hint->url.length == 0U) {
                return;
            }
            if (hint->kind != GRAVITY_PRELOAD_STYLE && hint->kind != GRAVITY_PRELOAD_SCRIPT &&
                hint->kind != GRAVITY_PRELOAD_MODULE && hint->kind != GRAVITY_PRELOAD_IMAGE) {
                return;
            }
            if (!c->page->config.enable_scripting &&
                (hint->kind == GRAVITY_PRELOAD_SCRIPT || hint->kind == GRAVITY_PRELOAD_MODULE)) {
                return;
            }
            const std::string_view usv(hint->url.data, hint->url.length);
            if (usv.starts_with("data:") || usv.starts_with("javascript:") || usv.starts_with("blob:")) {
                return;
            }
            GravityUrl* resolved = nullptr;
            if (gravity_url_parse(usv.data(), usv.size(), c->page->url, c->page->allocator, &resolved) !=
                GRAVITY_OK) {
                return;
            }
            const GravityStrSpan href = gravity_url_href(resolved);
            if (href.data != nullptr && href.length > 0U) {
                std::string hs(href.data, href.length);
                if (c->seen.insert(hs).second) {
                    const bool is_mod = (hint->kind == GRAVITY_PRELOAD_MODULE);
                    /* WHATWG HTML §13.2.8: stylesheets, images, and classic scripts are internal
                       no-cors subresources whose response body must be readable by the UA. */
                    const bool is_internal = !is_mod;
                    c->jobs.push_back(PrefetchJob{
                        std::move(hs),
                        is_mod ? GRAVITY_FETCH_MODE_CORS : GRAVITY_FETCH_MODE_NO_CORS,
                        GRAVITY_CREDENTIALS_SAME_ORIGIN,
                        is_internal});
                }
            }
            gravity_url_destroy(resolved);
        };
        (void)gravity_html_speculative_scan_bytes(html_bytes, html_len,
                                                  transport_label_sp,
                                                  GRAVITY_ENC_WINDOWS_1252,
                                                  page->config.enable_scripting,
                                                  &psink);
        /* HTML §4.8.6: also speculatively prefetch <video poster="..."> frames in parallel. */
        {
            const std::string_view raw_html(reinterpret_cast<const char*>(html_bytes), html_len);
            constexpr std::string_view kVideoOpen = "<video";
            constexpr std::string_view kPosterAttr = "poster";
            size_t pos = 0U;
            while (pos + kVideoOpen.size() < raw_html.size()) {
                const size_t lt = raw_html.find('<', pos);
                if (lt == std::string_view::npos || lt + kVideoOpen.size() >= raw_html.size()) break;
                if (!gravity_str_eq_ascii_ci(GravityStrSpan{raw_html.data() + lt, kVideoOpen.size()},
                                             GravityStrSpan{kVideoOpen.data(), kVideoOpen.size()})) {
                    pos = lt + 1U;
                    continue;
                }
                const char next_ch = raw_html[lt + kVideoOpen.size()];
                if (next_ch != ' ' && next_ch != '\t' && next_ch != '\n' && next_ch != '\r' && next_ch != '/') {
                    pos = lt + 1U;
                    continue;
                }
                const size_t gt = raw_html.find('>', lt + kVideoOpen.size());
                if (gt == std::string_view::npos) break;
                const std::string_view tag_body = raw_html.substr(lt + kVideoOpen.size(), gt - (lt + kVideoOpen.size()));
                for (size_t ap = 0U; ap + kPosterAttr.size() < tag_body.size(); ++ap) {
                    if (gravity_str_eq_ascii_ci(GravityStrSpan{tag_body.data() + ap, kPosterAttr.size()},
                                                GravityStrSpan{kPosterAttr.data(), kPosterAttr.size()}) &&
                        (ap == 0U || tag_body[ap - 1U] == ' ' || tag_body[ap - 1U] == '\t' ||
                         tag_body[ap - 1U] == '\n' || tag_body[ap - 1U] == '\r')) {
                        size_t vp = ap + kPosterAttr.size();
                        while (vp < tag_body.size() && (tag_body[vp] == ' ' || tag_body[vp] == '\t')) ++vp;
                        if (vp >= tag_body.size() || tag_body[vp] != '=') continue;
                        ++vp;
                        while (vp < tag_body.size() && (tag_body[vp] == ' ' || tag_body[vp] == '\t')) ++vp;
                        if (vp >= tag_body.size()) break;
                        size_t v_start = vp;
                        size_t v_end = vp;
                        if (tag_body[vp] == '"' || tag_body[vp] == '\'') {
                            const char q = tag_body[vp++];
                            v_start = vp;
                            const size_t qend = tag_body.find(q, vp);
                            v_end = (qend == std::string_view::npos) ? tag_body.size() : qend;
                        } else {
                            v_start = vp;
                            while (v_end < tag_body.size() && tag_body[v_end] != ' ' &&
                                   tag_body[v_end] != '\t' && tag_body[v_end] != '\n' && tag_body[v_end] != '\r') {
                                ++v_end;
                            }
                        }
                        if (v_end > v_start) {
                            const std::string_view raw_purl = tag_body.substr(v_start, v_end - v_start);
                            /* HTML §13.2.5.72: decode common HTML character references in attribute URLs
                               (notably &amp; in query strings) so preload keys match parsed DOM attrs. */
                            std::string decoded_purl;
                            decoded_purl.reserve(raw_purl.size());
                            for (size_t di = 0U; di < raw_purl.size(); ++di) {
                                if (raw_purl[di] == '&') {
                                    constexpr std::string_view kEntAmpLower = "&amp;";
                                    constexpr std::string_view kEntAmpUpper = "&AMP;";
                                    constexpr std::string_view kEntQuotLower = "&quot;";
                                    constexpr std::string_view kEntQuotUpper = "&QUOT;";
                                    constexpr std::string_view kEntAposLower = "&apos;";
                                    constexpr std::string_view kEntAposUpper = "&APOS;";
                                    constexpr std::string_view kEntAmpNum = "&#38;";
                                    const std::string_view rem = raw_purl.substr(di);
                                    if (rem.starts_with(kEntAmpLower) || rem.starts_with(kEntAmpUpper)) {
                                        decoded_purl.push_back('&'); di += kEntAmpLower.size() - 1U; continue;
                                    }
                                    if (rem.starts_with(kEntQuotLower) || rem.starts_with(kEntQuotUpper)) {
                                        decoded_purl.push_back('"'); di += kEntQuotLower.size() - 1U; continue;
                                    }
                                    if (rem.starts_with(kEntAposLower) || rem.starts_with(kEntAposUpper)) {
                                        decoded_purl.push_back('\''); di += kEntAposLower.size() - 1U; continue;
                                    }
                                    if (rem.starts_with(kEntAmpNum)) {
                                        decoded_purl.push_back('&'); di += kEntAmpNum.size() - 1U; continue;
                                    }
                                }
                                decoded_purl.push_back(raw_purl[di]);
                            }
                            if (!decoded_purl.empty() && !decoded_purl.starts_with("data:") &&
                                !decoded_purl.starts_with("blob:")) {
                                GravityPreloadHint ph{};
                                ph.kind = GRAVITY_PRELOAD_IMAGE;
                                ph.url = GravityStrSpan{decoded_purl.data(), decoded_purl.size()};
                                psink.emit(&ph, psink.user_ctx);
                            }
                        }
                        break;
                    }
                }
                pos = gt + 1U;
            }
        }
        if (!pc.jobs.empty()) {
            prefetch_subresources_parallel(page, pc.jobs);
        }
    }

    ensure_page_script_coordinator(page);
    page->ready_state = PageReadyState::Loading;
    GravityStatus pst = GRAVITY_OK;
    if (use_xml) {
        pst = gravity_xml_parse_utf8(
            reinterpret_cast<const char*>(html_bytes != nullptr ? html_bytes : reinterpret_cast<const uint8_t*>("")),
            html_len,
            page->document_content_type.data(),
            page->document_content_type.size(),
            page->allocator,
            nullptr,
            nullptr,
            &page->document);
    } else {
        GravityHtmlParseOptions hopts = gravity_html_default_options();
        hopts.allocator = page->allocator;
        hopts.diagnostic_sink = page->config.diagnostic_sink;
        hopts.scripting_enabled = page->config.enable_scripting;
        if (!transport_charset.empty()) {
            hopts.transport_encoding_label = transport_label_sp;
        } else if (html_bytes != nullptr && html_len > 0U) {
            /* XML 1.0 §4.3.3 / SVG 2: standalone XML/SVG documents default to UTF-8. */
            size_t lead = 0U;
            while (lead < html_len &&
                   (html_bytes[lead] == ' ' || html_bytes[lead] == '\t' ||
                    html_bytes[lead] == '\r' || html_bytes[lead] == '\n')) {
                ++lead;
            }
            const std::string_view head_sv(
                reinterpret_cast<const char*>(html_bytes + lead),
                std::min<size_t>(html_len - lead, 8U));
            if (head_sv.starts_with("<?xml") || head_sv.starts_with("<?XML") ||
                head_sv.starts_with("<svg") || head_sv.starts_with("<SVG")) {
                hopts.transport_encoding_label = GravityStrSpan{"utf-8", 5U};
            }
        }
        if (page->scripts != nullptr) {
            hopts.on_script_end = &on_page_script_end;
            hopts.on_element_created = &on_page_element_created;
            hopts.script_ctx = page;
        }
        pst = gravity_html_parse_bytes(html_bytes, html_len, &hopts, &page->document);
    }
    page->active_parsing_doc = nullptr;
    if (pst == GRAVITY_OK && page->document != nullptr && page->url != nullptr) {
        const GravityStrSpan href_sp = gravity_url_href(page->url);
        if (href_sp.data != nullptr && href_sp.length > 0U) {
            const std::string_view href_sv(href_sp.data, href_sp.length);
            const size_t hash_pos = href_sv.find('#');
            if (hash_pos != std::string_view::npos && hash_pos + 1U < href_sv.size()) {
                const std::string_view frag = href_sv.substr(hash_pos + 1U);
                gravity_dom_set_target_fragment(page->document, frag.data(), frag.size());
            }
        }
    }
    return pst;
}

namespace {
bool node_has_attr_ci(const GravityDocument* doc, GravityNodeId node, std::string_view name);
bool is_node_focusable(const GravityDocument* doc, GravityNodeId node);
} /* namespace */

static GravityStatus load_page_html_impl(GravityPage* page,
                                          const uint8_t* html_bytes,
                                          size_t html_len,
                                          const char* base_url_utf8,
                                          size_t base_url_len,
                                          std::string_view transport_charset) {
    const GravityStatus pst = load_page_bytes_with_mime(
        page, html_bytes, html_len, base_url_utf8, base_url_len, "text/html", transport_charset);
    if (pst != GRAVITY_OK) return pst;

    /* Scan <meta http-equiv="Content-Security-Policy"> and <meta name="referrer"> */
    {
        std::vector<GravityNodeId> stack;
        stack.push_back(gravity_document_root(page->document));
        while (!stack.empty()) {
            const GravityNodeId nid = stack.back();
            stack.pop_back();
            if (nid == GRAVITY_NODE_INVALID) continue;
            if (gravity_dom_node_kind(page->document, nid) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_local_name(page->document, nid) == GRAVITY_ATOM_META) {
                GravityStrSpan content_sp{};
                if (gravity_dom_element_get_attr(
                        page->document, nid, GRAVITY_ATOM_ATTR_CONTENT, &content_sp) &&
                    content_sp.length > 0U) {
                    GravityStrSpan eq_sp{}, name_sp{};
                    if (page->csp == nullptr &&
                        gravity_dom_element_get_attr(
                            page->document, nid, GRAVITY_ATOM_ATTR_HTTP_EQUIV, &eq_sp) &&
                        gravity_str_eq_ascii_ci(eq_sp, {"content-security-policy", 23U})) {
                        (void)gravity_csp_parse(content_sp.data, content_sp.length, page->url,
                                                page->allocator, &page->csp);
                    } else if (gravity_dom_element_get_attr(
                                   page->document, nid, GRAVITY_ATOM_ATTR_NAME, &name_sp) &&
                               gravity_str_eq_ascii_ci(name_sp, {"referrer", 8U})) {
                        page->referrer_policy = gravity_net_referrer_policy_from_header(
                            content_sp.data, content_sp.length);
                    }
                }
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(page->document, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(page->document, ch)) {
                stack.push_back(ch);
            }
        }
    }

    GravityCssResolveOptions media_opts = gravity_css_default_resolve_options();
    media_opts.viewport_width_px = static_cast<float>(page->config.viewport_width);
    media_opts.viewport_height_px = static_cast<float>(page->config.viewport_height);
    media_opts.root_font_px = page->config.root_font_px;
    media_opts.prefers_dark_color_scheme = page->config.prefers_dark_color_scheme;

    std::vector<std::string> sheet_urls;
    std::vector<GravityNodeId> script_nodes;
    std::vector<GravityNodeId> img_nodes;
    collect_external_links_scripts_and_imgs(
        page->document, gravity_document_root(page->document), &media_opts, sheet_urls,
        script_nodes, img_nodes);
    fetch_linked_stylesheets(page, sheet_urls);
    run_page_scripts(page, script_nodes);

    /* HTML §6.6.3 Autofocus flush after initial parsing/script execution */
    if (page->document != nullptr && page->focused_node == GRAVITY_NODE_INVALID) {
        std::vector<GravityNodeId> af_stk{gravity_document_root(page->document)};
        GravityNodeId af_target = GRAVITY_NODE_INVALID;
        while (!af_stk.empty()) {
            const GravityNodeId nid = af_stk.back();
            af_stk.pop_back();
            if (nid == GRAVITY_NODE_INVALID) continue;
            if (gravity_dom_node_kind(page->document, nid) == GRAVITY_NODE_ELEMENT &&
                node_has_attr_ci(page->document, nid, "autofocus") &&
                is_node_focusable(page->document, nid)) {
                af_target = nid;
                break;
            }
            for (GravityNodeId c = gravity_dom_node_last_child(page->document, nid);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_prev_sibling(page->document, c)) {
                af_stk.push_back(c);
            }
        }
        if (af_target != GRAVITY_NODE_INVALID) {
            page->focused_node = af_target;
            page->focus_visible = true;
            gravity_dom_set_focused_node(page->document, af_target);
            gravity_dom_set_focus_visible(page->document, true);
        }
    }

    sheet_urls.clear();
    script_nodes.clear();
    img_nodes.clear();
    collect_external_links_scripts_and_imgs(
        page->document, gravity_document_root(page->document), &media_opts, sheet_urls,
        script_nodes, img_nodes);
    fetch_and_decode_page_images(page, img_nodes);

    if (page->document == nullptr) return GRAVITY_OK;
    if (page->config.media_port.create_player != nullptr) {
        std::vector<GravityNodeId> stk{gravity_document_root(page->document)};
        while (!stk.empty()) {
            const GravityNodeId nid = stk.back();
            stk.pop_back();
            if (nid == GRAVITY_NODE_INVALID) continue;
            if (gravity_dom_node_kind(page->document, nid) == GRAVITY_NODE_ELEMENT) {
                const GravityStrSpan tag_sp = gravity_dom_node_tag_name(page->document, nid);
                const bool is_vid = gravity_str_eq_ascii_ci(tag_sp, {"video", 5U});
                const bool is_aud = gravity_str_eq_ascii_ci(tag_sp, {"audio", 5U});
                if (is_vid || is_aud) {
                    GravityStrSpan src_sp{};
                    if (gravity_dom_element_get_attr(page->document, nid, GRAVITY_ATOM_ATTR_SRC, &src_sp) &&
                        src_sp.length > 0U) {
                        void* pl = page->config.media_port.create_player(
                            src_sp.data, src_sp.length, is_vid,
                            page->config.media_port.port_ctx);
                        if (pl != nullptr) {
                            PageMediaBinding mb{nid, pl, 0U, 0U, {}, 0.0, 0.0};
                            page->media_bindings.push_back(std::move(mb));
                        }
                    }
                }
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(page->document, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(page->document, ch)) {
                stk.push_back(ch);
            }
        }
    }

    GravityStatus st = GRAVITY_OK;
    if (page->scripts != nullptr) {
        /* Resolve initial styles for @font-face discovery without paying for a throwaway full
           layout right before tick(0) runs load handlers and dynamic scripts; JS layout reads
           and gravity_page_render() flush layout lazily on demand. */
        std::vector<GravityCssStylesheet*> owned_sh;
        std::vector<const GravityCssStylesheet*> ordered_sh;
        std::vector<GravityNodeId> ordered_sc;
        GravityCssResolveOptions copts{};
        st = resolve_page_styles_only(page, owned_sh, ordered_sh, ordered_sc, copts, nullptr);
        for (GravityCssStylesheet* sh : owned_sh) gravity_css_stylesheet_destroy(sh);
        if (st == GRAVITY_OK) page->style_needs_layout = true;
    } else {
        st = rebuild_style_and_layout(page);
    }
    if (st != GRAVITY_OK) { return st; }
    if (page->config.font_loader_port.load_font != nullptr &&
        gravity_css_style_tree_font_face_count(page->styles) > 0U) {
        const size_t prev_loaded_fonts = page->loaded_fonts.size();
        fetch_and_load_page_fonts(page);
        if (page->loaded_fonts.size() > prev_loaded_fonts) {
            GravityStatus st2 = GRAVITY_OK;
            if (page->scripts != nullptr) {
                std::vector<GravityCssStylesheet*> owned_sh2;
                std::vector<const GravityCssStylesheet*> ordered_sh2;
                std::vector<GravityNodeId> ordered_sc2;
                GravityCssResolveOptions copts2{};
                st2 = resolve_page_styles_only(page, owned_sh2, ordered_sh2, ordered_sc2, copts2, nullptr);
                for (GravityCssStylesheet* sh : owned_sh2) gravity_css_stylesheet_destroy(sh);
                if (st2 == GRAVITY_OK) page->style_needs_layout = true;
            } else {
                st2 = rebuild_style_and_layout(page);
            }
            if (st2 != GRAVITY_OK) return st2;
        }
    }
    page->load_clock_ms = current_clock_ms(page);
    gravity_dom_clear_dirty_subtree(page->document, gravity_document_root(page->document));
    const GravityStatus tst = gravity_page_tick(page, 0U);
    if (tst != GRAVITY_OK) return tst;
    if (page->scripts != nullptr && gravity_page_pending_task_count(page) > 0U) {
        /* Async scripts/timers are still queued to hydrate the page; defer software rasterization
           until the caller renders or ticks settle cleanly. */
        page->layout_needs_paint = true;
        return GRAVITY_OK;
    }
    return gravity_page_render(page);
}

extern "C" {

GravityStatus gravity_page_load_html(GravityPage* page,
                                     const uint8_t* html_bytes,
                                     size_t html_len,
                                     const char* base_url_utf8,
                                     size_t base_url_len) {
    return load_page_html_impl(page, html_bytes, html_len, base_url_utf8, base_url_len, {});
}

GravityStatus gravity_page_navigate(GravityPage* page,
                                    const char* url_utf8,
                                    size_t url_len) {
    if (page == nullptr || url_utf8 == nullptr || url_len == 0U ||
        page->config.transport.execute == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityHttpRequest* req = nullptr;
    GravityStatus st = gravity_net_request_create(GRAVITY_HTTP_GET, url_utf8, url_len,
                                                  page->allocator, &req);
    if (st != GRAVITY_OK) return st;
    gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_NAVIGATE, GRAVITY_CREDENTIALS_SAME_ORIGIN);

    GravityHttpResponse* resp = nullptr;
    st = gravity_net_fetch(req, &page->config.transport, page->allocator, &resp);
    if (st != GRAVITY_OK) {
        gravity_net_request_destroy(req);
        return st;
    }

    gravity_csp_destroy(page->csp);
    page->csp = nullptr;
    page->referrer_policy = GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    GravityStrSpan csp_val{}, ref_val{};
    if (gravity_net_response_get_header(resp, "content-security-policy", 23U, &csp_val) &&
        csp_val.length > 0U) {
        gravity_csp_parse(csp_val.data, csp_val.length, gravity_net_request_url(req),
                          page->allocator, &page->csp);
    }
    if (gravity_net_response_get_header(resp, "referrer-policy", 15U, &ref_val) &&
        ref_val.length > 0U) {
        page->referrer_policy =
            gravity_net_referrer_policy_from_header(ref_val.data, ref_val.length);
    }

    const GravityStrSpan href = gravity_url_href(gravity_net_request_url(req));
    std::string ct = "text/html";
    std::string transport_charset;
    GravityStrSpan ct_val{};
    if (gravity_net_response_get_header(resp, "content-type", 12U, &ct_val) && ct_val.length > 0U) {
        const std::string parsed_ct = normalize_mime_sv({ct_val.data, ct_val.length});
        if (!parsed_ct.empty() && parsed_ct != "application/octet-stream") ct = parsed_ct;
        const GravityEncodingId enc =
            gravity_encoding_extract_from_content_type(ct_val.data, ct_val.length);
        if (enc != GRAVITY_ENC_UNKNOWN) {
            const char* enc_name = gravity_encoding_name(enc);
            if (enc_name != nullptr) transport_charset = enc_name;
        }
    } else if (href.data != nullptr) {
        const std::string_view hsv(href.data, href.length);
        const size_t q = hsv.find_first_of("?#");
        const std::string_view p = (q != std::string_view::npos) ? hsv.substr(0U, q) : hsv;
        if (p.ends_with(".xhtml")) ct = "application/xhtml+xml";
        else if (p.ends_with(".xml")) ct = "application/xml";
        else if (p.ends_with(".svg")) ct = "image/svg+xml";
    }
    size_t body_len = 0U;
    const uint8_t* body = gravity_net_response_body(resp, &body_len);
    GravityStatus load_st = GRAVITY_OK;
    if (is_xml_mime_sv(ct)) {
        load_st = load_page_bytes_with_mime(page, body, body_len, href.data, href.length, ct);
        if (load_st == GRAVITY_OK) {
            load_st = rebuild_style_and_layout(page);
            if (load_st == GRAVITY_OK) {
                page->load_clock_ms = current_clock_ms(page);
                gravity_dom_clear_dirty_subtree(page->document, gravity_document_root(page->document));
                load_st = gravity_page_tick(page, 0U);
                if (load_st == GRAVITY_OK) load_st = gravity_page_render(page);
            }
        }
    } else {
        load_st = load_page_html_impl(page, body, body_len, href.data, href.length, transport_charset);
        if (load_st == GRAVITY_OK && !ct.empty()) page->document_content_type = ct;
    }

    gravity_net_response_destroy(resp);
    gravity_net_request_destroy(req);
    return load_st;
}

GravityStatus gravity_page_resize(GravityPage* page, uint32_t width, uint32_t height) {
    if (page == nullptr || width == 0U || height == 0U) return GRAVITY_ERR_INVALID_ARG;
    if (width != page->config.viewport_width || height != page->config.viewport_height) {
        GravityFramebuffer* next_fb = nullptr;
        const GravityStatus fbs =
            gravity_framebuffer_create(width, height, page->allocator, &next_fb);
        if (fbs != GRAVITY_OK) return fbs;
        gravity_framebuffer_destroy(page->framebuffer);
        page->framebuffer = next_fb;
        page->config.viewport_width = width;
        page->config.viewport_height = height;
        page->fb_rendered_valid = false;
        page->prev_dl_cmd_hashes.clear();
        page->prev_dl_cmd_rects.clear();
    }
    if (page->document == nullptr) return GRAVITY_OK;
    const GravityStatus st = rebuild_style_and_layout(page);
    if (st != GRAVITY_OK) return st;
    return gravity_page_render(page);
}

GravityStatus gravity_page_render(GravityPage* page) {
    if (page == nullptr || page->framebuffer == nullptr) {
        return GRAVITY_ERR_INVALID_STATE;
    }
    if (page->document != nullptr) {
        const GravityNodeId root_r = gravity_document_root(page->document);
        const uint32_t dflags = gravity_dom_node_dirty_flags(page->document, root_r);
        if (page->style_needs_layout || page->layout_needs_paint || page->layout == nullptr ||
            dflags != GRAVITY_DIRTY_NONE) {
            const bool reuse_st = (page->styles != nullptr && !page->style_needs_layout &&
                                   (dflags & GRAVITY_DIRTY_STYLE) == 0U);
            const GravityStatus rst = rebuild_style_and_layout_impl(page, true, reuse_st);
            if (rst != GRAVITY_OK) return rst;
            gravity_dom_clear_dirty_subtree(page->document, root_r);
        }
    }
    if (page->display_list == nullptr && page->layout != nullptr) {
        sync_and_render_subframes(page);
        std::vector<GravityNodeImageBinding> img_bindings;
        collect_page_image_bindings(page, nullptr, &img_bindings);
        const GravityStatus dls = gravity_paint_build_display_list_chrome(
            page->layout, img_bindings.empty() ? nullptr : img_bindings.data(), img_bindings.size(),
            page->config.enable_scrollbar_chrome, page->allocator, &page->display_list);
        if (dls != GRAVITY_OK) return dls;
        page->layout_needs_paint = false;
    }
    if (page->display_list == nullptr) {
        return GRAVITY_ERR_INVALID_STATE;
    }
    const uint8_t clr_ch = page->transparent_fb ? 0U : static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
    const uint32_t clear_rgba =
        (static_cast<uint32_t>(clr_ch) << 24U) | (static_cast<uint32_t>(clr_ch) << 16U) |
        (static_cast<uint32_t>(clr_ch) << 8U) | static_cast<uint32_t>(clr_ch);
    GravityRasterizeOptions ropts{};
    ropts.glyph_port = !page->loaded_fonts.empty() ? page_composite_glyph_port(page)
                                                   : page->config.glyph_port;
    ropts.job_system = page->config.job_system;
    ropts.image_resample_filter = page->config.image_resample_filter;
    ropts.enable_subpixel_glyphs = page->config.enable_subpixel_glyphs;

    const size_t cmd_count = gravity_display_list_command_count(page->display_list);
    std::vector<uint64_t> cur_hashes(cmd_count, 0ULL);
    std::vector<GravityRect> cur_rects(cmd_count, GravityRect{});
    uint64_t dl_sig = fnv1a_mix_val(kPageFnvOffset, page->image_content_epoch);
    bool has_scope_ops = false;
    bool has_opaque_root_bg = false;
    const float vp_w = static_cast<float>(page->config.viewport_width);
    const float vp_h = static_cast<float>(page->config.viewport_height);
    for (size_t i = 0U; i < cmd_count; ++i) {
        GravityPaintCommand cmd{};
        if (!gravity_display_list_get_command(page->display_list, i, &cmd)) continue;
        if (is_scope_stack_paint_op(cmd.kind) || cmd.transform.has_transform ||
            cmd.transform_3d.has_3d || cmd.filter.blur_px > 0.0F) {
            has_scope_ops = true;
        }
        constexpr float kOpaqueAlphaThreshold = 1.0F;
        if (i == 0U && cmd.kind == GRAVITY_PAINT_FILL_RECT &&
            cmd.color.a == static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX) &&
            cmd.opacity >= kOpaqueAlphaThreshold &&
            cmd.blend_mode == GRAVITY_BLEND_NORMAL &&
            !cmd.has_mask && cmd.filter.blur_px <= 0.0F &&
            !cmd.transform.has_transform && !cmd.transform_3d.has_3d &&
            cmd.radii.top_left <= 0.0F && cmd.radii.top_right <= 0.0F &&
            cmd.radii.bottom_right <= 0.0F && cmd.radii.bottom_left <= 0.0F &&
            cmd.rect.x <= 0.0F && cmd.rect.y <= 0.0F &&
            cmd.rect.x + cmd.rect.width >= vp_w && cmd.rect.y + cmd.rect.height >= vp_h) {
            has_opaque_root_bg = true;
        }
        const uint64_t ch = hash_paint_command_full(cmd);
        cur_hashes[i] = ch;
        cur_rects[i] = compute_paint_command_visual_bounds(cmd);
        dl_sig = fnv1a_mix_val(dl_sig, ch);
    }

    const bool incremental_ok =
        !page->config.disable_incremental_layout && page->fb_rendered_valid &&
        clear_rgba == page->rendered_clear_rgba &&
        ropts.image_resample_filter == page->rendered_resample_filter &&
        ropts.enable_subpixel_glyphs == page->rendered_subpixel_glyphs;

    if (incremental_ok && dl_sig == page->rendered_dl_signature &&
        cmd_count == page->prev_dl_cmd_hashes.size()) {
        page->last_damage = GravityDamageRegion{GravityRect{0.0F, 0.0F, 0.0F, 0.0F}, true, 0U};
        return GRAVITY_OK;
    }

    auto compute_diff_bounds = [&]() noexcept -> GravityRect {
        if (!incremental_ok || has_scope_ops || cmd_count == 0U ||
            cmd_count != page->prev_dl_cmd_hashes.size()) {
            return GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        }
        float min_x = vp_w;
        float min_y = vp_h;
        float max_x = 0.0F;
        float max_y = 0.0F;
        bool any_diff = false;
        auto expand = [&](const GravityRect& r) noexcept {
            if (r.width <= 0.0F || r.height <= 0.0F) return;
            min_x = std::min(min_x, r.x - kIncrementalDamagePadPx);
            min_y = std::min(min_y, r.y - kIncrementalDamagePadPx);
            max_x = std::max(max_x, r.x + r.width + kIncrementalDamagePadPx);
            max_y = std::max(max_y, r.y + r.height + kIncrementalDamagePadPx);
            any_diff = true;
        };
        for (size_t i = 0U; i < cmd_count; ++i) {
            if (cur_hashes[i] == page->prev_dl_cmd_hashes[i]) continue;
            expand(cur_rects[i]);
            expand(page->prev_dl_cmd_rects[i]);
        }
        if (!any_diff) return GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        min_x = std::clamp(std::floor(min_x), 0.0F, vp_w);
        min_y = std::clamp(std::floor(min_y), 0.0F, vp_h);
        max_x = std::clamp(std::ceil(max_x), 0.0F, vp_w);
        max_y = std::clamp(std::ceil(max_y), 0.0F, vp_h);
        return GravityRect{min_x, min_y, std::max(0.0F, max_x - min_x), std::max(0.0F, max_y - min_y)};
    };

    const GravityRect diff_clip = compute_diff_bounds();
    if (incremental_ok && has_opaque_root_bg &&
        diff_clip.width > 0.0F && diff_clip.height > 0.0F &&
        (diff_clip.width * diff_clip.height) < (vp_w * vp_h * kIncrementalPartialRepaintAreaRatio)) {
        const GravityStatus pst =
            gravity_paint_rasterize_ex(page->display_list, &diff_clip, &ropts, page->framebuffer);
        if (pst == GRAVITY_OK) {
            page->rendered_dl_signature = dl_sig;
            page->prev_dl_cmd_hashes = std::move(cur_hashes);
            page->prev_dl_cmd_rects = std::move(cur_rects);
            page->last_damage = make_clamped_damage_region(
                diff_clip, page->config.viewport_width, page->config.viewport_height);
        }
        return pst;
    }

    gravity_framebuffer_clear(
        page->framebuffer,
        GravityCssColor{clr_ch, clr_ch, clr_ch, clr_ch});
    const GravityStatus rst =
        gravity_paint_rasterize_ex(page->display_list, nullptr, &ropts, page->framebuffer);
    if (rst == GRAVITY_OK) {
        const GravityRect full_vp_rect{0.0F, 0.0F, vp_w, vp_h};
        if (!incremental_ok) {
            page->last_damage = make_clamped_damage_region(
                full_vp_rect, page->config.viewport_width, page->config.viewport_height);
        } else if (page->last_damage.is_empty) {
            const GravityRect effective_bounds =
                (diff_clip.width > 0.0F && diff_clip.height > 0.0F) ? diff_clip : full_vp_rect;
            page->last_damage = make_clamped_damage_region(
                effective_bounds, page->config.viewport_width, page->config.viewport_height);
        } else {
            page->last_damage = make_clamped_damage_region(
                page->last_damage.bounds, page->config.viewport_width, page->config.viewport_height);
        }
        page->fb_rendered_valid = true;
        page->rendered_dl_signature = dl_sig;
        page->rendered_clear_rgba = clear_rgba;
        page->rendered_resample_filter = ropts.image_resample_filter;
        page->rendered_subpixel_glyphs = ropts.enable_subpixel_glyphs;
        page->prev_dl_cmd_hashes = std::move(cur_hashes);
        page->prev_dl_cmd_rects = std::move(cur_rects);
    }
    return rst;
}

GravityStatus gravity_page_invalidate_and_relayout(GravityPage* page) {
    GravityDocument* doc =
        (page != nullptr && page->active_parsing_doc != nullptr)
            ? page->active_parsing_doc
            : gravity_page_document_mut(page);
    if (page == nullptr || doc == nullptr) return GRAVITY_ERR_INVALID_STATE;
    const GravityNodeId root = gravity_document_root(doc);
    const uint32_t dirty = gravity_dom_node_dirty_flags(doc, root);
    if (dirty == GRAVITY_DIRTY_NONE && !page->style_needs_layout && !page->layout_needs_paint &&
        page->styles != nullptr && page->layout != nullptr && page->display_list != nullptr) {
        page->last_damage =
            GravityDamageRegion{GravityRect{0.0F, 0.0F, 0.0F, 0.0F}, true, 0U};
        return GRAVITY_OK;
    }

    if ((dirty & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) == 0U &&
        (dirty & GRAVITY_DIRTY_PAINT) != 0U && page->layout != nullptr) {
        gravity_display_list_destroy(page->display_list);
        page->display_list = nullptr;
        std::vector<GravityNodeImageBinding> img_bindings;
        collect_page_image_bindings(page, nullptr, &img_bindings);
        const GravityStatus dls = gravity_paint_build_display_list_ex(
            page->layout, img_bindings.empty() ? nullptr : img_bindings.data(), img_bindings.size(),
            page->allocator, &page->display_list);
        if (dls != GRAVITY_OK) return dls;
        page->last_damage = GravityDamageRegion{
            GravityRect{0.0F, 0.0F, static_cast<float>(page->config.viewport_width),
                        static_cast<float>(page->config.viewport_height)},
            false, 1U};
        gravity_dom_clear_dirty_subtree(doc, root);
        return gravity_page_render(page);
    }

    const GravityStatus st = rebuild_style_and_layout(page);
    if (st != GRAVITY_OK) return st;
    gravity_dom_clear_dirty_subtree(doc, root);
    return gravity_page_render(page);
}

const GravityDocument* gravity_page_document(const GravityPage* page) {
    if (page == nullptr) return nullptr;
    return page->document != nullptr ? page->document : page->active_parsing_doc;
}
GravityDocument* gravity_page_document_mut(GravityPage* page) {
    if (page == nullptr) return nullptr;
    return page->document != nullptr ? page->document : page->active_parsing_doc;
}
const GravityUrl* gravity_page_url(const GravityPage* page) {
    return page != nullptr ? page->url : nullptr;
}
const GravityStyleTree* gravity_page_styles(const GravityPage* page) {
    return page != nullptr ? page->styles : nullptr;
}
const GravityLayoutTree* gravity_page_layout(const GravityPage* page) {
    return page != nullptr ? page->layout : nullptr;
}
const GravityDisplayList* gravity_page_display_list(const GravityPage* page) {
    if (page == nullptr) return nullptr;
    auto* mut_page = const_cast<GravityPage*>(page);
    if (mut_page->document != nullptr &&
        (mut_page->layout_needs_paint || mut_page->style_needs_layout ||
         mut_page->layout == nullptr || mut_page->display_list == nullptr)) {
        (void)gravity_page_render(mut_page);
    }
    return page->display_list;
}
const GravityFramebuffer* gravity_page_framebuffer(const GravityPage* page) {
    if (page == nullptr) return nullptr;
    auto* mut_page = const_cast<GravityPage*>(page);
    if (mut_page->document != nullptr &&
        (mut_page->layout_needs_paint || mut_page->style_needs_layout ||
         mut_page->layout == nullptr || mut_page->display_list == nullptr ||
         !mut_page->fb_rendered_valid)) {
        (void)gravity_page_render(mut_page);
    }
    return page->framebuffer;
}
GravityDamageRegion gravity_page_last_damage(const GravityPage* page) {
    return page != nullptr ? page->last_damage : GravityDamageRegion{};
}

GravityNodeId gravity_page_query_selector(const GravityPage* page,
                                          const char* selector_utf8,
                                          size_t selector_len) {
    const GravityDocument* doc = gravity_page_document(page);
    if (doc == nullptr || selector_utf8 == nullptr || selector_len == 0U) {
        return GRAVITY_NODE_INVALID;
    }
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(selector_utf8, selector_len, page->allocator, &sel) !=
        GRAVITY_OK) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId found = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
    gravity_css_selector_destroy(sel);
    return found;
}

GravityNodeId gravity_page_hit_test(const GravityPage* page, float x_px, float y_px) {
    if (page == nullptr || page->layout == nullptr) return GRAVITY_NODE_INVALID;
    return gravity_layout_hit_test(page->layout, x_px, y_px);
}

} /* extern "C" */

namespace {

bool node_has_attr_ci(const GravityDocument* doc, GravityNodeId node, std::string_view name) {
    GravityAtomTable* atoms = gravity_document_atoms(const_cast<GravityDocument*>(doc));
    const GravityAtom a = gravity_atom_lookup(atoms, name.data(), name.size());
    return a != GRAVITY_ATOM_INVALID && gravity_dom_element_has_attr(doc, node, a);
}

bool node_get_attr_ci(const GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      GravityStrSpan* out_sp) {
    GravityAtomTable* atoms = gravity_document_atoms(const_cast<GravityDocument*>(doc));
    const GravityAtom a = gravity_atom_lookup(atoms, name.data(), name.size());
    return a != GRAVITY_ATOM_INVALID && gravity_dom_element_get_attr(doc, node, a, out_sp);
}

void node_set_attr_ci(GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      std::string_view val) {
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom a = gravity_atom_intern_ascii_lower(atoms, name.data(), name.size());
    if (a != GRAVITY_ATOM_INVALID) {
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, a,
                                     val.data(), val.size());
    }
}

void node_remove_attr_ci(GravityDocument* doc, GravityNodeId node, std::string_view name) {
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom a = gravity_atom_lookup(atoms, name.data(), name.size());
    if (a != GRAVITY_ATOM_INVALID) gravity_dom_element_remove_attr(doc, node, a);
}

std::string get_control_type_lower(const GravityDocument* doc, GravityNodeId node) {
    GravityStrSpan t{};
    if (!gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_TYPE, &t) || t.data == nullptr) {
        return "text";
    }
    std::string out(t.data, t.length);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string get_control_value(const GravityDocument* doc, GravityNodeId node) {
    const GravityAtom tag = gravity_dom_node_local_name(doc, node);
    if (tag == GRAVITY_ATOM_TEXTAREA) {
        return node_text_concat(doc, node);
    }
    GravityStrSpan v{};
    if (node_get_attr_ci(doc, node, "value", &v) && v.data != nullptr) {
        return std::string(v.data, v.length);
    }
    return {};
}

bool is_node_focusable(const GravityDocument* doc, GravityNodeId node) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return false;
    }
    if (node_has_attr_ci(doc, node, "disabled")) return false;
    GravityStrSpan ti{};
    if (node_get_attr_ci(doc, node, "tabindex", &ti) && ti.length > 0U) {
        return true;
    }
    const GravityAtom tag = gravity_dom_node_local_name(doc, node);
    if (tag == GRAVITY_ATOM_INPUT || tag == GRAVITY_ATOM_TEXTAREA ||
        tag == GRAVITY_ATOM_SELECT || tag == GRAVITY_ATOM_BUTTON) {
        return true;
    }
    return tag == GRAVITY_ATOM_A && gravity_dom_element_has_attr(doc, node, GRAVITY_ATOM_ATTR_HREF);
}

GravityNodeId find_owning_form(const GravityDocument* doc, GravityNodeId ctrl) {
    const GravityNodeId owned = gravity_dom_form_owner(doc, ctrl);
    if (owned != GRAVITY_NODE_INVALID) return owned;
    for (GravityNodeId p = gravity_dom_node_parent(doc, ctrl); p != GRAVITY_NODE_INVALID;
         p = gravity_dom_node_parent(doc, p)) {
        if (gravity_dom_node_kind(doc, p) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_local_name(doc, p) == GRAVITY_ATOM_FORM) {
            return p;
        }
    }
    return GRAVITY_NODE_INVALID;
}

bool validate_single_control(const GravityDocument* doc, GravityNodeId ctrl) {
    if (doc == nullptr || ctrl == GRAVITY_NODE_INVALID ||
        node_has_attr_ci(doc, ctrl, "disabled")) {
        return true;
    }
    const GravityAtom tag = gravity_dom_node_local_name(doc, ctrl);
    if (tag != GRAVITY_ATOM_INPUT && tag != GRAVITY_ATOM_TEXTAREA && tag != GRAVITY_ATOM_SELECT) {
        return true;
    }
    const std::string ctype = (tag == GRAVITY_ATOM_INPUT) ? get_control_type_lower(doc, ctrl) : "text";
    if (ctype == "hidden" || ctype == "submit" || ctype == "button" || ctype == "reset") return true;

    const std::string val = get_control_value(doc, ctrl);
    const bool required = node_has_attr_ci(doc, ctrl, "required");
    if (ctype == "checkbox" || ctype == "radio") {
        if (required && !node_has_attr_ci(doc, ctrl, "checked")) return false;
        return true;
    }
    if (required && val.empty()) return false;
    if (val.empty()) return true;

    auto parse_int_attr = [&](std::string_view aname, int& out_v) -> bool {
        GravityStrSpan sp{};
        if (!node_get_attr_ci(doc, ctrl, aname, &sp) || sp.length == 0U) return false;
        const std::string s(sp.data, sp.length);
        out_v = std::atoi(s.c_str());
        return true;
    };
    int minlen = 0, maxlen = 0;
    if (parse_int_attr("minlength", minlen) && minlen > 0 && val.size() < static_cast<size_t>(minlen)) {
        return false;
    }
    if (parse_int_attr("maxlength", maxlen) && maxlen >= 0 && val.size() > static_cast<size_t>(maxlen)) {
        return false;
    }
    if (ctype == "email") {
        const size_t at_pos = val.find('@');
        if (at_pos == std::string::npos || at_pos == 0U || at_pos + 1U >= val.size()) return false;
    } else if (ctype == "url") {
        GravityUrl* u = nullptr;
        if (gravity_url_parse(val.data(), val.size(), nullptr, nullptr, &u) != GRAVITY_OK) return false;
        gravity_url_destroy(u);
    } else if (ctype == "number") {
        const double num = std::atof(val.c_str());
        GravityStrSpan mn{}, mx{};
        if (node_get_attr_ci(doc, ctrl, "min", &mn) && mn.length > 0U &&
            num < std::atof(std::string(mn.data, mn.length).c_str())) {
            return false;
        }
        if (node_get_attr_ci(doc, ctrl, "max", &mx) && mx.length > 0U &&
            num > std::atof(std::string(mx.data, mx.length).c_str())) {
            return false;
        }
    }
    return true;
}

std::string percent_encode_form_component(std::string_view s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (const unsigned char ch : s) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '*') {
            out.push_back(static_cast<char>(ch));
        } else if (ch == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(kHex[(ch >> 4U) & 0x0FU]);
            out.push_back(kHex[ch & 0x0FU]);
        }
    }
    return out;
}

GravityStatus trigger_form_submission(GravityPage* page, GravityNodeId form_node) {
    if (page == nullptr || page->document == nullptr || form_node == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (!gravity_page_check_form_validity(page, form_node)) {
        GravityDomEvent inv{};
        inv.type = kEventInvalid.data();
        inv.type_len = kEventInvalid.size();
        gravity_dom_dispatch_event(page->document, form_node, &inv);
        return GRAVITY_OK;
    }
    GravityDomEvent sub{};
    sub.type = kEventSubmit.data();
    sub.type_len = kEventSubmit.size();
    sub.bubbles = true;
    sub.cancelable = true;
    sub.composed = true;
    const bool not_canceled = gravity_dom_dispatch_event(page->document, form_node, &sub);
    if (!not_canceled || sub.default_prevented) return GRAVITY_OK;

    /* HTML §8.1.8.1: only execute inline `onsubmit` here when the injected script runtime does
       not itself bind content-attribute event handlers onto DOM listeners. */
    if (page->scripts != nullptr && !script_runtime_binds_dom_event_handlers(page)) {
        GravityStrSpan onsub{};
        if (node_get_attr_ci(page->document, form_node, kAttrOnSubmit, &onsub) &&
            onsub.data != nullptr && onsub.length > 0U) {
            (void)gravity_script_execute_typed(page->scripts, onsub.data, onsub.length,
                                               nullptr, false, false, false);
            if (inline_handler_has_cancel_directive(std::string_view(onsub.data, onsub.length))) {
                return GRAVITY_OK;
            }
        }
    }
    if (page->config.transport.execute == nullptr) return GRAVITY_OK;

    GravityStrSpan action_sp{}, method_sp{};
    const bool has_action = node_get_attr_ci(page->document, form_node, "action", &action_sp);
    const bool has_method = node_get_attr_ci(page->document, form_node, "method", &method_sp);
    const bool is_post = has_method && gravity_str_eq_ascii_ci(method_sp, {"post", 4U});

    GravityOwnedBuffer encoded{};
    const GravityStatus sst = gravity_page_serialize_form(page, form_node, page->allocator, &encoded);
    if (sst != GRAVITY_OK) return sst;

    const GravityStrSpan base_href =
        page->url != nullptr ? gravity_url_href(page->url) : GravityStrSpan{"about:blank", 11U};
    std::string raw_action =
        (has_action && action_sp.length > 0U)
            ? std::string(action_sp.data, action_sp.length)
            : std::string(base_href.data, base_href.length);
    if (!is_post && encoded.length > 0U) {
        raw_action.push_back(raw_action.find('?') == std::string::npos ? '?' : '&');
        raw_action.append(reinterpret_cast<const char*>(encoded.data), encoded.length);
    }

    GravityUrl* target_url = nullptr;
    if (gravity_url_parse(raw_action.data(), raw_action.size(), page->url, page->allocator, &target_url) !=
        GRAVITY_OK) {
        gravity_owned_buffer_free(&encoded);
        return GRAVITY_OK;
    }
    const GravityStrSpan href = gravity_url_href(target_url);
    GravityHttpRequest* req = nullptr;
    GravityStatus req_st = gravity_net_request_create(
        is_post ? GRAVITY_HTTP_POST : GRAVITY_HTTP_GET, href.data, href.length, page->allocator, &req);
    gravity_url_destroy(target_url);
    if (req_st == GRAVITY_OK && req != nullptr) {
        if (is_post && encoded.length > 0U) {
            (void)gravity_net_request_set_body(req, encoded.data, encoded.length);
        }
        GravityHttpResponse* resp = nullptr;
        if (gravity_net_fetch(req, &page->config.transport, page->allocator, &resp) == GRAVITY_OK) {
            size_t bl = 0U;
            const uint8_t* bd = gravity_net_response_body(resp, &bl);
            if (bd != nullptr && bl > 0U) {
                const GravityStrSpan final_href = gravity_url_href(gravity_net_request_url(req));
                (void)gravity_page_load_html(page, bd, bl, final_href.data, final_href.length);
            }
            gravity_net_response_destroy(resp);
        }
        gravity_net_request_destroy(req);
    }
    gravity_owned_buffer_free(&encoded);
    return GRAVITY_OK;
}

} /* namespace */

extern "C" {

GravityStatus gravity_page_tick(GravityPage* page, uint64_t advance_ms) {
    if (page == nullptr) return GRAVITY_ERR_INVALID_ARG;
    page->virtual_clock_ms += advance_ms;
    const uint64_t now = current_clock_ms(page);

    /* 1. Flush any queued async scripts & execute dynamically inserted <script>/<link> elements */
    if (page->scripts != nullptr && gravity_script_pending_async_count(page->scripts) > 0U) {
        const GravityStatus ast = gravity_script_flush_async_queue(page->scripts);
        if (ast != GRAVITY_OK) return ast;
    }
    const uint64_t pre_dyn_epoch =
        (page->document != nullptr) ? gravity_dom_style_epoch(page->document) : 0ULL;
    const size_t pre_dyn_nodes =
        (page->document != nullptr) ? gravity_document_node_count(page->document) : 0U;
    if (page->document != nullptr && !page_subresource_budget_exceeded(page) &&
        (pre_dyn_nodes != page->last_dyn_script_scan_nodes || pre_dyn_epoch != page->style_cache_key.dom_style_epoch)) {
        for (size_t wave = 0U; wave < kMaxDynamicScriptWaves; ++wave) {
            if (page_subresource_budget_exceeded(page)) break;
            if (!execute_dynamic_scripts_and_links(page)) break;
        }
    }

    /* 2. Complete any pending async fetches (parallelized across bounded workers, delivered in order) */
    if (page->scripts != nullptr && !page->pending_fetches.empty()) {
        std::vector<PagePendingFetch> batch = std::move(page->pending_fetches);
        page->pending_fetches.clear();

        struct PreparedTickFetch {
            bool do_network = false;
            GravityStatus preset_status_code = GRAVITY_ERR_INVALID_STATE;
            uint16_t preset_http_status = 0U;
            std::vector<uint8_t> preset_bytes;
            std::string resolved_href;
            std::string origin_href;
            std::string referrer_href;
            GravityHttpMethod method = GRAVITY_HTTP_GET;
            GravityCredentialsMode credentials = GRAVITY_CREDENTIALS_SAME_ORIGIN;
            GravityReferrerPolicy referrer_policy = GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
            bool is_opaque_origin = false;
        };
        struct TickFetchOutcome {
            GravityStatus st = GRAVITY_ERR_INVALID_STATE;
            uint16_t http_status = 0U;
            std::vector<uint8_t> bytes;
        };

        std::string page_url_href;
        if (page->url != nullptr) {
            const GravityStrSpan sp = gravity_url_href(page->url);
            if (sp.data != nullptr && sp.length > 0U) page_url_href.assign(sp.data, sp.length);
        }
        const bool default_opaque_origin = page_has_opaque_origin(page);
        std::vector<PreparedTickFetch> tasks(batch.size());
        size_t network_task_count = 0U;
        for (size_t i = 0U; i < batch.size(); ++i) {
            const PagePendingFetch& pf = batch[i];
            PreparedTickFetch& tk = tasks[i];
            std::vector<uint8_t> data_bytes;
            if (pf.url.starts_with("data:") && try_extract_data_uri(pf.url, data_bytes)) {
                tk.preset_status_code = GRAVITY_OK;
                tk.preset_http_status = GRAVITY_HTTP_STATUS_OK;
                tk.preset_bytes = std::move(data_bytes);
                continue;
            }
            if (page->config.transport.execute == nullptr) {
                tk.preset_status_code = GRAVITY_ERR_INVALID_STATE;
                continue;
            }
            GravityUrl* base_url = page->url;
            GravityUrl* owned_base = nullptr;
            if (pf.has_custom_origin && !pf.custom_origin_url.empty()) {
                if (gravity_url_parse(pf.custom_origin_url.data(), pf.custom_origin_url.size(),
                                      nullptr, page->allocator, &owned_base) == GRAVITY_OK) {
                    base_url = owned_base;
                }
            }
            GravityUrl* resolved = nullptr;
            const GravityStatus pst =
                gravity_url_parse(pf.url.data(), pf.url.size(), base_url, page->allocator, &resolved);
            if (pst != GRAVITY_OK) {
                tk.preset_status_code = pst;
            } else if (page->csp != nullptr &&
                       !gravity_csp_allows_url(page->csp, GRAVITY_CSP_CONNECT_SRC, resolved)) {
                tk.preset_status_code = GRAVITY_ERR_SECURITY_BLOCKED;
            } else {
                const GravityStrSpan href = gravity_url_href(resolved);
                if (href.data != nullptr && href.length > 0U) {
                    tk.resolved_href.assign(href.data, href.length);
                }
                if (pf.method == "POST" || pf.method == "post") tk.method = GRAVITY_HTTP_POST;
                else if (pf.method == "PUT" || pf.method == "put") tk.method = GRAVITY_HTTP_PUT;
                else if (pf.method == "DELETE" || pf.method == "delete") tk.method = GRAVITY_HTTP_DELETE;
                tk.credentials =
                    (pf.credentials_mode <= static_cast<uint8_t>(GRAVITY_CREDENTIALS_INCLUDE))
                        ? static_cast<GravityCredentialsMode>(pf.credentials_mode)
                        : GRAVITY_CREDENTIALS_SAME_ORIGIN;
                tk.is_opaque_origin =
                    pf.has_custom_origin ? pf.custom_opaque_origin : default_opaque_origin;
                if (base_url != nullptr) {
                    const GravityStrSpan bsp = gravity_url_href(base_url);
                    if (bsp.data != nullptr && bsp.length > 0U) {
                        tk.referrer_href.assign(bsp.data, bsp.length);
                        tk.origin_href = tk.referrer_href;
                    }
                } else if (!page_url_href.empty()) {
                    tk.referrer_href = page_url_href;
                    tk.origin_href = page_url_href;
                }
                tk.referrer_policy =
                    pf.has_referrer_policy ? pf.referrer_policy : page->referrer_policy;
                tk.do_network = true;
                ++network_task_count;
            }
            if (resolved != nullptr) gravity_url_destroy(resolved);
            if (owned_base != nullptr) gravity_url_destroy(owned_base);
        }

        std::vector<TickFetchOutcome> outcomes(batch.size());
        const bool has_tick_deadline = (page->config.subresource_budget_ms > 0U);
        const auto tick_deadline =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(page->config.subresource_budget_ms);
        const GravityTransportPort transport = page->config.transport;
        const GravityAllocator* alloc = page->allocator;

        auto exec_one = [&](size_t idx) {
            const PreparedTickFetch& tk = tasks[idx];
            const PagePendingFetch& pf = batch[idx];
            TickFetchOutcome& out = outcomes[idx];
            if (!tk.do_network) {
                out.st = tk.preset_status_code;
                out.http_status = tk.preset_http_status;
                out.bytes = tk.preset_bytes;
                return;
            }
            if (has_tick_deadline && std::chrono::steady_clock::now() >= tick_deadline) {
                out.st = GRAVITY_ERR_IO;
                return;
            }
            GravityHttpRequest* req = nullptr;
            out.st = gravity_net_request_create(
                tk.method, tk.resolved_href.data(), tk.resolved_href.size(), alloc, &req);
            if (out.st != GRAVITY_OK) return;

            gravity_net_request_set_mode(req, GRAVITY_FETCH_MODE_CORS, tk.credentials);
            GravityUrl* origin_u = nullptr;
            GravityUrl* ref_u = nullptr;
            if (tk.is_opaque_origin) {
                (void)gravity_url_parse("about:blank", 11U, nullptr, alloc, &origin_u);
            } else if (!tk.origin_href.empty()) {
                (void)gravity_url_parse(tk.origin_href.data(), tk.origin_href.size(), nullptr,
                                        alloc, &origin_u);
            }
            if (!tk.referrer_href.empty()) {
                (void)gravity_url_parse(tk.referrer_href.data(), tk.referrer_href.size(), nullptr,
                                        alloc, &ref_u);
            }
            if (origin_u != nullptr) gravity_net_request_set_origin(req, origin_u);
            if (ref_u != nullptr) {
                gravity_net_request_set_referrer_url(req, ref_u);
                gravity_net_request_set_referrer_policy(req, tk.referrer_policy);
            }
            if (!pf.req_headers.empty()) {
                size_t hpos = 0U;
                while (hpos < pf.req_headers.size()) {
                    size_t hend = pf.req_headers.find('\n', hpos);
                    if (hend == std::string::npos) hend = pf.req_headers.size();
                    std::string_view line(pf.req_headers.data() + hpos, hend - hpos);
                    if (!line.empty() && line.back() == '\r') line.remove_suffix(1U);
                    const size_t colon = line.find(':');
                    if (colon != std::string_view::npos && colon > 0U) {
                        std::string_view hk = line.substr(0U, colon);
                        std::string_view hv = line.substr(colon + 1U);
                        while (!hk.empty() && (hk.back() == ' ' || hk.back() == '\t')) hk.remove_suffix(1U);
                        while (!hv.empty() && (hv.front() == ' ' || hv.front() == '\t')) hv.remove_prefix(1U);
                        if (!hk.empty()) {
                            (void)gravity_net_request_set_header(
                                req, hk.data(), hk.size(), hv.data(), hv.size());
                        }
                    }
                    hpos = (hend < pf.req_headers.size()) ? (hend + 1U) : pf.req_headers.size();
                }
            }
            if (!pf.req_body.empty()) {
                (void)gravity_net_request_set_body(req, pf.req_body.data(), pf.req_body.size());
            }
            GravityHttpResponse* resp = nullptr;
            out.st = gravity_net_fetch(req, &transport, alloc, &resp);
            if (out.st == GRAVITY_OK && resp != nullptr) {
                out.http_status = gravity_net_response_status(resp);
                size_t bl = 0U;
                const uint8_t* bd = gravity_net_response_body(resp, &bl);
                if (bd != nullptr && bl > 0U) {
                    out.bytes.assign(bd, bd + bl);
                }
                gravity_net_response_destroy(resp);
            }
            gravity_net_request_destroy(req);
            gravity_url_destroy(origin_u);
            gravity_url_destroy(ref_u);
        };

        const bool can_parallel =
            (network_task_count >= 2U &&
             (alloc == nullptr || alloc == gravity_default_allocator()));
        const size_t max_workers =
            (page->config.max_subresource_workers > 0U)
                ? static_cast<size_t>(page->config.max_subresource_workers)
                : kMaxParallelSubresourceFetches;
        const size_t n_workers = can_parallel
                                     ? std::min<size_t>(batch.size(), max_workers)
                                     : 1U;
        if (n_workers == 1U) {
            for (size_t i = 0U; i < batch.size(); ++i) exec_one(i);
        } else {
            std::atomic<size_t> next_fetch_idx{0U};
            std::vector<std::thread> workers;
            workers.reserve(n_workers);
            for (size_t w = 0U; w < n_workers; ++w) {
                workers.emplace_back([&]() {
                    while (true) {
                        const size_t i = next_fetch_idx.fetch_add(1U, std::memory_order_relaxed);
                        if (i >= batch.size()) break;
                        exec_one(i);
                    }
                });
            }
            for (std::thread& t : workers) t.join();
        }

        for (size_t i = 0U; i < batch.size(); ++i) {
            const PagePendingFetch& pf = batch[i];
            const TickFetchOutcome& out = outcomes[i];
            const uint8_t* data_ptr = out.bytes.empty() ? nullptr : out.bytes.data();
            const size_t data_len = out.bytes.size();
            if (pf.reply_worker_id > 0U) {
                const std::string res_json = build_worker_fetch_res_json(
                    pf.worker_fetch_cb_id, out.st == GRAVITY_OK, out.http_status, data_ptr, data_len);
                if (page->config.worker_port.post_message != nullptr) {
                    for (const auto& wb : page->workers) {
                        if (wb.worker_id == pf.reply_worker_id && !wb.terminated && wb.handle != nullptr) {
                            page->config.worker_port.post_message(
                                wb.handle, res_json.data(), res_json.size(),
                                page->config.worker_port.port_ctx);
                            break;
                        }
                    }
                }
            } else {
                gravity_script_resolve_fetch(
                    page->scripts, pf.callback_id, out.st, out.http_status, data_ptr, data_len);
            }
        }
        /* HTML §8.1.7.3: Perform a microtask checkpoint before dispatching subsequent inbox tasks. */
        gravity_script_pump_microtasks(page->scripts);
    }

    /* 2b. Deliver queued window.postMessage and Worker messages */
    if (page->scripts != nullptr && !page->frame_inbox.empty()) {
        std::vector<PageFrameMsg> msgs = std::move(page->frame_inbox);
        page->frame_inbox.clear();
        for (const auto& m : msgs) {
            gravity_script_dispatch_message(
                page->scripts, 0U, m.source_iframe_node, m.json.data(), m.json.size(), m.origin.data(),
                m.origin.size());
        }
    }
    if (page->scripts != nullptr) {
        std::vector<PageWorkerInboxMsg> wmsgs;
        {
            std::lock_guard<std::mutex> lk(page->worker_mu);
            wmsgs = std::move(page->worker_inbox);
            page->worker_inbox.clear();
        }
        for (const auto& wm : wmsgs) {
            constexpr std::string_view kWFetchPrefix = "{\"__gw_fetch\":";
            if (std::string_view(wm.json).starts_with(kWFetchPrefix)) {
                uint32_t fid = 0U;
                std::string furl, fmethod;
                if (json_extract_u32_field(wm.json, "id", fid) &&
                    json_extract_str_field(wm.json, "url", furl)) {
                    (void)json_extract_str_field(wm.json, "method", fmethod);
                    PagePendingFetch wpf;
                    wpf.url = std::move(furl);
                    wpf.method = fmethod.empty() ? std::string("GET") : std::move(fmethod);
                    wpf.reply_worker_id = wm.worker_id;
                    wpf.worker_fetch_cb_id = fid;
                    wpf.has_custom_origin = true;
                    for (const auto& wb : page->workers) {
                        if (wb.worker_id == wm.worker_id) {
                            wpf.custom_opaque_origin = wb.has_opaque_origin;
                            wpf.custom_origin_url = wb.origin_url;
                            break;
                        }
                    }
                    page->pending_fetches.push_back(std::move(wpf));
                }
                continue;
            }
            gravity_script_dispatch_message(
                page->scripts, 1U, wm.worker_id, wm.json.data(), wm.json.size(), nullptr, 0U);
        }
    }

    /* SVG 2 §5.6 / §14.2: fire 'load' on newly inserted or href-changed <use>/<image> elements. */
    auto dispatch_pending_svg_resource_loads = [&](GravityPage* pg) {
        if (pg == nullptr || pg->scripts == nullptr || pg->document == nullptr) return;
        constexpr size_t kMaxSvgLoadNodesPerTick = 256U;
        std::vector<std::pair<GravityNodeId, std::string>> pending_loads;
        std::vector<GravityNodeId> stk;
        const GravityNodeId r0 = gravity_document_root(pg->document);
        if (r0 != GRAVITY_NODE_INVALID) stk.push_back(r0);
        size_t visited = 0U;
        while (!stk.empty() && pending_loads.size() < kMaxSvgLoadNodesPerTick && visited < kMaxSvgLoadNodesPerTick * 8U) {
            const GravityNodeId n = stk.back();
            stk.pop_back();
            ++visited;
            if (gravity_dom_node_kind(pg->document, n) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_namespace(pg->document, n) == GRAVITY_NS_SVG) {
                const GravityStrSpan tn = gravity_dom_node_tag_name(pg->document, n);
                if (tn.data != nullptr &&
                    ((tn.length == 5U && gravity_str_eq_ascii_ci(tn, {"image", 5U})) ||
                     (tn.length == 3U && gravity_str_eq_ascii_ci(tn, {"use", 3U})))) {
                    const size_t na = gravity_dom_element_attr_count(pg->document, n);
                    std::string href_val;
                    for (size_t ai = 0U; ai < na; ++ai) {
                        GravityAttrView av{};
                        if (gravity_dom_element_attr_at(pg->document, n, ai, &av) &&
                            av.name_str.data != nullptr && av.value.data != nullptr &&
                            av.value.length > 0U &&
                            (gravity_str_eq_ascii_ci(av.name_str, {"href", 4U}) ||
                             gravity_str_eq_ascii_ci(av.name_str, {"xlink:href", 10U}))) {
                            href_val.assign(av.value.data, av.value.length);
                            break;
                        }
                    }
                    if (!href_val.empty()) {
                        const auto fit = pg->fired_svg_load_hrefs.find(n);
                        if (fit == pg->fired_svg_load_hrefs.end() || fit->second != href_val) {
                            pending_loads.emplace_back(n, std::move(href_val));
                        }
                    }
                } else if (!pg->load_event_fired && tn.data != nullptr && tn.length == 3U &&
                           gravity_str_eq_ascii_ci(tn, {"svg", 3U})) {
                    const size_t na = gravity_dom_element_attr_count(pg->document, n);
                    for (size_t ai = 0U; ai < na; ++ai) {
                        GravityAttrView av{};
                        if (gravity_dom_element_attr_at(pg->document, n, ai, &av) &&
                            av.name_str.data != nullptr && av.value.data != nullptr &&
                            av.value.length > 0U &&
                            gravity_str_eq_ascii_ci(av.name_str, {"onload", 6U})) {
                            (void)gravity_script_execute_typed(
                                pg->scripts, av.value.data, av.value.length,
                                "svg:onload", false, false, false);
                            break;
                        }
                    }
                }
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(pg->document, n);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(pg->document, ch)) {
                stk.push_back(ch);
            }
        }
        for (const auto& [inid, href_v] : pending_loads) {
            pg->fired_svg_load_hrefs[inid] = href_v;
            (void)gravity_script_dispatch_dom_event(pg->scripts, "load", inid);
        }
    };

    /* 3. Fire SVG <image>/<use> then window/document 'load' event once async fetches/scripts flush cleanly */
    if (!page->load_event_fired && page->document != nullptr) {
        dispatch_pending_svg_resource_loads(page);
        page->load_event_fired = true;
        page->ready_state = PageReadyState::Complete;
        const GravityNodeId lt = gravity_document_root(page->document);
        if (lt != GRAVITY_NODE_INVALID) {
            GravityDomEvent rse{};
            rse.type = "readystatechange"; rse.type_len = 16U;
            rse.bubbles = false; rse.cancelable = false;
            gravity_dom_dispatch_event(page->document, lt, &rse);
            GravityDomEvent le{};
            le.type = "load"; le.type_len = 4U;
            le.bubbles = false; le.cancelable = false;
            gravity_dom_dispatch_event(page->document, lt, &le);
        }
        if (page->scripts != nullptr && lt != GRAVITY_NODE_INVALID) {
            (void)gravity_script_dispatch_dom_event(page->scripts, "load", lt);
        }
        /* HTML §8.1.8.1: body/html `onload` content attributes are window event handler IDL
         * attributes bound by the script runtime itself; re-evaluating them inline here would
         * invoke the handler twice. */
        if (lt != GRAVITY_NODE_INVALID) {
            GravityDomEvent pse{};
            pse.type = "pageshow"; pse.type_len = 8U;
            pse.bubbles = true; pse.cancelable = true;
            gravity_dom_dispatch_event(page->document, lt, &pse);
            if (page->scripts != nullptr) {
                (void)gravity_script_dispatch_dom_event(page->scripts, "pageshow", lt);
            }
        }
    } else if (page->document != nullptr && page->scripts != nullptr) {
        dispatch_pending_svg_resource_loads(page);
    }

    /* 3b. CSS Animations 1 §4.3: dispatch 'animationend' for completed finite animations. */
    if (page->styles != nullptr && page->document != nullptr && page->scripts != nullptr) {
        const GravityNodeId root_an = gravity_document_root(page->document);
        if (root_an != GRAVITY_NODE_INVALID) {
            std::vector<GravityNodeId> astk{root_an};
            std::vector<GravityNodeId> ended_nodes;
            constexpr size_t kMaxAnimScanNodes = 8192U;
            size_t scanned = 0U;
            while (!astk.empty() && scanned < kMaxAnimScanNodes) {
                const GravityNodeId n = astk.back();
                astk.pop_back();
                ++scanned;
                if (gravity_dom_node_kind(page->document, n) == GRAVITY_NODE_ELEMENT) {
                    const GravityComputedStyle* acs = gravity_css_style_for_node(page->styles, n);
                    if (acs != nullptr && acs->animation_name[0] != '\0' &&
                        acs->animation_duration_sec > 0.0F &&
                        std::isfinite(acs->animation_iteration_count) &&
                        acs->animation_iteration_count > 0.0F &&
                        acs->animation_iteration_count < 1.0e6F &&
                        page->fired_animation_end_nodes.find(n) == page->fired_animation_end_nodes.end()) {
                        const GravityComputedStyleExt* aex = gravity_css_style_ext_for_node(page->styles, n);
                        const float delay_s = (aex != nullptr && aex->animation_delay_s > 0.0F)
                                                  ? aex->animation_delay_s : 0.0F;
                        const float end_ms =
                            (delay_s + acs->animation_duration_sec * acs->animation_iteration_count) * 1000.0F;
                        if (static_cast<float>(now) >= end_ms) {
                            ended_nodes.push_back(n);
                        }
                    }
                }
                for (GravityNodeId ch = gravity_dom_node_first_child(page->document, n);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(page->document, ch)) {
                    astk.push_back(ch);
                }
            }
            for (const GravityNodeId en : ended_nodes) {
                page->fired_animation_end_nodes.insert(en);
                (void)gravity_script_dispatch_dom_event(page->scripts, "animationend", en);
            }
        }
    }

    /* 4. Fire expired setTimeout / setInterval tasks */
    if (page->scripts != nullptr && !page->timers.empty()) {
        std::vector<uint32_t> due_cbs;
        for (size_t i = 0U; i < page->timers.size(); ++i) {
            PageTimerTask& t = page->timers[i];
            if (t.canceled) continue;
            if (t.fire_at_ms <= now) {
                due_cbs.push_back(t.callback_id);
                if (t.repeat) {
                    t.fire_at_ms = now + t.interval_ms;
                } else {
                    t.canceled = true;
                }
            }
        }
        page->timers.erase(
            std::remove_if(page->timers.begin(), page->timers.end(),
                           [](const PageTimerTask& t) { return t.canceled; }),
            page->timers.end());
        for (const uint32_t cid : due_cbs) {
            gravity_script_invoke_callback(page->scripts, cid, static_cast<double>(now));
        }
    }

    /* 5. Drain explicitly queued microtasks + Promises */
    if (page->scripts != nullptr) {
        for (size_t iter = 0U;
             iter < static_cast<size_t>(GRAVITY_EVENT_LOOP_MAX_MICROTASK_ITER) &&
             !page->microtask_callbacks.empty();
             ++iter) {
            std::vector<uint32_t> mbatch = std::move(page->microtask_callbacks);
            page->microtask_callbacks.clear();
            for (const uint32_t cid : mbatch) {
                gravity_script_invoke_callback(page->scripts, cid, 0.0);
            }
        }
        gravity_script_pump_microtasks(page->scripts);
    }

    /* 5b. Execute any <script>/<link> dynamically inserted during timers, load, or microtasks */
    if (page->document != nullptr && !page_subresource_budget_exceeded(page) &&
        (gravity_document_node_count(page->document) != page->last_dyn_script_scan_nodes ||
         gravity_dom_style_epoch(page->document) != pre_dyn_epoch)) {
        for (size_t wave = 0U; wave < kMaxDynamicScriptWaves; ++wave) {
            if (page_subresource_budget_exceeded(page)) break;
            if (!execute_dynamic_scripts_and_links(page)) break;
        }
    }

    /* 6. Execute requestAnimationFrame callbacks */
    if (page->scripts != nullptr && !page->raf_queue.empty() && advance_ms > 0U) {
        std::vector<PageRafTask> frame_raf = std::move(page->raf_queue);
        page->raf_queue.clear();
        for (const PageRafTask& rt : frame_raf) {
            if (!rt.canceled) {
                gravity_script_invoke_callback(page->scripts, rt.callback_id, static_cast<double>(now));
            }
        }
        gravity_script_pump_microtasks(page->scripts);
    }

    /* 7. Step media players & CSS animations/transitions */
    bool visual_dirty = false;
    if (advance_ms > 0U) {
        page->animation_time_sec += static_cast<float>(advance_ms) / 1000.0F;
        if (page->config.media_port.step_and_get_frame != nullptr) {
            for (auto& mb : page->media_bindings) {
                uint32_t mw = 0U, mh = 0U;
                const uint8_t* rgba = nullptr;
                size_t rlen = 0U;
                if (page->config.media_port.step_and_get_frame(
                        mb.player, advance_ms, &mw, &mh, &rgba, &rlen,
                        &mb.current_time_sec, &mb.duration_sec,
                        page->config.media_port.port_ctx) &&
                    rgba != nullptr && mw > 0U && mh > 0U &&
                    rlen >= static_cast<size_t>(mw) * mh * 4U) {
                    mb.width = mw;
                    mb.height = mh;
                    mb.last_frame_rgba.assign(rgba, rgba + static_cast<size_t>(mw) * mh * 4U);
                    visual_dirty = true;
                }
            }
        }
        if (page->styles != nullptr) {
            /* CSS Animations 1 §4.2: elements with display:none or already-finished finite
               animations do not drive visual animation frames. */
            const size_t n_nodes = page->document != nullptr ? gravity_document_node_count(page->document) : 0U;
            for (size_t id = 1U; id <= n_nodes; ++id) {
                const GravityNodeId nid = static_cast<GravityNodeId>(id);
                const GravityComputedStyle* cs = gravity_css_style_for_node(page->styles, nid);
                if (cs == nullptr || cs->display == GRAVITY_DISPLAY_NONE ||
                    cs->animation_duration_sec <= 0.0F || cs->animation_name[0] == '\0') {
                    continue;
                }
                if (std::isfinite(cs->animation_iteration_count) &&
                    cs->animation_iteration_count > 0.0F) {
                    const GravityComputedStyleExt* aex =
                        gravity_css_style_ext_for_node(page->styles, nid);
                    const float delay_s =
                        (aex != nullptr && aex->animation_delay_s > 0.0F) ? aex->animation_delay_s : 0.0F;
                    constexpr float kAnimEndEpsilonSec = 0.05F;
                    const float end_s = delay_s + cs->animation_duration_sec * cs->animation_iteration_count;
                    if (page->animation_time_sec > end_s + kAnimEndEpsilonSec) continue;
                }
                visual_dirty = true;
                break;
            }
        }
    }

    /* 7b. Tick nested child browsing contexts (<iframe>) */
    bool child_visual_changed = false;
    for (auto& sf : page->subframes) {
        if (sf.child_page != nullptr) {
            const GravityLayoutTree* prev_l = sf.child_page->layout;
            const GravityDisplayList* prev_dl = sf.child_page->display_list;
            const GravityStatus cst = gravity_page_tick(sf.child_page, advance_ms);
            if (cst == GRAVITY_OK &&
                (sf.child_page->layout != prev_l || sf.child_page->display_list != prev_dl ||
                 (!sf.child_page->last_damage.is_empty &&
                  sf.child_page->last_damage.dirty_tile_count > 0U))) {
                child_visual_changed = true;
            }
        }
    }

    if (page->document != nullptr) {
        const GravityNodeId root = gravity_document_root(page->document);
        if (visual_dirty || child_visual_changed || (page->has_smil_svg && advance_ms > 0U)) {
            gravity_dom_mark_dirty(page->document, root, GRAVITY_DIRTY_STYLE);
        }
        const uint32_t dflags = gravity_dom_node_dirty_flags(page->document, root);
        if ((dflags & (GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT)) != 0U ||
            page->style_needs_layout || page->layout == nullptr) {
            const bool defer_intermediate_layout =
                (page->scripts != nullptr && page->layout != nullptr &&
                 !visual_dirty && !child_visual_changed &&
                 !(page->has_smil_svg && advance_ms > 0U) &&
                 gravity_page_pending_task_count(page) > 0U);
            if (defer_intermediate_layout) {
                /* Defer redundant intermediate style+layout recomputation while async tasks/timers
                   remain queued; JS layout reads, settled ticks, and gravity_page_render() flush
                   style, layout, and observers cleanly on demand. */
                page->style_needs_layout = true;
                gravity_display_list_destroy(page->display_list);
                page->display_list = nullptr;
                page->layout_needs_paint = true;
                return GRAVITY_OK;
            }
            /* Update styles, layout, and ResizeObserver/IntersectionObserver without rasterizing
               throwaway intermediate frames; gravity_page_render() paints lazily on demand. */
            const GravityStatus rst = rebuild_style_and_layout_impl(page, false);
            if (rst == GRAVITY_OK) {
                gravity_display_list_destroy(page->display_list);
                page->display_list = nullptr;
                page->layout_needs_paint = true;
            }
            return rst;
        }
        if ((dflags & GRAVITY_DIRTY_PAINT) != 0U) {
            gravity_display_list_destroy(page->display_list);
            page->display_list = nullptr;
            page->layout_needs_paint = true;
        }
    }
    if (page->scripts != nullptr) gravity_script_notify_layout_observers(page->scripts);
    return GRAVITY_OK;
}

uint64_t gravity_page_now_ms(const GravityPage* page) {
    return current_clock_ms(page);
}

size_t gravity_page_pending_task_count(const GravityPage* page) {
    if (page == nullptr) return 0U;
    size_t w_inbox = 0U;
    {
        std::lock_guard<std::mutex> lk(page->worker_mu);
        w_inbox = page->worker_inbox.size();
    }
    size_t sub_pending = 0U;
    for (const auto& sf : page->subframes) {
        if (sf.child_page != nullptr) sub_pending += gravity_page_pending_task_count(sf.child_page);
    }
    return page->timers.size() + page->raf_queue.size() + page->microtask_callbacks.size() +
           page->pending_fetches.size() + page->frame_inbox.size() + w_inbox + sub_pending +
           (page->scripts != nullptr ? gravity_script_pending_async_count(page->scripts) : 0U);
}

GravityStatus gravity_page_dispatch_pointer_event(GravityPage* page,
                                                  const GravityPointerEvent* ev) {
    if (page == nullptr || ev == nullptr || page->document == nullptr) return GRAVITY_ERR_INVALID_ARG;
    if (page->layout == nullptr || page->style_needs_layout) {
        const GravityStatus lst = rebuild_style_and_layout_impl(page, false);
        if (lst != GRAVITY_OK) return lst;
    }
    GravityNodeId hit = resolve_pointer_element_target(
        page->document, gravity_page_hit_test(page, ev->x_px, ev->y_px));
    if (hit != GRAVITY_NODE_INVALID &&
        gravity_dom_node_kind(page->document, hit) == GRAVITY_NODE_ELEMENT &&
        gravity_dom_node_local_name(page->document, hit) == GRAVITY_ATOM_SVG) {
        const GravityNodeId use_hit = hit_test_svg_use_child(page, hit, ev->x_px, ev->y_px);
        if (use_hit != GRAVITY_NODE_INVALID) hit = use_hit;
    }
    const GravityNodeId prev_hovered = page->hovered_node;
    bool state_changed = false;

    if (hit != page->hovered_node) {
        page->hovered_node = hit;
        state_changed = true;
    }
    if (ev->kind == GRAVITY_POINTER_DOWN) {
        if (page->active_node != hit) {
            page->active_node = hit;
            state_changed = true;
        }
        GravityNodeId focus_target = GRAVITY_NODE_INVALID;
        for (GravityNodeId cur = hit; cur != GRAVITY_NODE_INVALID;
             cur = gravity_dom_node_parent(page->document, cur)) {
            if (is_node_focusable(page->document, cur)) {
                focus_target = cur;
                break;
            }
        }
        if (focus_target != page->focused_node) {
            const GravityNodeId prev = page->focused_node;
            page->focused_node = focus_target;
            page->focus_visible = false;
            page->last_input_keyboard = false;
            gravity_dom_set_focused_node(page->document, focus_target);
            gravity_dom_set_focus_visible(page->document, false);
            state_changed = true;
            if (prev != GRAVITY_NODE_INVALID) {
                GravityDomEvent be{}; be.type = "blur"; be.type_len = 4U;
                gravity_dom_dispatch_event(page->document, prev, &be);
            }
            if (focus_target != GRAVITY_NODE_INVALID) {
                GravityDomEvent fe{}; fe.type = "focus"; fe.type_len = 5U;
                gravity_dom_dispatch_event(page->document, focus_target, &fe);
            }
        }
    } else if (ev->kind == GRAVITY_POINTER_UP && page->active_node != GRAVITY_NODE_INVALID) {
        page->active_node = GRAVITY_NODE_INVALID;
        state_changed = true;
    }

    const GravityNodeId doc_elem = gravity_document_element(page->document);
    const GravityNodeId dispatch_target = (hit != GRAVITY_NODE_INVALID) ? hit : doc_elem;
    std::string_view ev_name = kEventMousemove;
    if (ev->kind == GRAVITY_POINTER_DOWN) ev_name = kEventMousedown;
    else if (ev->kind == GRAVITY_POINTER_UP) ev_name = kEventMouseup;
    else if (ev->kind == GRAVITY_POINTER_CLICK) ev_name = kEventClick;

    bool not_canceled = true;
    const GravityNodeId use_tgt =
        (dispatch_target != GRAVITY_NODE_INVALID)
            ? resolve_svg_use_target(page->document, dispatch_target)
            : GRAVITY_NODE_INVALID;
    const bool has_distinct_use_tgt =
        (use_tgt != GRAVITY_NODE_INVALID && use_tgt != dispatch_target &&
         !gravity_dom_contains(page->document, use_tgt, dispatch_target));
    const bool runtime_binds_inline = script_runtime_binds_dom_event_handlers(page);

    if (ev->kind == GRAVITY_POINTER_MOVE && hit != prev_hovered && dispatch_target != GRAVITY_NODE_INVALID) {
        GravityDomEvent ov{};
        ov.type = kEventMouseover.data();
        ov.type_len = kEventMouseover.size();
        ov.bubbles = true;
        ov.cancelable = true;
        ov.composed = true;
        (void)gravity_dom_dispatch_event(page->document, dispatch_target, &ov);
        if (has_distinct_use_tgt) {
            if (runtime_binds_inline) {
                GravityDomEvent use_ov = ov;
                use_ov.bubbles = false;
                (void)gravity_dom_dispatch_event(page->document, use_tgt, &use_ov);
            } else {
                fire_inline_event_attr(page, use_tgt, kAttrOnMouseover);
            }
        }
        if (!runtime_binds_inline) {
            fire_inline_event_attr(page, dispatch_target, kAttrOnMouseover);
        }
    }
    if (dispatch_target != GRAVITY_NODE_INVALID) {
        GravityDomEvent de{};
        de.type = ev_name.data();
        de.type_len = ev_name.size();
        de.bubbles = true;
        de.cancelable = true;
        de.composed = true;
        not_canceled = gravity_dom_dispatch_event(page->document, dispatch_target, &de) &&
                       !de.default_prevented;
        if (has_distinct_use_tgt) {
            if (runtime_binds_inline) {
                GravityDomEvent use_de = de;
                use_de.bubbles = false;
                const bool use_ok = gravity_dom_dispatch_event(page->document, use_tgt, &use_de) &&
                                    !use_de.default_prevented;
                if (!use_ok) not_canceled = false;
            } else {
                std::string on_attr("on");
                on_attr.append(ev_name);
                fire_inline_event_attr(page, use_tgt, on_attr);
            }
        }
        if (!runtime_binds_inline) {
            std::string on_attr("on");
            on_attr.append(ev_name);
            fire_inline_event_attr(page, dispatch_target, on_attr);
        }
    }

    if (not_canceled && ev->kind == GRAVITY_POINTER_CLICK && hit != GRAVITY_NODE_INVALID) {
        for (GravityNodeId cur = hit; cur != GRAVITY_NODE_INVALID;
             cur = gravity_dom_node_parent(page->document, cur)) {
            if (gravity_dom_node_kind(page->document, cur) != GRAVITY_NODE_ELEMENT) continue;
            const GravityAtom tag = gravity_dom_node_local_name(page->document, cur);
            if (tag == GRAVITY_ATOM_INPUT) {
                const std::string ctype = get_control_type_lower(page->document, cur);
                if (ctype == "checkbox") {
                    if (node_has_attr_ci(page->document, cur, "checked")) {
                        node_remove_attr_ci(page->document, cur, "checked");
                    } else {
                        node_set_attr_ci(page->document, cur, "checked", "checked");
                    }
                    state_changed = true;
                    break;
                } else if (ctype == "radio") {
                    GravityStrSpan rname{};
                    if (node_get_attr_ci(page->document, cur, "name", &rname) && rname.length > 0U) {
                        const size_t ncnt = gravity_document_node_count(page->document);
                        for (size_t id = 1U; id <= ncnt; ++id) {
                            const GravityNodeId sib = static_cast<GravityNodeId>(id);
                            if (gravity_dom_node_kind(page->document, sib) == GRAVITY_NODE_ELEMENT &&
                                gravity_dom_node_local_name(page->document, sib) == GRAVITY_ATOM_INPUT &&
                                get_control_type_lower(page->document, sib) == "radio") {
                                GravityStrSpan sn{};
                                if (node_get_attr_ci(page->document, sib, "name", &sn) &&
                                    gravity_str_eq_ascii_ci(sn, rname)) {
                                    node_remove_attr_ci(page->document, sib, "checked");
                                }
                            }
                        }
                    }
                    node_set_attr_ci(page->document, cur, "checked", "checked");
                    state_changed = true;
                    break;
                } else if (ctype == "submit") {
                    const GravityNodeId frm = find_owning_form(page->document, cur);
                    if (frm != GRAVITY_NODE_INVALID) {
                        const GravityDocument* const doc_before = page->document;
                        (void)trigger_form_submission(page, frm);
                        if (page->document != doc_before) return GRAVITY_OK;
                    }
                    break;
                }
            } else if (tag == GRAVITY_ATOM_BUTTON) {
                const std::string btype = get_control_type_lower(page->document, cur);
                if (btype != "button" && btype != "reset") {
                    const GravityNodeId frm = find_owning_form(page->document, cur);
                    if (frm != GRAVITY_NODE_INVALID) {
                        const GravityDocument* const doc_before = page->document;
                        (void)trigger_form_submission(page, frm);
                        if (page->document != doc_before) return GRAVITY_OK;
                    }
                    break;
                }
            } else if (tag == GRAVITY_ATOM_A) {
                GravityStrSpan href{};
                if (gravity_dom_element_get_attr(page->document, cur, GRAVITY_ATOM_ATTR_HREF, &href) &&
                    href.length > 0U && page->config.transport.execute != nullptr) {
                    GravityUrl* nu = nullptr;
                    if (gravity_url_parse(href.data, href.length, page->url, page->allocator, &nu) ==
                        GRAVITY_OK) {
                        const GravityStrSpan full_href = gravity_url_href(nu);
                        (void)gravity_page_navigate(page, full_href.data, full_href.length);
                        gravity_url_destroy(nu);
                        return GRAVITY_OK;
                    }
                }
                break;
            }
        }
    }

    if (state_changed) {
        gravity_dom_mark_dirty(page->document, gravity_document_root(page->document),
                               GRAVITY_DIRTY_STYLE);
    }
    if (gravity_dom_node_dirty_flags(page->document, gravity_document_root(page->document)) !=
            GRAVITY_DIRTY_NONE ||
        page->style_needs_layout || page->layout_needs_paint) {
        return gravity_page_invalidate_and_relayout(page);
    }
    page->last_damage = GravityDamageRegion{GravityRect{0.0F, 0.0F, 0.0F, 0.0F}, true, 0U};
    return GRAVITY_OK;
}

GravityStatus gravity_page_dispatch_key_event(GravityPage* page, const GravityKeyEvent* ev) {
    if (page == nullptr || ev == nullptr || page->document == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityNodeId target =
        (page->focused_node != GRAVITY_NODE_INVALID)
            ? page->focused_node
            : gravity_document_element(page->document);

    const char* ename = (ev->kind == GRAVITY_KEY_UP) ? "keyup"
                        : (ev->kind == GRAVITY_KEY_PRESS) ? "keypress" : "keydown";
    bool not_canceled = true;
    if (target != GRAVITY_NODE_INVALID) {
        GravityDomEvent ke{};
        ke.type = ename;
        ke.type_len = std::strlen(ename);
        ke.bubbles = true;
        ke.cancelable = true;
        not_canceled = gravity_dom_dispatch_event(page->document, target, &ke);
    }
    if (!not_canceled || ev->kind == GRAVITY_KEY_UP) {
        if (gravity_dom_node_dirty_flags(page->document, gravity_document_root(page->document)) !=
            GRAVITY_DIRTY_NONE) {
            return gravity_page_invalidate_and_relayout(page);
        }
        return GRAVITY_OK;
    }

    const std::string_view key_sv(ev->key);
    if (key_sv == "Tab") {
        /* Collect focusable nodes respecting positive tabindex order */
        struct FocusCand { int32_t tab; size_t dom_order; GravityNodeId node; };
        std::vector<FocusCand> cands;
        const size_t ncnt = gravity_document_node_count(page->document);
        for (size_t id = 1U; id <= ncnt; ++id) {
            const GravityNodeId nid = static_cast<GravityNodeId>(id);
            if (!is_node_focusable(page->document, nid)) continue;
            int32_t tv = 0;
            GravityStrSpan tsp{};
            if (node_get_attr_ci(page->document, nid, "tabindex", &tsp) && tsp.length > 0U) {
                tv = std::atoi(std::string(tsp.data, tsp.length).c_str());
                if (tv < 0) continue;
            }
            cands.push_back(FocusCand{tv, id, nid});
        }
        std::stable_sort(cands.begin(), cands.end(), [](const FocusCand& a, const FocusCand& b) {
            if ((a.tab > 0) != (b.tab > 0)) return a.tab > 0;
            if (a.tab > 0 && b.tab > 0 && a.tab != b.tab) return a.tab < b.tab;
            return a.dom_order < b.dom_order;
        });
        if (!cands.empty()) {
            size_t next_idx = 0U;
            const bool shift = (ev->modifiers & 1U) != 0U;
            for (size_t i = 0U; i < cands.size(); ++i) {
                if (cands[i].node == page->focused_node) {
                    next_idx = shift ? ((i + cands.size() - 1U) % cands.size())
                                     : ((i + 1U) % cands.size());
                    break;
                }
            }
            page->focused_node = cands[next_idx].node;
            GravityDomEvent fe{}; fe.type = "focus"; fe.type_len = 5U;
            gravity_dom_dispatch_event(page->document, page->focused_node, &fe);
            gravity_dom_mark_dirty(page->document, gravity_document_root(page->document),
                                   GRAVITY_DIRTY_STYLE);
        }
    } else if (page->focused_node != GRAVITY_NODE_INVALID) {
        const GravityAtom ftag = gravity_dom_node_local_name(page->document, page->focused_node);
        if (ftag == GRAVITY_ATOM_INPUT || ftag == GRAVITY_ATOM_TEXTAREA) {
            if (key_sv == "Enter" && ftag == GRAVITY_ATOM_INPUT) {
                const GravityNodeId frm = find_owning_form(page->document, page->focused_node);
                if (frm != GRAVITY_NODE_INVALID) {
                    const GravityDocument* const doc_before = page->document;
                    (void)trigger_form_submission(page, frm);
                    if (page->document != doc_before) return GRAVITY_OK;
                }
            } else {
                std::string cur_val = get_control_value(page->document, page->focused_node);
                bool edited = false;
                if (key_sv == "Backspace" && !cur_val.empty()) {
                    while (!cur_val.empty() && (static_cast<uint8_t>(cur_val.back()) & 0xC0U) == 0x80U) {
                        cur_val.pop_back();
                    }
                    if (!cur_val.empty()) cur_val.pop_back();
                    edited = true;
                } else if (ev->codepoint >= 0x20U &&
                           cur_val.size() < static_cast<size_t>(GRAVITY_INPUT_MAX_VALUE_LEN)) {
                    const uint32_t cp = ev->codepoint;
                    if (cp < 0x80U) cur_val.push_back(static_cast<char>(cp));
                    else if (cp < 0x800U) {
                        cur_val.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
                        cur_val.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
                    } else if (cp < 0x10000U) {
                        cur_val.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
                        cur_val.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
                        cur_val.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
                    }
                    edited = true;
                }
                if (edited) {
                    if (ftag == GRAVITY_ATOM_TEXTAREA) {
                        gravity_dom_set_text_content(page->document, page->focused_node,
                                                     cur_val.data(), cur_val.size());
                    } else {
                        node_set_attr_ci(page->document, page->focused_node, "value", cur_val);
                    }
                    gravity_dom_mark_dirty(page->document, page->focused_node, GRAVITY_DIRTY_ALL);
                    GravityDomEvent ie{}; ie.type = "input"; ie.type_len = 5U; ie.bubbles = true;
                    gravity_dom_dispatch_event(page->document, page->focused_node, &ie);
                }
            }
        }
    }

    if (gravity_dom_node_dirty_flags(page->document, gravity_document_root(page->document)) !=
            GRAVITY_DIRTY_NONE ||
        page->style_needs_layout || page->layout_needs_paint) {
        return gravity_page_invalidate_and_relayout(page);
    }
    page->last_damage = GravityDamageRegion{GravityRect{0.0F, 0.0F, 0.0F, 0.0F}, true, 0U};
    return GRAVITY_OK;
}

GravityStatus gravity_page_dispatch_scroll_event(GravityPage* page,
                                                 float delta_x_px,
                                                 float delta_y_px,
                                                 float at_x_px,
                                                 float at_y_px) {
    if (page == nullptr || page->document == nullptr) return GRAVITY_ERR_INVALID_ARG;
    bool updated_container = false;
    GravityNodeId scroll_target = GRAVITY_NODE_INVALID;
    const GravityNodeId hit = gravity_page_hit_test(page, at_x_px, at_y_px);
    for (GravityNodeId cur = hit; cur != GRAVITY_NODE_INVALID && page->layout != nullptr;
         cur = gravity_dom_node_parent(page->document, cur)) {
        const GravityBoxId bid = gravity_layout_box_for_node(page->layout, cur);
        GravityLayoutBoxView bv{};
        float sw = 0.0F, sh = 0.0F;
        if (bid != GRAVITY_BOX_INVALID && gravity_layout_get_box(page->layout, bid, &bv) &&
            (bv.style.overflow_y == GRAVITY_OVERFLOW_SCROLL ||
             bv.style.overflow_y == GRAVITY_OVERFLOW_AUTO ||
             bv.style.overflow_x == GRAVITY_OVERFLOW_SCROLL ||
             bv.style.overflow_x == GRAVITY_OVERFLOW_AUTO) &&
            gravity_layout_box_scroll_size(page->layout, bid, &sw, &sh)) {
            const float max_x = std::max(0.0F, sw - bv.content_box.width);
            const float max_y = std::max(0.0F, sh - bv.content_box.height);
            if (max_x > 0.0F || max_y > 0.0F) {
                GravityScrollOffsetEntry* entry = nullptr;
                for (auto& ce : page->container_scrolls) {
                    if (ce.scroll_container == cur) { entry = &ce; break; }
                }
                if (entry == nullptr) {
                    page->container_scrolls.push_back(GravityScrollOffsetEntry{cur, 0.0F, 0.0F});
                    entry = &page->container_scrolls.back();
                }
                entry->scroll_x_px = std::clamp(entry->scroll_x_px + delta_x_px, 0.0F, max_x);
                entry->scroll_y_px = std::clamp(entry->scroll_y_px + delta_y_px, 0.0F, max_y);
                updated_container = true;
                scroll_target = cur;
                break;
            }
        }
    }
    if (!updated_container) {
        page->scroll_x_px = std::max(0.0F, page->scroll_x_px + delta_x_px);
        page->scroll_y_px = std::max(0.0F, page->scroll_y_px + delta_y_px);
        scroll_target = gravity_document_root(page->document);
    }

    if (scroll_target != GRAVITY_NODE_INVALID) {
        GravityDomEvent se{}; se.type = "scroll"; se.type_len = 6U;
        se.bubbles = !updated_container;
        gravity_dom_dispatch_event(page->document, scroll_target, &se);
    }
    gravity_dom_mark_dirty(page->document, gravity_document_root(page->document), GRAVITY_DIRTY_LAYOUT);
    return gravity_page_invalidate_and_relayout(page);
}

GravityNodeId gravity_page_focused_node(const GravityPage* page) {
    return page != nullptr ? page->focused_node : GRAVITY_NODE_INVALID;
}

bool gravity_page_check_form_validity(const GravityPage* page, GravityNodeId form_or_control) {
    if (page == nullptr || page->document == nullptr || form_or_control == GRAVITY_NODE_INVALID) {
        return false;
    }
    if (gravity_dom_node_local_name(page->document, form_or_control) != GRAVITY_ATOM_FORM) {
        return validate_single_control(page->document, form_or_control);
    }
    const size_t ncnt = gravity_document_node_count(page->document);
    for (size_t id = 1U; id <= ncnt; ++id) {
        const GravityNodeId nid = static_cast<GravityNodeId>(id);
        if (gravity_dom_node_kind(page->document, nid) != GRAVITY_NODE_ELEMENT) continue;
        if (find_owning_form(page->document, nid) == form_or_control ||
            gravity_dom_contains(page->document, form_or_control, nid)) {
            if (!validate_single_control(page->document, nid)) return false;
        }
    }
    return true;
}

GravityStatus gravity_page_serialize_form(const GravityPage* page,
                                          GravityNodeId form_node,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_urlencoded) {
    if (page == nullptr || page->document == nullptr || form_node == GRAVITY_NODE_INVALID ||
        out_urlencoded == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(out_urlencoded, 0, sizeof(*out_urlencoded));
    std::string encoded;
    const size_t ncnt = gravity_document_node_count(page->document);
    for (size_t id = 1U; id <= ncnt; ++id) {
        const GravityNodeId nid = static_cast<GravityNodeId>(id);
        if (gravity_dom_node_kind(page->document, nid) != GRAVITY_NODE_ELEMENT) continue;
        if (find_owning_form(page->document, nid) != form_node &&
            !gravity_dom_contains(page->document, form_node, nid)) {
            continue;
        }
        if (node_has_attr_ci(page->document, nid, "disabled")) continue;
        const GravityAtom tag = gravity_dom_node_local_name(page->document, nid);
        if (tag != GRAVITY_ATOM_INPUT && tag != GRAVITY_ATOM_TEXTAREA && tag != GRAVITY_ATOM_SELECT) {
            continue;
        }
        GravityStrSpan nsp{};
        if (!node_get_attr_ci(page->document, nid, "name", &nsp) || nsp.length == 0U) continue;
        if (tag == GRAVITY_ATOM_INPUT) {
            const std::string ctype = get_control_type_lower(page->document, nid);
            if ((ctype == "checkbox" || ctype == "radio") &&
                !node_has_attr_ci(page->document, nid, "checked")) {
                continue;
            }
            if (ctype == "submit" || ctype == "button" || ctype == "reset") continue;
        }
        std::string val = get_control_value(page->document, nid);
        if (val.empty() && tag == GRAVITY_ATOM_INPUT) {
            const std::string ctype = get_control_type_lower(page->document, nid);
            if (ctype == "checkbox" || ctype == "radio") val = "on";
        }
        if (!encoded.empty()) encoded.push_back('&');
        encoded.append(percent_encode_form_component(std::string_view(nsp.data, nsp.length)));
        encoded.push_back('=');
        encoded.append(percent_encode_form_component(val));
    }
    const GravityAllocator* da = allocator != nullptr ? allocator : page->allocator;
    return append_owned_buffer_utf8(da, out_urlencoded, encoded.data(), encoded.size());
}

/* ==================== WAI-ARIA ACCESSIBILITY TREE ==================== */

} /* extern "C" */

struct GravityAccessibilityTree {
    const GravityAllocator* allocator = nullptr;
    std::vector<GravityAccessibilityNode> nodes;
};

namespace {

GravityAriaRole map_explicit_aria_role(std::string_view r) noexcept {
    if (r == "button") return GRAVITY_ARIA_BUTTON;
    if (r == "link") return GRAVITY_ARIA_LINK;
    if (r == "checkbox") return GRAVITY_ARIA_CHECKBOX;
    if (r == "radio") return GRAVITY_ARIA_RADIO;
    if (r == "textbox") return GRAVITY_ARIA_TEXTBOX;
    if (r == "combobox") return GRAVITY_ARIA_COMBOBOX;
    if (r == "heading") return GRAVITY_ARIA_HEADING;
    if (r == "navigation") return GRAVITY_ARIA_NAVIGATION;
    if (r == "main") return GRAVITY_ARIA_MAIN;
    if (r == "banner") return GRAVITY_ARIA_BANNER;
    if (r == "contentinfo") return GRAVITY_ARIA_CONTENTINFO;
    if (r == "article") return GRAVITY_ARIA_ARTICLE;
    if (r == "list") return GRAVITY_ARIA_LIST;
    if (r == "listitem") return GRAVITY_ARIA_LIST_ITEM;
    if (r == "img") return GRAVITY_ARIA_IMG;
    if (r == "table") return GRAVITY_ARIA_TABLE;
    if (r == "row") return GRAVITY_ARIA_ROW;
    if (r == "cell" || r == "gridcell") return GRAVITY_ARIA_CELL;
    if (r == "region") return GRAVITY_ARIA_REGION;
    return GRAVITY_ARIA_NONE;
}

GravityAriaRole infer_aria_role_from_tag(const GravityDocument* doc, GravityNodeId nid, uint8_t& h_lvl) {
    h_lvl = 0U;
    const GravityAtom tag = gravity_dom_node_local_name(doc, nid);
    if (tag == GRAVITY_ATOM_H1) { h_lvl = 1U; return GRAVITY_ARIA_HEADING; }
    if (tag == GRAVITY_ATOM_H2) { h_lvl = 2U; return GRAVITY_ARIA_HEADING; }
    if (tag == GRAVITY_ATOM_H3) { h_lvl = 3U; return GRAVITY_ARIA_HEADING; }
    if (tag == GRAVITY_ATOM_H4) { h_lvl = 4U; return GRAVITY_ARIA_HEADING; }
    if (tag == GRAVITY_ATOM_H5) { h_lvl = 5U; return GRAVITY_ARIA_HEADING; }
    if (tag == GRAVITY_ATOM_H6) { h_lvl = 6U; return GRAVITY_ARIA_HEADING; }
    if (tag == GRAVITY_ATOM_NAV) return GRAVITY_ARIA_NAVIGATION;
    if (tag == GRAVITY_ATOM_MAIN) return GRAVITY_ARIA_MAIN;
    if (tag == GRAVITY_ATOM_HEADER) return GRAVITY_ARIA_BANNER;
    if (tag == GRAVITY_ATOM_FOOTER) return GRAVITY_ARIA_CONTENTINFO;
    if (tag == GRAVITY_ATOM_ARTICLE) return GRAVITY_ARIA_ARTICLE;
    if (tag == GRAVITY_ATOM_SECTION) return GRAVITY_ARIA_REGION;
    if (tag == GRAVITY_ATOM_UL || tag == GRAVITY_ATOM_OL) return GRAVITY_ARIA_LIST;
    if (tag == GRAVITY_ATOM_LI) return GRAVITY_ARIA_LIST_ITEM;
    if (tag == GRAVITY_ATOM_A && gravity_dom_element_has_attr(doc, nid, GRAVITY_ATOM_ATTR_HREF)) {
        return GRAVITY_ARIA_LINK;
    }
    if (tag == GRAVITY_ATOM_BUTTON) return GRAVITY_ARIA_BUTTON;
    if (tag == GRAVITY_ATOM_IMG) return GRAVITY_ARIA_IMG;
    if (tag == GRAVITY_ATOM_SELECT) return GRAVITY_ARIA_COMBOBOX;
    if (tag == GRAVITY_ATOM_TEXTAREA) return GRAVITY_ARIA_TEXTBOX;
    if (tag == GRAVITY_ATOM_TABLE) return GRAVITY_ARIA_TABLE;
    if (tag == GRAVITY_ATOM_TR) return GRAVITY_ARIA_ROW;
    if (tag == GRAVITY_ATOM_TD || tag == GRAVITY_ATOM_TH) return GRAVITY_ARIA_CELL;
    if (tag == GRAVITY_ATOM_INPUT) {
        const std::string ct = get_control_type_lower(doc, nid);
        if (ct == "checkbox") return GRAVITY_ARIA_CHECKBOX;
        if (ct == "radio") return GRAVITY_ARIA_RADIO;
        if (ct == "button" || ct == "submit" || ct == "reset") return GRAVITY_ARIA_BUTTON;
        return GRAVITY_ARIA_TEXTBOX;
    }
    return GRAVITY_ARIA_NONE;
}

void copy_str_bounded(char* dst, size_t cap, std::string_view src) noexcept {
    const size_t n = std::min(src.size(), cap > 0U ? cap - 1U : 0U);
    if (n > 0U) std::memcpy(dst, src.data(), n);
    if (cap > 0U) dst[n] = '\0';
}

} /* namespace */

extern "C" {

GravityStatus gravity_page_build_accessibility_tree(const GravityPage* page,
                                                    const GravityAllocator* allocator,
                                                    GravityAccessibilityTree** out_tree) {
    if (page == nullptr || page->document == nullptr || out_tree == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_tree = nullptr;
    const GravityAllocator* alloc = allocator != nullptr ? allocator : page->allocator;
    void* mem = gravity_alloc_aligned(
        alloc, sizeof(GravityAccessibilityTree), alignof(GravityAccessibilityTree));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* tree = new (mem) GravityAccessibilityTree();
    tree->allocator = alloc;

    struct DfsItem {
        GravityNodeId dom = GRAVITY_NODE_INVALID;
        int32_t parent_ax = -1;
    };
    const GravityNodeId doc_root = gravity_document_element(page->document);
    std::vector<DfsItem> stack;
    if (doc_root != GRAVITY_NODE_INVALID) stack.push_back(DfsItem{doc_root, -1});

    while (!stack.empty() && tree->nodes.size() < static_cast<size_t>(GRAVITY_ACCESSIBILITY_MAX_NODES)) {
        const DfsItem cur = stack.back();
        stack.pop_back();
        const GravityNodeKind k = gravity_dom_node_kind(page->document, cur.dom);
        if (k != GRAVITY_NODE_ELEMENT && k != GRAVITY_NODE_TEXT) continue;

        if (k == GRAVITY_NODE_ELEMENT) {
            if (page->styles != nullptr) {
                const GravityComputedStyle* cs = gravity_css_style_for_node(page->styles, cur.dom);
                if (cs != nullptr && (cs->display == GRAVITY_DISPLAY_NONE ||
                                      cs->visibility != GRAVITY_VISIBILITY_VISIBLE)) {
                    continue;
                }
            }
            GravityStrSpan ahidden{};
            if (node_get_attr_ci(page->document, cur.dom, "aria-hidden", &ahidden) &&
                gravity_str_eq_ascii_ci(ahidden, {"true", 4U})) {
                continue;
            }
        }

        GravityAriaRole role = GRAVITY_ARIA_NONE;
        uint8_t h_lvl = 0U;
        std::string ax_name;
        std::string ax_val;
        if (k == GRAVITY_NODE_TEXT) {
            const GravityStrSpan ts = gravity_dom_node_text(page->document, cur.dom);
            if (ts.data == nullptr || ts.length == 0U) continue;
            bool all_ws = true;
            for (size_t i = 0U; i < ts.length; ++i) {
                if (!std::isspace(static_cast<unsigned char>(ts.data[i]))) { all_ws = false; break; }
            }
            if (all_ws) continue;
            role = GRAVITY_ARIA_STATIC_TEXT;
            ax_name.assign(ts.data, ts.length);
        } else {
            GravityStrSpan r_sp{};
            if (node_get_attr_ci(page->document, cur.dom, "role", &r_sp) && r_sp.length > 0U) {
                std::string rl(r_sp.data, r_sp.length);
                for (char& c : rl) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                role = map_explicit_aria_role(rl);
            }
            if (role == GRAVITY_ARIA_NONE) {
                if (cur.dom == doc_root) role = GRAVITY_ARIA_DOCUMENT;
                else role = infer_aria_role_from_tag(page->document, cur.dom, h_lvl);
            }
            GravityStrSpan lbl{};
            if (node_get_attr_ci(page->document, cur.dom, "aria-label", &lbl) && lbl.length > 0U) {
                ax_name.assign(lbl.data, lbl.length);
            } else if (role == GRAVITY_ARIA_IMG &&
                       node_get_attr_ci(page->document, cur.dom, "alt", &lbl) && lbl.length > 0U) {
                ax_name.assign(lbl.data, lbl.length);
            } else if (role == GRAVITY_ARIA_BUTTON || role == GRAVITY_ARIA_LINK ||
                       role == GRAVITY_ARIA_HEADING) {
                ax_name = node_text_concat(page->document, cur.dom);
            }
            if (role == GRAVITY_ARIA_TEXTBOX || role == GRAVITY_ARIA_COMBOBOX) {
                ax_val = get_control_value(page->document, cur.dom);
            }
        }

        int32_t next_parent_ax = cur.parent_ax;
        if (role != GRAVITY_ARIA_NONE) {
            GravityAccessibilityNode ax{};
            ax.dom_node = cur.dom;
            ax.role = role;
            ax.heading_level = h_lvl;
            ax.focusable = (k == GRAVITY_NODE_ELEMENT) && is_node_focusable(page->document, cur.dom);
            ax.focused = (cur.dom == page->focused_node);
            ax.disabled = (k == GRAVITY_NODE_ELEMENT) &&
                          node_has_attr_ci(page->document, cur.dom, "disabled");
            GravityStrSpan adis{};
            if (k == GRAVITY_NODE_ELEMENT &&
                node_get_attr_ci(page->document, cur.dom, "aria-disabled", &adis) &&
                gravity_str_eq_ascii_ci(adis, {"true", 4U})) {
                ax.disabled = true;
            }
            ax.checked = (k == GRAVITY_NODE_ELEMENT) && node_has_attr_ci(page->document, cur.dom, "checked");
            GravityStrSpan achk{};
            if (k == GRAVITY_NODE_ELEMENT &&
                node_get_attr_ci(page->document, cur.dom, "aria-checked", &achk) &&
                gravity_str_eq_ascii_ci(achk, {"true", 4U})) {
                ax.checked = true;
            }
            if (page->layout != nullptr) {
                const GravityBoxId bid = gravity_layout_box_for_node(page->layout, cur.dom);
                GravityLayoutBoxView bv{};
                if (bid != GRAVITY_BOX_INVALID && gravity_layout_get_box(page->layout, bid, &bv)) {
                    ax.bounds = bv.border_box;
                }
            }
            copy_str_bounded(ax.name, sizeof(ax.name), ax_name);
            copy_str_bounded(ax.value, sizeof(ax.value), ax_val);
            ax.parent_idx = cur.parent_ax;
            ax.first_child_idx = -1;
            ax.next_sibling_idx = -1;

            const int32_t my_idx = static_cast<int32_t>(tree->nodes.size());
            tree->nodes.push_back(ax);
            if (cur.parent_ax >= 0) {
                GravityAccessibilityNode& par = tree->nodes[static_cast<size_t>(cur.parent_ax)];
                if (par.first_child_idx < 0) {
                    par.first_child_idx = my_idx;
                } else {
                    int32_t last = par.first_child_idx;
                    while (tree->nodes[static_cast<size_t>(last)].next_sibling_idx >= 0) {
                        last = tree->nodes[static_cast<size_t>(last)].next_sibling_idx;
                    }
                    tree->nodes[static_cast<size_t>(last)].next_sibling_idx = my_idx;
                }
            }
            next_parent_ax = my_idx;
        }

        std::vector<GravityNodeId> chs;
        for (GravityNodeId ch = gravity_dom_node_first_child(page->document, cur.dom);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(page->document, ch)) {
            chs.push_back(ch);
        }
        for (size_t ci = chs.size(); ci > 0U; --ci) {
            stack.push_back(DfsItem{chs[ci - 1U], next_parent_ax});
        }
    }

    *out_tree = tree;
    return GRAVITY_OK;
}

size_t gravity_accessibility_tree_count(const GravityAccessibilityTree* tree) {
    return tree != nullptr ? tree->nodes.size() : 0U;
}

bool gravity_accessibility_tree_node_at(const GravityAccessibilityTree* tree,
                                        size_t index,
                                        GravityAccessibilityNode* out_node) {
    if (tree == nullptr || out_node == nullptr || index >= tree->nodes.size()) return false;
    *out_node = tree->nodes[index];
    return true;
}

void gravity_accessibility_tree_destroy(GravityAccessibilityTree* tree) {
    if (tree == nullptr) return;
    const GravityAllocator* alloc = tree->allocator;
    tree->~GravityAccessibilityTree();
    gravity_free_aligned(alloc, tree, sizeof(GravityAccessibilityTree), alignof(GravityAccessibilityTree));
}

size_t gravity_page_history_length(const GravityPage* page) {
    return page != nullptr ? page->session_history.size() : 0U;
}

size_t gravity_page_history_index(const GravityPage* page) {
    return page != nullptr ? page->history_index : 0U;
}

GravityStrSpan gravity_page_history_current_state(const GravityPage* page) {
    if (page == nullptr || page->history_index >= page->session_history.size()) {
        return GravityStrSpan{"null", 4U};
    }
    const std::string& sj = page->session_history[page->history_index].state_json;
    return sj.empty() ? GravityStrSpan{"null", 4U} : GravityStrSpan{sj.data(), sj.size()};
}

GravityStatus gravity_page_history_push_state(GravityPage* page,
                                              const char* state_json,
                                              size_t state_len,
                                              const char* url_utf8,
                                              size_t url_len) {
    if (page == nullptr) return GRAVITY_ERR_INVALID_ARG;
    if (!page->session_history.empty() && page->history_index + 1U < page->session_history.size()) {
        page->session_history.erase(
            page->session_history.begin() + static_cast<ptrdiff_t>(page->history_index + 1U),
            page->session_history.end());
    }
    if (page->session_history.size() >= static_cast<size_t>(GRAVITY_MAX_SESSION_HISTORY_ENTRIES)) {
        page->session_history.erase(page->session_history.begin());
    }
    PageSessionHistoryEntry next;
    next.state_json = (state_json != nullptr && state_len > 0U) ? std::string(state_json, state_len)
                                                               : std::string("null");
    next.is_push_state = true;
    if (url_utf8 != nullptr && url_len > 0U) {
        GravityUrl* resolved = nullptr;
        if (gravity_url_parse(url_utf8, url_len, page->url, page->allocator, &resolved) == GRAVITY_OK) {
            const GravityStrSpan href = gravity_url_href(resolved);
            next.url.assign(href.data != nullptr ? href.data : "", href.length);
            gravity_url_destroy(page->url);
            page->url = resolved;
        } else {
            next.url.assign(url_utf8, url_len);
        }
    } else if (!page->session_history.empty() &&
               page->history_index < page->session_history.size()) {
        next.url = page->session_history[page->history_index].url;
    }
    page->session_history.push_back(std::move(next));
    page->history_index = page->session_history.size() - 1U;
    return GRAVITY_OK;
}

GravityStatus gravity_page_history_replace_state(GravityPage* page,
                                                 const char* state_json,
                                                 size_t state_len,
                                                 const char* url_utf8,
                                                 size_t url_len) {
    if (page == nullptr) return GRAVITY_ERR_INVALID_ARG;
    if (page->session_history.empty()) {
        return gravity_page_history_push_state(page, state_json, state_len, url_utf8, url_len);
    }
    PageSessionHistoryEntry& cur = page->session_history[page->history_index];
    cur.state_json = (state_json != nullptr && state_len > 0U) ? std::string(state_json, state_len)
                                                              : std::string("null");
    if (url_utf8 != nullptr && url_len > 0U) {
        GravityUrl* resolved = nullptr;
        if (gravity_url_parse(url_utf8, url_len, page->url, page->allocator, &resolved) == GRAVITY_OK) {
            const GravityStrSpan href = gravity_url_href(resolved);
            cur.url.assign(href.data != nullptr ? href.data : "", href.length);
            gravity_url_destroy(page->url);
            page->url = resolved;
        }
    }
    return GRAVITY_OK;
}

GravityStatus gravity_page_history_go(GravityPage* page, int32_t delta) {
    if (page == nullptr || page->session_history.empty()) return GRAVITY_ERR_INVALID_STATE;
    const int64_t target_idx = static_cast<int64_t>(page->history_index) + static_cast<int64_t>(delta);
    if (target_idx < 0 || static_cast<size_t>(target_idx) >= page->session_history.size()) {
        return GRAVITY_ERR_NOT_FOUND;
    }
    const size_t new_idx = static_cast<size_t>(target_idx);
    const PageSessionHistoryEntry& dst = page->session_history[new_idx];
    const PageSessionHistoryEntry& prev = page->session_history[page->history_index];
    page->history_index = new_idx;
    if (!dst.url.empty()) {
        GravityUrl* parsed = nullptr;
        if (gravity_url_parse(dst.url.data(), dst.url.size(), nullptr, page->allocator, &parsed) ==
            GRAVITY_OK) {
            gravity_url_destroy(page->url);
            page->url = parsed;
        }
    }
    if (dst.is_push_state || prev.is_push_state) {
        if (page->scripts != nullptr) {
            gravity_script_dispatch_message(
                page->scripts, 3U, 0U, dst.state_json.data(), dst.state_json.size(),
                dst.url.data(), dst.url.size());
        }
        return GRAVITY_OK;
    }
    if (!dst.html_snapshot.empty()) {
        page->navigating_history = true;
        const GravityStatus st = gravity_page_load_html(
            page, dst.html_snapshot.data(), dst.html_snapshot.size(), dst.url.data(), dst.url.size());
        page->navigating_history = false;
        return st;
    }
    return GRAVITY_OK;
}

size_t gravity_page_subframe_count(const GravityPage* page) {
    return page != nullptr ? page->subframes.size() : 0U;
}

GravityPage* gravity_page_subframe_at(const GravityPage* page,
                                      size_t index,
                                      GravityNodeId* out_iframe_node) {
    if (page == nullptr || index >= page->subframes.size()) {
        if (out_iframe_node != nullptr) *out_iframe_node = GRAVITY_NODE_INVALID;
        return nullptr;
    }
    if (out_iframe_node != nullptr) *out_iframe_node = page->subframes[index].iframe_node;
    return page->subframes[index].child_page;
}

GravityPage* gravity_page_subframe_for_node(const GravityPage* page, GravityNodeId iframe_node) {
    if (page == nullptr || iframe_node == GRAVITY_NODE_INVALID) return nullptr;
    for (const auto& sf : page->subframes) {
        if (sf.iframe_node == iframe_node) return sf.child_page;
    }
    return nullptr;
}

} /* extern "C" */
