#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"
#include "gravity/css/css.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::codecs_internal {
namespace {

constexpr uint32_t kDefaultSvgWidth = static_cast<uint32_t>(GRAVITY_LAYOUT_SVG_DEFAULT_WIDTH);
constexpr uint32_t kDefaultSvgHeight = static_cast<uint32_t>(GRAVITY_LAYOUT_SVG_DEFAULT_HEIGHT);
constexpr size_t kSvgRgbaStride = 4U;
constexpr int kSvgSupersample = 4;
constexpr float kBezierFlatTolerance = 0.25F;
constexpr float kDefaultStrokeWidth = 1.0F;
constexpr float kHalf = 0.5F;

struct Pt {
    float x = 0.0F;
    float y = 0.0F;
};

struct Edge {
    float x0 = 0.0F;
    float y0 = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
    int dir = 1;
};

bool is_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

char to_lower_c(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool eq_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0U; i < a.size(); ++i) {
        if (to_lower_c(a[i]) != to_lower_c(b[i])) return false;
    }
    return true;
}

void blend_rgba_over(uint8_t* dst, GravityCssColor src, float cov) noexcept {
    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float a_s = (static_cast<float>(src.a) / max_c) * std::clamp(cov, 0.0F, 1.0F);
    if (a_s <= 1e-6F) return;
    if (a_s >= 0.999F) {
        dst[0] = src.r;
        dst[1] = src.g;
        dst[2] = src.b;
        dst[3] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        return;
    }
    const float a_d = static_cast<float>(dst[3]) / max_c;
    const float out_a = a_s + a_d * (1.0F - a_s);
    if (out_a <= 1e-6F) return;
    const float inv = a_d * (1.0F - a_s);
    dst[0] = static_cast<uint8_t>(std::clamp(std::lround((src.r * a_s + dst[0] * inv) / out_a),
                                             0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[1] = static_cast<uint8_t>(std::clamp(std::lround((src.g * a_s + dst[1] * inv) / out_a),
                                             0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[2] = static_cast<uint8_t>(std::clamp(std::lround((src.b * a_s + dst[2] * inv) / out_a),
                                             0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * max_c), 0L,
                                             static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
}

void add_poly_edges(const std::vector<Pt>& pts, float sx, float sy, std::vector<Edge>& out) {
    if (pts.size() < 2U) return;
    for (size_t i = 0U; i < pts.size(); ++i) {
        const Pt a{pts[i].x * sx, pts[i].y * sy};
        const Pt b{pts[(i + 1U) % pts.size()].x * sx, pts[(i + 1U) % pts.size()].y * sy};
        if (std::fabs(a.y - b.y) < 1e-5F) continue;
        if (a.y < b.y) {
            out.push_back(Edge{a.x, a.y, b.x, b.y, 1});
        } else {
            out.push_back(Edge{b.x, b.y, a.x, a.y, -1});
        }
    }
}

void flatten_quad(Pt p0, Pt p1, Pt p2, std::vector<Pt>& out) {
    const float mx = (p0.x + 2.0F * p1.x + p2.x) * 0.25F;
    const float my = (p0.y + 2.0F * p1.y + p2.y) * 0.25F;
    const float lx = (p0.x + p2.x) * 0.5F;
    const float ly = (p0.y + p2.y) * 0.5F;
    if (std::hypot(mx - lx, my - ly) <= kBezierFlatTolerance || out.size() > 8192U) {
        out.push_back(p2);
        return;
    }
    const Pt q0{(p0.x + p1.x) * kHalf, (p0.y + p1.y) * kHalf};
    const Pt q1{(p1.x + p2.x) * kHalf, (p1.y + p2.y) * kHalf};
    const Pt m{(q0.x + q1.x) * kHalf, (q0.y + q1.y) * kHalf};
    flatten_quad(p0, q0, m, out);
    flatten_quad(m, q1, p2, out);
}

void flatten_cubic(Pt p0, Pt p1, Pt p2, Pt p3, std::vector<Pt>& out, int depth) {
    if (depth > 8 || out.size() > 8192U) {
        out.push_back(p3);
        return;
    }
    const float d1 = std::hypot(p1.x - (p0.x * 2.0F + p3.x) / 3.0F,
                                p1.y - (p0.y * 2.0F + p3.y) / 3.0F);
    const float d2 = std::hypot(p2.x - (p0.x + p3.x * 2.0F) / 3.0F,
                                p2.y - (p0.y + p3.y * 2.0F) / 3.0F);
    if (d1 + d2 <= kBezierFlatTolerance) {
        out.push_back(p3);
        return;
    }
    const Pt q0{(p0.x + p1.x) * kHalf, (p0.y + p1.y) * kHalf};
    const Pt q1{(p1.x + p2.x) * kHalf, (p1.y + p2.y) * kHalf};
    const Pt q2{(p2.x + p3.x) * kHalf, (p2.y + p3.y) * kHalf};
    const Pt r0{(q0.x + q1.x) * kHalf, (q0.y + q1.y) * kHalf};
    const Pt r1{(q1.x + q2.x) * kHalf, (q1.y + q2.y) * kHalf};
    const Pt s{(r0.x + r1.x) * kHalf, (r0.y + r1.y) * kHalf};
    flatten_cubic(p0, q0, r0, s, out, depth + 1);
    flatten_cubic(s, r1, q2, p3, out, depth + 1);
}

void rasterize_edges_aa(std::vector<uint8_t>& rgba,
                        uint32_t w,
                        uint32_t h,
                        const std::vector<Edge>& edges,
                        GravityCssColor color) {
    if (edges.empty() || color.a == 0U || w == 0U || h == 0U) return;
    float min_x = static_cast<float>(w), min_y = static_cast<float>(h);
    float max_x = 0.0F, max_y = 0.0F;
    for (const Edge& e : edges) {
        min_x = std::min({min_x, e.x0, e.x1});
        min_y = std::min(min_y, e.y0);
        max_x = std::max({max_x, e.x0, e.x1});
        max_y = std::max(max_y, e.y1);
    }
    const int ix0 = std::max(0, static_cast<int>(std::floor(min_x)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(min_y)));
    const int ix1 = std::min(static_cast<int>(w), static_cast<int>(std::ceil(max_x)) + 1);
    const int iy1 = std::min(static_cast<int>(h), static_cast<int>(std::ceil(max_y)) + 1);

    std::vector<float> crossings;
    for (int py = iy0; py < iy1; ++py) {
        std::vector<int> row_hits(static_cast<size_t>(std::max(1, ix1 - ix0)), 0);
        for (int sy = 0; sy < kSvgSupersample; ++sy) {
            const float scan_y = static_cast<float>(py) + (static_cast<float>(sy) + kHalf) /
                                                               static_cast<float>(kSvgSupersample);
            crossings.clear();
            for (const Edge& e : edges) {
                if (scan_y >= e.y0 && scan_y < e.y1) {
                    const float t = (scan_y - e.y0) / (e.y1 - e.y0);
                    crossings.push_back(e.x0 + t * (e.x1 - e.x0));
                }
            }
            if (crossings.empty()) continue;
            std::sort(crossings.begin(), crossings.end());
            for (size_t k = 0U; k + 1U < crossings.size(); k += 2U) {
                const float cx0 = crossings[k];
                const float cx1 = crossings[k + 1U];
                const int px_lo = std::max(ix0, static_cast<int>(std::floor(cx0)));
                const int px_hi = std::min(ix1, static_cast<int>(std::ceil(cx1)));
                for (int px = px_lo; px < px_hi; ++px) {
                    for (int sx = 0; sx < kSvgSupersample; ++sx) {
                        const float sample_x =
                            static_cast<float>(px) + (static_cast<float>(sx) + kHalf) /
                                                         static_cast<float>(kSvgSupersample);
                        if (sample_x >= cx0 && sample_x < cx1) {
                            ++row_hits[static_cast<size_t>(px - ix0)];
                        }
                    }
                }
            }
        }
        const float denom = static_cast<float>(kSvgSupersample * kSvgSupersample);
        for (int px = ix0; px < ix1; ++px) {
            const int hits = row_hits[static_cast<size_t>(px - ix0)];
            if (hits > 0) {
                const size_t idx =
                    (static_cast<size_t>(py) * w + static_cast<size_t>(px)) * kSvgRgbaStride;
                blend_rgba_over(&rgba[idx], color, static_cast<float>(hits) / denom);
            }
        }
    }
}

void draw_capsule_line(std::vector<uint8_t>& rgba,
                       uint32_t w,
                       uint32_t h,
                       Pt a,
                       Pt b,
                       float stroke_w,
                       GravityCssColor color) {
    if (color.a == 0U || stroke_w <= 0.0F) return;
    const float rad = std::max(0.5F, stroke_w * kHalf);
    const int ix0 = std::max(0, static_cast<int>(std::floor(std::min(a.x, b.x) - rad - 1.0F)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(std::min(a.y, b.y) - rad - 1.0F)));
    const int ix1 = std::min(static_cast<int>(w), static_cast<int>(std::ceil(std::max(a.x, b.x) + rad + 1.0F)));
    const int iy1 = std::min(static_cast<int>(h), static_cast<int>(std::ceil(std::max(a.y, b.y) + rad + 1.0F)));
    const float abx = b.x - a.x;
    const float aby = b.y - a.y;
    const float ab2 = abx * abx + aby * aby;
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float fx = static_cast<float>(px) + kHalf;
            const float fy = static_cast<float>(py) + kHalf;
            const float t = ab2 > 1e-6F ? std::clamp(((fx - a.x) * abx + (fy - a.y) * aby) / ab2, 0.0F, 1.0F)
                                        : 0.0F;
            const float dist = std::hypot(fx - (a.x + t * abx), fy - (a.y + t * aby));
            const float cov = std::clamp(rad + 0.5F - dist, 0.0F, 1.0F);
            if (cov > 0.0F) {
                const size_t idx =
                    (static_cast<size_t>(py) * w + static_cast<size_t>(px)) * kSvgRgbaStride;
                blend_rgba_over(&rgba[idx], color, cov);
            }
        }
    }
}

void draw_circle_aa(std::vector<uint8_t>& rgba,
                    uint32_t w,
                    uint32_t h,
                    float cx,
                    float cy,
                    float r,
                    GravityCssColor fill,
                    bool has_fill,
                    GravityCssColor stroke,
                    float stroke_w) {
    const float max_r = r + stroke_w * kHalf + 1.5F;
    const int ix0 = std::max(0, static_cast<int>(std::floor(cx - max_r)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(cy - max_r)));
    const int ix1 = std::min(static_cast<int>(w), static_cast<int>(std::ceil(cx + max_r)));
    const int iy1 = std::min(static_cast<int>(h), static_cast<int>(std::ceil(cy + max_r)));
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float dist = std::hypot((static_cast<float>(px) + kHalf) - cx,
                                          (static_cast<float>(py) + kHalf) - cy);
            const size_t idx =
                (static_cast<size_t>(py) * w + static_cast<size_t>(px)) * kSvgRgbaStride;
            if (has_fill) {
                const float cov = std::clamp(r + 0.5F - dist, 0.0F, 1.0F);
                if (cov > 0.0F) blend_rgba_over(&rgba[idx], fill, cov);
            }
            if (stroke.a > 0U && stroke_w > 0.0F) {
                const float d_edge = std::fabs(dist - r);
                const float cov = std::clamp(stroke_w * kHalf + 0.5F - d_edge, 0.0F, 1.0F);
                if (cov > 0.0F) blend_rgba_over(&rgba[idx], stroke, cov);
            }
        }
    }
}

float read_path_num(std::string_view d, size_t& i, bool& ok) noexcept {
    ok = false;
    while (i < d.size() && (is_ws(d[i]) || d[i] == ',')) ++i;
    if (i >= d.size()) return 0.0F;
    const size_t start = i;
    if (d[i] == '+' || d[i] == '-') ++i;
    while (i < d.size() && ((d[i] >= '0' && d[i] <= '9') || d[i] == '.')) ++i;
    if (i > start && i < d.size() && (d[i] == 'e' || d[i] == 'E')) {
        ++i;
        if (i < d.size() && (d[i] == '+' || d[i] == '-')) ++i;
        while (i < d.size() && d[i] >= '0' && d[i] <= '9') ++i;
    }
    if (i == start) return 0.0F;
    const std::string tmp(d.substr(start, i - start));
    char* endp = nullptr;
    const float v = std::strtof(tmp.c_str(), &endp);
    ok = (endp != tmp.c_str());
    return v;
}

void parse_svg_path_subpaths(std::string_view d, std::vector<std::vector<Pt>>& out_subpaths) {
    out_subpaths.clear();
    std::vector<Pt> cur_poly;
    Pt cur{0.0F, 0.0F};
    Pt start_pt{0.0F, 0.0F};
    char cmd = '\0';
    size_t i = 0U;

    while (i < d.size()) {
        while (i < d.size() && (is_ws(d[i]) || d[i] == ',')) ++i;
        if (i >= d.size()) break;
        const char ch = d[i];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
            cmd = ch;
            ++i;
            if (cmd == 'Z' || cmd == 'z') {
                if (!cur_poly.empty()) {
                    out_subpaths.push_back(std::move(cur_poly));
                    cur_poly.clear();
                }
                cur = start_pt;
                continue;
            }
        }
        bool ok = false;
        const bool rel = (cmd >= 'a' && cmd <= 'z');
        switch (cmd) {
            case 'M':
            case 'm': {
                const float x = read_path_num(d, i, ok);
                bool ok2 = false;
                const float y = read_path_num(d, i, ok2);
                if (!ok || !ok2) return;
                if (!cur_poly.empty()) {
                    out_subpaths.push_back(std::move(cur_poly));
                    cur_poly.clear();
                }
                cur = rel ? Pt{cur.x + x, cur.y + y} : Pt{x, y};
                start_pt = cur;
                cur_poly.push_back(cur);
                cmd = rel ? 'l' : 'L';
                break;
            }
            case 'L':
            case 'l': {
                const float x = read_path_num(d, i, ok);
                bool ok2 = false;
                const float y = read_path_num(d, i, ok2);
                if (!ok || !ok2) return;
                cur = rel ? Pt{cur.x + x, cur.y + y} : Pt{x, y};
                cur_poly.push_back(cur);
                break;
            }
            case 'H':
            case 'h': {
                const float x = read_path_num(d, i, ok);
                if (!ok) return;
                cur.x = rel ? (cur.x + x) : x;
                cur_poly.push_back(cur);
                break;
            }
            case 'V':
            case 'v': {
                const float y = read_path_num(d, i, ok);
                if (!ok) return;
                cur.y = rel ? (cur.y + y) : y;
                cur_poly.push_back(cur);
                break;
            }
            case 'Q':
            case 'q': {
                bool ok1 = false, ok2 = false, ok3 = false, ok4 = false;
                const float cx = read_path_num(d, i, ok1);
                const float cy = read_path_num(d, i, ok2);
                const float x = read_path_num(d, i, ok3);
                const float y = read_path_num(d, i, ok4);
                if (!ok1 || !ok2 || !ok3 || !ok4) return;
                const Pt p1 = rel ? Pt{cur.x + cx, cur.y + cy} : Pt{cx, cy};
                const Pt p2 = rel ? Pt{cur.x + x, cur.y + y} : Pt{x, y};
                flatten_quad(cur, p1, p2, cur_poly);
                cur = p2;
                break;
            }
            case 'C':
            case 'c': {
                bool ok1 = false, ok2 = false, ok3 = false, ok4 = false, ok5 = false, ok6 = false;
                const float c1x = read_path_num(d, i, ok1);
                const float c1y = read_path_num(d, i, ok2);
                const float c2x = read_path_num(d, i, ok3);
                const float c2y = read_path_num(d, i, ok4);
                const float x = read_path_num(d, i, ok5);
                const float y = read_path_num(d, i, ok6);
                if (!ok1 || !ok2 || !ok3 || !ok4 || !ok5 || !ok6) return;
                const Pt p1 = rel ? Pt{cur.x + c1x, cur.y + c1y} : Pt{c1x, c1y};
                const Pt p2 = rel ? Pt{cur.x + c2x, cur.y + c2y} : Pt{c2x, c2y};
                const Pt p3 = rel ? Pt{cur.x + x, cur.y + y} : Pt{x, y};
                flatten_cubic(cur, p1, p2, p3, cur_poly, 0);
                cur = p3;
                break;
            }
            default:
                ++i;
                break;
        }
    }
    if (!cur_poly.empty()) {
        out_subpaths.push_back(std::move(cur_poly));
    }
}

