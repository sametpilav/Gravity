#include "gravity/gravity.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

int max_pixel_diff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size()) return 999;
    int max_d = 0;
    for (size_t i = 0U; i < a.size(); ++i) {
        const int d = std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
        if (d > max_d) max_d = d;
    }
    return max_d;
}

std::vector<uint8_t> rasterize_to_vec(const GravityDisplayList* dl,
                                      uint32_t w,
                                      uint32_t h,
                                      const GravityRasterizeOptions& opts) {
    auto fb = gravity::Framebuffer::create(w, h);
    check(fb.valid(), "framebuffer_create");
    fb.clear(GravityCssColor{245U, 247U, 250U, 255U});
    check(fb.rasterize_ex(dl, &opts) == GRAVITY_OK, "rasterize_ex");
    const auto sp = fb.pixels();
    return std::vector<uint8_t>(sp.begin(), sp.end());
}

} /* namespace */

int main() {
    auto pool = gravity::ThreadPool::create(GRAVITY_REF_THREAD_POOL_AUTO_THREADS);
    check(pool.valid(), "thread_pool_create_auto");
    check(pool.worker_count() >= 1U, "thread_pool_workers_positive");
    std::printf("[tile-simd] workers=%u avx2=%d neon=%d\n",
                pool.worker_count(),
                gravity_paint_cpu_has_avx2() ? 1 : 0,
                gravity_paint_cpu_has_neon() ? 1 : 0);

    /* Nested parallel_for inside pool worker must not deadlock */
    struct NestedCtx {
        GravityJobSystemPort port;
        std::atomic<int> sum{0};
    } nctx{pool.port()};
    nctx.port.parallel_for(
        8U, 1U,
        [](size_t s, size_t e, uint32_t, void* p) {
            auto* c = static_cast<NestedCtx*>(p);
            for (size_t i = s; i < e; ++i) {
                c->port.parallel_for(
                    4U, 1U,
                    [](size_t s2, size_t e2, uint32_t, void* p2) {
                        auto* c2 = static_cast<NestedCtx*>(p2);
                        c2->sum.fetch_add(static_cast<int>(e2 - s2), std::memory_order_relaxed);
                    },
                    c, c->port.port_ctx);
            }
        },
        &nctx, nctx.port.port_ctx);
    check(nctx.sum.load() == 32, "nested_parallel_for_no_deadlock");

    /* Complex CSS scene crossing multiple 64x64 tile borders + unaligned tail pixels (333x269) */
    constexpr uint32_t kTestW = 333U;
    constexpr uint32_t kTestH = 269U;
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;padding:12px;background:#eef2f7}"
        ".wrap{width:300px;padding:10px;border:3px dashed #334455;border-radius:14px;"
        "background:linear-gradient(45deg,rgba(20,90,180,0.85),rgba(40,190,130,0.75));"
        "box-shadow:3px 4px 8px rgba(0,0,0,0.45)}"
        ".layer{margin-top:8px;padding:12px;border-radius:10px;background:rgba(240,60,90,0.72);"
        "opacity:0.68}"
        ".inner{height:48px;background:linear-gradient(90deg,#112233,#778899);opacity:0.55;"
        "border:2px double #ffffff;transform:rotate(8deg) translate(6px,3px)}"
        ".clipbox{width:90px;height:40px;overflow:hidden;background:#101010;opacity:0.8}"
        ".wide{width:150px;height:30px;background:rgba(255,200,0,0.8)}"
        "</style></head><body>"
        "<div class='wrap'><div class='layer'><div class='inner'>GRAVITY SIMD</div></div>"
        "<div class='clipbox'><div class='wide'>CLIPPED</div></div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    check(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK &&
              doc != nullptr,
          "parse_complex_html");
    auto st = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions lo = gravity_layout_default_options();
    lo.viewport_width_px = static_cast<float>(kTestW);
    lo.viewport_height_px = static_cast<float>(kTestH);
    auto layout = gravity::LayoutTree::compute(doc, st.handle(), &lo);
    auto dl = gravity::DisplayList::build(layout.handle());
    check(dl.valid(), "display_list_valid");

    GravityRasterizeOptions opt_scalar_1t{};
    opt_scalar_1t.disable_simd = true;

    GravityRasterizeOptions opt_simd_1t{};
    opt_simd_1t.disable_simd = false;

    GravityRasterizeOptions opt_simd_nt{};
    opt_simd_nt.disable_simd = false;
    opt_simd_nt.job_system = pool.port();

    const auto img_scalar_1t = rasterize_to_vec(dl.handle(), kTestW, kTestH, opt_scalar_1t);
    const auto img_simd_1t = rasterize_to_vec(dl.handle(), kTestW, kTestH, opt_simd_1t);
    const auto img_simd_nt = rasterize_to_vec(dl.handle(), kTestW, kTestH, opt_simd_nt);

    const int diff_simd_vs_scalar = max_pixel_diff(img_scalar_1t, img_simd_1t);
    const int diff_nt_vs_1t = max_pixel_diff(img_simd_1t, img_simd_nt);
    std::printf("[tile-simd] max_diff(scalar_1t vs simd_1t)=%d, max_diff(simd_1t vs simd_nt)=%d\n",
                diff_simd_vs_scalar, diff_nt_vs_1t);
    check(diff_simd_vs_scalar <= 1, "simd_matches_scalar_within_1lsb");
    check(diff_nt_vs_1t == 0, "parallel_tiles_bitexact_with_1t_simd");

    /* Differential check on translucent alpha-blended solid span + opacity group via GravityPage */
    GravityPageConfig cfg1 = gravity_page_default_config();
    cfg1.viewport_width = kTestW;
    cfg1.viewport_height = kTestH;
    auto page1 = gravity::Page::create(&cfg1);
    check(page1.valid() && page1.load_html(kHtml) == GRAVITY_OK, "page1_load");

    GravityPageConfig cfg2 = gravity_page_default_config();
    cfg2.viewport_width = kTestW;
    cfg2.viewport_height = kTestH;
    cfg2.job_system = pool.port();
    auto page2 = gravity::Page::create(&cfg2);
    check(page2.valid() && page2.load_html(kHtml) == GRAVITY_OK, "page2_load_parallel");

    size_t len1 = 0U, len2 = 0U;
    const uint8_t* px1 = gravity_framebuffer_pixels(gravity_page_framebuffer(page1.handle()), &len1);
    const uint8_t* px2 = gravity_framebuffer_pixels(gravity_page_framebuffer(page2.handle()), &len2);
    check(len1 == len2 && len1 > 0U, "page_fb_sizes_equal");
    if (px1 != nullptr && px2 != nullptr && len1 == len2) {
        const std::vector<uint8_t> v1(px1, px1 + len1);
        const std::vector<uint8_t> v2(px2, px2 + len2);
        check(max_pixel_diff(v1, v2) <= 1, "page_parallel_matches_single_thread");
    }

