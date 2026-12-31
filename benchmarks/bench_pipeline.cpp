#include "gravity/gravity.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr size_t kTokRepeatCount = 1200U;
constexpr size_t kTreeIterations = 250U;
constexpr size_t kCssLayoutIterations = 120U;
constexpr size_t kPaintIterations = 30U;
constexpr uint32_t kBenchViewW = 800U;
constexpr uint32_t kBenchViewH = 600U;
constexpr uint32_t kFullHdW = 1920U;
constexpr uint32_t kFullHdH = 1080U;
constexpr size_t kHdPaintIterations = 24U;
constexpr size_t kHdGridCells = 32U;
constexpr size_t kBytesPerMiB = 1024U * 1024U;
constexpr double kMsPerSec = 1000.0;
constexpr double kTargetFps60 = 60.0;
constexpr double kTarget60FpsBudgetMs = kMsPerSec / kTargetFps60;
constexpr size_t kIncrementalWarmupFrames = 4U;
constexpr size_t kIncrementalMeasuredFrames = 60U;
constexpr size_t kIncrementalDashboardCards = 32U;
constexpr double kPercentile50 = 0.50;
constexpr double kPercentile95 = 0.95;
constexpr double kPercentile99 = 0.99;
constexpr double kPercentScale = 100.0;
constexpr double kMinPositiveMs = 1.0e-9;

struct FrameLatencyStats {
    double mean_ms = 0.0;
    double p50_ms = 0.0;
    double p95_ms = 0.0;
    double p99_ms = 0.0;
};

double compute_percentile(const std::vector<double>& sorted_samples, double quantile) noexcept {
    if (sorted_samples.empty()) return 0.0;
    if (sorted_samples.size() == 1U) return sorted_samples.front();
    const double pos = quantile * static_cast<double>(sorted_samples.size() - 1U);
    const size_t lo = static_cast<size_t>(std::floor(pos));
    const size_t hi = std::min(sorted_samples.size() - 1U, lo + 1U);
    const double frac = pos - static_cast<double>(lo);
    return sorted_samples[lo] + (sorted_samples[hi] - sorted_samples[lo]) * frac;
}

FrameLatencyStats summarize_frame_latencies(std::vector<double> samples) {
    FrameLatencyStats stats{};
    if (samples.empty()) return stats;
    std::sort(samples.begin(), samples.end());
    const double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
    stats.mean_ms = sum / static_cast<double>(samples.size());
    stats.p50_ms = compute_percentile(samples, kPercentile50);
    stats.p95_ms = compute_percentile(samples, kPercentile95);
    stats.p99_ms = compute_percentile(samples, kPercentile99);
    return stats;
}

size_t count_dirty_tiles_in_rect(const GravityRect& bounds,
                                 uint32_t viewport_w,
                                 uint32_t viewport_h,
                                 size_t& out_total_tiles) noexcept {
    constexpr uint32_t kTileSize = static_cast<uint32_t>(GRAVITY_PAINT_TILE_SIZE);
    const uint32_t tiles_x = (viewport_w + kTileSize - 1U) / kTileSize;
    const uint32_t tiles_y = (viewport_h + kTileSize - 1U) / kTileSize;
    out_total_tiles = static_cast<size_t>(tiles_x) * static_cast<size_t>(tiles_y);
    if (!std::isfinite(bounds.x) || !std::isfinite(bounds.y) ||
        !std::isfinite(bounds.width) || !std::isfinite(bounds.height) ||
        bounds.width <= 0.0F || bounds.height <= 0.0F) {
        return 0U;
    }
    const float vp_wf = static_cast<float>(viewport_w);
    const float vp_hf = static_cast<float>(viewport_h);
    const float x0 = std::clamp(bounds.x, 0.0F, vp_wf);
    const float y0 = std::clamp(bounds.y, 0.0F, vp_hf);
    const float x1 = std::clamp(bounds.x + bounds.width, x0, vp_wf);
    const float y1 = std::clamp(bounds.y + bounds.height, y0, vp_hf);
    if (x1 <= x0 || y1 <= y0) return 0U;
    const float tile_f = static_cast<float>(kTileSize);
    const uint32_t tx0 = static_cast<uint32_t>(std::floor(x0 / tile_f));
    const uint32_t ty0 = static_cast<uint32_t>(std::floor(y0 / tile_f));
    const uint32_t tx1 = std::min(tiles_x, static_cast<uint32_t>(std::ceil(x1 / tile_f)));
    const uint32_t ty1 = std::min(tiles_y, static_cast<uint32_t>(std::ceil(y1 / tile_f)));
    return static_cast<size_t>(tx1 - tx0) * static_cast<size_t>(ty1 - ty0);
}

