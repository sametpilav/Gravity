#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cmath>
#include <cstring>
#include <string>

extern "C" {
void gravity_css_selectors_set_live_control_value(const GravityDocument* doc,
                                                  GravityNodeId node,
                                                  const char* value_utf8,
                                                  size_t value_len);
void gravity_css_selectors_reset_doc_live_values(const GravityDocument* doc);
}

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
    constexpr size_t kSerBufCap = 8192U;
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
    GRAVITY_TEST_CHECK(text->has_scale && approx(text->scale_x, kScaleVal) && approx(text->scale_y, 0.0F));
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
    GRAVITY_TEST_CHECK(sv.find("scale: 2 0;") != std::string_view::npos);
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

int test_border_spacing_calc_and_serialization() {
    constexpr size_t kSerCap = 8192U;
    constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "#t_calc { border-spacing: calc(10px + 2px) calc(8px + 4px); }"
        "#t_pair { font-size: 20px; border-spacing: calc(10px + 0.5em) calc(10px - 0.5em); }"
        "</style></head><body>"
        "<table id='t_calc'></table><table id='t_pair'></table>"
        "</body></html>";
    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://test.invalid/") == GRAVITY_OK);

    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* st = gravity_page_styles(page.handle());
    const GravityNodeId nc = gravity::CssSelector::parse("#t_calc").query_first(doc);
    const GravityNodeId np = gravity::CssSelector::parse("#t_pair").query_first(doc);
    GRAVITY_TEST_CHECK(nc != GRAVITY_NODE_INVALID && np != GRAVITY_NODE_INVALID);

    std::string buf(kSerCap, '\0');
    size_t slen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, nc, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    const std::string_view s_calc(buf.data(), slen);
    GRAVITY_TEST_CHECK(s_calc.find("border-spacing: 12px;") != std::string_view::npos);

    slen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, np, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    const std::string_view s_pair(buf.data(), slen);
    GRAVITY_TEST_CHECK(s_pair.find("border-spacing: 20px 0px;") != std::string_view::npos);
    return 0;
}

int test_random_item_random_ua_ident_and_if_media() {
    constexpr uint32_t kViewportW = 800U;
    constexpr uint32_t kViewportH = 600U;
    constexpr size_t kSerCap = 8192U;

    const std::string html =
        "<!doctype html><html><head><style>"
        "@property --a { syntax: '<integer>'; inherits: false; initial-value: 0; }"
        "@property --b { syntax: '<integer>'; inherits: false; initial-value: 0; }"
        "#ri_lazy { color: green; color: random-item(fixed 0.999, var(--missing), rgb(1, 2, 3)); }"
        "#ri_nest { color: random-item(fixed 0, random-item(fixed 0.999, red, rgb(4, 5, 6)), blue); }"
        "#ri_empty { color: green; color: random-item(fixed 0.5, red, , blue); }"
        "#rnd_ua { --a: random(property-index-scoped, 1, 1000000, 1); --b: random(ua---a-1, 1, 1000000, 1); }"
        "#if_bool { --x: 3; --y: green; --z: 11px;"
        "  --res: if(style((--x: 3) and (not (--y: red) or (--z: 10px))): bad; else: ok); }"
        "#if_med { --mr: if(media(height <= 999999px): yes; else: no); }"
        "#g_area { grid-area: a42; }"
        "</style></head><body>"
        "<div id='ri_lazy'></div><div id='ri_nest'></div><div id='ri_empty'></div>"
        "<div id='rnd_ua'></div><div id='if_bool'></div><div id='if_med'></div>"
        "<div id='g_area'></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    (void)kViewportW;
    (void)kViewportH;
    GRAVITY_TEST_CHECK(page.valid());
    GRAVITY_TEST_CHECK(page.load_html(html, "https://test.invalid/") == GRAVITY_OK);
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* st = gravity_page_styles(page.handle());
    std::string buf(kSerCap, '\0');
    auto ser_of = [&](const char* sel) -> std::string {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        size_t slen = 0U;
        if (n == GRAVITY_NODE_INVALID ||
            gravity_css_serialize_node_computed_style(st, n, buf.data(), buf.size(), &slen) != GRAVITY_OK) {
            return {};
        }
        return std::string(buf.data(), slen);
    };
    auto prop_of = [](const std::string& ser, std::string_view prop) -> std::string {
        const std::string key = std::string(prop) + ": ";
        const size_t p = ser.find(key);
        if (p == std::string::npos) return {};
        const size_t s = p + key.size();
        const size_t e = ser.find(';', s);
        return ser.substr(s, (e == std::string::npos) ? std::string::npos : (e - s));
    };

    GRAVITY_TEST_CHECK(prop_of(ser_of("#ri_lazy"), "color") == "rgb(1, 2, 3)");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#ri_nest"), "color") == "rgb(4, 5, 6)");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#ri_empty"), "color") == "rgb(0, 0, 0)");

    const std::string rua = ser_of("#rnd_ua");
    const std::string va = prop_of(rua, "--a");
    const std::string vb = prop_of(rua, "--b");
    GRAVITY_TEST_CHECK(!va.empty() && va != "0" && va == vb);

    GRAVITY_TEST_CHECK(prop_of(ser_of("#if_bool"), "--res") == "ok");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#if_med"), "--mr") == "yes");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#g_area"), "grid-row-start") == "a42");
    return 0;
}

int test_if_bang_supports_origin_line_names_and_typed_attr_random() {
    constexpr size_t kSerCap = 8192U;
    const std::string html =
        "<!doctype html><html><head><style>"
        "@property --c { syntax: '<number> | <length>'; inherits: false; initial-value: 0; }"
        "@property --d { syntax: '<length>'; inherits: false; initial-value: 0px; }"
        "#rnd_typed { --c: attr(data-value type(<number> | <length>));"
        "  --d: random(ua-early---c-1, 1px, 1000000px, 1px); }"
        "#if_bang_v { --x: 3; --v: fallback; --v: if(style(--x: 3): ok; else: bad!); }"
        "#if_bang_c { --x: 3; --cu: fallback; --cu: if(!style(--x: 3): a; else: b); }"
        "@supports (not (transform-origin: 10em 10em 10em)) { #sup_to { color: rgb(9, 8, 7); } }"
        "#sup_to { color: rgb(1, 2, 3); }"
        "#bad_ln { grid-template-columns: 10px 20px; grid-template-columns: [initial] auto; }"
        "</style></head><body>"
        "<div id='rnd_typed' data-value='random(property-index-scoped, 1px, 1000000px, 1px)'></div>"
        "<div id='if_bang_v'></div><div id='if_bang_c'></div>"
        "<div id='sup_to'></div><div id='bad_ln'></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    GRAVITY_TEST_CHECK(page.load_html(html, "https://test.invalid/") == GRAVITY_OK);
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* st = gravity_page_styles(page.handle());

    auto ser_of = [&](const char* sel) -> std::string {
        const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc);
        if (nid == GRAVITY_NODE_INVALID) return {};
        std::string buf(kSerCap, '\0');
        size_t len = 0U;
        if (gravity_css_serialize_node_computed_style(st, nid, buf.data(), buf.size(), &len) != GRAVITY_OK) {
            return {};
        }
        buf.resize(len);
        return buf;
    };
    auto prop_of = [](const std::string& ser, std::string_view name) -> std::string {
        const std::string key = std::string(name) + ": ";
        const size_t p = ser.find(key);
        if (p == std::string::npos) return {};
        const size_t s = p + key.size();
        const size_t e = ser.find(';', s);
        return ser.substr(s, (e == std::string::npos) ? std::string::npos : (e - s));
    };

    const std::string rt = ser_of("#rnd_typed");
    const std::string vc = prop_of(rt, "--c");
    const std::string vd = prop_of(rt, "--d");
    GRAVITY_TEST_CHECK(!vc.empty() && vc != "0px" && vc == vd);
    GRAVITY_TEST_CHECK(prop_of(ser_of("#if_bang_v"), "--v").empty());
    GRAVITY_TEST_CHECK(prop_of(ser_of("#if_bang_c"), "--cu").empty());
    GRAVITY_TEST_CHECK(prop_of(ser_of("#sup_to"), "color") == "rgb(1, 2, 3)");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#bad_ln"), "grid-template-columns") == "10px 20px");
    return 0;
}

int test_nogrid_repeat_and_container_style_sibling_funcs() {
    static constexpr size_t kSerCap = 8192U;
    static const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "@property --len { syntax: '<length>'; initial-value: 0px; inherits: false; }"
        "#ng { display: block; font-size: 1px; grid-template-columns: [a] 1em repeat(1, 2em [b] 3em) 4em [d]; }"
        ".c { container-type: inline-size; }"
        "#c1 { width: 100px; --len: 100px; }"
        "#c2 { width: 400px; --len: 400px; }"
        "span { --m1: no; --m2: no; }"
        "@container style(--len: calc(100px * sibling-index())) { span { --m1: yes; } }"
        "@container style(--len: calc(200px * sibling-count())) { span { --m2: yes; } }"
        "</style></head><body>"
        "<div id='ng'></div>"
        "<div><div id='c1' class='c'><span id='t1'></span></div>"
        "<div id='c2' class='c'><span id='t2'></span></div></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    GRAVITY_TEST_CHECK(page.load_html(html, "https://test.invalid/") == GRAVITY_OK);
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* st = gravity_page_styles(page.handle());

    auto ser_of = [&](const char* sel) -> std::string {
        const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc);
        if (nid == GRAVITY_NODE_INVALID) return {};
        std::string buf(kSerCap, '\0');
        size_t len = 0U;
        if (gravity_css_serialize_node_computed_style(st, nid, buf.data(), buf.size(), &len) != GRAVITY_OK) {
            return {};
        }
        buf.resize(len);
        return buf;
    };
    auto prop_of = [](const std::string& ser, std::string_view name) -> std::string {
        const std::string key = std::string(name) + ": ";
        const size_t p = ser.find(key);
        if (p == std::string::npos) return {};
        const size_t s = p + key.size();
        const size_t e = ser.find(';', s);
        return ser.substr(s, (e == std::string::npos) ? std::string::npos : (e - s));
    };

    GRAVITY_TEST_CHECK(prop_of(ser_of("#ng"), "grid-template-columns") ==
                       "[a] 1px repeat(1, 2px [b] 3px) 4px [d]");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#t1"), "--m1") == "yes");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#t1"), "--m2") == "no");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#t2"), "--m1") == "no");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#t2"), "--m2") == "yes");
    return 0;
}

int test_incremental_reuse_autorepeat_and_logical_sizing() {
    static constexpr float kViewportW = 800.0F;
    static constexpr float kViewportH = 600.0F;
    static constexpr float kRootFontPx = 16.0F;
    static constexpr uint64_t kSheetEpoch = 1U;
    static constexpr size_t kSerCap = 8192U;
    static constexpr std::string_view kHtml =
        "<!doctype html><html><head></head><body>"
        "<div id='fixed_rep'></div>"
        "<div id='intr_rep'></div>"
        "<div id='htb'></div>"
        "<div id='vrl'></div>"
        "</body></html>";
    static constexpr std::string_view kCss =
        "#fixed_rep { grid-template-columns: 20px repeat(auto-fill, minmax(35px, auto)) 20px; }"
        "#intr_rep { grid-template-columns: repeat(auto-fill, auto); }"
        "#htb { inline-size: 120px; block-size: 45px; min-inline-size: 30px; max-inline-size: 200px; }"
        "#vrl { writing-mode: vertical-rl; inline-size: 90px; block-size: 50px; min-block-size: 15px; max-block-size: 180px; }";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GravityCssStylesheet* sheet = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_stylesheet(
        kCss.data(), kCss.size(), GRAVITY_CSS_ORIGIN_AUTHOR,
        gravity_default_allocator(), &sheet) == GRAVITY_OK);

    GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    opts.viewport_width_px = kViewportW;
    opts.viewport_height_px = kViewportH;
    opts.root_font_px = kRootFontPx;

    const GravityCssStylesheet* sheets[1]{sheet};
    GravityStyleTree* styles = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles_incremental(
        doc, sheets, nullptr, 1U, kSheetEpoch, &opts,
        gravity_default_allocator(), &styles) == GRAVITY_OK);

    auto ser_of = [&](const char* sel) -> std::string {
        const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc);
        if (nid == GRAVITY_NODE_INVALID) return {};
        std::string buf(kSerCap, '\0');
        size_t len = 0U;
        if (gravity_css_serialize_node_computed_style(styles, nid, buf.data(), buf.size(), &len) != GRAVITY_OK) {
            return {};
        }
        buf.resize(len);
        return buf;
    };
    auto prop_of = [](const std::string& ser, std::string_view name) -> std::string {
        const std::string key = std::string(name) + ": ";
        const size_t p = ser.find(key);
        if (p == std::string::npos) return {};
        const size_t s = p + key.size();
        const size_t e = ser.find(';', s);
        return ser.substr(s, (e == std::string::npos) ? std::string::npos : (e - s));
    };

    /* CSS Grid L1 §7.2.2.2: minmax(35px, auto) is <fixed-size>; bare auto is intrinsic. */
    GRAVITY_TEST_CHECK(prop_of(ser_of("#fixed_rep"), "grid-template-columns") ==
                       "20px repeat(auto-fill, minmax(35px, auto)) 20px");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#intr_rep"), "grid-template-columns") == "none");

    /* Logical sizing computed serialization in horizontal-tb and vertical-rl. */
    const std::string htb = ser_of("#htb");
    GRAVITY_TEST_CHECK(prop_of(htb, "inline-size") == "120px");
    GRAVITY_TEST_CHECK(prop_of(htb, "block-size") == "45px");
    GRAVITY_TEST_CHECK(prop_of(htb, "min-inline-size") == "30px");
    GRAVITY_TEST_CHECK(prop_of(htb, "max-inline-size") == "200px");

    const std::string vrl = ser_of("#vrl");
    GRAVITY_TEST_CHECK(prop_of(vrl, "inline-size") == "90px");
    GRAVITY_TEST_CHECK(prop_of(vrl, "block-size") == "50px");
    GRAVITY_TEST_CHECK(prop_of(vrl, "min-block-size") == "15px");
    GRAVITY_TEST_CHECK(prop_of(vrl, "max-block-size") == "180px");

    /* Incremental leaf-attr mutation + O(N_live) StyleTree reuse keeps other nodes consistent. */
    const GravityNodeId htb_node = gravity::CssSelector::parse("#htb").query_first(doc);
    GRAVITY_TEST_CHECK(htb_node != GRAVITY_NODE_INVALID);
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const GravityAtom style_atom = gravity_atom_lookup(atoms, "style", 5U);
    static constexpr std::string_view kInlineStyle = "inline-size: 75px;";
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        doc, htb_node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, style_atom,
        kInlineStyle.data(), kInlineStyle.size()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles_incremental(
        doc, sheets, nullptr, 1U, kSheetEpoch, &opts,
        gravity_default_allocator(), &styles) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(prop_of(ser_of("#htb"), "inline-size") == "75px");
    GRAVITY_TEST_CHECK(prop_of(ser_of("#vrl"), "inline-size") == "90px");

    /* Full restyle reuse after removing #vrl resets removed node back to fallback style. */
    const GravityNodeId vrl_node = gravity::CssSelector::parse("#vrl").query_first(doc);
    GRAVITY_TEST_CHECK(vrl_node != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_remove_child(doc, vrl_node) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles_incremental(
        doc, sheets, nullptr, 1U, kSheetEpoch, &opts,
        gravity_default_allocator(), &styles) == GRAVITY_OK);
    const GravityComputedStyle* removed_st = gravity_css_style_for_node(styles, vrl_node);
    GRAVITY_TEST_CHECK(removed_st != nullptr && removed_st->width.unit == GRAVITY_LEN_AUTO);
    GRAVITY_TEST_CHECK(prop_of(ser_of("#htb"), "inline-size") == "75px");

    gravity_css_style_tree_destroy(styles);
    gravity_css_stylesheet_destroy(sheet);
    gravity_document_destroy(doc);
    return 0;
}