#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    /* Verify glyph port text rendering in parallel tiles matches single-threaded scalar */
    {
        gravity::BuiltinCodecs codecs;
        if (codecs.valid()) {
            GravityRasterizeOptions glyph_scalar{};
            glyph_scalar.glyph_port = codecs.glyph_port();
            glyph_scalar.disable_simd = true;

            GravityRasterizeOptions glyph_parallel{};
            glyph_parallel.glyph_port = codecs.glyph_port();
            glyph_parallel.disable_simd = false;
            glyph_parallel.job_system = pool.port();

            const auto g1 = rasterize_to_vec(dl.handle(), kTestW, kTestH, glyph_scalar);
            const auto g2 = rasterize_to_vec(dl.handle(), kTestW, kTestH, glyph_parallel);
            check(max_pixel_diff(g1, g2) <= 1, "glyph_parallel_tiles_match_scalar");
        }
    }
#endif

    /* Synthetic smooth glyph alpha-mask spanning tile seam x=64 & testing AVX2 mask span + tail */
    {
        static constexpr uint32_t kGlyphW = 18U;
        static constexpr uint32_t kGlyphH = 14U;
        uint8_t mock_alpha[kGlyphW * kGlyphH]{};
        for (uint32_t r = 0U; r < kGlyphH; ++r) {
            for (uint32_t c = 0U; c < kGlyphW; ++c) {
                mock_alpha[r * kGlyphW + c] = static_cast<uint8_t>((c * 14U + r * 3U) & 0xFFU);
            }
        }
        GravityGlyphPort mock_glyph{};
        mock_glyph.user_ctx = mock_alpha;
        mock_glyph.rasterize_codepoint = [](uint32_t, float, uint16_t, GravityGlyphBitmap* out_bmp,
                                            void** out_tok, void* ctx) -> bool {
            out_bmp->bearing_x = 0;
            out_bmp->bearing_y = static_cast<int32_t>(kGlyphH);
            out_bmp->width = kGlyphW;
            out_bmp->height = kGlyphH;
            out_bmp->advance_px = static_cast<float>(kGlyphW + 2U);
            out_bmp->alpha_coverage = static_cast<const uint8_t*>(ctx);
            if (out_tok != nullptr) *out_tok = nullptr;
            return true;
        };

        constexpr std::string_view kMaskHtml =
            "<!DOCTYPE html><html><body style='margin:0;padding-left:52px;padding-top:54px;"
            "font-size:20px;color:rgba(15,85,210,0.92)'>AB</body></html>";
        GravityDocument* mdoc = nullptr;
        check(gravity_html_parse_utf8(kMaskHtml.data(), kMaskHtml.size(), nullptr, &mdoc) ==
                      GRAVITY_OK &&
                  mdoc != nullptr,
              "parse_glyph_mask_html");
        auto mst = gravity::StyleTree::resolve_document(mdoc);
        GravityLayoutOptions mlo = gravity_layout_default_options();
        mlo.viewport_width_px = 160.0F;
        mlo.viewport_height_px = 140.0F;
        auto mlay = gravity::LayoutTree::compute(mdoc, mst.handle(), &mlo);
        auto mdl = gravity::DisplayList::build(mlay.handle());

        GravityRasterizeOptions gs{};
        gs.glyph_port = mock_glyph;
        gs.disable_simd = true;

        GravityRasterizeOptions gp{};
        gp.glyph_port = mock_glyph;
        gp.disable_simd = false;
        gp.job_system = pool.port();

        const auto m1 = rasterize_to_vec(mdl.handle(), 160U, 140U, gs);
        const auto m2 = rasterize_to_vec(mdl.handle(), 160U, 140U, gp);
        const int glyph_diff = max_pixel_diff(m1, m2);
        std::printf("[tile-simd] glyph_mask_max_diff=%d\n", glyph_diff);
        check(glyph_diff <= 1, "glyph_alpha_mask_simd_matches_scalar");
        gravity_document_destroy(mdoc);
    }

    /* Phase 18 SIMD-vs-scalar parity across tile seams for radial/conic, clip-path, inset shadow, blend & blur */
    {
        constexpr std::string_view kP18Html =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
            "<div style='width:140px;height:70px;background:radial-gradient(#ff2200,#0044ff);"
            "clip-path:polygon(0% 0%,100% 10%,90% 100%,10% 90%);border:3px solid #222;border-radius:12px;"
            "box-shadow:inset 6px 4px 4px rgba(0,0,0,0.4)'></div>"
            "<div style='width:140px;height:60px;background:conic-gradient(#ff0000,#00ff00,#0000ff);"
            "filter:blur(1.5px);mix-blend-mode:multiply'></div>"
            "</body></html>";
        GravityDocument* p18doc = nullptr;
        check(gravity_html_parse_utf8(kP18Html.data(), kP18Html.size(), nullptr, &p18doc) == GRAVITY_OK &&
                  p18doc != nullptr,
              "parse_p18_parity");
        auto pst = gravity::StyleTree::resolve_document(p18doc);
        GravityLayoutOptions plo = gravity_layout_default_options();
        plo.viewport_width_px = 160.0F;
        plo.viewport_height_px = 140.0F;
        auto play = gravity::LayoutTree::compute(p18doc, pst.handle(), &plo);
        auto pdl = gravity::DisplayList::build(play.handle());

        GravityRasterizeOptions p18_s{};
        p18_s.disable_simd = true;
        GravityRasterizeOptions p18_p{};
        p18_p.disable_simd = false;
        p18_p.job_system = pool.port();

        const auto pv1 = rasterize_to_vec(pdl.handle(), 160U, 140U, p18_s);
        const auto pv2 = rasterize_to_vec(pdl.handle(), 160U, 140U, p18_p);
        const int p18_diff = max_pixel_diff(pv1, pv2);
        std::printf("[tile-simd] phase18_fx_max_diff=%d\n", p18_diff);
        check(p18_diff <= 1, "phase18_simd_parallel_matches_scalar");
        gravity_document_destroy(p18doc);
    }

    gravity_document_destroy(doc);

    if (g_failures == 0) {
        std::printf("[unit_rasterizer_simd_tiles] ALL PASSED\n");
        return 0;
    }
    return 1;
}