std::string build_incremental_dashboard_html() {
    std::string html =
        "<!DOCTYPE html><html><head><style>"
        "html,body{margin:0;padding:0;width:1920px;height:1080px;background:#e8ecf2;}"
        ".grid{display:grid;grid-template-columns:repeat(4,1fr);gap:16px;padding:16px;width:1888px;}"
        ".card{height:110px;border-radius:12px;border:2px solid #ffffff;"
        "background:linear-gradient(135deg,#1950af,#28aa82);"
        "box-shadow:3px 6px 12px rgba(0,0,0,0.35);}"
        ".pill{width:180px;height:36px;margin:14px;border-radius:8px;background:#d8e4f0;}"
        "#pulse-badge{position:absolute;left:32px;top:32px;width:64px;height:48px;"
        "border-radius:8px;border:2px solid #ffffff;background:#22aa55;}"
        "</style></head><body><div class='grid'>";
    for (size_t c = 0U; c < kIncrementalDashboardCards; ++c) {
        html.append("<div class='card'><div class='pill'>CARD</div></div>");
    }
    html.append("</div><div id='pulse-badge'></div></body></html>");
    return html;
}

void run_incremental_dirty_tile_benchmark(gravity::ThreadPool& pool) {
    using Clock = std::chrono::steady_clock;

    const std::string dash_html = build_incremental_dashboard_html();
    constexpr std::string_view kBenchUrl = "https://bench.gravity.local/dashboard";
    constexpr size_t kPulseStyleCount = 4U;
    constexpr std::array<std::string_view, kPulseStyleCount> kPulseStyles = {{
        "background:#e0483e;border-color:#fff0d0;",
        "background:#2a9d8f;border-color:#e6fff8;",
        "background:#e9a23b;border-color:#fff6e0;",
        "background:#3a66d8;border-color:#e4ecff;",
    }};

    auto make_page = [&](bool disable_incremental) -> gravity::Page {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kFullHdW;
        cfg.viewport_height = kFullHdH;
        cfg.enable_scripting = false;
        cfg.disable_incremental_layout = disable_incremental;
        cfg.job_system = pool.port();
        return gravity::Page::create(&cfg);
    };

    auto page_full = make_page(true);
    auto page_inc = make_page(false);
    if (!page_full.valid() || !page_inc.valid()) return;
    if (page_full.load_html(dash_html, kBenchUrl) != GRAVITY_OK ||
        page_inc.load_html(dash_html, kBenchUrl) != GRAVITY_OK) {
        return;
    }

    const GravityNodeId badge_full = page_full.query_selector("#pulse-badge");
    const GravityNodeId badge_inc = page_inc.query_selector("#pulse-badge");
    if (badge_full == GRAVITY_NODE_INVALID || badge_inc == GRAVITY_NODE_INVALID) return;

    auto mutate_and_render = [](GravityPage* page,
                                GravityNodeId target,
                                std::string_view style_val) -> double {
        GravityDocument* doc = gravity_page_document_mut(page);
        GravityAtomTable* atoms = gravity_document_atoms(doc);
        constexpr std::string_view kStyleAttrName = "style";
        const GravityAtom style_atom =
            gravity_atom_intern(atoms, kStyleAttrName.data(), kStyleAttrName.size());
        const auto t0 = Clock::now();
        (void)gravity_dom_element_set_attr(
            doc, target, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, style_atom,
            style_val.data(), style_val.size());
        (void)gravity_page_render(page);
        const auto t1 = Clock::now();
        return std::chrono::duration<double, std::milli>(t1 - t0).count();
    };

    for (size_t w = 0U; w < kIncrementalWarmupFrames; ++w) {
        const std::string_view st = kPulseStyles[w % kPulseStyles.size()];
        (void)mutate_and_render(page_full.handle(), badge_full, st);
        (void)mutate_and_render(page_inc.handle(), badge_inc, st);
    }

    std::vector<double> full_samples;
    std::vector<double> inc_samples;
    full_samples.reserve(kIncrementalMeasuredFrames);
    inc_samples.reserve(kIncrementalMeasuredFrames);

    size_t total_tiles = 0U;
    size_t dirty_tiles_sum = 0U;
    for (size_t f = 0U; f < kIncrementalMeasuredFrames; ++f) {
        const std::string_view st =
            kPulseStyles[(kIncrementalWarmupFrames + f) % kPulseStyles.size()];
        full_samples.push_back(mutate_and_render(page_full.handle(), badge_full, st));
        inc_samples.push_back(mutate_and_render(page_inc.handle(), badge_inc, st));
        const GravityDamageRegion dmg = gravity_page_last_damage(page_inc.handle());
        size_t frame_total_tiles = 0U;
        const size_t frame_dirty_tiles =
            dmg.is_empty ? 0U : count_dirty_tiles_in_rect(dmg.bounds, kFullHdW, kFullHdH, frame_total_tiles);
        if (frame_total_tiles > 0U) total_tiles = frame_total_tiles;
        dirty_tiles_sum += frame_dirty_tiles;
    }

    const FrameLatencyStats full_stats = summarize_frame_latencies(full_samples);
    const FrameLatencyStats inc_stats = summarize_frame_latencies(inc_samples);
    const double avg_dirty_tiles =
        static_cast<double>(dirty_tiles_sum) / static_cast<double>(kIncrementalMeasuredFrames);
    const double dirty_tile_ratio_pct =
        (total_tiles > 0U) ? (avg_dirty_tiles / static_cast<double>(total_tiles)) * kPercentScale : 0.0;
    const double speedup_p50 =
        full_stats.p50_ms / std::max(inc_stats.p50_ms, kMinPositiveMs);
    const double speedup_mean =
        full_stats.mean_ms / std::max(inc_stats.mean_ms, kMinPositiveMs);

    const GravityFramebuffer* fb_full = page_full.framebuffer();
    const GravityFramebuffer* fb_inc = page_inc.framebuffer();
    size_t full_bytes = 0U;
    size_t inc_bytes = 0U;
    const uint8_t* full_px = gravity_framebuffer_pixels(fb_full, &full_bytes);
    const uint8_t* inc_px = gravity_framebuffer_pixels(fb_inc, &inc_bytes);
    const bool bit_exact = (full_px != nullptr && inc_px != nullptr &&
                            full_bytes == inc_bytes &&
                            std::memcmp(full_px, inc_px, full_bytes) == 0);
    const bool meets_60fps = (inc_stats.p99_ms <= kTarget60FpsBudgetMs);

    std::printf(
        "[bench] page_full_frame (%ux%u, %zu frames, %ut): mean=%.3f ms p50=%.3f ms p95=%.3f ms p99=%.3f ms\n",
        kFullHdW, kFullHdH, kIncrementalMeasuredFrames, pool.worker_count(),
        full_stats.mean_ms, full_stats.p50_ms, full_stats.p95_ms, full_stats.p99_ms);
    std::printf(
        "[bench] page_incremental_dirty_tile (%ux%u, %zu frames, %ut): mean=%.3f ms p50=%.3f ms p95=%.3f ms p99=%.3f ms | "
        "dirty_tiles=%.1f/%zu (%.2f%%) | speedup=%.2fx (p50) %.2fx (mean) | 60fps_p99=%s bit_exact=%s\n",
        kFullHdW, kFullHdH, kIncrementalMeasuredFrames, pool.worker_count(),
        inc_stats.mean_ms, inc_stats.p50_ms, inc_stats.p95_ms, inc_stats.p99_ms,
        avg_dirty_tiles, total_tiles, dirty_tile_ratio_pct,
        speedup_p50, speedup_mean,
        meets_60fps ? "PASS" : "OVER_BUDGET",
        bit_exact ? "yes" : "NO");
}