int test_calc_size_keyframes_append_and_contain_intrinsic_size() {
    static constexpr float kExpectedCisW = 55.0F;
    static constexpr float kExpectedCisH = 66.0F;
    static constexpr float kExpectedCisSingle = 42.0F;
    static constexpr float kTol = 1e-3F;
    static constexpr std::string_view kKfInit =
        "@keyframes a { from { width: 10px; } to { width: 20px; } }";
    static constexpr std::string_view kKfTail =
        " @keyframes b { from { width: 30px; } to { width: 40px; } }";
    static constexpr std::string_view kBadTail = " div { color: red; }";
    GravityCssStylesheet* kf_sheet = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_stylesheet(
        kKfInit.data(), kKfInit.size(), GRAVITY_CSS_ORIGIN_AUTHOR,
        gravity_default_allocator(), &kf_sheet) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_stylesheet_is_keyframes_only(kf_sheet));
    GRAVITY_TEST_CHECK(gravity_css_stylesheet_try_append_keyframes(
        kf_sheet, kKfTail.data(), kKfTail.size()));
    GRAVITY_TEST_CHECK(!gravity_css_stylesheet_try_append_keyframes(
        kf_sheet, kBadTail.data(), kBadTail.size()));
    gravity_css_stylesheet_destroy(kf_sheet);

    static constexpr std::string_view kMixedCss =
        "@keyframes k { from { opacity: 0; } to { opacity: 1; } } div { color: blue; }";
    GravityCssStylesheet* mixed_sheet = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_stylesheet(
        kMixedCss.data(), kMixedCss.size(), GRAVITY_CSS_ORIGIN_AUTHOR,
        gravity_default_allocator(), &mixed_sheet) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(!gravity_css_stylesheet_is_keyframes_only(mixed_sheet));
    gravity_css_stylesheet_destroy(mixed_sheet);

    static constexpr std::string_view kCss =
        "#cis1 { contain: size; contain-intrinsic-size: 55px 66px; }"
        "#cis2 { contain: size; contain-intrinsic-size: 55px none; }"
        "#cis3 { contain: size; contain-intrinsic-size: auto 42px; }"
        "#cis4 { contain: size; contain-intrinsic-width: 55px; contain-intrinsic-height: 66px; }"
        "#st { width: stretch; }";
    static constexpr std::string_view kHtml =
        "<!DOCTYPE html><body>"
        "<div id='cis1'></div><div id='cis2'></div>"
        "<div id='cis3'></div><div id='cis4'></div><div id='st'></div></body>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GravityCssStylesheet* sheet = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_stylesheet(
        kCss.data(), kCss.size(), GRAVITY_CSS_ORIGIN_AUTHOR,
        gravity_default_allocator(), &sheet) == GRAVITY_OK);
    const GravityCssStylesheet* sheets[1] = {sheet};
    const GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    GravityStyleTree* styles = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles(
        doc, sheets, 1U, &opts, gravity_default_allocator(), &styles) == GRAVITY_OK);

    auto ext_of = [&](const char* sel) -> const GravityComputedStyleExt* {
        const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc);
        return (nid != GRAVITY_NODE_INVALID) ? gravity_css_style_ext_for_node(styles, nid) : nullptr;
    };
    const auto* e1 = ext_of("#cis1");
    GRAVITY_TEST_CHECK(e1 != nullptr);
    GRAVITY_TEST_CHECK(e1->contain_intrinsic_width.unit == GRAVITY_LEN_PX &&
                       std::fabs(e1->contain_intrinsic_width.value - kExpectedCisW) <= kTol);
    GRAVITY_TEST_CHECK(e1->contain_intrinsic_height.unit == GRAVITY_LEN_PX &&
                       std::fabs(e1->contain_intrinsic_height.value - kExpectedCisH) <= kTol);

    const auto* e2 = ext_of("#cis2");
    GRAVITY_TEST_CHECK(e2 != nullptr);
    GRAVITY_TEST_CHECK(e2->contain_intrinsic_width.unit == GRAVITY_LEN_PX &&
                       std::fabs(e2->contain_intrinsic_width.value - kExpectedCisW) <= kTol);
    GRAVITY_TEST_CHECK(e2->contain_intrinsic_height.unit == GRAVITY_LEN_NONE);

    const auto* e3 = ext_of("#cis3");
    GRAVITY_TEST_CHECK(e3 != nullptr);
    GRAVITY_TEST_CHECK(e3->contain_intrinsic_width.unit == GRAVITY_LEN_PX &&
                       std::fabs(e3->contain_intrinsic_width.value - kExpectedCisSingle) <= kTol);
    GRAVITY_TEST_CHECK(e3->contain_intrinsic_height.unit == GRAVITY_LEN_PX &&
                       std::fabs(e3->contain_intrinsic_height.value - kExpectedCisSingle) <= kTol);

    const auto* e4 = ext_of("#cis4");
    GRAVITY_TEST_CHECK(e4 != nullptr);
    GRAVITY_TEST_CHECK(e4->contain_intrinsic_width.unit == GRAVITY_LEN_PX &&
                       std::fabs(e4->contain_intrinsic_width.value - kExpectedCisW) <= kTol);
    GRAVITY_TEST_CHECK(e4->contain_intrinsic_height.unit == GRAVITY_LEN_PX &&
                       std::fabs(e4->contain_intrinsic_height.value - kExpectedCisH) <= kTol);

    const GravityNodeId st_nid = gravity::CssSelector::parse("#st").query_first(doc);
    GRAVITY_TEST_CHECK(st_nid != GRAVITY_NODE_INVALID);
    static constexpr size_t kSerCap = 32768U;
    std::string buf(kSerCap, '\0');
    size_t blen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(
        styles, st_nid, buf.data(), buf.size(), &blen) == GRAVITY_OK);
    buf.resize(blen);
    GRAVITY_TEST_CHECK(buf.find("width: stretch") != std::string::npos);

    gravity_css_style_tree_destroy(styles);
    gravity_css_stylesheet_destroy(sheet);
    gravity_document_destroy(doc);
    return 0;
}

int test_scrollbar_gap_normal_bare_fit_content_and_font_em() {
    static constexpr float kExpectedSbW = 16.0F;
    static constexpr float kExpectedSbH = 16.0F;
    static constexpr float kExpectedObliqueParent = 10.0F;
    static constexpr float kTol = 0.05F;
    static constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<div id='g'></div>"
        "<div id='gap' style='row-gap: normal'></div>"
        "<div id='fp'><div id='fc'></div></div>"
        "</body></html>";
    static constexpr std::string_view kCss =
        "::-webkit-scrollbar { width: 16px; height: 16px; }"
        "#g { display: grid; grid-template-columns: fit-content; }"
        "#gap { row-gap: 18px; }"
        "#fp { font-size: 10px; }"
        "#fc { font-size: 100px; font-style: oblique calc(1em / 1px * 1deg); }";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(doc != nullptr);
    GravityCssStylesheet* sheet = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_stylesheet(
                           kCss.data(), kCss.size(), GRAVITY_CSS_ORIGIN_AUTHOR,
                           gravity_default_allocator(), &sheet) == GRAVITY_OK);
    const GravityCssStylesheet* sheets[1] = {sheet};
    const GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    GravityStyleTree* styles = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles(
                           doc, sheets, 1U, &opts, gravity_default_allocator(), &styles) ==
                       GRAVITY_OK);

    float sb_w = 0.0F;
    float sb_h = 0.0F;
    GRAVITY_TEST_CHECK(gravity_css_style_tree_custom_scrollbar_size(styles, &sb_w, &sb_h));
    GRAVITY_TEST_CHECK(std::fabs(sb_w - kExpectedSbW) <= kTol);
    GRAVITY_TEST_CHECK(std::fabs(sb_h - kExpectedSbH) <= kTol);

    const GravityNodeId g_nid = gravity::CssSelector::parse("#g").query_first(doc);
    GRAVITY_TEST_CHECK(g_nid != GRAVITY_NODE_INVALID);
    size_t col_cnt = 0U;
    GRAVITY_TEST_CHECK(gravity_css_grid_cols_for_node(styles, g_nid, &col_cnt) == nullptr &&
                       col_cnt == 0U);

    const GravityNodeId gap_nid = gravity::CssSelector::parse("#gap").query_first(doc);
    GRAVITY_TEST_CHECK(gap_nid != GRAVITY_NODE_INVALID);
    const GravityComputedStyle* gap_st = gravity_css_style_for_node(styles, gap_nid);
    GRAVITY_TEST_CHECK(gap_st != nullptr && gap_st->row_gap.unit == GRAVITY_LEN_NONE);

    const GravityNodeId fc_nid = gravity::CssSelector::parse("#fc").query_first(doc);
    GRAVITY_TEST_CHECK(fc_nid != GRAVITY_NODE_INVALID);
    const GravityComputedStyleExt* fc_ext = gravity_css_style_ext_for_node(styles, fc_nid);
    GRAVITY_TEST_CHECK(fc_ext != nullptr && fc_ext->has_font_style_oblique_angle);
    GRAVITY_TEST_CHECK(std::fabs(fc_ext->font_style_oblique_deg - kExpectedObliqueParent) <= kTol);

    gravity_css_style_tree_destroy(styles);
    gravity_css_stylesheet_destroy(sheet);
    gravity_document_destroy(doc);
    return 0;
}

int test_clamp_partial_and_grid_lanes_shorthand_properties() {
    constexpr std::string_view kClampMinIn = "clamp(none, 2px, 3em)";
    constexpr std::string_view kClampMinExp = "min(2px, 3em)";
    constexpr std::string_view kClampMaxIn = "clamp(1em, 2px, none)";
    constexpr std::string_view kClampMaxExp = "max(1em, 2px)";
    constexpr std::string_view kClampBothIn = "clamp(clamp(none, 2em, none), 4px, clamp(none, 6em, none))";
    constexpr std::string_view kClampBothExp = "clamp(2em, 4px, 6em)";
    constexpr std::string_view kPropMarginTop = "margin-top";
    constexpr std::string_view kPropPack = "grid-lanes-pack";
    constexpr std::string_view kPropDir = "grid-lanes-direction";
    constexpr std::string_view kPropShorthand = "grid-lanes";
    constexpr size_t kBufCap = 256U;

    auto validate = [&](std::string_view prop, std::string_view val, std::string& out) -> bool {
        char buf[kBufCap]{};
        size_t len = 0U;
        const bool ok = gravity_css_validate_inline_property(
            prop.data(), prop.size(), val.data(), val.size(), buf, sizeof(buf), &len);
        if (ok) out.assign(buf, len);
        return ok;
    };

    std::string out;
    GRAVITY_TEST_CHECK(validate(kPropMarginTop, kClampMinIn, out) && out == kClampMinExp);
    GRAVITY_TEST_CHECK(validate(kPropMarginTop, kClampMaxIn, out) && out == kClampMaxExp);
    GRAVITY_TEST_CHECK(validate(kPropMarginTop, kClampBothIn, out) && out == kClampBothExp);

    GRAVITY_TEST_CHECK(gravity_css_is_supported_property(kPropPack.data(), kPropPack.size()));
    GRAVITY_TEST_CHECK(gravity_css_is_supported_property(kPropDir.data(), kPropDir.size()));
    GRAVITY_TEST_CHECK(gravity_css_is_supported_property(kPropShorthand.data(), kPropShorthand.size()));

    GRAVITY_TEST_CHECK(validate(kPropPack, "normal", out) && out == "normal");
    GRAVITY_TEST_CHECK(validate(kPropPack, "dense", out) && out == "dense");
    GRAVITY_TEST_CHECK(!validate(kPropPack, "invalid", out));

    GRAVITY_TEST_CHECK(validate(kPropDir, "row track-reverse fill-reverse", out) &&
                       out == "row track-reverse fill-reverse");
    GRAVITY_TEST_CHECK(validate(kPropDir, "normal", out) && out == "normal");
    GRAVITY_TEST_CHECK(!validate(kPropDir, "track-reverse", out));

    /* Canonical alias resolution for -webkit-animation-delay and intrinsic auto-repeat minmax(). */
    {
        static constexpr std::string_view kAlias = "-webkit-animation-delay";
        char alias_buf[kBufCap]{};
        size_t alias_len = 0U;
        GRAVITY_TEST_CHECK(gravity_css_canonical_property_name(
            kAlias.data(), kAlias.size(), alias_buf, sizeof(alias_buf), &alias_len));
        GRAVITY_TEST_CHECK(std::string_view(alias_buf, alias_len) == "animation-delay");
        static constexpr std::string_view kIntrRep = "repeat(auto-fill, minmax(auto, min-content))";
        GRAVITY_TEST_CHECK(gravity_css_supports_property_value(
            "grid-template-columns", 21U, kIntrRep.data(), kIntrRep.size()));
    }

    constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<div id='gl' style='display:grid-lanes;grid-lanes-direction:row track-reverse fill-reverse;"
        "grid-lanes-pack:dense;grid-template-rows:50px 50px'></div>"
        "</body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());
    const GravityNodeId nid = gravity::CssSelector::parse("#gl").query_first(doc);
    GRAVITY_TEST_CHECK(nid != GRAVITY_NODE_INVALID);
    const uint8_t dir_bits = gravity_css_grid_lanes_direction(styles.handle(), nid);
    GRAVITY_TEST_CHECK((dir_bits & GRAVITY_GRID_LANES_DIR_AXIS_MASK) == GRAVITY_GRID_LANES_DIR_ROW);
    GRAVITY_TEST_CHECK((dir_bits & GRAVITY_GRID_LANES_DIR_FILL_REVERSE) != 0U);
    GRAVITY_TEST_CHECK((dir_bits & GRAVITY_GRID_LANES_DIR_TRACK_REVERSE) != 0U);

    gravity_document_destroy(doc);
    return 0;
}

int test_object_position_values5_specified_and_computed() {
    static constexpr size_t kBufCap = 256U;
    static constexpr size_t kSerCap = 32768U;
    static constexpr std::string_view kProp = "object-position";

    auto validate = [&](std::string_view val, std::string& out) -> bool {
        char buf[kBufCap]{};
        size_t len = 0U;
        const bool ok = gravity_css_validate_inline_property(
            kProp.data(), kProp.size(), val.data(), val.size(), buf, sizeof(buf), &len);
        if (ok) out.assign(buf, len);
        return ok;
    };

    std::string out;
    GRAVITY_TEST_CHECK(validate("10%", out) && out == "10% center");
    GRAVITY_TEST_CHECK(validate("right 40%", out) && out == "right 40%");
    GRAVITY_TEST_CHECK(validate("x-start 10px", out) && out == "x-start 10px");
    GRAVITY_TEST_CHECK(validate("center left", out) && out == "left center");
    GRAVITY_TEST_CHECK(validate("bottom 10% right 20%", out) && out == "right 20% bottom 10%");
    GRAVITY_TEST_CHECK(validate("y-end 20% left 10px", out) && out == "left 10px y-end 20%");
    GRAVITY_TEST_CHECK(!validate("left right", out));
    GRAVITY_TEST_CHECK(!validate("top 10px bottom 20px", out));
    GRAVITY_TEST_CHECK(!validate("center 10px left", out));
    GRAVITY_TEST_CHECK(!validate("center left 1px", out));
    GRAVITY_TEST_CHECK(!validate("right 3% center", out));
    GRAVITY_TEST_CHECK(!validate("left 4px top", out));
    GRAVITY_TEST_CHECK(!validate("bottom right 8%", out));

    static constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<div id='p1' style='object-position: right 30% top 60px'></div>"
        "<div id='p2' style='object-position: right 20px bottom 10px'></div>"
        "<div id='p3' style='object-position: x-end 10px top 20px'></div>"
        "<div id='p4' style='object-position: left 10px y-end 20%'></div>"
        "<div style='writing-mode: horizontal-tb; direction: rtl'>"
        "  <div id='rtl_xs' style='object-position: x-start'></div>"
        "  <div id='rtl_xe' style='object-position: x-end'></div>"
        "</div>"
        "<div style='writing-mode: vertical-rl; direction: rtl'>"
        "  <div id='vrl_ys' style='object-position: y-start'></div>"
        "  <div id='vrl_ye' style='object-position: y-end'></div>"
        "</div>"
        "<div style='writing-mode: sideways-lr; direction: ltr'>"
        "  <div id='slr_ys' style='object-position: y-start'></div>"
        "</div>"
        "<div style='writing-mode: sideways-lr; direction: rtl'>"
        "  <div id='slr_rtl_ys' style='object-position: y-start'></div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());

    auto prop_of = [&](const char* sel) -> std::string {
        const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc);
        if (nid == GRAVITY_NODE_INVALID) return {};
        std::string buf(kSerCap, '\0');
        size_t len = 0U;
        if (gravity_css_serialize_node_computed_style(styles.handle(), nid, buf.data(), buf.size(), &len) != GRAVITY_OK) {
            return {};
        }
        buf.resize(len);
        const std::string needle = "object-position: ";
        const size_t pos = buf.find(needle);
        if (pos == std::string::npos) return {};
        const size_t vs = pos + needle.size();
        const size_t ve = buf.find(';', vs);
        return (ve == std::string::npos) ? buf.substr(vs) : buf.substr(vs, ve - vs);
    };

    GRAVITY_TEST_CHECK(prop_of("#p1") == "70% 60px");
    GRAVITY_TEST_CHECK(prop_of("#p2") == "calc(100% - 20px) calc(100% - 10px)");
    GRAVITY_TEST_CHECK(prop_of("#p3") == "calc(100% - 10px) 20px");
    GRAVITY_TEST_CHECK(prop_of("#p4") == "10px 80%");
    GRAVITY_TEST_CHECK(prop_of("#rtl_xs") == "100% 50%");
    GRAVITY_TEST_CHECK(prop_of("#rtl_xe") == "0% 50%");
    GRAVITY_TEST_CHECK(prop_of("#vrl_ys") == "50% 100%");
    GRAVITY_TEST_CHECK(prop_of("#vrl_ye") == "50% 0%");
    GRAVITY_TEST_CHECK(prop_of("#slr_ys") == "50% 100%");
    GRAVITY_TEST_CHECK(prop_of("#slr_rtl_ys") == "50% 0%");

    gravity_document_destroy(doc);

    /* Root overflow if() referencing a viewport-relative custom property breaks the scrollbar cycle. */
    static constexpr std::string_view kVpCycleHtml =
        "<!doctype html><html><head><style>"
        "@property --vw-tracker { syntax: '<length>'; initial-value: 0px; inherits: false; }"
        ":root { --vw-tracker: 100vw; overflow: if(style(--vw-tracker = 100px): scroll; else: hidden;); }"
        "</style></head><body></body></html>";
    GravityDocument* vp_doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kVpCycleHtml.data(), kVpCycleHtml.size(), nullptr, &vp_doc) == GRAVITY_OK);
    auto vp_styles = gravity::StyleTree::resolve_document(vp_doc);
    GRAVITY_TEST_CHECK(vp_styles.valid());
    const GravityNodeId vp_root = gravity::CssSelector::parse(":root").query_first(vp_doc);
    GRAVITY_TEST_CHECK(vp_root != GRAVITY_NODE_INVALID);
    const GravityComputedStyle* vp_st = gravity_css_style_for_node(vp_styles.handle(), vp_root);
    GRAVITY_TEST_CHECK(vp_st != nullptr &&
                       vp_st->overflow_x == GRAVITY_OVERFLOW_VISIBLE &&
                       vp_st->overflow_y == GRAVITY_OVERFLOW_VISIBLE);
    gravity_document_destroy(vp_doc);
    return 0;
}

