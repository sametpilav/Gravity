#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"
#include "gravity/css/css.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gravity::codecs_internal {
namespace {

/* -------------------------------------------------------------------------- */
/* Named specification & safety constants (zero magic numbers)                */
/* -------------------------------------------------------------------------- */

constexpr uint32_t kDefaultSvgWidth = static_cast<uint32_t>(GRAVITY_LAYOUT_SVG_DEFAULT_WIDTH);
constexpr uint32_t kDefaultSvgHeight = static_cast<uint32_t>(GRAVITY_LAYOUT_SVG_DEFAULT_HEIGHT);
constexpr float kMaxSvgViewBoxDim = static_cast<float>(GRAVITY_SVG_VIEWBOX_MAX_DIM);
constexpr size_t kRgbaStride = 4U;
constexpr float kChannelMaxF = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
constexpr uint8_t kChannelMaxU8 = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);

constexpr int kSupersample = 8;
constexpr float kHalf = 0.5F;
constexpr float kQuarter = 0.25F;
constexpr float kThird = 1.0F / 3.0F;
constexpr float kPi = 3.14159265358979323846F;
constexpr float kTwoPi = 2.0F * kPi;
constexpr float kHalfPi = 0.5F * kPi;
constexpr float kDegToRad = kPi / 180.0F;
constexpr float kRadToGrad = 200.0F / kPi;
constexpr float kCircleKappa = 0.5522847498307936F; /* 4 * (sqrt(2) - 1) / 3 */
constexpr float kBezierFlatTol = 0.1F;
constexpr int kMaxBezierDepth = 8;
constexpr size_t kMaxSubpathPts = 16384U;

constexpr float kDefaultStrokeWidth = 1.0F;
constexpr float kDefaultMiterLimit = 4.0F;
constexpr float kDefaultFontSizePx = 16.0F;
constexpr float kPtsPerInch = 72.0F;
constexpr float kPxPerInch = 96.0F;
constexpr float kMmPerInch = 25.4F;
constexpr float kCmPerInch = 2.54F;
constexpr float kPxPerPc = kPxPerInch / 6.0F;
constexpr float kPxPerPt = kPxPerInch / kPtsPerInch;
constexpr float kPxPerCm = kPxPerInch / kCmPerInch;
constexpr float kPxPerMm = kPxPerInch / kMmPerInch;
constexpr float kPxPerQ = kPxPerMm * 0.25F;
constexpr float kSqrt2 = 1.4142135623730951F;

constexpr float kEps = 1e-6F;
constexpr float kEdgeYEps = 1e-5F;
constexpr float kOpaqueAlphaThresh = 0.999F;

constexpr size_t kMaxXmlNodes = 16384U;
constexpr size_t kMaxXmlDepth = 128U;
constexpr size_t kMaxUseDepth = 16U;
constexpr size_t kMaxClipDepth = 8U;
constexpr size_t kMaxLayerDepth = 8U;
constexpr size_t kMaxRenderOps = 65536U;
constexpr size_t kMaxDashCount = 64U;
constexpr size_t kMaxGradientStops = 256U;
constexpr size_t kMaxStyleRules = 2048U;
constexpr size_t kMaxIdChainHops = 16U;
constexpr int kMaxCalcDepth = 16;
constexpr int kMaxVarDepth = 8;
constexpr uint32_t kMaxPatternTileDim = 512U;
constexpr float kDefaultMarkerSize = 3.0F;
constexpr float kLumaR = 0.2126F;
constexpr float kLumaG = 0.7152F;
constexpr float kLumaB = 0.0722F;

constexpr uint32_t kSpecIdWeight = 10000U;
constexpr uint32_t kSpecClassWeight = 100U;
constexpr uint32_t kSpecTypeWeight = 1U;
constexpr uint32_t kSpecImportantBoost = 1000000U;

/* -------------------------------------------------------------------------- */
/* Basic geometry & ASCII helpers                                             */
/* -------------------------------------------------------------------------- */

struct Pt {
    float x = 0.0F;
    float y = 0.0F;
};

struct RectF {
    float x = 0.0F;
    float y = 0.0F;
    float w = 0.0F;
    float h = 0.0F;
    bool valid = false;
};

struct Mat2D {
    float a = 1.0F;
    float b = 0.0F;
    float c = 0.0F;
    float d = 1.0F;
    float e = 0.0F;
    float f = 0.0F;

    static Mat2D identity() noexcept { return Mat2D{}; }
    static Mat2D translate(float tx, float ty) noexcept { return Mat2D{1.0F, 0.0F, 0.0F, 1.0F, tx, ty}; }
    static Mat2D scale(float sx, float sy) noexcept { return Mat2D{sx, 0.0F, 0.0F, sy, 0.0F, 0.0F}; }
    static Mat2D rotate_rad(float rad) noexcept {
        const float cs = std::cos(rad);
        const float sn = std::sin(rad);
        return Mat2D{cs, sn, -sn, cs, 0.0F, 0.0F};
    }
    static Mat2D skew_x_rad(float rad) noexcept { return Mat2D{1.0F, 0.0F, std::tan(rad), 1.0F, 0.0F, 0.0F}; }
    static Mat2D skew_y_rad(float rad) noexcept { return Mat2D{1.0F, std::tan(rad), 0.0F, 1.0F, 0.0F, 0.0F}; }

    Pt apply(Pt p) const noexcept { return Pt{a * p.x + c * p.y + e, b * p.x + d * p.y + f}; }

    float avg_scale() const noexcept {
        const float sx = std::hypot(a, b);
        const float sy = std::hypot(c, d);
        return (sx + sy) * kHalf;
    }

    bool invert(Mat2D& out) const noexcept {
        const float det = a * d - b * c;
        if (std::fabs(det) <= 1e-12F || !std::isfinite(det)) return false;
        const float inv = 1.0F / det;
        out.a = d * inv;
        out.b = -b * inv;
        out.c = -c * inv;
        out.d = a * inv;
        out.e = (c * f - d * e) * inv;
        out.f = (b * e - a * f) * inv;
        return true;
    }
};

Mat2D mul(const Mat2D& m1, const Mat2D& m2) noexcept {
    return Mat2D{
        m1.a * m2.a + m1.c * m2.b,
        m1.b * m2.a + m1.d * m2.b,
        m1.a * m2.c + m1.c * m2.d,
        m1.b * m2.c + m1.d * m2.d,
        m1.a * m2.e + m1.c * m2.f + m1.e,
        m1.b * m2.e + m1.d * m2.f + m1.f,
    };
}

bool is_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

char to_lower_c(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

std::string ascii_lower(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) ch = to_lower_c(ch);
    return out;
}

bool eq_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0U; i < a.size(); ++i) {
        if (to_lower_c(a[i]) != to_lower_c(b[i])) return false;
    }
    return true;
}

std::string_view trim_ws(std::string_view sv) noexcept {
    while (!sv.empty() && is_ws(sv.front())) sv.remove_prefix(1U);
    while (!sv.empty() && is_ws(sv.back())) sv.remove_suffix(1U);
    return sv;
}

std::string_view strip_ns_prefix(std::string_view name) noexcept {
    const size_t colon = name.find(':');
    return (colon != std::string_view::npos) ? name.substr(colon + 1U) : name;
}

std::string decode_xml_entities(std::string_view raw) {
    if (raw.find('&') == std::string_view::npos) return std::string(raw);
    std::string out;
    out.reserve(raw.size());
    size_t i = 0U;
    while (i < raw.size()) {
        if (raw[i] != '&') {
            out.push_back(raw[i++]);
            continue;
        }
        const size_t semi = raw.find(';', i + 1U);
        if (semi == std::string_view::npos || semi - i > 16U) {
            out.push_back(raw[i++]);
            continue;
        }
        const std::string_view ent = raw.substr(i + 1U, semi - i - 1U);
        if (ent == "lt") out.push_back('<');
        else if (ent == "gt") out.push_back('>');
        else if (ent == "amp") out.push_back('&');
        else if (ent == "quot") out.push_back('"');
        else if (ent == "apos") out.push_back('\'');
        else if (ent.size() >= 2U && ent[0] == '#') {
            uint32_t cp = 0U;
            bool ok = true;
            if (ent[1] == 'x' || ent[1] == 'X') {
                for (size_t k = 2U; k < ent.size(); ++k) {
                    const char c = ent[k];
                    uint32_t d = 0U;
                    if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') d = 10U + static_cast<uint32_t>(c - 'a');
                    else if (c >= 'A' && c <= 'F') d = 10U + static_cast<uint32_t>(c - 'A');
                    else { ok = false; break; }
                    cp = (cp << 4U) | d;
                }
            } else {
                for (size_t k = 1U; k < ent.size(); ++k) {
                    const char c = ent[k];
                    if (c < '0' || c > '9') { ok = false; break; }
                    cp = cp * 10U + static_cast<uint32_t>(c - '0');
                }
            }
            if (ok && cp > 0U && cp <= 0x7FU) out.push_back(static_cast<char>(cp));
            else if (ok && cp > 0x7FU) out.push_back('?');
            else { out.append(raw.substr(i, semi - i + 1U)); }
        } else {
            out.append(raw.substr(i, semi - i + 1U));
        }
        i = semi + 1U;
    }
    return out;
}

/* -------------------------------------------------------------------------- */
/* Numeric, length, color, and transform parsing (SVG 2 §4, §8.5, §9.3)       */
/* -------------------------------------------------------------------------- */

float read_svg_num(std::string_view s, size_t& i, bool& ok) noexcept {
    ok = false;
    while (i < s.size() && (is_ws(s[i]) || s[i] == ',')) ++i;
    if (i >= s.size()) return 0.0F;
    const size_t start = i;
    if (s[i] == '+' || s[i] == '-') ++i;
    bool seen_digit = false;
    bool seen_dot = false;
    while (i < s.size()) {
        const char ch = s[i];
        if (ch >= '0' && ch <= '9') {
            seen_digit = true;
            ++i;
        } else if (ch == '.' && !seen_dot) {
            /* SVG 2 §9.3.9: a second '.' terminates the current number (e.g. "10.5.3"). */
            seen_dot = true;
            ++i;
        } else {
            break;
        }
    }
    if (!seen_digit) {
        i = start;
        return 0.0F;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        const size_t exp_save = i;
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        bool exp_digit = false;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            exp_digit = true;
            ++i;
        }
        if (!exp_digit) i = exp_save;
    }
    const std::string_view tok = s.substr(start, i - start);
    char buf[64]{};
    const size_t copy_n = std::min(tok.size(), sizeof(buf) - 1U);
    if (copy_n < tok.size()) {
        const std::string tmp(tok);
        char* endp = nullptr;
        const float v = std::strtof(tmp.c_str(), &endp);
        ok = (endp != tmp.c_str()) && std::isfinite(v);
        return ok ? v : 0.0F;
    }
    for (size_t k = 0U; k < copy_n; ++k) buf[k] = tok[k];
    char* endp = nullptr;
    const float v = std::strtof(buf, &endp);
    ok = (endp != buf) && std::isfinite(v);
    return ok ? v : 0.0F;
}

bool read_arc_flag_checked(std::string_view s, size_t& i, bool& out_flag) noexcept {
    while (i < s.size() && (is_ws(s[i]) || s[i] == ',')) ++i;
    if (i >= s.size()) return false;
    if (s[i] == '0') { out_flag = false; ++i; return true; }
    if (s[i] == '1') { out_flag = true; ++i; return true; }
    return false;
}

enum class LenAxis : uint8_t { X, Y, Diag };

bool parse_svg_length_ex(std::string_view raw,
                         float ref_w,
                         float ref_h,
                         float font_px,
                         LenAxis axis,
                         float& out_px) noexcept;

struct CalcParser {
    std::string_view s;
    size_t i = 0U;
    float ref_w = 0.0F;
    float ref_h = 0.0F;
    float font_px = kDefaultFontSizePx;
    LenAxis axis = LenAxis::X;
    int depth = 0;
    bool ok = true;

    void skip_ws() noexcept {
        while (i < s.size() && is_ws(s[i])) ++i;
    }

    float parse_expr() noexcept {
        float val = parse_term();
        while (ok) {
            skip_ws();
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
                const char op = s[i++];
                const float rhs = parse_term();
                val = (op == '+') ? (val + rhs) : (val - rhs);
            } else {
                break;
            }
        }
        return val;
    }

    float parse_term() noexcept {
        float val = parse_factor();
        while (ok) {
            skip_ws();
            if (i < s.size() && (s[i] == '*' || s[i] == '/')) {
                const char op = s[i++];
                const float rhs = parse_factor();
                if (op == '*') val *= rhs;
                else if (std::fabs(rhs) > 1e-12F) val /= rhs;
                else { ok = false; return 0.0F; }
            } else {
                break;
            }
        }
        return val;
    }

    float parse_factor() noexcept {
        skip_ws();
        if (i >= s.size()) { ok = false; return 0.0F; }
        if (s[i] == '(') {
            if (depth >= kMaxCalcDepth) { ok = false; return 0.0F; }
            ++depth;
            ++i;
            const float v = parse_expr();
            --depth;
            skip_ws();
            if (i >= s.size() || s[i] != ')') { ok = false; return 0.0F; }
            ++i;
            return v;
        }
        bool num_ok = false;
        const float num = read_svg_num(s, i, num_ok);
        if (!num_ok) { ok = false; return 0.0F; }
        const size_t us = i;
        while (i < s.size() && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '%')) {
            ++i;
        }
        const std::string_view unit = s.substr(us, i - us);
        if (unit.empty() || eq_ci(unit, "px")) return num;
        if (unit == "%") {
            const double basis_d = (axis == LenAxis::X)
                                       ? static_cast<double>(ref_w)
                                       : ((axis == LenAxis::Y)
                                              ? static_cast<double>(ref_h)
                                              : std::sqrt(
                                                    (static_cast<double>(ref_w) * static_cast<double>(ref_w) +
                                                     static_cast<double>(ref_h) * static_cast<double>(ref_h)) * 0.5));
            return static_cast<float>((static_cast<double>(num) * basis_d) / 100.0);
        }
        if (eq_ci(unit, "pt")) return num * kPxPerPt;
        if (eq_ci(unit, "pc")) return num * kPxPerPc;
        if (eq_ci(unit, "in")) return num * kPxPerInch;
        if (eq_ci(unit, "cm")) return num * kPxPerCm;
        if (eq_ci(unit, "mm")) return num * kPxPerMm;
        if (eq_ci(unit, "q"))  return num * kPxPerQ;
        if (eq_ci(unit, "em")) return num * font_px;
        if (eq_ci(unit, "rem")) return num * kDefaultFontSizePx;
        if (eq_ci(unit, "vw")) return num * 0.01F * ref_w;
        if (eq_ci(unit, "vh")) return num * 0.01F * ref_h;
        if (eq_ci(unit, "vmin")) return num * 0.01F * std::min(ref_w, ref_h);
        if (eq_ci(unit, "vmax")) return num * 0.01F * std::max(ref_w, ref_h);
        ok = false;
        return 0.0F;
    }
};

bool parse_svg_length_ex(std::string_view raw,
                         float ref_w,
                         float ref_h,
                         float font_px,
                         LenAxis axis,
                         float& out_px) noexcept {
    raw = trim_ws(raw);
    if (raw.empty()) return false;
    if (raw.size() >= 6U && eq_ci(raw.substr(0U, 5U), "calc(") && raw.back() == ')') {
        CalcParser cp{raw.substr(5U, raw.size() - 6U), 0U, ref_w, ref_h, font_px, axis, 0, true};
        const float v = cp.parse_expr();
        cp.skip_ws();
        if (cp.ok && cp.i == cp.s.size() && std::isfinite(v)) {
            out_px = v;
            return true;
        }
        return false;
    }
    size_t i = 0U;
    bool ok = false;
    const float val = read_svg_num(raw, i, ok);
    if (!ok) return false;
    const std::string_view unit = trim_ws(raw.substr(i));
    if (unit.empty() || eq_ci(unit, "px")) {
        out_px = val;
        return true;
    }
    if (unit == "%") {
        const double basis_d = (axis == LenAxis::X)
                                   ? static_cast<double>(ref_w)
                                   : ((axis == LenAxis::Y)
                                          ? static_cast<double>(ref_h)
                                          : std::sqrt(
                                                (static_cast<double>(ref_w) * static_cast<double>(ref_w) +
                                                 static_cast<double>(ref_h) * static_cast<double>(ref_h)) * 0.5));
        out_px = static_cast<float>((static_cast<double>(val) * basis_d) / 100.0);
        return true;
    }
    if (eq_ci(unit, "pt")) { out_px = val * kPxPerPt; return true; }
    if (eq_ci(unit, "pc")) { out_px = val * kPxPerPc; return true; }
    if (eq_ci(unit, "in")) { out_px = val * kPxPerInch; return true; }
    if (eq_ci(unit, "cm")) { out_px = val * kPxPerCm; return true; }
    if (eq_ci(unit, "mm")) { out_px = val * kPxPerMm; return true; }
    if (eq_ci(unit, "q"))  { out_px = val * kPxPerQ; return true; }
    if (eq_ci(unit, "em")) { out_px = val * font_px; return true; }
    if (eq_ci(unit, "rem")) { out_px = val * kDefaultFontSizePx; return true; }
    if (eq_ci(unit, "vw")) { out_px = val * 0.01F * ref_w; return true; }
    if (eq_ci(unit, "vh")) { out_px = val * 0.01F * ref_h; return true; }
    if (eq_ci(unit, "vmin")) { out_px = val * 0.01F * std::min(ref_w, ref_h); return true; }
    if (eq_ci(unit, "vmax")) { out_px = val * 0.01F * std::max(ref_w, ref_h); return true; }
    return false;
}

float parse_svg_length(std::string_view raw,
                       float ref_w,
                       float ref_h,
                       float font_px,
                       LenAxis axis,
                       float fallback) noexcept {
    float v = fallback;
    return parse_svg_length_ex(raw, ref_w, ref_h, font_px, axis, v) ? v : fallback;
}

float parse_angle_rad(std::string_view raw, size_t& i, bool& ok) noexcept {
    const float v = read_svg_num(raw, i, ok);
    if (!ok) return 0.0F;
    const size_t save = i;
    while (i < raw.size() && is_ws(raw[i])) ++i;
    const size_t us = i;
    while (i < raw.size() && ((raw[i] >= 'a' && raw[i] <= 'z') || (raw[i] >= 'A' && raw[i] <= 'Z'))) ++i;
    const std::string_view u = raw.substr(us, i - us);
    if (u.empty() || eq_ci(u, "deg")) return v * kDegToRad;
    if (eq_ci(u, "rad")) return v;
    if (eq_ci(u, "turn")) return v * kTwoPi;
    if (eq_ci(u, "grad")) return v / kRadToGrad;
    i = save;
    return v * kDegToRad;
}

Mat2D parse_transform_list(std::string_view raw, bool& out_valid) noexcept {
    out_valid = false;
    Mat2D res = Mat2D::identity();
    size_t i = 0U;
    bool parsed_any = false;
    bool ok_all = true;
    while (i < raw.size()) {
        while (i < raw.size() && (is_ws(raw[i]) || raw[i] == ',' || raw[i] == ';')) ++i;
        if (i >= raw.size()) break;
        const size_t ns = i;
        while (i < raw.size() && ((raw[i] >= 'a' && raw[i] <= 'z') || (raw[i] >= 'A' && raw[i] <= 'Z'))) ++i;
        const std::string_view fn = raw.substr(ns, i - ns);
        while (i < raw.size() && is_ws(raw[i])) ++i;
        if (fn.empty() || i >= raw.size() || raw[i] != '(') { ok_all = false; break; }
        ++i;
        const size_t close = raw.find(')', i);
        if (close == std::string_view::npos) { ok_all = false; break; }
        const std::string_view args = raw.substr(i, close - i);
        i = close + 1U;

        std::array<float, 6> nums{};
        size_t n_count = 0U;
        size_t ai = 0U;
        if (eq_ci(fn, "rotate")) {
            bool ok0 = false, ok1 = false, ok2 = false;
            const float ang = parse_angle_rad(args, ai, ok0);
            if (!ok0) { ok_all = false; break; }
            const float cx = read_svg_num(args, ai, ok1);
            const float cy = read_svg_num(args, ai, ok2);
            if (ok1 && ok2) {
                res = mul(res, mul(Mat2D::translate(cx, cy),
                                   mul(Mat2D::rotate_rad(ang), Mat2D::translate(-cx, -cy))));
            } else {
                res = mul(res, Mat2D::rotate_rad(ang));
            }
            parsed_any = true;
            continue;
        }
        if (eq_ci(fn, "skewx") || eq_ci(fn, "skewy")) {
            bool ok0 = false;
            const float ang = parse_angle_rad(args, ai, ok0);
            if (!ok0) { ok_all = false; break; }
            res = mul(res, eq_ci(fn, "skewx") ? Mat2D::skew_x_rad(ang) : Mat2D::skew_y_rad(ang));
            parsed_any = true;
            continue;
        }
        while (n_count < nums.size()) {
            bool ok = false;
            const float v = read_svg_num(args, ai, ok);
            if (!ok) break;
            /* Allow CSS length units inside SVG <style> transform properties (e.g. translate(29px, 11px)). */
            const size_t us = ai;
            while (ai < args.size() && ((args[ai] >= 'a' && args[ai] <= 'z') ||
                                        (args[ai] >= 'A' && args[ai] <= 'Z') ||
                                        args[ai] == '%')) {
                ++ai;
            }
            const std::string_view u = args.substr(us, ai - us);
            float scale_u = 1.0F;
            if (eq_ci(u, "pt")) scale_u = kPxPerPt;
            else if (eq_ci(u, "pc")) scale_u = kPxPerPc;
            else if (eq_ci(u, "in")) scale_u = kPxPerInch;
            else if (eq_ci(u, "cm")) scale_u = kPxPerCm;
            else if (eq_ci(u, "mm")) scale_u = kPxPerMm;
            else if (eq_ci(u, "q"))  scale_u = kPxPerQ;
            else if (eq_ci(u, "em") || eq_ci(u, "rem")) scale_u = kDefaultFontSizePx;
            nums[n_count++] = v * scale_u;
        }
        if (eq_ci(fn, "matrix") && n_count == 6U) {
            res = mul(res, Mat2D{nums[0], nums[1], nums[2], nums[3], nums[4], nums[5]});
            parsed_any = true;
        } else if (eq_ci(fn, "translate") && n_count >= 1U) {
            res = mul(res, Mat2D::translate(nums[0], n_count >= 2U ? nums[1] : 0.0F));
            parsed_any = true;
        } else if (eq_ci(fn, "scale") && n_count >= 1U) {
            const float sy = (n_count >= 2U) ? nums[1] : nums[0];
            res = mul(res, Mat2D::scale(nums[0], sy));
            parsed_any = true;
        } else if (eq_ci(fn, "translatex") && n_count >= 1U) {
            res = mul(res, Mat2D::translate(nums[0], 0.0F));
            parsed_any = true;
        } else if (eq_ci(fn, "translatey") && n_count >= 1U) {
            res = mul(res, Mat2D::translate(0.0F, nums[0]));
            parsed_any = true;
        } else if (eq_ci(fn, "scalex") && n_count >= 1U) {
            res = mul(res, Mat2D::scale(nums[0], 1.0F));
            parsed_any = true;
        } else if (eq_ci(fn, "scaley") && n_count >= 1U) {
            res = mul(res, Mat2D::scale(1.0F, nums[0]));
            parsed_any = true;
        } else {
            ok_all = false;
            break;
        }
    }
    out_valid = ok_all && parsed_any;
    return res;
}

Mat2D parse_transform_list(std::string_view raw) noexcept {
    bool dummy = false;
    return parse_transform_list(raw, dummy);
}

bool parse_viewbox(std::string_view vb, float& vx, float& vy, float& vw, float& vh) noexcept {
    size_t i = 0U;
    bool ok1 = false, ok2 = false, ok3 = false, ok4 = false;
    vx = read_svg_num(vb, i, ok1);
    vy = read_svg_num(vb, i, ok2);
    vw = read_svg_num(vb, i, ok3);
    vh = read_svg_num(vb, i, ok4);
    return ok1 && ok2 && ok3 && ok4 && vw >= 0.0F && vh >= 0.0F;
}

Mat2D compute_viewbox_matrix(float dst_x,
                             float dst_y,
                             float dst_w,
                             float dst_h,
                             float vb_x,
                             float vb_y,
                             float vb_w,
                             float vb_h,
                             std::string_view par_raw) noexcept {
    if (vb_w <= 0.0F || vb_h <= 0.0F || dst_w <= 0.0F || dst_h <= 0.0F) {
        return Mat2D::translate(dst_x, dst_y);
    }
    std::string_view par = trim_ws(par_raw);
    std::string_view align = "xMidYMid";
    bool slice = false;
    if (!par.empty()) {
        size_t sp = 0U;
        while (sp < par.size() && !is_ws(par[sp])) ++sp;
        std::string_view tok1 = par.substr(0U, sp);
        if (eq_ci(tok1, "defer")) {
            par = trim_ws(par.substr(sp));
            sp = 0U;
            while (sp < par.size() && !is_ws(par[sp])) ++sp;
            tok1 = par.substr(0U, sp);
        }
        if (!tok1.empty()) align = tok1;
        const std::string_view tok2 = trim_ws(par.substr(sp));
        if (eq_ci(tok2, "slice")) slice = true;
    }
    const float sx = dst_w / vb_w;
    const float sy = dst_h / vb_h;
    if (eq_ci(align, "none")) {
        return mul(Mat2D::translate(dst_x, dst_y),
                   mul(Mat2D::scale(sx, sy), Mat2D::translate(-vb_x, -vb_y)));
    }
    const float s = slice ? std::max(sx, sy) : std::min(sx, sy);
    float fx = kHalf;
    float fy = kHalf;
    if (align.size() >= 4U) {
        const std::string_view ax = align.substr(0U, 4U);
        if (eq_ci(ax, "xMin")) fx = 0.0F;
        else if (eq_ci(ax, "xMax")) fx = 1.0F;
    }
    if (align.size() >= 8U) {
        const std::string_view ay = align.substr(4U, 4U);
        if (eq_ci(ay, "YMin")) fy = 0.0F;
        else if (eq_ci(ay, "YMax")) fy = 1.0F;
    }
    const float tx = dst_x + (dst_w - vb_w * s) * fx;
    const float ty = dst_y + (dst_h - vb_h * s) * fy;
    return mul(Mat2D::translate(tx, ty), mul(Mat2D::scale(s, s), Mat2D::translate(-vb_x, -vb_y)));
}

