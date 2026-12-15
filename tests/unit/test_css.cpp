#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cmath>
#include <cstring>
#include <string>

namespace {

bool approx(float a, float b) {
    return std::fabs(a - b) < 0.05F;
}

int test_css_selectors_l4_and_specificity() {
    const std::string html =
        "<!DOCTYPE html><html><body>"
        "<main id='app'>"
        "  <ul class='nav primary'>"
        "    <li data-lang='en-US'>One</li>"
        "    <li class='skip'>Two</li>"
        "    <li class='target'><span class='badge'>3</span></li>"
        "  </ul>"
        "</main></body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);

    auto sel = gravity::CssSelector::parse("#app > ul.nav li:nth-child(3):not(.skip):has(> span.badge)");
    GRAVITY_TEST_CHECK(sel.valid());
    const GravityCssSpecificity sp = sel.specificity();
    GRAVITY_TEST_CHECK(sp.a == 1U); /* #app */
    GRAVITY_TEST_CHECK(sp.b == 4U); /* .nav + :nth-child + .skip + .badge */
    GRAVITY_TEST_CHECK(sp.c == 3U); /* ul + li + span */

    const GravityNodeId match = sel.query_first(doc);
    GRAVITY_TEST_CHECK(match != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_node_local_name(doc, match) == GRAVITY_ATOM_LI);

    auto where_sel = gravity::CssSelector::parse(":where(#app .nav li)");
    GRAVITY_TEST_CHECK(where_sel.valid());
    GRAVITY_TEST_CHECK(where_sel.specificity().a == 0U);
    GRAVITY_TEST_CHECK(where_sel.specificity().b == 0U);
    GRAVITY_TEST_CHECK(where_sel.specificity().c == 0U);
    GRAVITY_TEST_CHECK(where_sel.query_first(doc) != GRAVITY_NODE_INVALID);

    auto attr_sel = gravity::CssSelector::parse("[data-lang|='EN' i]");
    GRAVITY_TEST_CHECK(attr_sel.valid());
    GRAVITY_TEST_CHECK(attr_sel.query_first(doc) != GRAVITY_NODE_INVALID);

    gravity_document_destroy(doc);
    return 0;
}

int test_css_colors_and_calc() {
    auto parse_color_sv = [](std::string_view s, GravityCssColor& out) -> bool {
        return gravity_css_parse_color(s.data(), s.size(), &out);
    };
    GravityCssColor c{};
    GRAVITY_TEST_CHECK(parse_color_sv("#369", c));
    GRAVITY_TEST_CHECK(c.r == 0x33U && c.g == 0x66U && c.b == 0x99U && c.a == 0xFFU);

    GRAVITY_TEST_CHECK(parse_color_sv("rgba(100%, 0%, 50%, 0.5)", c));
    GRAVITY_TEST_CHECK(c.r == 255U && c.g == 0U && c.b == 128U && c.a == 128U);

    GRAVITY_TEST_CHECK(parse_color_sv("hsl(120, 100%, 50%)", c));
    GRAVITY_TEST_CHECK(c.r == 0U && c.g == 255U && c.b == 0U && c.a == 255U);

    GRAVITY_TEST_CHECK(parse_color_sv("rebeccapurple", c));
    GRAVITY_TEST_CHECK(c.r == 102U && c.g == 51U && c.b == 153U);

    GravityCssCalcContext ctx{};
    ctx.viewport_width_px = 1000.0F;
    ctx.viewport_height_px = 500.0F;
    ctx.root_font_px = 16.0F;
    ctx.font_px = 20.0F;
    ctx.percentage_basis_px = 400.0F;

    GravityCssLength out{};
    const std::string expr1 = "calc((50% - 20px) * 2 + 1rem)"; /* (200 - 20)*2 + 16 = 376 */
    GRAVITY_TEST_CHECK(gravity_css_calc_eval(expr1.data(), expr1.size(), &ctx, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(out.unit == GRAVITY_LEN_PX);
    GRAVITY_TEST_CHECK(approx(out.value, 376.0F));

    const std::string expr2 = "clamp(50px, 10vw, 120px)"; /* 10vw = 100px */
    GRAVITY_TEST_CHECK(gravity_css_calc_eval(expr2.data(), expr2.size(), &ctx, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(approx(out.value, 100.0F));

    /* CSS Values 4 §10.4: 10px / 0 yields +infinity, while mismatched dimension + number fails. */
    const std::string inf_div = "calc(10px / 0)";
    GRAVITY_TEST_CHECK(gravity_css_calc_eval(inf_div.data(), inf_div.size(), &ctx, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::isinf(out.value) && out.value > 0.0F);
    const std::string bad_mix = "calc(10px + 5)";
    GRAVITY_TEST_CHECK(gravity_css_calc_eval(bad_mix.data(), bad_mix.size(), &ctx, &out) != GRAVITY_OK);
    return 0;
}

int test_css_cascade_layers_vars_and_media() {
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "@layer base, theme;"
        ":root { --card-pad: 12px; --accent: #ff0000; }"
        "@layer theme { .card { color: #0000ff; padding: 2px; } }"
        "@layer base { .card { padding: 40px !important; } }"
        "@layer theme { .card { padding: 80px !important; } }" /* earlier layer wins !important -> 40px */
        ".card { color: var(--accent); margin: 10px 20px; width: calc(50% - 10px); }"
        ".parent { font-size: 20px; --cycle: var(--cycle); color: var(--cycle, green); }"
        ".child { font-size: 1.5em; padding-left: 2em; display: grid; grid-template-columns: repeat(3, 1fr); }"
        "@media (min-width: 900px) { .card { opacity: 0.75; } }"
        "@media (min-width: 1400px) { .card { opacity: 0.25; } }"
        "</style></head><body>"
        "<div class='card' style='margin-left: 5px'>Hi</div>"
        "<div class='parent'><div class='child'>A</div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);

    GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    opts.viewport_width_px = 1200.0F;
    auto styles = gravity::StyleTree::resolve_document(doc, &opts);
    GRAVITY_TEST_CHECK(styles.valid());

    const GravityNodeId card = gravity::CssSelector::parse(".card").query_first(doc);
    const GravityNodeId parent = gravity::CssSelector::parse(".parent").query_first(doc);
    const GravityNodeId child = gravity::CssSelector::parse(".child").query_first(doc);
    GRAVITY_TEST_CHECK(card != GRAVITY_NODE_INVALID && parent != GRAVITY_NODE_INVALID &&
                       child != GRAVITY_NODE_INVALID);

    const GravityComputedStyle* cs_card = styles.style_for(card);
    GRAVITY_TEST_CHECK(cs_card != nullptr);
    /* Unlayered normal rule overrides @layer normal rule: --accent (#ff0000) beats #0000ff */
    GRAVITY_TEST_CHECK(cs_card->color.r == 255U && cs_card->color.b == 0U);
    /* Inverted !important layers: base (!important) beats theme (!important) -> 40px */
    GRAVITY_TEST_CHECK(approx(cs_card->padding.top.value, 40.0F));
    /* Inline style='margin-left: 5px' beats .card margin: 10px 20px */
    GRAVITY_TEST_CHECK(approx(cs_card->margin.top.value, 10.0F));
    GRAVITY_TEST_CHECK(approx(cs_card->margin.right.value, 20.0F));
    GRAVITY_TEST_CHECK(approx(cs_card->margin.left.value, 5.0F));
    /* Media min-width: 900px matches 1200px viewport -> opacity 0.75; 1400px does not */
    GRAVITY_TEST_CHECK(approx(cs_card->opacity, 0.75F));
    /* Deferred calc(50% - 10px) preserves affine components for Layout containing block */
    GRAVITY_TEST_CHECK(cs_card->width.unit == GRAVITY_LEN_CALC);
    GRAVITY_TEST_CHECK(approx(cs_card->width.percent, 50.0F));
    GRAVITY_TEST_CHECK(approx(cs_card->width.value, -10.0F));

    const GravityComputedStyle* cs_parent = styles.style_for(parent);
    const GravityComputedStyle* cs_child = styles.style_for(child);
    GRAVITY_TEST_CHECK(cs_parent->color.g == 128U && cs_parent->color.r == 0U); /* green fallback on cycle */
    GRAVITY_TEST_CHECK(approx(cs_child->font_size_px, 30.0F)); /* 1.5 * 20px */
    GRAVITY_TEST_CHECK(approx(cs_child->padding.left.value, 60.0F)); /* 2em uses child's own 30px font-size */

    size_t track_count = 0U;
    const GravityCssGridTrack* cols = gravity_css_grid_cols_for_node(styles.handle(), child, &track_count);
    GRAVITY_TEST_CHECK(cols != nullptr && track_count == 3U);
    GRAVITY_TEST_CHECK(cols[0].min_size.unit == GRAVITY_LEN_FR && approx(cols[0].min_size.value, 1.0F));

    gravity_document_destroy(doc);
    return 0;
}

int test_l4_selectors_has_rel_is_where_nth_of_and_attr_flags() {
    const char* html =
        "<!doctype html><html><body dir='rtl' lang='en-US'>"
        "<div id='host'><section id='sec'><span class='deep'></span></section></div>"
        "<div id='direct'><span class='ch'></span></div>"
        "<h2 id='sib-a'></h2><p class='sib-b'></p><em class='sib-c'></em>"
        "<ul id='list'>"
        "  <li class='off'>0</li>"
        "  <li class='on' id='li1'>1</li>"
        "  <li class='off'>2</li>"
        "  <li class='on' id='li2'>3</li>"
        "</ul>"
        "<div data-k='FooBar' id='ci'></div>"
        "<a href='#sec' id='lnk'>go</a>"
        "<form><input id='req' required value='' /><input id='ok' value='x' /></form>"
        "<button id='btn' disabled>d</button>"
        "</body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html, std::strlen(html), nullptr, &doc) == GRAVITY_OK);
    const GravityNodeId root = gravity_document_root(doc);

    auto match_count = [&](const char* sel_text) -> size_t {
        GravityCssSelectorList* sel = nullptr;
        if (gravity_css_parse_selector(sel_text, std::strlen(sel_text), nullptr, &sel) != GRAVITY_OK) {
            return SIZE_MAX;
        }
        GravityNodeId* nodes = nullptr;
        size_t count = 0U;
        GRAVITY_TEST_CHECK(gravity_css_query_selector_all(sel, doc, root, nullptr, &nodes, &count) == GRAVITY_OK);
        gravity_css_node_list_free(nullptr, nodes);
        gravity_css_selector_destroy(sel);
        return count;
    };

    /* :has(> ...) vs :has(...) vs :has(+ ...) vs :has(~ ...) */
    GRAVITY_TEST_CHECK(match_count("#host:has(> .deep)") == 0U);
    GRAVITY_TEST_CHECK(match_count("#host:has(.deep)") == 1U);
    GRAVITY_TEST_CHECK(match_count("#direct:has(> .ch)") == 1U);
    GRAVITY_TEST_CHECK(match_count("#sib-a:has(+ .sib-b)") == 1U);
    GRAVITY_TEST_CHECK(match_count("#sib-a:has(+ .sib-c)") == 0U);
    GRAVITY_TEST_CHECK(match_count("#sib-a:has(~ .sib-c)") == 1U);

    /* Nested :has(:has(...)) disallowed per Selectors L4 §4.4 */
    auto parse_sv = [](std::string_view s, GravityCssSelectorList** out) {
        return gravity_css_parse_selector(s.data(), s.size(), nullptr, out);
    };
    GravityCssSelectorList* nested_has = nullptr;
    GRAVITY_TEST_CHECK(parse_sv("div:has(section:has(span))", &nested_has) != GRAVITY_OK);

    /* :is() forgiving & max specificity vs :where() forgiving & 0 specificity */
    GravityCssSelectorList* is_sel = nullptr;
    GRAVITY_TEST_CHECK(parse_sv("div:is(#ci, :unknown-pseudo-xyz, .foo)", &is_sel) == GRAVITY_OK);
    const GravityCssSpecificity is_sp = gravity_css_selector_specificity(is_sel);
    GRAVITY_TEST_CHECK(is_sp.a == 1U && is_sp.c == 1U);
    GRAVITY_TEST_CHECK(gravity_css_query_selector(is_sel, doc, root) != GRAVITY_NODE_INVALID);
    gravity_css_selector_destroy(is_sel);

    GravityCssSelectorList* wh_sel = nullptr;
    GRAVITY_TEST_CHECK(parse_sv(":where(#ci, :unknown-pseudo)", &wh_sel) == GRAVITY_OK);
    const GravityCssSpecificity wh_sp = gravity_css_selector_specificity(wh_sel);
    GRAVITY_TEST_CHECK(wh_sp.a == 0U && wh_sp.b == 0U && wh_sp.c == 0U);
    GRAVITY_TEST_CHECK(gravity_css_query_selector(wh_sel, doc, root) != GRAVITY_NODE_INVALID);
    gravity_css_selector_destroy(wh_sel);

    /* :nth-child(2n of .on), :nth-last-child(1 of .on), :nth-of-type(4) */
    GRAVITY_TEST_CHECK(match_count("#list > :nth-child(2n of .on)") == 1U);
    GRAVITY_TEST_CHECK(match_count("#list > :nth-last-child(1 of .on)#li2") == 1U);
    GRAVITY_TEST_CHECK(match_count("#list > li:nth-of-type(4)#li2") == 1U);

    /* Attribute s / i flags */
    GRAVITY_TEST_CHECK(match_count("[data-k='foobar' s]") == 0U);
    GRAVITY_TEST_CHECK(match_count("[data-k='FooBar' s]") == 1U);
    GRAVITY_TEST_CHECK(match_count("[data-k='foobar' i]") == 1U);

    /* Semantic & linguistic pseudo-classes + :target / :focus-within */
    GRAVITY_TEST_CHECK(match_count("a:link") == 1U);
    GRAVITY_TEST_CHECK(match_count("a:any-link") == 1U);
    GRAVITY_TEST_CHECK(match_count("#btn:disabled") == 1U);
    GRAVITY_TEST_CHECK(match_count("#btn:enabled") == 0U);
    GRAVITY_TEST_CHECK(match_count("#ok:enabled:read-write:optional:valid") == 1U);
    GRAVITY_TEST_CHECK(match_count("#req:required:invalid") == 1U);
    GRAVITY_TEST_CHECK(match_count("#direct:dir(rtl):lang(en)") == 1U);

    const char* css_state =
        "section:target { z-index: 42; }"
        "form:focus-within { opacity: 0.5; }"
        "a:visited { color: #0c2238; opacity: 0.25; }";
    GravityCssStylesheet* st = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_stylesheet(css_state, std::strlen(css_state),
                                                    GRAVITY_CSS_ORIGIN_AUTHOR, nullptr, &st) == GRAVITY_OK);
    auto find_one = [&](const char* q) -> GravityNodeId {
        GravityCssSelectorList* sl = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_parse_selector(q, std::strlen(q), nullptr, &sl) == GRAVITY_OK);
        GravityNodeId id = gravity_css_query_selector(sl, doc, root);
        gravity_css_selector_destroy(sl);
        return id;
    };
    const GravityNodeId sec_node = find_one("#sec");
    const GravityNodeId form_node = find_one("form");
    const GravityNodeId ok_node = find_one("#ok");
    const GravityNodeId a_node = find_one("a");

    GravityNodeInteractionState states[2] = {
        {ok_node, GRAVITY_STATE_FOCUS},
        {a_node, GRAVITY_STATE_VISITED}
    };
    GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    opts.target_fragment = GravityStrSpan{"sec", 3U};
    opts.interaction_states = states;
    opts.interaction_state_count = 2U;

    GravityStyleTree* tree = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles(doc, &st, 1U, &opts, nullptr, &tree) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(tree, sec_node)->has_z_index);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(tree, sec_node)->z_index == 42);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(tree, form_node)->opacity < 0.6F);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(tree, a_node)->color.r == 12U);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(tree, a_node)->color.g == 34U);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(tree, a_node)->color.b == 56U);
    /* Privacy: non-color declarations under :visited must be ignored */
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(tree, a_node)->opacity > 0.99F);

    gravity_css_style_tree_destroy(tree);
    gravity_css_stylesheet_destroy(st);
    gravity_document_destroy(doc);
    return 0;
}

