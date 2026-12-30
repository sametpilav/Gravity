#include "gravity/gravity.h"
#include "gravity/adapters/net_curl.h"
#include "gravity/adapters/reference_ports.h"
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
#include "gravity/codecs/codecs.h"
#endif
#include "test_harness.h"

#include <string.h>

static void on_c11_click(GravityDomEvent* ev, void* ctx) {
    int* hits = (int*)ctx;
    if (ev != NULL && hits != NULL && ev->phase == GRAVITY_EVENT_AT_TARGET) {
        *hits += 1;
    }
}

static int test_c11_version_and_status(void) {
    const char* ver = gravity_version_string();
    GRAVITY_TEST_CHECK(ver != NULL);
    GRAVITY_TEST_CHECK(strcmp(ver, "0.1.0") == 0);
    GRAVITY_TEST_CHECK(strcmp(gravity_status_string(GRAVITY_OK), "OK") == 0);
    return 0;
}

static int test_c11_arena_and_atom(void) {
    GravityArenaConfig cfg = gravity_arena_default_config();
    GravityArena* arena = gravity_arena_create(&cfg);
    GRAVITY_TEST_CHECK(arena != NULL);

    char* copy = gravity_arena_strdup_n(arena, "gravity", 7);
    GRAVITY_TEST_CHECK(copy != NULL);
    GRAVITY_TEST_CHECK(strcmp(copy, "gravity") == 0);

    GravityAtomTable* atoms = gravity_atom_table_create(NULL, 128);
    GRAVITY_TEST_CHECK(atoms != NULL);
    GRAVITY_TEST_CHECK(gravity_atom_intern_ascii_lower(atoms, "DIV", 3) == GRAVITY_ATOM_DIV);
    GRAVITY_TEST_CHECK(gravity_atom_intern(atoms, "foreignObject", 13) == GRAVITY_ATOM_FOREIGN_OBJECT);

    gravity_atom_table_destroy(atoms);
    gravity_arena_destroy(arena);
    return 0;
}

static int test_c11_url_encoding_dom_and_css(void) {
    /* Encoding C11 ABI */
    GRAVITY_TEST_CHECK(gravity_encoding_from_label("utf-8", 5) == GRAVITY_ENC_UTF8);

    /* URL SearchParams + IDNA C11 ABI */
    GravityOwnedBuffer ascii_dom = {0};
    const char u_dom[] = "b\xC3\xBC" "cher.example";
    GRAVITY_TEST_CHECK(gravity_url_domain_to_ascii(u_dom, strlen(u_dom), NULL, &ascii_dom) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(ascii_dom.length > 0u);
    gravity_owned_buffer_free(&ascii_dom);

    GravityUrlSearchParams* sp = gravity_url_search_params_create("a=1&b=2", 7, NULL);
    GRAVITY_TEST_CHECK(sp != NULL && gravity_url_search_params_count(sp) == 2u);
    GRAVITY_TEST_CHECK(gravity_url_search_params_set(sp, "b", 1, "42", 2) == GRAVITY_OK);
    GravityStrSpan b_val = {0};
    GRAVITY_TEST_CHECK(gravity_url_search_params_get(sp, "b", 1, &b_val));
    GRAVITY_TEST_CHECK(b_val.length == 2u && memcmp(b_val.data, "42", 2) == 0);
    gravity_url_search_params_destroy(sp);

    /* DOM Events + MutationObserver + Dirty flags */
    GravityDocument* doc = gravity_document_create(NULL, 0u);
    GRAVITY_TEST_CHECK(doc != NULL);
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    GravityNodeId el = gravity_dom_create_element(
        doc, GRAVITY_NS_HTML, gravity_atom_intern(atoms, "div", 3));
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, gravity_document_root(doc), el) == GRAVITY_OK);
    GRAVITY_TEST_CHECK((gravity_dom_node_dirty_flags(doc, gravity_document_root(doc)) & GRAVITY_DIRTY_ALL) != 0u);
    gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));

    int hits = 0;
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(doc, el, "click", 5, on_c11_click, &hits, false) == GRAVITY_OK);
    GravityDomEvent ev = {0};
    ev.type = "click";
    ev.type_len = 5;
    ev.bubbles = true;
    GRAVITY_TEST_CHECK(gravity_dom_dispatch_event(doc, el, &ev));
    GRAVITY_TEST_CHECK(hits == 1);
    gravity_document_destroy(doc);

    /* CSS Color 4 C11 ABI */
    GravityCssColor mixed = {0};
    const char mix_s[] = "color-mix(in srgb, #ff0000 50%, #0000ff 50%)";
    GRAVITY_TEST_CHECK(gravity_css_parse_color(mix_s, strlen(mix_s), &mixed));
    GRAVITY_TEST_CHECK(mixed.r > 100u && mixed.b > 100u && mixed.g == 0u);
    return 0;
}