std::string extract_url_id(std::string_view v) {
    v = trim_ws(v);
    if (v.size() < 6U) return {};
    if (!eq_ci(v.substr(0U, 4U), "url(")) return {};
    const size_t close = v.find(')', 4U);
    if (close == std::string_view::npos) return {};
    std::string_view inner = trim_ws(v.substr(4U, close - 4U));
    if (inner.size() >= 2U &&
        ((inner.front() == '"' && inner.back() == '"') ||
         (inner.front() == '\'' && inner.back() == '\''))) {
        inner = trim_ws(inner.substr(1U, inner.size() - 2U));
    }
    if (!inner.empty() && inner.front() == '#') inner.remove_prefix(1U);
    std::string decoded;
    decoded.reserve(inner.size());
    for (size_t k = 0U; k < inner.size(); ++k) {
        if (inner[k] == '%' && k + 2U < inner.size()) {
            auto hv = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return -1;
            };
            const int hi = hv(inner[k + 1U]);
            const int lo = hv(inner[k + 2U]);
            if (hi >= 0 && lo >= 0) {
                decoded.push_back(static_cast<char>((hi << 4) | lo));
                k += 2U;
                continue;
            }
        }
        decoded.push_back(inner[k]);
    }
    return decoded;
}

std::string extract_hash_ref(std::string_view v) {
    v = trim_ws(v);
    if (v.size() < 2U || v.front() != '#') return {};
    return std::string(v.substr(1U));
}

std::string extract_url_fallback(std::string_view v) {
    v = trim_ws(v);
    const size_t close = v.find(')');
    if (close == std::string_view::npos || close + 1U >= v.size()) return {};
    return std::string(trim_ws(v.substr(close + 1U)));
}

/* -------------------------------------------------------------------------- */
/* Iterative XML DOM tree                                                     */
/* -------------------------------------------------------------------------- */

struct SvgAttr {
    std::string name;
    std::string val;
};

struct SvgNode {
    std::string tag_lower;
    std::string id;
    std::vector<std::string> classes;
    std::vector<SvgAttr> attrs;
    std::string text;
    int parent = -1;
    std::vector<int> children;
};

struct SvgDom {
    std::vector<SvgNode> nodes;
    std::unordered_map<std::string, int> by_id;
    int root_svg = -1;
    std::string style_css;

    const std::string* find_attr(int node_idx, std::string_view key) const noexcept {
        if (node_idx < 0 || static_cast<size_t>(node_idx) >= nodes.size()) return nullptr;
        for (const auto& a : nodes[static_cast<size_t>(node_idx)].attrs) {
            if (eq_ci(a.name, key)) return &a.val;
        }
        return nullptr;
    }

    std::string attr_str(int node_idx, std::string_view key) const {
        const std::string* p = find_attr(node_idx, key);
        return p ? *p : std::string{};
    }

    int find_id(std::string_view id) const noexcept {
        if (id.empty()) return -1;
        const auto it = by_id.find(std::string(id));
        return (it != by_id.end()) ? it->second : -1;
    }
};

void split_classes(std::string_view raw, std::vector<std::string>& out) {
    size_t i = 0U;
    while (i < raw.size()) {
        while (i < raw.size() && is_ws(raw[i])) ++i;
        const size_t s = i;
        while (i < raw.size() && !is_ws(raw[i])) ++i;
        if (i > s) out.emplace_back(raw.substr(s, i - s));
    }
}

bool parse_svg_dom(std::string_view src, SvgDom& dom) {
    dom = SvgDom{};
    std::vector<int> open_stack;
    size_t pos = 0U;
    if (src.size() >= 3U && static_cast<uint8_t>(src[0]) == 0xEFU &&
        static_cast<uint8_t>(src[1]) == 0xBBU && static_cast<uint8_t>(src[2]) == 0xBFU) {
        pos = 3U;
    }

    while (pos < src.size() && dom.nodes.size() < kMaxXmlNodes) {
        const size_t lt = src.find('<', pos);
        if (lt == std::string_view::npos) break;
        if (lt > pos && !open_stack.empty()) {
            const int cur = open_stack.back();
            if (dom.nodes[static_cast<size_t>(cur)].tag_lower == "style") {
                dom.nodes[static_cast<size_t>(cur)].text.append(
                    decode_xml_entities(src.substr(pos, lt - pos)));
            }
        }
        if (lt + 1U >= src.size()) break;

        if (src.substr(lt, 4U) == "<!--") {
            const size_t end = src.find("-->", lt + 4U);
            if (end == std::string_view::npos) break;
            pos = end + 3U;
            continue;
        }
        if (src.substr(lt, 9U) == "<![CDATA[") {
            const size_t end = src.find("]]>", lt + 9U);
            if (end == std::string_view::npos) break;
            if (!open_stack.empty()) {
                const int cur = open_stack.back();
                if (dom.nodes[static_cast<size_t>(cur)].tag_lower == "style") {
                    dom.nodes[static_cast<size_t>(cur)].text.append(src.substr(lt + 9U, end - (lt + 9U)));
                }
            }
            pos = end + 3U;
            continue;
        }
        if (src[lt + 1U] == '?') {
            const size_t end = src.find("?>", lt + 2U);
            if (end == std::string_view::npos) break;
            pos = end + 2U;
            continue;
        }
        if (src[lt + 1U] == '!') {
            const size_t end = src.find('>', lt + 2U);
            if (end == std::string_view::npos) break;
            pos = end + 1U;
            continue;
        }
        if (src[lt + 1U] == '/') {
            const size_t end = src.find('>', lt + 2U);
            if (end == std::string_view::npos) break;
            const std::string close_name =
                ascii_lower(strip_ns_prefix(trim_ws(src.substr(lt + 2U, end - (lt + 2U)))));
            for (size_t k = open_stack.size(); k > 0U; --k) {
                const int ni = open_stack[k - 1U];
                if (dom.nodes[static_cast<size_t>(ni)].tag_lower == close_name) {
                    if (close_name == "style") {
                        dom.style_css.append(dom.nodes[static_cast<size_t>(ni)].text);
                        dom.style_css.push_back('\n');
                    }
                    open_stack.resize(k - 1U);
                    break;
                }
            }
            pos = end + 1U;
            continue;
        }

        size_t i = lt + 1U;
        while (i < src.size() && !is_ws(src[i]) && src[i] != '>' && src[i] != '/') ++i;
        const std::string_view full_tag = src.substr(lt + 1U, i - (lt + 1U));
        std::string tag_low = ascii_lower(strip_ns_prefix(full_tag));

        SvgNode node;
        node.tag_lower = std::move(tag_low);
        bool self_closing = false;

        while (i < src.size() && src[i] != '>') {
            while (i < src.size() && is_ws(src[i])) ++i;
            if (i >= src.size()) break;
            if (src[i] == '/') {
                self_closing = true;
                ++i;
                continue;
            }
            if (src[i] == '>') break;
            const size_t ks = i;
            while (i < src.size() && !is_ws(src[i]) && src[i] != '=' && src[i] != '>' && src[i] != '/') ++i;
            const std::string_view raw_k = src.substr(ks, i - ks);
            while (i < src.size() && is_ws(src[i])) ++i;
            std::string aval;
            if (i < src.size() && src[i] == '=') {
                ++i;
                while (i < src.size() && is_ws(src[i])) ++i;
                if (i < src.size() && (src[i] == '"' || src[i] == '\'')) {
                    const char q = src[i++];
                    const size_t vs = i;
                    while (i < src.size() && src[i] != q) ++i;
                    aval = decode_xml_entities(src.substr(vs, i - vs));
                    if (i < src.size()) ++i;
                } else {
                    const size_t vs = i;
                    while (i < src.size() && !is_ws(src[i]) && src[i] != '>' && src[i] != '/') ++i;
                    aval = decode_xml_entities(src.substr(vs, i - vs));
                }
            }
            if (!raw_k.empty()) {
                std::string k_low = ascii_lower(raw_k);
                if (k_low == "id" && !aval.empty()) node.id = aval;
                else if (k_low == "class") split_classes(aval, node.classes);
                node.attrs.push_back(SvgAttr{std::move(k_low), std::move(aval)});
            }
        }
        if (i < src.size() && src[i] == '>') ++i;
        pos = i;

        const int new_idx = static_cast<int>(dom.nodes.size());
        if (!open_stack.empty()) {
            node.parent = open_stack.back();
            dom.nodes[static_cast<size_t>(node.parent)].children.push_back(new_idx);
        }
        if (!node.id.empty()) {
            dom.by_id.emplace(node.id, new_idx);
        }
        if (dom.root_svg < 0 && node.tag_lower == "svg") {
            dom.root_svg = new_idx;
        }
        dom.nodes.push_back(std::move(node));
        if (!self_closing && open_stack.size() < kMaxXmlDepth) {
            open_stack.push_back(new_idx);
        }
    }
    return dom.root_svg >= 0;
}

/* -------------------------------------------------------------------------- */
/* Minimal CSS rule engine for SVG <style> blocks                             */
/* -------------------------------------------------------------------------- */

struct CssDecl {
    std::string prop;
    std::string val;
    bool important = false;
};

struct SimpleSel {
    std::string tag;
    std::string id;
    std::vector<std::string> classes;
    bool wildcard = false;
};

struct SelPart {
    SimpleSel simple;
    bool child_combinator = false; /* true for '>' from previous */
};

struct CssRule {
    std::vector<SelPart> chain;
    uint32_t specificity = 0U;
    size_t order = 0U;
    std::vector<CssDecl> decls;
};

std::vector<CssDecl> parse_css_decls(std::string_view body) {
    std::vector<CssDecl> out;
    size_t cur = 0U;
    while (cur < body.size()) {
        const size_t semi = body.find(';', cur);
        const std::string_view part =
            body.substr(cur, (semi == std::string_view::npos) ? (body.size() - cur) : (semi - cur));
        const size_t colon = part.find(':');
        if (colon != std::string_view::npos) {
            std::string_view p = trim_ws(part.substr(0U, colon));
            std::string_view v = trim_ws(part.substr(colon + 1U));
            bool important = false;
            if (v.size() >= 10U) {
                const size_t bang = v.rfind('!');
                if (bang != std::string_view::npos && eq_ci(trim_ws(v.substr(bang + 1U)), "important")) {
                    important = true;
                    v = trim_ws(v.substr(0U, bang));
                }
            }
            if (!p.empty() && !v.empty()) {
                const std::string key = (p.size() >= 2U && p[0] == '-' && p[1] == '-')
                                            ? std::string(p)
                                            : ascii_lower(p);
                out.push_back(CssDecl{key, std::string(v), important});
            }
        }
        if (semi == std::string_view::npos) break;
        cur = semi + 1U;
    }
    return out;
}

bool parse_simple_selector(std::string_view tok, SimpleSel& out, uint32_t& spec) {
    tok = trim_ws(tok);
    if (tok.empty()) return false;
    size_t i = 0U;
    while (i < tok.size()) {
        const char ch = tok[i];
        if (ch == '*') {
            out.wildcard = true;
            ++i;
        } else if (ch == '#') {
            ++i;
            const size_t s = i;
            while (i < tok.size() && tok[i] != '.' && tok[i] != '#' && tok[i] != ':' && tok[i] != '[') ++i;
            if (i > s) {
                out.id.assign(tok.substr(s, i - s));
                spec += kSpecIdWeight;
            }
        } else if (ch == '.') {
            ++i;
            const size_t s = i;
            while (i < tok.size() && tok[i] != '.' && tok[i] != '#' && tok[i] != ':' && tok[i] != '[') ++i;
            if (i > s) {
                out.classes.emplace_back(tok.substr(s, i - s));
                spec += kSpecClassWeight;
            }
        } else if (ch == ':' || ch == '[') {
            return false; /* Unsupported pseudo/attr selector: never false-match. */
        } else {
            const size_t s = i;
            while (i < tok.size() && tok[i] != '.' && tok[i] != '#' && tok[i] != ':' && tok[i] != '[') ++i;
            if (i > s) {
                out.tag = ascii_lower(tok.substr(s, i - s));
                spec += kSpecTypeWeight;
            }
        }
    }
    return out.wildcard || !out.tag.empty() || !out.id.empty() || !out.classes.empty();
}

std::vector<CssRule> parse_style_sheet(std::string_view css) {
    std::vector<CssRule> rules;
    std::string cleaned;
    cleaned.reserve(css.size());
    size_t p = 0U;
    while (p < css.size()) {
        if (p + 1U < css.size() && css[p] == '/' && css[p + 1U] == '*') {
            const size_t end = css.find("*/", p + 2U);
            if (end == std::string_view::npos) break;
            p = end + 2U;
            continue;
        }
        cleaned.push_back(css[p++]);
    }
    size_t pos = 0U;
    size_t ord = 0U;
    while (pos < cleaned.size() && rules.size() < kMaxStyleRules) {
        const size_t lb = cleaned.find('{', pos);
        if (lb == std::string::npos) break;
        const size_t rb = cleaned.find('}', lb + 1U);
        if (rb == std::string::npos) break;
        const std::string_view sel_list = trim_ws(std::string_view(cleaned).substr(pos, lb - pos));
        const std::string_view decl_body = std::string_view(cleaned).substr(lb + 1U, rb - lb - 1U);
        pos = rb + 1U;
        if (sel_list.empty() || sel_list.front() == '@') continue;
        const std::vector<CssDecl> decls = parse_css_decls(decl_body);
        if (decls.empty()) continue;

        size_t sc = 0U;
        while (sc < sel_list.size() && rules.size() < kMaxStyleRules) {
            const size_t comma = sel_list.find(',', sc);
            const std::string_view sel = trim_ws(
                sel_list.substr(sc, (comma == std::string_view::npos) ? (sel_list.size() - sc) : (comma - sc)));
            sc = (comma == std::string_view::npos) ? sel_list.size() : (comma + 1U);
            if (sel.empty()) continue;

            CssRule rule;
            rule.decls = decls;
            rule.order = ord++;
            bool valid = true;
            bool next_child = false;
            size_t si = 0U;
            while (si < sel.size()) {
                while (si < sel.size() && is_ws(sel[si])) ++si;
                if (si >= sel.size()) break;
                if (sel[si] == '>') { next_child = true; ++si; continue; }
                if (sel[si] == '+' || sel[si] == '~') { valid = false; break; }
                const size_t ts = si;
                int pdepth = 0;
                int bdepth = 0;
                while (si < sel.size()) {
                    const char c = sel[si];
                    if (c == '(') ++pdepth;
                    else if (c == ')' && pdepth > 0) --pdepth;
                    else if (c == '[') ++bdepth;
                    else if (c == ']' && bdepth > 0) --bdepth;
                    else if (pdepth == 0 && bdepth == 0 && (is_ws(c) || c == '>')) break;
                    ++si;
                }
                SimpleSel ss;
                if (!parse_simple_selector(sel.substr(ts, si - ts), ss, rule.specificity)) {
                    valid = false;
                    break;
                }
                rule.chain.push_back(SelPart{std::move(ss), next_child});
                next_child = false;
            }
            if (valid && !rule.chain.empty()) {
                rules.push_back(std::move(rule));
            }
        }
    }
    return rules;
}

bool match_simple(const SvgNode& node, const SimpleSel& sel) noexcept {
    if (!sel.tag.empty() && node.tag_lower != sel.tag) return false;
    if (!sel.id.empty() && node.id != sel.id) return false;
    for (const std::string& cls : sel.classes) {
        if (std::find(node.classes.begin(), node.classes.end(), cls) == node.classes.end()) {
            return false;
        }
    }
    return true;
}

bool match_rule(const SvgDom& dom, int node_idx, const CssRule& rule, int shadow_stop = -1) noexcept {
    if (rule.chain.empty() || node_idx < 0) return false;
    int part = static_cast<int>(rule.chain.size()) - 1;
    if (!match_simple(dom.nodes[static_cast<size_t>(node_idx)], rule.chain[static_cast<size_t>(part)].simple)) {
        return false;
    }
    int cur = node_idx;
    while (part > 0) {
        if (shadow_stop >= 0 && cur == shadow_stop) return false;
        const bool require_parent = rule.chain[static_cast<size_t>(part)].child_combinator;
        --part;
        cur = dom.nodes[static_cast<size_t>(cur)].parent;
        if (require_parent) {
            if (cur < 0 ||
                !match_simple(dom.nodes[static_cast<size_t>(cur)], rule.chain[static_cast<size_t>(part)].simple)) {
                return false;
            }
        } else {
            bool found = false;
            while (cur >= 0) {
                if (match_simple(dom.nodes[static_cast<size_t>(cur)], rule.chain[static_cast<size_t>(part)].simple)) {
                    found = true;
                    break;
                }
                if (shadow_stop >= 0 && cur == shadow_stop) break;
                cur = dom.nodes[static_cast<size_t>(cur)].parent;
            }
            if (!found) return false;
        }
    }
    return true;
}

/* -------------------------------------------------------------------------- */
/* SVG 2 Path parser with W3C Appendix F.6 elliptical arc conversion          */
/* -------------------------------------------------------------------------- */

struct MarkerVertex {
    Pt pt{0.0F, 0.0F};
    float in_dx = 0.0F;
    float in_dy = 0.0F;
    float out_dx = 0.0F;
    float out_dy = 0.0F;
    bool has_in = false;
    bool has_out = false;
};

struct Subpath {
    std::vector<Pt> pts;
    std::vector<MarkerVertex> vertices;
    bool closed = false;
};