int test_cascade_supports_layers_property_iacvt_and_counters() {
    const char* html =
        "<!doctype html><html><body>"
        "<div id='outer' data-tag='OK'>"
        "  <div id='inner'>txt</div>"
        "</div>"
        "<div id='iacvt'></div>"
        "<ol id='cnt'><li>a</li><li>b</li></ol>"
        "<input id='inp' placeholder='hi' />"
        "</body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html, std::strlen(html), nullptr, &doc) == GRAVITY_OK);
    const GravityNodeId root = gravity_document_root(doc);

    const char* css1 =
        "@font-face { font-family: 'GravSans'; src: url('/fonts/g.woff2'); font-weight: 700; font-style: italic; }"
        "@property --accent { syntax: \"<color>\"; inherits: false; initial-value: rgb(0, 128, 0); }"
        "@layer base, comp;"
        "@layer comp { #outer { z-index: 20; } }"
        "@media (400px <= width <= 2000px) and (prefers-reduced-motion: reduce) { #outer { opacity: 0.75; } }"
        "@media not (made-up-feature) { #outer { opacity: 0.1; } }";
    const char* css2 =
        "@supports (display: grid) and selector(:has(> div)) { #outer { display: grid; } }"
        "@supports (display: imaginary-mode) { #outer { display: none; } }"
        "@layer base { #outer { z-index: 10; } }"
        "@layer { #outer { background-color: rgb(0, 255, 0); } }"
        "@layer { #outer { background-color: rgb(255, 0, 0); background-color: revert-layer; } }"
        "#outer { --accent: rgb(10, 20, 30); --badempty: ; }"
        "#inner { color: var(--accent); background-color: light-dark(rgb(250, 250, 250), rgb(10, 10, 10)); }"
        "#iacvt { background-color: rgb(255, 0, 0); background-color: var(--missing); }"
        "#cnt { counter-reset: sec; }"
        "#cnt li { counter-increment: sec; }"
        "#cnt li::marker { color: rgb(0, 0, 255); content: counter(sec, upper-roman) \". \"; }"
        "#outer::before { content: attr(data-tag) \"-\" var(--badempty); }"
        "#inp::placeholder { color: rgb(120, 120, 120); }";

    auto s1 = gravity::CssStylesheet::parse(css1, GRAVITY_CSS_ORIGIN_AUTHOR);
    auto s2 = gravity::CssStylesheet::parse(css2, GRAVITY_CSS_ORIGIN_AUTHOR);
    GRAVITY_TEST_CHECK(s1.valid() && s2.valid());
    GRAVITY_TEST_CHECK(s1.font_face_count() == 1U);

    const GravityCssStylesheet* sheets[2] = {s1.handle(), s2.handle()};
    GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    opts.prefers_reduced_motion = true;
    opts.prefers_dark_color_scheme = true;

    GravityStyleTree* tree = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles(doc, sheets, 2U, &opts, nullptr, &tree) == GRAVITY_OK);

    auto find_node = [&](const char* q) -> GravityNodeId {
        GravityCssSelectorList* sl = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_parse_selector(q, std::strlen(q), nullptr, &sl) == GRAVITY_OK);
        GravityNodeId id = gravity_css_query_selector(sl, doc, root);
        gravity_css_selector_destroy(sl);
        return id;
    };
    const GravityNodeId outer_n = find_node("#outer");
    const GravityNodeId inner_n = find_node("#inner");
    const GravityNodeId iacvt_n = find_node("#iacvt");
    const GravityNodeId li2_n = find_node("#cnt li:nth-child(2)");
    const GravityNodeId inp_n = find_node("#inp");

    const GravityComputedStyle* ost = gravity_css_style_for_node(tree, outer_n);
    GRAVITY_TEST_CHECK(ost->display == GRAVITY_DISPLAY_GRID);
    GRAVITY_TEST_CHECK(ost->z_index == 20);
    GRAVITY_TEST_CHECK(ost->background_color.g == 255U && ost->background_color.r == 0U);
    GRAVITY_TEST_CHECK(approx(ost->opacity, 0.75F));

    const GravityComputedStyle* ist = gravity_css_style_for_node(tree, inner_n);
    GRAVITY_TEST_CHECK(ist->color.r == 0U && ist->color.g == 128U && ist->color.b == 0U);
    GRAVITY_TEST_CHECK(ist->background_color.r == 10U && ist->background_color.g == 10U);

    const GravityComputedStyle* iac_st = gravity_css_style_for_node(tree, iacvt_n);
    GRAVITY_TEST_CHECK(iac_st->background_color.a == 0U);

    GravityStrSpan before_txt{};
    GRAVITY_TEST_CHECK(gravity_css_before_style_for_node(tree, outer_n, &before_txt) != nullptr);
    GRAVITY_TEST_CHECK(before_txt.length == 3U && std::strncmp(before_txt.data, "OK-", 3U) == 0);

    GravityStrSpan mark_txt{};
    const GravityComputedStyle* mst = gravity_css_marker_style_for_node(tree, li2_n, &mark_txt);
    GRAVITY_TEST_CHECK(mst != nullptr && mst->color.b == 255U);
    GRAVITY_TEST_CHECK(mark_txt.length == 4U && std::strncmp(mark_txt.data, "II. ", 4U) == 0);

    const GravityComputedStyle* pst = gravity_css_placeholder_style_for_node(tree, inp_n);
    GRAVITY_TEST_CHECK(pst != nullptr && pst->color.r == 120U);
    GRAVITY_TEST_CHECK(gravity_css_style_tree_font_face_count(tree) == 1U);
    GravityCssFontFaceRule ff{};
    GRAVITY_TEST_CHECK(gravity_css_style_tree_font_face_at(tree, 0U, &ff));
    GRAVITY_TEST_CHECK(std::strcmp(ff.font_family, "GravSans") == 0 && ff.font_weight == 700U &&
                       ff.italic && ff.has_src);

    gravity_css_style_tree_destroy(tree);
    gravity_document_destroy(doc);
    return 0;
}