struct SvgAttr {
    std::string name;
    std::string val;
};

std::string find_attr(const std::vector<SvgAttr>& attrs, std::string_view key) {
    for (const auto& a : attrs) {
        if (eq_ci(a.name, key)) return a.val;
    }
    return {};
}

float attr_float(const std::vector<SvgAttr>& attrs, std::string_view key, float fallback) noexcept {
    const std::string v = find_attr(attrs, key);
    if (v.empty()) return fallback;
    char* endp = nullptr;
    const float r = std::strtof(v.c_str(), &endp);
    return (endp != v.c_str()) ? r : fallback;
}

float attr_nonpct_px(const std::vector<SvgAttr>& attrs, std::string_view key, float fallback) noexcept {
    const std::string v = find_attr(attrs, key);
    if (v.empty() || v.find('%') != std::string::npos) return fallback;
    char* endp = nullptr;
    const float r = std::strtof(v.c_str(), &endp);
    return (endp != v.c_str()) ? r : fallback;
}

void parse_paint_attr(const std::vector<SvgAttr>& attrs,
                      std::string_view key,
                      bool default_black,
                      bool& has_paint,
                      GravityCssColor& out_color) {
    std::string v = find_attr(attrs, key);
    if (v.empty()) {
        const std::string st = find_attr(attrs, "style");
        if (!st.empty()) {
            size_t cur = 0U;
            while (cur < st.size()) {
                const size_t semi = st.find(';', cur);
                const std::string_view decl =
                    std::string_view(st).substr(cur, (semi == std::string::npos) ? st.size() - cur : semi - cur);
                const size_t colon = decl.find(':');
                if (colon != std::string_view::npos) {
                    std::string_view p = decl.substr(0U, colon);
                    std::string_view val = decl.substr(colon + 1U);
                    while (!p.empty() && is_ws(p.front())) p.remove_prefix(1U);
                    while (!p.empty() && is_ws(p.back())) p.remove_suffix(1U);
                    while (!val.empty() && is_ws(val.front())) val.remove_prefix(1U);
                    while (!val.empty() && is_ws(val.back())) val.remove_suffix(1U);
                    if (eq_ci(p, key)) {
                        v.assign(val);
                        break;
                    }
                }
                if (semi == std::string::npos) break;
                cur = semi + 1U;
            }
        }
    }
    if (v.empty()) {
        has_paint = default_black;
        out_color = default_black ? GravityCssColor{0, 0, 0, static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)}
                                  : GravityCssColor{0, 0, 0, 0};
        return;
    }
    if (eq_ci(v, "none")) {
        has_paint = false;
        out_color = GravityCssColor{0, 0, 0, 0};
        return;
    }
    has_paint = gravity_css_parse_color(v.data(), v.size(), &out_color);
}

} /* namespace */

