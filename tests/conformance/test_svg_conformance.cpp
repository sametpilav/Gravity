#include "gravity/gravity.hpp"
#include "gravity/codecs/codecs.h"
#ifdef GRAVITY_HAVE_QUICKJS
#include "gravity/adapters/script_quickjs.h"
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kViewportW = 800U;
constexpr uint32_t kViewportH = 600U;
constexpr size_t kRgbaStride = 4U;
constexpr uint32_t kMaxSvgDocBytes = 2U * 1024U * 1024U;
constexpr double kPercentScale = 100.0;
#ifdef GRAVITY_HAVE_QUICKJS
constexpr size_t kQuickJsMemBytes = 32U * 1024U * 1024U;
constexpr uint32_t kQuickJsTimeoutMs = 2500U;
constexpr uint64_t kScriptTickMs = 16U;
constexpr int kScriptMaxTicks = 12;
constexpr int kTestRenderedExtraTicks = 4;
constexpr int kReftestWaitMaxTicks = 40;
constexpr std::string_view kTestRenderedShimJs =
    "<script>requestAnimationFrame(function(){requestAnimationFrame(function(){"
    "if(document&&document.documentElement&&document.documentElement.dispatchEvent){"
    "document.documentElement.dispatchEvent(new Event('TestRendered'));"
    "}});});</script>";
constexpr std::string_view kReftestWaitShimJs =
    "function takeScreenshot(){ if(document&&document.documentElement)document.documentElement.classList.remove('reftest-wait'); }\n"
    "function takeScreenshotDelayed(ms){ setTimeout(takeScreenshot, ms||0); }\n"
    "function waitForAtLeastOneFrame(){ return new Promise(function(r){ requestAnimationFrame(function(){ requestAnimationFrame(function(){ r(); }); }); }); }\n";
constexpr std::string_view kTestDriverVendorShimJs =
    "function _GravityActions() { this._ops = []; }\n"
    "_GravityActions.prototype.pointerMove = function(x, y, opts) {\n"
    "  let ox = 0, oy = 0;\n"
    "  if (opts && opts.origin && typeof opts.origin === 'object' && opts.origin.getBoundingClientRect) {\n"
    "    const r = opts.origin.getBoundingClientRect(); ox = r.left || 0; oy = r.top || 0;\n"
    "  }\n"
    "  this._ops.push(['pointerMove', (x || 0) + ox, (y || 0) + oy]);\n"
    "  return this;\n"
    "};\n"
    "_GravityActions.prototype.pointerDown = function() { this._ops.push(['pointerDown', 0, 0]); return this; };\n"
    "_GravityActions.prototype.pointerUp = function() { this._ops.push(['pointerUp', 0, 0]); return this; };\n"
    "_GravityActions.prototype.send = function() {\n"
    "  for (const op of this._ops) console.log('__GRAVITY_ACTION__:' + op[0] + ':' + op[1] + ':' + op[2]);\n"
    "  return Promise.resolve();\n"
    "};\n"
    "window.test_driver = window.test_driver || { Actions: _GravityActions };\n"
    "window.test_driver_internal = Object.assign(window.test_driver_internal || {}, {\n"
    "  action_sequence: function(actions) {\n"
    "    const a = new _GravityActions();\n"
    "    for (const src of (actions || [])) {\n"
    "      if (!src || !src.actions) continue;\n"
    "      for (const op of src.actions) {\n"
    "        if (op.type === 'pointerMove') a.pointerMove(op.x, op.y, op);\n"
    "        else if (op.type === 'pointerDown') a.pointerDown();\n"
    "        else if (op.type === 'pointerUp') a.pointerUp();\n"
    "      }\n"
    "    }\n"
    "    return a.send();\n"
    "  }\n"
    "});\n";
#endif

struct RunnerOptions {
    std::string category_filter;
    std::string trace_pattern;
    std::string report_json;
    size_t jobs = 0U;
    double min_pct = 0.0;
    double min_non_blank_pct = 0.0;
    bool strict = false;
    bool summary_fails = false;
    bool summary_blanks = false;
    bool exclude_animations = false;
};

struct FuzzySpec {
    int max_diff_channel = 0;
    size_t max_diff_pixels = 0U;
};

struct SvgReftestCase {
    std::string category;
    std::string rel_path;
    fs::path test_path;
    fs::path ref_path;
    bool is_mismatch = false;
    FuzzySpec fuzzy{};
};

struct SvgReftestOutcome {
    size_t index = 0U;
    bool passed = false;
    bool render_ok = false;
    bool test_has_ink = false;
    bool ref_has_ink = false;
    size_t diff_pixels = 0U;
    int max_ch_diff = 0;
    std::string note;
};

std::string ascii_lower(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
    return out;
}

