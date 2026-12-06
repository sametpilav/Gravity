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

    const std::string bad_div = "calc(10px / 0)";
    GRAVITY_TEST_CHECK(gravity_css_calc_eval(bad_div.data(), bad_div.size(), &ctx, &out) != GRAVITY_OK);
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

    GravityCssCalcContext ctx{1000.0F, 500.0F, 16.0F, 20.0F, 0.0F, 0U, 0U};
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
    GRAVITY_TEST_SUMMARY();
}