int test_calc_mix_and_random_validation_and_if_scoping() {
    auto validate_prop = [](std::string_view prop, std::string_view val, std::string& out_c) -> bool {
        char buf[512] = {};
        size_t len = 0U;
        if (!gravity_css_validate_inline_property(prop.data(), prop.size(), val.data(), val.size(),
                                                  buf, sizeof(buf), &len)) {
            return false;
        }
        out_c.assign(buf, len);
        return true;
    };

    std::string c;
    /* calc-mix() specified serialization & weight validation */
    GRAVITY_TEST_CHECK(validate_prop("scale", "calc-mix(1 100%)", c) && c == "calc(1)");
    GRAVITY_TEST_CHECK(validate_prop("scale", "calc-mix(1 50%, 3 50%)", c) && c == "calc(2)");
    GRAVITY_TEST_CHECK(validate_prop("scale", "calc-mix(1, 3, 5 50%)", c) && c == "calc(3.5)");
    GRAVITY_TEST_CHECK(validate_prop("scale", "calc-mix(1 75%, 3 75%, 5, 7)", c) && c == "calc(2)");
    GRAVITY_TEST_CHECK(validate_prop("scale", "calc-mix(1 25%, 3 25%)", c) && c == "calc(1)");
    GRAVITY_TEST_CHECK(validate_prop("text-indent", "calc-mix(1% 0%, 3px 0%)", c) && c == "calc(0%)");
    GRAVITY_TEST_CHECK(validate_prop("text-indent", "calc-mix(1px 0%, 3% 0%)", c) && c == "calc(0px)");
    GRAVITY_TEST_CHECK(validate_prop("text-indent", "calc-mix(10px 75%, 3em 75%)", c) &&
                       c == "calc-mix(10px 50%, 3em 50%)");
    GRAVITY_TEST_CHECK(!validate_prop("scale", "calc-mix(1 150%, 3)", c));
    GRAVITY_TEST_CHECK(!validate_prop("scale", "calc-mix(1 -50%, 3)", c));

    /* random() parse-time validation & canonicalization */
    GRAVITY_TEST_CHECK(validate_prop("width", "random(0px, 100px)", c) &&
                       c == "random(element-scoped ua-width-1, 0px, 100px)");
    GRAVITY_TEST_CHECK(validate_prop("width", "random(fixed 0.5, 0px, 100px)", c) && c == "calc(50px)");
    GRAVITY_TEST_CHECK(validate_prop("width", "random(fixed 0.5, 0px, 100px, 3px)", c) && c == "calc(51px)");
    GRAVITY_TEST_CHECK(validate_prop("width", "random(fixed calc(2 / 4), 0%, 100%)", c) &&
                       c == "random(fixed calc(0.5), 0%, 100%)");
    GRAVITY_TEST_CHECK(validate_prop("font-size", "random(property-scoped, 0px, 100px)", c) &&
                       c == "random(ua-font-size, 0px, 100px)");
    GRAVITY_TEST_CHECK(validate_prop("width", "random(property-index-scoped element-scoped, 0px, 100px)", c) &&
                       c == "random(element-scoped ua-width-1, 0px, 100px)");
    GRAVITY_TEST_CHECK(validate_prop("width", "random(--\\{ element-scoped, 0px, 100px, 3px)", c) &&
                       c == "random(--\\{ element-scoped, 0px, 100px, 3px)");
    GRAVITY_TEST_CHECK(validate_prop("rotate", "random(25deg, 1turn)", c) &&
                       c == "random(element-scoped ua-rotate-1, 25deg, 360deg)");
    GRAVITY_TEST_CHECK(validate_prop("transition-delay", "random(25ms, 50s)", c) &&
                       c == "random(element-scoped ua-transition-delay-1, 0.025s, 50s)");
    GRAVITY_TEST_CHECK(validate_prop("math-depth", "add(random(--foo, 0, 3))", c) &&
                       c == "add(random(--foo, 0, 3))");
    GRAVITY_TEST_CHECK(!validate_prop("width", "random()", c));
    GRAVITY_TEST_CHECK(!validate_prop("width", "random(10deg, 20deg)", c));
    GRAVITY_TEST_CHECK(!validate_prop("width", "random(fixed -1, 1px, 2px)", c));
    GRAVITY_TEST_CHECK(!validate_prop("width", "random(fixed 0.5px, 1px, 2px)", c));
    GRAVITY_TEST_CHECK(!validate_prop("width", "random(property-scoped ua-width-1, 1px, 2px)", c));
    GRAVITY_TEST_CHECK(!validate_prop("width", "random(property-scoped property-index-scoped, 1px, 2px)", c));
    GRAVITY_TEST_CHECK(!validate_prop("width", "random(--foo element-scoped element-scoped, 1px, 2px)", c));

    /* random() inside if(style(...)) propagates RandomEvalContext cleanly */
    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "#a { --p: if(style(random(property-scoped, 0, 1) = random(property-scoped, 0, 1)): yes; else: no;); }"
        "</style></head><body><div id='a'></div></body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    const GravityNodeId na = gravity::CssSelector::parse("#a").query_first(doc);
    std::string buf(8192U, '\0');
    size_t len = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st.handle(), na, buf.data(), buf.size(), &len) == GRAVITY_OK);
    buf.resize(len);
    GRAVITY_TEST_CHECK(buf.find("--p: yes") != std::string::npos);
    gravity_document_destroy(doc);

    /* random() non-finite propagation (NaN / +/-infinity) per CSS Values 5 */
    static constexpr std::string_view kNonFiniteHtml =
        "<!doctype html><html><head><style>"
        "#n1 { scale: random(NaN, 100); }"
        "#n2 { scale: random(10, NaN); }"
        "#n3 { scale: random(10, 100, NaN); }"
        "#i1 { scale: random(infinity, 100); }"
        "#i2 { scale: random(10, infinity); }"
        "#i3 { scale: random(10, 100, infinity); }"
        "</style></head><body>"
        "<div id='n1'></div><div id='n2'></div><div id='n3'></div>"
        "<div id='i1'></div><div id='i2'></div><div id='i3'></div>"
        "</body></html>";
    GravityDocument* nf_doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kNonFiniteHtml.data(), kNonFiniteHtml.size(), nullptr, &nf_doc) == GRAVITY_OK);
    auto nf_st = gravity::StyleTree::resolve_document(nf_doc);
    GRAVITY_TEST_CHECK(nf_st.valid());
    auto scale_of = [&](const char* sel) -> std::string {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(nf_doc);
        if (n == GRAVITY_NODE_INVALID) return {};
        std::string sbuf(8192U, '\0');
        size_t slen = 0U;
        if (gravity_css_serialize_node_computed_style(nf_st.handle(), n, sbuf.data(), sbuf.size(), &slen) != GRAVITY_OK) {
            return {};
        }
        sbuf.resize(slen);
        const std::string key = "scale: ";
        const size_t pos = sbuf.find(key);
        if (pos == std::string::npos) return {};
        const size_t ve = sbuf.find(';', pos + key.size());
        return (ve == std::string::npos) ? sbuf.substr(pos + key.size())
                                         : sbuf.substr(pos + key.size(), ve - (pos + key.size()));
    };
    GRAVITY_TEST_CHECK(scale_of("#n1") == "0");
    GRAVITY_TEST_CHECK(scale_of("#n2") == "0");
    GRAVITY_TEST_CHECK(scale_of("#n3") == "0");
    GRAVITY_TEST_CHECK(std::strtod(scale_of("#i1").c_str(), nullptr) >= 1e6);
    GRAVITY_TEST_CHECK(scale_of("#i2") == "0");
    GRAVITY_TEST_CHECK(scale_of("#i3") == "10");
    gravity_document_destroy(nf_doc);
    return 0;
}

int test_custom_function_random_scoping_rules() {
    static constexpr size_t kStyleBufCap = 8192U;
    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "@property --num1 { syntax: '<number>'; inherits: true; initial-value: 0; }"
        "@property --num2 { syntax: '<number>'; inherits: true; initial-value: 0; }"
        "@property --nums { syntax: '<number>+'; inherits: true; initial-value: 0; }"
        "@function --ut_f() { result: random(property-index-scoped, 1, 1e9); }"
        "@function --ut_g() { result: random(property-index-scoped, 1, 1e9); }"
        "@function --ty_f() returns <number> { result: random(property-index-scoped, 1, 1e9); }"
        "@function --ty_g() returns <number> { result: random(property-index-scoped, 1, 1e9); }"
        "@function --es_f() returns <number> { result: random(element-scoped, 1, 1e9); }"
        "@function --loc_f() returns <number>+ {"
        "  --x: random(property-index-scoped, 1, 1e9);"
        "  result: var(--x) var(--x);"
        "}"
        "@function --tp_f(--x <number>) {"
        "  --x: random(property-index-scoped, 1, 1e9);"
        "  result: var(--x);"
        "}"
        "#e1 { --num1: --ut_f(); --num2: --ut_f(); }"
        "#e2 { --num1: --ut_g(); }"
        "#t1 { --num1: --ty_f(); --num2: --ty_f(); }"
        "#t2 { --num1: --ty_g(); }"
        "#s1 { --nums: --es_f() --es_f(); }"
        "#l1 { --nums: --loc_f(); }"
        "#p1 { --num1: --tp_f(0); --num2: --tp_f(0); }"
        "#p2 { --num1: --tp_f(0); }"
        "</style></head><body>"
        "<div id='e1'></div><div id='e2'></div>"
        "<div id='t1'></div><div id='t2'></div>"
        "<div id='s1'></div><div id='l1'></div>"
        "<div id='p1'></div><div id='p2'></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());

    auto prop_of = [&](const char* sel, const char* prop) -> std::string {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n == GRAVITY_NODE_INVALID) return {};
        std::string buf(kStyleBufCap, '\0');
        size_t len = 0U;
        if (gravity_css_serialize_node_computed_style(st.handle(), n, buf.data(), buf.size(), &len) != GRAVITY_OK) {
            return {};
        }
        buf.resize(len);
        const std::string key = std::string(prop) + ": ";
        const size_t pos = buf.find(key);
        if (pos == std::string::npos) return {};
        const size_t ve = buf.find(';', pos + key.size());
        return (ve == std::string::npos) ? buf.substr(pos + key.size())
                                         : buf.substr(pos + key.size(), ve - (pos + key.size()));
    };
    auto split_pair = [](const std::string& v) -> std::pair<std::string, std::string> {
        const size_t sp = v.find(' ');
        if (sp == std::string::npos) return {v, {}};
        return {v.substr(0U, sp), v.substr(sp + 1U)};
    };

    /* Untyped result: deferred to caller property/index (equal across elements & f/g, distinct across props) */
    const std::string e1_n1 = prop_of("#e1", "--num1");
    const std::string e1_n2 = prop_of("#e1", "--num2");
    const std::string e2_n1 = prop_of("#e2", "--num1");
    GRAVITY_TEST_CHECK(!e1_n1.empty() && e1_n1 == e2_n1);
    GRAVITY_TEST_CHECK(!e1_n2.empty() && e1_n1 != e1_n2);

    /* Typed result: bound to fn:result (equal across props, distinct across functions) */
    const std::string t1_n1 = prop_of("#t1", "--num1");
    const std::string t1_n2 = prop_of("#t1", "--num2");
    const std::string t2_n1 = prop_of("#t2", "--num1");
    GRAVITY_TEST_CHECK(!t1_n1.empty() && t1_n1 == t1_n2);
    GRAVITY_TEST_CHECK(!t2_n1.empty() && t1_n1 != t2_n1);

    /* Typed result with element-scoped: distinct per invocation (hypothetical element) */
    const auto [s1_a, s1_b] = split_pair(prop_of("#s1", "--nums"));
    GRAVITY_TEST_CHECK(!s1_a.empty() && !s1_b.empty() && s1_a != s1_b);

    /* Untyped local substituted twice into typed result: distinct index values */
    const auto [l1_a, l1_b] = split_pair(prop_of("#l1", "--nums"));
    GRAVITY_TEST_CHECK(!l1_a.empty() && !l1_b.empty() && l1_a != l1_b);

    /* Typed parameter overridden in body: bound to fn:--x */
    const std::string p1_n1 = prop_of("#p1", "--num1");
    const std::string p1_n2 = prop_of("#p1", "--num2");
    const std::string p2_n1 = prop_of("#p2", "--num1");
    GRAVITY_TEST_CHECK(!p1_n1.empty() && p1_n1 == p1_n2 && p1_n1 == p2_n1);

    gravity_document_destroy(doc);
    return 0;
}