void flatten_quad(Pt p0, Pt p1, Pt p2, std::vector<Pt>& out) {
    const float mx = (p0.x + 2.0F * p1.x + p2.x) * kQuarter;
    const float my = (p0.y + 2.0F * p1.y + p2.y) * kQuarter;
    const float lx = (p0.x + p2.x) * kHalf;
    const float ly = (p0.y + p2.y) * kHalf;
    if (std::hypot(mx - lx, my - ly) <= kBezierFlatTol || out.size() >= kMaxSubpathPts) {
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
    if (depth >= kMaxBezierDepth || out.size() >= kMaxSubpathPts) {
        out.push_back(p3);
        return;
    }
    const float d1 = std::hypot(p1.x - (p0.x * 2.0F + p3.x) * kThird,
                                p1.y - (p0.y * 2.0F + p3.y) * kThird);
    const float d2 = std::hypot(p2.x - (p0.x + p3.x * 2.0F) * kThird,
                                p2.y - (p0.y + p3.y * 2.0F) * kThird);
    if (d1 + d2 <= kBezierFlatTol) {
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

float vec_angle(float ux, float uy, float vx, float vy) noexcept {
    const float dot = ux * vx + uy * vy;
    const float len = std::hypot(ux, uy) * std::hypot(vx, vy);
    if (len <= 1e-12F) return 0.0F;
    const float ang = std::acos(std::clamp(dot / len, -1.0F, 1.0F));
    return ((ux * vy - uy * vx) < 0.0F) ? -ang : ang;
}

/* W3C SVG 2 Appendix F.6 endpoint-to-center elliptical arc conversion. */
void append_elliptical_arc(Pt p0,
                           Pt p1,
                           float rx_in,
                           float ry_in,
                           float phi_deg,
                           bool large_arc,
                           bool sweep,
                           std::vector<Pt>& out) {
    if (std::fabs(p0.x - p1.x) <= kEps && std::fabs(p0.y - p1.y) <= kEps) return;
    float rx = std::fabs(rx_in);
    float ry = std::fabs(ry_in);
    if (rx <= kEps || ry <= kEps) {
        out.push_back(p1);
        return;
    }
    const float phi = phi_deg * kDegToRad;
    const float cosp = std::cos(phi);
    const float sinp = std::sin(phi);
    const float dx2 = (p0.x - p1.x) * kHalf;
    const float dy2 = (p0.y - p1.y) * kHalf;
    const float x1p = cosp * dx2 + sinp * dy2;
    const float y1p = -sinp * dx2 + cosp * dy2;

    float rx2 = rx * rx;
    float ry2 = ry * ry;
    const float x1p2 = x1p * x1p;
    const float y1p2 = y1p * y1p;
    const float lambda = x1p2 / rx2 + y1p2 / ry2;
    if (lambda > 1.0F) {
        const float sl = std::sqrt(lambda);
        rx *= sl;
        ry *= sl;
        rx2 = rx * rx;
        ry2 = ry * ry;
    }

    const float denom = rx2 * y1p2 + ry2 * x1p2;
    const float numer = std::max(0.0F, rx2 * ry2 - denom);
    const float coef = ((large_arc == sweep) ? -1.0F : 1.0F) *
                       (denom > 1e-12F ? std::sqrt(numer / denom) : 0.0F);
    const float cxp = coef * (rx * y1p / ry);
    const float cyp = coef * (-ry * x1p / rx);
    const float cx = cosp * cxp - sinp * cyp + (p0.x + p1.x) * kHalf;
    const float cy = sinp * cxp + cosp * cyp + (p0.y + p1.y) * kHalf;

    const float ux = (x1p - cxp) / rx;
    const float uy = (y1p - cyp) / ry;
    const float vx = (-x1p - cxp) / rx;
    const float vy = (-y1p - cyp) / ry;
    const float theta1 = vec_angle(1.0F, 0.0F, ux, uy);
    float dtheta = vec_angle(ux, uy, vx, vy);
    if (!sweep && dtheta > 0.0F) dtheta -= kTwoPi;
    else if (sweep && dtheta < 0.0F) dtheta += kTwoPi;

    const int segs = std::max(1, static_cast<int>(std::ceil(std::fabs(dtheta) / kHalfPi)));
    const float step = dtheta / static_cast<float>(segs);
    const float alpha = (4.0F / 3.0F) * std::tan(step * kQuarter);

    auto eval_pt = [&](float th) -> Pt {
        const float ct = std::cos(th);
        const float st = std::sin(th);
        return Pt{cx + rx * cosp * ct - ry * sinp * st, cy + rx * sinp * ct + ry * cosp * st};
    };
    auto eval_der = [&](float th) -> Pt {
        const float ct = std::cos(th);
        const float st = std::sin(th);
        return Pt{-rx * cosp * st - ry * sinp * ct, -rx * sinp * st + ry * cosp * ct};
    };

    float t = theta1;
    Pt cur_p = p0;
    for (int s = 0; s < segs; ++s) {
        const float t_next = (s + 1 == segs) ? (theta1 + dtheta) : (t + step);
        const Pt end_p = (s + 1 == segs) ? p1 : eval_pt(t_next);
        const Pt d0 = eval_der(t);
        const Pt d1 = eval_der(t_next);
        const Pt c1{cur_p.x + alpha * d0.x, cur_p.y + alpha * d0.y};
        const Pt c2{end_p.x - alpha * d1.x, end_p.y - alpha * d1.y};
        flatten_cubic(cur_p, c1, c2, end_p, out, 0);
        cur_p = end_p;
        t = t_next;
    }
}

void parse_svg_path_subpaths(std::string_view d, std::vector<Subpath>& out_subpaths) {
    out_subpaths.clear();
    Subpath cur_sub;
    Pt cur{0.0F, 0.0F};
    Pt start_pt{0.0F, 0.0F};
    Pt last_ctrl{0.0F, 0.0F};
    double bearing_deg = 0.0;
    char cmd = '\0';
    char prev_cmd = '\0';
    size_t i = 0U;

    auto rot_bearing = [&](float dx, float dy) -> Pt {
        constexpr double kTrigZeroSnap = 1e-12;
        constexpr double kDegToRadD = 3.14159265358979323846 / 180.0;
        if (std::fabs(bearing_deg) <= kTrigZeroSnap) return Pt{dx, dy};
        const double rad = bearing_deg * kDegToRadD;
        double cs = std::cos(rad);
        double sn = std::sin(rad);
        if (std::fabs(cs) < kTrigZeroSnap) cs = 0.0;
        if (std::fabs(sn) < kTrigZeroSnap) sn = 0.0;
        const double dxd = static_cast<double>(dx);
        const double dyd = static_cast<double>(dy);
        return Pt{static_cast<float>(dxd * cs - dyd * sn), static_cast<float>(dxd * sn + dyd * cs)};
    };
    auto add_seg_vertex = [&](Pt p0, Pt out_d, Pt in_d, Pt p1) {
        if (cur_sub.vertices.empty()) {
            cur_sub.vertices.push_back(MarkerVertex{p0, 0.0F, 0.0F, out_d.x, out_d.y, false,
                                                    std::hypot(out_d.x, out_d.y) > kEps});
        } else {
            MarkerVertex& prev_v = cur_sub.vertices.back();
            if (!prev_v.has_out && std::hypot(out_d.x, out_d.y) > kEps) {
                prev_v.out_dx = out_d.x;
                prev_v.out_dy = out_d.y;
                prev_v.has_out = true;
            }
        }
        cur_sub.vertices.push_back(MarkerVertex{p1, in_d.x, in_d.y, 0.0F, 0.0F,
                                                std::hypot(in_d.x, in_d.y) > kEps, false});
    };
    auto flush_on_err = [&]() {
        if (!cur_sub.pts.empty()) out_subpaths.push_back(std::move(cur_sub));
    };

    while (i < d.size()) {
        while (i < d.size() && (is_ws(d[i]) || d[i] == ',')) ++i;
        if (i >= d.size()) break;
        const char ch = d[i];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
            cmd = ch;
            ++i;
            if (cmd == 'Z' || cmd == 'z') {
                if (!cur_sub.pts.empty()) {
                    const Pt d_close{start_pt.x - cur.x, start_pt.y - cur.y};
                    if (std::hypot(d_close.x, d_close.y) > kEps) {
                        add_seg_vertex(cur, d_close, d_close, start_pt);
                    }
                    if (cur_sub.vertices.size() >= 2U) {
                        MarkerVertex& last_v = cur_sub.vertices.back();
                        MarkerVertex& first_v = cur_sub.vertices.front();
                        if (last_v.has_in && !first_v.has_in) {
                            first_v.in_dx = last_v.in_dx;
                            first_v.in_dy = last_v.in_dy;
                            first_v.has_in = true;
                        }
                        if (first_v.has_out && !last_v.has_out) {
                            last_v.out_dx = first_v.out_dx;
                            last_v.out_dy = first_v.out_dy;
                            last_v.has_out = true;
                        }
                    }
                    cur_sub.closed = true;
                    out_subpaths.push_back(std::move(cur_sub));
                    cur_sub = Subpath{};
                }
                cur = start_pt;
                prev_cmd = cmd;
                continue;
            }
        }
        const bool rel = (cmd >= 'a' && cmd <= 'z');
        switch (cmd) {
            case 'B':
            case 'b': {
                bool ok1 = false;
                const float deg = read_svg_num(d, i, ok1);
                if (!ok1) { flush_on_err(); return; }
                bearing_deg = rel ? (bearing_deg + static_cast<double>(deg)) : static_cast<double>(deg);
                prev_cmd = cmd;
                break;
            }
            case 'M':
            case 'm': {
                bool ok1 = false, ok2 = false;
                const float x = read_svg_num(d, i, ok1);
                const float y = read_svg_num(d, i, ok2);
                if (!ok1 || !ok2) { flush_on_err(); return; }
                if (!cur_sub.pts.empty()) {
                    out_subpaths.push_back(std::move(cur_sub));
                    cur_sub = Subpath{};
                }
                if (rel) {
                    const Pt r = rot_bearing(x, y);
                    cur = Pt{cur.x + r.x, cur.y + r.y};
                } else {
                    cur = Pt{x, y};
                }
                start_pt = cur;
                cur_sub.pts.push_back(cur);
                prev_cmd = cmd;
                cmd = rel ? 'l' : 'L';
                break;
            }
            case 'L':
            case 'l': {
                bool ok1 = false, ok2 = false;
                const float x = read_svg_num(d, i, ok1);
                const float y = read_svg_num(d, i, ok2);
                if (!ok1 || !ok2) { flush_on_err(); return; }
                if (cur_sub.pts.empty()) cur_sub.pts.push_back(cur);
                const Pt prev_p = cur;
                if (rel) {
                    const Pt r = rot_bearing(x, y);
                    cur = Pt{cur.x + r.x, cur.y + r.y};
                } else {
                    cur = Pt{x, y};
                }
                cur_sub.pts.push_back(cur);
                add_seg_vertex(prev_p, Pt{cur.x - prev_p.x, cur.y - prev_p.y},
                               Pt{cur.x - prev_p.x, cur.y - prev_p.y}, cur);
                prev_cmd = cmd;
                break;
            }
            case 'H':
            case 'h': {
                bool ok1 = false;
                const float x = read_svg_num(d, i, ok1);
                if (!ok1) { flush_on_err(); return; }
                if (cur_sub.pts.empty()) cur_sub.pts.push_back(cur);
                const Pt prev_p = cur;
                if (rel) {
                    const Pt r = rot_bearing(x, 0.0F);
                    cur = Pt{cur.x + r.x, cur.y + r.y};
                } else {
                    cur.x = x;
                }
                cur_sub.pts.push_back(cur);
                add_seg_vertex(prev_p, Pt{cur.x - prev_p.x, cur.y - prev_p.y},
                               Pt{cur.x - prev_p.x, cur.y - prev_p.y}, cur);
                prev_cmd = cmd;
                break;
            }
            case 'V':
            case 'v': {
                bool ok1 = false;
                const float y = read_svg_num(d, i, ok1);
                if (!ok1) { flush_on_err(); return; }
                if (cur_sub.pts.empty()) cur_sub.pts.push_back(cur);
                const Pt prev_p = cur;
                if (rel) {
                    const Pt r = rot_bearing(0.0F, y);
                    cur = Pt{cur.x + r.x, cur.y + r.y};
                } else {
                    cur.y = y;
                }
                cur_sub.pts.push_back(cur);
                add_seg_vertex(prev_p, Pt{cur.x - prev_p.x, cur.y - prev_p.y},
                               Pt{cur.x - prev_p.x, cur.y - prev_p.y}, cur);
                prev_cmd = cmd;
                break;
            }
            case 'C':
            case 'c': {
                bool ok1 = false, ok2 = false, ok3 = false, ok4 = false, ok5 = false, ok6 = false;
                const float c1x = read_svg_num(d, i, ok1);
                const float c1y = read_svg_num(d, i, ok2);
                const float c2x = read_svg_num(d, i, ok3);
                const float c2y = read_svg_num(d, i, ok4);
                const float x = read_svg_num(d, i, ok5);
                const float y = read_svg_num(d, i, ok6);
                if (!ok1 || !ok2 || !ok3 || !ok4 || !ok5 || !ok6) { flush_on_err(); return; }
                if (cur_sub.pts.empty()) cur_sub.pts.push_back(cur);
                const Pt rc1 = rel ? rot_bearing(c1x, c1y) : Pt{c1x, c1y};
                const Pt rc2 = rel ? rot_bearing(c2x, c2y) : Pt{c2x, c2y};
                const Pt rpe = rel ? rot_bearing(x, y) : Pt{x, y};
                const Pt p1 = rel ? Pt{cur.x + rc1.x, cur.y + rc1.y} : rc1;
                const Pt p2 = rel ? Pt{cur.x + rc2.x, cur.y + rc2.y} : rc2;
                const Pt p3 = rel ? Pt{cur.x + rpe.x, cur.y + rpe.y} : rpe;
                Pt out_d{p1.x - cur.x, p1.y - cur.y};
                if (std::hypot(out_d.x, out_d.y) <= kEps) out_d = Pt{p2.x - cur.x, p2.y - cur.y};
                if (std::hypot(out_d.x, out_d.y) <= kEps) out_d = Pt{p3.x - cur.x, p3.y - cur.y};
                Pt in_d{p3.x - p2.x, p3.y - p2.y};
                if (std::hypot(in_d.x, in_d.y) <= kEps) in_d = Pt{p3.x - p1.x, p3.y - p1.y};
                if (std::hypot(in_d.x, in_d.y) <= kEps) in_d = Pt{p3.x - cur.x, p3.y - cur.y};
                flatten_cubic(cur, p1, p2, p3, cur_sub.pts, 0);
                add_seg_vertex(cur, out_d, in_d, p3);
                last_ctrl = p2;
                cur = p3;
                prev_cmd = cmd;
                break;
            }
            case 'S':
            case 's': {
                bool ok1 = false, ok2 = false, ok3 = false, ok4 = false;
                const float c2x = read_svg_num(d, i, ok1);
                const float c2y = read_svg_num(d, i, ok2);
                const float x = read_svg_num(d, i, ok3);
                const float y = read_svg_num(d, i, ok4);
                if (!ok1 || !ok2 || !ok3 || !ok4) { flush_on_err(); return; }
                if (cur_sub.pts.empty()) cur_sub.pts.push_back(cur);
                const bool prev_cubic =
                    (prev_cmd == 'C' || prev_cmd == 'c' || prev_cmd == 'S' || prev_cmd == 's');
                const Pt p1 = prev_cubic ? Pt{2.0F * cur.x - last_ctrl.x, 2.0F * cur.y - last_ctrl.y} : cur;
                const Pt rc2 = rel ? rot_bearing(c2x, c2y) : Pt{c2x, c2y};
                const Pt rpe = rel ? rot_bearing(x, y) : Pt{x, y};
                const Pt p2 = rel ? Pt{cur.x + rc2.x, cur.y + rc2.y} : rc2;
                const Pt p3 = rel ? Pt{cur.x + rpe.x, cur.y + rpe.y} : rpe;
                Pt out_d{p1.x - cur.x, p1.y - cur.y};
                if (std::hypot(out_d.x, out_d.y) <= kEps) out_d = Pt{p2.x - cur.x, p2.y - cur.y};
                if (std::hypot(out_d.x, out_d.y) <= kEps) out_d = Pt{p3.x - cur.x, p3.y - cur.y};
                Pt in_d{p3.x - p2.x, p3.y - p2.y};
                if (std::hypot(in_d.x, in_d.y) <= kEps) in_d = Pt{p3.x - p1.x, p3.y - p1.y};
                if (std::hypot(in_d.x, in_d.y) <= kEps) in_d = Pt{p3.x - cur.x, p3.y - cur.y};
                flatten_cubic(cur, p1, p2, p3, cur_sub.pts, 0);
                add_seg_vertex(cur, out_d, in_d, p3);
                last_ctrl = p2;
                cur = p3;
                prev_cmd = cmd;
                break;
            }
            case 'Q':
            case 'q': {
                bool ok1 = false, ok2 = false, ok3 = false, ok4 = false;
                const float cx = read_svg_num(d, i, ok1);
                const float cy = read_svg_num(d, i, ok2);
                const float x = read_svg_num(d, i, ok3);
                const float y = read_svg_num(d, i, ok4);
                if (!ok1 || !ok2 || !ok3 || !ok4) { flush_on_err(); return; }
                if (cur_sub.pts.empty()) cur_sub.pts.push_back(cur);
                const Pt rc = rel ? rot_bearing(cx, cy) : Pt{cx, cy};
                const Pt rpe = rel ? rot_bearing(x, y) : Pt{x, y};
                const Pt p1 = rel ? Pt{cur.x + rc.x, cur.y + rc.y} : rc;
                const Pt p2 = rel ? Pt{cur.x + rpe.x, cur.y + rpe.y} : rpe;
                Pt out_d{p1.x - cur.x, p1.y - cur.y};
                if (std::hypot(out_d.x, out_d.y) <= kEps) out_d = Pt{p2.x - cur.x, p2.y - cur.y};
                Pt in_d{p2.x - p1.x, p2.y - p1.y};
                if (std::hypot(in_d.x, in_d.y) <= kEps) in_d = Pt{p2.x - cur.x, p2.y - cur.y};
                flatten_quad(cur, p1, p2, cur_sub.pts);
                add_seg_vertex(cur, out_d, in_d, p2);
                last_ctrl = p1;
                cur = p2;
                prev_cmd = cmd;
                break;
            }
            case 'T':
            case 't': {
                bool ok1 = false, ok2 = false;
                const float x = read_svg_num(d, i, ok1);
                const float y = read_svg_num(d, i, ok2);
                if (!ok1 || !ok2) { flush_on_err(); return; }
                if (cur_sub.pts.empty()) cur_sub.pts.push_back(cur);
                const bool prev_quad =
                    (prev_cmd == 'Q' || prev_cmd == 'q' || prev_cmd == 'T' || prev_cmd == 't');
                const Pt p1 = prev_quad ? Pt{2.0F * cur.x - last_ctrl.x, 2.0F * cur.y - last_ctrl.y} : cur;
                const Pt rpe = rel ? rot_bearing(x, y) : Pt{x, y};
                const Pt p2 = rel ? Pt{cur.x + rpe.x, cur.y + rpe.y} : rpe;
                Pt out_d{p1.x - cur.x, p1.y - cur.y};
                if (std::hypot(out_d.x, out_d.y) <= kEps) out_d = Pt{p2.x - cur.x, p2.y - cur.y};
                Pt in_d{p2.x - p1.x, p2.y - p1.y};
                if (std::hypot(in_d.x, in_d.y) <= kEps) in_d = Pt{p2.x - cur.x, p2.y - cur.y};
                flatten_quad(cur, p1, p2, cur_sub.pts);
                add_seg_vertex(cur, out_d, in_d, p2);
                last_ctrl = p1;
                cur = p2;
                prev_cmd = cmd;
                break;
            }
            case 'A':
            case 'a': {
                bool ok1 = false, ok2 = false, ok3 = false, ok6 = false, ok7 = false;
                bool large_arc = false, sweep = false;
                const float rx = read_svg_num(d, i, ok1);
                const float ry = read_svg_num(d, i, ok2);
                const float phi = read_svg_num(d, i, ok3);
                const bool ok4 = read_arc_flag_checked(d, i, large_arc);
                const bool ok5 = read_arc_flag_checked(d, i, sweep);
                const float x = read_svg_num(d, i, ok6);
                const float y = read_svg_num(d, i, ok7);
                if (!ok1 || !ok2 || !ok3 || !ok4 || !ok5 || !ok6 || !ok7) { flush_on_err(); return; }
                if (cur_sub.pts.empty()) cur_sub.pts.push_back(cur);
                const size_t before_sz = cur_sub.pts.size();
                const Pt rpe = rel ? rot_bearing(x, y) : Pt{x, y};
                const Pt dst = rel ? Pt{cur.x + rpe.x, cur.y + rpe.y} : rpe;
                append_elliptical_arc(cur, dst, rx, ry, phi, large_arc, sweep, cur_sub.pts);
                Pt out_d{dst.x - cur.x, dst.y - cur.y};
                Pt in_d = out_d;
                if (cur_sub.pts.size() > before_sz) {
                    out_d = Pt{cur_sub.pts[before_sz].x - cur.x, cur_sub.pts[before_sz].y - cur.y};
                    const Pt prev_arc = (cur_sub.pts.size() >= before_sz + 2U)
                                            ? cur_sub.pts[cur_sub.pts.size() - 2U]
                                            : cur;
                    in_d = Pt{dst.x - prev_arc.x, dst.y - prev_arc.y};
                }
                add_seg_vertex(cur, out_d, in_d, dst);
                cur = dst;
                prev_cmd = cmd;
                break;
            }
            default:
                flush_on_err();
                return;
        }
    }
    if (!cur_sub.pts.empty()) {
        out_subpaths.push_back(std::move(cur_sub));
    }
}

void build_rounded_rect_subpath(float x, float y, float w, float h, float rx, float ry, Subpath& out) {
    out.pts.clear();
    out.closed = true;
    rx = std::clamp(rx, 0.0F, w * kHalf);
    ry = std::clamp(ry, 0.0F, h * kHalf);
    if (rx <= kEps || ry <= kEps) {
        out.pts = {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
        return;
    }
    const float kx = rx * kCircleKappa;
    const float ky = ry * kCircleKappa;
    out.pts.push_back(Pt{x + rx, y});
    out.pts.push_back(Pt{x + w - rx, y});
    flatten_cubic(Pt{x + w - rx, y}, Pt{x + w - rx + kx, y}, Pt{x + w, y + ry - ky}, Pt{x + w, y + ry}, out.pts, 0);
    out.pts.push_back(Pt{x + w, y + h - ry});
    flatten_cubic(Pt{x + w, y + h - ry}, Pt{x + w, y + h - ry + ky}, Pt{x + w - rx + kx, y + h}, Pt{x + w - rx, y + h}, out.pts, 0);
    out.pts.push_back(Pt{x + rx, y + h});
    flatten_cubic(Pt{x + rx, y + h}, Pt{x + rx - kx, y + h}, Pt{x, y + h - ry + ky}, Pt{x, y + h - ry}, out.pts, 0);
    out.pts.push_back(Pt{x, y + ry});
    flatten_cubic(Pt{x, y + ry}, Pt{x, y + ry - ky}, Pt{x + rx - kx, y}, Pt{x + rx, y}, out.pts, 0);
}

void build_ellipse_subpath(float cx, float cy, float rx, float ry, Subpath& out) {
    out.pts.clear();
    out.closed = true;
    const float kx = rx * kCircleKappa;
    const float ky = ry * kCircleKappa;
    out.pts.push_back(Pt{cx + rx, cy});
    flatten_cubic(Pt{cx + rx, cy}, Pt{cx + rx, cy + ky}, Pt{cx + kx, cy + ry}, Pt{cx, cy + ry}, out.pts, 0);
    flatten_cubic(Pt{cx, cy + ry}, Pt{cx - kx, cy + ry}, Pt{cx - rx, cy + ky}, Pt{cx - rx, cy}, out.pts, 0);
    flatten_cubic(Pt{cx - rx, cy}, Pt{cx - rx, cy - ky}, Pt{cx - kx, cy - ry}, Pt{cx, cy - ry}, out.pts, 0);
    flatten_cubic(Pt{cx, cy - ry}, Pt{cx + kx, cy - ry}, Pt{cx + rx, cy - ky}, Pt{cx + rx, cy}, out.pts, 0);
}

/* -------------------------------------------------------------------------- */
/* Paint servers, style state, and compositing                                */
/* -------------------------------------------------------------------------- */

enum class FillRule : uint8_t { NonZero, EvenOdd };
enum class LineCap : uint8_t { Butt, Round, Square };
enum class LineJoin : uint8_t { Miter, Round, Bevel };
enum class PaintKind : uint8_t { None, Color, CurrentColor, Url, ContextFill, ContextStroke };
enum class BlendMode : uint8_t {
    Normal, Multiply, Screen, Overlay, Darken, Lighten,
    ColorDodge, ColorBurn, HardLight, SoftLight, Difference, Exclusion
};

struct PaintSpec {
    PaintKind kind = PaintKind::None;
    GravityCssColor color{0U, 0U, 0U, kChannelMaxU8};
    std::string url_id;
    bool has_fallback = false;
    bool fallback_is_current_color = false;
    GravityCssColor fallback{0U, 0U, 0U, 0U};
};

struct PaintState {
    PaintSpec fill{PaintKind::Color, {0U, 0U, 0U, kChannelMaxU8}, {}, false, false, {0U, 0U, 0U, 0U}};
    PaintSpec stroke{PaintKind::None, {0U, 0U, 0U, 0U}, {}, false, false, {0U, 0U, 0U, 0U}};
    GravityCssColor current_color{0U, 0U, 0U, kChannelMaxU8};
    std::unordered_map<std::string, std::string> custom_vars;
    float fill_opacity = 1.0F;
    float stroke_opacity = 1.0F;
    float stroke_width = kDefaultStrokeWidth;
    float stroke_miterlimit = kDefaultMiterLimit;
    float stroke_dashoffset = 0.0F;
    BlendMode blend_mode = BlendMode::Normal;
    std::vector<float> stroke_dasharray;
    std::string marker_start_id;
    std::string marker_mid_id;
    std::string marker_end_id;
    bool non_scaling_stroke = false;
    FillRule fill_rule = FillRule::NonZero;
    FillRule clip_rule = FillRule::NonZero;
    LineCap line_cap = LineCap::Butt;
    LineJoin line_join = LineJoin::Miter;
    float font_size = kDefaultFontSizePx;
    bool visible = true;
    std::array<uint8_t, 3> paint_order{0U, 1U, 2U}; /* 0=fill, 1=stroke, 2=markers */
    bool context_has_fill = false;
    bool context_fill_is_current_color = false;
    GravityCssColor context_fill{0U, 0U, 0U, 0U};
    std::string context_fill_url;
    bool context_has_stroke = false;
    bool context_stroke_is_current_color = false;
    GravityCssColor context_stroke{0U, 0U, 0U, 0U};
    std::string context_stroke_url;
};

struct GradStop {
    float offset = 0.0F;
    GravityCssColor color{0U, 0U, 0U, kChannelMaxU8};
};

struct ResolvedGradient {
    bool is_radial = false;
    bool object_bbox = true;
    bool linear_rgb = false;
    Mat2D transform = Mat2D::identity();
    int spread = 0; /* 0=pad, 1=reflect, 2=repeat */
    float x1 = 0.0F, y1 = 0.0F, x2 = 1.0F, y2 = 0.0F;
    float cx = 0.5F, cy = 0.5F, r = 0.5F, fx = 0.5F, fy = 0.5F, fr = 0.0F;
    std::vector<GradStop> stops;
};

struct ResolvedPattern {
    int node_idx = -1;
    bool units_obb = true;
    bool content_obb = false;
    Mat2D transform = Mat2D::identity();
    float x = 0.0F, y = 0.0F, w = 0.0F, h = 0.0F;
    bool has_vb = false;
    bool zero_vb = false;
    float vb_x = 0.0F, vb_y = 0.0F, vb_w = 0.0F, vb_h = 0.0F;
    std::string par;
};

struct PropLookup {
    std::unordered_map<std::string, std::string> css_props;
    std::unordered_map<std::string, uint32_t> css_spec;

    void apply(const std::string& prop, const std::string& val, uint32_t spec) {
        auto it = css_spec.find(prop);
        if (it == css_spec.end() || spec >= it->second) {
            css_spec[prop] = spec;
            css_props[prop] = val;
        }
    }
};

PropLookup compute_node_props(const SvgDom& dom,
                              const std::vector<CssRule>& rules,
                              int node_idx,
                              int shadow_stop = -1) {
    PropLookup out;
    for (const CssRule& rule : rules) {
        if (!match_rule(dom, node_idx, rule, shadow_stop)) continue;
        for (const CssDecl& d : rule.decls) {
            const uint32_t sp = rule.specificity + (d.important ? kSpecImportantBoost : 0U);
            out.apply(d.prop, d.val, sp);
        }
    }
    const std::string inline_st = dom.attr_str(node_idx, "style");
    if (!inline_st.empty()) {
        const uint32_t inline_base = kSpecImportantBoost / 2U;
        for (const CssDecl& d : parse_css_decls(inline_st)) {
            const uint32_t sp = d.important ? (kSpecImportantBoost * 2U) : inline_base;
            out.apply(d.prop, d.val, sp);
        }
    }
    return out;
}

std::string resolve_css_vars(std::string_view raw,
                             const std::unordered_map<std::string, std::string>& vars,
                             int depth = 0) {
    if (depth >= kMaxVarDepth || raw.find("var(") == std::string_view::npos &&
                                     raw.find("VAR(") == std::string_view::npos) {
        return std::string(raw);
    }
    std::string out;
    out.reserve(raw.size());
    size_t i = 0U;
    while (i < raw.size()) {
        if (i + 4U <= raw.size() && eq_ci(raw.substr(i, 4U), "var(")) {
            size_t j = i + 4U;
            int paren = 1;
            while (j < raw.size() && paren > 0) {
                if (raw[j] == '(') ++paren;
                else if (raw[j] == ')') --paren;
                ++j;
            }
            if (paren != 0) {
                out.append(raw.substr(i));
                break;
            }
            const std::string_view inner = raw.substr(i + 4U, (j - 1U) - (i + 4U));
            size_t comma = std::string_view::npos;
            int cp = 0;
            for (size_t k = 0U; k < inner.size(); ++k) {
                if (inner[k] == '(') ++cp;
                else if (inner[k] == ')') --cp;
                else if (inner[k] == ',' && cp == 0) { comma = k; break; }
            }
            const std::string_view name = trim_ws(comma == std::string_view::npos ? inner : inner.substr(0U, comma));
            const std::string_view fb = (comma == std::string_view::npos) ? std::string_view{} : trim_ws(inner.substr(comma + 1U));
            const auto it = vars.find(std::string(name));
            if (it != vars.end()) {
                out.append(resolve_css_vars(it->second, vars, depth + 1));
            } else if (!fb.empty()) {
                out.append(resolve_css_vars(fb, vars, depth + 1));
            }
            i = j;
            continue;
        }
        out.push_back(raw[i++]);
    }
    return out;
}

std::string get_styled_or_attr(const SvgDom& dom,
                               int node_idx,
                               const PropLookup& props,
                               std::string_view key) {
    const auto it = props.css_props.find(std::string(key));
    if (it != props.css_props.end()) return it->second;
    return dom.attr_str(node_idx, key);
}

std::string get_styled_or_attr_resolved(const SvgDom& dom,
                                        int node_idx,
                                        const PropLookup& props,
                                        const PaintState& state,
                                        std::string_view key) {
    std::string raw = get_styled_or_attr(dom, node_idx, props, key);
    if (raw.empty()) return raw;
    return resolve_css_vars(raw, state.custom_vars);
}

bool parse_color_token(std::string_view raw,
                       const PaintState& state,
                       GravityCssColor& out) noexcept {
    raw = trim_ws(raw);
    if (raw.empty()) return false;
    if (eq_ci(raw, "currentColor")) {
        out = state.current_color;
        return true;
    }
    if (eq_ci(raw, "transparent")) {
        out = GravityCssColor{0U, 0U, 0U, 0U};
        return true;
    }
    if (eq_ci(raw, "context-fill")) {
        if (!state.context_has_fill) return false;
        out = state.context_fill_is_current_color ? state.current_color : state.context_fill;
        return true;
    }
    if (eq_ci(raw, "context-stroke")) {
        if (!state.context_has_stroke) return false;
        out = state.context_stroke_is_current_color ? state.current_color : state.context_stroke;
        return true;
    }
    return gravity_css_parse_color(raw.data(), raw.size(), &out);
}

void parse_paint_spec(std::string_view raw, const PaintState& state, PaintSpec& target) {
    raw = trim_ws(raw);
    if (raw.empty() || eq_ci(raw, "inherit")) return;
    if (eq_ci(raw, "none")) {
        target = PaintSpec{PaintKind::None, {0U, 0U, 0U, 0U}, {}, false, false, {0U, 0U, 0U, 0U}};
        return;
    }
    if (eq_ci(raw, "currentColor")) {
        /* CSS Color 4 / SVG 2: currentcolor inherits as keyword and resolves against element's own color. */
        target = PaintSpec{PaintKind::CurrentColor, {0U, 0U, 0U, kChannelMaxU8}, {}, false, false, {0U, 0U, 0U, 0U}};
        return;
    }
    if (eq_ci(raw, "context-fill")) {
        target = PaintSpec{PaintKind::ContextFill, {0U, 0U, 0U, 0U}, {}, false, false, {0U, 0U, 0U, 0U}};
        return;
    }
    if (eq_ci(raw, "context-stroke")) {
        target = PaintSpec{PaintKind::ContextStroke, {0U, 0U, 0U, 0U}, {}, false, false, {0U, 0U, 0U, 0U}};
        return;
    }
    if (raw.size() >= 6U && eq_ci(raw.substr(0U, 4U), "url(")) {
        const std::string id = extract_url_id(raw);
        if (!id.empty()) {
            target = PaintSpec{PaintKind::Url, {0U, 0U, 0U, 0U}, id, false, false, {0U, 0U, 0U, 0U}};
            const std::string fb = extract_url_fallback(raw);
            if (!fb.empty()) {
                if (eq_ci(fb, "none")) {
                    target.has_fallback = true;
                    target.fallback = GravityCssColor{0U, 0U, 0U, 0U};
                } else if (eq_ci(fb, "currentColor")) {
                    target.has_fallback = true;
                    target.fallback_is_current_color = true;
                } else {
                    GravityCssColor fbc{};
                    if (parse_color_token(fb, state, fbc)) {
                        target.has_fallback = true;
                        target.fallback = fbc;
                    }
                }
            }
            return;
        }
    }
    GravityCssColor c{};
    if (parse_color_token(raw, state, c)) {
        target = PaintSpec{PaintKind::Color, c, {}, false, false, {0U, 0U, 0U, 0U}};
    }
}

PaintState derive_state(const SvgDom& dom,
                        int node_idx,
                        const PropLookup& props,
                        const PaintState& parent,
                        float ref_w,
                        float ref_h,
                        float& out_group_opacity,
                        bool& out_display_none) {
    PaintState st = parent;
    st.blend_mode = BlendMode::Normal;
    out_group_opacity = 1.0F;
    out_display_none = false;

    for (const auto& kv : props.css_props) {
        if (kv.first.size() >= 2U && kv.first[0] == '-' && kv.first[1] == '-') {
            st.custom_vars[kv.first] = kv.second;
        }
    }

    const std::string disp = get_styled_or_attr_resolved(dom, node_idx, props, st, "display");
    if (eq_ci(trim_ws(disp), "none")) {
        out_display_none = true;
        return st;
    }
    const std::string vis_raw = get_styled_or_attr_resolved(dom, node_idx, props, st, "visibility");
    const std::string_view vis = trim_ws(vis_raw);
    if (eq_ci(vis, "hidden") || eq_ci(vis, "collapse")) st.visible = false;
    else if (eq_ci(vis, "visible")) st.visible = true;

    const std::string fs_s = get_styled_or_attr_resolved(dom, node_idx, props, st, "font-size");
    if (!fs_s.empty() && !eq_ci(trim_ws(fs_s), "inherit")) {
        st.font_size = std::max(1.0F, parse_svg_length(fs_s, ref_w, ref_h, parent.font_size, LenAxis::Y, parent.font_size));
    }

    const std::string col_s = get_styled_or_attr_resolved(dom, node_idx, props, st, "color");
    if (!col_s.empty() && !eq_ci(trim_ws(col_s), "inherit")) {
        GravityCssColor cc{};
        if (parse_color_token(col_s, st, cc)) st.current_color = cc;
    }

    const std::string op_s = get_styled_or_attr_resolved(dom, node_idx, props, st, "opacity");
    if (!op_s.empty()) {
        size_t i = 0U;
        bool ok = false;
        const float v = read_svg_num(op_s, i, ok);
        if (ok) out_group_opacity = std::clamp(v, 0.0F, 1.0F);
    }

    parse_paint_spec(get_styled_or_attr_resolved(dom, node_idx, props, st, "fill"), st, st.fill);
    parse_paint_spec(get_styled_or_attr_resolved(dom, node_idx, props, st, "stroke"), st, st.stroke);

    const std::string fo_s = get_styled_or_attr_resolved(dom, node_idx, props, st, "fill-opacity");
    if (!fo_s.empty() && !eq_ci(trim_ws(fo_s), "inherit")) {
        size_t i = 0U;
        bool ok = false;
        const float v = read_svg_num(fo_s, i, ok);
        if (ok) st.fill_opacity = std::clamp(v, 0.0F, 1.0F);
    }
    const std::string so_s = get_styled_or_attr_resolved(dom, node_idx, props, st, "stroke-opacity");
    if (!so_s.empty() && !eq_ci(trim_ws(so_s), "inherit")) {
        size_t i = 0U;
        bool ok = false;
        const float v = read_svg_num(so_s, i, ok);
        if (ok) st.stroke_opacity = std::clamp(v, 0.0F, 1.0F);
    }
    const std::string sw_s = get_styled_or_attr_resolved(dom, node_idx, props, st, "stroke-width");
    if (!sw_s.empty() && !eq_ci(trim_ws(sw_s), "inherit")) {
        st.stroke_width = std::max(0.0F, parse_svg_length(sw_s, ref_w, ref_h, st.font_size, LenAxis::Diag, st.stroke_width));
    }
    const std::string ml_s = get_styled_or_attr(dom, node_idx, props, "stroke-miterlimit");
    if (!ml_s.empty() && !eq_ci(trim_ws(ml_s), "inherit")) {
        size_t i = 0U;
        bool ok = false;
        const float v = read_svg_num(ml_s, i, ok);
        if (ok && v >= 1.0F) st.stroke_miterlimit = v;
    }
    const std::string fr_raw = get_styled_or_attr(dom, node_idx, props, "fill-rule");
    const std::string_view fr_s = trim_ws(fr_raw);
    if (eq_ci(fr_s, "evenodd")) st.fill_rule = FillRule::EvenOdd;
    else if (eq_ci(fr_s, "nonzero")) st.fill_rule = FillRule::NonZero;

    const std::string cr_raw = get_styled_or_attr(dom, node_idx, props, "clip-rule");
    const std::string_view cr_s = trim_ws(cr_raw);
    if (eq_ci(cr_s, "evenodd")) st.clip_rule = FillRule::EvenOdd;
    else if (eq_ci(cr_s, "nonzero")) st.clip_rule = FillRule::NonZero;

    const std::string lc_raw = get_styled_or_attr(dom, node_idx, props, "stroke-linecap");
    const std::string_view lc_s = trim_ws(lc_raw);
    if (eq_ci(lc_s, "round")) st.line_cap = LineCap::Round;
    else if (eq_ci(lc_s, "square")) st.line_cap = LineCap::Square;
    else if (eq_ci(lc_s, "butt")) st.line_cap = LineCap::Butt;

    const std::string lj_raw = get_styled_or_attr(dom, node_idx, props, "stroke-linejoin");
    const std::string_view lj_s = trim_ws(lj_raw);
    if (eq_ci(lj_s, "round")) st.line_join = LineJoin::Round;
    else if (eq_ci(lj_s, "bevel")) st.line_join = LineJoin::Bevel;
    else if (eq_ci(lj_s, "miter")) st.line_join = LineJoin::Miter;

    const std::string bm_raw = get_styled_or_attr(dom, node_idx, props, "mix-blend-mode");
    const std::string_view bm_s = trim_ws(bm_raw);
    if (!bm_s.empty()) {
        if (eq_ci(bm_s, "normal")) st.blend_mode = BlendMode::Normal;
        else if (eq_ci(bm_s, "multiply")) st.blend_mode = BlendMode::Multiply;
        else if (eq_ci(bm_s, "screen")) st.blend_mode = BlendMode::Screen;
        else if (eq_ci(bm_s, "overlay")) st.blend_mode = BlendMode::Overlay;
        else if (eq_ci(bm_s, "darken")) st.blend_mode = BlendMode::Darken;
        else if (eq_ci(bm_s, "lighten")) st.blend_mode = BlendMode::Lighten;
        else if (eq_ci(bm_s, "color-dodge")) st.blend_mode = BlendMode::ColorDodge;
        else if (eq_ci(bm_s, "color-burn")) st.blend_mode = BlendMode::ColorBurn;
        else if (eq_ci(bm_s, "hard-light")) st.blend_mode = BlendMode::HardLight;
        else if (eq_ci(bm_s, "soft-light")) st.blend_mode = BlendMode::SoftLight;
        else if (eq_ci(bm_s, "difference")) st.blend_mode = BlendMode::Difference;
        else if (eq_ci(bm_s, "exclusion")) st.blend_mode = BlendMode::Exclusion;
    }

    const std::string da_raw = get_styled_or_attr(dom, node_idx, props, "stroke-dasharray");
    const std::string_view da_s = trim_ws(da_raw);
    if (!da_s.empty() && !eq_ci(da_s, "inherit")) {
        if (eq_ci(da_s, "none")) {
            st.stroke_dasharray.clear();
        } else {
            std::vector<float> dashes;
            size_t di = 0U;
            while (di < da_s.size() && dashes.size() < kMaxDashCount) {
                while (di < da_s.size() && (is_ws(da_s[di]) || da_s[di] == ',')) ++di;
                if (di >= da_s.size()) break;
                if (di + 5U <= da_s.size() && eq_ci(da_s.substr(di, 5U), "calc(")) {
                    const size_t tok_start = di;
                    di += 5U;
                    int cp = 1;
                    while (di < da_s.size() && cp > 0) {
                        if (da_s[di] == '(') ++cp;
                        else if (da_s[di] == ')') --cp;
                        ++di;
                    }
                    const std::string_view tok = da_s.substr(tok_start, di - tok_start);
                    float cv = 0.0F;
                    if (!parse_svg_length_ex(tok, ref_w, ref_h, st.font_size, LenAxis::Diag, cv) || cv < 0.0F) {
                        dashes.clear();
                        break;
                    }
                    dashes.push_back(cv);
                    continue;
                }
                const size_t tok_start = di;
                bool ok = false;
                float v = read_svg_num(da_s, di, ok);
                if (!ok) break;
                if (v < 0.0F) { dashes.clear(); break; }
                const size_t unit_start = di;
                while (di < da_s.size() && ((da_s[di] >= 'a' && da_s[di] <= 'z') ||
                                            (da_s[di] >= 'A' && da_s[di] <= 'Z') ||
                                            da_s[di] == '%')) {
                    ++di;
                }
                if (di > unit_start) {
                    const std::string_view tok = da_s.substr(tok_start, di - tok_start);
                    v = std::max(0.0F, parse_svg_length(tok, ref_w, ref_h, st.font_size, LenAxis::Diag, v));
                }
                dashes.push_back(v);
            }
            st.stroke_dasharray = std::move(dashes);
        }
    }
    const std::string do_s = get_styled_or_attr(dom, node_idx, props, "stroke-dashoffset");
    if (!do_s.empty() && !eq_ci(trim_ws(do_s), "inherit")) {
        st.stroke_dashoffset = parse_svg_length(do_s, ref_w, ref_h, st.font_size, LenAxis::Diag, 0.0F);
    }
    const std::string ve_raw = get_styled_or_attr(dom, node_idx, props, "vector-effect");
    const std::string_view ve_s = trim_ws(ve_raw);
    if (eq_ci(ve_s, "non-scaling-stroke")) st.non_scaling_stroke = true;
    else if (eq_ci(ve_s, "none")) st.non_scaling_stroke = false;

    /* SVG 2 §11.7.1: marker shorthand is CSS-only, not a presentation attribute. */
    if (const auto mit = props.css_props.find("marker"); mit != props.css_props.end()) {
        const std::string_view mk_all = trim_ws(mit->second);
        if (!mk_all.empty() && !eq_ci(mk_all, "inherit")) {
            const std::string id = eq_ci(mk_all, "none") ? std::string{} : extract_url_id(mk_all);
            st.marker_start_id = id;
            st.marker_mid_id = id;
            st.marker_end_id = id;
        }
    }
    const std::string po_raw = get_styled_or_attr_resolved(dom, node_idx, props, st, "paint-order");
    const std::string_view po_s = trim_ws(po_raw);
    if (!po_s.empty() && !eq_ci(po_s, "inherit")) {
        if (eq_ci(po_s, "normal")) {
            st.paint_order = {0U, 1U, 2U};
        } else {
            std::array<uint8_t, 3> order{255U, 255U, 255U};
            size_t oi = 0U, op = 0U;
            while (op < po_s.size() && oi < 3U) {
                while (op < po_s.size() && is_ws(po_s[op])) ++op;
                const size_t os = op;
                while (op < po_s.size() && !is_ws(po_s[op])) ++op;
                if (op == os) break;
                const std::string_view tok = po_s.substr(os, op - os);
                uint8_t code = 255U;
                if (eq_ci(tok, "fill")) code = 0U;
                else if (eq_ci(tok, "stroke")) code = 1U;
                else if (eq_ci(tok, "markers")) code = 2U;
                if (code < 3U && order[0] != code && order[1] != code && order[2] != code) {
                    order[oi++] = code;
                }
            }
            for (uint8_t c = 0U; c < 3U && oi < 3U; ++c) {
                if (order[0] != c && order[1] != c && order[2] != c) order[oi++] = c;
            }
            if (oi == 3U) st.paint_order = order;
        }
    }
    auto apply_marker = [&](std::string_view prop, std::string& dst) {
        const std::string ms = get_styled_or_attr(dom, node_idx, props, prop);
        if (ms.empty() || eq_ci(trim_ws(ms), "inherit")) return;
        dst = eq_ci(trim_ws(ms), "none") ? std::string{} : extract_url_id(ms);
    };
    apply_marker("marker-start", st.marker_start_id);
    apply_marker("marker-mid", st.marker_mid_id);
    apply_marker("marker-end", st.marker_end_id);
    return st;
}

bool is_invalid_paint_server_ancestor(const SvgDom& dom, int node_idx) noexcept {
    for (int anc = dom.nodes[static_cast<size_t>(node_idx)].parent;
         anc >= 0 && static_cast<size_t>(anc) < dom.nodes.size();
         anc = dom.nodes[static_cast<size_t>(anc)].parent) {
        const std::string& t = dom.nodes[static_cast<size_t>(anc)].tag_lower;
        if (t == "text" || t == "tspan" || t == "textpath" || t == "title" || t == "desc") {
            return true;
        }
    }
    return false;
}

bool resolve_gradient(const SvgDom& dom,
                      const std::vector<CssRule>& rules,
                      int start_idx,
                      const PaintState& state,
                      ResolvedGradient& out) {
    if (start_idx < 0 || is_invalid_paint_server_ancestor(dom, start_idx)) return false;
    std::vector<int> chain;
    int cur = start_idx;
    for (size_t hop = 0U; hop < kMaxIdChainHops && cur >= 0; ++hop) {
        const std::string& tg = dom.nodes[static_cast<size_t>(cur)].tag_lower;
        if (tg != "lineargradient" && tg != "radialgradient") break;
        if (is_invalid_paint_server_ancestor(dom, cur)) break;
        chain.push_back(cur);
        std::string href = dom.attr_str(cur, "href");
        if (href.empty()) href = dom.attr_str(cur, "xlink:href");
        const std::string ref_id = extract_hash_ref(href);
        if (ref_id.empty()) break;
        const int next = dom.find_id(ref_id);
        if (next < 0 || std::find(chain.begin(), chain.end(), next) != chain.end()) break;
        cur = next;
    }
    if (chain.empty()) return false;
    out = ResolvedGradient{};
    out.is_radial = (dom.nodes[static_cast<size_t>(chain.front())].tag_lower == "radialgradient");

    bool set_x1 = false, set_y1 = false, set_x2 = false, set_y2 = false;
    bool set_cx = false, set_cy = false, set_r = false, set_fx = false, set_fy = false, set_fr = false;
    bool set_units = false, set_spread = false, set_xf = false, set_stops = false;

    for (const int idx : chain) {
        if (!set_units) {
            const std::string gu_raw = dom.attr_str(idx, "gradientunits");
            const std::string_view gu = trim_ws(gu_raw);
            if (!gu.empty()) {
                out.object_bbox = !eq_ci(gu, "userSpaceOnUse");
                set_units = true;
            }
        }
        {
            const std::string ci_raw = dom.attr_str(idx, "color-interpolation");
            if (eq_ci(trim_ws(ci_raw), "linearRGB")) out.linear_rgb = true;
        }
        if (!set_spread) {
            const std::string sm_raw = dom.attr_str(idx, "spreadmethod");
            const std::string_view sm = trim_ws(sm_raw);
            if (!sm.empty()) {
                if (eq_ci(sm, "reflect")) out.spread = 1;
                else if (eq_ci(sm, "repeat")) out.spread = 2;
                else out.spread = 0;
                set_spread = true;
            }
        }
        if (!set_xf) {
            const PropLookup gp = compute_node_props(dom, rules, idx);
            if (const auto cit = gp.css_props.find("transform"); cit != gp.css_props.end() && !trim_ws(cit->second).empty()) {
                if (eq_ci(trim_ws(cit->second), "none")) {
                    out.transform = Mat2D::identity();
                    set_xf = true;
                } else {
                    bool ok_xf = false;
                    const Mat2D m = parse_transform_list(cit->second, ok_xf);
                    if (ok_xf) { out.transform = m; set_xf = true; }
                }
            } else {
                const std::string gt = dom.attr_str(idx, "gradienttransform");
                if (!trim_ws(gt).empty()) {
                    bool ok_xf = false;
                    const Mat2D m = parse_transform_list(gt, ok_xf);
                    if (ok_xf) { out.transform = m; set_xf = true; }
                }
            }
        }
        auto read_grad_coord = [&](std::string_view key, bool& flag, float& dst) {
            if (flag) return;
            const std::string s = dom.attr_str(idx, key);
            if (!s.empty()) {
                dst = parse_svg_length(s, 1.0F, 1.0F, state.font_size, LenAxis::X, dst);
                flag = true;
            }
        };
        read_grad_coord("x1", set_x1, out.x1);
        read_grad_coord("y1", set_y1, out.y1);
        read_grad_coord("x2", set_x2, out.x2);
        read_grad_coord("y2", set_y2, out.y2);
        read_grad_coord("cx", set_cx, out.cx);
        read_grad_coord("cy", set_cy, out.cy);
        read_grad_coord("r", set_r, out.r);
        read_grad_coord("fx", set_fx, out.fx);
        read_grad_coord("fy", set_fy, out.fy);
        read_grad_coord("fr", set_fr, out.fr);

        if (!set_stops) {
            float last_off = 0.0F;
            for (const int ch : dom.nodes[static_cast<size_t>(idx)].children) {
                if (dom.nodes[static_cast<size_t>(ch)].tag_lower != "stop") continue;
                if (out.stops.size() >= kMaxGradientStops) break;
                const PropLookup sp = compute_node_props(dom, rules, ch);
                const std::string off_s = get_styled_or_attr(dom, ch, sp, "offset");
                float off = last_off;
                if (!off_s.empty()) {
                    off = parse_svg_length(off_s, 1.0F, 1.0F, state.font_size, LenAxis::X, last_off);
                }
                off = std::clamp(std::max(off, last_off), 0.0F, 1.0F);
                last_off = off;
                GravityCssColor col{0U, 0U, 0U, kChannelMaxU8};
                PaintState stop_st = state;
                const std::string sc_col = get_styled_or_attr_resolved(dom, ch, sp, stop_st, "color");
                if (!sc_col.empty() && !eq_ci(trim_ws(sc_col), "inherit")) {
                    GravityCssColor cc{};
                    if (parse_color_token(sc_col, stop_st, cc)) stop_st.current_color = cc;
                }
                const std::string sc_s = get_styled_or_attr_resolved(dom, ch, sp, stop_st, "stop-color");
                if (!sc_s.empty()) parse_color_token(sc_s, stop_st, col);
                const std::string so_s = get_styled_or_attr(dom, ch, sp, "stop-opacity");
                if (!so_s.empty()) {
                    size_t oi = 0U;
                    bool ok = false;
                    const float so = read_svg_num(so_s, oi, ok);
                    if (ok) {
                        col.a = static_cast<uint8_t>(std::clamp(
                            std::lround(static_cast<float>(col.a) * std::clamp(so, 0.0F, 1.0F)),
                            0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                    }
                }
                out.stops.push_back(GradStop{off, col});
            }
            if (!out.stops.empty()) set_stops = true;
        }
    }
    if (!set_fx) out.fx = out.cx;
    if (!set_fy) out.fy = out.cy;
    return !out.stops.empty();
}

GravityCssColor sample_gradient(const ResolvedGradient& g, float t_raw) noexcept {
    if (g.stops.empty()) return GravityCssColor{0U, 0U, 0U, 0U};
    if (g.stops.size() == 1U) return g.stops.front().color;
    float t = t_raw;
    if (g.spread == 0) {
        t = std::clamp(t, 0.0F, 1.0F);
    } else if (g.spread == 1) {
        t = std::fabs(t);
        const float mod = std::fmod(t, 2.0F);
        t = (mod > 1.0F) ? (2.0F - mod) : mod;
    } else {
        t = t - std::floor(t);
    }
    if (t <= g.stops.front().offset) return g.stops.front().color;
    if (t >= g.stops.back().offset) return g.stops.back().color;
    for (size_t i = 0U; i + 1U < g.stops.size(); ++i) {
        const GradStop& a = g.stops[i];
        const GradStop& b = g.stops[i + 1U];
        if (t <= b.offset) {
            const float span = b.offset - a.offset;
            const float u = (span > kEps) ? ((t - a.offset) / span) : 1.0F;
            auto lerp_u8 = [u](uint8_t ca, uint8_t cb) -> uint8_t {
                return static_cast<uint8_t>(std::clamp(
                    std::lround(static_cast<float>(ca) + (static_cast<float>(cb) - static_cast<float>(ca)) * u),
                    0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            };
            if (g.linear_rgb) {
                auto srgb_to_lin = [](uint8_t c8) noexcept -> float {
                    const float v = static_cast<float>(c8) / kChannelMaxF;
                    return (v <= 0.04045F) ? (v / 12.92F) : std::pow((v + 0.055F) / 1.055F, 2.4F);
                };
                auto lin_to_srgb = [](float lv) noexcept -> uint8_t {
                    const float c = std::clamp(lv, 0.0F, 1.0F);
                    const float s = (c <= 0.0031308F) ? (12.92F * c)
                                                      : (1.055F * std::pow(c, 1.0F / 2.4F) - 0.055F);
                    return static_cast<uint8_t>(std::clamp(
                        std::lround(s * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                };
                return GravityCssColor{
                    lin_to_srgb(srgb_to_lin(a.color.r) + (srgb_to_lin(b.color.r) - srgb_to_lin(a.color.r)) * u),
                    lin_to_srgb(srgb_to_lin(a.color.g) + (srgb_to_lin(b.color.g) - srgb_to_lin(a.color.g)) * u),
                    lin_to_srgb(srgb_to_lin(a.color.b) + (srgb_to_lin(b.color.b) - srgb_to_lin(a.color.b)) * u),
                    lerp_u8(a.color.a, b.color.a)};
            }
            return GravityCssColor{lerp_u8(a.color.r, b.color.r), lerp_u8(a.color.g, b.color.g),
                                   lerp_u8(a.color.b, b.color.b), lerp_u8(a.color.a, b.color.a)};
        }
    }
    return g.stops.back().color;
}

/* -------------------------------------------------------------------------- */
/* Rasterizer: Edges (nonzero / evenodd), gradients, strokes, clips, opacity  */
/* -------------------------------------------------------------------------- */

struct Edge {
    float x0 = 0.0F;
    float y0 = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
    int dir = 1;
};

struct Crossing {
    float x = 0.0F;
    int dir = 1;
};

float apply_sep_blend(BlendMode mode, float cb, float cs) noexcept {
    switch (mode) {
        case BlendMode::Multiply: return cb * cs;
        case BlendMode::Screen: return cb + cs - cb * cs;
        case BlendMode::Overlay: return (cb <= kHalf) ? (2.0F * cb * cs) : (1.0F - 2.0F * (1.0F - cb) * (1.0F - cs));
        case BlendMode::Darken: return std::min(cb, cs);
        case BlendMode::Lighten: return std::max(cb, cs);
        case BlendMode::ColorDodge:
            if (cb <= kEps) return 0.0F;
            if (cs >= 1.0F - kEps) return 1.0F;
            return std::min(1.0F, cb / (1.0F - cs));
        case BlendMode::ColorBurn:
            if (cb >= 1.0F - kEps) return 1.0F;
            if (cs <= kEps) return 0.0F;
            return 1.0F - std::min(1.0F, (1.0F - cb) / cs);
        case BlendMode::HardLight:
            return (cs <= kHalf) ? (2.0F * cb * cs) : (1.0F - 2.0F * (1.0F - cb) * (1.0F - cs));
        case BlendMode::SoftLight: {
            const float d = (cb <= kQuarter) ? (((16.0F * cb - 12.0F) * cb + 4.0F) * cb) : std::sqrt(cb);
            return (cs <= kHalf) ? (cb - (1.0F - 2.0F * cs) * cb * (1.0F - cb))
                                 : (cb + (2.0F * cs - 1.0F) * (d - cb));
        }
        case BlendMode::Difference: return std::fabs(cb - cs);
        case BlendMode::Exclusion: return cb + cs - 2.0F * cb * cs;
        case BlendMode::Normal:
        default: return cs;
    }
}

void blend_rgba_over(uint8_t* dst, GravityCssColor src, float cov, BlendMode mode = BlendMode::Normal) noexcept {
    const float a_s = (static_cast<float>(src.a) / kChannelMaxF) * std::clamp(cov, 0.0F, 1.0F);
    if (a_s <= kEps) return;
    if (mode == BlendMode::Normal && a_s >= kOpaqueAlphaThresh) {
        dst[0] = src.r;
        dst[1] = src.g;
        dst[2] = src.b;
        dst[3] = kChannelMaxU8;
        return;
    }
    const float a_d = static_cast<float>(dst[3]) / kChannelMaxF;
    const float out_a = a_s + a_d * (1.0F - a_s);
    if (out_a <= kEps) return;
    if (mode != BlendMode::Normal && a_d > kEps) {
        const float cb_r = static_cast<float>(dst[0]) / kChannelMaxF;
        const float cb_g = static_cast<float>(dst[1]) / kChannelMaxF;
        const float cb_b = static_cast<float>(dst[2]) / kChannelMaxF;
        const float cs_r = static_cast<float>(src.r) / kChannelMaxF;
        const float cs_g = static_cast<float>(src.g) / kChannelMaxF;
        const float cs_b = static_cast<float>(src.b) / kChannelMaxF;
        const float bl_r = apply_sep_blend(mode, cb_r, cs_r);
        const float bl_g = apply_sep_blend(mode, cb_g, cs_g);
        const float bl_b = apply_sep_blend(mode, cb_b, cs_b);
        auto comp = [&](float cb, float cs, float bl) -> uint8_t {
            const float num = (1.0F - a_s) * a_d * cb + (1.0F - a_d) * a_s * cs + a_s * a_d * bl;
            return static_cast<uint8_t>(std::clamp(
                std::lround((num / out_a) * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
        };
        dst[0] = comp(cb_r, cs_r, bl_r);
        dst[1] = comp(cb_g, cs_g, bl_g);
        dst[2] = comp(cb_b, cs_b, bl_b);
        dst[3] = static_cast<uint8_t>(std::clamp(
            std::lround(out_a * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
        return;
    }
    const float inv = a_d * (1.0F - a_s);
    dst[0] = static_cast<uint8_t>(std::clamp(
        std::lround((static_cast<float>(src.r) * a_s + static_cast<float>(dst[0]) * inv) / out_a),
        0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[1] = static_cast<uint8_t>(std::clamp(
        std::lround((static_cast<float>(src.g) * a_s + static_cast<float>(dst[1]) * inv) / out_a),
        0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[2] = static_cast<uint8_t>(std::clamp(
        std::lround((static_cast<float>(src.b) * a_s + static_cast<float>(dst[2]) * inv) / out_a),
        0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
    dst[3] = static_cast<uint8_t>(std::clamp(
        std::lround(out_a * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
}

void build_edges_transformed(const std::vector<Subpath>& subs, const Mat2D& xf, std::vector<Edge>& out) {
    out.clear();
    for (const Subpath& sp : subs) {
        const size_t n = sp.pts.size();
        if (n < 2U) continue;
        for (size_t i = 0U; i < n; ++i) {
            const Pt a = xf.apply(sp.pts[i]);
            const Pt b = xf.apply(sp.pts[(i + 1U) % n]);
            if (std::fabs(a.y - b.y) < kEdgeYEps) continue;
            if (a.y < b.y) out.push_back(Edge{a.x, a.y, b.x, b.y, 1});
            else out.push_back(Edge{b.x, b.y, a.x, a.y, -1});
        }
    }
}

RectF compute_bbox(const std::vector<Subpath>& subs) noexcept {
    bool any = false;
    float x0 = 0.0F, y0 = 0.0F, x1 = 0.0F, y1 = 0.0F;
    for (const Subpath& sp : subs) {
        for (const Pt& p : sp.pts) {
            if (!any) { x0 = x1 = p.x; y0 = y1 = p.y; any = true; }
            else {
                x0 = std::min(x0, p.x); y0 = std::min(y0, p.y);
                x1 = std::max(x1, p.x); y1 = std::max(y1, p.y);
            }
        }
    }
    return RectF{x0, y0, x1 - x0, y1 - y0, any};
}

struct GradSampler {
    bool active = false;
    bool is_pattern = false;
    ResolvedGradient grad;
    Mat2D inv_dev_to_grad = Mat2D::identity();
    float opacity = 1.0F;
    uint32_t pat_w = 0U;
    uint32_t pat_h = 0U;
    float pat_x = 0.0F;
    float pat_y = 0.0F;
    float pat_box_w = 1.0F;
    float pat_box_h = 1.0F;
    std::vector<uint8_t> pat_rgba;

    GravityCssColor at(float px, float py) const noexcept {
        const Pt gp = inv_dev_to_grad.apply(Pt{px, py});
        if (is_pattern) {
            if (pat_w == 0U || pat_h == 0U || pat_box_w <= kEps || pat_box_h <= kEps || pat_rgba.empty()) {
                return GravityCssColor{0U, 0U, 0U, 0U};
            }
            float u = (gp.x - pat_x) / pat_box_w;
            float v = (gp.y - pat_y) / pat_box_h;
            u -= std::floor(u);
            v -= std::floor(v);
            const uint32_t tx = std::min(pat_w - 1U, static_cast<uint32_t>(u * static_cast<float>(pat_w)));
            const uint32_t ty = std::min(pat_h - 1U, static_cast<uint32_t>(v * static_cast<float>(pat_h)));
            const size_t o = (static_cast<size_t>(ty) * pat_w + static_cast<size_t>(tx)) * kRgbaStride;
            GravityCssColor c{pat_rgba[o + 0U], pat_rgba[o + 1U], pat_rgba[o + 2U], pat_rgba[o + 3U]};
            c.a = static_cast<uint8_t>(std::clamp(
                std::lround(static_cast<float>(c.a) * opacity), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            return c;
        }
        float t = 0.0F;
        if (grad.is_radial) {
            const float dx_c = grad.cx - grad.fx;
            const float dy_c = grad.cy - grad.fy;
            const float dr = grad.r - grad.fr;
            const float dx_p = gp.x - grad.fx;
            const float dy_p = gp.y - grad.fy;
            if (std::fabs(dx_c) <= kEps && std::fabs(dy_c) <= kEps && std::fabs(dr) <= kEps) {
                /* SVG 2 §13.2.4: identical start and end circles paint last stop color. */
                t = 1.0F;
            } else if (std::fabs(dx_c) <= kEps && std::fabs(dy_c) <= kEps && grad.fr <= kEps) {
                t = std::hypot(dx_p, dy_p) / std::max(kEps, grad.r);
            } else {
                /* SVG 2 §13.2.4 two-circle radial gradient: |p - c(t)|^2 = r(t)^2. */
                const float qa = dx_c * dx_c + dy_c * dy_c - dr * dr;
                const float qb = -2.0F * (dx_p * dx_c + dy_p * dy_c + grad.fr * dr);
                const float qc = dx_p * dx_p + dy_p * dy_p - grad.fr * grad.fr;
                bool found = false;
                if (std::fabs(qa) <= 1e-8F) {
                    if (std::fabs(qb) > 1e-8F) {
                        const float cand = -qc / qb;
                        if (grad.fr + cand * dr >= 0.0F) { t = cand; found = true; }
                    }
                } else {
                    const float disc = qb * qb - 4.0F * qa * qc;
                    if (disc >= 0.0F) {
                        const float sd = std::sqrt(disc);
                        const float r1 = (-qb + sd) / (2.0F * qa);
                        const float r2 = (-qb - sd) / (2.0F * qa);
                        const float hi = std::max(r1, r2);
                        const float lo = std::min(r1, r2);
                        if (grad.fr + hi * dr >= 0.0F) { t = hi; found = true; }
                        else if (grad.fr + lo * dr >= 0.0F) { t = lo; found = true; }
                    }
                }
                if (!found) return GravityCssColor{0U, 0U, 0U, 0U};
            }
        } else {
            const float dx = grad.x2 - grad.x1;
            const float dy = grad.y2 - grad.y1;
            const float len2 = dx * dx + dy * dy;
            t = (len2 > 1e-12F) ? (((gp.x - grad.x1) * dx + (gp.y - grad.y1) * dy) / len2) : 0.0F;
        }
        GravityCssColor c = sample_gradient(grad, t);
        c.a = static_cast<uint8_t>(std::clamp(
            std::lround(static_cast<float>(c.a) * opacity), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
        return c;
    }
};

template <typename EmitPixelFn>
void scanline_fill_edges(uint32_t w,
                         uint32_t h,
                         const std::vector<Edge>& edges,
                         FillRule rule,
                         EmitPixelFn&& emit) {
    if (edges.empty() || w == 0U || h == 0U) return;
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
    if (ix0 >= ix1 || iy0 >= iy1) return;

    std::vector<Crossing> crossings;
    std::vector<int> row_hits(static_cast<size_t>(ix1 - ix0), 0);
    const float inv_ss = 1.0F / static_cast<float>(kSupersample);
    const float denom = static_cast<float>(kSupersample * kSupersample);

    auto mark_span = [&](float cx0, float cx1) {
        const int px_lo = std::max(ix0, static_cast<int>(std::floor(cx0)));
        const int px_hi = std::min(ix1, static_cast<int>(std::ceil(cx1)));
        for (int px = px_lo; px < px_hi; ++px) {
            for (int sx = 0; sx < kSupersample; ++sx) {
                const float sample_x = static_cast<float>(px) + (static_cast<float>(sx) + kHalf) * inv_ss;
                if (sample_x >= cx0 && sample_x < cx1) {
                    ++row_hits[static_cast<size_t>(px - ix0)];
                }
            }
        }
    };

    for (int py = iy0; py < iy1; ++py) {
        std::fill(row_hits.begin(), row_hits.end(), 0);
        for (int sy = 0; sy < kSupersample; ++sy) {
            const float scan_y = static_cast<float>(py) + (static_cast<float>(sy) + kHalf) * inv_ss;
            crossings.clear();
            for (const Edge& e : edges) {
                if (scan_y >= e.y0 && scan_y < e.y1) {
                    const float t = (scan_y - e.y0) / (e.y1 - e.y0);
                    crossings.push_back(Crossing{e.x0 + t * (e.x1 - e.x0), e.dir});
                }
            }
            if (crossings.empty()) continue;
            std::sort(crossings.begin(), crossings.end(),
                      [](const Crossing& a, const Crossing& b) { return a.x < b.x; });
            if (rule == FillRule::EvenOdd) {
                for (size_t k = 0U; k + 1U < crossings.size(); k += 2U) {
                    mark_span(crossings[k].x, crossings[k + 1U].x);
                }
            } else {
                int winding = 0;
                float span_start = 0.0F;
                for (const Crossing& c : crossings) {
                    const int prev = winding;
                    winding += c.dir;
                    if (prev == 0 && winding != 0) span_start = c.x;
                    else if (prev != 0 && winding == 0) mark_span(span_start, c.x);
                }
            }
        }
        for (int px = ix0; px < ix1; ++px) {
            const int hits = row_hits[static_cast<size_t>(px - ix0)];
            if (hits > 0) emit(px, py, static_cast<float>(hits) / denom);
        }
    }
}

void draw_stroke_segment(std::vector<uint8_t>& rgba,
                         uint32_t w,
                         uint32_t h,
                         const std::vector<uint8_t>* clip_mask,
                         Pt a,
                         Pt b,
                         float stroke_w,
                         LineCap cap,
                         GravityCssColor color,
                         const GradSampler* grad = nullptr) {
    if ((grad == nullptr && color.a == 0U) || stroke_w <= 0.0F) return;
    const float rad = std::max(0.5F, stroke_w * kHalf);
    const float pad = rad + 1.5F;
    const int ix0 = std::max(0, static_cast<int>(std::floor(std::min(a.x, b.x) - pad)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(std::min(a.y, b.y) - pad)));
    const int ix1 = std::min(static_cast<int>(w), static_cast<int>(std::ceil(std::max(a.x, b.x) + pad)));
    const int iy1 = std::min(static_cast<int>(h), static_cast<int>(std::ceil(std::max(a.y, b.y) + pad)));
    const float abx = b.x - a.x;
    const float aby = b.y - a.y;
    const float len = std::hypot(abx, aby);
    /* SVG 2 §11.4: zero-length subpaths render nothing with butt linecap. */
    if (len <= kEps && cap == LineCap::Butt) return;
    const float ux = (len > kEps) ? (abx / len) : 1.0F;
    const float uy = (len > kEps) ? (aby / len) : 0.0F;

    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float fx = static_cast<float>(px) + kHalf;
            const float fy = static_cast<float>(py) + kHalf;
            const float rx = fx - a.x;
            const float ry = fy - a.y;
            const float along = rx * ux + ry * uy;
            const float perp = std::fabs(-rx * uy + ry * ux);
            float cov = 0.0F;
            if (cap == LineCap::Round) {
                const float c_along = std::clamp(along, 0.0F, len);
                const float dist = std::hypot(along - c_along, perp);
                cov = std::clamp(rad + kHalf - dist, 0.0F, 1.0F);
            } else if (cap == LineCap::Square) {
                /* SVG 2 §11.5: square cap extends by stroke-width/2 past each endpoint. */
                const float d_along = std::max(-rad - along, along - (len + rad));
                const float cov_a = std::clamp(kHalf - d_along, 0.0F, 1.0F);
                const float cov_p = std::clamp(rad + kHalf - perp, 0.0F, 1.0F);
                cov = cov_a * cov_p;
            } else {
                /* SVG 2 §11.5: butt cap terminates strictly at [0, len]. */
                    const float d_along = std::max(-along, along - len);
                    const float cov_a = std::clamp(kHalf - d_along, 0.0F, 1.0F);
                    const float cov_p = std::clamp(rad + kHalf - perp, 0.0F, 1.0F);
                    cov = cov_a * cov_p;
            }
            if (cov <= 0.0F) continue;
            const size_t pix = static_cast<size_t>(py) * w + static_cast<size_t>(px);
            if (clip_mask != nullptr) cov *= static_cast<float>((*clip_mask)[pix]) / kChannelMaxF;
            if (cov > 0.0F) {
                const GravityCssColor sc = (grad != nullptr && grad->active) ? grad->at(fx, fy) : color;
                blend_rgba_over(&rgba[pix * kRgbaStride], sc, cov);
            }
        }
    }
}

void draw_round_disc(std::vector<uint8_t>& rgba,
                     uint32_t w,
                     uint32_t h,
                     const std::vector<uint8_t>* clip_mask,
                     Pt c,
                     float rad,
                     GravityCssColor color,
                     const GradSampler* grad = nullptr) {
    if ((grad == nullptr && color.a == 0U) || rad <= 0.0F) return;
    const int ix0 = std::max(0, static_cast<int>(std::floor(c.x - rad - 1.5F)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(c.y - rad - 1.5F)));
    const int ix1 = std::min(static_cast<int>(w), static_cast<int>(std::ceil(c.x + rad + 1.5F)));
    const int iy1 = std::min(static_cast<int>(h), static_cast<int>(std::ceil(c.y + rad + 1.5F)));
    for (int py = iy0; py < iy1; ++py) {
        for (int px = ix0; px < ix1; ++px) {
            const float fx = static_cast<float>(px) + kHalf;
            const float fy = static_cast<float>(py) + kHalf;
            const float dist = std::hypot(fx - c.x, fy - c.y);
            float cov = std::clamp(rad + kHalf - dist, 0.0F, 1.0F);
            if (cov <= 0.0F) continue;
            const size_t pix = static_cast<size_t>(py) * w + static_cast<size_t>(px);
            if (clip_mask != nullptr) cov *= static_cast<float>((*clip_mask)[pix]) / kChannelMaxF;
            if (cov > 0.0F) {
                const GravityCssColor sc = (grad != nullptr && grad->active) ? grad->at(fx, fy) : color;
                blend_rgba_over(&rgba[pix * kRgbaStride], sc, cov);
            }
        }
    }
}

std::vector<Subpath> apply_dasharray(const Subpath& sp,
                                     const std::vector<float>& raw_dash,
                                     float offset) {
    if (raw_dash.empty() || sp.pts.size() < 2U) return {sp};
    std::vector<float> pattern = raw_dash;
    if ((pattern.size() % 2U) == 1U) {
        pattern.insert(pattern.end(), raw_dash.begin(), raw_dash.end());
    }
    float total_pat = 0.0F;
    for (float v : pattern) total_pat += v;
    if (total_pat <= kEps) return {sp};

    float d_off = std::fmod(offset, total_pat);
    if (d_off < 0.0F) d_off += total_pat;
    size_t pat_idx = 0U;
    bool draw_on = true;
    float rem = pattern[0];
    while (d_off > kEps) {
        if (d_off < rem) { rem -= d_off; break; }
        d_off -= rem;
        pat_idx = (pat_idx + 1U) % pattern.size();
        draw_on = !draw_on;
        rem = pattern[pat_idx];
    }

    std::vector<Subpath> out;
    Subpath cur_seg;
    const size_t seg_count = sp.closed ? sp.pts.size() : (sp.pts.size() - 1U);
    for (size_t i = 0U; i < seg_count; ++i) {
        Pt a = sp.pts[i];
        const Pt b = sp.pts[(i + 1U) % sp.pts.size()];
        float seg_len = std::hypot(b.x - a.x, b.y - a.y);
        if (seg_len <= kEps) continue;
        const float ux = (b.x - a.x) / seg_len;
        const float uy = (b.y - a.y) / seg_len;
        while (seg_len > kEps) {
            const float take = std::min(seg_len, rem);
            const Pt next{a.x + ux * take, a.y + uy * take};
            if (draw_on) {
                if (cur_seg.pts.empty()) cur_seg.pts.push_back(a);
                cur_seg.pts.push_back(next);
            }
            a = next;
            seg_len -= take;
            rem -= take;
            if (rem <= kEps) {
                if (draw_on && !cur_seg.pts.empty()) {
                    out.push_back(std::move(cur_seg));
                    cur_seg = Subpath{};
                }
                pat_idx = (pat_idx + 1U) % pattern.size();
                draw_on = !draw_on;
                rem = pattern[pat_idx];
            }
        }
    }
    if (draw_on && !cur_seg.pts.empty()) out.push_back(std::move(cur_seg));
    return out;
}

float compute_subpaths_length(const std::vector<Subpath>& subs) noexcept {
    float total = 0.0F;
    for (const Subpath& sp : subs) {
        if (sp.pts.size() < 2U) continue;
        const size_t segs = sp.closed ? sp.pts.size() : (sp.pts.size() - 1U);
        for (size_t i = 0U; i < segs; ++i) {
            const Pt a = sp.pts[i];
            const Pt b = sp.pts[(i + 1U) % sp.pts.size()];
            total += std::hypot(b.x - a.x, b.y - a.y);
        }
    }
    return total;
}

void stroke_subpaths(std::vector<uint8_t>& rgba,
                     uint32_t w,
                     uint32_t h,
                     const std::vector<uint8_t>* clip_mask,
                     const std::vector<Subpath>& subs,
                     const Mat2D& xf,
                     const PaintState& state,
                     GravityCssColor stroke_col,
                     float path_length_attr = -1.0F,
                     const GradSampler* stroke_grad = nullptr) {
    const float sw = state.non_scaling_stroke ? state.stroke_width
                                              : (state.stroke_width * xf.avg_scale());
    if ((stroke_grad == nullptr && stroke_col.a == 0U) || sw <= 0.0F) return;

    std::vector<float> eff_dash = state.stroke_dasharray;
    float eff_offset = state.stroke_dashoffset;
    if (path_length_attr == 0.0F) {
        /* SVG 2 §9.4: pathLength="0" scales dash lengths to infinity (solid stroke). */
        eff_dash.clear();
    } else if (path_length_attr > 0.0F && !eff_dash.empty()) {
        const float actual_len = compute_subpaths_length(subs);
        if (actual_len > kEps) {
            const float ratio = actual_len / path_length_attr;
            for (float& d : eff_dash) d *= ratio;
            eff_offset *= ratio;
        }
    }
    for (const Subpath& orig : subs) {
        const std::vector<Subpath> pieces =
            eff_dash.empty() ? std::vector<Subpath>{orig}
                             : apply_dasharray(orig, eff_dash, eff_offset);
        for (const Subpath& sp : pieces) {
            const size_t n = sp.pts.size();
            if (n < 2U) continue;
            const size_t segs = sp.closed ? n : (n - 1U);
            for (size_t i = 0U; i < segs; ++i) {
                const Pt a = xf.apply(sp.pts[i]);
                const Pt b = xf.apply(sp.pts[(i + 1U) % n]);
                    const LineCap seg_cap =
                        (state.line_cap == LineCap::Round || state.line_join == LineJoin::Round)
                            ? LineCap::Round
                            : ((!sp.closed && (i == 0U || i + 1U == segs)) ? state.line_cap : LineCap::Butt);
                draw_stroke_segment(rgba, w, h, clip_mask, a, b, sw, seg_cap, stroke_col, stroke_grad);
                if (sp.closed || i + 1U < segs) {
                    if (state.line_join == LineJoin::Round) {
                        draw_round_disc(rgba, w, h, clip_mask, b, std::max(0.5F, sw * kHalf), stroke_col, stroke_grad);
                    } else if (n >= 3U || (!sp.closed && i + 1U < segs)) {
                        /* SVG 2 §13.5.5: exact outer corner join wedge (Miter / Bevel). */
                        const Pt c = xf.apply(sp.pts[(i + 2U) % n]);
                        const float dx1 = b.x - a.x, dy1 = b.y - a.y;
                        const float dx2 = c.x - b.x, dy2 = c.y - b.y;
                        const float l1 = std::hypot(dx1, dy1);
                        const float l2 = std::hypot(dx2, dy2);
                        if (l1 > kEps && l2 > kEps) {
                            const float t1x = dx1 / l1, t1y = dy1 / l1;
                            const float t2x = dx2 / l2, t2y = dy2 / l2;
                            const float cross = t1x * t2y - t1y * t2x;
                            if (std::fabs(cross) > kEdgeYEps) {
                                const float sgn = (cross > 0.0F) ? -1.0F : 1.0F;
                                const float half_sw = sw * kHalf;
                                const Pt p1{b.x + (-t1y) * sgn * half_sw, b.y + t1x * sgn * half_sw};
                                const Pt p2{b.x + (-t2y) * sgn * half_sw, b.y + t2x * sgn * half_sw};
                                Subpath join_sp;
                                join_sp.closed = true;
                                bool use_miter = false;
                                if (state.line_join == LineJoin::Miter) {
                                    const float dp_x = p2.x - p1.x, dp_y = p2.y - p1.y;
                                    const float u = (dp_x * t2y - dp_y * t2x) / cross;
                                    const Pt mp{p1.x + t1x * u, p1.y + t1y * u};
                                    const float mlen = std::hypot(mp.x - b.x, mp.y - b.y);
                                    if (half_sw > kEps && (mlen / half_sw) <= state.stroke_miterlimit + kEps) {
                                        join_sp.pts = {b, p1, mp, p2};
                                        use_miter = true;
                                    }
                                }
                                if (!use_miter) join_sp.pts = {b, p1, p2};
                                std::vector<Edge> j_edges;
                                build_edges_transformed({join_sp}, Mat2D::identity(), j_edges);
                                scanline_fill_edges(w, h, j_edges, FillRule::NonZero, [&](int px, int py, float cov) {
                                    const size_t pix = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                                    if (clip_mask != nullptr) cov *= static_cast<float>((*clip_mask)[pix]) / kChannelMaxF;
                                    if (cov > 0.0F) blend_rgba_over(&rgba[pix * kRgbaStride], stroke_col, cov);
                                });
                            }
                        }
                    }
                }
            }
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Scene rendering context (iterative hierarchy, clips, gradients, opacity)   */
/* -------------------------------------------------------------------------- */

bool is_non_rendered_tag(std::string_view tag) noexcept {
    return tag == "defs" || tag == "clippath" || tag == "mask" || tag == "pattern" ||
           tag == "marker" || tag == "lineargradient" || tag == "radialgradient" ||
           tag == "symbol" || tag == "title" || tag == "desc" || tag == "metadata" ||
           tag == "style" || tag == "filter" || tag == "script";
}

struct RenderContext {
    const SvgDom& dom;
    const std::vector<CssRule>& rules;
    uint32_t w = 0U;
    uint32_t h = 0U;
    size_t ops = 0U;

    bool build_shape_subpaths(int node_idx,
                              const PropLookup& props,
                              const PaintState& state,
                              float ref_w,
                              float ref_h,
                              float font_px,
                              std::vector<Subpath>& out) const {
        out.clear();
        const std::string& tag = dom.nodes[static_cast<size_t>(node_idx)].tag_lower;
        auto len_s = [&](std::string_view key, LenAxis ax, float fb) -> float {
            const std::string s = get_styled_or_attr_resolved(dom, node_idx, props, state, key);
            return s.empty() ? fb : parse_svg_length(s, ref_w, ref_h, font_px, ax, fb);
        };
        if (tag == "rect") {
            const float x = len_s("x", LenAxis::X, 0.0F);
            const float y = len_s("y", LenAxis::Y, 0.0F);
            const float rw = len_s("width", LenAxis::X, 0.0F);
            const float rh = len_s("height", LenAxis::Y, 0.0F);
            if (rw <= 0.0F || rh <= 0.0F) return false;
            const std::string rxs = get_styled_or_attr_resolved(dom, node_idx, props, state, "rx");
            const std::string rys = get_styled_or_attr_resolved(dom, node_idx, props, state, "ry");
            float rx = 0.0F, ry = 0.0F;
            /* SVG 2 §10.2 / geometry: negative rx or ry is invalid and computes to auto. */
            const bool has_rx = !rxs.empty() && !eq_ci(trim_ws(rxs), "auto") &&
                                parse_svg_length_ex(rxs, ref_w, ref_h, font_px, LenAxis::X, rx) &&
                                rx >= 0.0F;
            const bool has_ry = !rys.empty() && !eq_ci(trim_ws(rys), "auto") &&
                                parse_svg_length_ex(rys, ref_w, ref_h, font_px, LenAxis::Y, ry) &&
                                ry >= 0.0F;
            if (!has_rx) rx = 0.0F;
            if (!has_ry) ry = 0.0F;
            if (has_rx && !has_ry) ry = rx;
            else if (has_ry && !has_rx) rx = ry;
            Subpath sp;
            build_rounded_rect_subpath(x, y, rw, rh, rx, ry, sp);
            out.push_back(std::move(sp));
            return true;
        }
        if (tag == "circle") {
            const float cx = len_s("cx", LenAxis::X, 0.0F);
            const float cy = len_s("cy", LenAxis::Y, 0.0F);
            const float r = len_s("r", LenAxis::Diag, 0.0F);
            if (r <= 0.0F) return false;
            Subpath sp;
            build_ellipse_subpath(cx, cy, r, r, sp);
            out.push_back(std::move(sp));
            return true;
        }
        if (tag == "ellipse") {
            const float cx = len_s("cx", LenAxis::X, 0.0F);
            const float cy = len_s("cy", LenAxis::Y, 0.0F);
            const std::string rxs = get_styled_or_attr(dom, node_idx, props, "rx");
            const std::string rys = get_styled_or_attr(dom, node_idx, props, "ry");
            float rx = 0.0F, ry = 0.0F;
            /* SVG 2 §10.2 / geometry: negative rx or ry is invalid and computes to auto. */
            const bool has_rx = !rxs.empty() && !eq_ci(trim_ws(rxs), "auto") &&
                                parse_svg_length_ex(rxs, ref_w, ref_h, font_px, LenAxis::X, rx) &&
                                rx >= 0.0F;
            const bool has_ry = !rys.empty() && !eq_ci(trim_ws(rys), "auto") &&
                                parse_svg_length_ex(rys, ref_w, ref_h, font_px, LenAxis::Y, ry) &&
                                ry >= 0.0F;
            if (!has_rx) rx = 0.0F;
            if (!has_ry) ry = 0.0F;
            if (has_rx && !has_ry) ry = rx;
            else if (has_ry && !has_rx) rx = ry;
            if (rx <= 0.0F || ry <= 0.0F) return false;
            Subpath sp;
            build_ellipse_subpath(cx, cy, rx, ry, sp);
            out.push_back(std::move(sp));
            return true;
        }
        if (tag == "line") {
            Subpath sp;
            sp.pts = {{len_s("x1", LenAxis::X, 0.0F), len_s("y1", LenAxis::Y, 0.0F)},
                      {len_s("x2", LenAxis::X, 0.0F), len_s("y2", LenAxis::Y, 0.0F)}};
            sp.closed = false;
            out.push_back(std::move(sp));
            return true;
        }
        if (tag == "polygon" || tag == "polyline") {
            const std::string pts_s = dom.attr_str(node_idx, "points");
            Subpath sp;
            sp.closed = (tag == "polygon");
            size_t pi = 0U;
            while (pi < pts_s.size() && sp.pts.size() < kMaxSubpathPts) {
                bool okx = false, oky = false;
                const float x = read_svg_num(pts_s, pi, okx);
                const float y = read_svg_num(pts_s, pi, oky);
                if (!okx || !oky) break;
                sp.pts.push_back(Pt{x, y});
            }
            if (sp.pts.size() < 2U) return false;
            out.push_back(std::move(sp));
            return true;
        }
        if (tag == "path") {
            const std::string d_raw = get_styled_or_attr(dom, node_idx, props, "d");
            std::string_view d = trim_ws(d_raw);
            if (d.empty() || eq_ci(d, "none")) return false;
            /* SVG 2 §9.2: CSS d property wraps path data in path("...") / path('...'). */
            if (d.size() >= 7U && eq_ci(d.substr(0U, 5U), "path(") && d.back() == ')') {
                d = trim_ws(d.substr(5U, d.size() - 6U));
                if (d.size() >= 2U &&
                    ((d.front() == '"' && d.back() == '"') ||
                     (d.front() == '\'' && d.back() == '\''))) {
                    d = d.substr(1U, d.size() - 2U);
                }
            }
            parse_svg_path_subpaths(d, out);
            return !out.empty();
        }
        return false;
    }

    static void propagate_context_paint(const PaintState& src, PaintState& dst) {
        auto copy_ctx = [&](const PaintSpec& sp, bool& has, bool& is_cc, GravityCssColor& col, std::string& url) {
            if (sp.kind == PaintKind::Color) {
                has = true; is_cc = false; col = sp.color; url.clear();
            } else if (sp.kind == PaintKind::CurrentColor) {
                has = true; is_cc = true; url.clear();
            } else if (sp.kind == PaintKind::Url) {
                has = true; is_cc = false; url = sp.url_id;
            } else if (sp.kind == PaintKind::ContextFill) {
                has = src.context_has_fill;
                is_cc = src.context_fill_is_current_color;
                col = src.context_fill;
                url = src.context_fill_url;
            } else if (sp.kind == PaintKind::ContextStroke) {
                has = src.context_has_stroke;
                is_cc = src.context_stroke_is_current_color;
                col = src.context_stroke;
                url = src.context_stroke_url;
            } else {
                has = false; is_cc = false; url.clear();
            }
        };
        copy_ctx(src.fill, dst.context_has_fill, dst.context_fill_is_current_color, dst.context_fill, dst.context_fill_url);
        copy_ctx(src.stroke, dst.context_has_stroke, dst.context_stroke_is_current_color, dst.context_stroke, dst.context_stroke_url);
    }

    bool resolve_paint(const PaintSpec& spec,
                       float alpha_mul,
                       const RectF& obj_bbox,
                       const Mat2D& ctm,
                       const PaintState& state,
                       GravityCssColor& out_solid,
                       GradSampler& out_grad) const {
        out_grad.active = false;
        if (spec.kind == PaintKind::None) return false;
        if (spec.kind == PaintKind::ContextFill) {
            if (!state.context_has_fill) return false;
            if (!state.context_fill_url.empty()) {
                PaintSpec tmp{PaintKind::Url, {0U, 0U, 0U, 0U}, state.context_fill_url, false, false, {0U, 0U, 0U, 0U}};
                return resolve_paint(tmp, alpha_mul, obj_bbox, ctm, state, out_solid, out_grad);
            }
            out_solid = state.context_fill_is_current_color ? state.current_color : state.context_fill;
            out_solid.a = static_cast<uint8_t>(std::clamp(
                std::lround(static_cast<float>(out_solid.a) * alpha_mul),
                0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            return out_solid.a > 0U;
        }
        if (spec.kind == PaintKind::ContextStroke) {
            if (!state.context_has_stroke) return false;
            if (!state.context_stroke_url.empty()) {
                PaintSpec tmp{PaintKind::Url, {0U, 0U, 0U, 0U}, state.context_stroke_url, false, false, {0U, 0U, 0U, 0U}};
                return resolve_paint(tmp, alpha_mul, obj_bbox, ctm, state, out_solid, out_grad);
            }
            out_solid = state.context_stroke_is_current_color ? state.current_color : state.context_stroke;
            out_solid.a = static_cast<uint8_t>(std::clamp(
                std::lround(static_cast<float>(out_solid.a) * alpha_mul),
                0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            return out_solid.a > 0U;
        }
        if (spec.kind == PaintKind::Color || spec.kind == PaintKind::CurrentColor) {
            out_solid = (spec.kind == PaintKind::CurrentColor) ? state.current_color : spec.color;
            out_solid.a = static_cast<uint8_t>(std::clamp(
                std::lround(static_cast<float>(out_solid.a) * alpha_mul),
                0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            return out_solid.a > 0U;
        }
        const int target = dom.find_id(spec.url_id);
        if (target >= 0) {
            const std::string& ttag = dom.nodes[static_cast<size_t>(target)].tag_lower;
            if (ttag == "pattern") {
                ResolvedPattern pat;
                std::vector<int> chain;
                int cur = target;
                for (size_t hop = 0U; hop < kMaxIdChainHops && cur >= 0; ++hop) {
                    if (dom.nodes[static_cast<size_t>(cur)].tag_lower != "pattern") break;
                    if (is_invalid_paint_server_ancestor(dom, cur)) break;
                    chain.push_back(cur);
                    std::string href = dom.attr_str(cur, "href");
                    if (href.empty()) href = dom.attr_str(cur, "xlink:href");
                    const int nxt = dom.find_id(extract_hash_ref(href));
                    if (nxt < 0 || std::find(chain.begin(), chain.end(), nxt) != chain.end()) break;
                    cur = nxt;
                }
                bool sx = false, sy = false, sw_f = false, sh_f = false, su = false, scu = false, sxf = false, svb = false, sc_node = false;
                for (const int idx : chain) {
                    if (!su) {
                        const std::string u = dom.attr_str(idx, "patternunits");
                        if (!u.empty()) { pat.units_obb = !eq_ci(trim_ws(u), "userSpaceOnUse"); su = true; }
                    }
                    if (!scu) {
                        const std::string u = dom.attr_str(idx, "patterncontentunits");
                        if (!u.empty()) { pat.content_obb = eq_ci(trim_ws(u), "objectBoundingBox"); scu = true; }
                    }
                    if (!sxf) {
                        const PropLookup pp = compute_node_props(dom, rules, idx);
                        if (const auto cit = pp.css_props.find("transform"); cit != pp.css_props.end() && !trim_ws(cit->second).empty()) {
                            if (eq_ci(trim_ws(cit->second), "none")) {
                                pat.transform = Mat2D::identity();
                                sxf = true;
                            } else {
                                bool ok_xf = false;
                                const Mat2D m = parse_transform_list(cit->second, ok_xf);
                                if (ok_xf) { pat.transform = m; sxf = true; }
                            }
                        } else {
                            const std::string t = dom.attr_str(idx, "patterntransform");
                            if (!trim_ws(t).empty()) {
                                bool ok_xf = false;
                                const Mat2D m = parse_transform_list(t, ok_xf);
                                if (ok_xf) { pat.transform = m; sxf = true; }
                            }
                        }
                    }
                    auto rcoord = [&](std::string_view k, bool& fl, float& dst) {
                        if (fl) return;
                        const std::string s = dom.attr_str(idx, k);
                        if (!s.empty()) { dst = parse_svg_length(s, 1.0F, 1.0F, state.font_size, LenAxis::X, dst); fl = true; }
                    };
                    rcoord("x", sx, pat.x);
                    rcoord("y", sy, pat.y);
                    rcoord("width", sw_f, pat.w);
                    rcoord("height", sh_f, pat.h);
                    if (!svb) {
                        const std::string vb = dom.attr_str(idx, "viewbox");
                        if (!vb.empty() && parse_viewbox(vb, pat.vb_x, pat.vb_y, pat.vb_w, pat.vb_h)) {
                            if (pat.vb_w <= 0.0F || pat.vb_h <= 0.0F) {
                                pat.zero_vb = true;
                            } else {
                                pat.has_vb = true;
                                pat.par = dom.attr_str(idx, "preserveaspectratio");
                            }
                            svb = true;
                        }
                    }
                    if (!sc_node && !dom.nodes[static_cast<size_t>(idx)].children.empty()) {
                        pat.node_idx = idx;
                        sc_node = true;
                    }
                }
                if (pat.zero_vb) return false;
                if (pat.node_idx >= 0 && pat.w > 0.0F && pat.h > 0.0F) {
                    const float box_x = (pat.units_obb && obj_bbox.valid) ? (obj_bbox.x + pat.x * obj_bbox.w) : pat.x;
                    const float box_y = (pat.units_obb && obj_bbox.valid) ? (obj_bbox.y + pat.y * obj_bbox.h) : pat.y;
                    const float box_w = (pat.units_obb && obj_bbox.valid) ? (pat.w * obj_bbox.w) : pat.w;
                    const float box_h = (pat.units_obb && obj_bbox.valid) ? (pat.h * obj_bbox.h) : pat.h;
                    Mat2D pat_to_dev = mul(ctm, pat.transform);
                    if (box_w > kEps && box_h > kEps && pat_to_dev.invert(out_grad.inv_dev_to_grad)) {
                        const float pscale = std::max(0.5F, pat_to_dev.avg_scale());
                        float tile_x = box_x;
                        float tile_y = box_y;
                        float tile_w = box_w;
                        float tile_h = box_h;
                        float content_off_x = 0.0F;
                        float content_off_y = 0.0F;
                        Mat2D inv_pat_xf;
                        if (!pat.has_vb && obj_bbox.valid &&
                            (box_w * pscale > static_cast<float>(kMaxPatternTileDim) ||
                             box_h * pscale > static_cast<float>(kMaxPatternTileDim)) &&
                            pat.transform.invert(inv_pat_xf)) {
                            const Pt c0 = inv_pat_xf.apply(Pt{obj_bbox.x, obj_bbox.y});
                            const Pt c1 = inv_pat_xf.apply(Pt{obj_bbox.x + obj_bbox.w, obj_bbox.y});
                            const Pt c2 = inv_pat_xf.apply(Pt{obj_bbox.x, obj_bbox.y + obj_bbox.h});
                            const Pt c3 = inv_pat_xf.apply(Pt{obj_bbox.x + obj_bbox.w, obj_bbox.y + obj_bbox.h});
                            const float u0 = std::min({c0.x, c1.x, c2.x, c3.x}) - 1.0F;
                            const float u1 = std::max({c0.x, c1.x, c2.x, c3.x}) + 1.0F;
                            const float v0 = std::min({c0.y, c1.y, c2.y, c3.y}) - 1.0F;
                            const float v1 = std::max({c0.y, c1.y, c2.y, c3.y}) + 1.0F;
                            if (u0 >= box_x && v0 >= box_y && u1 <= box_x + box_w && v1 <= box_y + box_h &&
                                (u1 - u0) > kEps && (v1 - v0) > kEps) {
                                tile_x = u0;
                                tile_y = v0;
                                tile_w = u1 - u0;
                                tile_h = v1 - v0;
                                content_off_x = -tile_x;
                                content_off_y = -tile_y;
                            }
                        }
                        const uint32_t tw = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(tile_w * pscale)), 1U, kMaxPatternTileDim);
                        const uint32_t th = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(tile_h * pscale)), 1U, kMaxPatternTileDim);
                        std::vector<uint8_t> tile(static_cast<size_t>(tw) * th * kRgbaStride, 0U);
                        Mat2D content_xf = Mat2D::scale(static_cast<float>(tw) / tile_w, static_cast<float>(th) / tile_h);
                        if (content_off_x != 0.0F || content_off_y != 0.0F) {
                            content_xf = mul(content_xf, Mat2D::translate(content_off_x, content_off_y));
                        }
                        float pat_rw = box_w;
                        float pat_rh = box_h;
                        if (pat.has_vb) {
                            content_xf = mul(content_xf, compute_viewbox_matrix(0.0F, 0.0F, box_w, box_h, pat.vb_x, pat.vb_y, pat.vb_w, pat.vb_h, pat.par));
                            pat_rw = pat.vb_w;
                            pat_rh = pat.vb_h;
                        } else if (pat.content_obb && obj_bbox.valid) {
                            content_xf = mul(content_xf, Mat2D::scale(obj_bbox.w, obj_bbox.h));
                        }
                        RenderContext tctx{dom, rules, tw, th, 0U};
                        PaintState pst;
                        /* SVG 2 §14.3: patterns inherit properties from their own DOM ancestors + <pattern>. */
                        std::vector<int> p_ancestors;
                        for (int anc = pat.node_idx; anc >= 0 && p_ancestors.size() < kMaxXmlDepth;
                             anc = dom.nodes[static_cast<size_t>(anc)].parent) {
                            p_ancestors.push_back(anc);
                        }
                        for (size_t ai = p_ancestors.size(); ai > 0U; --ai) {
                            const int anc = p_ancestors[ai - 1U];
                            const PropLookup ap = compute_node_props(dom, rules, anc);
                            float dummy_op = 1.0F;
                            bool dummy_none = false;
                            pst = derive_state(dom, anc, ap, pst, pat_rw, pat_rh, dummy_op, dummy_none);
                        }
                        for (const int ch : dom.nodes[static_cast<size_t>(pat.node_idx)].children) {
                            tctx.render_subtree_flat(ch, tile, content_xf, pst, pat_rw, pat_rh, nullptr, 1U, 1U, 1U);
                        }
                        out_grad.active = true;
                        out_grad.is_pattern = true;
                        out_grad.pat_w = tw;
                        out_grad.pat_h = th;
                        out_grad.pat_x = tile_x;
                        out_grad.pat_y = tile_y;
                        out_grad.pat_box_w = tile_w;
                        out_grad.pat_box_h = tile_h;
                        out_grad.pat_rgba = std::move(tile);
                        out_grad.opacity = alpha_mul;
                        return true;
                    }
                }
            }
        }
        ResolvedGradient g;
        if (target >= 0 &&
            (dom.nodes[static_cast<size_t>(target)].tag_lower == "lineargradient" ||
             dom.nodes[static_cast<size_t>(target)].tag_lower == "radialgradient")) {
            if (!resolve_gradient(dom, rules, target, state, g)) {
                /* SVG 2 §13.2.2: existing gradient server with zero stops paints nothing (no fallback). */
                return false;
            }
            Mat2D grad_to_dev = ctm;
            if (g.object_bbox && obj_bbox.valid && obj_bbox.w > 0.0F && obj_bbox.h > 0.0F) {
                grad_to_dev = mul(ctm, mul(Mat2D::translate(obj_bbox.x, obj_bbox.y),
                                           Mat2D::scale(obj_bbox.w, obj_bbox.h)));
            }
            grad_to_dev = mul(grad_to_dev, g.transform);
            if (grad_to_dev.invert(out_grad.inv_dev_to_grad)) {
                out_grad.active = true;
                out_grad.grad = std::move(g);
                out_grad.opacity = alpha_mul;
                return true;
            }
            /* Non-invertible gradientTransform falls through to paint fallback per SVG 2 §13.2. */
        }
        if (spec.has_fallback) {
            out_solid = spec.fallback_is_current_color ? state.current_color : spec.fallback;
            out_solid.a = static_cast<uint8_t>(std::clamp(
                std::lround(static_cast<float>(out_solid.a) * alpha_mul),
                0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            return out_solid.a > 0U;
        }
        return false;
    }

    void build_clip_mask(int clip_node,
                         const Mat2D& ctm,
                         float ref_w,
                         float ref_h,
                         float font_px,
                         const RectF& obj_bbox,
                         std::vector<uint8_t>& out_mask,
                         size_t clip_depth) const {
        out_mask.assign(static_cast<size_t>(w) * h, 0U);
        if (clip_depth >= kMaxClipDepth) return;
        const bool is_obb = eq_ci(trim_ws(dom.attr_str(clip_node, "clippathunits")), "objectBoundingBox");
        Mat2D base = ctm;
        if (is_obb && obj_bbox.valid) {
            base = mul(ctm, mul(Mat2D::translate(obj_bbox.x, obj_bbox.y),
                                Mat2D::scale(obj_bbox.w, obj_bbox.h)));
        }
        const std::string cxf = dom.attr_str(clip_node, "transform");
        if (!cxf.empty()) base = mul(base, parse_transform_list(cxf));

        std::vector<Edge> edges;
        for (const int ch : dom.nodes[static_cast<size_t>(clip_node)].children) {
            const std::string sl = trim_ws(dom.attr_str(ch, "systemlanguage")).empty()
                                       ? std::string{}
                                       : dom.attr_str(ch, "systemlanguage");
            if (!sl.empty() && !eq_ci(trim_ws(sl), "en") && !eq_ci(trim_ws(sl), "en-us")) continue;
            const PropLookup chp = compute_node_props(dom, rules, ch);
            Mat2D ch_xf = base;
            const std::string t = get_styled_or_attr(dom, ch, chp, "transform");
            if (!t.empty()) ch_xf = mul(ch_xf, parse_transform_list(t));
            std::vector<Subpath> subs;
            PaintState ch_st;
            for (const auto& kv : chp.css_props) {
                if (kv.first.size() >= 2U && kv.first[0] == '-' && kv.first[1] == '-') {
                    ch_st.custom_vars[kv.first] = kv.second;
                }
            }
            if (!build_shape_subpaths(ch, chp, ch_st, ref_w, ref_h, font_px, subs)) continue;
            FillRule cr = FillRule::NonZero;
            const std::string crs_raw = get_styled_or_attr(dom, ch, chp, "clip-rule");
            const std::string_view crs = trim_ws(crs_raw);
            if (eq_ci(crs, "evenodd")) cr = FillRule::EvenOdd;
            build_edges_transformed(subs, ch_xf, edges);
            scanline_fill_edges(w, h, edges, cr, [&](int px, int py, float cov) {
                const size_t idx = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                const uint8_t v = static_cast<uint8_t>(std::clamp(
                    std::lround(cov * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                out_mask[idx] = std::max(out_mask[idx], v);
            });
        }
    }

    void render_subtree_flat(int root_node,
                             std::vector<uint8_t>& rgba,
                             const Mat2D& base_ctm,
                             const PaintState& base_state,
                             float ref_w,
                             float ref_h,
                             const std::vector<uint8_t>* active_clip,
                             size_t use_depth,
                             size_t clip_depth,
                             size_t layer_depth,
                             bool has_use_w = false,
                             float use_w = 0.0F,
                             bool has_use_h = false,
                             float use_h = 0.0F,
                             bool is_use_target = false,
                             int init_shadow_stop = -1) {
        struct WorkItem {
            int node = -1;
            Mat2D ctm;
            PaintState state;
            float rw = 0.0F;
            float rh = 0.0F;
            size_t udepth = 0U;
            bool is_use_root = false;
            bool has_uw = false;
            float uw = 0.0F;
            bool has_uh = false;
            float uh = 0.0F;
            int shadow_stop = -1;
        };
        std::vector<WorkItem> stack;
        stack.push_back(WorkItem{root_node, base_ctm, base_state, ref_w, ref_h, use_depth, is_use_target,
                                 has_use_w, use_w, has_use_h, use_h, is_use_target ? root_node : init_shadow_stop});

        std::vector<Subpath> subs;
        std::vector<Edge> edges;

        while (!stack.empty() && ops < kMaxRenderOps) {
            WorkItem it = std::move(stack.back());
            stack.pop_back();
            ++ops;
            if (it.node < 0 || static_cast<size_t>(it.node) >= dom.nodes.size()) continue;
            const SvgNode& node = dom.nodes[static_cast<size_t>(it.node)];
            if (!it.is_use_root && is_non_rendered_tag(node.tag_lower)) continue;

            const PropLookup props = compute_node_props(dom, rules, it.node, it.shadow_stop);
            float group_op = 1.0F;
            bool disp_none = false;
            PaintState st = derive_state(dom, it.node, props, it.state, it.rw, it.rh, group_op, disp_none);
            if (disp_none || group_op <= kEps) continue;

            Mat2D ctm = it.ctm;
            const std::string xf_s = get_styled_or_attr_resolved(dom, it.node, props, st, "transform");
            if (!xf_s.empty() && !eq_ci(trim_ws(xf_s), "none")) {
                Mat2D local_xf = parse_transform_list(xf_s);
                const std::string to_raw = get_styled_or_attr_resolved(dom, it.node, props, st, "transform-origin");
                const std::string_view to_s = trim_ws(to_raw);
                if (!to_s.empty()) {
                    const std::string tb_raw = get_styled_or_attr_resolved(dom, it.node, props, st, "transform-box");
                    const bool fill_box = eq_ci(trim_ws(tb_raw), "fill-box");
                    RectF box{0.0F, 0.0F, it.rw, it.rh, true};
                    if (fill_box) {
                        std::vector<Subpath> tb_s;
                        if (build_shape_subpaths(it.node, props, st, it.rw, it.rh, st.font_size, tb_s)) {
                            box = compute_bbox(tb_s);
                        }
                    }
                    auto parse_origin_tok = [&](std::string_view tok, float base, float span, LenAxis ax) -> float {
                        if (eq_ci(tok, "left") || eq_ci(tok, "top")) return base;
                        if (eq_ci(tok, "center")) return base + span * kHalf;
                        if (eq_ci(tok, "right") || eq_ci(tok, "bottom")) return base + span;
                        return base + parse_svg_length(tok, span, span, st.font_size, ax, 0.0F);
                    };
                    std::vector<std::string_view> otoks;
                    size_t op = 0U;
                    while (op < to_s.size() && otoks.size() < 2U) {
                        while (op < to_s.size() && is_ws(to_s[op])) ++op;
                        const size_t os = op;
                        while (op < to_s.size() && !is_ws(to_s[op])) ++op;
                        if (op > os) otoks.push_back(to_s.substr(os, op - os));
                    }
                    const float ox = !otoks.empty() ? parse_origin_tok(otoks[0], box.x, box.w, LenAxis::X) : box.x;
                    const float oy = (otoks.size() >= 2U) ? parse_origin_tok(otoks[1], box.y, box.h, LenAxis::Y)
                                                          : (box.y + box.h * kHalf);
                    local_xf = mul(Mat2D::translate(ox, oy), mul(local_xf, Mat2D::translate(-ox, -oy)));
                }
                ctm = mul(ctm, local_xf);
            }

            /* Check clip-path, mask, and nested svg overflow clip on this node. */
            std::vector<uint8_t> combined_clip;
            const std::vector<uint8_t>* eff_clip = active_clip;
            auto intersect_mask = [&](const std::vector<uint8_t>& next_m) {
                if (eff_clip == nullptr) {
                    combined_clip = next_m;
                } else {
                    if (&combined_clip != eff_clip) combined_clip = *eff_clip;
                    for (size_t k = 0U; k < combined_clip.size(); ++k) {
                        combined_clip[k] = static_cast<uint8_t>(
                            (static_cast<uint32_t>(combined_clip[k]) * next_m[k]) /
                            static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX));
                    }
                }
                eff_clip = &combined_clip;
            };

            const std::string cp_s = get_styled_or_attr(dom, it.node, props, "clip-path");
            if (!cp_s.empty() && !eq_ci(trim_ws(cp_s), "none") && clip_depth < kMaxClipDepth) {
                const int cp_node = dom.find_id(extract_url_id(cp_s));
                if (cp_node >= 0 && dom.nodes[static_cast<size_t>(cp_node)].tag_lower == "clippath") {
                    RectF obb{};
                    std::vector<Subpath> tmp_s;
                    if (build_shape_subpaths(it.node, props, st, it.rw, it.rh, st.font_size, tmp_s)) {
                        obb = compute_bbox(tmp_s);
                    }
                    std::vector<uint8_t> cm;
                    build_clip_mask(cp_node, ctm, it.rw, it.rh, st.font_size, obb, cm, clip_depth + 1U);
                    intersect_mask(cm);
                }
            }
            const std::string mk_s = get_styled_or_attr(dom, it.node, props, "mask");
            if (!mk_s.empty() && !eq_ci(trim_ws(mk_s), "none") && clip_depth < kMaxClipDepth) {
                const int mk_node = dom.find_id(extract_url_id(mk_s));
                if (mk_node < 0 || dom.nodes[static_cast<size_t>(mk_node)].tag_lower != "mask") {
                    continue;
                }
                {
                    RectF m_obb{};
                    if (node.tag_lower == "foreignobject") {
                        const float fx = parse_svg_length(dom.attr_str(it.node, "x"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                        const float fy = parse_svg_length(dom.attr_str(it.node, "y"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                        const float fw = parse_svg_length(dom.attr_str(it.node, "width"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                        const float fh = parse_svg_length(dom.attr_str(it.node, "height"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                        if (fw > 0.0F && fh > 0.0F) m_obb = RectF{fx, fy, fw, fh, true};
                    } else {
                        std::vector<Subpath> tmp_ms;
                        if (build_shape_subpaths(it.node, props, st, it.rw, it.rh, st.font_size, tmp_ms)) {
                            m_obb = compute_bbox(tmp_ms);
                        } else if (node.tag_lower == "image") {
                            const float ix = parse_svg_length(dom.attr_str(it.node, "x"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                            const float iy = parse_svg_length(dom.attr_str(it.node, "y"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                            const float iw = parse_svg_length(dom.attr_str(it.node, "width"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                            const float ih = parse_svg_length(dom.attr_str(it.node, "height"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                            if (iw > 0.0F && ih > 0.0F) m_obb = RectF{ix, iy, iw, ih, true};
                        } else if (node.tag_lower == "g") {
                            float bx0 = 0.0F, by0 = 0.0F, bx1 = 0.0F, by1 = 0.0F;
                            bool any_b = false;
                            for (const int ch : node.children) {
                                const SvgNode& cn = dom.nodes[static_cast<size_t>(ch)];
                                RectF cb{};
                                if (cn.tag_lower == "image" || cn.tag_lower == "foreignobject") {
                                    const float ix = parse_svg_length(dom.attr_str(ch, "x"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                                    const float iy = parse_svg_length(dom.attr_str(ch, "y"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                                    const float iw = parse_svg_length(dom.attr_str(ch, "width"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                                    const float ih = parse_svg_length(dom.attr_str(ch, "height"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                                    if (iw > 0.0F && ih > 0.0F) cb = RectF{ix, iy, iw, ih, true};
                                } else {
                                    std::vector<Subpath> cs;
                                    if (build_shape_subpaths(ch, compute_node_props(dom, rules, ch, it.shadow_stop), st, it.rw, it.rh, st.font_size, cs)) {
                                        cb = compute_bbox(cs);
                                    }
                                }
                                if (cb.valid) {
                                    if (!any_b) { bx0 = cb.x; by0 = cb.y; bx1 = cb.x + cb.w; by1 = cb.y + cb.h; any_b = true; }
                                    else { bx0 = std::min(bx0, cb.x); by0 = std::min(by0, cb.y); bx1 = std::max(bx1, cb.x + cb.w); by1 = std::max(by1, cb.y + cb.h); }
                                }
                            }
                            if (any_b) m_obb = RectF{bx0, by0, bx1 - bx0, by1 - by0, true};
                        }
                    }
                    Mat2D mask_ctm = ctm;
                    float mask_rw = it.rw;
                    float mask_rh = it.rh;
                    const bool mcu_obb = eq_ci(trim_ws(dom.attr_str(mk_node, "maskcontentunits")), "objectBoundingBox");
                    if (mcu_obb && m_obb.valid && m_obb.w > 0.0F && m_obb.h > 0.0F) {
                        mask_ctm = mul(ctm, mul(Mat2D::translate(m_obb.x, m_obb.y), Mat2D::scale(m_obb.w, m_obb.h)));
                        mask_rw = 1.0F;
                        mask_rh = 1.0F;
                    } else if (m_obb.valid && m_obb.w > 0.0F && m_obb.h > 0.0F) {
                        const std::string mvb = dom.attr_str(mk_node, "viewbox");
                        float vbx = 0.0F, vby = 0.0F, vbw = 0.0F, vbh = 0.0F;
                        if (!mvb.empty() && parse_viewbox(mvb, vbx, vby, vbw, vbh) && vbw > 0.0F && vbh > 0.0F) {
                            mask_ctm = mul(ctm, compute_viewbox_matrix(m_obb.x, m_obb.y, m_obb.w, m_obb.h, vbx, vby, vbw, vbh,
                                                                       dom.attr_str(mk_node, "preserveaspectratio")));
                            mask_rw = vbw;
                            mask_rh = vbh;
                        }
                    }
                    std::vector<uint8_t> m_rgba(rgba.size(), 0U);
                    PaintState mst;
                    for (const int ch : dom.nodes[static_cast<size_t>(mk_node)].children) {
                        render_subtree_flat(ch, m_rgba, mask_ctm, mst, mask_rw, mask_rh, nullptr,
                                            it.udepth + 1U, clip_depth + 1U, layer_depth + 1U,
                                            false, 0.0F, false, 0.0F, false);
                    }
                    std::vector<uint8_t> m_alpha(static_cast<size_t>(w) * h, 0U);
                    for (size_t k = 0U; k < m_alpha.size(); ++k) {
                        const size_t o = k * kRgbaStride;
                        const float luma = (kLumaR * static_cast<float>(m_rgba[o + 0U]) +
                                            kLumaG * static_cast<float>(m_rgba[o + 1U]) +
                                            kLumaB * static_cast<float>(m_rgba[o + 2U])) /
                                           kChannelMaxF;
                        const float ma = luma * (static_cast<float>(m_rgba[o + 3U]) / kChannelMaxF);
                        m_alpha[k] = static_cast<uint8_t>(std::clamp(
                            std::lround(ma * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                    }
                    intersect_mask(m_alpha);
                }
            }

            /* Group opacity: composite subtree through isolated layer to prevent double-darkening. */
            if (group_op < kOpaqueAlphaThresh && layer_depth < kMaxLayerDepth) {
                std::vector<uint8_t> layer(rgba.size(), 0U);
                PaintState sub_st = st;
                render_node_body(it.node, props, layer, ctm, sub_st, it.rw, it.rh, eff_clip,
                                 it.udepth, eff_clip != active_clip ? clip_depth + 1U : clip_depth,
                                 layer_depth + 1U);
                const size_t total_px = static_cast<size_t>(w) * h;
                for (size_t px = 0U; px < total_px; ++px) {
                    const size_t o = px * kRgbaStride;
                    if (layer[o + 3U] == 0U) continue;
                    const GravityCssColor sc{layer[o + 0U], layer[o + 1U], layer[o + 2U], layer[o + 3U]};
                    blend_rgba_over(&rgba[o], sc, group_op);
                }
                continue;
            }

            const std::string flt_s = get_styled_or_attr_resolved(dom, it.node, props, st, "filter");
            if (!flt_s.empty() && !eq_ci(trim_ws(flt_s), "none") && layer_depth < kMaxLayerDepth) {
                const int flt_node = dom.find_id(extract_url_id(flt_s));
                if (flt_node >= 0 && dom.nodes[static_cast<size_t>(flt_node)].tag_lower == "filter") {
                    const auto& fkids = dom.nodes[static_cast<size_t>(flt_node)].children;
                    /* Filter Effects §6.1: a <filter> with no primitives produces empty output. */
                    if (fkids.empty()) {
                        continue;
                    }
                    int feimg = -1;
                    for (const int ch : fkids) {
                        if (dom.nodes[static_cast<size_t>(ch)].tag_lower == "feimage") { feimg = ch; break; }
                    }
                    if (feimg >= 0 && fkids.size() == 1U) {
                        const bool user_space = eq_ci(trim_ws(dom.attr_str(flt_node, "filterunits")), "userSpaceOnUse");
                        float fx = 0.0F, fy = 0.0F, fw = it.rw, fh = it.rh;
                        if (user_space) {
                            fx = parse_svg_length(dom.attr_str(flt_node, "x"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                            fy = parse_svg_length(dom.attr_str(flt_node, "y"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                            fw = parse_svg_length(dom.attr_str(flt_node, "width"), it.rw, it.rh, st.font_size, LenAxis::X, it.rw);
                            fh = parse_svg_length(dom.attr_str(flt_node, "height"), it.rw, it.rh, st.font_size, LenAxis::Y, it.rh);
                        }
                        const float p_x = dom.find_attr(feimg, "x") != nullptr
                                              ? parse_svg_length(dom.attr_str(feimg, "x"), it.rw, it.rh, st.font_size, LenAxis::X, fx)
                                              : fx;
                        const float p_y = dom.find_attr(feimg, "y") != nullptr
                                              ? parse_svg_length(dom.attr_str(feimg, "y"), it.rw, it.rh, st.font_size, LenAxis::Y, fy)
                                              : fy;
                        const float p_w = dom.find_attr(feimg, "width") != nullptr
                                              ? parse_svg_length(dom.attr_str(feimg, "width"), it.rw, it.rh, st.font_size, LenAxis::X, fw)
                                              : fw;
                        const float p_h = dom.find_attr(feimg, "height") != nullptr
                                              ? parse_svg_length(dom.attr_str(feimg, "height"), it.rw, it.rh, st.font_size, LenAxis::Y, fh)
                                              : fh;
                        std::vector<uint8_t> fclip;
                        const std::vector<uint8_t>* eff_fclip = eff_clip;
                        if (fw > 0.0F && fh > 0.0F) {
                            Subpath fr_sp;
                            fr_sp.pts = {{fx, fy}, {fx + fw, fy}, {fx + fw, fy + fh}, {fx, fy + fh}};
                            fr_sp.closed = true;
                            std::vector<Edge> fe_edges;
                            build_edges_transformed({fr_sp}, ctm, fe_edges);
                            fclip.assign(static_cast<size_t>(w) * h, 0U);
                            scanline_fill_edges(w, h, fe_edges, FillRule::NonZero, [&](int px, int py, float cov) {
                                const size_t idx = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                                fclip[idx] = static_cast<uint8_t>(std::clamp(
                                    std::lround(cov * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                            });
                            if (eff_clip != nullptr) {
                                for (size_t k = 0U; k < fclip.size(); ++k) {
                                    fclip[k] = static_cast<uint8_t>(
                                        (static_cast<uint32_t>(fclip[k]) * (*eff_clip)[k]) /
                                        static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX));
                                }
                            }
                            eff_fclip = &fclip;
                        }
                        render_subtree_flat(feimg, rgba, mul(ctm, Mat2D::translate(p_x, p_y)), st,
                                            p_w, p_h, eff_fclip, it.udepth + 1U, clip_depth + 1U,
                                            layer_depth + 1U, true, p_w, true, p_h, true);
                        continue;
                    }
                }
            }
            const size_t next_cd = (eff_clip != active_clip) ? (clip_depth + 1U) : clip_depth;
            if (node.tag_lower == "image" || node.tag_lower == "feimage") {
            if (it.udepth >= kMaxUseDepth) continue;
            std::string href = dom.attr_str(it.node, "href");
            if (href.empty()) href = dom.attr_str(it.node, "xlink:href");
            const std::string_view hsv = trim_ws(href);
            if (!hsv.starts_with("data:")) continue;
            const size_t comma = hsv.find(',');
            if (comma == std::string_view::npos) continue;
            const std::string meta = ascii_lower(hsv.substr(5U, comma - 5U));
            const std::string_view payload = hsv.substr(comma + 1U);
            std::vector<uint8_t> raw_bytes;
            if (meta.find(";base64") != std::string::npos) {
                auto b64_val = [](char c) -> int {
                    if (c >= 'A' && c <= 'Z') return c - 'A';
                    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
                    if (c >= '0' && c <= '9') return 52 + (c - '0');
                    if (c == '+') return 62;
                    if (c == '/') return 63;
                    return -1;
                };
                uint32_t acc = 0U;
                int bits = 0;
                for (char ch : payload) {
                    if (ch == '=' || is_ws(ch)) continue;
                    const int v = b64_val(ch);
                    if (v < 0) continue;
                    acc = (acc << 6U) | static_cast<uint32_t>(v);
                    bits += 6;
                    if (bits >= 8) {
                        bits -= 8;
                        raw_bytes.push_back(static_cast<uint8_t>((acc >> static_cast<uint32_t>(bits)) & 0xFFU));
                    }
                }
            } else {
                for (size_t pi = 0U; pi < payload.size(); ++pi) {
                    if (payload[pi] == '%' && pi + 2U < payload.size()) {
                        auto hv = [](char c) -> int {
                            if (c >= '0' && c <= '9') return c - '0';
                            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                            return -1;
                        };
                        const int hi = hv(payload[pi + 1U]);
                        const int lo = hv(payload[pi + 2U]);
                        if (hi >= 0 && lo >= 0) {
                            raw_bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
                            pi += 2U;
                            continue;
                        }
                    }
                    raw_bytes.push_back(static_cast<uint8_t>(payload[pi]));
                }
            }
            if (raw_bytes.empty()) continue;
            uint32_t iw = 0U, ih = 0U;
            std::vector<uint8_t> irgba;
            GravityStatus dst_st = GRAVITY_ERR_SYNTAX;
            const float attr_dw = parse_svg_length(dom.attr_str(it.node, "width"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
            const float attr_dh = parse_svg_length(dom.attr_str(it.node, "height"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
            if (meta.find("image/svg+xml") != std::string::npos ||
                looks_like_svg(raw_bytes.data(), raw_bytes.size())) {
                /* Inject explicit width/height on inner data: SVG lacking them so vw/vh resolve to <image> box. */
                std::vector<uint8_t> sized_svg = raw_bytes;
                if (attr_dw > 0.0F && attr_dh > 0.0F) {
                    std::string sxml(reinterpret_cast<const char*>(raw_bytes.data()), raw_bytes.size());
                    const size_t sp = sxml.find("<svg");
                    const size_t gt = (sp != std::string::npos) ? sxml.find('>', sp) : std::string::npos;
                    if (sp != std::string::npos && gt != std::string::npos) {
                        std::string_view tag_sv(sxml.data() + sp, gt - sp + 1U);
                        const bool has_sw = (tag_sv.find(" width=") != std::string_view::npos) ||
                                            (tag_sv.find(" width =") != std::string_view::npos);
                        const bool has_sh = (tag_sv.find(" height=") != std::string_view::npos) ||
                                            (tag_sv.find(" height =") != std::string_view::npos);
                        const bool has_svb = (tag_sv.find("viewbox=") != std::string_view::npos) ||
                                             (tag_sv.find("viewBox=") != std::string_view::npos);
                        if (!has_svb && (!has_sw || !has_sh)) {
                            std::string ins;
                            char buf[64]{};
                            if (!has_sw) {
                                std::snprintf(buf, sizeof(buf), " width=\"%g\"", attr_dw);
                                ins.append(buf);
                            }
                            if (!has_sh) {
                                std::snprintf(buf, sizeof(buf), " height=\"%g\"", attr_dh);
                                ins.append(buf);
                            }
                            const bool sc = (gt > sp && sxml[gt - 1U] == '/');
                            sxml.insert(sc ? (gt - 1U) : gt, ins);
                            sized_svg.assign(sxml.begin(), sxml.end());
                        }
                    }
                }
                dst_st = decode_svg_vector(sized_svg.data(), sized_svg.size(), iw, ih, irgba);
            }
#ifdef GRAVITY_HAVE_CODEC_PNG
            else if (meta.find("image/png") != std::string::npos ||
                     looks_like_png(raw_bytes.data(), raw_bytes.size())) {
                DecodedImageFrame df;
                dst_st = decode_png_frame(raw_bytes.data(), raw_bytes.size(), 0U, df);
                if (dst_st == GRAVITY_OK) { iw = df.width; ih = df.height; irgba = std::move(df.rgba); }
            }
#endif
            if (dst_st != GRAVITY_OK || iw == 0U || ih == 0U || irgba.empty()) continue;
            const float ix = (node.tag_lower == "feimage")
                                 ? 0.0F
                                 : parse_svg_length(dom.attr_str(it.node, "x"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
            const float iy = (node.tag_lower == "feimage")
                                 ? 0.0F
                                 : parse_svg_length(dom.attr_str(it.node, "y"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
            const bool has_img_w = it.has_uw || (dom.find_attr(it.node, "width") != nullptr && !trim_ws(dom.attr_str(it.node, "width")).empty());
            const bool has_img_h = it.has_uh || (dom.find_attr(it.node, "height") != nullptr && !trim_ws(dom.attr_str(it.node, "height")).empty());
            float dw = it.has_uw ? it.uw : parse_svg_length(dom.attr_str(it.node, "width"), it.rw, it.rh, st.font_size, LenAxis::X, static_cast<float>(iw));
            float dh = it.has_uh ? it.uh : parse_svg_length(dom.attr_str(it.node, "height"), it.rw, it.rh, st.font_size, LenAxis::Y, static_cast<float>(ih));
            if (has_img_w && !has_img_h && iw > 0U && ih > 0U) {
                dh = dw * (static_cast<float>(ih) / static_cast<float>(iw));
            } else if (!has_img_w && has_img_h && iw > 0U && ih > 0U) {
                dw = dh * (static_cast<float>(iw) / static_cast<float>(ih));
            }
            if (dw <= 0.0F || dh <= 0.0F) continue;
            Mat2D img_to_dev = mul(ctm, compute_viewbox_matrix(ix, iy, dw, dh, 0.0F, 0.0F,
                                                               static_cast<float>(iw), static_cast<float>(ih),
                                                               dom.attr_str(it.node, "preserveaspectratio")));
            Mat2D dev_to_img;
            Mat2D dev_to_user;
            if (!img_to_dev.invert(dev_to_img) || !ctm.invert(dev_to_user)) continue;
            const Pt box_c[4] = {
                ctm.apply(Pt{ix, iy}),
                ctm.apply(Pt{ix + dw, iy}),
                ctm.apply(Pt{ix + dw, iy + dh}),
                ctm.apply(Pt{ix, iy + dh}),
            };
            const int x0 = std::max(0, static_cast<int>(std::floor(std::min({box_c[0].x, box_c[1].x, box_c[2].x, box_c[3].x}))));
            const int y0 = std::max(0, static_cast<int>(std::floor(std::min({box_c[0].y, box_c[1].y, box_c[2].y, box_c[3].y}))));
            const int x1 = std::min(static_cast<int>(w), static_cast<int>(std::ceil(std::max({box_c[0].x, box_c[1].x, box_c[2].x, box_c[3].x}))));
            const int y1 = std::min(static_cast<int>(h), static_cast<int>(std::ceil(std::max({box_c[0].y, box_c[1].y, box_c[2].y, box_c[3].y}))));
            for (int py = y0; py < y1; ++py) {
                for (int px = x0; px < x1; ++px) {
                    const Pt dp{static_cast<float>(px) + kHalf, static_cast<float>(py) + kHalf};
                    const Pt up = dev_to_user.apply(dp);
                    if (up.x < ix || up.y < iy || up.x >= ix + dw || up.y >= iy + dh) continue;
                    const Pt sp = dev_to_img.apply(dp);
                    if (sp.x < 0.0F || sp.y < 0.0F || sp.x >= static_cast<float>(iw) || sp.y >= static_cast<float>(ih)) continue;
                    const uint32_t sx = std::min(iw - 1U, static_cast<uint32_t>(std::floor(sp.x)));
                    const uint32_t sy = std::min(ih - 1U, static_cast<uint32_t>(std::floor(sp.y)));
                    const size_t so = (static_cast<size_t>(sy) * iw + static_cast<size_t>(sx)) * kRgbaStride;
                    if (irgba[so + 3U] == 0U) continue;
                    float cov = 1.0F;
                    const size_t pix = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                    if (eff_clip != nullptr) cov *= static_cast<float>((*eff_clip)[pix]) / kChannelMaxF;
                    if (cov > 0.0F) {
                        blend_rgba_over(&rgba[pix * kRgbaStride],
                                        GravityCssColor{irgba[so], irgba[so + 1U], irgba[so + 2U], irgba[so + 3U]},
                                        cov);
                    }
                }
            }
            continue;
        }
        if (node.tag_lower == "g" || node.tag_lower == "a" || node.tag_lower == "svg" ||
                node.tag_lower == "symbol" || node.tag_lower == "switch") {
                if (dom.find_attr(it.node, "requiredextensions") != nullptr &&
                    trim_ws(dom.attr_str(it.node, "requiredextensions")).empty()) {
                    continue;
                }
                float child_rw = it.rw;
                float child_rh = it.rh;
                if (node.tag_lower == "svg" || node.tag_lower == "symbol") {
                    const float nx = parse_svg_length(dom.attr_str(it.node, "x"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                    const float ny = parse_svg_length(dom.attr_str(it.node, "y"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                    const float nw = it.has_uw ? it.uw : parse_svg_length(dom.attr_str(it.node, "width"), it.rw, it.rh, st.font_size, LenAxis::X, it.rw);
                    const float nh = it.has_uh ? it.uh : parse_svg_length(dom.attr_str(it.node, "height"), it.rw, it.rh, st.font_size, LenAxis::Y, it.rh);
                    const std::string ov_raw = get_styled_or_attr(dom, it.node, props, "overflow");
                    const std::string_view ov_s = trim_ws(ov_raw);
                    const bool do_clip = !eq_ci(ov_s, "visible") && (nw > 0.0F && nh > 0.0F) && clip_depth < kMaxClipDepth;
                    if (do_clip) {
                        Subpath clip_r;
                        clip_r.pts = {{nx, ny}, {nx + nw, ny}, {nx + nw, ny + nh}, {nx, ny + nh}};
                        clip_r.closed = true;
                        std::vector<Edge> c_edges;
                        build_edges_transformed({clip_r}, ctm, c_edges);
                        std::vector<uint8_t> r_mask(static_cast<size_t>(w) * h, 0U);
                        scanline_fill_edges(w, h, c_edges, FillRule::NonZero, [&](int px, int py, float cov) {
                            const size_t idx = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                            r_mask[idx] = static_cast<uint8_t>(std::clamp(
                                std::lround(cov * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                        });
                        intersect_mask(r_mask);
                    }
                    const std::string vb_s = dom.attr_str(it.node, "viewbox");
                    float vbx = 0.0F, vby = 0.0F, vbw = 0.0F, vbh = 0.0F;
                    if (!vb_s.empty() && parse_viewbox(vb_s, vbx, vby, vbw, vbh)) {
                        if (vbw <= 0.0F || vbh <= 0.0F) continue;
                        ctm = mul(ctm, compute_viewbox_matrix(nx, ny, nw, nh, vbx, vby, vbw, vbh,
                                                              dom.attr_str(it.node, "preserveaspectratio")));
                        child_rw = vbw;
                        child_rh = vbh;
                    } else {
                        if (nx != 0.0F || ny != 0.0F) ctm = mul(ctm, Mat2D::translate(nx, ny));
                        child_rw = nw;
                        child_rh = nh;
                    }
                    if (nw <= 0.0F || nh <= 0.0F) continue;
                }
                if (node.tag_lower == "switch") {
                    for (const int ch : node.children) {
                        const SvgNode& cn = dom.nodes[static_cast<size_t>(ch)];
                        if (dom.find_attr(ch, "requiredextensions") != nullptr) {
                            continue;
                        }
                        if (cn.tag_lower == "foreignobject") continue;
                        if (eff_clip != active_clip) {
                            render_subtree_flat(ch, rgba, ctm, st, child_rw, child_rh, eff_clip,
                                                it.udepth, clip_depth + 1U, layer_depth,
                                                false, 0.0F, false, 0.0F, false, it.shadow_stop);
                        } else {
                            stack.push_back(WorkItem{ch, ctm, st, child_rw, child_rh, it.udepth, false,
                                                     false, 0.0F, false, 0.0F, it.shadow_stop});
                        }
                        break;
                    }
                    continue;
                }
                std::vector<std::pair<int, int>> ordered_kids;
                ordered_kids.reserve(node.children.size());
                bool any_zi = false;
                for (const int ch : node.children) {
                    const PropLookup cp = compute_node_props(dom, rules, ch);
                    int zi = 0;
                    const std::string zs = get_styled_or_attr(dom, ch, cp, "z-index");
                    if (!zs.empty() && !eq_ci(trim_ws(zs), "auto")) {
                        char* ep = nullptr;
                        const long zv = std::strtol(zs.c_str(), &ep, 10);
                        if (ep != zs.c_str()) { zi = static_cast<int>(zv); any_zi = true; }
                    }
                    ordered_kids.emplace_back(zi, ch);
                }
                if (any_zi) {
                    std::stable_sort(ordered_kids.begin(), ordered_kids.end(),
                                     [](const auto& a, const auto& b) { return a.first < b.first; });
                }
                if (eff_clip != active_clip) {
                    for (const auto& [zi, ch] : ordered_kids) {
                        (void)zi;
                        render_subtree_flat(ch, rgba, ctm, st, child_rw, child_rh, eff_clip,
                                            it.udepth, clip_depth + 1U, layer_depth,
                                            false, 0.0F, false, 0.0F, false, it.shadow_stop);
                    }
                    continue;
                }
                for (size_t k = ordered_kids.size(); k > 0U; --k) {
                    stack.push_back(WorkItem{ordered_kids[k - 1U].second, ctm, st, child_rw, child_rh, it.udepth, false,
                                             false, 0.0F, false, 0.0F, it.shadow_stop});
                }
                continue;
            }
            if (node.tag_lower == "use") {
                if (it.udepth >= kMaxUseDepth) continue;
                if (dom.find_attr(it.node, "requiredextensions") != nullptr &&
                    trim_ws(dom.attr_str(it.node, "requiredextensions")).empty()) {
                    continue;
                }
                std::string href = dom.attr_str(it.node, "href");
                if (href.empty()) href = dom.attr_str(it.node, "xlink:href");
                const int target = dom.find_id(extract_hash_ref(href));
                if (target < 0) continue;
                const float ux = parse_svg_length(dom.attr_str(it.node, "x"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                const float uy = parse_svg_length(dom.attr_str(it.node, "y"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                /* SVG 2 §5.6: only XML width/height attributes on <use> override referenced <svg>/<symbol>. */
                const std::string uw_s = dom.attr_str(it.node, "width");
                const std::string uh_s = dom.attr_str(it.node, "height");
                float uw_v = 0.0F, uh_v = 0.0F;
                const bool has_uw = !uw_s.empty() && parse_svg_length_ex(uw_s, it.rw, it.rh, st.font_size, LenAxis::X, uw_v) && uw_v >= 0.0F;
                const bool has_uh = !uh_s.empty() && parse_svg_length_ex(uh_s, it.rw, it.rh, st.font_size, LenAxis::Y, uh_v) && uh_v >= 0.0F;
                Mat2D uxf = mul(ctm, Mat2D::translate(ux, uy));
                propagate_context_paint(st, st);
                render_subtree_flat(target, rgba, uxf, st, it.rw, it.rh, eff_clip,
                                    it.udepth + 1U, next_cd, layer_depth, has_uw, uw_v, has_uh, uh_v, true);
                continue;
            }
            if (dom.find_attr(it.node, "requiredextensions") != nullptr &&
                trim_ws(dom.attr_str(it.node, "requiredextensions")).empty()) {
                continue;
            }
            if (dom.find_attr(it.node, "systemlanguage") != nullptr) {
                const std::string sl_raw = dom.attr_str(it.node, "systemlanguage");
                const std::string_view sl = trim_ws(sl_raw);
                if (!sl.empty() && !eq_ci(sl, "en") && !eq_ci(sl, "en-us") && sl.find("en") == std::string_view::npos) {
                    continue;
                }
            }
            if (!st.visible) continue;
            if (!build_shape_subpaths(it.node, props, st, it.rw, it.rh, st.font_size, subs)) continue;
            const RectF obb = compute_bbox(subs);

            auto do_fill = [&]() {
                GravityCssColor fill_col{};
                GradSampler fill_grad{};
                if (node.tag_lower != "line" &&
                    resolve_paint(st.fill, st.fill_opacity, obb, ctm, st, fill_col, fill_grad)) {
                    build_edges_transformed(subs, ctm, edges);
                    if (fill_grad.active) {
                        scanline_fill_edges(w, h, edges, st.fill_rule, [&](int px, int py, float cov) {
                            const size_t pix = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                            if (eff_clip != nullptr) cov *= static_cast<float>((*eff_clip)[pix]) / kChannelMaxF;
                            if (cov > 0.0F) {
                                const GravityCssColor gc = fill_grad.at(static_cast<float>(px) + kHalf,
                                                                        static_cast<float>(py) + kHalf);
                                blend_rgba_over(&rgba[pix * kRgbaStride], gc, cov, st.blend_mode);
                            }
                        });
                    } else {
                        scanline_fill_edges(w, h, edges, st.fill_rule, [&](int px, int py, float cov) {
                            const size_t pix = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                            if (eff_clip != nullptr) cov *= static_cast<float>((*eff_clip)[pix]) / kChannelMaxF;
                            if (cov > 0.0F) blend_rgba_over(&rgba[pix * kRgbaStride], fill_col, cov, st.blend_mode);
                        });
                    }
                }
            };

            auto do_stroke = [&]() {
                float path_len_attr = -1.0F;
                std::string pl_s = get_styled_or_attr_resolved(dom, it.node, props, st, "path-length");
                if (pl_s.empty()) pl_s = dom.attr_str(it.node, "pathlength");
                if (!pl_s.empty() && !eq_ci(trim_ws(pl_s), "none") && !eq_ci(trim_ws(pl_s), "auto")) {
                    float plv = 0.0F;
                    if (parse_svg_length_ex(pl_s, it.rw, it.rh, st.font_size, LenAxis::Diag, plv) && plv >= 0.0F) {
                        path_len_attr = plv;
                    }
                }
                GravityCssColor stroke_col{};
                GradSampler stroke_grad{};
                if (resolve_paint(st.stroke, st.stroke_opacity, obb, ctm, st, stroke_col, stroke_grad)) {
                    stroke_subpaths(rgba, w, h, eff_clip, subs, ctm, st, stroke_col, path_len_attr,
                                    stroke_grad.active ? &stroke_grad : nullptr);
                }
            };

            /* SVG 2 §11.7 Markers (marker-start, marker-mid, marker-end). */
            auto do_markers = [&]() {
            if ((!st.marker_start_id.empty() || !st.marker_mid_id.empty() || !st.marker_end_id.empty()) &&
                layer_depth < kMaxLayerDepth) {
                auto draw_marker = [&](const std::string& mid, Pt pos, float angle_rad, bool is_start) {
                    if (mid.empty()) return;
                    const int mnode = dom.find_id(mid);
                    if (mnode < 0 || dom.nodes[static_cast<size_t>(mnode)].tag_lower != "marker") return;
                    const float ref_x = parse_svg_length(dom.attr_str(mnode, "refx"), it.rw, it.rh, st.font_size, LenAxis::X, 0.0F);
                    const float ref_y = parse_svg_length(dom.attr_str(mnode, "refy"), it.rw, it.rh, st.font_size, LenAxis::Y, 0.0F);
                    const float mw = parse_svg_length(dom.attr_str(mnode, "markerwidth"), it.rw, it.rh, st.font_size, LenAxis::X, kDefaultMarkerSize);
                    const float mh = parse_svg_length(dom.attr_str(mnode, "markerheight"), it.rw, it.rh, st.font_size, LenAxis::Y, kDefaultMarkerSize);
                    const std::string mu_raw = dom.attr_str(mnode, "markerunits");
                    const bool by_sw = !eq_ci(trim_ws(mu_raw), "userSpaceOnUse");
                    float unit_s = by_sw ? std::max(kEps, st.stroke_width) : 1.0F;
                    if (by_sw && st.non_scaling_stroke) {
                        unit_s /= std::max(kEps, ctm.avg_scale());
                    }
                    float rot = 0.0F;
                    const std::string or_raw = dom.attr_str(mnode, "orient");
                    const std::string_view or_s = trim_ws(or_raw);
                    if (eq_ci(or_s, "auto")) {
                        rot = angle_rad;
                    } else if (eq_ci(or_s, "auto-start-reverse")) {
                        rot = is_start ? (angle_rad + kPi) : angle_rad;
                    } else if (!or_s.empty()) {
                        size_t oi = 0U;
                        bool ook = false;
                        rot = parse_angle_rad(or_s, oi, ook);
                    }
                    Mat2D mxf = mul(ctm, mul(Mat2D::translate(pos.x, pos.y),
                                             mul(Mat2D::rotate_rad(rot), Mat2D::scale(unit_s, unit_s))));
                    const std::string mvb = dom.attr_str(mnode, "viewbox");
                    float vbx = 0.0F, vby = 0.0F, vbw = 0.0F, vbh = 0.0F;
                    if (!mvb.empty() && parse_viewbox(mvb, vbx, vby, vbw, vbh)) {
                        if (vbw <= 0.0F || vbh <= 0.0F) return;
                        mxf = mul(mxf, compute_viewbox_matrix(0.0F, 0.0F, mw, mh, vbx, vby, vbw, vbh,
                                                              dom.attr_str(mnode, "preserveaspectratio")));
                    }
                    mxf = mul(mxf, Mat2D::translate(-ref_x, -ref_y));
                    PaintState m_st;
                    /* SVG 2 §11.7.1: markers inherit from their own DOM ancestors + <marker> itself. */
                    std::vector<int> ancestors;
                    for (int anc = mnode; anc >= 0 && ancestors.size() < kMaxXmlDepth;
                         anc = dom.nodes[static_cast<size_t>(anc)].parent) {
                        ancestors.push_back(anc);
                    }
                    for (size_t ai = ancestors.size(); ai > 0U; --ai) {
                        const int anc = ancestors[ai - 1U];
                        const PropLookup ap = compute_node_props(dom, rules, anc);
                        float dummy_op = 1.0F;
                        bool dummy_none = false;
                        m_st = derive_state(dom, anc, ap, m_st, mw, mh, dummy_op, dummy_none);
                    }
                    propagate_context_paint(st, m_st);
                    const PropLookup mp = compute_node_props(dom, rules, mnode);
                    const std::string mov_raw = get_styled_or_attr(dom, mnode, mp, "overflow");
                    const bool m_clip = !eq_ci(trim_ws(mov_raw), "visible") && mw > 0.0F && mh > 0.0F && clip_depth < kMaxClipDepth;
                    std::vector<uint8_t> m_clip_mask;
                    const std::vector<uint8_t>* eff_m_clip = eff_clip;
                    if (m_clip) {
                        const std::string mvb_s = dom.attr_str(mnode, "viewbox");
                        float cx0 = 0.0F, cy0 = 0.0F, cw0 = mw, ch0 = mh;
                        if (!mvb_s.empty() && parse_viewbox(mvb_s, cx0, cy0, cw0, ch0) && cw0 > 0.0F && ch0 > 0.0F) {
                            /* Clip to marker viewport in viewBox coordinates. */
                        } else {
                            cx0 = 0.0F; cy0 = 0.0F; cw0 = mw; ch0 = mh;
                        }
                        Subpath mr;
                        mr.pts = {{cx0, cy0}, {cx0 + cw0, cy0}, {cx0 + cw0, cy0 + ch0}, {cx0, cy0 + ch0}};
                        mr.closed = true;
                        std::vector<Edge> me;
                        build_edges_transformed({mr}, mxf, me);
                        m_clip_mask.assign(static_cast<size_t>(w) * h, 0U);
                        scanline_fill_edges(w, h, me, FillRule::NonZero, [&](int px, int py, float cov) {
                            const size_t idx = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                            m_clip_mask[idx] = static_cast<uint8_t>(std::clamp(
                                std::lround(cov * kChannelMaxF), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                        });
                        if (eff_clip != nullptr) {
                            for (size_t k = 0U; k < m_clip_mask.size(); ++k) {
                                m_clip_mask[k] = static_cast<uint8_t>(
                                    (static_cast<uint32_t>(m_clip_mask[k]) * (*eff_clip)[k]) /
                                    static_cast<uint32_t>(GRAVITY_CSS_CHANNEL_MAX));
                            }
                        }
                        eff_m_clip = &m_clip_mask;
                    }
                    for (const int ch : dom.nodes[static_cast<size_t>(mnode)].children) {
                        render_subtree_flat(ch, rgba, mxf, m_st, mw, mh, eff_m_clip,
                                            it.udepth + 1U, m_clip ? clip_depth + 1U : next_cd,
                                            layer_depth + 1U);
                    }
                };
                for (size_t si = 0U; si < subs.size(); ++si) {
                    const Subpath& sp = subs[si];
                    const bool is_first_sub = (si == 0U);
                    const bool is_last_sub = (si + 1U == subs.size());
                    if (!sp.vertices.empty()) {
                        const size_t nv = sp.vertices.size();
                        for (size_t vi = 0U; vi < nv; ++vi) {
                            const MarkerVertex& v = sp.vertices[vi];
                            float ang = 0.0F;
                            const float in_a = v.has_in ? std::atan2(v.in_dy, v.in_dx) : 0.0F;
                            const float out_a = v.has_out ? std::atan2(v.out_dy, v.out_dx) : in_a;
                            if (v.has_in && v.has_out) {
                                const float bx = std::cos(in_a) + std::cos(out_a);
                                const float by = std::sin(in_a) + std::sin(out_a);
                                ang = (std::hypot(bx, by) > kEps) ? std::atan2(by, bx) : (in_a - kHalfPi);
                            } else if (v.has_out) {
                                ang = out_a;
                            } else if (v.has_in) {
                                ang = in_a;
                            }
                            if (is_first_sub && vi == 0U) draw_marker(st.marker_start_id, v.pt, ang, true);
                            else if (is_last_sub && vi + 1U == nv) draw_marker(st.marker_end_id, v.pt, ang, false);
                            else draw_marker(st.marker_mid_id, v.pt, ang, false);
                        }
                        continue;
                    }
                    const size_t n = sp.pts.size();
                    if (n < 2U) continue;
                    const size_t vcount = sp.closed ? (n + 1U) : n;
                    for (size_t vi = 0U; vi < vcount; ++vi) {
                        const Pt p = sp.pts[vi % n];
                        float ang = 0.0F;
                        const bool has_in = (vi > 0U) || sp.closed;
                        const bool has_out = (vi + 1U < vcount) || sp.closed;
                        const Pt p_prev = sp.pts[(vi + n - 1U) % n];
                        const Pt p_next = sp.pts[(vi + 1U) % n];
                        const float in_a = has_in ? std::atan2(p.y - p_prev.y, p.x - p_prev.x) : 0.0F;
                        const float out_a = has_out ? std::atan2(p_next.y - p.y, p_next.x - p.x) : in_a;
                        if (has_in && has_out) {
                            const float bx = std::cos(in_a) + std::cos(out_a);
                            const float by = std::sin(in_a) + std::sin(out_a);
                            ang = (std::hypot(bx, by) > kEps) ? std::atan2(by, bx) : (in_a - kHalfPi);
                        } else if (has_out) {
                            ang = out_a;
                        } else {
                            ang = in_a;
                        }
                        if (is_first_sub && vi == 0U) draw_marker(st.marker_start_id, p, ang, true);
                        else if (is_last_sub && vi + 1U == vcount) draw_marker(st.marker_end_id, p, ang, false);
                        else draw_marker(st.marker_mid_id, p, ang, false);
                    }
                }
            }
            };
            for (const uint8_t slot : st.paint_order) {
                if (slot == 0U) do_fill();
                else if (slot == 1U) do_stroke();
                else do_markers();
            }
            /* CSS UI 4: outline + outline-offset on SVG shapes. */
            if (obb.valid) {
                const std::string ol_raw = get_styled_or_attr_resolved(dom, it.node, props, st, "outline");
                float ol_w = 0.0F;
                bool ol_solid = false;
                GravityCssColor ol_col = st.current_color;
                if (!ol_raw.empty() && !eq_ci(trim_ws(ol_raw), "none")) {
                    std::string_view rem = trim_ws(ol_raw);
                    while (!rem.empty()) {
                        while (!rem.empty() && is_ws(rem.front())) rem.remove_prefix(1U);
                        if (rem.empty()) break;
                        size_t sp = 0U;
                        int pd = 0;
                        while (sp < rem.size()) {
                            if (rem[sp] == '(') ++pd;
                            else if (rem[sp] == ')' && pd > 0) --pd;
                            else if (pd == 0 && is_ws(rem[sp])) break;
                            ++sp;
                        }
                        const std::string_view tok = rem.substr(0U, sp);
                        rem.remove_prefix(sp);
                        if (eq_ci(tok, "solid")) {
                            ol_solid = true;
                        } else if (eq_ci(tok, "none") || eq_ci(tok, "hidden")) {
                            ol_solid = false;
                            ol_w = 0.0F;
                            break;
                        } else {
                            float lv = 0.0F;
                            GravityCssColor tc{};
                            if (parse_svg_length_ex(tok, it.rw, it.rh, st.font_size, LenAxis::Diag, lv) && lv >= 0.0F) {
                                ol_w = lv;
                            } else if (parse_color_token(tok, st, tc)) {
                                ol_col = tc;
                            }
                        }
                    }
                }
                const std::string olw_s = get_styled_or_attr_resolved(dom, it.node, props, st, "outline-width");
                if (!olw_s.empty()) {
                    float lv = 0.0F;
                    if (parse_svg_length_ex(olw_s, it.rw, it.rh, st.font_size, LenAxis::Diag, lv) && lv >= 0.0F) {
                        ol_w = lv;
                    }
                }
                const std::string ols_s = get_styled_or_attr(dom, it.node, props, "outline-style");
                if (!ols_s.empty()) {
                    ol_solid = eq_ci(trim_ws(ols_s), "solid");
                }
                const std::string olc_s = get_styled_or_attr_resolved(dom, it.node, props, st, "outline-color");
                if (!olc_s.empty()) {
                    GravityCssColor tc{};
                    if (parse_color_token(olc_s, st, tc)) ol_col = tc;
                }
                if (ol_solid && ol_w > kEps && ol_col.a > 0U) {
                    const float ol_off = parse_svg_length(
                        get_styled_or_attr_resolved(dom, it.node, props, st, "outline-offset"),
                        it.rw, it.rh, st.font_size, LenAxis::Diag, 0.0F);
                    const float pad = ol_off + ol_w * kHalf;
                    Subpath ol_sp;
                    ol_sp.closed = true;
                    ol_sp.pts = {
                        Pt{obb.x - pad, obb.y - pad},
                        Pt{obb.x + obb.w + pad, obb.y - pad},
                        Pt{obb.x + obb.w + pad, obb.y + obb.h + pad},
                        Pt{obb.x - pad, obb.y + obb.h + pad}
                    };
                    PaintState ol_st = st;
                    ol_st.stroke_width = ol_w;
                    ol_st.stroke_dasharray.clear();
                    ol_st.line_join = LineJoin::Miter;
                    stroke_subpaths(rgba, w, h, eff_clip, {ol_sp}, ctm, ol_st, ol_col, -1.0F, nullptr);
                }
            }
        }
    }

    void render_node_body(int node_idx,
                          const PropLookup& /*props*/,
                          std::vector<uint8_t>& rgba,
                          const Mat2D& ctm,
                          const PaintState& st,
                          float rw,
                          float rh,
                          const std::vector<uint8_t>* eff_clip,
                          size_t udepth,
                          size_t clip_depth,
                          size_t layer_depth) {
        const SvgNode& node = dom.nodes[static_cast<size_t>(node_idx)];
        if (node.tag_lower == "g" || node.tag_lower == "a" || node.tag_lower == "svg" ||
            node.tag_lower == "symbol" || node.tag_lower == "switch") {
            Mat2D c_ctm = ctm;
            float crw = rw, crh = rh;
            if (node.tag_lower == "svg" || node.tag_lower == "symbol") {
                const float nx = parse_svg_length(dom.attr_str(node_idx, "x"), rw, rh, st.font_size, LenAxis::X, 0.0F);
                const float ny = parse_svg_length(dom.attr_str(node_idx, "y"), rw, rh, st.font_size, LenAxis::Y, 0.0F);
                const float nw = parse_svg_length(dom.attr_str(node_idx, "width"), rw, rh, st.font_size, LenAxis::X, rw);
                const float nh = parse_svg_length(dom.attr_str(node_idx, "height"), rw, rh, st.font_size, LenAxis::Y, rh);
                const std::string vb_s = dom.attr_str(node_idx, "viewbox");
                float vbx = 0.0F, vby = 0.0F, vbw = 0.0F, vbh = 0.0F;
                if (!vb_s.empty() && parse_viewbox(vb_s, vbx, vby, vbw, vbh)) {
                    if (vbw <= 0.0F || vbh <= 0.0F) return;
                    c_ctm = mul(c_ctm, compute_viewbox_matrix(nx, ny, nw, nh, vbx, vby, vbw, vbh,
                                                              dom.attr_str(node_idx, "preserveaspectratio")));
                    crw = vbw;
                    crh = vbh;
                }
                if (nw <= 0.0F || nh <= 0.0F) return;
            }
            for (const int ch : node.children) {
                render_subtree_flat(ch, rgba, c_ctm, st, crw, crh, eff_clip, udepth, clip_depth, layer_depth);
            }
            return;
        }
        if (node.tag_lower == "use") {
            if (udepth >= kMaxUseDepth) return;
            std::string href = dom.attr_str(node_idx, "href");
            if (href.empty()) href = dom.attr_str(node_idx, "xlink:href");
            const int target = dom.find_id(extract_hash_ref(href));
            if (target < 0) return;
            const float ux = parse_svg_length(dom.attr_str(node_idx, "x"), rw, rh, st.font_size, LenAxis::X, 0.0F);
            const float uy = parse_svg_length(dom.attr_str(node_idx, "y"), rw, rh, st.font_size, LenAxis::Y, 0.0F);
            render_subtree_flat(target, rgba, mul(ctm, Mat2D::translate(ux, uy)), st, rw, rh, eff_clip,
                                udepth + 1U, clip_depth, layer_depth);
            return;
        }
        if (!st.visible) return;
        const PropLookup local_props = compute_node_props(dom, rules, node_idx);
        std::vector<Subpath> subs;
        if (!build_shape_subpaths(node_idx, local_props, st, rw, rh, st.font_size, subs)) return;
        const RectF obb = compute_bbox(subs);
        std::vector<Edge> edges;
        GravityCssColor fill_col{};
        GradSampler fill_grad{};
        if (node.tag_lower != "line" &&
            resolve_paint(st.fill, st.fill_opacity, obb, ctm, st, fill_col, fill_grad)) {
            build_edges_transformed(subs, ctm, edges);
            scanline_fill_edges(w, h, edges, st.fill_rule, [&](int px, int py, float cov) {
                const size_t pix = static_cast<size_t>(py) * w + static_cast<size_t>(px);
                if (eff_clip != nullptr) cov *= static_cast<float>((*eff_clip)[pix]) / kChannelMaxF;
                if (cov <= 0.0F) return;
                const GravityCssColor c = fill_grad.active
                                              ? fill_grad.at(static_cast<float>(px) + kHalf,
                                                             static_cast<float>(py) + kHalf)
                                              : fill_col;
                blend_rgba_over(&rgba[pix * kRgbaStride], c, cov);
            });
        }
        GravityCssColor stroke_col{};
        GradSampler stroke_grad{};
        if (resolve_paint(st.stroke, st.stroke_opacity, obb, ctm, st, stroke_col, stroke_grad)) {
            stroke_subpaths(rgba, w, h, eff_clip, subs, ctm, st, stroke_col);
        }
    }
};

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

    SvgDom dom;
    if (!parse_svg_dom(src, dom) || dom.root_svg < 0) return GRAVITY_ERR_SYNTAX;

    const std::string w_attr = dom.attr_str(dom.root_svg, "width");
    const std::string h_attr = dom.attr_str(dom.root_svg, "height");
    const std::string vb_attr = dom.attr_str(dom.root_svg, "viewbox");

    float ew = 0.0F, eh = 0.0F;
    const bool has_w = !w_attr.empty() && w_attr.find('%') == std::string::npos &&
                       parse_svg_length_ex(w_attr, 0.0F, 0.0F, kDefaultFontSizePx, LenAxis::X, ew) &&
                       ew > 0.0F;
    const bool has_h = !h_attr.empty() && h_attr.find('%') == std::string::npos &&
                       parse_svg_length_ex(h_attr, 0.0F, 0.0F, kDefaultFontSizePx, LenAxis::Y, eh) &&
                       eh > 0.0F;

    float vb_x = 0.0F, vb_y = 0.0F, vb_w = 0.0F, vb_h = 0.0F;
    const bool has_vb = !vb_attr.empty() && parse_viewbox(vb_attr, vb_x, vb_y, vb_w, vb_h) &&
                        vb_w > 0.0F && vb_h > 0.0F;

    uint32_t canvas_w = kDefaultSvgWidth;
    uint32_t canvas_h = kDefaultSvgHeight;
    if (has_w && has_h) {
        canvas_w = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(ew)), 1U,
                                        static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
        canvas_h = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(eh)), 1U,
                                        static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
    } else if (has_vb) {
        float tw = has_w ? ew : (has_h ? (eh * (vb_w / vb_h)) : vb_w);
        float th = has_h ? eh : (has_w ? (ew * (vb_h / vb_w)) : vb_h);
        if (!has_w && !has_h && (tw > kMaxSvgViewBoxDim || th > kMaxSvgViewBoxDim)) {
            const float down = kMaxSvgViewBoxDim / std::max(tw, th);
            tw = std::max(1.0F, tw * down);
            th = std::max(1.0F, th * down);
        }
        canvas_w = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(tw)), 1U,
                                        static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
        canvas_h = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(th)), 1U,
                                        static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
    } else if (has_w) {
        canvas_w = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(ew)), 1U,
                                        static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
    } else if (has_h) {
        canvas_h = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(eh)), 1U,
                                        static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM));
    }

    size_t total_px = 0U;
    size_t byte_len = 0U;
    if (!gravity_checked_mul_size(canvas_w, canvas_h, &total_px) ||
        total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(total_px, kRgbaStride, &byte_len)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }

    out_w = canvas_w;
    out_h = canvas_h;
    out_rgba.assign(byte_len, 0U);

    /* Explicit zero-area viewBox disables rendering per SVG 2 §8.2. */
    if (!vb_attr.empty()) {
        float vx = 0.0F, vy = 0.0F, vw = 0.0F, vh = 0.0F;
        if (parse_viewbox(vb_attr, vx, vy, vw, vh) && (vw <= 0.0F || vh <= 0.0F)) {
            return GRAVITY_OK;
        }
    }

    const std::vector<CssRule> rules =
        dom.style_css.empty() ? std::vector<CssRule>{} : parse_style_sheet(dom.style_css);
    RenderContext ctx{dom, rules, canvas_w, canvas_h, 0U};

    PaintState root_state;
    const PropLookup root_props = compute_node_props(dom, rules, dom.root_svg);
    float root_op = 1.0F;
    bool root_none = false;
    root_state = derive_state(dom, dom.root_svg, root_props, root_state,
                              static_cast<float>(canvas_w), static_cast<float>(canvas_h),
                              root_op, root_none);
    if (root_none || root_op <= kEps) return GRAVITY_OK;

    Mat2D root_ctm = Mat2D::identity();
    if (dom.find_attr(dom.root_svg, "data-gravity-outer") == nullptr) {
        const std::string root_xf = get_styled_or_attr(dom, dom.root_svg, root_props, "transform");
        if (!root_xf.empty()) root_ctm = mul(root_ctm, parse_transform_list(root_xf));
    }

    float root_rw = static_cast<float>(canvas_w);
    float root_rh = static_cast<float>(canvas_h);
    if (has_vb) {
        root_ctm = mul(root_ctm,
                       compute_viewbox_matrix(0.0F, 0.0F,
                                              static_cast<float>(canvas_w),
                                              static_cast<float>(canvas_h),
                                              vb_x, vb_y, vb_w, vb_h,
                                              dom.attr_str(dom.root_svg, "preserveaspectratio")));
        root_rw = vb_w;
        root_rh = vb_h;
    }

    const SvgNode& root_node = dom.nodes[static_cast<size_t>(dom.root_svg)];
    std::vector<std::pair<int, int>> root_kids;
    root_kids.reserve(root_node.children.size());
    bool any_root_zi = false;
    for (const int ch : root_node.children) {
        const PropLookup cp = compute_node_props(dom, rules, ch);
        int zi = 0;
        const std::string zs = get_styled_or_attr(dom, ch, cp, "z-index");
        if (!zs.empty() && !eq_ci(trim_ws(zs), "auto")) {
            char* ep = nullptr;
            const long zv = std::strtol(zs.c_str(), &ep, 10);
            if (ep != zs.c_str()) { zi = static_cast<int>(zv); any_root_zi = true; }
        }
        root_kids.emplace_back(zi, ch);
    }
    if (any_root_zi) {
        std::stable_sort(root_kids.begin(), root_kids.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    for (const auto& [zi, ch] : root_kids) {
        (void)zi;
        ctx.render_subtree_flat(ch, out_rgba, root_ctm, root_state, root_rw, root_rh,
                                nullptr, 0U, 0U, 0U);
    }
    return GRAVITY_OK;
}

} /* namespace gravity::codecs_internal */