int test_css_values4_colors_units_math_and_deferred_calc() {
    auto parse_col = [](std::string_view s, GravityCssColor& out_c) {
        return gravity_css_parse_color(s.data(), s.size(), &out_c);
    };
    GravityCssColor c{};
    GRAVITY_TEST_CHECK(parse_col("chartreuse", c) && c.r == 127U && c.g == 255U && c.b == 0U);
    GRAVITY_TEST_CHECK(parse_col("papayawhip", c) && c.r == 255U && c.g == 239U && c.b == 213U);
    GRAVITY_TEST_CHECK(parse_col("hwb(120deg 0% 0%)", c) && c.r == 0U && c.g == 255U && c.b == 0U);
    GRAVITY_TEST_CHECK(parse_col("color(srgb 0 1 0 / 0.5)", c) && c.g == 255U && c.a >= 127U && c.a <= 128U);
    GRAVITY_TEST_CHECK(parse_col("lab(100 0 0)", c) && c.r == 255U && c.g == 255U && c.b == 255U);

    GravityCssCalcContext ctx{};
    ctx.viewport_width_px = 1000.0F;
    ctx.viewport_height_px = 500.0F;
    ctx.root_font_px = 16.0F;
    ctx.font_px = 20.0F;
    auto eval_sv = [&](std::string_view s, GravityCssLength& res) {
        return gravity_css_calc_eval(s.data(), s.size(), &ctx, &res);
    };
    GravityCssLength out{};
    GRAVITY_TEST_CHECK(eval_sv("calc(1in)", out) == GRAVITY_OK && approx(out.value, 96.0F));
    GRAVITY_TEST_CHECK(eval_sv("calc(72pt)", out) == GRAVITY_OK && approx(out.value, 96.0F));
    GRAVITY_TEST_CHECK(eval_sv("round(up, 21px, 10px)", out) == GRAVITY_OK && approx(out.value, 30.0F));
    GRAVITY_TEST_CHECK(eval_sv("mod(-18px, 5px)", out) == GRAVITY_OK && approx(out.value, 2.0F));
    GRAVITY_TEST_CHECK(eval_sv("rem(-18px, 5px)", out) == GRAVITY_OK && approx(out.value, -3.0F));
    GRAVITY_TEST_CHECK(eval_sv("calc(100px * sin(30deg))", out) == GRAVITY_OK && approx(out.value, 50.0F));
    GRAVITY_TEST_CHECK(eval_sv("calc(hypot(3px, 4px))", out) == GRAVITY_OK && approx(out.value, 5.0F));
    GRAVITY_TEST_CHECK(eval_sv("calc(log(100, 10) * pow(2px / 1px, 3) * 1px)", out) == GRAVITY_OK &&
                       approx(out.value, 16.0F));

    const char* html =
        "<!doctype html><html><body><div id='box' style='width: min(50%, 150px); font-family: \"Inter\", sans-serif;'></div></body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html, std::strlen(html), nullptr, &doc) == GRAVITY_OK);
    auto tree = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(tree.valid());
    auto sel = gravity::CssSelector::parse("#box");
    const GravityNodeId box_id = sel.query_first(doc);
    const GravityComputedStyleExt* ext = tree.style_ext_for(box_id);
    GRAVITY_TEST_CHECK(ext != nullptr && ext->has_calc_width);
    GRAVITY_TEST_CHECK(std::strcmp(ext->font_family, "Inter, sans-serif") == 0);

    ctx.percentage_basis_px = 200.0F;
    GRAVITY_TEST_CHECK(tree.eval_calc_for_property(box_id, "width", &ctx, &out) && approx(out.value, 100.0F));
    ctx.percentage_basis_px = 400.0F;
    GRAVITY_TEST_CHECK(tree.eval_calc_for_property(box_id, "width", &ctx, &out) && approx(out.value, 150.0F));

    const std::string ser = tree.serialize_style(box_id);
    GRAVITY_TEST_CHECK(ser.find("display: block;") != std::string::npos);
    GRAVITY_TEST_CHECK(ser.find("font-family: Inter, sans-serif;") != std::string::npos);

    gravity_document_destroy(doc);
    return 0;
}