int test_random_computed_fixed_pct_and_ua_early() {
    static constexpr size_t kStyleBufCap = 8192U;
    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "@property --transform-function { syntax: '<transform-function>'; inherits: true; initial-value: translate(3%); }"
        "#w { width: random(fixed random(1, 2), 10px, 100px); }"
        "#tr { translate: random(10%, 100%); flex-basis: random(10%, 30%); text-indent: random(10%, 30%); border-top-left-radius: random(10%, 30%); }"
        "#tf { --transform-function: translate(random(30%, 10%)); }"
        "#bg { background-image: radial-gradient(at 30% random(33%, 1%), silver random(30%, 10%, 1%), gold random(70%, 10%, 1%)); }"
        "#cm { color: color-mix(in srgb, rgb(random(30, 10) 0 0), rgb(random(21, 10) 0 0)); }"
        "#cm2 { color: color(srgb 0.1 0 0); }"
        "#al { background-color: rgb(225, 215, 0, random(30%, 10%)); }"
        "#ua { width: random(--foo ua-height-1, 1px, 300000px); height: random(--foo property-index-scoped, 1px, 300000px); }"
        "#uv { --unreg: random(1px, 300000px); margin: var(--unreg) var(--unreg); }"
        "</style></head><body>"
        "<div id='w'></div><div id='tr'></div><div id='tf'></div><div id='bg'></div>"
        "<div id='cm'></div><div id='cm2'></div><div id='al'></div><div id='ua'></div><div id='uv'></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());

    auto prop_of = [&](const char* sel, const char* prop) -> std::string {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n == GRAVITY_NODE_INVALID) return {};
        std::string buf(kStyleBufCap, '\0');
        size_t len = 0U;
        if (gravity_css_serialize_node_computed_style(st.handle(), n, buf.data(), buf.size(), &len) != GRAVITY_OK) {
            return {};
        }
        buf.resize(len);
        const std::string key = std::string(prop) + ": ";
        size_t pos = std::string::npos;
        if (buf.starts_with(key)) {
            pos = 0U;
        } else {
            const std::string pkey = "; " + key;
            const size_t found = buf.find(pkey);
            if (found != std::string::npos) pos = found + 2U;
        }
        if (pos == std::string::npos) return {};
        const size_t ve = buf.find(';', pos + key.size());
        return (ve == std::string::npos) ? buf.substr(pos + key.size())
                                         : buf.substr(pos + key.size(), ve - (pos + key.size()));
    };

    const std::string w_val = prop_of("#w", "width");
    const std::string bg_val = prop_of("#bg", "background-image");
    GRAVITY_TEST_CHECK(!w_val.empty() && w_val != "auto" && w_val != "100px");
    GRAVITY_TEST_CHECK(prop_of("#tr", "translate").find("random(fixed ") != std::string::npos);
    GRAVITY_TEST_CHECK(prop_of("#tr", "flex-basis").find("random(fixed ") != std::string::npos);
    GRAVITY_TEST_CHECK(prop_of("#tr", "text-indent").find("random(fixed ") != std::string::npos);
    GRAVITY_TEST_CHECK(prop_of("#tr", "border-top-left-radius").find("random(fixed ") != std::string::npos);
    GRAVITY_TEST_CHECK(prop_of("#tf", "--transform-function").find("translate(random(fixed ") != std::string::npos);
    GRAVITY_TEST_CHECK(bg_val.find("rgb(192, 192, 192)") != std::string::npos);
    GRAVITY_TEST_CHECK(bg_val.find("rgb(255, 215, 0)") != std::string::npos);
    GRAVITY_TEST_CHECK(prop_of("#cm", "color") == "color(srgb 0.1 0 0)");
    GRAVITY_TEST_CHECK(prop_of("#cm2", "color") == "color(srgb 0.1 0 0)");
    GRAVITY_TEST_CHECK(prop_of("#al", "background-color") == "rgba(225, 215, 0, 0.3)");
    GRAVITY_TEST_CHECK(prop_of("#ua", "width") == prop_of("#ua", "height"));
    GRAVITY_TEST_CHECK(prop_of("#uv", "margin-top") != prop_of("#uv", "margin-left"));

    gravity_document_destroy(doc);
    return 0;
}

int test_user_valid_invalid_modal_fullscreen_and_interaction_states() {
    constexpr uint32_t kVpW = 640U;
    constexpr uint32_t kVpH = 480U;
    constexpr size_t kSerBufCap = 32768U;

    const std::string html =
        "<!doctype html><html><head><meta charset='utf-8'><style>"
        "#wc_def { color: black; }"
        "#wc_set { will-change: text-decoration; scroll-snap-type: y mandatory; }"
        "</style></head><body>"
        "<form id='fm'><fieldset id='fs'>"
        "<input id='em_bad' type='email' value='nope'>"
        "<input id='em_ok' type='email' value='a@b.com'>"
        "</fieldset></form>"
        "<dialog id='dlg'></dialog>"
        "<div id='pop' popover='auto'></div>"
        "<div id='fse'></div>"
        "<select id='sel'><option>1</option></select>"
        "<div id='wc_def'></div><div id='wc_set'></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kVpW;
    cfg.viewport_height = kVpH;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);

    GravityDocument* doc = gravity_page_document_mut(page);
    const GravityNodeId fm = gravity::CssSelector::parse("#fm").query_first(doc);
    const GravityNodeId fs = gravity::CssSelector::parse("#fs").query_first(doc);
    const GravityNodeId em_bad = gravity::CssSelector::parse("#em_bad").query_first(doc);
    const GravityNodeId em_ok = gravity::CssSelector::parse("#em_ok").query_first(doc);
    const GravityNodeId dlg = gravity::CssSelector::parse("#dlg").query_first(doc);
    const GravityNodeId pop = gravity::CssSelector::parse("#pop").query_first(doc);
    const GravityNodeId fse = gravity::CssSelector::parse("#fse").query_first(doc);
    const GravityNodeId sel = gravity::CssSelector::parse("#sel").query_first(doc);
    const GravityNodeId wc_def = gravity::CssSelector::parse("#wc_def").query_first(doc);
    const GravityNodeId wc_set = gravity::CssSelector::parse("#wc_set").query_first(doc);

    auto matches_with = [&](const char* sel_txt, GravityNodeId node,
                            const GravityNodeInteractionState* states, size_t count) -> bool {
        GravityCssSelectorList* sl = nullptr;
        if (gravity_css_parse_selector(sel_txt, std::strlen(sel_txt), nullptr, &sl) != GRAVITY_OK ||
            sl == nullptr) {
            return false;
        }
        const bool hit = gravity_css_selector_matches_with_states(sl, doc, node, node, states, count);
        gravity_css_selector_destroy(sl);
        return hit;
    };

    /* Without GRAVITY_STATE_USER_INTERACTED, :user-valid/:user-invalid must not match */
    GRAVITY_TEST_CHECK(!matches_with(":user-invalid", em_bad, nullptr, 0U));
    GRAVITY_TEST_CHECK(!matches_with(":user-valid", em_ok, nullptr, 0U));

    const GravityNodeInteractionState st_bad{em_bad, GRAVITY_STATE_USER_INTERACTED};
    const GravityNodeInteractionState st_ok{em_ok, GRAVITY_STATE_USER_INTERACTED};
    const GravityNodeInteractionState st_fm{fm, GRAVITY_STATE_USER_INTERACTED};
    const GravityNodeInteractionState st_fs{fs, GRAVITY_STATE_USER_INTERACTED};
    GRAVITY_TEST_CHECK(matches_with(":user-invalid", em_bad, &st_bad, 1U));
    GRAVITY_TEST_CHECK(!matches_with(":user-valid", em_bad, &st_bad, 1U));
    GRAVITY_TEST_CHECK(matches_with(":user-valid", em_ok, &st_ok, 1U));
    GRAVITY_TEST_CHECK(!matches_with(":user-invalid", em_ok, &st_ok, 1U));
    /* form and fieldset must never match :user-valid/:user-invalid */
    GRAVITY_TEST_CHECK(!matches_with(":user-valid", fm, &st_fm, 1U));
    GRAVITY_TEST_CHECK(!matches_with(":user-invalid", fm, &st_fm, 1U));
    GRAVITY_TEST_CHECK(!matches_with(":user-valid", fs, &st_fs, 1U));
    GRAVITY_TEST_CHECK(!matches_with(":user-invalid", fs, &st_fs, 1U));

    /* Live :hover / :active / :focus-visible state matching */
    const GravityNodeInteractionState st_hov{fse, GRAVITY_STATE_HOVER | GRAVITY_STATE_ACTIVE};
    GRAVITY_TEST_CHECK(matches_with(":hover:active", fse, &st_hov, 1U));
    GRAVITY_TEST_CHECK(!matches_with(":focus-visible", fse, &st_hov, 1U));

    /* :modal, :fullscreen, and select:open */
    gravity_dom_set_top_layer(doc, dlg, true);
    gravity_dom_set_top_layer(doc, fse, true);
    gravity_dom_set_top_layer(doc, pop, true);
    gravity_dom_set_popover_open(doc, pop, true);
    gravity_dom_set_popover_open(doc, sel, true);
    GRAVITY_TEST_CHECK(matches_with(":modal", dlg, nullptr, 0U));
    GRAVITY_TEST_CHECK(!matches_with(":fullscreen", dlg, nullptr, 0U));
    GRAVITY_TEST_CHECK(matches_with(":modal", fse, nullptr, 0U));
    GRAVITY_TEST_CHECK(matches_with(":fullscreen", fse, nullptr, 0U));
    GRAVITY_TEST_CHECK(!matches_with(":modal", pop, nullptr, 0U));
    GRAVITY_TEST_CHECK(!matches_with(":fullscreen", pop, nullptr, 0U));
    GRAVITY_TEST_CHECK(matches_with(":open", sel, nullptr, 0U));

    /* will-change default 'auto' and declared property serialization */
    std::string buf(kSerBufCap, '\0');
    size_t slen = 0U;
    const GravityStyleTree* st = gravity_page_styles(page);
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, wc_def, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("will-change: auto;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("scroll-snap-type: none;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st, wc_set, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("will-change: text-decoration;") != std::string_view::npos);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("scroll-snap-type: y mandatory;") != std::string_view::npos);

    gravity_page_destroy(page);
    return 0;
}

int test_transform_origin_individual_compose_and_zoom() {
    static constexpr std::string_view kHtml =
        "<!doctype html><html><body style='margin:0'>"
        "<div id='org' style='transform-origin:right top;transform:scale(2)'></div>"
        "<div id='calc_org' style='transform-origin:calc(50px + 50%) calc(100% - 30px);transform:rotate(15deg)'></div>"
        "<div id='ind' style='translate:10px 20px;scale:2 3;transform:translate(5px,0px)'></div>"
        "<div style='zoom:2'><div id='zm' style='transform:translate(5px,7px)'></div></div>"
        "</body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());

    const GravityNodeId org = gravity::CssSelector::parse("#org").query_first(doc);
    const GravityComputedStyleExt* oext = gravity_css_style_ext_for_node(styles.handle(), org);
    GRAVITY_TEST_CHECK(oext != nullptr && oext->has_transform_origin);
    GRAVITY_TEST_CHECK(std::fabs(oext->transform_origin_x_px) < 1e-4F && std::fabs(oext->transform_origin_x_pct - 1.0F) < 1e-4F);
    GRAVITY_TEST_CHECK(std::fabs(oext->transform_origin_y_px) < 1e-4F && std::fabs(oext->transform_origin_y_pct) < 1e-4F);

    const GravityNodeId corg = gravity::CssSelector::parse("#calc_org").query_first(doc);
    const GravityComputedStyleExt* cext = gravity_css_style_ext_for_node(styles.handle(), corg);
    GRAVITY_TEST_CHECK(cext != nullptr && cext->has_transform_origin);
    GRAVITY_TEST_CHECK(std::fabs(cext->transform_origin_x_px - 50.0F) < 1e-4F && std::fabs(cext->transform_origin_x_pct - 0.5F) < 1e-4F);
    GRAVITY_TEST_CHECK(std::fabs(cext->transform_origin_y_px + 30.0F) < 1e-4F && std::fabs(cext->transform_origin_y_pct - 1.0F) < 1e-4F);

    const GravityNodeId ind = gravity::CssSelector::parse("#ind").query_first(doc);
    const GravityComputedStyle* ist = gravity_css_style_for_node(styles.handle(), ind);
    GRAVITY_TEST_CHECK(ist != nullptr && ist->transform.has_transform);
    /* T(10,20) * S(2,3) * T(5,0) => scale(2,3), translate(10 + 2*5, 20) = (20, 20) */
    GRAVITY_TEST_CHECK(std::fabs(ist->transform.a - 2.0F) < 1e-4F);
    GRAVITY_TEST_CHECK(std::fabs(ist->transform.d - 3.0F) < 1e-4F);
    GRAVITY_TEST_CHECK(std::fabs(ist->transform.tx - 20.0F) < 1e-4F);
    GRAVITY_TEST_CHECK(std::fabs(ist->transform.ty - 20.0F) < 1e-4F);

    const GravityNodeId zm = gravity::CssSelector::parse("#zm").query_first(doc);
    const GravityComputedStyle* zst = gravity_css_style_for_node(styles.handle(), zm);
    GRAVITY_TEST_CHECK(zst != nullptr && zst->transform.has_transform);
    GRAVITY_TEST_CHECK(std::fabs(zst->transform.tx - 10.0F) < 1e-4F);
    GRAVITY_TEST_CHECK(std::fabs(zst->transform.ty - 14.0F) < 1e-4F);

    gravity_document_destroy(doc);
    return 0;
}

int test_matrix_zoom_scale_and_no_double_translate_zoom() {
    static constexpr std::string_view kHtml =
        "<!doctype html><html><body style='margin:0'>"
        "<div style='zoom:2'>"
        "<div id='mat' style='transform:matrix(1, 0, 0, 1, 5, 7.5)'></div>"
        "<div id='tr' style='zoom:2;transform:translate(3px, 4px)'></div>"
        "</div>"
        "</body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());

    const GravityNodeId mat = gravity::CssSelector::parse("#mat").query_first(doc);
    const GravityComputedStyle* mst = gravity_css_style_for_node(styles.handle(), mat);
    GRAVITY_TEST_CHECK(mst != nullptr && mst->transform.has_transform);
    GRAVITY_TEST_CHECK(std::fabs(mst->transform.tx - 10.0F) < 1e-4F);
    GRAVITY_TEST_CHECK(std::fabs(mst->transform.ty - 15.0F) < 1e-4F);

    /* Nested zoom: 2 * 2 = 4; translate(3px, 4px) must scale once to (12, 16), never (24, 32). */
    const GravityNodeId tr = gravity::CssSelector::parse("#tr").query_first(doc);
    const GravityComputedStyle* tst = gravity_css_style_for_node(styles.handle(), tr);
    GRAVITY_TEST_CHECK(tst != nullptr && tst->transform.has_transform);
    GRAVITY_TEST_CHECK(std::fabs(tst->transform.tx - 12.0F) < 1e-4F);
    GRAVITY_TEST_CHECK(std::fabs(tst->transform.ty - 16.0F) < 1e-4F);

    gravity_document_destroy(doc);
    return 0;
}

