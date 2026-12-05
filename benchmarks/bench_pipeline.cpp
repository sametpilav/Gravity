#include "gravity/gravity.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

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
            gravity_document_destroy(hd_doc);
        }

        gravity_document_destroy(bench_doc);
    }

    return 0;
}
