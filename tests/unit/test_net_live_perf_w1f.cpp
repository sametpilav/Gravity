#include "gravity/gravity.hpp"
#ifdef GRAVITY_HAVE_NET_CURL
#include "gravity/adapters/net_curl.h"
#endif
#include "test_harness.h"

namespace {

int test_w1f_net_font_perf_smoke() {
    /* RFC 9110/9113, OpenType 1.9 GPOS, 4-phase subpixel glyph & resampling named constants */
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_MAX_CONNS_PER_HOST == 6);
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_MAX_TOTAL_CONNS == 32);
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_KEEPALIVE_IDLE_MS == 30000);
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_HTTP2_MAX_CONCURRENT_STREAMS == 100);
    GRAVITY_TEST_CHECK(GRAVITY_FONT_SUBPIXEL_PHASE_COUNT == 4);
    GRAVITY_TEST_CHECK(GRAVITY_FONT_SUBPIXEL_PHASE_MASK == 3);
    GRAVITY_TEST_CHECK(GRAVITY_OT_GPOS_LOOKUP_CURSIVE == 3);
    GRAVITY_TEST_CHECK(GRAVITY_OT_GPOS_LOOKUP_MARK_TO_BASE == 4);
    GRAVITY_TEST_CHECK(GRAVITY_IMAGE_RESAMPLE_LANCZOS_A == 3);

    /* Zero-initialized ABI slots for Track 1F */
    const GravityPageConfig pcfg = gravity_page_default_config();
    GRAVITY_TEST_CHECK(!pcfg.has_deterministic_random_seed && pcfg.deterministic_random_seed == 0ULL);
    GRAVITY_TEST_CHECK(pcfg.snapshot_dir_utf8 == nullptr);
    GRAVITY_TEST_CHECK(pcfg.max_connections_per_host == 0U);
    GRAVITY_TEST_CHECK(!pcfg.disable_incremental_layout);
    GRAVITY_TEST_CHECK(pcfg.image_resample_filter == GRAVITY_IMAGE_RESAMPLE_AUTO);
    GRAVITY_TEST_CHECK(!pcfg.enable_subpixel_glyphs);

    const GravityShapedGlyph sg{};
    GRAVITY_TEST_CHECK(sg.x_offset_px == 0.0F && sg.y_offset_px == 0.0F && sg.subpixel_phase == 0U);

    const GravityGlyphPort gp{};
    GRAVITY_TEST_CHECK(gp.rasterize_shaped_run_subpixel == nullptr);

    const GravityRasterizeOptions ropts{};
    GRAVITY_TEST_CHECK(ropts.image_resample_filter == GRAVITY_IMAGE_RESAMPLE_AUTO);
    GRAVITY_TEST_CHECK(!ropts.enable_subpixel_glyphs);

#ifdef GRAVITY_HAVE_NET_CURL
    const GravityNetCurlConfig ncfg = gravity_net_curl_default_config();
    GRAVITY_TEST_CHECK(ncfg.max_connections_per_host == 0U);
    GRAVITY_TEST_CHECK(ncfg.max_total_connections == 0U);
    GRAVITY_TEST_CHECK(ncfg.keepalive_idle_timeout_ms == 0U);
    GRAVITY_TEST_CHECK(!ncfg.disable_connection_pool);
    GRAVITY_TEST_CHECK(!ncfg.enable_http_cache);
    GRAVITY_TEST_CHECK(ncfg.max_http_cache_entries == 0U);
#endif
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1f_net_font_perf_smoke);
    GRAVITY_TEST_SUMMARY();
}