int test_anchor_gradient_cim_and_css_color45() {
    auto validate = [](std::string_view p, std::string_view v, std::string& out_s) -> bool {
        char buf[512]{};
        size_t n = 0U;
        if (!gravity_css_validate_inline_property(
                p.data(), p.size(), v.data(), v.size(), buf, sizeof(buf), &n)) {
            return false;
        }
        out_s.assign(buf, n);
        return true;
    };
    std::string canon;

    /* Wave A1: CSS Anchor Positioning 1 parsing + rejection */
    GRAVITY_TEST_CHECK(validate("width", "anchor-size(--a width, 10px)", canon));
    GRAVITY_TEST_CHECK(canon == "anchor-size(--a width, 10px)");

    GRAVITY_TEST_CHECK(validate("left", "anchor(top --a, 0)", canon));
    GRAVITY_TEST_CHECK(canon == "anchor(--a top, 0px)");

    GRAVITY_TEST_CHECK(!validate("width", "anchor-size(, 10px)", canon));
    GRAVITY_TEST_CHECK(!validate("font-size", "anchor(--foo top)", canon));
    GRAVITY_TEST_CHECK(!validate("font-size", "anchor-size(--foo width)", canon));

    GRAVITY_TEST_CHECK(validate("margin-block-start", "anchor-size(--box block)", canon));
    GRAVITY_TEST_CHECK(validate("position-area", "top left", canon));
    GRAVITY_TEST_CHECK(canon == "left top");

    /* Wave A2: CSS Images 4 gradient interpolation methods */
    GRAVITY_TEST_CHECK(validate("background-image", "linear-gradient(in srgb 30deg, red, 50%, blue)", canon));
    GRAVITY_TEST_CHECK(canon == "linear-gradient(30deg, red, 50%, blue)");

    GRAVITY_TEST_CHECK(validate("background-image", "linear-gradient(in oklab 30deg, color(srgb 1 0 0), blue)", canon));
    GRAVITY_TEST_CHECK(canon == "linear-gradient(30deg, color(srgb 1 0 0), blue)");

    GRAVITY_TEST_CHECK(validate("background-image", "radial-gradient(in xyz ellipse 50% 40em, red, blue)", canon));
    GRAVITY_TEST_CHECK(canon == "radial-gradient(50% 40em in xyz-d65, red, blue)");

    GRAVITY_TEST_CHECK(validate("background-image", "conic-gradient(in oklch shorter hue from 30deg, red, blue)", canon));
    GRAVITY_TEST_CHECK(canon == "conic-gradient(from 30deg in oklch, red, blue)");

    GRAVITY_TEST_CHECK(!validate("background-image", "linear-gradient(45deg in, black, transparent)", canon));
    GRAVITY_TEST_CHECK(!validate("background-image", "linear-gradient(in 45deg, black, transparent)", canon));
    GRAVITY_TEST_CHECK(!validate("background-image", "linear-gradient(90deg in hsl longer, black, transparent)", canon));

    /* Wave B & C: CSS Color 4/5 + position-area computed style */
    GRAVITY_TEST_CHECK(validate("color", "color(srgb 1.5 -0.5 0.5 / 0.5)", canon));
    GRAVITY_TEST_CHECK(canon == "color(srgb 1.5 -0.5 0.5 / 0.5)");

    GRAVITY_TEST_CHECK(validate("color", "lab(20 0 10/0.5)", canon));
    GRAVITY_TEST_CHECK(canon == "lab(20 0 10 / 0.5)");

    GRAVITY_TEST_CHECK(validate("color", "color-mix(in srgb, 70% red, blue)", canon));
    GRAVITY_TEST_CHECK(canon == "color-mix(in srgb, red 70%, blue 30%)");

    GRAVITY_TEST_CHECK(!validate("color", "color(srgb 0 0 0 0)", canon));

    static constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<div id='rc' style='color: rgb(from rebeccapurple r g b / 0.8)'></div>"
        "<div id='mx' style='color: color-mix(in hsl, white, blue)'></div>"
        "<div id='pa' style='position-area: inline-start block-start'></div>"
        "<div id='pa0'></div>"
        "</body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());

    auto get_ser = [&](const char* sel) -> std::string {
        const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc);
        char buf[8192]{};
        size_t n = 0U;
        if (gravity_css_serialize_node_computed_style(styles.handle(), nid, buf, sizeof(buf), &n) != GRAVITY_OK) {
            return {};
        }
        return std::string(buf, n);
    };

    const std::string rc = get_ser("#rc");
    GRAVITY_TEST_CHECK(rc.find("color: color(srgb 0.4 0.2 0.6 / 0.8)") != std::string::npos);

    const std::string mx = get_ser("#mx");
    GRAVITY_TEST_CHECK(mx.find("color: color(srgb 0.625 0.625 0.875)") != std::string::npos);

    const std::string pa = get_ser("#pa");
    GRAVITY_TEST_CHECK(pa.find("position-area: start") != std::string::npos);

    const std::string pa0 = get_ser("#pa0");
    GRAVITY_TEST_CHECK(pa0.find("position-area: none") != std::string::npos);

    gravity_document_destroy(doc);
    return 0;
}