std::string build_large_html_payload() {
    std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0}.card{display:flex;padding:8px;border:1px solid #334;"
        "background:linear-gradient(90deg,#112233,#445566);box-shadow:2px 4px 6px #000}"
        ".badge{width:40px;height:20px;opacity:0.8;transform:translate(2px,1px)}"
        "</style></head><body>";
    constexpr std::string_view kChunk =
        "<div class='card' data-role='row'><span class='badge'>Item</span>"
        "<p class='txt'>Gravity benchmark &amp; entity check &copy; 2026 &mdash; fast!</p></div>\n";
    html.reserve(kTokRepeatCount * kChunk.size() + 512U);
    for (size_t i = 0U; i < kTokRepeatCount; ++i) {
        html.append(kChunk);
    }
    html.append("</body></html>");
    return html;
}

void noop_tok_cb(const GravityHtmlToken* tok, void* ctx) {
    if (ctx != nullptr && tok != nullptr) {
        *static_cast<size_t*>(ctx) += 1U;
    }
}

} /* namespace */

int main() {
    using Clock = std::chrono::steady_clock;

    const std::string large_html = build_large_html_payload();
    const double payload_mib =
        static_cast<double>(large_html.size()) / static_cast<double>(kBytesPerMiB);

    /* 1. Tokenizer benchmark */
    size_t tok_count = 0U;
    const auto t0 = Clock::now();
    constexpr size_t kTokRuns = 8U;
    for (size_t r = 0U; r < kTokRuns; ++r) {
        GravityHtmlTokenizerConfig cfg{};
        cfg.limits = gravity_html_default_limits();
        cfg.on_token = &noop_tok_cb;
        cfg.token_ctx = &tok_count;
        GravityHtmlTokenizer* tok = gravity_html_tokenizer_create(&cfg);
        gravity_html_tokenizer_feed_utf8(
            tok, reinterpret_cast<const uint8_t*>(large_html.data()), large_html.size(), true);
        gravity_html_tokenizer_destroy(tok);
    }
    const auto t1 = Clock::now();
    const double tok_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double tok_mbps = (payload_mib * static_cast<double>(kTokRuns)) / (tok_ms / kMsPerSec);
    std::printf("[bench] html_tokenizer: %.2f MiB processed in %.2f ms (%.1f MiB/s, %zu tokens)\n",
                payload_mib * static_cast<double>(kTokRuns), tok_ms, tok_mbps, tok_count);

    /* 2. Tree builder benchmark */
    constexpr std::string_view kPageHtml =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0}.grid{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;width:780px}"
        ".cell{height:60px;background:linear-gradient(45deg,#224488,#44aa88);border-radius:6px;"
        "box-shadow:1px 2px 4px rgba(0,0,0,0.4)}"
        "table{width:780px;border-collapse:collapse}td{height:24px;border:1px solid #999}"
        "</style></head><body>"
        "<div class='grid'>"
        "<div class='cell'>1</div><div class='cell'>2</div><div class='cell'>3</div><div class='cell'>4</div>"
        "<div class='cell'>5</div><div class='cell'>6</div><div class='cell'>7</div><div class='cell'>8</div>"
        "</div>"
        "<table><tr><td colspan='2'>Header</td></tr><tr><td>A</td><td>B</td></tr></table>"
        "</body></html>";

    const auto p0 = Clock::now();
    for (size_t i = 0U; i < kTreeIterations; ++i) {
        GravityDocument* doc = nullptr;
        if (gravity_html_parse_utf8(kPageHtml.data(), kPageHtml.size(), nullptr, &doc) == GRAVITY_OK) {
            gravity_document_destroy(doc);
        }
    }
    const auto p1 = Clock::now();
    const double tree_ms = std::chrono::duration<double, std::milli>(p1 - p0).count();
    std::printf("[bench] html_tree_parse: %zu docs in %.2f ms (%.3f ms/doc)\n",
                kTreeIterations, tree_ms, tree_ms / static_cast<double>(kTreeIterations));

    /* 3. CSS cascade + Flex/Grid/Table Layout benchmark */
    GravityDocument* bench_doc = nullptr;
    if (gravity_html_parse_utf8(kPageHtml.data(), kPageHtml.size(), nullptr, &bench_doc) == GRAVITY_OK &&
        bench_doc != nullptr) {
        const auto c0 = Clock::now();
        for (size_t i = 0U; i < kCssLayoutIterations; ++i) {
            auto st = gravity::StyleTree::resolve_document(bench_doc);
            GravityLayoutOptions lo = gravity_layout_default_options();
            lo.viewport_width_px = static_cast<float>(kBenchViewW);
            lo.viewport_height_px = static_cast<float>(kBenchViewH);
            auto lo_tree = gravity::LayoutTree::compute(bench_doc, st.handle(), &lo);
            (void)gravity_layout_box_count(lo_tree.handle());
        }
        const auto c1 = Clock::now();
        const double css_layout_ms = std::chrono::duration<double, std::milli>(c1 - c0).count();
        std::printf("[bench] css_cascade+layout: %zu runs in %.2f ms (%.3f ms/run)\n",
                    kCssLayoutIterations, css_layout_ms,
                    css_layout_ms / static_cast<double>(kCssLayoutIterations));

        /* 4. Paint DisplayList + SDF/Gradient/Shadow Rasterizer benchmark */
        auto st = gravity::StyleTree::resolve_document(bench_doc);
        GravityLayoutOptions lo = gravity_layout_default_options();
        lo.viewport_width_px = static_cast<float>(kBenchViewW);
        lo.viewport_height_px = static_cast<float>(kBenchViewH);
        auto lo_tree = gravity::LayoutTree::compute(bench_doc, st.handle(), &lo);
        auto dl = gravity::DisplayList::build(lo_tree.handle());
        auto fb = gravity::Framebuffer::create(kBenchViewW, kBenchViewH);

        const auto r0 = Clock::now();
        for (size_t i = 0U; i < kPaintIterations; ++i) {
            fb.clear(GravityCssColor{255U, 255U, 255U, 255U});
            (void)fb.rasterize(dl.handle());
        }
        const auto r1 = Clock::now();
        const double paint_ms = std::chrono::duration<double, std::milli>(r1 - r0).count();
        const double mpix_per_sec =
            (static_cast<double>(kBenchViewW) * kBenchViewH * static_cast<double>(kPaintIterations)) /
            1.0e6 / (paint_ms / kMsPerSec);
        std::printf("[bench] paint_rasterize (%ux%u): %zu frames in %.2f ms (%.3f ms/frame, %.1f MPix/s)\n",
                    kBenchViewW, kBenchViewH, kPaintIterations, paint_ms,
                    paint_ms / static_cast<double>(kPaintIterations), mpix_per_sec);

        /* 5. Full HD (1920x1080) 64x64 Tile Parallel AVX2/NEON vs 1T Scalar Rasterizer benchmark */
        std::string hd_html =
            "<!DOCTYPE html><html><head><style>"
            "body{margin:0;padding:16px;background:#e8ecf2}"
            ".grid{display:grid;grid-template-columns:repeat(4,1fr);gap:16px;width:1888px}"
            ".card{height:110px;border-radius:12px;border:2px solid rgba(255,255,255,0.6);"
            "background:linear-gradient(135deg,rgba(25,80,175,0.92),rgba(40,170,130,0.88));"
            "box-shadow:3px 6px 12px rgba(0,0,0,0.35)}"
            ".pill{width:180px;height:36px;margin:14px;border-radius:8px;opacity:0.78;"
            "background:rgba(255,255,255,0.85)}"
            "</style></head><body><div class='grid'>";
        for (size_t c = 0U; c < kHdGridCells; ++c) {
            hd_html.append("<div class='card'><div class='pill'>CARD</div></div>");
        }
        hd_html.append("</div></body></html>");

        GravityDocument* hd_doc = nullptr;
        if (gravity_html_parse_utf8(hd_html.data(), hd_html.size(), nullptr, &hd_doc) == GRAVITY_OK &&
            hd_doc != nullptr) {
            auto hd_st = gravity::StyleTree::resolve_document(hd_doc);
            GravityLayoutOptions hd_lo = gravity_layout_default_options();
            hd_lo.viewport_width_px = static_cast<float>(kFullHdW);
            hd_lo.viewport_height_px = static_cast<float>(kFullHdH);
            auto hd_layout = gravity::LayoutTree::compute(hd_doc, hd_st.handle(), &hd_lo);
            auto hd_dl = gravity::DisplayList::build(hd_layout.handle());
            auto hd_fb = gravity::Framebuffer::create(kFullHdW, kFullHdH);
            auto pool = gravity::ThreadPool::create(GRAVITY_REF_THREAD_POOL_AUTO_THREADS);

            GravityRasterizeOptions opts_scalar{};
            opts_scalar.disable_simd = true;

            GravityRasterizeOptions opts_simd_1t{};
            opts_simd_1t.disable_simd = false;

            GravityRasterizeOptions opts_simd_nt{};
            opts_simd_nt.disable_simd = false;
            opts_simd_nt.job_system = pool.port();

            const auto s0 = Clock::now();
            for (size_t i = 0U; i < kHdPaintIterations; ++i) {
                hd_fb.clear(GravityCssColor{255U, 255U, 255U, 255U});
                (void)hd_fb.rasterize_ex(hd_dl.handle(), &opts_scalar);
            }
            const auto s1 = Clock::now();

            const auto v0 = Clock::now();
            for (size_t i = 0U; i < kHdPaintIterations; ++i) {
                hd_fb.clear(GravityCssColor{255U, 255U, 255U, 255U});
                (void)hd_fb.rasterize_ex(hd_dl.handle(), &opts_simd_1t);
            }
            const auto v1 = Clock::now();

            const auto p2 = Clock::now();
            for (size_t i = 0U; i < kHdPaintIterations; ++i) {
                hd_fb.clear(GravityCssColor{255U, 255U, 255U, 255U});
                (void)hd_fb.rasterize_ex(hd_dl.handle(), &opts_simd_nt);
            }
            const auto p3 = Clock::now();

            const double scalar_ms = std::chrono::duration<double, std::milli>(s1 - s0).count();
            const double simd1_ms = std::chrono::duration<double, std::milli>(v1 - v0).count();
            const double simdn_ms = std::chrono::duration<double, std::milli>(p3 - p2).count();
            const double total_mpix =
                static_cast<double>(kFullHdW) * kFullHdH * static_cast<double>(kHdPaintIterations) / 1.0e6;
            std::printf("[bench] paint_rasterize_scalar_1t (%ux%u): %.2f ms (%.3f ms/frame, %.1f MPix/s)\n",
                        kFullHdW, kFullHdH, scalar_ms,
                        scalar_ms / static_cast<double>(kHdPaintIterations),
                        total_mpix / (scalar_ms / kMsPerSec));
            std::printf("[bench] paint_rasterize_avx2_1t (%ux%u): %.2f ms (%.3f ms/frame, %.1f MPix/s, %.2fx)\n",
                        kFullHdW, kFullHdH, simd1_ms,
                        simd1_ms / static_cast<double>(kHdPaintIterations),
                        total_mpix / (simd1_ms / kMsPerSec),
                        scalar_ms / simd1_ms);
            std::printf("[bench] paint_rasterize_avx2_tile_%ut (%ux%u): %.2f ms (%.3f ms/frame, %.1f MPix/s, %.2fx vs scalar)\n",
                        pool.worker_count(), kFullHdW, kFullHdH, simdn_ms,
                        simdn_ms / static_cast<double>(kHdPaintIterations),
                        total_mpix / (simdn_ms / kMsPerSec),
                        scalar_ms / simdn_ms);

            /* 6. 60 FPS GravityPage Full-Frame vs Incremental Dirty-Tile Benchmark */
            run_incremental_dirty_tile_benchmark(pool);

            gravity_document_destroy(hd_doc);
        }

        gravity_document_destroy(bench_doc);
    }

    return 0;
}