int test_css_layout_reftest_hardening_cascade_and_values() {
    constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        ".grad { width: 100px; height: 60px; "
        "        background-image: linear-gradient(45deg, #ffa500 0, #ffa500 10px, #dcdcdc 3px, #0000ff 20px); "
        "        background-position: 12px 24px; "
        "        background-position-x: -4px; background-position-y: -64px; }"
        ".tbl_rtl { text-align: right; }"
        ".tbl_bot { caption-side: bottom; }"
        ".th_inh { text-align: inherit; }"
        ".th_left { text-align: left; }"
        ".fz0 { font-size: 0px; }"
        ".va_top { vertical-align: top; }"
        ".va_mid { vertical-align: middle; }"
        "</style></head><body>"
        "<div id='g' class='grad'></div>"
        "<table><tr><th id='th_def'>H</th></tr></table>"
        "<table class='tbl_rtl'><tr><th id='th_rtl'>R</th><th id='th_inh' class='th_inh'>I</th><th id='th_left' class='th_left'>L</th></tr></table>"
        "<table class='tbl_bot'><caption id='cap_bot'>C</caption><tr><td>X</td></tr></table>"
        "<div id='fz0' class='fz0'></div>"
        "<div id='vt' class='va_top'></div><div id='vm' class='va_mid'></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto tree = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(tree.valid());

    auto get_ext = [&](const char* sel) -> const GravityComputedStyleExt* {
        return tree.style_ext_for(gravity::CssSelector::parse(sel).query_first(doc));
    };
    auto get_st = [&](const char* sel) -> const GravityComputedStyle* {
        return gravity_css_style_for_node(tree.handle(), gravity::CssSelector::parse(sel).query_first(doc));
    };

    const GravityComputedStyleExt* g_ext = get_ext("#g");
    GRAVITY_TEST_CHECK(g_ext != nullptr && g_ext->extra_bg_layer_count == 1U);
    const GravityCssBackgroundLayer& l0 = g_ext->bg_layers[0];
    GRAVITY_TEST_CHECK(l0.active && l0.gradient.has_gradient && l0.gradient.stop_count == 4U);
    GRAVITY_TEST_CHECK(l0.gradient.stops[0].has_position && approx(l0.gradient.stops[0].position, 0.0F));
    GRAVITY_TEST_CHECK(l0.gradient.stops[1].is_length_px && approx(l0.gradient.stops[1].position, 10.0F));
    GRAVITY_TEST_CHECK(l0.gradient.stops[2].is_length_px && approx(l0.gradient.stops[2].position, 3.0F));
    GRAVITY_TEST_CHECK(l0.pos_x_is_px && approx(l0.pos_x_px, -4.0F));
    GRAVITY_TEST_CHECK(l0.pos_y_is_px && approx(l0.pos_y_px, -64.0F));

    GRAVITY_TEST_CHECK(get_st("#th_def")->text_align == GRAVITY_TEXT_ALIGN_CENTER);
    GRAVITY_TEST_CHECK(get_st("#th_rtl")->text_align == GRAVITY_TEXT_ALIGN_RIGHT);
    GRAVITY_TEST_CHECK(get_st("#th_inh")->text_align == GRAVITY_TEXT_ALIGN_RIGHT);

    GRAVITY_TEST_CHECK(get_ext("#cap_bot")->caption_side_bottom);
    GRAVITY_TEST_CHECK(approx(get_st("#fz0")->font_size_px, 0.0F));
    GRAVITY_TEST_CHECK(get_ext("#vt")->vertical_align == 1U);
    GRAVITY_TEST_CHECK(get_ext("#vm")->vertical_align == 2U);

    gravity_document_destroy(doc);
    return 0;
}