int test_wave5_color_powerless_fonts_masking_and_shorthands() {
    /* 1. CSS Color 4 §4.4/§4.5: powerless hue preservation + no scientific notation */
    const std::string html =
        "<!doctype html><html><head><style>"
        "#c1 { color: hsl(from hwb(180 100% 25%) h s l); }"
        "#c2 { color: hsl(from hwb(180 49.999% 50%) h s l); }"
        "#c3 { color: hsl(from lch(20 0.0015 180) h s l); }"
        "#c4 { color: color(srgb -0.0266189 0.00845442 0.00006795); }"
        "#c5 { color: hsl(from oklch(0.2 0.0000041 180) h s l); }"
        "#c6 { color: hsl(from hwb(180 none none) h s l); }"
        "#f1 { font: caption; }"
        "#f2 { font: normal normal normal bold 16px/1.2 serif; }"
        "#f3 { font: italic ultra-condensed 20px/normal sans-serif; }"
        "#m1 { clip-path: inset(10px 20px); mask-border-width: 10px; }"
        "#a1 { anchor-name: --foo; position-try-order: most-width; }"
        "</style></head><body>"
        "<div id='c1'></div><div id='c2'></div><div id='c3'></div>"
        "<div id='c4'></div><div id='c5'></div><div id='c6'></div>"
        "<div id='f1'></div><div id='f2'></div><div id='f3'></div>"
        "<div id='m1'></div><div id='a1'></div></body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());
    auto get_ser = [&](const char* sel) -> std::string {
        const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc);
        char buf[8192]{};
        size_t n = 0U;
        if (gravity_css_serialize_node_computed_style(styles.handle(), nid, buf, sizeof(buf), &n) != GRAVITY_OK) {
            return {};
        }
        return std::string(buf, n);
    };
    GRAVITY_TEST_CHECK(get_ser("#c1").find("color: hsl(none 0% 80%)") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#c2").find("color: hsl(none 0% 49.999") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#c3").find("color: hsl(none 0% 18.937") != std::string::npos);
    const std::string c4_ser = get_ser("#c4");
    const size_t c4_pos = c4_ser.find("color: ");
    GRAVITY_TEST_CHECK(c4_pos != std::string::npos);
    const size_t c4_end = c4_ser.find(';', c4_pos);
    const std::string c4_val = c4_ser.substr(c4_pos, c4_end - c4_pos);
    GRAVITY_TEST_CHECK(c4_val.find("0.00006795") != std::string::npos);
    GRAVITY_TEST_CHECK(c4_val.find("e-") == std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#c5").find("color: color(srgb ") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#c6").find("color: hsl(180 none none)") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#f1").find("font: 16px sans-serif") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#f2").find("font: 700 16px / 1.2 serif") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#f3").find("font: italic ultra-condensed 20px sans-serif") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#m1").find("clip-path: inset(10px 20px)") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#m1").find("mask-border-width: 10px") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#a1").find("anchor-name: --foo") != std::string::npos);
    GRAVITY_TEST_CHECK(get_ser("#a1").find("position-try-order: most-width") != std::string::npos);

    /* 2. CSS Fonts 4 §2.1 & CSS Masking 1 validation */
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("font-family", 11U, "arial, sans-serif", 17U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("font-family", 11U, "0simple", 7U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("font-family", 11U, "'times' new roman", 17U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("font", 4U, "16px arial, 'times' new roman", 29U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("font", 4U, "caption", 7U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("font", 4U, "italic ultra-condensed 16px/1.2 serif", 37U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("clip-path", 9U, "inset(10px 20px round 5px / 10px)", 33U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("clip-path", 9U, "polygon(round 1%, 1px 2px)", 26U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("clip-path", 9U, "auto", 4U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("clip", 4U, "none", 4U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("mask-composite", 14U, "auto", 4U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("mask-type", 9U, "auto", 4U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("mask-type", 9U, "alpha", 5U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("perspective", 11U, "20px", 4U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("content-visibility", 18U, "hidden", 6U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("color", 5U, "color-layers(red, blue)", 23U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("color", 5U, "color-layers(multiply, red, blue)", 33U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("color", 5U, "color-layers(bogus, red)", 24U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("color", 5U, "color-layers(normal)", 20U));
    /* Wave 13-14: single-color color-mix, white-space shorthand, display-3, multicol/image/perspective-origin */
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("color", 5U, "color-mix(in hsl, hsl(none none none))", 38U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("white-space", 11U, "preserve nowrap", 15U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("white-space", 11U, "discard-after discard-before", 28U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("white-space", 11U, "normal discard-before", 21U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("white-space", 11U, "discard-before discard-before", 29U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("display", 7U, "run-in flow-root list-item", 26U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("display", 7U, "inline flow-root", 16U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("display", 7U, "flex list-item", 14U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("column-span", 11U, "all", 3U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("column-wrap", 11U, "wrap", 4U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("perspective-origin", 18U, "20px 30px", 9U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("image-orientation", 17U, "from-image", 10U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("image-rendering", 15U, "pixelated", 9U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("max-width", 9U, "stretch(100px)", 14U));
    GRAVITY_TEST_CHECK(gravity_css_supports_property_value("text-transform", 14U, "math-auto", 9U));
    GRAVITY_TEST_CHECK(!gravity_css_supports_property_value("text-transform", 14U, "bogus-case", 10U));

    gravity_document_destroy(doc);
    return 0;
}

int test_wave18_shadow_clip_bg_pos_and_discrete_props() {
    auto supports = [](std::string_view p, std::string_view v) {
        return gravity_css_supports_property_value(p.data(), p.size(), v.data(), v.size());
    };
    GRAVITY_TEST_CHECK(supports("clip", "rect(10px 20px 30px 40px)"));
    GRAVITY_TEST_CHECK(supports("clip", "rect(-60px -40px -20px 0px)"));
    GRAVITY_TEST_CHECK(supports("clip", "rect(50px, auto, auto, 50px)"));
    GRAVITY_TEST_CHECK(supports("mask", "url(\"https://example.com/\") repeat-y 50% 50%"));
    GRAVITY_TEST_CHECK(supports("background-attachment", "fixed"));
    GRAVITY_TEST_CHECK(supports("background-blend-mode", "overlay"));
    GRAVITY_TEST_CHECK(supports("background-clip", "content-box"));
    GRAVITY_TEST_CHECK(supports("background-origin", "border-box"));
    GRAVITY_TEST_CHECK(supports("border-image-repeat", "round"));

    const std::string html =
        "<!doctype html><html><head><style>"
        "#sh { box-shadow: rgb(10, 20, 30) 1px 2px 3px 4px inset, rgb(20, 40, 60) 5px 6px 7px 8px; "
        "text-shadow: rgb(1, 2, 3) 4px 5px 6px; "
        "background-position: top 20% left 40%; "
        "background-repeat: round; }"
        "#init { background-position: initial; }"
        "</style></head><body><div id='sh'></div><div id='init'></div></body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());
    auto get_ser = [&](const char* sel) -> std::string {
        const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc);
        char buf[8192]{};
        size_t n = 0U;
        if (gravity_css_serialize_node_computed_style(styles.handle(), nid, buf, sizeof(buf), &n) != GRAVITY_OK) {
            return {};
        }
        return std::string(buf, n);
    };
    const std::string sh_ser = get_ser("#sh");
    GRAVITY_TEST_CHECK(sh_ser.find("box-shadow: rgb(10, 20, 30) 1px 2px 3px 4px inset, rgb(20, 40, 60) 5px 6px 7px 8px;") != std::string::npos);
    GRAVITY_TEST_CHECK(sh_ser.find("text-shadow: rgb(1, 2, 3) 4px 5px 6px;") != std::string::npos);
    GRAVITY_TEST_CHECK(sh_ser.find("background-position: 40% 20%;") != std::string::npos);
    GRAVITY_TEST_CHECK(sh_ser.find("background-repeat: round;") != std::string::npos);
    const std::string init_ser = get_ser("#init");
    GRAVITY_TEST_CHECK(init_ser.find("background-position: 0% 0%;") != std::string::npos);

    /* Wave 20: specified-value color() / lab() calc syntax acceptance. */
    GRAVITY_TEST_CHECK(supports("color", "color(srgb calc(0.5 + 1) calc(0.5 - 1) calc(0.5) / calc(-0.5 + 1))"));
    GRAVITY_TEST_CHECK(supports("color", "lab(calc(150) calc(-0.5) calc(1.5) / calc(0.5))"));
    GRAVITY_TEST_CHECK(supports("color", "lab(200 calc(50%) 0.5)"));
    /* Wave 21: strict box-shadow grammar + computed display preservation. */
    GRAVITY_TEST_CHECK(!supports("box-shadow", "auto"));
    GRAVITY_TEST_CHECK(!supports("box-shadow", "1px 2px -3px"));
    GRAVITY_TEST_CHECK(!supports("box-shadow", "-4px 4px red 8px -8px"));
    GRAVITY_TEST_CHECK(!supports("box-shadow", "inset 4px -4px inset"));
    GRAVITY_TEST_CHECK(supports("box-shadow", "inset 1px 2px red"));
    /* Wave 22: CSS Images 4 §3.4 gradient color-stop list validation + single stop. */
    GRAVITY_TEST_CHECK(supports("background-image", "linear-gradient(black)"));
    GRAVITY_TEST_CHECK(supports("background-image", "linear-gradient(black 0%, 25%, white 100%)"));
    GRAVITY_TEST_CHECK(!supports("background-image", "linear-gradient()"));
    GRAVITY_TEST_CHECK(!supports("background-image", "linear-gradient(black, 25%)"));
    GRAVITY_TEST_CHECK(!supports("background-image", "linear-gradient(black, 25%, 50%, white)"));
    GRAVITY_TEST_CHECK(!supports("background-image", "linear-gradient(black, 25% 50%, white)"));
    GRAVITY_TEST_CHECK(!supports("background-image", "linear-gradient(black 10% 25% 50%, white)"));
    /* Wave 23: radial-gradient bare percentage rejected + image-set string form accepted. */
    GRAVITY_TEST_CHECK(!supports("background-image", "radial-gradient(0%, black, white)"));
    GRAVITY_TEST_CHECK(supports("background-image", "radial-gradient(50% 50%, black, white)"));
    GRAVITY_TEST_CHECK(supports("background-image", "image-set(\"example.jpg\" 1x)"));
    /* Wave 25: font-size-adjust grammar, image-set on non-bg properties, blockification, system colors, column-rule/transform-origin. */
    GRAVITY_TEST_CHECK(!supports("font-size-adjust", "auto"));
    GRAVITY_TEST_CHECK(!supports("font-size-adjust", "-10"));
    GRAVITY_TEST_CHECK(!supports("font-size-adjust", "0.5 ex-height"));
    GRAVITY_TEST_CHECK(!supports("font-size-adjust", "ch 0.5"));
    GRAVITY_TEST_CHECK(!supports("font-size-adjust", "ex-height"));
    GRAVITY_TEST_CHECK(supports("font-size-adjust", "cap-height 0.5"));
    GRAVITY_TEST_CHECK(supports("font-size-adjust", "from-font"));
    {
        char cbuf[256]{};
        size_t clen = 0U;
        const std::string_view v1 = "-webkit-image-set(url(\"example.png\") 1x)";
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property("content", 7U, v1.data(), v1.size(), cbuf, sizeof(cbuf), &clen));
        GRAVITY_TEST_CHECK(std::string_view(cbuf, clen) == "image-set(url(\"example.png\") 1x)");
        clen = 0U;
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property("cursor", 6U, v1.data(), v1.size(), cbuf, sizeof(cbuf), &clen));
        GRAVITY_TEST_CHECK(std::string_view(cbuf, clen) == "image-set(url(\"example.png\") 1x)");
        clen = 0U;
        const std::string_view fsa = "ex-height 0.5";
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property("font-size-adjust", 16U, fsa.data(), fsa.size(), cbuf, sizeof(cbuf), &clen));
        GRAVITY_TEST_CHECK(std::string_view(cbuf, clen) == "0.5");
    }
    {
        const std::string html25 =
            "<!doctype html><html><head><style>"
            "#tba { display: table-row-group; position: absolute; }"
            "#tbf { display: table-row-group; float: left; }"
            "#cr { column-rule-width: initial; color: rgb(70, 170, 70); column-rule-color: initial; }"
            "#sc { color: CanvasText; background-color: LinkText; border-top-style: solid; border-top-color: Mark; }"
            "#to { width: 50px; height: 50px; transform-origin: 10px 30px; }"
            "</style></head><body><div id='tba'></div><div id='tbf'></div><div id='cr'></div><div id='sc'></div><div id='to'></div></body></html>";
        GravityDocument* doc25 = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html25.data(), html25.size(), nullptr, &doc25) == GRAVITY_OK);
        auto st25 = gravity::StyleTree::resolve_document(doc25);
        auto ser25 = [&](const char* sel) -> std::string {
            const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc25);
            char buf[8192]{};
            size_t n = 0U;
            if (gravity_css_serialize_node_computed_style(st25.handle(), nid, buf, sizeof(buf), &n) != GRAVITY_OK) return {};
            return std::string(buf, n);
        };
        GRAVITY_TEST_CHECK(ser25("#tba").find("display: block;") != std::string::npos);
        GRAVITY_TEST_CHECK(ser25("#tbf").find("display: block;") != std::string::npos);
        const std::string cr_ser = ser25("#cr");
        GRAVITY_TEST_CHECK(cr_ser.find("column-rule-width: 3px;") != std::string::npos);
        GRAVITY_TEST_CHECK(cr_ser.find("column-rule-color: rgb(70, 170, 70);") != std::string::npos);
        const std::string sc_ser = ser25("#sc");
        GRAVITY_TEST_CHECK(sc_ser.find("color: rgb(0, 0, 0);") != std::string::npos);
        GRAVITY_TEST_CHECK(sc_ser.find("background-color: rgb(0, 0, 238);") != std::string::npos);
        GRAVITY_TEST_CHECK(sc_ser.find("border-top-color: rgb(255, 255, 0);") != std::string::npos);
        GRAVITY_TEST_CHECK(ser25("#to").find("transform-origin: 10px 30px;") != std::string::npos);
        gravity_document_destroy(doc25);
    }
    {
        const std::string html27 =
            "<!doctype html><html><head><style>"
            "#ar { aspect-ratio: auto 1 / 2; }"
            "#ti { text-indent: 50px hanging each-line; }"
            "#cw { column-rule-width: calc(10px - 20px); }"
            "#fl::first-line { background-attachment: fixed; font-size-adjust: 0.5; }"
            "</style></head><body><div id='ar'></div><div id='ti'></div><div id='cw'></div><div id='fl'>hello</div></body></html>";
        GravityDocument* doc27 = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html27.data(), html27.size(), nullptr, &doc27) == GRAVITY_OK);
        auto st27 = gravity::StyleTree::resolve_document(doc27);
        auto ser27 = [&](const char* sel) -> std::string {
            const GravityNodeId nid = gravity::CssSelector::parse(sel).query_first(doc27);
            char buf[8192]{};
            size_t n = 0U;
            if (gravity_css_serialize_node_computed_style(st27.handle(), nid, buf, sizeof(buf), &n) != GRAVITY_OK) return {};
            return std::string(buf, n);
        };
        GRAVITY_TEST_CHECK(ser27("#ar").find("aspect-ratio: auto 1 / 2;") != std::string::npos);
        GRAVITY_TEST_CHECK(ser27("#ti").find("text-indent: 50px hanging each-line;") != std::string::npos);
        GRAVITY_TEST_CHECK(ser27("#cw").find("column-rule-width: 0px;") != std::string::npos);
        const GravityNodeId fl_id = gravity::CssSelector::parse("#fl").query_first(doc27);
        char pbuf[8192]{};
        size_t pn = 0U;
        GRAVITY_TEST_CHECK(gravity_css_serialize_pseudo_computed_style(st27.handle(), fl_id, "first-line", 10U, pbuf, sizeof(pbuf), &pn) == GRAVITY_OK);
        const std::string fl_ser(pbuf, pn);
        GRAVITY_TEST_CHECK(fl_ser.find("background-attachment: fixed;") != std::string::npos);
        GRAVITY_TEST_CHECK(fl_ser.find("font-size-adjust: 0.5;") != std::string::npos);
        gravity_document_destroy(doc27);
    }
    /* Wave 28: CSSOM §6.7.2 font-family string escaping + CSS Fonts 4 §2.1 font shorthand CSS-wide rejection. */
    GRAVITY_TEST_CHECK(!supports("font", "16px default"));
    GRAVITY_TEST_CHECK(!supports("font", "16px initial"));
    GRAVITY_TEST_CHECK(!supports("font", "16px inherit"));
    GRAVITY_TEST_CHECK(!supports("font", "16px unset"));
    {
        char fbuf[256]{};
        size_t flen = 0U;
        const std::string_view fv = "16px arial,  helvetica,  '\\\"times new roman',  sans-serif";
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property("font", 4U, fv.data(), fv.size(), fbuf, sizeof(fbuf), &flen));
        GRAVITY_TEST_CHECK(std::string_view(fbuf, flen) == "16px arial, helvetica, \"\\\"times new roman\", sans-serif");
    }
    /* Wave 29: image-set() validation, ::first-line property allowlist & text-decoration shorthand, clip-path border-box elision. */
    GRAVITY_TEST_CHECK(!supports("background-image", "image-set(url(\"a.png\") 1invalidResUnit)"));
    GRAVITY_TEST_CHECK(!supports("background-image", "image-set(url(\"a.png\") -1x)"));
    GRAVITY_TEST_CHECK(!supports("background-image", "image-set(url(\"a.png\") 1x 2x)"));
    GRAVITY_TEST_CHECK(!supports("background-image", "image-set(url(\"a.png\") type(image/png))"));
    GRAVITY_TEST_CHECK(!supports("background-image", "image-set(image-set(url(\"a.png\")) 2x)"));
    GRAVITY_TEST_CHECK(!supports("cursor", "image-set(linear-gradient(black, white) 1x)"));
    GRAVITY_TEST_CHECK(supports("background-image", "image-set(url(\"a.png\") 1x type(\"image/png\"))"));
    {
        const std::string html29 =
            "<!doctype html><html><head><style>"
            "#cp { clip-path: circle(10px) border-box; }"
            "#fl2::first-line { text-decoration: overline wavy rgb(10, 20, 30); text-underline-position: under; margin: 10px; position: absolute; }"
            "#mk::marker { unicode-bidi: plaintext; text-combine-upright: all; position: absolute; }"
            "</style></head><body><div id='cp'></div><div id='fl2'>hi</div><ul><li id='mk'>item</li></ul></body></html>";
        GravityDocument* doc29 = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html29.data(), html29.size(), nullptr, &doc29) == GRAVITY_OK);
        auto st29 = gravity::StyleTree::resolve_document(doc29);
        const GravityNodeId cp_id = gravity::CssSelector::parse("#cp").query_first(doc29);
        const GravityNodeId fl2_id = gravity::CssSelector::parse("#fl2").query_first(doc29);
        const GravityNodeId mk_id = gravity::CssSelector::parse("#mk").query_first(doc29);
        char buf29[8192]{};
        size_t n29 = 0U;
        GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st29.handle(), cp_id, buf29, sizeof(buf29), &n29) == GRAVITY_OK);
        const std::string cp_ser(buf29, n29);
        GRAVITY_TEST_CHECK(cp_ser.find("clip-path: circle(10px);") != std::string::npos);
        GRAVITY_TEST_CHECK(gravity_css_serialize_pseudo_computed_style(st29.handle(), fl2_id, "first-line", 10U, buf29, sizeof(buf29), &n29) == GRAVITY_OK);
        const std::string fl2_ser(buf29, n29);
        GRAVITY_TEST_CHECK(fl2_ser.find("text-decoration: overline wavy rgb(10, 20, 30);") != std::string::npos);
        GRAVITY_TEST_CHECK(fl2_ser.find("text-underline-position: under;") != std::string::npos);
        GRAVITY_TEST_CHECK(fl2_ser.find("position: static;") != std::string::npos);
        GRAVITY_TEST_CHECK(gravity_css_serialize_pseudo_computed_style(st29.handle(), mk_id, "marker", 6U, buf29, sizeof(buf29), &n29) == GRAVITY_OK);
        const std::string mk_ser(buf29, n29);
        GRAVITY_TEST_CHECK(mk_ser.find("unicode-bidi: plaintext;") != std::string::npos);
        GRAVITY_TEST_CHECK(mk_ser.find("text-combine-upright: all;") != std::string::npos);
        GRAVITY_TEST_CHECK(mk_ser.find("position: static;") != std::string::npos);
        gravity_document_destroy(doc29);
    }
    /* Wave 30: border-image-source image-set(), text-combine-upright, quotes, animation-range. */
    GRAVITY_TEST_CHECK(supports("border-image-source", "image-set(url(\"a.png\") 1x)"));
    GRAVITY_TEST_CHECK(supports("text-combine-upright", "all"));
    GRAVITY_TEST_CHECK(!supports("text-combine-upright", "auto"));
    GRAVITY_TEST_CHECK(supports("quotes", "\"«\" \"»\""));
    GRAVITY_TEST_CHECK(supports("animation-range", "contain 10px cover 20px"));
    /* Wave 31: image-set type() quote escaping + line-break mode C ABI. */
    {
        char ibuf[128]{};
        size_t ilen = 0U;
        const std::string_view iv = "image-set(url(\"x\") 1x type(\"a\\\"\"))";
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property("background-image", 16U, iv.data(), iv.size(), ibuf, sizeof(ibuf), &ilen));
        GRAVITY_TEST_CHECK(std::string_view(ibuf, ilen) == "image-set(url(\"x\") 1x type(\"a\\\"\"))");
        const std::string html31 =
            "<!doctype html><html><head><style>"
            "#l1 { line-break: strict; } #l2 { line-break: loose; } #l3 { line-break: anywhere; }"
            "</style></head><body><div id='l1'></div><div id='l2'></div><div id='l3'></div></body></html>";
        GravityDocument* doc31 = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html31.data(), html31.size(), nullptr, &doc31) == GRAVITY_OK);
        auto st31 = gravity::StyleTree::resolve_document(doc31);
        GRAVITY_TEST_CHECK(gravity_css_line_break_mode_for_node(st31.handle(), gravity::CssSelector::parse("#l1").query_first(doc31)) == 1U);
        GRAVITY_TEST_CHECK(gravity_css_line_break_mode_for_node(st31.handle(), gravity::CssSelector::parse("#l2").query_first(doc31)) == 2U);
        GRAVITY_TEST_CHECK(gravity_css_line_break_mode_for_node(st31.handle(), gravity::CssSelector::parse("#l3").query_first(doc31)) == 3U);
        gravity_document_destroy(doc31);
    }
    /* Wave 32: CSS Fonts 4 §4.3.2 palette-mix() normalization. */
    {
        char pmbuf[256]{};
        size_t pmlen = 0U;
        const std::string_view pm1 = "palette-mix(in oklab, 30% light, dark)";
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property("font-palette", 12U, pm1.data(), pm1.size(), pmbuf, sizeof(pmbuf), &pmlen));
        GRAVITY_TEST_CHECK(std::string_view(pmbuf, pmlen) == "palette-mix(light 30%, dark 70%)");
        const std::string_view pm2 = "palette-mix(in srgb, dark 50%, light, --foo)";
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property("font-palette", 12U, pm2.data(), pm2.size(), pmbuf, sizeof(pmbuf), &pmlen));
        GRAVITY_TEST_CHECK(std::string_view(pmbuf, pmlen) == "palette-mix(in srgb, dark 50%, light 25%, --foo 25%)");
        GRAVITY_TEST_CHECK(supports("font-palette", "--"));
    }
    /* Wave 34: font-stretch single value validation outside @font-face. */
    GRAVITY_TEST_CHECK(!supports("font-stretch", "100% 110%"));
    GRAVITY_TEST_CHECK(!supports("font-stretch", "calc(1 + 10%)"));
    GRAVITY_TEST_CHECK(supports("font-stretch", "125%"));
    GRAVITY_TEST_CHECK(supports("font-stretch", "expanded"));
    /* Wave 35: CSS Fonts 4 §2.5 font-size absolute/relative keywords. */
    {
        const std::string html35 =
            "<!doctype html><html><head><style>"
            "#p35 { font-size: 20px; } #s35 { font-size: small; } #l35 { font-size: larger; }"
            "</style></head><body><div id='p35'><div id='s35'></div><div id='l35'></div></div></body></html>";
        GravityDocument* doc35 = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html35.data(), html35.size(), nullptr, &doc35) == GRAVITY_OK);
        auto st35 = gravity::StyleTree::resolve_document(doc35);
        const auto* ss = gravity_css_style_for_node(st35.handle(), gravity::CssSelector::parse("#s35").query_first(doc35));
        const auto* ls = gravity_css_style_for_node(st35.handle(), gravity::CssSelector::parse("#l35").query_first(doc35));
        GRAVITY_TEST_CHECK(ss != nullptr && ss->font_size_px == 13.0F);
        GRAVITY_TEST_CHECK(ls != nullptr && ls->font_size_px == 24.0F);
        gravity_document_destroy(doc35);
    }
    gravity_document_destroy(doc);
    return 0;
}

int test_faz_a_d_color_anchor_columns_and_scroll_button() {
    auto supports = [](std::string_view prop, std::string_view val) -> bool {
        return gravity_css_supports_property_value(prop.data(), prop.size(), val.data(), val.size());
    };

    /* 1. CSS Color 4/5: Rec.2020 BT.1886 gamma (2.4), light-dark(), N-color color-mix(), contrast-color(), alpha(). */
    {
        constexpr uint8_t kLightDarkExpectedR = 200U;
        constexpr uint8_t kLightDarkExpectedG = 150U;
        constexpr uint8_t kLightDarkExpectedB = 100U;
        /* Neutral gray 0.5 in Rec.2020 BT.1886 (gamma 2.4) maps to sRGB 1.055*0.5 - 0.055 = 0.4725 -> 120. */
        constexpr uint8_t kRec2020GrayExpected = 120U;
        constexpr uint8_t kRec2020ChannelTol = 2U;
        constexpr uint8_t kBlackChannel = 0U;
        constexpr uint8_t kWhiteChannel = 255U;

        const std::string html =
            "<!doctype html><html><head><style>"
            "#dk { color-scheme: dark; color: light-dark(rgb(10, 20, 30), rgb(200, 150, 100)); }"
            "#r20 { color: color(rec2020 0.5 0.5 0.5); }"
            "#cw { color: contrast-color(white); }"
            "#cb { color: contrast-color(black); }"
            "#mx { color: color-mix(red, blue); }"
            "li::marker { content: \"X\"; display: grid; grid-template-columns: auto 10px; grid-template-rows: 20px; }"
            "</style></head><body>"
            "<div id='dk'></div><div id='r20'></div><div id='cw'></div><div id='cb'></div>"
            "<div id='mx'></div><ol><li>item</li></ol></body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        auto st = gravity::StyleTree::resolve_document(doc);
        GRAVITY_TEST_CHECK(st.valid());

        const auto* dk = gravity_css_style_for_node(st.handle(), gravity::CssSelector::parse("#dk").query_first(doc));
        GRAVITY_TEST_CHECK(dk != nullptr && dk->color.r == kLightDarkExpectedR &&
                           dk->color.g == kLightDarkExpectedG && dk->color.b == kLightDarkExpectedB);

        const auto* r20 = gravity_css_style_for_node(st.handle(), gravity::CssSelector::parse("#r20").query_first(doc));
        GRAVITY_TEST_CHECK(r20 != nullptr &&
                           std::abs(static_cast<int>(r20->color.r) - static_cast<int>(kRec2020GrayExpected)) <= kRec2020ChannelTol &&
                           std::abs(static_cast<int>(r20->color.g) - static_cast<int>(kRec2020GrayExpected)) <= kRec2020ChannelTol &&
                           std::abs(static_cast<int>(r20->color.b) - static_cast<int>(kRec2020GrayExpected)) <= kRec2020ChannelTol);

        const auto* cw = gravity_css_style_for_node(st.handle(), gravity::CssSelector::parse("#cw").query_first(doc));
        const auto* cb = gravity_css_style_for_node(st.handle(), gravity::CssSelector::parse("#cb").query_first(doc));
        GRAVITY_TEST_CHECK(cw != nullptr && cw->color.r == kBlackChannel && cw->color.g == kBlackChannel && cw->color.b == kBlackChannel);
        GRAVITY_TEST_CHECK(cb != nullptr && cb->color.r == kWhiteChannel && cb->color.g == kWhiteChannel && cb->color.b == kWhiteChannel);

        const auto* mx = gravity_css_style_for_node(st.handle(), gravity::CssSelector::parse("#mx").query_first(doc));
        GRAVITY_TEST_CHECK(mx != nullptr && mx->color.r > kBlackChannel && mx->color.b > kBlackChannel);

        GRAVITY_TEST_CHECK(supports("color", "color-mix(in oklab, red 0%, blue 0%)"));
        GravityCssColor zero_mix{};
        const std::string_view zm = "color-mix(in oklab, red 0%, blue 0%)";
        GRAVITY_TEST_CHECK(gravity_css_parse_color(zm.data(), zm.size(), &zero_mix) && zero_mix.a == kBlackChannel);
        GRAVITY_TEST_CHECK(!supports("color", "color-mix(in oklab, red -10%, blue 50%)"));
        GRAVITY_TEST_CHECK(supports("color", "color-mix(red, blue)"));
        GRAVITY_TEST_CHECK(supports("color", "alpha(from rgb(255 0 0 / 0.5) / calc(alpha * 0.5))"));
        gravity_document_destroy(doc);
    }

    /* 2. Clip comma canonicalization, basic shapes xywh/rect -> inset, columns/overflow/pseudo-button validators. */
    {
        constexpr size_t kCanonBufCap = 256U;
        char cbuf[kCanonBufCap]{};
        size_t clen = 0U;
        const std::string_view clip_sp = "rect(1px 2px 3px 4px)";
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property("clip", 4U, clip_sp.data(), clip_sp.size(),
                                                                cbuf, sizeof(cbuf), &clen));
        GRAVITY_TEST_CHECK(std::string_view(cbuf, clen) == "rect(1px, 2px, 3px, 4px)");

        GRAVITY_TEST_CHECK(supports("column-width", "0px"));
        GRAVITY_TEST_CHECK(supports("columns", "200px / 100px"));
        GRAVITY_TEST_CHECK(supports("column-height", "100px"));
        GRAVITY_TEST_CHECK(supports("object-view-box", "inset(10px)"));
        GRAVITY_TEST_CHECK(supports("clip-rule", "evenodd"));
        GRAVITY_TEST_CHECK(supports("overflow-clip-margin", "10px"));
        GRAVITY_TEST_CHECK(supports("scroll-axis-lock", "x"));
        GRAVITY_TEST_CHECK(!supports("scroll-axis-lock", "both"));
        GRAVITY_TEST_CHECK(supports("backface-visibility", "hidden"));
        GRAVITY_TEST_CHECK(supports("clip-path", "inset(-10% 20%)"));

        GRAVITY_TEST_CHECK(gravity::CssSelector::parse("div::scroll-button(up)").valid());
        GRAVITY_TEST_CHECK(gravity::CssSelector::parse("div::scroll-button(*)").valid());
        GRAVITY_TEST_CHECK(!gravity::CssSelector::parse("div::scroll-button(invalid-dir)").valid());

        const std::string html =
            "<!doctype html><html><head><style>"
            "#sh { clip-path: xywh(10px 20px 30px 40px); object-view-box: rect(10px 50px 60px 20px); }"
            "</style></head><body><div id='sh'></div></body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        auto st = gravity::StyleTree::resolve_document(doc);
        constexpr size_t kSerBufCap = 8192U;
        char sbuf[kSerBufCap]{};
        size_t slen = 0U;
        const GravityNodeId sh_n = gravity::CssSelector::parse("#sh").query_first(doc);
        GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(st.handle(), sh_n, sbuf, sizeof(sbuf), &slen) == GRAVITY_OK);
        const std::string ser(sbuf, slen);
        GRAVITY_TEST_CHECK(ser.find("clip-path: inset(") != std::string::npos);
        GRAVITY_TEST_CHECK(ser.find("object-view-box: inset(") != std::string::npos);
        gravity_document_destroy(doc);
    }

    /* 3. CSS Anchor Positioning: @position-try, position-area tracks, try-tactics, position-try-order. */
    {
        constexpr size_t kMaxTryCands = 8U;
        constexpr size_t kExpectedTryCount = 2U;
        constexpr uint8_t kTrackAnchorStart = 1U;
        constexpr uint8_t kTrackAnchorEnd = 2U;
        constexpr uint8_t kTrackGridEnd = 3U;

        const std::string html =
            "<!doctype html><html><head><style>"
            "@position-try --pt { top: 10px; position-area: bottom right; }"
            "#tgt { position: absolute; position-area: top left; position-try: most-width --pt, flip-block; }"
            "</style></head><body><div id='tgt'></div></body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        auto st = gravity::StyleTree::resolve_document(doc);
        const GravityNodeId tgt = gravity::CssSelector::parse("#tgt").query_first(doc);
        GRAVITY_TEST_CHECK(tgt != GRAVITY_NODE_INVALID);

        GravityCssPositionAreaTracks area{};
        GRAVITY_TEST_CHECK(gravity_css_resolve_position_area(
            st.handle(), tgt, GRAVITY_WM_HORIZONTAL_TB, GRAVITY_DIRECTION_LTR, &area));
        GRAVITY_TEST_CHECK(area.active && area.x0 == 0U && area.x1 == kTrackAnchorStart &&
                           area.y0 == 0U && area.y1 == kTrackAnchorStart);

        GravityCssPositionTryCandidate cands[kMaxTryCands]{};
        GravityCssPositionTryOrder order = GRAVITY_POS_TRY_ORDER_NORMAL;
        const size_t ncand = gravity_css_build_position_try_candidates(
            st.handle(), tgt, GRAVITY_WM_HORIZONTAL_TB, GRAVITY_DIRECTION_LTR, cands, kMaxTryCands, &order);
        GRAVITY_TEST_CHECK(ncand == kExpectedTryCount);
        GRAVITY_TEST_CHECK(order == GRAVITY_POS_TRY_ORDER_MOST_WIDTH);
        /* Candidate 0 (--pt): position-area: bottom right -> x:[2,3], y:[2,3] */
        GRAVITY_TEST_CHECK(cands[0].area.active && cands[0].area.x0 == kTrackAnchorEnd &&
                           cands[0].area.x1 == kTrackGridEnd && cands[0].area.y0 == kTrackAnchorEnd &&
                           cands[0].area.y1 == kTrackGridEnd);
        /* Candidate 1 (flip-block of top left): bottom left -> x:[0,1], y:[2,3] */
        GRAVITY_TEST_CHECK(cands[1].area.active && cands[1].area.x0 == 0U &&
                           cands[1].area.x1 == kTrackAnchorStart && cands[1].area.y0 == kTrackAnchorEnd &&
                           cands[1].area.y1 == kTrackGridEnd);
        gravity_document_destroy(doc);
    }

    return 0;
}

int test_visual_parity_scrollbar_gutter_font_face_pseudo_and_ua() {
    static constexpr float kVpW = 1000.0F;
    static constexpr float kVpH = 600.0F;
    static constexpr float kRootFontPx = 16.0F;
    static constexpr float kTolPx = 0.25F;
    static constexpr float kClassicScrollbarPx = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
    static constexpr float kStableVwPx = kVpW - kClassicScrollbarPx;
    static constexpr float kBothEdgesVwPx = kVpW - 2.0F * kClassicScrollbarPx;
    static constexpr uint16_t kWeightMinExpected = 100U;
    static constexpr uint16_t kWeightMaxExpected = 900U;
    static constexpr size_t kLargeDataPayloadBytes = 1400U;
    static constexpr size_t kSerBufCap = 8192U;

    auto supports = [](std::string_view p, std::string_view v) {
        return gravity_css_supports_property_value(p.data(), p.size(), v.data(), v.size());
    };

    /* 1. CSS Overflow 4 §2.3 scrollbar-gutter syntax & supports validation */
    GRAVITY_TEST_CHECK(supports("scrollbar-gutter", "auto"));
    GRAVITY_TEST_CHECK(supports("scrollbar-gutter", "stable"));
    GRAVITY_TEST_CHECK(supports("scrollbar-gutter", "stable both-edges"));
    GRAVITY_TEST_CHECK(supports("scrollbar-gutter", "both-edges stable"));
    GRAVITY_TEST_CHECK(!supports("scrollbar-gutter", "both-edges"));
    GRAVITY_TEST_CHECK(!supports("scrollbar-gutter", "stable invalid"));

    auto check_gutter_vw = [&](std::string_view gutter_decl,
                               uint8_t expected_gutter,
                               std::string_view expected_ser,
                               float expected_vw_px) -> bool {
        const std::string html =
            "<!doctype html><html style=\"scrollbar-gutter: " + std::string(gutter_decl) +
            ";\"><head><style>#b { width: 100vw; }</style></head><body><div id=\"b\"></div></body></html>";
        GravityDocument* doc = nullptr;
        if (gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) != GRAVITY_OK) return false;
        GravityCssResolveOptions opts = gravity_css_default_resolve_options();
        opts.viewport_width_px = kVpW;
        opts.viewport_height_px = kVpH;
        opts.root_font_px = kRootFontPx;
        GravityStyleTree* tree = nullptr;
        const bool ok_res = (gravity_css_resolve_document_styles(doc, nullptr, 0U, &opts, nullptr, &tree) == GRAVITY_OK && tree != nullptr);
        bool ok = ok_res;
        if (ok_res) {
            const GravityNodeId html_n = gravity::CssSelector::parse("html").query_first(doc);
            const GravityNodeId b_n = gravity::CssSelector::parse("#b").query_first(doc);
            const GravityComputedStyleExt* html_ext = gravity_css_style_ext_for_node(tree, html_n);
            const GravityComputedStyle* b_st = gravity_css_style_for_node(tree, b_n);
            char buf[kSerBufCap]{};
            size_t slen = 0U;
            const bool ok_ser = (gravity_css_serialize_node_computed_style(tree, html_n, buf, sizeof(buf), &slen) == GRAVITY_OK);
            ok = html_ext != nullptr && b_st != nullptr && ok_ser &&
                 html_ext->scrollbar_gutter == expected_gutter &&
                 std::string_view(buf, slen).find(expected_ser) != std::string_view::npos &&
                 std::fabs(b_st->width.value - expected_vw_px) <= kTolPx;
            gravity_css_style_tree_destroy(tree);
        }
        gravity_document_destroy(doc);
        return ok;
    };
    GRAVITY_TEST_CHECK(check_gutter_vw("stable", GRAVITY_SCROLLBAR_GUTTER_STABLE,
                                       "scrollbar-gutter: stable;", kStableVwPx));
    GRAVITY_TEST_CHECK(check_gutter_vw("both-edges stable", GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH,
                                       "scrollbar-gutter: stable both-edges;", kBothEdgesVwPx));

    /* 2. Pseudo-element non-inherited ext isolation + UA <pre> + vendor white-space rejection +
          non-truncating @font-face data: URI, weight range, unicode-range & .eot non-overwrite */
    {
        const std::string big_data_uri =
            "data:font/woff2;base64," + std::string(kLargeDataPayloadBytes, 'A');
        const std::string html =
            "<!doctype html><html><head><style>"
            "@font-face { font-family: 'VarTest'; font-weight: 100 900; "
            "  src: url('" + big_data_uri + "') format('woff2'); unicode-range: U+0000-00FF, u+00??; }"
            "@font-face { font-family: 'EotKeep'; src: url('good.woff2') format('woff2'); }"
            "@font-face { font-family: 'EotKeep'; src: url('legacy.eot'); }"
            "#btn { outline: solid 3px rgb(255, 0, 0); box-shadow: 2px 3px 0 0 rgb(10, 20, 30); }"
            "#btn::after { content: ''; display: inline-block; width: 8px; height: 8px; }"
            "#pre_box { white-space: -moz-pre-wrap !important; }"
            "</style></head><body>"
            "<button id='btn'>Menu</button>"
            "<pre id='pre_box'>line1\n  line2</pre>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        auto styles = gravity::StyleTree::resolve_document(doc);
        GRAVITY_TEST_CHECK(styles.valid());

        /* Non-inherited button ext properties must NOT leak onto ::after */
        const GravityNodeId btn_n = gravity::CssSelector::parse("#btn").query_first(doc);
        GRAVITY_TEST_CHECK(btn_n != GRAVITY_NODE_INVALID);
        char pbuf[kSerBufCap]{};
        size_t plen = 0U;
        GRAVITY_TEST_CHECK(gravity_css_serialize_pseudo_computed_style(
                               styles.handle(), btn_n, "::after", 7U, pbuf, sizeof(pbuf), &plen) == GRAVITY_OK);
        const std::string_view pser(pbuf, plen);
        GRAVITY_TEST_CHECK(pser.find("outline-style: solid") == std::string_view::npos);
        GRAVITY_TEST_CHECK(pser.find("box-shadow: rgb(10, 20, 30)") == std::string_view::npos);

        /* Invalid vendor white-space must be rejected so <pre> preserves UA white-space: pre */
        const GravityNodeId pre_n = gravity::CssSelector::parse("#pre_box").query_first(doc);
        const GravityComputedStyle* pre_st = gravity_css_style_for_node(styles.handle(), pre_n);
        GRAVITY_TEST_CHECK(pre_st != nullptr && pre_st->white_space == GRAVITY_WHITE_SPACE_PRE);

        /* @font-face non-truncating src URL, weight range [100, 900], unicode-range & .eot preservation */
        const size_t ff_cnt = gravity_css_style_tree_font_face_count(styles.handle());
        bool saw_var_test = false;
        bool saw_eot_keep_woff2 = false;
        for (size_t i = 0U; i < ff_cnt; ++i) {
            GravityCssFontFaceRule rule{};
            if (!gravity_css_style_tree_font_face_at(styles.handle(), i, &rule)) continue;
            const std::string_view fam(rule.font_family);
            if (fam == "VarTest") {
                const GravityStrSpan full_src = gravity_css_style_tree_font_face_src_url(styles.handle(), i);
                uint16_t wmin = 0U, wmax = 0U;
                GRAVITY_TEST_CHECK(gravity_css_style_tree_font_face_weight_range(styles.handle(), i, &wmin, &wmax));
                GRAVITY_TEST_CHECK(wmin == kWeightMinExpected && wmax == kWeightMaxExpected);
                GRAVITY_TEST_CHECK(full_src.data != nullptr && full_src.length == big_data_uri.size());
                GRAVITY_TEST_CHECK(std::string_view(rule.unicode_range).find("U+0000-00FF") != std::string_view::npos);
                saw_var_test = true;
            } else if (fam == "EotKeep") {
                const GravityStrSpan full_src = gravity_css_style_tree_font_face_src_url(styles.handle(), i);
                if (full_src.data != nullptr &&
                    std::string_view(full_src.data, full_src.length).find("good.woff2") != std::string_view::npos) {
                    saw_eot_keep_woff2 = true;
                }
            }
        }
        GRAVITY_TEST_CHECK(saw_var_test && saw_eot_keep_woff2);
        gravity_document_destroy(doc);
    }

    /* 3. OpenType normal line-height callback + CSS Inline 3 §4.2 inheritance (normal vs 0 vs length) */
    {
        static constexpr float kMockNormalLhRatio = 1.15F;
        static constexpr float kBodyFontPx = 20.0F;
        static constexpr float kHeadingFontPx = 32.0F;
        static constexpr float kExpectedBodyLhPx = 23.0F;    /* round(20 * 1.15) */
        static constexpr float kExpectedHeadingLhPx = 37.0F; /* round(32 * 1.15) */
        static constexpr float kExplicitLenLhPx = 25.0F;

        const std::string_view html =
            "<!doctype html><html><body style='font-size:20px;'>"
            "  <h1 id='h' style='font-size:32px;'>Title</h1>"
            "  <div style='line-height:0;'><span id='z' style='font-size:32px;'>Zero</span></div>"
            "  <div style='line-height:25px;'><span id='l' style='font-size:32px;'>Len</span></div>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        GravityCssResolveOptions opts = gravity_css_default_resolve_options();
        opts.viewport_width_px = kVpW;
        opts.viewport_height_px = kVpH;
        opts.measure_normal_lh_px = [](float fs, uint16_t, const char*, void*) -> float {
            return fs * kMockNormalLhRatio;
        };
        GravityStyleTree* tree = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &opts, nullptr, &tree) == GRAVITY_OK && tree != nullptr);
        const GravityComputedStyle* body_s = gravity_css_style_for_node(tree, gravity::CssSelector::parse("body").query_first(doc));
        const GravityComputedStyle* h_s = gravity_css_style_for_node(tree, gravity::CssSelector::parse("#h").query_first(doc));
        const GravityComputedStyle* z_s = gravity_css_style_for_node(tree, gravity::CssSelector::parse("#z").query_first(doc));
        const GravityComputedStyle* l_s = gravity_css_style_for_node(tree, gravity::CssSelector::parse("#l").query_first(doc));
        GRAVITY_TEST_CHECK(body_s != nullptr && std::fabs(body_s->font_size_px - kBodyFontPx) <= kTolPx &&
                           std::fabs(body_s->line_height_px - kExpectedBodyLhPx) <= kTolPx);
        GRAVITY_TEST_CHECK(h_s != nullptr && std::fabs(h_s->font_size_px - kHeadingFontPx) <= kTolPx &&
                           std::fabs(h_s->line_height_px - kExpectedHeadingLhPx) <= kTolPx);
        GRAVITY_TEST_CHECK(z_s != nullptr && std::fabs(z_s->line_height_px) <= kTolPx);
        GRAVITY_TEST_CHECK(l_s != nullptr && std::fabs(l_s->line_height_px - kExplicitLenLhPx) <= kTolPx);
        gravity_css_style_tree_destroy(tree);
        gravity_document_destroy(doc);
    }

    return 0;
}

int test_visual_parity_90_ex_cap_font_metric_callbacks() {
    static constexpr float kVpW = 800.0F;
    static constexpr float kVpH = 600.0F;
    static constexpr float kMockExRatio = 0.545F;
    static constexpr float kMockCapRatio = 0.727F;
    static constexpr float kExpectedRealEx2Px = 21.80F;
    static constexpr float kExpectedRealCap2Px = 29.08F;
    static constexpr float kExpectedAhemUnit2Px = 32.00F;
    static constexpr float kTolPx = 0.05F;

    const std::string_view html =
        "<!doctype html><html><body>"
        "  <div id='real' style='font-family:Verdana,sans-serif;font-size:20px;width:2ex;height:2cap;'></div>"
        "  <div id='ahem' style='font-family:Ahem;font-size:20px;width:2ex;height:2cap;'></div>"
        "</body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    opts.viewport_width_px = kVpW;
    opts.viewport_height_px = kVpH;
    opts.measure_ex_px = [](float fs, uint16_t, const char*, void*) -> float {
        return fs * kMockExRatio;
    };
    opts.measure_cap_px = [](float fs, uint16_t, const char*, void*) -> float {
        return fs * kMockCapRatio;
    };
    GravityStyleTree* tree = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &opts, nullptr, &tree) == GRAVITY_OK && tree != nullptr);
    const GravityComputedStyle* real_s = gravity_css_style_for_node(tree, gravity::CssSelector::parse("#real").query_first(doc));
    const GravityComputedStyle* ahem_s = gravity_css_style_for_node(tree, gravity::CssSelector::parse("#ahem").query_first(doc));
    GRAVITY_TEST_CHECK(real_s != nullptr && ahem_s != nullptr);
    GRAVITY_TEST_CHECK(real_s->width.unit == GRAVITY_LEN_PX && std::fabs(real_s->width.value - kExpectedRealEx2Px) <= kTolPx);
    GRAVITY_TEST_CHECK(real_s->height.unit == GRAVITY_LEN_PX && std::fabs(real_s->height.value - kExpectedRealCap2Px) <= kTolPx);
    GRAVITY_TEST_CHECK(ahem_s->width.unit == GRAVITY_LEN_PX && std::fabs(ahem_s->width.value - kExpectedAhemUnit2Px) <= kTolPx);
    GRAVITY_TEST_CHECK(ahem_s->height.unit == GRAVITY_LEN_PX && std::fabs(ahem_s->height.value - kExpectedAhemUnit2Px) <= kTolPx);
    gravity_css_style_tree_destroy(tree);
    gravity_document_destroy(doc);
    return 0;
}

int test_s3_t09_css_parser_selectors_and_values() {
    constexpr size_t kCanonBufCap = 256U;
    constexpr uint8_t kChannelZero = 0U;
    constexpr uint8_t kChannelFull = 255U;
    constexpr float kTestViewportW = 800.0f;
    constexpr float kTestViewportH = 600.0f;

    auto validate_prop = [&](std::string_view prop, std::string_view val, std::string& out) -> bool {
        char buf[kCanonBufCap]{};
        size_t len = 0U;
        if (!gravity_css_validate_inline_property(prop.data(), prop.size(),
                                                  val.data(), val.size(),
                                                  buf, sizeof(buf), &len)) {
            return false;
        }
        out.assign(buf, len);
        return true;
    };

    std::string canon;

    /* 1. CSS Values 4 §10.9.1: leading-dot literals and product operand sorting in relative-color calc(). */
    GRAVITY_TEST_CHECK(validate_prop("color", "rgb(from currentcolor calc(r * .5 + 10) g b)", canon));
    GRAVITY_TEST_CHECK(canon.find("0.5 * r") != std::string::npos);

    /* 2. CSS Values 5 §10.10: sibling-index() inside color()/oklch() channels and xyz -> xyz-d65 normalization. */
    GRAVITY_TEST_CHECK(validate_prop("color", "oklch(0.5 0.2 calc(sibling-index() * 30deg))", canon));
    GRAVITY_TEST_CHECK(canon.find("sibling-index()") != std::string::npos);
    GRAVITY_TEST_CHECK(validate_prop("color", "color(xyz calc(sibling-index() * 0.1) 0.2 0.3)", canon));
    GRAVITY_TEST_CHECK(canon.find("xyz-d65") != std::string::npos);
    GRAVITY_TEST_CHECK(canon.find("sibling-index()") != std::string::npos);

    /* 3. CSS Values 4 §10.2: rgb() with clamp(none, ...) / clamp(..., none) unbounded limits, rejecting none as preferred value. */
    GRAVITY_TEST_CHECK(validate_prop("color", "rgb(clamp(none, 128, 255) 128 64)", canon));
    GRAVITY_TEST_CHECK(validate_prop("color", "rgb(clamp(0, 128, none) 128 64)", canon));
    GRAVITY_TEST_CHECK(!validate_prop("color", "rgb(clamp(0, none, 255) 128 64)", canon));

    /* 4. CSS Fonts 4: oblique angle range [-90deg, 90deg], calc() font-weight in font shorthand, palette-mix(). */
    GRAVITY_TEST_CHECK(validate_prop("font", "oblique 20deg 16px sans-serif", canon));
    GRAVITY_TEST_CHECK(canon.find("oblique 20deg") != std::string::npos);
    GRAVITY_TEST_CHECK(!validate_prop("font", "oblique 91deg 16px sans-serif", canon));
    GRAVITY_TEST_CHECK(validate_prop("font", "calc(400 + 300) 16px sans-serif", canon));
    GRAVITY_TEST_CHECK(validate_prop("font-palette", "palette-mix(in oklab, 30% light, dark)", canon));
    GRAVITY_TEST_CHECK(canon == "palette-mix(light 30%, dark 70%)");

    /* 5. CSS Syntax 3 §5.4.8: EOF auto-close for mask gradients & opacity: auto rejection. */
    GRAVITY_TEST_CHECK(validate_prop("mask", "linear-gradient(red, blue", canon));
    GRAVITY_TEST_CHECK(canon.ends_with(")"));
    GRAVITY_TEST_CHECK(!validate_prop("opacity", "auto", canon));

    /* 6. CSS Writing Modes 4: text-combine-upright digits calc() integer domain [2, 4]. */
    GRAVITY_TEST_CHECK(validate_prop("text-combine-upright", "digits calc(1 + 2)", canon));
    GRAVITY_TEST_CHECK(canon == "digits 3");
    GRAVITY_TEST_CHECK(!validate_prop("text-combine-upright", "digits calc(1.5 + 1.5)", canon));
    GRAVITY_TEST_CHECK(!validate_prop("text-combine-upright", "digits calc(2 + 5)", canon));

    /* 7. CSS Images 3 §3.2.1: default linear-gradient direction / radial-gradient size+position omission & sRGB color canon. */
    GRAVITY_TEST_CHECK(validate_prop("background-image", "linear-gradient(to bottom, #ff0000, rgb(0, 0, 255))", canon));
    GRAVITY_TEST_CHECK(canon == "linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255))");
    GRAVITY_TEST_CHECK(validate_prop("background-image", "radial-gradient(farthest-corner at center, red, blue)", canon));
    GRAVITY_TEST_CHECK(canon == "radial-gradient(red, blue)");

    /* 8. CSS Values 5 §10.4: @container style() must disallow random() and random-item(). */
    {
        const std::string_view kContainerHtml =
            "<!doctype html><html><head><style>"
            "#c { container-name: box; --x: 5px; }"
            "#t { color: rgb(255, 0, 0); }"
            "@container box style(--x: random(1px, 10px)) { #t { color: rgb(0, 128, 0); } }"
            "@container box style(--x: random-item(--k, 5px, 10px)) { #t { color: rgb(0, 0, 255); } }"
            "</style></head><body><div id='c'><div id='t'></div></div></body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kContainerHtml.data(), kContainerHtml.size(), nullptr, &doc) == GRAVITY_OK);
        GravityCssResolveOptions opts = gravity_css_default_resolve_options();
        opts.viewport_width_px = kTestViewportW;
        opts.viewport_height_px = kTestViewportH;
        GravityStyleTree* tree = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &opts, nullptr, &tree) == GRAVITY_OK && tree != nullptr);
        const GravityNodeId tn = gravity::CssSelector::parse("#t").query_first(doc);
        const GravityComputedStyle* ts = gravity_css_style_for_node(tree, tn);
        GRAVITY_TEST_CHECK(ts != nullptr);
        GRAVITY_TEST_CHECK(ts->color.r == kChannelFull && ts->color.g == kChannelZero && ts->color.b == kChannelZero);
        gravity_css_style_tree_destroy(tree);
        gravity_document_destroy(doc);
    }

    /* 9. Selectors 4: live control value updates drive :placeholder-shown, :out-of-range, :invalid, and :dir(rtl). */
    {
        const std::string_view kLiveHtml =
            "<!doctype html><html><body>"
            "<input id='inp' type='number' min='1' max='10' placeholder='num' dir='auto' required>"
            "<textarea id='ta' dir='auto' placeholder='txt'></textarea>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kLiveHtml.data(), kLiveHtml.size(), nullptr, &doc) == GRAVITY_OK);
        const GravityNodeId inp = gravity::CssSelector::parse("#inp").query_first(doc);
        const GravityNodeId ta = gravity::CssSelector::parse("#ta").query_first(doc);
        GRAVITY_TEST_CHECK(inp != GRAVITY_NODE_INVALID && ta != GRAVITY_NODE_INVALID);

        const auto sel_ph = gravity::CssSelector::parse(":placeholder-shown");
        const auto sel_inv = gravity::CssSelector::parse(":invalid");
        const auto sel_oor = gravity::CssSelector::parse(":out-of-range");
        const auto sel_rtl = gravity::CssSelector::parse(":dir(rtl)");

        GRAVITY_TEST_CHECK(sel_ph.matches(doc, inp));
        GRAVITY_TEST_CHECK(sel_inv.matches(doc, inp));
        GRAVITY_TEST_CHECK(!sel_oor.matches(doc, inp));
        GRAVITY_TEST_CHECK(sel_ph.matches(doc, ta));
        GRAVITY_TEST_CHECK(!sel_rtl.matches(doc, ta));

        const std::string_view kOutOfRangeVal = "20";
        gravity_css_selectors_set_live_control_value(doc, inp, kOutOfRangeVal.data(), kOutOfRangeVal.size());
        GRAVITY_TEST_CHECK(!sel_ph.matches(doc, inp));
        GRAVITY_TEST_CHECK(sel_oor.matches(doc, inp));

        const std::string_view kHebrewAlefUtf8 = "\xD7\x90";
        gravity_css_selectors_set_live_control_value(doc, ta, kHebrewAlefUtf8.data(), kHebrewAlefUtf8.size());
        GRAVITY_TEST_CHECK(!sel_ph.matches(doc, ta));
        GRAVITY_TEST_CHECK(sel_rtl.matches(doc, ta));

        gravity_css_selectors_reset_doc_live_values(doc);
        GRAVITY_TEST_CHECK(sel_ph.matches(doc, inp));
        GRAVITY_TEST_CHECK(sel_ph.matches(doc, ta));
        GRAVITY_TEST_CHECK(!sel_rtl.matches(doc, ta));
        gravity_document_destroy(doc);
    }

    return 0;
}