static int test_c11_reference_adapters_and_codecs(void) {
    GravityCountingAllocatorState alloc_state = {0};
    GRAVITY_TEST_CHECK(gravity_ref_counting_allocator_init(&alloc_state, NULL, 4096u) == GRAVITY_OK);
    void* p = alloc_state.port.alloc(128u, 8u, alloc_state.port.user_ctx);
    GRAVITY_TEST_CHECK(p != NULL && alloc_state.live_bytes == 128u);
    GRAVITY_TEST_CHECK(alloc_state.port.alloc(8192u, 8u, alloc_state.port.user_ctx) == NULL);
    GRAVITY_TEST_CHECK(alloc_state.rejected_alloc_count == 1u);
    alloc_state.port.free(p, 128u, 8u, alloc_state.port.user_ctx);
    GRAVITY_TEST_CHECK(alloc_state.live_bytes == 0u && alloc_state.peak_bytes == 128u);

    GravityFixedTextPortState text_state = {0};
    GRAVITY_TEST_CHECK(gravity_ref_fixed_text_port_init(&text_state, 0.5F, 0.8F, 0.2F) == GRAVITY_OK);
    GravityTextMetrics tm = text_state.port.measure_text("ABCD", 4u, 20.0F, 400u, text_state.port.user_ctx);
    GRAVITY_TEST_CHECK(tm.width_px > 39.9F && tm.width_px < 40.1F);

    const uint8_t ok_body[] = "hello";
    const GravityStaticRouteEntry routes[1] = {{
        "https://ref.local/hi", 20u, 200u, "text/plain", 10u, ok_body, 5u
    }};
    GravityStaticTransportState tr_state = {0};
    GRAVITY_TEST_CHECK(gravity_ref_static_transport_init(&tr_state, routes, 1u, &alloc_state.port) == GRAVITY_OK);
    GravityUrl* u = NULL;
    GRAVITY_TEST_CHECK(gravity_url_parse("https://ref.local/hi", 20u, NULL, NULL, &u) == GRAVITY_OK);
    GravityTransportRequest req = {0};
    req.method = GRAVITY_HTTP_GET;
    req.url = u;
    GravityTransportResponse resp = {0};
    GRAVITY_TEST_CHECK(tr_state.port.execute(&req, &resp, tr_state.port.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(resp.status_code == 200u && resp.body_len == 5u && tr_state.request_count == 1u);
    if (resp.release != NULL) {
        resp.release(&resp, resp.release_ctx);
    }
    gravity_url_destroy(u);
    GRAVITY_TEST_CHECK(alloc_state.live_bytes == 0u);

#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    GravityCodecs* codecs = gravity_codecs_create(NULL);
    GRAVITY_TEST_CHECK(codecs != NULL);
    GravityImageDecoderPort img_p = gravity_codecs_image_port(codecs);
    GRAVITY_TEST_CHECK(img_p.decode_image != NULL && img_p.free_image != NULL);
    GRAVITY_TEST_CHECK(!gravity_codecs_has_font(codecs));
    gravity_codecs_destroy(codecs);
#endif
    return 0;
}

static int test_c11_full_page_pipeline(void) {
    const char html[] = "<!DOCTYPE html><html><body style='margin:0'>"
                        "<div style='width:80px;height:40px;background:linear-gradient(90deg,#112233,#445566)'>C11</div>"
                        "</body></html>";
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 160;
    cfg.viewport_height = 100;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != NULL);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, (const uint8_t*)html, strlen(html),
                                              "https://c11.test/", 17) == GRAVITY_OK);
    const GravityNodeId hit = gravity_page_hit_test(page, 10.0F, 10.0F);
    GRAVITY_TEST_CHECK(hit != GRAVITY_NODE_INVALID);
    const GravityFramebuffer* fb = gravity_page_framebuffer(page);
    size_t len = 0;
    const uint8_t* px = gravity_framebuffer_pixels(fb, &len);
    GRAVITY_TEST_CHECK(px != NULL && len == 160u * 100u * 4u);
    GRAVITY_TEST_CHECK(px[(10u * 160u + 10u) * 4u + 0u] > 0x10u);

    /* Explicit Paint DisplayListEx + RasterizeEx C11 symbols */
    GravityDisplayList* dl = NULL;
    GRAVITY_TEST_CHECK(gravity_paint_build_display_list_ex(
        gravity_page_layout(page), NULL, 0u, NULL, &dl) == GRAVITY_OK);
    GravityFramebuffer* fb2 = NULL;
    GRAVITY_TEST_CHECK(gravity_framebuffer_create(160u, 100u, NULL, &fb2) == GRAVITY_OK && fb2 != NULL);
    GRAVITY_TEST_CHECK(gravity_paint_rasterize_ex(dl, NULL, NULL, fb2) == GRAVITY_OK);
    gravity_framebuffer_destroy(fb2);
    gravity_display_list_destroy(dl);

    /* Phase 19 C11 Event loop, interactive input, forms, ports, and accessibility ABI */
    GravityManualClockState mclk = {0};
    GRAVITY_TEST_CHECK(gravity_ref_manual_clock_init(&mclk, 500u, 1700000000ll) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(mclk.port.monotonic_ms(mclk.port.user_ctx) == 500u);
    GravityCanvas2DPort c2d = gravity_ref_canvas2d_port(NULL);
    GravityWasmPort wasm_p = gravity_ref_wasm_port(NULL);
    GRAVITY_TEST_CHECK(c2d.create_context != NULL && wasm_p.instantiate != NULL);

    GRAVITY_TEST_CHECK(gravity_page_tick(page, 16u) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_pending_task_count(page) == 0u);
    GravityPointerEvent pev = {GRAVITY_POINTER_MOVE, 10.0F, 10.0F, 0u, 0u};
    GRAVITY_TEST_CHECK(gravity_page_dispatch_pointer_event(page, &pev) == GRAVITY_OK);
    GravityKeyEvent kev = {GRAVITY_KEY_DOWN, "Tab", "Tab", 0u, 0u};
    GRAVITY_TEST_CHECK(gravity_page_dispatch_key_event(page, &kev) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_dispatch_scroll_event(page, 0.0F, 5.0F, 10.0F, 10.0F) == GRAVITY_OK);
    (void)gravity_page_focused_node(page);

    GravityAccessibilityTree* ax = NULL;
    GRAVITY_TEST_CHECK(gravity_page_build_accessibility_tree(page, NULL, &ax) == GRAVITY_OK && ax != NULL);
    GRAVITY_TEST_CHECK(gravity_accessibility_tree_count(ax) >= 1u);
    gravity_accessibility_tree_destroy(ax);

    /* Validate extended style/background/gradient C11 ABI fields, constants & pseudo getters */
    GravityComputedStyleExt ext_init = {0};
    ext_init.caption_side_bottom = true;
    ext_init.vertical_align = 1u;
    ext_init.justify_content_flags = GRAVITY_ALIGN_FLAG_PHYSICAL_LR;
    ext_init.bg_layers[0].pos_x_is_px = true;
    ext_init.bg_layers[0].pos_x_px = -4.0F;
    GravityCssGradientStop gstop = {0};
    GRAVITY_TEST_CHECK(gstop.offset_px == 0.0F);
    gstop.offset_px = -10.0F;
    GRAVITY_TEST_CHECK(ext_init.caption_side_bottom && ext_init.vertical_align == 1u &&
                       (ext_init.justify_content_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0u &&
                       ext_init.bg_layers[0].pos_x_is_px && gstop.offset_px == -10.0F);
    GRAVITY_TEST_CHECK(GRAVITY_UNICODE_NBSP == 0x00A0u);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_TIER_AUTHOR_IMPORTANT > GRAVITY_CSS_TIER_UA_NORMAL);
    GRAVITY_TEST_CHECK(GRAVITY_BIDI_LEVEL_EMBED_LTR == 2u);
    const GravityStyleTree* st = gravity_page_styles(page);
    GRAVITY_TEST_CHECK(st != NULL);
    GRAVITY_TEST_CHECK(gravity_css_first_line_style_for_node(st, hit) == NULL);
    GRAVITY_TEST_CHECK(gravity_css_first_letter_style_for_node(st, hit) == NULL);

    /* Phase 24 & 25 Pure C11 DIP Port & History/Subframe Checks */
    GRAVITY_TEST_CHECK(gravity_page_history_length(page) == 1u);
    GRAVITY_TEST_CHECK(gravity_page_history_push_state(page, "{\"k\":1}", 7u, "/c11", 4u) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_history_length(page) == 2u);
    GRAVITY_TEST_CHECK(gravity_page_history_go(page, -1) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_history_index(page) == 0u);
    GRAVITY_TEST_CHECK(gravity_page_subframe_count(page) == 0u);
    GravityGpuCompositorPort gpu_p = {0};
    GravityWebGlPort wgl_p = {0};
    GravityMediaDecoderPort mdec_p = {0};
    GravityClipboardPort clip_p = {0};
    GravityImePort ime_p = {0};
    GravityTlsPinningPort pin_p = {0};
    GravityWorkerPort wrk_p = {0};
    GRAVITY_TEST_CHECK(gpu_p.create_surface == NULL && wgl_p.draw_arrays == NULL &&
                       mdec_p.decode_packet == NULL && clip_p.read_text_utf8 == NULL &&
                       ime_p.set_cursor_rect == NULL && pin_p.verify_spki_sha256 == NULL &&
                       wrk_p.spawn == NULL);
    GRAVITY_TEST_CHECK(GRAVITY_BIDI_MAX_DEPTH == 125u && GRAVITY_HTTP2_FRAME_HEADER_LEN == 9u);

    gravity_page_destroy(page);
    return 0;
}