bool looks_like_svg(const uint8_t* bytes, size_t len) noexcept {
    if (bytes == nullptr || len < 4U) return false;
    std::string_view sv(reinterpret_cast<const char*>(bytes), len);
    size_t pos = 0U;
    if (sv.size() >= 3U && static_cast<uint8_t>(sv[0]) == 0xEFU &&
        static_cast<uint8_t>(sv[1]) == 0xBBU && static_cast<uint8_t>(sv[2]) == 0xBFU) {
        pos = 3U;
    }
    for (;;) {
        while (pos < sv.size() && is_ws(sv[pos])) ++pos;
        if (pos + 2U <= sv.size() && sv.substr(pos, 2U) == "<?") {
            const size_t end_pi = sv.find("?>", pos + 2U);
            if (end_pi == std::string_view::npos) return false;
            pos = end_pi + 2U;
            continue;
        }
        if (pos + 4U <= sv.size() && sv.substr(pos, 4U) == "<!--") {
            const size_t end_cm = sv.find("-->", pos + 4U);
            if (end_cm == std::string_view::npos) return false;
            pos = end_cm + 3U;
            continue;
        }
        if (pos + 2U <= sv.size() && sv.substr(pos, 2U) == "<!") {
            const size_t end_dt = sv.find('>', pos + 2U);
            if (end_dt == std::string_view::npos) return false;
            pos = end_dt + 1U;
            continue;
        }
        break;
    }
    return pos + 4U <= sv.size() && eq_ci(sv.substr(pos, 4U), "<svg");
}