bool contains_ci(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (size_t i = 0U; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (size_t j = 0U; j < needle.size(); ++j) {
            char a = hay[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
            if (a != b) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

std::string substitute_wpt_sub(std::string s) {
    auto rep = [&](std::string_view from, std::string_view to) {
        size_t p = 0U;
        while ((p = s.find(from, p)) != std::string::npos) {
            s.replace(p, from.size(), to);
            p += to.size();
        }
    };
    rep("{{hosts[alt][]}}", "alt.web-platform.test");
    rep("{{hosts[][www]}}", "www.web-platform.test");
    rep("{{host}}", "web-platform.test");
    rep(":{{ports[https][0]}}", "");
    rep(":{{ports[http][0]}}", "");
    rep("{{ports[https][0]}}", "443");
    rep("{{ports[http][0]}}", "80");
    return s;
}

bool read_file_text(const fs::path& p, std::string& out) {
    std::error_code ec;
    const auto sz = fs::file_size(p, ec);
    if (ec || sz > kMaxSvgDocBytes) return false;
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return false;
    out.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return true;
}

std::string extract_attr_ci(std::string_view tag, std::string_view attr_lower) {
    size_t pos = 0U;
    while (pos < tag.size()) {
        while (pos < tag.size() &&
               (tag[pos] == ' ' || tag[pos] == '\t' || tag[pos] == '\r' || tag[pos] == '\n' ||
                tag[pos] == '<' || tag[pos] == '/')) {
            ++pos;
        }
        if (pos >= tag.size() || tag[pos] == '>') break;
        const size_t ns = pos;
        while (pos < tag.size() && tag[pos] != '=' && tag[pos] != ' ' && tag[pos] != '\t' &&
               tag[pos] != '\r' && tag[pos] != '\n' && tag[pos] != '>') {
            ++pos;
        }
        const std::string_view name = tag.substr(ns, pos - ns);
        while (pos < tag.size() && (tag[pos] == ' ' || tag[pos] == '\t')) ++pos;
        std::string val;
        if (pos < tag.size() && tag[pos] == '=') {
            ++pos;
            while (pos < tag.size() && (tag[pos] == ' ' || tag[pos] == '\t')) ++pos;
            if (pos < tag.size() && (tag[pos] == '"' || tag[pos] == '\'')) {
                const char q = tag[pos++];
                const size_t vs = pos;
                while (pos < tag.size() && tag[pos] != q) ++pos;
                val.assign(tag.substr(vs, pos - vs));
                if (pos < tag.size() && tag[pos] == q) ++pos;
            } else {
                const size_t vs = pos;
                while (pos < tag.size() && tag[pos] != ' ' && tag[pos] != '\t' &&
                       tag[pos] != '\r' && tag[pos] != '\n' && tag[pos] != '>') {
                    ++pos;
                }
                val.assign(tag.substr(vs, pos - vs));
            }
        }
        if (ascii_lower(name) == attr_lower) return val;
    }
    return {};
}

bool rel_has_token(std::string_view rel_val, std::string_view tok_lower) noexcept {
    size_t i = 0U;
    while (i < rel_val.size()) {
        while (i < rel_val.size() && std::isspace(static_cast<unsigned char>(rel_val[i]))) ++i;
        const size_t s = i;
        while (i < rel_val.size() && !std::isspace(static_cast<unsigned char>(rel_val[i]))) ++i;
        if (i > s && ascii_lower(rel_val.substr(s, i - s)) == tok_lower) return true;
    }
    return false;
}

int parse_fuzzy_upper(std::string_view expr) noexcept {
    const size_t dash = expr.find('-');
    const std::string_view num = (dash != std::string_view::npos) ? expr.substr(dash + 1U) : expr;
    int val = 0;
    bool any = false;
    for (char ch : num) {
        if (ch >= '0' && ch <= '9') {
            val = val * 10 + (ch - '0');
            any = true;
        }
    }
    return any ? val : 0;
}

struct ParsedLinkSpec {
    std::string match_href;
    std::string mismatch_href;
    FuzzySpec fuzzy{};
};

ParsedLinkSpec parse_reftest_metadata(std::string_view src) {
    ParsedLinkSpec out{};
    size_t pos = 0U;
    while (pos < src.size()) {
        const size_t lt = src.find('<', pos);
        if (lt == std::string_view::npos) break;
        const size_t gt = src.find('>', lt);
        if (gt == std::string_view::npos) break;
        const std::string_view tag = src.substr(lt, gt - lt + 1U);
        /* Extract XML/HTML tag local name, supporting optional namespace prefix (e.g. <html:link>). */
        size_t ns_end = 1U;
        while (ns_end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[ns_end])) &&
               tag[ns_end] != '>' && tag[ns_end] != '/') {
            ++ns_end;
        }
        std::string_view full_name = tag.substr(1U, ns_end - 1U);
        if (const size_t colon = full_name.find(':'); colon != std::string_view::npos) {
            full_name = full_name.substr(colon + 1U);
        }
        const std::string local_low = ascii_lower(full_name);
        if (local_low == "link") {
            const std::string rel = extract_attr_ci(tag, "rel");
            const std::string href = extract_attr_ci(tag, "href");
            if (!href.empty()) {
                if (out.match_href.empty() && rel_has_token(rel, "match")) {
                    out.match_href = href;
                } else if (out.mismatch_href.empty() && rel_has_token(rel, "mismatch")) {
                    out.mismatch_href = href;
                }
            }
        } else if (local_low == "meta" &&
                   ascii_lower(extract_attr_ci(tag, "name")) == "fuzzy") {
            const std::string low = ascii_lower(extract_attr_ci(tag, "content"));
            const bool has_keys = (low.find("maxdifference=") != std::string::npos) ||
                                  (low.find("totalpixels=") != std::string::npos);
            if (has_keys) {
                if (const size_t md = low.find("maxdifference="); md != std::string::npos) {
                    const size_t end = low.find_first_of("; \t", md + 14U);
                    out.fuzzy.max_diff_channel = std::max(
                        out.fuzzy.max_diff_channel,
                        parse_fuzzy_upper(std::string_view(low).substr(
                            md + 14U, end == std::string::npos ? std::string_view::npos : end - (md + 14U))));
                }
                if (const size_t tp = low.find("totalpixels="); tp != std::string::npos) {
                    const size_t end = low.find_first_of("; \t", tp + 12U);
                    out.fuzzy.max_diff_pixels = std::max(
                        out.fuzzy.max_diff_pixels,
                        static_cast<size_t>(parse_fuzzy_upper(std::string_view(low).substr(
                            tp + 12U, end == std::string::npos ? std::string_view::npos : end - (tp + 12U)))));
                }
            } else {
                /* Official WPT shorthand: "maxDiff;totalPixels" (optional ranges like "0-1;0-50"). */
                const size_t semi = low.find(';');
                if (semi != std::string::npos) {
                    out.fuzzy.max_diff_channel = std::max(
                        out.fuzzy.max_diff_channel,
                        parse_fuzzy_upper(std::string_view(low).substr(0U, semi)));
                    out.fuzzy.max_diff_pixels = std::max(
                        out.fuzzy.max_diff_pixels,
                        static_cast<size_t>(parse_fuzzy_upper(std::string_view(low).substr(semi + 1U))));
                }
            }
        }
        pos = gt + 1U;
    }
    return out;
}

bool is_skip_dir(const std::string& name_lower) noexcept {
    return name_lower == "support" || name_lower == "resources" || name_lower == "reference" ||
           name_lower == "references" || name_lower == "ref" || name_lower == "tools" ||
           name_lower == "metadata" || name_lower == "expected";
}

bool is_ref_filename(const std::string& name_lower) noexcept {
    return name_lower.find("-ref.") != std::string::npos ||
           name_lower.find("-notref.") != std::string::npos ||
           name_lower.find("_ref.") != std::string::npos ||
           name_lower.find("_notref.") != std::string::npos;
}

std::vector<SvgReftestCase> discover_svg_reftests(const fs::path& wpt_svg_dir,
                                                  const RunnerOptions& opts) {
    std::vector<SvgReftestCase> cases;
    std::error_code ec;
    if (!fs::is_directory(wpt_svg_dir, ec)) return cases;

    std::vector<fs::path> categories;
    for (const auto& entry : fs::directory_iterator(wpt_svg_dir, ec)) {
        if (!entry.is_directory(ec)) continue;
        const std::string cat = entry.path().filename().string();
        const std::string cat_low = ascii_lower(cat);
        if (is_skip_dir(cat_low)) continue;
        if (opts.exclude_animations && cat_low == "animations") continue;
        if (!opts.category_filter.empty() && cat_low != ascii_lower(opts.category_filter)) continue;
        categories.push_back(entry.path());
    }
    std::sort(categories.begin(), categories.end());

    const fs::path wpt_root = wpt_svg_dir.parent_path();
    for (const fs::path& cat_dir : categories) {
        const std::string cat_name = cat_dir.filename().string();
        std::vector<fs::path> files;
        fs::recursive_directory_iterator it(cat_dir, fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;
        for (; it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            const fs::path p = it->path();
            const std::string fname_low = ascii_lower(p.filename().string());
            if (it->is_directory(ec)) {
                if (is_skip_dir(fname_low)) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            const std::string ext = ascii_lower(p.extension().string());
            if (ext != ".html" && ext != ".htm" && ext != ".xhtml" && ext != ".svg") continue;
            if (is_ref_filename(fname_low)) continue;
            files.push_back(p);
        }
        std::sort(files.begin(), files.end());

        for (const fs::path& fpath : files) {
            const std::string rel = fs::relative(fpath, wpt_svg_dir, ec).generic_string();
            if (!opts.trace_pattern.empty() && !contains_ci(rel, opts.trace_pattern)) continue;
            std::string txt;
            if (!read_file_text(fpath, txt)) continue;
            const ParsedLinkSpec spec = parse_reftest_metadata(txt);
            const bool is_mismatch = spec.match_href.empty() && !spec.mismatch_href.empty();
            const std::string& href = is_mismatch ? spec.mismatch_href : spec.match_href;
            if (href.empty()) continue;
            std::string clean_href = href;
            if (const size_t q = clean_href.find_first_of("?#"); q != std::string::npos) {
                clean_href.resize(q);
            }
            const fs::path ref_path = clean_href.starts_with("/")
                                          ? (wpt_root / clean_href.substr(1U)).lexically_normal()
                                          : (fpath.parent_path() / clean_href).lexically_normal();
            if (!fs::is_regular_file(ref_path, ec)) continue;
            cases.push_back(SvgReftestCase{cat_name, rel, fpath, ref_path, is_mismatch, spec.fuzzy});
        }
    }
    return cases;
}

std::string strip_xml_decl(std::string_view src) {
    size_t pos = 0U;
    if (src.size() >= 3U && static_cast<unsigned char>(src[0]) == 0xEFU &&
        static_cast<unsigned char>(src[1]) == 0xBBU && static_cast<unsigned char>(src[2]) == 0xBFU) {
        pos = 3U;
    }
    while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) ++pos;
    if (src.substr(pos).starts_with("<?xml")) {
        const size_t end = src.find("?>", pos);
        if (end != std::string_view::npos) pos = end + 2U;
    }
    return std::string(src.substr(pos));
}

std::string strip_svg_metadata_links(std::string xml) {
    /* Strip <metadata>...</metadata> blocks and <html:link>/<html:meta> reftest tags so HTML5
       foreign-content rules don't prematurely close <svg> before parsing its shape children. */
    auto remove_tag_blocks = [](std::string& s, std::string_view open_pat, std::string_view close_pat) {
        size_t pos = 0U;
        while (pos < s.size()) {
            const size_t st = s.find(open_pat, pos);
            if (st == std::string::npos) break;
            const size_t en = s.find(close_pat, st);
            if (en == std::string::npos) break;
            s.erase(st, (en + close_pat.size()) - st);
            pos = st;
        }
    };
    remove_tag_blocks(xml, "<metadata", "</metadata>");
    /* Keep <![CDATA[...]]> intact: WHATWG §13.2.5.42 natively parses CDATA sections inside <svg> foreign content. */
    for (std::string_view self_tag : {"<html:link", "<html:meta", "<xhtml:link", "<xhtml:meta"}) {
        size_t pos = 0U;
        while (pos < xml.size()) {
            const size_t st = xml.find(self_tag, pos);
            if (st == std::string::npos) break;
            const size_t gt = xml.find('>', st);
            if (gt == std::string::npos) break;
            xml.erase(st, gt - st + 1U);
            pos = st;
        }
    }
    /* Normalize XML <script href="..."/> and <h:script src="..."/> for HTML5 script execution. */
    for (std::string_view stag : {"<h:script", "<html:script", "<script"}) {
        size_t pos = 0U;
        while (pos < xml.size()) {
            const size_t st = xml.find(stag, pos);
            if (st == std::string::npos) break;
            const size_t gt = xml.find('>', st);
            if (gt == std::string::npos) break;
            std::string open = xml.substr(st, gt - st + 1U);
            if (stag != "<script") {
                open.replace(0U, stag.size(), "<script");
            }
            if (open.find(" src=") == std::string::npos) {
                const size_t hf = open.find(" href=");
                if (hf != std::string::npos) open.replace(hf, 6U, " src=");
                const size_t xhf = open.find(" xlink:href=");
                if (xhf != std::string::npos) open.replace(xhf, 12U, " src=");
            }
            if (open.size() >= 2U && open[open.size() - 2U] == '/') {
                open.replace(open.size() - 2U, 2U, "></script>");
            }
            xml.replace(st, gt - st + 1U, open);
            pos = st + open.size();
        }
    }
    {
        size_t pos = 0U;
        for (std::string_view ctag : {"</h:script>", "</html:script>"}) {
            pos = 0U;
            while ((pos = xml.find(ctag, pos)) != std::string::npos) {
                xml.replace(pos, ctag.size(), "</script>");
                pos += 9U;
            }
        }
    }
    return xml;
}

struct LocalWptTransportCtx {
    fs::path wpt_root;
};

struct LocalWptRespHolder {
    std::string body;
    std::string ct;
    GravityHttpHeaderView hdr[2]{};
};

GravityStatus local_wpt_execute(const GravityTransportRequest* req,
                                GravityTransportResponse* out_resp,
                                void* user_ctx) {
    if (req == nullptr || out_resp == nullptr || user_ctx == nullptr || req->url == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    auto* ctx = static_cast<LocalWptTransportCtx*>(user_ctx);
    const GravityStrSpan href = gravity_url_href(req->url);
    if (href.data == nullptr || href.length == 0U) return GRAVITY_ERR_NOT_FOUND;
    std::string url(href.data, href.length);
    if (const size_t h = url.find('#'); h != std::string::npos) url.resize(h);
    const bool send_acao_star =
        (url.find("pipe=header(Access-Control-Allow-Origin,*)") != std::string::npos);
    if (const size_t q = url.find('?'); q != std::string::npos) url.resize(q);
    constexpr std::string_view kHttpPrefix = "http://web-platform.test/";
    constexpr std::string_view kWwwHttpPrefix = "http://www.web-platform.test/";
    constexpr std::string_view kHttpsPrefix = "https://web-platform.test/";
    constexpr std::string_view kAltHttpsPrefix = "https://alt.web-platform.test/";
    std::string rel;
    if (url.starts_with(kHttpPrefix)) {
        rel = url.substr(kHttpPrefix.size());
    } else if (url.starts_with(kWwwHttpPrefix)) {
        rel = url.substr(kWwwHttpPrefix.size());
    } else if (url.starts_with(kHttpsPrefix)) {
        rel = url.substr(kHttpsPrefix.size());
    } else if (url.starts_with(kAltHttpsPrefix)) {
        rel = url.substr(kAltHttpsPrefix.size());
    } else {
        return GRAVITY_ERR_NOT_FOUND;
    }
#ifdef GRAVITY_HAVE_QUICKJS
    if (rel == "common/reftest-wait.js" || rel == "common/rendering-utils.js" ||
        rel == "resources/testdriver.js" || rel == "resources/testdriver-actions.js" ||
        rel == "resources/testdriver-vendor.js") {
        auto* holder = new LocalWptRespHolder();
        const bool is_td = rel.starts_with("resources/testdriver");
        holder->body.assign(is_td ? kTestDriverVendorShimJs : kReftestWaitShimJs);
        holder->ct = "application/javascript";
        holder->hdr[0] = GravityHttpHeaderView{{"Content-Type", 12U}, {holder->ct.data(), holder->ct.size()}};
        out_resp->status_code = 200U;
        out_resp->body = reinterpret_cast<uint8_t*>(holder->body.data());
        out_resp->body_len = holder->body.size();
        out_resp->headers = holder->hdr;
        out_resp->header_count = 1U;
        out_resp->release_ctx = holder;
        out_resp->release = [](GravityTransportResponse* r, void* rctx) {
            if (rctx != nullptr) delete static_cast<LocalWptRespHolder*>(rctx);
            if (r != nullptr) r->release_ctx = nullptr;
        };
        return GRAVITY_OK;
    }
#endif
    std::error_code ec;
    const fs::path target = (ctx->wpt_root / rel).lexically_normal();
    const std::string root_s = ctx->wpt_root.lexically_normal().generic_string();
    const std::string targ_s = target.generic_string();
    if (!targ_s.starts_with(root_s) || !fs::is_regular_file(target, ec)) {
        return GRAVITY_ERR_NOT_FOUND;
    }
    auto* holder = new LocalWptRespHolder();
    std::ifstream ifs(target, std::ios::binary);
    if (!ifs) {
        delete holder;
        return GRAVITY_ERR_NOT_FOUND;
    }
    holder->body.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (target.filename().string().find(".sub.") != std::string::npos) {
        holder->body = substitute_wpt_sub(std::move(holder->body));
    }
    const std::string ext = ascii_lower(target.extension().string());
    if (ext == ".svg") holder->ct = "image/svg+xml";
    else if (ext == ".png") holder->ct = "image/png";
    else if (ext == ".gif") holder->ct = "image/gif";
    else if (ext == ".jpg" || ext == ".jpeg") holder->ct = "image/jpeg";
    else if (ext == ".webp") holder->ct = "image/webp";
    else if (ext == ".css") holder->ct = "text/css";
    else if (ext == ".js") holder->ct = "application/javascript";
    else if (ext == ".html" || ext == ".htm") holder->ct = "text/html";
    else holder->ct = "application/octet-stream";

    holder->hdr[0] = GravityHttpHeaderView{{"Content-Type", 12U}, {holder->ct.data(), holder->ct.size()}};
    size_t hdr_cnt = 1U;
    if (send_acao_star) {
        holder->hdr[1] = GravityHttpHeaderView{{"Access-Control-Allow-Origin", 27U}, {"*", 1U}};
        hdr_cnt = 2U;
    }
    out_resp->status_code = 200U;
    out_resp->body = reinterpret_cast<uint8_t*>(holder->body.data());
    out_resp->body_len = holder->body.size();
    out_resp->headers = holder->hdr;
    out_resp->header_count = hdr_cnt;
    out_resp->release_ctx = holder;
    out_resp->release = [](GravityTransportResponse* r, void* rctx) {
        if (rctx != nullptr) {
            delete static_cast<LocalWptRespHolder*>(rctx);
        }
        if (r != nullptr) {
            r->release_ctx = nullptr;
        }
    };
    return GRAVITY_OK;
}

bool render_svg_doc(gravity::BuiltinCodecs& codecs,
                    const fs::path& wpt_root,
                    const fs::path& doc_path,
                    std::vector<uint8_t>& out_rgba,
                    std::string& out_err) {
    std::string raw;
    if (!read_file_text(doc_path, raw)) {
        out_err = "read_failed";
        return false;
    }
    if (doc_path.filename().string().find(".sub.") != std::string::npos) {
        raw = substitute_wpt_sub(std::move(raw));
    }

    const std::string ext = ascii_lower(doc_path.extension().string());
    const bool raw_has_script = contains_ci(raw, "<script") || contains_ci(raw, "onload=") ||
                                contains_ci(raw, "onbegin=") || contains_ci(raw, "onend=");
    std::string html;
    if (ext == ".svg") {
        std::string xml = strip_svg_metadata_links(strip_xml_decl(raw));
        html.reserve(xml.size() + 512U);
        html.append(
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
            "html,body{margin:0;padding:0;background:#ffffff;overflow:hidden;width:800px;height:600px;}"
            "svg{display:block;}"
            "</style>");
        if (raw_has_script) {
            html.append(
                "<script>try{const _ode=Object.getOwnPropertyDescriptor(document,'documentElement');"
                "if(!_ode||_ode.configurable){Object.defineProperty(document,'documentElement',{configurable:true,"
                "get(){return document.querySelector('svg')||(_ode&&_ode.get?_ode.get.call(this):null);}});}}catch(_e){}"
                "if(document.documentElement||true){const _svgRoot=()=>{return document.querySelector('svg');};"
                "const _origQ=document.querySelector.bind(document);"
                "document.querySelector=function(s){return(s===':root')?(_origQ('svg')||_origQ(s)):_origQ(s);};"
                "const _ensureSvgShims=function(el){if(!el)return;"
                "if(!el.createSVGTransform){el.createSVGTransform=function(){const s=_svgRoot();"
                "return s&&s.createSVGTransform?s.createSVGTransform():{type:1,matrix:{a:1,b:0,c:0,d:1,e:0,f:0},"
                "setTranslate(x,y){this._raw='translate('+x+','+y+')';},setScale(x,y){this._raw='scale('+x+','+y+')';},"
                "setRotate(a){this._raw='rotate('+a+')';}};};}"
                "['setCurrentTime','getCurrentTime','pauseAnimations','unpauseAnimations','animationsPaused'].forEach(function(fn){"
                "if(!el[fn]){el[fn]=function(){const s=_svgRoot();return s&&s[fn]?s[fn].apply(s,arguments):undefined;};}});"
                "if(!Object.getOwnPropertyDescriptor(el,'currentScale')){"
                "Object.defineProperty(el,'currentScale',{configurable:true,get(){const s=_svgRoot();return s?s.currentScale:1;},"
                "set(v){const s=_svgRoot();if(s)s.currentScale=v;}});}};"
                "_ensureSvgShims(document.documentElement);}</script>");
        }
        html.append("</head><body>");
        /* Ensure root <svg> fills WPT 800x600 viewport when width/height are omitted or percentage. */
        const size_t svg_pos = xml.find("<svg");
        const size_t svg_gt = (svg_pos != std::string::npos) ? xml.find('>', svg_pos) : std::string::npos;
        if (svg_pos != std::string::npos && svg_gt != std::string::npos) {
            std::string open_tag = xml.substr(svg_pos, svg_gt - svg_pos + 1U);
            const std::string w_attr = extract_attr_ci(open_tag, "width");
            const std::string h_attr = extract_attr_ci(open_tag, "height");
            const std::string st_attr = ascii_lower(extract_attr_ci(open_tag, "style"));
            const bool style_has_w = st_attr.find("width") != std::string::npos;
            const bool style_has_h = st_attr.find("height") != std::string::npos;
            std::string inject;
            if (w_attr.empty() && !style_has_w) {
                inject.append(" width=\"800\"");
            }
            if (h_attr.empty() && !style_has_h) {
                inject.append(" height=\"600\"");
            }
            if (!inject.empty()) {
                const bool self_close = open_tag.size() >= 2U && open_tag[open_tag.size() - 2U] == '/';
                const size_t ins = self_close ? (open_tag.size() - 2U) : (open_tag.size() - 1U);
                open_tag.insert(ins, inject);
                xml.replace(svg_pos, svg_gt - svg_pos + 1U, open_tag);
            }
        }
        html.append(xml);
        html.append("</body></html>");
    } else {
        html = std::move(raw);
    }

    LocalWptTransportCtx tp_ctx{wpt_root};
    gravity::BuiltinCodecs svg_font_codecs;
    gravity::BuiltinCodecs* active_codecs = &codecs;
    if (html.find("FreeSans.woff") != std::string::npos) {
        static const std::vector<uint8_t> kFreeSansBytes = [&]() {
            std::vector<uint8_t> buf;
            const fs::path fp = wpt_root / "svg" / "import" / "woffs" / "FreeSans.woff";
            std::ifstream ifs(fp, std::ios::binary);
            if (ifs) {
                buf.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
            return buf;
        }();
        if (!kFreeSansBytes.empty() &&
            svg_font_codecs.load_font(std::span<const uint8_t>(kFreeSansBytes)) == GRAVITY_OK) {
            active_codecs = &svg_font_codecs;
        }
    } else if (html.find("/fonts/ahem.css") != std::string::npos) {
        static const std::vector<uint8_t> kAhemBytes = [&]() {
            std::vector<uint8_t> buf;
            const fs::path fp = wpt_root / "fonts" / "Ahem.ttf";
            std::ifstream ifs(fp, std::ios::binary);
            if (ifs) {
                buf.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
            return buf;
        }();
        if (!kAhemBytes.empty() &&
            svg_font_codecs.load_font(std::span<const uint8_t>(kAhemBytes)) == GRAVITY_OK) {
            active_codecs = &svg_font_codecs;
        }
    }
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.image_port = active_codecs->image_port();
    cfg.glyph_port = active_codecs->glyph_port();
    cfg.text_port = active_codecs->text_port();
    cfg.transport.user_ctx = &tp_ctx;
    cfg.transport.execute = local_wpt_execute;

    std::error_code rel_ec;
    const std::string doc_rel = fs::relative(doc_path, wpt_root, rel_ec).generic_string();
    const std::string base_url = rel_ec ? std::string{} : ("http://web-platform.test/" + doc_rel);

    const bool has_script = raw_has_script;
#ifdef GRAVITY_HAVE_QUICKJS
    GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    qcfg.memory_limit_bytes = kQuickJsMemBytes;
    qcfg.eval_timeout_ms = kQuickJsTimeoutMs;
    qcfg.enable_console_capture = true;
    gravity::QuickJsRuntime qjs(&qcfg);
    if (has_script && qjs.valid()) {
        cfg.script_port = qjs.port();
    }
#else
    (void)has_script;
#endif
    auto page = gravity::Page::create(&cfg);
    if (!page.valid()) {
        out_err = "page_init_failed";
        return false;
    }
    if (has_script && (html.find("waitForAtLeastOneFrame") != std::string::npos ||
                       html.find("takeScreenshot") != std::string::npos) &&
        ext == ".svg") {
        const std::string shim = std::string("<script>") + std::string(kReftestWaitShimJs) + "</script>";
        const size_t body_end = html.rfind("</body>");
        if (body_end != std::string::npos) {
            html.insert(body_end, shim);
        } else {
            html.append(shim);
        }
    }
    if (has_script && html.find("TestRendered") != std::string::npos) {
        const size_t body_end = html.rfind("</body>");
        if (body_end != std::string::npos) {
            html.insert(body_end, kTestRenderedShimJs);
        } else {
            html.append(kTestRenderedShimJs);
        }
    }
    const GravityStatus lst = page.load_html(html, base_url);
    if (lst != GRAVITY_OK) {
        out_err = "load_failed";
        return false;
    }
#ifdef GRAVITY_HAVE_QUICKJS
    if (has_script && qjs.valid()) {
        const bool has_reftest_wait = (html.find("reftest-wait") != std::string::npos);
        const int max_ticks = has_reftest_wait ? kReftestWaitMaxTicks : (kScriptMaxTicks + kTestRenderedExtraTicks);
        size_t dispatched_actions = 0U;
        float last_x = 0.0F, last_y = 0.0F;
        bool pointer_down = false;
        for (int ti = 0; ti < max_ticks; ++ti) {
            (void)page.tick(kScriptTickMs);
            const std::string_view clog = qjs.console_log();
            size_t scan = 0U;
            size_t seen = 0U;
            bool any_new = false;
            while ((scan = clog.find("__GRAVITY_ACTION__:", scan)) != std::string_view::npos) {
                const size_t ls = scan + 19U;
                const size_t le = clog.find('\n', ls);
                const std::string_view line = (le == std::string_view::npos)
                                                  ? clog.substr(ls)
                                                  : clog.substr(ls, le - ls);
                scan = (le == std::string_view::npos) ? clog.size() : le + 1U;
                if (seen++ < dispatched_actions) continue;
                const size_t c1 = line.find(':');
                const size_t c2 = (c1 != std::string_view::npos) ? line.find(':', c1 + 1U) : std::string_view::npos;
                if (c1 == std::string_view::npos || c2 == std::string_view::npos) continue;
                const std::string_view kind = line.substr(0U, c1);
                const float ax = std::strtof(std::string(line.substr(c1 + 1U, c2 - c1 - 1U)).c_str(), nullptr);
                const float ay = std::strtof(std::string(line.substr(c2 + 1U)).c_str(), nullptr);
                GravityPointerEvent pev{};
                if (kind == "pointerMove") {
                    last_x = ax; last_y = ay;
                    pev.kind = GRAVITY_POINTER_MOVE;
                    pev.x_px = last_x; pev.y_px = last_y;
                    (void)gravity_page_dispatch_pointer_event(page.handle(), &pev);
                    any_new = true;
                } else if (kind == "pointerDown") {
                    pointer_down = true;
                    pev.kind = GRAVITY_POINTER_DOWN;
                    pev.x_px = last_x; pev.y_px = last_y;
                    (void)gravity_page_dispatch_pointer_event(page.handle(), &pev);
                    any_new = true;
                } else if (kind == "pointerUp") {
                    pev.kind = GRAVITY_POINTER_UP;
                    pev.x_px = last_x; pev.y_px = last_y;
                    (void)gravity_page_dispatch_pointer_event(page.handle(), &pev);
                    if (pointer_down) {
                        pev.kind = GRAVITY_POINTER_CLICK;
                        (void)gravity_page_dispatch_pointer_event(page.handle(), &pev);
                        pointer_down = false;
                    }
                    any_new = true;
                }
            }
            dispatched_actions = seen;
            if (any_new) {
                (void)page.tick(kScriptTickMs);
            }
        }
        const std::string jerr(qjs.last_error());
        if (!jerr.empty()) {
            out_err = "js:" + jerr.substr(0U, 80U);
        }
    }
#endif
    size_t fb_bytes = 0U;
    const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    const size_t expect = static_cast<size_t>(kViewportW) * kViewportH * kRgbaStride;
    if (fb == nullptr || fb_bytes < expect) {
        out_err = "empty_fb";
        return false;
    }
    out_rgba.assign(fb, fb + expect);
    return true;
}

SvgReftestOutcome evaluate_case(gravity::BuiltinCodecs& codecs,
                                const fs::path& wpt_root,
                                size_t idx,
                                const SvgReftestCase& tc) {
    SvgReftestOutcome out{};
    out.index = idx;
    std::vector<uint8_t> a, b;
    std::string err_a, err_b;
    if (!render_svg_doc(codecs, wpt_root, tc.test_path, a, err_a)) {
        out.note = "test:" + err_a;
        return out;
    }
    if (!err_a.empty()) out.note = err_a;
    if (!render_svg_doc(codecs, wpt_root, tc.ref_path, b, err_b)) {
        out.note = "ref:" + err_b;
        return out;
    }
    out.render_ok = true;
    const size_t total_px = static_cast<size_t>(kViewportW) * kViewportH;
    size_t diff_px = 0U;
    int max_ch = 0;
    bool ink_a = false;
    bool ink_b = false;
    int first_x = -1, first_y = -1;
    for (size_t i = 0U; i < total_px; ++i) {
        const size_t o = i * kRgbaStride;
        if (!ink_a && (a[o + 0U] != 255U || a[o + 1U] != 255U || a[o + 2U] != 255U)) ink_a = true;
        if (!ink_b && (b[o + 0U] != 255U || b[o + 1U] != 255U || b[o + 2U] != 255U)) ink_b = true;
        const int dr = std::abs(static_cast<int>(a[o + 0U]) - static_cast<int>(b[o + 0U]));
        const int dg = std::abs(static_cast<int>(a[o + 1U]) - static_cast<int>(b[o + 1U]));
        const int db = std::abs(static_cast<int>(a[o + 2U]) - static_cast<int>(b[o + 2U]));
        const int da = std::abs(static_cast<int>(a[o + 3U]) - static_cast<int>(b[o + 3U]));
        const int m = std::max({dr, dg, db, da});
        if (m > 0) {
            if (first_x < 0) {
                first_x = static_cast<int>(i % kViewportW);
                first_y = static_cast<int>(i / kViewportW);
            }
            ++diff_px;
            if (m > max_ch) max_ch = m;
        }
    }
    if (first_x >= 0) {
        const size_t fo = (static_cast<size_t>(first_y) * kViewportW + static_cast<size_t>(first_x)) * kRgbaStride;
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "first(%d,%d) a=(%u,%u,%u) b=(%u,%u,%u)",
                      first_x, first_y, a[fo], a[fo + 1U], a[fo + 2U], b[fo], b[fo + 1U], b[fo + 2U]);
        out.note = buf;
    }
    out.test_has_ink = ink_a;
    out.ref_has_ink = ink_b;
    out.diff_pixels = diff_px;
    out.max_ch_diff = max_ch;
    if (tc.is_mismatch) {
        out.passed = (diff_px > tc.fuzzy.max_diff_pixels || max_ch > tc.fuzzy.max_diff_channel);
    } else {
        out.passed = (diff_px == 0U) ||
                     (diff_px <= tc.fuzzy.max_diff_pixels && max_ch <= tc.fuzzy.max_diff_channel);
    }
    return out;
}

std::string json_escape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8U);
    for (char ch : sv) {
        switch (ch) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

struct HostLangFontEntry {
    const char* lang_tag;
    std::vector<uint8_t> bytes;
};

const std::vector<HostLangFontEntry>& load_optional_host_lang_fonts() {
    static const std::vector<HostLangFontEntry> kFonts = []() {
        struct Cand {
            const char* lang_tag;
            const char* paths[4];
        };
        static constexpr Cand kCands[] = {
            {"ja", {"C:\\Windows\\Fonts\\YuGothR.ttc", "C:\\Windows\\Fonts\\msgothic.ttc",
                    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
                    "/usr/share/fonts/truetype/noto/NotoSansJP-Regular.ttf"}},
            {"zh-cn", {"C:\\Windows\\Fonts\\msyh.ttc", "C:\\Windows\\Fonts\\simsun.ttc",
                       "/usr/share/fonts/opentype/noto/NotoSansSC-Regular.otf",
                       "/usr/share/fonts/truetype/noto/NotoSansSC-Regular.ttf"}},
            {"zh-tw", {"C:\\Windows\\Fonts\\msjh.ttc", "C:\\Windows\\Fonts\\mingliu.ttc",
                       "/usr/share/fonts/opentype/noto/NotoSansTC-Regular.otf",
                       "/usr/share/fonts/truetype/noto/NotoSansTC-Regular.ttf"}},
        };
        std::vector<HostLangFontEntry> out;
        for (const Cand& c : kCands) {
            for (const char* p : c.paths) {
                if (p == nullptr) continue;
                std::ifstream ifs(p, std::ios::binary);
                if (!ifs) continue;
                std::vector<uint8_t> buf((std::istreambuf_iterator<char>(ifs)),
                                         std::istreambuf_iterator<char>());
                if (!buf.empty()) {
                    out.push_back(HostLangFontEntry{c.lang_tag, std::move(buf)});
                    break;
                }
            }
        }
        return out;
    }();
    return kFonts;
}

bool is_spec_mandated_blank_case(std::string_view rel_path) noexcept {
    return rel_path.find("viewBox-zero-disables-rendering") != std::string_view::npos ||
           rel_path.find("disabled-shapes-01.svg") != std::string_view::npos ||
           rel_path.find("requiredextensions-empty-string.svg") != std::string_view::npos ||
           rel_path == "geometry/reftests/circle-006.svg" ||
           rel_path == "geometry/reftests/ellipse-007.svg" ||
           rel_path == "geometry/reftests/rect-005.svg" ||
           rel_path == "geometry/reftests/rect-006.svg" ||
           rel_path == "shapes/circle-01.svg" ||
           rel_path == "shapes/ellipse-04.svg" ||
           rel_path == "shapes/ellipse-09.svg" ||
           rel_path == "shapes/rect-05.svg" ||
           rel_path == "extensibility/foreignObject/composited-inside-object.html" ||
           rel_path == "extensibility/foreignObject/compositing-backface-visibility.html" ||
           rel_path == "top-level-document/svg-image-document-svg-xml-mime-type.tentative.html";
}

} /* namespace */

int main(int argc, char** argv) {
    RunnerOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--jobs" && i + 1 < argc) {
            opts.jobs = static_cast<size_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--category" && i + 1 < argc) {
            opts.category_filter = argv[++i];
        } else if (arg == "--trace" && i + 1 < argc) {
            opts.trace_pattern = argv[++i];
        } else if (arg == "--report-json" && i + 1 < argc) {
            opts.report_json = argv[++i];
        } else if (arg == "--min-pct" && i + 1 < argc) {
            opts.min_pct = std::atof(argv[++i]);
        } else if (arg == "--min-non-blank-pct" && i + 1 < argc) {
            opts.min_non_blank_pct = std::atof(argv[++i]);
        } else if (arg == "--strict") {
            opts.strict = true;
        } else if (arg == "--summary-fails") {
            opts.summary_fails = true;
        } else if (arg == "--summary-blanks") {
            opts.summary_blanks = true;
        } else if (arg == "--exclude-animations") {
            opts.exclude_animations = true;
        }
    }

    const fs::path wpt_svg_dir = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" / "svg";
    const std::vector<SvgReftestCase> cases = discover_svg_reftests(wpt_svg_dir, opts);
    if (cases.empty()) {
        std::printf("[wpt-svg-reftests] total: 0 / 0 passed (0.00%%, 0.0 ms, 0 workers)\n");
        return 0;
    }

    const size_t hw = (opts.jobs > 0U)
                          ? opts.jobs
                          : std::max<size_t>(1U, std::thread::hardware_concurrency());
    const size_t workers_n = std::min(hw, cases.size());
    std::vector<SvgReftestOutcome> outcomes(cases.size());
    std::atomic<size_t> next_idx{0U};
    const auto t0 = std::chrono::steady_clock::now();

    const auto& lang_fonts = load_optional_host_lang_fonts();
    std::vector<std::thread> workers;
    workers.reserve(workers_n);
    for (size_t wi = 0U; wi < workers_n; ++wi) {
        workers.emplace_back([&]() {
            gravity::BuiltinCodecs codecs;
            for (const HostLangFontEntry& lf : lang_fonts) {
                (void)codecs.add_font_for_lang(std::span<const uint8_t>(lf.bytes), lf.lang_tag);
            }
            for (;;) {
                const size_t idx = next_idx.fetch_add(1U, std::memory_order_relaxed);
                if (idx >= cases.size()) break;
                outcomes[idx] = evaluate_case(codecs, wpt_svg_dir.parent_path(), idx, cases[idx]);
            }
        });
    }
    for (auto& th : workers) th.join();
    const double total_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    std::map<std::string, std::pair<size_t, size_t>> by_cat;
    size_t total_pass = 0U;
    size_t non_blank_pass = 0U;
    size_t spec_blank_pass = 0U;
    size_t real_blank_pass = 0U;
    for (size_t i = 0U; i < cases.size(); ++i) {
        auto& entry = by_cat[cases[i].category];
        entry.second += 1U;
        if (outcomes[i].passed) {
            entry.first += 1U;
            ++total_pass;
            if (outcomes[i].test_has_ink || outcomes[i].ref_has_ink) {
                ++non_blank_pass;
            } else if (is_spec_mandated_blank_case(cases[i].rel_path)) {
                ++spec_blank_pass;
            } else {
                ++real_blank_pass;
            }
        }
        if (!opts.trace_pattern.empty()) {
            std::printf("  [%s] %s (diff_px=%zu max_ch=%d ink=%d/%d mismatch=%d %s)\n",
                        outcomes[i].passed ? "PASS" : "FAIL",
                        cases[i].rel_path.c_str(),
                        outcomes[i].diff_pixels,
                        outcomes[i].max_ch_diff,
                        outcomes[i].test_has_ink ? 1 : 0,
                        outcomes[i].ref_has_ink ? 1 : 0,
                        cases[i].is_mismatch ? 1 : 0,
                        outcomes[i].note.c_str());
        }
    }

    for (const auto& [cat, pt] : by_cat) {
        const double pct = (pt.second > 0U) ? (kPercentScale * static_cast<double>(pt.first) / static_cast<double>(pt.second)) : 0.0;
        std::printf("[wpt-svg-reftest] %-20s %4zu / %4zu passed (%5.1f%%)\n",
                    cat.c_str(), pt.first, pt.second, pct);
    }
    const double total_pct =
        (kPercentScale * static_cast<double>(total_pass)) / static_cast<double>(cases.size());
    const size_t real_ok_total = non_blank_pass + spec_blank_pass;
    const double real_pct =
        (kPercentScale * static_cast<double>(real_ok_total)) / static_cast<double>(cases.size());
    std::printf("[wpt-svg-reftests] total: %zu / %zu passed (%.2f%%, non_blank=%zu, spec_blank=%zu, real_blank=%zu [honest=%.2f%%], %.1f ms, %zu workers)\n",
                total_pass, cases.size(), total_pct, non_blank_pass, spec_blank_pass,
                real_blank_pass, real_pct, total_ms, workers_n);

    if (opts.summary_fails) {
        size_t shown = 0U;
        for (size_t i = 0U; i < cases.size() && shown < 40U; ++i) {
            if (!outcomes[i].passed) {
                std::printf("  [FAIL] %-48s diff_px=%zu max_ch=%d mm=%d %s\n",
                            cases[i].rel_path.c_str(), outcomes[i].diff_pixels,
                            outcomes[i].max_ch_diff, cases[i].is_mismatch ? 1 : 0,
                            outcomes[i].note.c_str());
                ++shown;
            }
        }
    }

    if (opts.summary_blanks) {
        size_t shown = 0U;
        for (size_t i = 0U; i < cases.size() && shown < 60U; ++i) {
            if (outcomes[i].passed && !outcomes[i].test_has_ink && !outcomes[i].ref_has_ink) {
                std::printf("  [BLANK] %-48s mm=%d\n",
                            cases[i].rel_path.c_str(), cases[i].is_mismatch ? 1 : 0);
                ++shown;
            }
        }
    }

    if (!opts.report_json.empty()) {
        std::ofstream ofs(opts.report_json, std::ios::binary);
        if (ofs) {
            ofs << "{\n  \"total\": " << cases.size()
                << ",\n  \"passed\": " << total_pass
                << ",\n  \"pct\": " << total_pct
                << ",\n  \"elapsed_ms\": " << total_ms
                << ",\n  \"categories\": {\n";
            size_t ci = 0U;
            for (const auto& [cat, pt] : by_cat) {
                if (ci++ > 0U) ofs << ",\n";
                ofs << "    \"" << json_escape(cat) << "\": {\"passed\": " << pt.first
                    << ", \"total\": " << pt.second << "}";
            }
            ofs << "\n  }\n}\n";
        }
    }

    if (opts.strict && total_pass != cases.size()) return 1;
    if (opts.min_pct > 0.0 && total_pct + 1e-6 < opts.min_pct) return 1;
    if (opts.min_non_blank_pct > 0.0 && real_pct + 1e-6 < opts.min_non_blank_pct) return 1;
    return 0;
}