int test_meta_color_scheme_overrides_prefers_color_scheme() {
    constexpr uint8_t kChannelMax = 255U;
    constexpr uint8_t kPurpleR = 128U;
    constexpr uint8_t kPurpleB = 128U;
    auto resolve_div_bg = [](std::string_view html, bool host_prefers_dark, GravityCssColor& out_bg) -> bool {
        GravityDocument* doc = nullptr;
        if (gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) != GRAVITY_OK) return false;
        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.prefers_dark_color_scheme = host_prefers_dark;
        auto st = gravity::StyleTree::resolve_document(doc, &copts);
        if (!st.valid()) {
            gravity_document_destroy(doc);
            return false;
        }
        const GravityNodeId div_node = gravity::CssSelector::parse("div").query_first(doc);
        const GravityComputedStyle* cs =
            (div_node != GRAVITY_NODE_INVALID) ? gravity_css_style_for_node(st.handle(), div_node) : nullptr;
        const bool ok = (cs != nullptr);
        if (ok) out_bg = cs->background_color;
        gravity_document_destroy(doc);
        return ok;
    };

    const std::string kDarkMeta =
        "<!doctype html><meta name='color-scheme' content='dark'>"
        "<style>div{background:blue;}@media(prefers-color-scheme:dark){div{background:purple;}}</style><div></div>";
    const std::string kLightMeta =
        "<!doctype html><meta name='color-scheme' content='light'>"
        "<style>div{background:blue;}@media(prefers-color-scheme:dark){div{background:purple;}}</style><div></div>";
    const std::string kBothMeta =
        "<!doctype html><meta name='color-scheme' content='light dark'>"
        "<style>div{background:blue;}@media(prefers-color-scheme:dark){div{background:purple;}}</style><div></div>";

    GravityCssColor c{};
    GRAVITY_TEST_CHECK(resolve_div_bg(kDarkMeta, false, c));
    GRAVITY_TEST_CHECK(c.r == kPurpleR && c.g == 0U && c.b == kPurpleB && c.a == kChannelMax);
    GRAVITY_TEST_CHECK(resolve_div_bg(kLightMeta, true, c));
    GRAVITY_TEST_CHECK(c.r == 0U && c.g == 0U && c.b == kChannelMax && c.a == kChannelMax);
    GRAVITY_TEST_CHECK(resolve_div_bg(kBothMeta, true, c));
    GRAVITY_TEST_CHECK(c.r == kPurpleR && c.g == 0U && c.b == kPurpleB && c.a == kChannelMax);
    GRAVITY_TEST_CHECK(resolve_div_bg(kBothMeta, false, c));
    GRAVITY_TEST_CHECK(c.r == 0U && c.g == 0U && c.b == kChannelMax && c.a == kChannelMax);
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
    GRAVITY_RUN_TEST(test_border_spacing_calc_and_serialization);
    GRAVITY_RUN_TEST(test_random_item_random_ua_ident_and_if_media);
    GRAVITY_RUN_TEST(test_if_bang_supports_origin_line_names_and_typed_attr_random);
    GRAVITY_RUN_TEST(test_nogrid_repeat_and_container_style_sibling_funcs);
    GRAVITY_RUN_TEST(test_incremental_reuse_autorepeat_and_logical_sizing);
    GRAVITY_RUN_TEST(test_calc_size_keyframes_append_and_contain_intrinsic_size);
    GRAVITY_RUN_TEST(test_scrollbar_gap_normal_bare_fit_content_and_font_em);
    GRAVITY_RUN_TEST(test_clamp_partial_and_grid_lanes_shorthand_properties);
    GRAVITY_RUN_TEST(test_object_position_values5_specified_and_computed);
    GRAVITY_RUN_TEST(test_calc_mix_and_random_validation_and_if_scoping);
    GRAVITY_RUN_TEST(test_custom_function_random_scoping_rules);
    GRAVITY_RUN_TEST(test_random_computed_fixed_pct_and_ua_early);
    GRAVITY_RUN_TEST(test_user_valid_invalid_modal_fullscreen_and_interaction_states);
    GRAVITY_RUN_TEST(test_transform_origin_individual_compose_and_zoom);
    GRAVITY_RUN_TEST(test_matrix_zoom_scale_and_no_double_translate_zoom);
    GRAVITY_RUN_TEST(test_anchor_gradient_cim_and_css_color45);
    GRAVITY_RUN_TEST(test_wave5_color_powerless_fonts_masking_and_shorthands);
    GRAVITY_RUN_TEST(test_wave18_shadow_clip_bg_pos_and_discrete_props);
    GRAVITY_RUN_TEST(test_faz_a_d_color_anchor_columns_and_scroll_button);
    GRAVITY_RUN_TEST(test_visual_parity_scrollbar_gutter_font_face_pseudo_and_ua);
    GRAVITY_RUN_TEST(test_visual_parity_90_ex_cap_font_metric_callbacks);
    GRAVITY_RUN_TEST(test_s3_t09_css_parser_selectors_and_values);
    GRAVITY_RUN_TEST(test_meta_color_scheme_overrides_prefers_color_scheme);
    GRAVITY_TEST_SUMMARY();
}