GravityStatus decode_svg_vector(const uint8_t* bytes,
                                size_t len,
                                uint32_t& out_w,
                                uint32_t& out_h,
                                std::vector<uint8_t>& out_rgba) {
    if (!looks_like_svg(bytes, len)) return GRAVITY_ERR_SYNTAX;
    const std::string_view src(reinterpret_cast<const char*>(bytes), len);

    uint32_t canvas_w = kDefaultSvgWidth;
    uint32_t canvas_h = kDefaultSvgHeight;
    float vb_x = 0.0F, vb_y = 0.0F, vb_w = 0.0F, vb_h = 0.0F;
    bool has_vb = false;
    bool canvas_sized = false;

    size_t pos = 0U;
    while (pos < src.size()) {
        const size_t lt = src.find('<', pos);
        if (lt == std::string_view::npos) break;
        if (lt + 1U < src.size() && (src[lt + 1U] == '!' || src[lt + 1U] == '?' || src[lt + 1U] == '/')) {
            const size_t gt = src.find('>', lt);
            if (gt == std::string_view::npos) break;
            pos = gt + 1U;
            continue;
        }
        size_t i = lt + 1U;
        while (i < src.size() && !is_ws(src[i]) && src[i] != '>' && src[i] != '/') ++i;
        const std::string_view tag = src.substr(lt + 1U, i - (lt + 1U));
        std::vector<SvgAttr> attrs;
        while (i < src.size() && src[i] != '>') {
            while (i < src.size() && (is_ws(src[i]) || src[i] == '/')) ++i;
            if (i >= src.size() || src[i] == '>') break;
            const size_t ks = i;
            while (i < src.size() && !is_ws(src[i]) && src[i] != '=' && src[i] != '>') ++i;
            const std::string_view aname = src.substr(ks, i - ks);
            while (i < src.size() && is_ws(src[i])) ++i;
            std::string aval;
            if (i < src.size() && src[i] == '=') {
                ++i;
                while (i < src.size() && is_ws(src[i])) ++i;
                if (i < src.size() && (src[i] == '"' || src[i] == '\'')) {
                    const char q = src[i++];
                    const size_t vs = i;
                    while (i < src.size() && src[i] != q) ++i;
                    aval.assign(src.substr(vs, i - vs));
                    if (i < src.size()) ++i;
                } else {
                    const size_t vs = i;
                    while (i < src.size() && !is_ws(src[i]) && src[i] != '>') ++i;
                    aval.assign(src.substr(vs, i - vs));
                }
            }
            if (!aname.empty()) attrs.push_back(SvgAttr{std::string(aname), std::move(aval)});
        }
        if (i < src.size() && src[i] == '>') ++i;
        pos = i;

        if (eq_ci(tag, "svg") && !canvas_sized) {
            canvas_sized = true;
            const float ew = attr_nonpct_px(attrs, "width", 0.0F);
            const float eh = attr_nonpct_px(attrs, "height", 0.0F);
            const std::string vb = find_attr(attrs, "viewBox");
            if (!vb.empty()) {
                size_t vi = 0U;
                bool ok1 = false, ok2 = false, ok3 = false, ok4 = false;
                vb_x = read_path_num(vb, vi, ok1);
                vb_y = read_path_num(vb, vi, ok2);
                vb_w = read_path_num(vb, vi, ok3);
                vb_h = read_path_num(vb, vi, ok4);
                has_vb = ok1 && ok2 && ok3 && ok4 && vb_w > 0.0F && vb_h > 0.0F;
            }
            if (ew > 0.0F && eh > 0.0F) {
                canvas_w = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(ew)), 1U,
                                                static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
                canvas_h = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(eh)), 1U,
                                                static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
            } else if (has_vb) {
                float tw = vb_w;
                float th = vb_h;
                constexpr float kMaxSvgViewBoxDim =
                    static_cast<float>(GRAVITY_SVG_VIEWBOX_MAX_DIM);
                if (tw > kMaxSvgViewBoxDim || th > kMaxSvgViewBoxDim) {
                    const float down = kMaxSvgViewBoxDim / std::max(tw, th);
                    tw = std::max(1.0F, tw * down);
                    th = std::max(1.0F, th * down);
                }
                canvas_w = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(tw)), 1U,
                                                static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
                canvas_h = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(th)), 1U,
                                                static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
            }
            size_t total_px = 0U;
            size_t byte_len = 0U;
            if (!gravity_checked_mul_size(canvas_w, canvas_h, &total_px) ||
                total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
                !gravity_checked_mul_size(total_px, kSvgRgbaStride, &byte_len)) {
                return GRAVITY_ERR_BUDGET_EXCEEDED;
            }
            out_w = canvas_w;
            out_h = canvas_h;
            out_rgba.assign(byte_len, 0U);
            continue;
        }
        if (out_rgba.empty()) continue;

        const float sx = has_vb ? (static_cast<float>(out_w) / vb_w) : 1.0F;
        const float sy = has_vb ? (static_cast<float>(out_h) / vb_h) : 1.0F;
        const float ox = has_vb ? -vb_x : 0.0F;
        const float oy = has_vb ? -vb_y : 0.0F;

        bool has_fill = true;
        GravityCssColor fill_col{};
        parse_paint_attr(attrs, "fill", true, has_fill, fill_col);
        bool has_stroke = false;
        GravityCssColor stroke_col{};
        parse_paint_attr(attrs, "stroke", false, has_stroke, stroke_col);
        const float sw = attr_float(attrs, "stroke-width", kDefaultStrokeWidth) * ((sx + sy) * kHalf);

        if (eq_ci(tag, "rect")) {
            const float x = attr_float(attrs, "x", 0.0F) + ox;
            const float y = attr_float(attrs, "y", 0.0F) + oy;
            const float rw = attr_float(attrs, "width", 0.0F);
            const float rh = attr_float(attrs, "height", 0.0F);
            if (rw > 0.0F && rh > 0.0F) {
                const std::vector<Pt> pts{{x, y}, {x + rw, y}, {x + rw, y + rh}, {x, y + rh}};
                std::vector<Edge> edges;
                add_poly_edges(pts, sx, sy, edges);
                if (has_fill) rasterize_edges_aa(out_rgba, out_w, out_h, edges, fill_col);
                if (has_stroke) {
                    for (size_t k = 0U; k < 4U; ++k) {
                        const Pt a{pts[k].x * sx, pts[k].y * sy};
                        const Pt b{pts[(k + 1U) % 4U].x * sx, pts[(k + 1U) % 4U].y * sy};
                        draw_capsule_line(out_rgba, out_w, out_h, a, b, sw, stroke_col);
                    }
                }
            }
        } else if (eq_ci(tag, "circle")) {
            const float cx = (attr_float(attrs, "cx", 0.0F) + ox) * sx;
            const float cy = (attr_float(attrs, "cy", 0.0F) + oy) * sy;
            const float r = attr_float(attrs, "r", 0.0F) * ((sx + sy) * kHalf);
            if (r > 0.0F) {
                draw_circle_aa(out_rgba, out_w, out_h, cx, cy, r, fill_col, has_fill,
                               has_stroke ? stroke_col : GravityCssColor{}, sw);
            }
        } else if (eq_ci(tag, "line")) {
            const Pt a{(attr_float(attrs, "x1", 0.0F) + ox) * sx,
                       (attr_float(attrs, "y1", 0.0F) + oy) * sy};
            const Pt b{(attr_float(attrs, "x2", 0.0F) + ox) * sx,
                       (attr_float(attrs, "y2", 0.0F) + oy) * sy};
            if (has_stroke) draw_capsule_line(out_rgba, out_w, out_h, a, b, sw, stroke_col);
        } else if (eq_ci(tag, "polygon")) {
            const std::string pts_str = find_attr(attrs, "points");
            std::vector<Pt> poly;
            size_t pi = 0U;
            while (pi < pts_str.size()) {
                bool okx = false, oky = false;
                const float x = read_path_num(pts_str, pi, okx) + ox;
                const float y = read_path_num(pts_str, pi, oky) + oy;
                if (!okx || !oky) break;
                poly.push_back(Pt{x, y});
            }
            if (poly.size() >= 3U) {
                std::vector<Edge> edges;
                add_poly_edges(poly, sx, sy, edges);
                if (has_fill) rasterize_edges_aa(out_rgba, out_w, out_h, edges, fill_col);
                if (has_stroke) {
                    for (size_t k = 0U; k < poly.size(); ++k) {
                        const Pt a{poly[k].x * sx, poly[k].y * sy};
                        const Pt b{poly[(k + 1U) % poly.size()].x * sx,
                                   poly[(k + 1U) % poly.size()].y * sy};
                        draw_capsule_line(out_rgba, out_w, out_h, a, b, sw, stroke_col);
                    }
                }
            }
        } else if (eq_ci(tag, "path")) {
            const std::string d = find_attr(attrs, "d");
            std::vector<std::vector<Pt>> subpaths;
            parse_svg_path_subpaths(d, subpaths);
            std::vector<Edge> edges;
            for (auto& sub : subpaths) {
                for (Pt& p : sub) {
                    p.x += ox;
                    p.y += oy;
                }
                add_poly_edges(sub, sx, sy, edges);
                if (has_stroke && sub.size() >= 2U) {
                    for (size_t k = 0U; k + 1U < sub.size(); ++k) {
                        draw_capsule_line(out_rgba, out_w, out_h,
                                          Pt{sub[k].x * sx, sub[k].y * sy},
                                          Pt{sub[k + 1U].x * sx, sub[k + 1U].y * sy}, sw,
                                          stroke_col);
                    }
                }
            }
            if (has_fill) rasterize_edges_aa(out_rgba, out_w, out_h, edges, fill_col);
        }
    }

    return canvas_sized ? GRAVITY_OK : GRAVITY_ERR_SYNTAX;
}

} /* namespace gravity::codecs_internal */