int test_wpt_100_cascade_and_values_fixes() {
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "@layer base, mod, top;"
        "@layer base {"
        "  #rl_all { color: rgb(0, 128, 0); width: 88px; }"
        "  #rl_imp { color: rgb(0, 128, 0); }"
        "}"
        "@layer mod {"
        "  #rl_all { color: rgb(255, 0, 0); width: 22px; all: revert-layer; }"
        "  #rl_imp { color: rgb(255, 0, 0); color: rgb(180, 0, 0) !important; }"
        "  #rl_imp.rev { color: revert-layer !important; }"
        "}"
        "#rl_unmatched { color: rgb(10, 20, 30); color: revert-layer; justify-content: revert-layer; }"
        "#jc_left { display: flex; justify-content: left; }"
        "#jc_right { display: flex; justify-content: right; }"
        "#jc_fend { display: flex; justify-content: flex-end; }"
        "#grad_calc { font-size: 10px; background: linear-gradient(calc(90deg + 45deg), #ff0000 calc(100% - 10px), #0000ff calc(2em + 25%) 80%); }"
        "</style></head><body>"
        "<div id='rl_all'></div>"
        "<div id='rl_imp' class='rev'></div>"
        "<div id='rl_unmatched'></div>"
        "<div id='jc_left'></div>"
        "<div id='jc_right'></div>"
        "<div id='jc_fend'></div>"
        "<div id='grad_calc'></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());

    auto find_el = [&](const char* sel) -> GravityNodeId {
        return gravity::CssSelector::parse(sel).query_first(doc);
    };
    auto get_st = [&](const char* sel) -> const GravityComputedStyle* {
        return styles.style_for(find_el(sel));
    };
    auto get_ext = [&](const char* sel) -> const GravityComputedStyleExt* {
        return styles.style_ext_for(find_el(sel));
    };

    /* all: revert-layer & !important revert-layer closed-interval cascade rollback */
    const auto* rl_all = get_st("#rl_all");
    GRAVITY_TEST_CHECK(rl_all != nullptr);
    GRAVITY_TEST_CHECK(rl_all->color.r == 0U && rl_all->color.g == 128U && rl_all->color.b == 0U);
    GRAVITY_TEST_CHECK(approx(rl_all->width.value, 88.0F));

    const auto* rl_imp = get_st("#rl_imp");
    GRAVITY_TEST_CHECK(rl_imp != nullptr);
    GRAVITY_TEST_CHECK(rl_imp->color.r == 0U && rl_imp->color.g == 128U && rl_imp->color.b == 0U);

    /* Unmatched revert-layer safely falls back with initial justify_content flags */
    const auto* rl_unm_st = get_st("#rl_unmatched");
    const auto* rl_unm_ext = get_ext("#rl_unmatched");
    GRAVITY_TEST_CHECK(rl_unm_st != nullptr && rl_unm_ext != nullptr);
    GRAVITY_TEST_CHECK(rl_unm_st->justify_content == GRAVITY_ALIGN_FLEX_START);
    GRAVITY_TEST_CHECK((rl_unm_ext->justify_content_flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U);

    /* justify-content: left/right preserve GRAVITY_ALIGN_FLAG_PHYSICAL_LR while flex-end does not */
    const auto* jc_left_st = get_st("#jc_left");
    const auto* jc_right_st = get_st("#jc_right");
    const auto* jc_fend_st = get_st("#jc_fend");
    const auto* jc_left_ext = get_ext("#jc_left");
    const auto* jc_right_ext = get_ext("#jc_right");
    const auto* jc_fend_ext = get_ext("#jc_fend");
    GRAVITY_TEST_CHECK(jc_left_st != nullptr && jc_right_st != nullptr && jc_fend_st != nullptr);
    GRAVITY_TEST_CHECK(jc_left_ext != nullptr && jc_right_ext != nullptr && jc_fend_ext != nullptr);
    GRAVITY_TEST_CHECK(jc_left_st->justify_content == GRAVITY_ALIGN_FLEX_START);
    GRAVITY_TEST_CHECK((jc_left_ext->justify_content_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U);
    GRAVITY_TEST_CHECK(jc_right_st->justify_content == GRAVITY_ALIGN_FLEX_END);
    GRAVITY_TEST_CHECK((jc_right_ext->justify_content_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U);
    GRAVITY_TEST_CHECK(jc_fend_st->justify_content == GRAVITY_ALIGN_FLEX_END);
    GRAVITY_TEST_CHECK((jc_fend_ext->justify_content_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) == 0U);

    /* linear-gradient top-level calc() angle and affine (position, offset_px) stops */
    const auto* g_st = get_st("#grad_calc");
    GRAVITY_TEST_CHECK(g_st != nullptr);
    const auto& grad = g_st->background_gradient;
    GRAVITY_TEST_CHECK(grad.has_gradient && approx(grad.angle_deg, 135.0F));
    GRAVITY_TEST_CHECK(grad.stop_count == 3U);
    GRAVITY_TEST_CHECK(grad.stops[0].color.r == 255U && grad.stops[0].color.b == 0U);
    GRAVITY_TEST_CHECK(approx(grad.stops[0].position, 1.0F));
    GRAVITY_TEST_CHECK(approx(grad.stops[0].offset_px, -10.0F));
    GRAVITY_TEST_CHECK(grad.stops[1].color.r == 0U && grad.stops[1].color.b == 255U);
    GRAVITY_TEST_CHECK(approx(grad.stops[1].position, 0.25F));
    GRAVITY_TEST_CHECK(approx(grad.stops[1].offset_px, 20.0F));
    GRAVITY_TEST_CHECK(grad.stops[2].color.r == 0U && grad.stops[2].color.b == 255U);
    GRAVITY_TEST_CHECK(approx(grad.stops[2].position, 0.80F));
    GRAVITY_TEST_CHECK(approx(grad.stops[2].offset_px, 0.0F));

    gravity_document_destroy(doc);
    return 0;
}

int test_phase21a_selectors_and_nesting() {
    const std::string html =
        "<!doctype html><html><head><style>"
        "body { color: red; }"
        "[ |data-ns] { color: green; }"
        "[ | data-ns] { color: blue; }"
        "details { color: red; }"
        ":open { color: green; margin-left: 5em; }"
        ":visited { & { color: green; } & span { background-color: lime; } }"
        "</style></head><body>"
        "<p id='ns_ok' data-ns='1'>ok</p>"
        "<details id='det' open='true'><summary>S</summary></details>"
        "<details id='det_closed'><summary>S</summary></details>"
        "<a id='vis' href=''><span id='vis_ch'>v</span></a>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    const GravityNodeId vis = gravity::CssSelector::parse("#vis").query_first(doc);
    GRAVITY_TEST_CHECK(vis != GRAVITY_NODE_INVALID);
    GravityNodeInteractionState states[1]{};
    states[0].node = vis;
    states[0].state_bits = GRAVITY_STATE_VISITED;
    GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    opts.interaction_states = states;
    opts.interaction_state_count = 1U;
    auto styles = gravity::StyleTree::resolve_document(doc, &opts);
    GRAVITY_TEST_CHECK(styles.valid());

    const auto* ns_st = styles.style_for(gravity::CssSelector::parse("#ns_ok").query_first(doc));
    GRAVITY_TEST_CHECK(ns_st != nullptr && ns_st->color.r == 0U && ns_st->color.g == 128U);
    const auto* det_st = styles.style_for(gravity::CssSelector::parse("#det").query_first(doc));
    GRAVITY_TEST_CHECK(det_st != nullptr && det_st->color.r == 0U && det_st->color.g == 128U);
    const auto* det_cl_st = styles.style_for(gravity::CssSelector::parse("#det_closed").query_first(doc));
    GRAVITY_TEST_CHECK(det_cl_st != nullptr && det_cl_st->color.r == 255U && det_cl_st->color.g == 0U);
    const auto* vis_st = styles.style_for(vis);
    GRAVITY_TEST_CHECK(vis_st != nullptr && vis_st->color.r == 0U && vis_st->color.g == 128U);

    GRAVITY_TEST_CHECK(gravity::CssSelector::parse("[|data-ns]").valid());
    GRAVITY_TEST_CHECK(!gravity::CssSelector::parse("[ | data-ns]").valid());
    GRAVITY_TEST_CHECK(gravity::CssSelector::parse(":open").valid());

    gravity_document_destroy(doc);
    return 0;
}

int test_phase22_webkit_box_and_flex_balance() {
    const std::string html =
        "<!doctype html><html><head><style>"
        "#wk_col { display: -webkit-box; -webkit-box-orient: vertical; -webkit-box-direction: reverse; "
        "          -webkit-box-pack: end; -webkit-box-align: center; }"
        "#wk_inl { display: -webkit-inline-box; -webkit-box-orient: horizontal; "
        "          -webkit-box-pack: justify; -webkit-box-align: stretch; }"
        "#fl_bal { display: flex; flex-wrap: balance; flex-line-count: 3; }"
        "#fl_rbal { display: flex; flex-wrap: wrap-reverse balance; align-self: safe center; }"
        "</style></head><body>"
        "<div id='wk_col'><div>A</div></div>"
        "<div id='wk_inl'><div>B</div></div>"
        "<div id='fl_bal'><div>C</div></div>"
        "<div id='fl_rbal'><div>D</div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());

    auto find_el = [&](const char* sel) -> GravityNodeId {
        return gravity::CssSelector::parse(sel).query_first(doc);
    };
    const auto* wk_col = styles.style_for(find_el("#wk_col"));
    const auto* wk_inl = styles.style_for(find_el("#wk_inl"));
    const auto* fl_bal = styles.style_for(find_el("#fl_bal"));
    const auto* fl_bal_ext = styles.style_ext_for(find_el("#fl_bal"));
    const auto* fl_rbal = styles.style_for(find_el("#fl_rbal"));
    const auto* fl_rbal_ext = styles.style_ext_for(find_el("#fl_rbal"));

    GRAVITY_TEST_CHECK(wk_col != nullptr && wk_col->display == GRAVITY_DISPLAY_FLEX);
    GRAVITY_TEST_CHECK(wk_col->flex_direction == GRAVITY_FLEX_COLUMN_REVERSE);
    GRAVITY_TEST_CHECK(wk_col->justify_content == GRAVITY_ALIGN_FLEX_END);
    GRAVITY_TEST_CHECK(wk_col->align_items == GRAVITY_ALIGN_CENTER);

    GRAVITY_TEST_CHECK(wk_inl != nullptr && wk_inl->display == GRAVITY_DISPLAY_INLINE_FLEX);
    GRAVITY_TEST_CHECK(wk_inl->flex_direction == GRAVITY_FLEX_ROW);
    GRAVITY_TEST_CHECK(wk_inl->justify_content == GRAVITY_ALIGN_SPACE_BETWEEN);
    GRAVITY_TEST_CHECK(wk_inl->align_items == GRAVITY_ALIGN_STRETCH);

    GRAVITY_TEST_CHECK(fl_bal != nullptr && fl_bal_ext != nullptr);
    GRAVITY_TEST_CHECK(fl_bal->flex_wrap == GRAVITY_FLEX_WRAP_BALANCE);
    GRAVITY_TEST_CHECK(fl_bal_ext->flex_line_count == 3U);

    GRAVITY_TEST_CHECK(fl_rbal != nullptr && fl_rbal_ext != nullptr);
    GRAVITY_TEST_CHECK(fl_rbal->flex_wrap == GRAVITY_FLEX_WRAP_REVERSE_BALANCE);
    GRAVITY_TEST_CHECK(fl_rbal->align_self == GRAVITY_ALIGN_CENTER);
    GRAVITY_TEST_CHECK((fl_rbal_ext->align_self_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);

    gravity_document_destroy(doc);
    return 0;
}

int test_phase22b6_scope_grid_lines_and_content_url() {
    const std::string html =
        "<!doctype html><html><head><style>"
        "@scope (.outer) { .inner p { color: #ff0000; } }"
        "@scope (.inner) { .inner p { color: #008000; } }"
        "@scope (.card) to (.donut-hole) { p { background-color: #0000ff; } }"
        "#g { display: grid; grid-template-columns: [main-s] 50px [main-e]; }"
        "#gi { grid-column: main-s / main-e; }"
        "#imgbox { content: url('data:image/png;base64,iVBORw0KGgo='); }"
        "</style></head><body>"
        "<div class='outer'><div class='inner'><p id='p_prox'>X</p></div></div>"
        "<div class='card'><div class='donut-hole'><p id='p_hole'>Y</p></div>"
        "<p id='p_card'>Z</p></div>"
        "<div id='g'><div id='gi'></div></div>"
        "<div id='imgbox'></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());

    auto find_el = [&](const char* sel) -> GravityNodeId {
        return gravity::CssSelector::parse(sel).query_first(doc);
    };
    const auto* p_prox = styles.style_for(find_el("#p_prox"));
    const auto* p_hole = styles.style_for(find_el("#p_hole"));
    const auto* p_card = styles.style_for(find_el("#p_card"));
    GRAVITY_TEST_CHECK(p_prox != nullptr && p_prox->color.r == 0U && p_prox->color.g == 128U);
    GRAVITY_TEST_CHECK(p_card != nullptr && p_card->background_color.b == 255U);
    GRAVITY_TEST_CHECK(p_hole != nullptr && p_hole->background_color.a == 0U);

    const GravityCssGridNamedLine* g_lines = nullptr;
    size_t rep_len = 0U, pre_len = 0U;
    const size_t n_gl = gravity_css_grid_named_lines(styles.handle(), find_el("#g"), true,
                                                     &g_lines, &rep_len, &pre_len);
    GRAVITY_TEST_CHECK(n_gl == 2U && g_lines != nullptr);
    GravityCssGridPlacementToken tok{};
    GRAVITY_TEST_CHECK(gravity_css_grid_placement_spec(styles.handle(), find_el("#gi"), true, false, &tok));
    GRAVITY_TEST_CHECK(tok.ident != nullptr && std::string_view(tok.ident, tok.ident_len) == "main-s");

    const auto* img_ext = styles.style_ext_for(find_el("#imgbox"));
    GRAVITY_TEST_CHECK(img_ext != nullptr &&
                       std::string_view(img_ext->content_url).starts_with("data:image/png"));

    gravity_document_destroy(doc);
    return 0;
}

int test_phase23_shadow_dom_host_slotted_and_isolation() {
    const std::string html =
        "<!doctype html><html><head><style>"
        "body { margin: 0; }"
        ".inner-p { color: #ff0000; }" /* must NOT pierce into shadow root */
        ".outer-slotted { border-left-width: 7px; }"
        "</style></head><body class='theme'>"
        "<div id='host' class='card'>"
        "  <template shadowrootmode='open'>"
        "    <style>"
        "      :host(.card) { display: block; width: 120px; background-color: #112233; }"
        "      :host-context(.theme) > .inner-p { color: #00aa00; height: 25px; }"
        "      ::slotted(span.outer-slotted) { display: block; color: #0000cc; width: 90px; height: 30px; }"
        "      .inner-p { margin-left: 5px; }"
        "    </style>"
        "    <p id='sp' class='inner-p'>Shadow</p>"
        "    <slot name='badge'></slot>"
        "  </template>"
        "  <span id='sl' slot='badge' class='outer-slotted'>Slotted</span>"
        "</div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 300U;
    cfg.viewport_height = 200U;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);
    const GravityDocument* doc = gravity_page_document(page);
    const GravityStyleTree* st = gravity_page_styles(page);
    const GravityLayoutTree* lyt = gravity_page_layout(page);
    GRAVITY_TEST_CHECK(doc != nullptr && st != nullptr && lyt != nullptr);

    const GravityNodeId host = gravity::CssSelector::parse("#host").query_first(doc);
    const GravityNodeId sl = gravity::CssSelector::parse("#sl").query_first(doc);
    GRAVITY_TEST_CHECK(host != GRAVITY_NODE_INVALID && sl != GRAVITY_NODE_INVALID);
    const GravityNodeId sr = gravity_dom_shadow_root(doc, host);
    GRAVITY_TEST_CHECK(sr != GRAVITY_NODE_INVALID);
    const GravityNodeId sp = gravity::CssSelector::parse("#sp").query_first(doc, sr);
    GRAVITY_TEST_CHECK(sp != GRAVITY_NODE_INVALID);

    const GravityComputedStyle* host_st = gravity_css_style_for_node(st, host);
    const GravityComputedStyle* sp_st = gravity_css_style_for_node(st, sp);
    const GravityComputedStyle* sl_st = gravity_css_style_for_node(st, sl);
    GRAVITY_TEST_CHECK(host_st != nullptr && host_st->background_color.r == 0x11U &&
                       host_st->background_color.g == 0x22U);
    GRAVITY_TEST_CHECK(sp_st != nullptr && sp_st->color.r == 0x00U && sp_st->color.g == 0xAAU);
    GRAVITY_TEST_CHECK(sl_st != nullptr && sl_st->color.b == 0xCCU);

    /* Verify flattened tree renders slotted child inside host bounds */
    const GravityBoxId sl_box = gravity_layout_box_for_node(lyt, sl);
    GravityLayoutBoxView bv{};
    GRAVITY_TEST_CHECK(sl_box != GRAVITY_BOX_INVALID && gravity_layout_get_box(lyt, sl_box, &bv));
    GRAVITY_TEST_CHECK(bv.border_box.height >= 29.0F && bv.border_box.width >= 89.0F);

    gravity_page_destroy(page);
    return 0;
}

int test_batch8_9_scope_areas_fit_tolerance_and_serialization() {
    constexpr uint32_t kVpW = 400U;
    constexpr uint32_t kVpH = 300U;
    constexpr float kScopePadLeft = 12.0F;
    constexpr float kFitTolPx = 15.0F;
    constexpr float kUsedW = 84.0F;
    constexpr float kUsedH = 42.0F;
    constexpr size_t kCanonBufCap = 256U;
    constexpr size_t kSerBufCap = 4096U;
    constexpr uint8_t kFitModeInfinite = 1U;
    constexpr uint8_t kFitModeLength = 2U;

    char canon_buf[kCanonBufCap]{};
    size_t canon_len = 0U;

    /* 1. Validation & canonicalization regressions */
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("all", 3U, "unset", 5U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("all", 3U, "red", 3U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("flex-line-count", 15U, "0", 1U));

    GRAVITY_TEST_CHECK(gravity_css_validate_inline_property(
        "grid-template-areas", 19U, "\"a   a\"  \"b .\"", 14U, canon_buf, sizeof(canon_buf), &canon_len));
    GRAVITY_TEST_CHECK(std::string_view(canon_buf, canon_len) == "\"a a\" \"b .\"");

    GRAVITY_TEST_CHECK(gravity_css_validate_inline_property(
        "grid-template-columns", 21U, "[a] 10px [] 20px", 16U, canon_buf, sizeof(canon_buf), &canon_len));
    GRAVITY_TEST_CHECK(std::string_view(canon_buf, canon_len) == "[a] 10px 20px");

    GRAVITY_TEST_CHECK(gravity_css_validate_inline_property(
        "grid-template-columns", 21U, "subgrid []", 10U, canon_buf, sizeof(canon_buf), &canon_len));
    GRAVITY_TEST_CHECK(std::string_view(canon_buf, canon_len) == "subgrid []");

    constexpr std::string_view kRandomProp = "font-family";
    constexpr std::string_view kRandomVal = "random-item(auto, )";
    GRAVITY_TEST_CHECK(gravity_css_validate_inline_property(
        kRandomProp.data(), kRandomProp.size(), kRandomVal.data(), kRandomVal.size(),
        canon_buf, sizeof(canon_buf), &canon_len));
    GRAVITY_TEST_CHECK(std::string_view(canon_buf, canon_len) == kRandomVal);

    /* 2. @scope direct declarations, fit-tolerance, shortest grid line serialization, min-width:auto */
    const std::string html =
        "<!doctype html><html><head><style>"
        "@scope (.card) { padding-left: 12px; color: #224466; }"
        ".card { fit-tolerance: infinite; display: grid; grid-template-areas: 'hdr hdr' 'nav main'; }"
        "#tol_len { fit-tolerance: 15px; grid-column: 2 / auto; }"
        "#contents_host { display: contents; }"
        "#flex_parent { display: flex; }"
        "#flex_child { min-width: auto; }"
        "#hidden_parent { display: none; }"
        "#hidden_child { min-width: auto; }"
        "</style></head><body>"
        "<div class='card'><div id='inner'>Hi</div></div>"
        "<div id='tol_len'>L</div>"
        "<div id='flex_parent'><div id='contents_host'><div id='flex_child'>F</div></div></div>"
        "<div id='hidden_parent'><div id='hidden_child'>H</div></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kVpW;
    cfg.viewport_height = kVpH;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);
    const GravityDocument* doc = gravity_page_document(page);
    const GravityStyleTree* st = gravity_page_styles(page);
    GRAVITY_TEST_CHECK(doc != nullptr && st != nullptr);

    const GravityNodeId card = gravity::CssSelector::parse(".card").query_first(doc);
    const GravityNodeId inner = gravity::CssSelector::parse("#inner").query_first(doc);
    const GravityNodeId tol_len = gravity::CssSelector::parse("#tol_len").query_first(doc);
    const GravityNodeId flex_child = gravity::CssSelector::parse("#flex_child").query_first(doc);
    const GravityNodeId hidden_child = gravity::CssSelector::parse("#hidden_child").query_first(doc);
    GRAVITY_TEST_CHECK(card != GRAVITY_NODE_INVALID && inner != GRAVITY_NODE_INVALID &&
                       tol_len != GRAVITY_NODE_INVALID && flex_child != GRAVITY_NODE_INVALID &&
                       hidden_child != GRAVITY_NODE_INVALID);

    const GravityComputedStyle* inner_st = gravity_css_style_for_node(st, inner);
    const GravityComputedStyleExt* card_ext = gravity_css_style_ext_for_node(st, card);
    const GravityComputedStyleExt* tol_ext = gravity_css_style_ext_for_node(st, tol_len);
    GRAVITY_TEST_CHECK(inner_st == nullptr || inner_st->padding.left.unit != GRAVITY_LEN_PX ||
                       !approx(inner_st->padding.left.value, kScopePadLeft));
    const GravityComputedStyle* card_st = gravity_css_style_for_node(st, card);
    GRAVITY_TEST_CHECK(card_st != nullptr && approx(card_st->padding.left.value, kScopePadLeft));
    GRAVITY_TEST_CHECK(card_ext != nullptr && card_ext->fit_tolerance_mode == kFitModeInfinite);
    GRAVITY_TEST_CHECK(tol_ext != nullptr && tol_ext->fit_tolerance_mode == kFitModeLength &&
                       approx(tol_ext->fit_tolerance.value, kFitTolPx));

    std::string ser_buf(kSerBufCap, '\0');
    size_t ser_len = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style_full(
                           st, tol_len, nullptr, 0U, nullptr, 0U, kUsedW, kUsedH, true, true,
                           ser_buf.data(), ser_buf.size(), &ser_len) == GRAVITY_OK);
    const std::string_view tol_sv(ser_buf.data(), ser_len);
    GRAVITY_TEST_CHECK(tol_sv.find("fit-tolerance: 15px;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(tol_sv.find("grid-column: 2;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(tol_sv.find("width: 84px;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(tol_sv.find("height: 42px;") != std::string_view::npos);

    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(
                           st, flex_child, ser_buf.data(), ser_buf.size(), &ser_len) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(ser_buf.data(), ser_len).find("min-width: auto;") !=
                       std::string_view::npos);

    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(
                           st, hidden_child, ser_buf.data(), ser_buf.size(), &ser_len) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(ser_buf.data(), ser_len).find("min-width: 0px;") !=
                       std::string_view::npos);

    gravity_page_destroy(page);
    return 0;
}

int test_batch10_11_values5_math_transforms_and_heading() {
    constexpr uint32_t kViewportW = 800U;
    constexpr uint32_t kViewportH = 600U;
    constexpr size_t kSerBufCap = 8192U;
    constexpr float kBasisAutoW = 200.0F;
    constexpr float kPctBasisW = 100.0F;
    constexpr float kExpectedCalcSizeW = 400.0F;
    constexpr float kExpectedTimeDelayS = 12.0F;
    constexpr float kScaleVal = 2.0F;
    constexpr float kRotDeg = 45.0F;

    /* 1. Verify CSS Syntax L3 strict An+B parsing and :heading(1, 3) selectors */
    GravityCssSelectorList* sel_ok = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_selector(":heading(1, 3)", 14U, nullptr, &sel_ok) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(sel_ok != nullptr);
    gravity_css_selector_destroy(sel_ok);

    GravityCssSelectorList* sel_bad_anb = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_selector("div:nth-child(+ 1n)", 19U, nullptr, &sel_bad_anb) != GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_parse_selector("div:nth-child(12 n)", 19U, nullptr, &sel_bad_anb) != GRAVITY_OK);

    /* 2. Verify gravity_css_is_supported_property and time/calc-size validation */
    GRAVITY_TEST_CHECK(gravity_css_is_supported_property("interpolate-size", 16U));
    GRAVITY_TEST_CHECK(gravity_css_is_supported_property("grid-template-columns", 21U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("width", 5U, "calc-size(auto, size * 2)", 25U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("width", 5U, "calc-size(any, size)", 20U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("transition-delay", 16U, "round(10s, 6s)", 14U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("margin-left", 11U, "abs(10%)", 8U));

    /* 3. Cascade & layout: if(), calc-size(), interpolate-size, scale/rotate, <time> math, abs(%) */
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        ":root { interpolate-size: allow-keywords; --x: 3; }"
        "h1, h3 { color: green; }"
        ".target { width: calc-size(auto, size * 2); margin-left: abs(10%); "
        "transition-delay: round(10s, 6s); scale: 2 calc(nan); rotate: 45deg; "
        "--prop: if(style(--x: 3): true_val; else: false_val); }"
        "</style></head><body style='width:200px'>"
        "<h1>A</h1><h2>B</h2><div id='t' class='target'>C</div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_render(page) == GRAVITY_OK);

    const GravityDocument* doc = gravity_page_document(page);
    const GravityStyleTree* st = gravity_page_styles(page);
    GRAVITY_TEST_CHECK(doc != nullptr && st != nullptr);
    const GravityNodeId h1 = gravity::CssSelector::parse(":heading(1, 3)").query_first(doc);
    const GravityNodeId h2 = gravity::CssSelector::parse("h2:heading(1, 3)").query_first(doc);
    const GravityNodeId t = gravity::CssSelector::parse("#t").query_first(doc);
    GRAVITY_TEST_CHECK(h1 != GRAVITY_NODE_INVALID && h2 == GRAVITY_NODE_INVALID && t != GRAVITY_NODE_INVALID);

    const GravityComputedStyle* tst = gravity_css_style_for_node(st, t);
    const GravityComputedStyleExt* text = gravity_css_style_ext_for_node(st, t);
    GRAVITY_TEST_CHECK(tst != nullptr && text != nullptr);
    GRAVITY_TEST_CHECK(tst->margin.left.unit == GRAVITY_LEN_PERCENT && approx(tst->margin.left.value, 10.0F));
    GRAVITY_TEST_CHECK(text->interpolate_size == GRAVITY_INTERPOLATE_SIZE_ALLOW_KEYWORDS);
    GRAVITY_TEST_CHECK(text->has_transition_delay && approx(text->transition_delay_s, kExpectedTimeDelayS));
    GRAVITY_TEST_CHECK(text->has_scale && approx(text->scale_x, kScaleVal) && std::isnan(text->scale_y));
    GRAVITY_TEST_CHECK(text->has_rotate && approx(text->rotate_angle_deg, kRotDeg));

    GravityCssLength basis{};
    bool is_any = true;
    GRAVITY_TEST_CHECK(gravity_css_calc_size_basis(st, t, GRAVITY_CALCSIZE_SLOT_WIDTH, &basis, &is_any));
    GRAVITY_TEST_CHECK(!is_any && basis.unit == GRAVITY_LEN_AUTO);
    float cs_px = 0.0F;
    GRAVITY_TEST_CHECK(gravity_css_eval_calc_size_slot(st, t, GRAVITY_CALCSIZE_SLOT_WIDTH, kBasisAutoW, kPctBasisW, &cs_px));
    GRAVITY_TEST_CHECK(approx(cs_px, kExpectedCalcSizeW));

    std::string ser_buf(kSerBufCap, '\0');
    size_t ser_len = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, t, ser_buf.data(), ser_buf.size(), &ser_len) == GRAVITY_OK);
    const std::string_view sv(ser_buf.data(), ser_len);
    GRAVITY_TEST_CHECK(sv.find("interpolate-size: allow-keywords;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(sv.find("transition-delay: 12s;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(sv.find("scale: 2 calc(NaN);") != std::string_view::npos);
    GRAVITY_TEST_CHECK(sv.find("rotate: 45deg;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(sv.find("--prop: true_val;") != std::string_view::npos);

    gravity_page_destroy(page);
    return 0;
}

int test_faz_b_slice1_css_selectors_values_and_cascade() {
    constexpr uint32_t kVpW = 640U;
    constexpr uint32_t kVpH = 480U;
    constexpr float kExpectedMixedCalcPx = 167.0F;
    constexpr float kExpectedRadiusCorner0Px = 21.0F;
    constexpr int32_t kExpectedZIndexRounded = 2;
    constexpr size_t kSerBufCap = 32768U;

    /* 1. Selector syntax boundaries (:host(:not(.a .b)), ::slotted + ::slotted) */
    GRAVITY_TEST_CHECK(!gravity::CssSelector::parse(":host(:not(.a .b))").valid());
    GRAVITY_TEST_CHECK(gravity::CssSelector::parse(":host(:not(.a))").valid());
    GRAVITY_TEST_CHECK(!gravity::CssSelector::parse("::slotted(foo) + ::slotted(bar)").valid());
    GRAVITY_TEST_CHECK(gravity::CssSelector::parse("::slotted(foo)").valid());

    /* 2. Value validation: round(nearest, 1px) invalid, round(10s, 6s) valid, calc() in rgb() */
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("width", 5U, "round(nearest, 1px)", 19U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("width", 5U, "round(nearest, 15px, 10px)", 26U));
    GravityCssColor rgb_calc{};
    constexpr std::string_view kCalcRgb = "rgb(calc(100 + 28) calc(50% + 0%) 0)";
    GRAVITY_TEST_CHECK(gravity_css_parse_color(kCalcRgb.data(), kCalcRgb.size(), &rgb_calc));
    GRAVITY_TEST_CHECK(rgb_calc.r == 128U && rgb_calc.g >= 127U && rgb_calc.g <= 128U && rgb_calc.b == 0U);

    /* 3. Cascade: display: inline flex/grid-lanes, flow-start/end, lh unit, z-index half-up,
     * negative flex-basis clamp, overlay + transition shorthand, ident() in animation,
     * attr() uppercase dimension normalization, @scope limit inclusivity, <bdi dir=invalid>. */
    const std::string html =
        "<!doctype html><html><head><meta charset='utf-8'><style>"
        "body { font-size: 16px; line-height: 1.25; }"
        "@scope (.root-lim) to (.lim-stop) { .in { z-index: calc(1.5); } }"
        "@scope (.same-lim) to (.same-lim) { #excl_same { z-index: 99; } }"
        "#fl { display: inline flex; justify-content: flow-start; align-items: flow-end; }"
        "#gl { display: inline grid-lanes; }"
        "#mix { width: calc(8lh + 7px); flex-basis: calc(10px - 20px); "
        "       animation: ident('--pa' 'ss') 2s; transition: overlay 1s; overlay: auto; }"
        "#rad { width: 512px; height: 256px;"
        "       border-radius: calc((1/32 * 100%) + 5px) calc(2% + 2px) calc(3% + 3px) calc(4% + 4px)"
        "                    / calc(5% + 5px) calc(6% + 6px) calc(7% + 7px) calc(8% + 8px); }"
        "#top_dlg { overlay: auto; }"
        "#att { --bar: attr(data-bar type(<length>)); }"
        "</style></head><body>"
        "<div class='root-lim'><div id='scoped_root' class='in'></div><div id='scoped_stop' class='lim-stop in'></div></div>"
        "<div id='excl_same' class='same-lim'></div>"
        "<div id='fl'></div><div id='gl'></div><div id='mix'></div><div id='rad'></div>"
        "<dialog id='top_dlg' open></dialog>"
        "<div id='att' data-bar='3EM'></div>"
        "<bdi id='bdi_inv' dir='invalid'>\xD7\x90</bdi>"
        "<div id='dir_host' dir='auto'><div id='dir_child' dir=''>\xD7\xAA</div><div>a</div></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kVpW;
    cfg.viewport_height = kVpH;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_render(page) == GRAVITY_OK);

    const GravityDocument* doc = gravity_page_document(page);
    const GravityStyleTree* st = gravity_page_styles(page);
    const GravityLayoutTree* lt = gravity_page_layout(page);
    GRAVITY_TEST_CHECK(doc != nullptr && st != nullptr && lt != nullptr);

    const GravityNodeId scoped = gravity::CssSelector::parse("#scoped_root").query_first(doc);
    const GravityNodeId scoped_stop = gravity::CssSelector::parse("#scoped_stop").query_first(doc);
    const GravityNodeId excl_same = gravity::CssSelector::parse("#excl_same").query_first(doc);
    const GravityNodeId fl = gravity::CssSelector::parse("#fl").query_first(doc);
    const GravityNodeId gl = gravity::CssSelector::parse("#gl").query_first(doc);
    const GravityNodeId mix = gravity::CssSelector::parse("#mix").query_first(doc);
    const GravityNodeId top_dlg = gravity::CssSelector::parse("#top_dlg").query_first(doc);
    const GravityNodeId rad = gravity::CssSelector::parse("#rad").query_first(doc);
    const GravityNodeId att = gravity::CssSelector::parse("#att").query_first(doc);
    GRAVITY_TEST_CHECK(scoped != GRAVITY_NODE_INVALID && scoped_stop != GRAVITY_NODE_INVALID &&
                       excl_same != GRAVITY_NODE_INVALID && fl != GRAVITY_NODE_INVALID &&
                       gl != GRAVITY_NODE_INVALID && mix != GRAVITY_NODE_INVALID &&
                       top_dlg != GRAVITY_NODE_INVALID &&
                       rad != GRAVITY_NODE_INVALID && att != GRAVITY_NODE_INVALID);
    gravity_dom_set_top_layer(const_cast<GravityDocument*>(doc), top_dlg, true);
    GRAVITY_TEST_CHECK(gravity_page_invalidate_and_relayout(page) == GRAVITY_OK);
    st = gravity_page_styles(page);
    lt = gravity_page_layout(page);
    GRAVITY_TEST_CHECK(st != nullptr && lt != nullptr);

    const GravityComputedStyle* sc_st = gravity_css_style_for_node(st, scoped);
    const GravityComputedStyle* sc_stop_st = gravity_css_style_for_node(st, scoped_stop);
    const GravityComputedStyle* ex_same_st = gravity_css_style_for_node(st, excl_same);
    const GravityComputedStyle* fl_st = gravity_css_style_for_node(st, fl);
    const GravityComputedStyle* gl_st = gravity_css_style_for_node(st, gl);
    const GravityComputedStyleExt* gl_ext = gravity_css_style_ext_for_node(st, gl);
    const GravityComputedStyle* mix_st = gravity_css_style_for_node(st, mix);
    GRAVITY_TEST_CHECK(sc_st != nullptr && sc_st->z_index == kExpectedZIndexRounded);
    GRAVITY_TEST_CHECK(sc_stop_st != nullptr && sc_stop_st->z_index == 0);
    GRAVITY_TEST_CHECK(ex_same_st != nullptr && ex_same_st->z_index == 0);
    GRAVITY_TEST_CHECK(fl_st != nullptr && fl_st->display == GRAVITY_DISPLAY_INLINE_FLEX &&
                       fl_st->justify_content == GRAVITY_ALIGN_FLEX_START &&
                       fl_st->align_items == GRAVITY_ALIGN_FLEX_END);
    GRAVITY_TEST_CHECK(gl_st != nullptr && gl_ext != nullptr &&
                       gl_st->display == GRAVITY_DISPLAY_INLINE_GRID && gl_ext->is_grid_lanes);
    GRAVITY_TEST_CHECK(mix_st != nullptr && mix_st->width.unit == GRAVITY_LEN_PX &&
                       approx(mix_st->width.value, kExpectedMixedCalcPx));
    GRAVITY_TEST_CHECK(mix_st->flex_basis.unit == GRAVITY_LEN_PX && approx(mix_st->flex_basis.value, 0.0F));
    GRAVITY_TEST_CHECK(std::string_view(mix_st->animation_name) == "--pass");

    std::string buf(kSerBufCap, '\0');
    size_t slen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, mix, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    const std::string_view mix_sv(buf.data(), slen);
    GRAVITY_TEST_CHECK(mix_sv.find("transition: overlay 1s;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(mix_sv.find("overlay: none;") != std::string_view::npos);

    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, top_dlg, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("overlay: auto;") != std::string_view::npos);

    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, att, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("--bar: 3em;") != std::string_view::npos);

    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, rad, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("calc(3.125% + 5px) calc(2% + 2px)") != std::string_view::npos);
    GravityLayoutBoxView rad_box{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(lt, gravity_layout_box_for_node(lt, rad), &rad_box));
    GRAVITY_TEST_CHECK(approx(rad_box.style.border_radius.top_left, kExpectedRadiusCorner0Px));

    /* HTML dir=auto with invalid bdi dir & empty descendant dir */
    GRAVITY_TEST_CHECK(gravity::CssSelector::parse("#bdi_inv:dir(rtl)").query_first(doc) != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity::CssSelector::parse("#dir_host:dir(rtl)").query_first(doc) != GRAVITY_NODE_INVALID);

    gravity_page_destroy(page);
    return 0;
}

int test_cascade_starting_style_and_host_mutation() {
    constexpr uint32_t kVpW = 800U;
    constexpr uint32_t kVpH = 600U;
    constexpr float kExpectedTransitionMidPx = 150.0F;
    constexpr float kExpectedStaticPx = 200.0F;
    constexpr size_t kSerBufCap = 32768U;

    const std::string html =
        "<!doctype html><html><head><meta charset='utf-8'><style>"
        "@scope (.a) { @starting-style { :scope { width: 100px; } .b { width: 100px; } } }"
        ".a, .b { transition: width 100s steps(2, start); width: 200px; }"
        "@scope (.root) { .kid:not(:scope) { @media (width) { z-index: 5; } } }"
        "</style></head><body>"
        "<main><div id='sa' class='a'><div id='sb_in' class='b'></div></div>"
        "<div id='sb_out' class='b'></div></main>"
        "<div id='mroot' class='root'><div id='mkid' class='kid'></div></div>"
        "<div id='mkid_out' class='kid'></div>"
        "<div id='sh_host' class='host'></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kVpW;
    cfg.viewport_height = kVpH;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);

    GravityDocument* doc = gravity_page_document_mut(page);
    const GravityNodeId sa = gravity::CssSelector::parse("#sa").query_first(doc);
    const GravityNodeId sb_in = gravity::CssSelector::parse("#sb_in").query_first(doc);
    const GravityNodeId sb_out = gravity::CssSelector::parse("#sb_out").query_first(doc);
    const GravityNodeId mkid = gravity::CssSelector::parse("#mkid").query_first(doc);
    const GravityNodeId mkid_out = gravity::CssSelector::parse("#mkid_out").query_first(doc);
    const GravityNodeId sh_host = gravity::CssSelector::parse("#sh_host").query_first(doc);

    const GravityStyleTree* st = gravity_page_styles(page);
    GRAVITY_TEST_CHECK(st != nullptr);
    const GravityComputedStyle* sa_st = gravity_css_style_for_node(st, sa);
    const GravityComputedStyle* sbi_st = gravity_css_style_for_node(st, sb_in);
    const GravityComputedStyle* sbo_st = gravity_css_style_for_node(st, sb_out);
    const GravityComputedStyle* mkid_st = gravity_css_style_for_node(st, mkid);
    const GravityComputedStyle* mkid_out_st = gravity_css_style_for_node(st, mkid_out);
    GRAVITY_TEST_CHECK(sa_st != nullptr && approx(sa_st->width.value, kExpectedTransitionMidPx));
    GRAVITY_TEST_CHECK(sbi_st != nullptr && approx(sbi_st->width.value, kExpectedTransitionMidPx));
    GRAVITY_TEST_CHECK(sbo_st != nullptr && approx(sbo_st->width.value, kExpectedStaticPx));
    GRAVITY_TEST_CHECK(mkid_st != nullptr && mkid_st->z_index == 5);
    GRAVITY_TEST_CHECK(mkid_out_st != nullptr && mkid_out_st->z_index == 0);

    const GravityNodeId sr = gravity_dom_attach_shadow(doc, sh_host, GRAVITY_SHADOW_MODE_OPEN);
    GRAVITY_TEST_CHECK(sr != GRAVITY_NODE_INVALID);
    const GravityNodeId st_el = gravity_dom_create_element(doc, GRAVITY_NS_HTML, GRAVITY_ATOM_STYLE);
    const std::string sr_css = ":not(:host(.nope)) { --matched: yes; }";
    const GravityNodeId txt = gravity_dom_create_text(doc, sr_css.data(), sr_css.size());
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, st_el, txt) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, sr, st_el) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_invalidate_and_relayout(page) == GRAVITY_OK);

    std::string buf(kSerBufCap, '\0');
    size_t slen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(
        gravity_page_styles(page), sh_host, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("--matched: yes") != std::string_view::npos);

    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        doc, sh_host, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, GRAVITY_ATOM_ATTR_CLASS, "host nope", 9U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_invalidate_and_relayout(page) == GRAVITY_OK);
    slen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(
        gravity_page_styles(page), sh_host, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("--matched: yes") == std::string_view::npos);

    gravity_page_destroy(page);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_css_selectors_l4_and_specificity);
    GRAVITY_RUN_TEST(test_css_colors_and_calc);
    GRAVITY_RUN_TEST(test_css_cascade_layers_vars_and_media);
    GRAVITY_RUN_TEST(test_l4_selectors_has_rel_is_where_nth_of_and_attr_flags);
    GRAVITY_RUN_TEST(test_cascade_supports_layers_property_iacvt_and_counters);
    GRAVITY_RUN_TEST(test_css_values4_colors_units_math_and_deferred_calc);
    GRAVITY_RUN_TEST(test_css_layout_reftest_hardening_cascade_and_values);
    GRAVITY_RUN_TEST(test_wpt_100_cascade_and_values_fixes);
    GRAVITY_RUN_TEST(test_phase21a_selectors_and_nesting);
    GRAVITY_RUN_TEST(test_phase22_webkit_box_and_flex_balance);
    GRAVITY_RUN_TEST(test_phase22b6_scope_grid_lines_and_content_url);
    GRAVITY_RUN_TEST(test_phase23_shadow_dom_host_slotted_and_isolation);
    GRAVITY_RUN_TEST(test_batch8_9_scope_areas_fit_tolerance_and_serialization);
    GRAVITY_RUN_TEST(test_batch10_11_values5_math_transforms_and_heading);
    GRAVITY_RUN_TEST(test_faz_b_slice1_css_selectors_values_and_cascade);
    GRAVITY_RUN_TEST(test_cascade_starting_style_and_host_mutation);
    GRAVITY_TEST_SUMMARY();
}