static int test_c11_wave0_abi_slots(void) {
    /* Verify strict-C11 compatibility and zero-initialized defaults of Wave 0 ABI extensions */
    GravityCssGradient grad = {0};
    GRAVITY_TEST_CHECK(grad.color_space == GRAVITY_COLOR_SPACE_SRGB);
    GRAVITY_TEST_CHECK(grad.hue_interpolation == GRAVITY_HUE_INTERP_SHORTER);

    GravityCssClipPath cp = {0};
    GRAVITY_TEST_CHECK(cp.kind == GRAVITY_CLIP_PATH_NONE);
    GRAVITY_TEST_CHECK(cp.reference_box == GRAVITY_BOX_AREA_BORDER_BOX);
    GRAVITY_TEST_CHECK(!cp.evenodd && cp.path_point_count == 0u && cp.path_subpath_count == 0u);

    GravityCssTransform3D xf3 = {0};
    GRAVITY_TEST_CHECK(!xf3.preserve_3d && !xf3.backface_hidden && !xf3.has_perspective_origin);
    GRAVITY_TEST_CHECK(xf3.transform_origin_z_px == 0.0F && xf3.child_perspective_px == 0.0F);

    GravityCssBackgroundLayer bg_layer = {0};
    GRAVITY_TEST_CHECK(!bg_layer.has_clip && !bg_layer.has_origin);
    GRAVITY_TEST_CHECK(bg_layer.repeat_x == GRAVITY_BG_REPEAT_AXIS_INHERIT);
    GRAVITY_TEST_CHECK(bg_layer.repeat_y == GRAVITY_BG_REPEAT_AXIS_INHERIT);

    GravityComputedStyleExt ext = {0};
    GRAVITY_TEST_CHECK(!ext.border_image.active && !ext.border_image.slice_fill);
    GRAVITY_TEST_CHECK(ext.border_image.repeat_x == GRAVITY_BORDER_IMAGE_REPEAT_STRETCH);
    GRAVITY_TEST_CHECK(ext.border_image_url[0] == '\0');
    GRAVITY_TEST_CHECK(!ext.has_background_origin && !ext.has_mask_clip && !ext.has_mask_origin);
    GRAVITY_TEST_CHECK(ext.mask_mode == GRAVITY_MASK_MODE_MATCH_SOURCE);
    GRAVITY_TEST_CHECK(ext.mask_composite == GRAVITY_MASK_COMPOSITE_ADD);
    GRAVITY_TEST_CHECK(ext.white_space_collapse == GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND);
    GRAVITY_TEST_CHECK(ext.word_break == GRAVITY_WORD_BREAK_NORMAL);
    GRAVITY_TEST_CHECK(ext.overflow_wrap == GRAVITY_OVERFLOW_WRAP_NORMAL);
    GRAVITY_TEST_CHECK(ext.hyphens == GRAVITY_HYPHENS_MANUAL);
    GRAVITY_TEST_CHECK(ext.text_align_last == GRAVITY_TEXT_ALIGN_LAST_AUTO);
    GRAVITY_TEST_CHECK(!ext.has_tab_size && !ext.text_indent_hanging && !ext.text_indent_each_line);
    GRAVITY_TEST_CHECK(ext.hanging_punctuation_flags == GRAVITY_HANGING_PUNCT_NONE);
    GRAVITY_TEST_CHECK(!ext.has_overflow_clip_margin);
    GRAVITY_TEST_CHECK(ext.content_visibility == GRAVITY_CONTENT_VISIBILITY_VISIBLE);
    GRAVITY_TEST_CHECK(!ext.aspect_ratio_auto && !ext.anchor_scope_all && ext.anchor_scope[0] == '\0');
    GRAVITY_TEST_CHECK(!ext.has_text_fill_color && !ext.has_text_stroke_color && ext.text_stroke_width_px == 0.0F);
    GRAVITY_TEST_CHECK(ext.appearance == GRAVITY_APPEARANCE_AUTO && !ext.display_run_in);

    GravityPaintCommand pcmd = {0};
    GRAVITY_TEST_CHECK(pcmd.bg_repeat_x == GRAVITY_BG_REPEAT_AXIS_INHERIT);
    GRAVITY_TEST_CHECK(pcmd.bg_clip == GRAVITY_BOX_AREA_BORDER_BOX);
    GRAVITY_TEST_CHECK(pcmd.mask_mode == GRAVITY_MASK_MODE_MATCH_SOURCE);
    GRAVITY_TEST_CHECK(pcmd.mask_composite == GRAVITY_MASK_COMPOSITE_ADD);
    GRAVITY_TEST_CHECK(!pcmd.border_image.active && !pcmd.backface_hidden && !pcmd.preserve_3d);

    GravityShapedGlyph sg = {0};
    GRAVITY_TEST_CHECK(sg.x_offset_px == 0.0F && sg.y_offset_px == 0.0F && sg.subpixel_phase == 0u);

    GravityGlyphPort gp = {0};
    GRAVITY_TEST_CHECK(gp.rasterize_shaped_run_subpixel == NULL);

    GravityRasterizeOptions ropts = {0};
    GRAVITY_TEST_CHECK(ropts.image_resample_filter == GRAVITY_IMAGE_RESAMPLE_AUTO);
    GRAVITY_TEST_CHECK(!ropts.enable_subpixel_glyphs);

    GravityNetCurlConfig ncfg = {0};
    GRAVITY_TEST_CHECK(ncfg.max_connections_per_host == 0u && ncfg.max_total_connections == 0u);
    GRAVITY_TEST_CHECK(ncfg.keepalive_idle_timeout_ms == 0u && !ncfg.disable_connection_pool);
    GRAVITY_TEST_CHECK(!ncfg.enable_http_cache && ncfg.max_http_cache_entries == 0u);

    GravityPageConfig pcfg = gravity_page_default_config();
    GRAVITY_TEST_CHECK(!pcfg.has_deterministic_random_seed && pcfg.deterministic_random_seed == 0ULL);
    GRAVITY_TEST_CHECK(pcfg.snapshot_dir_utf8 == NULL && pcfg.max_connections_per_host == 0u);
    GRAVITY_TEST_CHECK(!pcfg.disable_incremental_layout);
    GRAVITY_TEST_CHECK(pcfg.image_resample_filter == GRAVITY_IMAGE_RESAMPLE_AUTO);
    GRAVITY_TEST_CHECK(!pcfg.enable_subpixel_glyphs);

    /* Named Wave 1 spec constants sanity */
    GRAVITY_TEST_CHECK(GRAVITY_CSS_COLOR_GAMUT_MAX_ITER > 0);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_ANCHOR_MAX_FALLBACKS > 0);
    GRAVITY_TEST_CHECK((int)GRAVITY_CANVAS2D_DEFAULT_WIDTH == (int)GRAVITY_LAYOUT_CANVAS_DEFAULT_WIDTH);
    GRAVITY_TEST_CHECK((int)GRAVITY_CANVAS2D_DEFAULT_HEIGHT == (int)GRAVITY_LAYOUT_CANVAS_DEFAULT_HEIGHT);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_MAX_SAVE_DEPTH > 0);
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_MAX_CONNS_PER_HOST > 0);
    GRAVITY_TEST_CHECK(GRAVITY_FONT_SUBPIXEL_PHASE_COUNT == 4);
    GRAVITY_TEST_CHECK((GRAVITY_FONT_SUBPIXEL_PHASE_COUNT & GRAVITY_FONT_SUBPIXEL_PHASE_MASK) == 0);
    return 0;
}

int main(void) {
    GRAVITY_RUN_TEST(test_c11_version_and_status);
    GRAVITY_RUN_TEST(test_c11_arena_and_atom);
    GRAVITY_RUN_TEST(test_c11_url_encoding_dom_and_css);
    GRAVITY_RUN_TEST(test_c11_reference_adapters_and_codecs);
    GRAVITY_RUN_TEST(test_c11_full_page_pipeline);
    GRAVITY_RUN_TEST(test_c11_wave0_abi_slots);
    GRAVITY_TEST_SUMMARY();
}
