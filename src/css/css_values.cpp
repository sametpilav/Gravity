#include "css_color.hpp"
#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string_view>

namespace gravity::css_internal {
namespace {

constexpr uint8_t kNibbleMult = 17U;
constexpr size_t kHexLenShortRgb = 3U;
constexpr size_t kHexLenShortRgba = 4U;
constexpr size_t kHexLenLongRgb = 6U;
constexpr size_t kHexLenLongRgba = 8U;
constexpr double kPercentDivisor = 100.0;
constexpr double kHueSectorDeg = 60.0;
constexpr double kHueCircleDeg = 360.0;
constexpr double kHalfCircleDeg = 180.0;
constexpr double kPiConst = 3.14159265358979323846;
constexpr double kZeroEpsilon = 1e-12;
constexpr double kSrgbGammaCutoff = 0.0031308;
constexpr double kSrgbLinearScale = 12.92;
constexpr double kSrgbEncodeScale = 1.055;
constexpr double kSrgbEncodeOffset = 0.055;
constexpr double kSrgbEncodeExp = 1.0 / 2.4;
constexpr double kSrgbDecodeCutoff = 0.04045;
constexpr double kSrgbDecodeDiv = 12.92;
constexpr double kSrgbDecodeExp = 2.4;
constexpr double kOklabPercentChromaRef = 0.4;
constexpr double kDefaultGradientAngleDeg = 180.0;
/* CSS Images 3 §3.2 & WHATWG Compat §3.1.1: cardinal/diagonal linear-gradient bearings */
constexpr double kGradAngleTopDeg = 0.0;
constexpr double kGradAngleTopRightDeg = 45.0;
constexpr double kGradAngleRightDeg = 90.0;
constexpr double kGradAngleBottomRightDeg = 135.0;
constexpr double kGradAngleBottomDeg = 180.0;
constexpr double kGradAngleBottomLeftDeg = 225.0;
constexpr double kGradAngleLeftDeg = 270.0;
constexpr double kGradAngleTopLeftDeg = 315.0;
constexpr double kWebkitGradPolarOriginDeg = 90.0;
/* CSS Anchor Positioning 1 §4.1: percentage anchor reference midpoint and tolerance */
constexpr double kAnchorMidPct = 50.0;
constexpr double kAnchorMidPctEps = 1e-3;
constexpr float kAnchorCenterRatio = 0.5F;
constexpr float kTransformIdentity = 1.0F;
constexpr int kMaxCalcRecursion = 64;

struct NamedColorEntry {
    std::string_view name;
    GravityCssColor color;
};

/* Sorted lexicographically: all 148 CSS Color Module Level 4 named colors + transparent */
constexpr std::array<NamedColorEntry, 149> kNamedColors = {{
    {"aliceblue", {240, 248, 255, 255}},
    {"antiquewhite", {250, 235, 215, 255}},
    {"aqua", {0, 255, 255, 255}},
    {"aquamarine", {127, 255, 212, 255}},
    {"azure", {240, 255, 255, 255}},
    {"beige", {245, 245, 220, 255}},
    {"bisque", {255, 228, 196, 255}},
    {"black", {0, 0, 0, 255}},
    {"blanchedalmond", {255, 235, 205, 255}},
    {"blue", {0, 0, 255, 255}},
    {"blueviolet", {138, 43, 226, 255}},
    {"brown", {165, 42, 42, 255}},
    {"burlywood", {222, 184, 135, 255}},
    {"cadetblue", {95, 158, 160, 255}},
    {"chartreuse", {127, 255, 0, 255}},
    {"chocolate", {210, 105, 30, 255}},
    {"coral", {255, 127, 80, 255}},
    {"cornflowerblue", {100, 149, 237, 255}},
    {"cornsilk", {255, 248, 220, 255}},
    {"crimson", {220, 20, 60, 255}},
    {"cyan", {0, 255, 255, 255}},
    {"darkblue", {0, 0, 139, 255}},
    {"darkcyan", {0, 139, 139, 255}},
    {"darkgoldenrod", {184, 134, 11, 255}},
    {"darkgray", {169, 169, 169, 255}},
    {"darkgreen", {0, 100, 0, 255}},
    {"darkgrey", {169, 169, 169, 255}},
    {"darkkhaki", {189, 183, 107, 255}},
    {"darkmagenta", {139, 0, 139, 255}},
    {"darkolivegreen", {85, 107, 47, 255}},
    {"darkorange", {255, 140, 0, 255}},
    {"darkorchid", {153, 50, 204, 255}},
    {"darkred", {139, 0, 0, 255}},
    {"darksalmon", {233, 150, 122, 255}},
    {"darkseagreen", {143, 188, 143, 255}},
    {"darkslateblue", {72, 61, 139, 255}},
    {"darkslategray", {47, 79, 79, 255}},
    {"darkslategrey", {47, 79, 79, 255}},
    {"darkturquoise", {0, 206, 209, 255}},
    {"darkviolet", {148, 0, 211, 255}},
    {"deeppink", {255, 20, 147, 255}},
    {"deepskyblue", {0, 191, 255, 255}},
    {"dimgray", {105, 105, 105, 255}},
    {"dimgrey", {105, 105, 105, 255}},
    {"dodgerblue", {30, 144, 255, 255}},
    {"firebrick", {178, 34, 34, 255}},
    {"floralwhite", {255, 250, 240, 255}},
    {"forestgreen", {34, 139, 34, 255}},
    {"fuchsia", {255, 0, 255, 255}},
    {"gainsboro", {220, 220, 220, 255}},
    {"ghostwhite", {248, 248, 255, 255}},
    {"gold", {255, 215, 0, 255}},
    {"goldenrod", {218, 165, 32, 255}},
    {"gray", {128, 128, 128, 255}},
    {"green", {0, 128, 0, 255}},
    {"greenyellow", {173, 255, 47, 255}},
    {"grey", {128, 128, 128, 255}},
    {"honeydew", {240, 255, 240, 255}},
    {"hotpink", {255, 105, 180, 255}},
    {"indianred", {205, 92, 92, 255}},
    {"indigo", {75, 0, 130, 255}},
    {"ivory", {255, 255, 240, 255}},
    {"khaki", {240, 230, 140, 255}},
    {"lavender", {230, 230, 250, 255}},
    {"lavenderblush", {255, 240, 245, 255}},
    {"lawngreen", {124, 252, 0, 255}},
    {"lemonchiffon", {255, 250, 205, 255}},
    {"lightblue", {173, 216, 230, 255}},
    {"lightcoral", {240, 128, 128, 255}},
    {"lightcyan", {224, 255, 255, 255}},
    {"lightgoldenrodyellow", {250, 250, 210, 255}},
    {"lightgray", {211, 211, 211, 255}},
    {"lightgreen", {144, 238, 144, 255}},
    {"lightgrey", {211, 211, 211, 255}},
    {"lightpink", {255, 182, 193, 255}},
    {"lightsalmon", {255, 160, 122, 255}},
    {"lightseagreen", {32, 178, 170, 255}},
    {"lightskyblue", {135, 206, 250, 255}},
    {"lightslategray", {119, 136, 153, 255}},
    {"lightslategrey", {119, 136, 153, 255}},
    {"lightsteelblue", {176, 196, 222, 255}},
    {"lightyellow", {255, 255, 224, 255}},
    {"lime", {0, 255, 0, 255}},
    {"limegreen", {50, 205, 50, 255}},
    {"linen", {250, 240, 230, 255}},
    {"magenta", {255, 0, 255, 255}},
    {"maroon", {128, 0, 0, 255}},
    {"mediumaquamarine", {102, 205, 170, 255}},
    {"mediumblue", {0, 0, 205, 255}},
    {"mediumorchid", {186, 85, 211, 255}},
    {"mediumpurple", {147, 112, 219, 255}},
    {"mediumseagreen", {60, 179, 113, 255}},
    {"mediumslateblue", {123, 104, 238, 255}},
    {"mediumspringgreen", {0, 250, 154, 255}},
    {"mediumturquoise", {72, 209, 204, 255}},
    {"mediumvioletred", {199, 21, 133, 255}},
    {"midnightblue", {25, 25, 112, 255}},
    {"mintcream", {245, 255, 250, 255}},
    {"mistyrose", {255, 228, 225, 255}},
    {"moccasin", {255, 228, 181, 255}},
    {"navajowhite", {255, 222, 173, 255}},
    {"navy", {0, 0, 128, 255}},
    {"oldlace", {253, 245, 230, 255}},
    {"olive", {128, 128, 0, 255}},
    {"olivedrab", {107, 142, 35, 255}},
    {"orange", {255, 165, 0, 255}},
    {"orangered", {255, 69, 0, 255}},
    {"orchid", {218, 112, 214, 255}},
    {"palegoldenrod", {238, 232, 170, 255}},
    {"palegreen", {152, 251, 152, 255}},
    {"paleturquoise", {175, 238, 238, 255}},
    {"palevioletred", {219, 112, 147, 255}},
    {"papayawhip", {255, 239, 213, 255}},
    {"peachpuff", {255, 218, 185, 255}},
    {"peru", {205, 133, 63, 255}},
    {"pink", {255, 192, 203, 255}},
    {"plum", {221, 160, 221, 255}},
    {"powderblue", {176, 224, 230, 255}},
    {"purple", {128, 0, 128, 255}},
    {"rebeccapurple", {102, 51, 153, 255}},
    {"red", {255, 0, 0, 255}},
    {"rosybrown", {188, 143, 143, 255}},
    {"royalblue", {65, 105, 225, 255}},
    {"saddlebrown", {139, 69, 19, 255}},
    {"salmon", {250, 128, 114, 255}},
    {"sandybrown", {244, 164, 96, 255}},
    {"seagreen", {46, 139, 87, 255}},
    {"seashell", {255, 245, 238, 255}},
    {"sienna", {160, 82, 45, 255}},
    {"silver", {192, 192, 192, 255}},
    {"skyblue", {135, 206, 235, 255}},
    {"slateblue", {106, 90, 205, 255}},
    {"slategray", {112, 128, 144, 255}},
    {"slategrey", {112, 128, 144, 255}},
    {"snow", {255, 250, 250, 255}},
    {"springgreen", {0, 255, 127, 255}},
    {"steelblue", {70, 130, 180, 255}},
    {"tan", {210, 180, 140, 255}},
    {"teal", {0, 128, 128, 255}},
    {"thistle", {216, 191, 216, 255}},
    {"tomato", {255, 99, 71, 255}},
    {"transparent", {0, 0, 0, 0}},
    {"turquoise", {64, 224, 208, 255}},
    {"violet", {238, 130, 238, 255}},
    {"wheat", {245, 222, 179, 255}},
    {"white", {255, 255, 255, 255}},
    {"whitesmoke", {245, 245, 245, 255}},
    {"yellow", {255, 255, 0, 255}},
    {"yellowgreen", {154, 205, 50, 255}}
}};

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + GRAVITY_RADIX_DECIMAL;
    if (c >= 'A' && c <= 'F') return c - 'A' + GRAVITY_RADIX_DECIMAL;
    return -1;
}

uint8_t clamp_u8(double v) noexcept {
    if (v <= 0.0) return 0U;
    if (v >= static_cast<double>(GRAVITY_CSS_CHANNEL_MAX)) {
        return static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
    }
    return static_cast<uint8_t>(std::lround(v));
}

double clamp_01(double v) noexcept {
    if (v < 0.0) return 0.0;
    if (v > 1.0) return 1.0;
    return v;
}

bool parse_hex_color(std::string_view hex, GravityCssColor& out) noexcept {
    const size_t n = hex.size();
    if (n != kHexLenShortRgb && n != kHexLenShortRgba &&
        n != kHexLenLongRgb && n != kHexLenLongRgba) {
        return false;
    }
    for (const char ch : hex) {
        if (hex_val(ch) < 0) return false;
    }
    if (n == kHexLenShortRgb || n == kHexLenShortRgba) {
        out.r = static_cast<uint8_t>(hex_val(hex[0]) * kNibbleMult);
        out.g = static_cast<uint8_t>(hex_val(hex[1]) * kNibbleMult);
        out.b = static_cast<uint8_t>(hex_val(hex[2]) * kNibbleMult);
        out.a = (n == kHexLenShortRgba)
                    ? static_cast<uint8_t>(hex_val(hex[3]) * kNibbleMult)
                    : static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        return true;
    }
    out.r = static_cast<uint8_t>((hex_val(hex[0]) << 4) | hex_val(hex[1]));
    out.g = static_cast<uint8_t>((hex_val(hex[2]) << 4) | hex_val(hex[3]));
    out.b = static_cast<uint8_t>((hex_val(hex[4]) << 4) | hex_val(hex[5]));
    out.a = (n == kHexLenLongRgba)
                ? static_cast<uint8_t>((hex_val(hex[6]) << 4) | hex_val(hex[7]))
                : static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
    return true;
}

void hsl_to_rgb(double h_deg, double s_pct, double l_pct, uint8_t& r, uint8_t& g, uint8_t& b) noexcept {
    double h = std::fmod(h_deg, kHueCircleDeg);
    if (h < 0.0) h += kHueCircleDeg;
    const double s = clamp_01(s_pct / kPercentDivisor);
    const double l = clamp_01(l_pct / kPercentDivisor);
    const double c = (1.0 - std::fabs(2.0 * l - 1.0)) * s;
    const double x = c * (1.0 - std::fabs(std::fmod(h / kHueSectorDeg, 2.0) - 1.0));
    const double m = l - c / 2.0;
    double r1 = 0.0, g1 = 0.0, b1 = 0.0;
    if (h < 60.0) { r1 = c; g1 = x; }
    else if (h < 120.0) { r1 = x; g1 = c; }
    else if (h < 180.0) { g1 = c; b1 = x; }
    else if (h < 240.0) { g1 = x; b1 = c; }
    else if (h < 300.0) { r1 = x; b1 = c; }
    else { r1 = c; b1 = x; }
    r = clamp_u8((r1 + m) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX));
    g = clamp_u8((g1 + m) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX));
    b = clamp_u8((b1 + m) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX));
}

bool parse_angle_deg(const Token& t, double& out_deg) noexcept {
    if (t.kind == TokenKind::Number) {
        out_deg = t.number_value;
        return true;
    }
    if (t.kind == TokenKind::Dimension) {
        const std::string u = ascii_lower(t.unit);
        if (u == "deg") {
            out_deg = t.number_value;
            return true;
        }
        if (u == "rad") {
            out_deg = t.number_value * (kHalfCircleDeg / kPiConst);
            return true;
        }
        if (u == "grad") {
            out_deg = t.number_value *
                      (static_cast<double>(GRAVITY_CSS_DEG_PER_GRAD_NUM) /
                       static_cast<double>(GRAVITY_CSS_DEG_PER_GRAD_DEN));
            return true;
        }
        if (u == "turn") {
            out_deg = t.number_value * kHueCircleDeg;
            return true;
        }
    }
    return false;
}

double srgb_to_linear(uint8_t c8) noexcept {
    const double v = static_cast<double>(c8) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
    return (v <= kSrgbDecodeCutoff)
               ? (v / kSrgbDecodeDiv)
               : std::pow((v + kSrgbEncodeOffset) / kSrgbEncodeScale, kSrgbDecodeExp);
}

uint8_t linear_to_srgb_u8(double lin) noexcept {
    const double c = clamp_01(lin);
    const double srgb = (c <= kSrgbGammaCutoff)
                            ? (kSrgbLinearScale * c)
                            : (kSrgbEncodeScale * std::pow(c, kSrgbEncodeExp) - kSrgbEncodeOffset);
    return clamp_u8(clamp_01(srgb) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX));
}

void oklab_to_color(double L, double a, double b, double alpha, GravityCssColor& out) noexcept {
    /* Björn Ottosson OKLab -> Linear sRGB (CSS Color 4 Section 9.2) */
    const double l_ = L + 0.3963377774 * a + 0.2158037573 * b;
    const double m_ = L - 0.1055613458 * a - 0.0638541728 * b;
    const double s_ = L - 0.0894841775 * a - 1.2914855480 * b;
    const double l3 = l_ * l_ * l_;
    const double m3 = m_ * m_ * m_;
    const double s3 = s_ * s_ * s_;
    const double rl = 4.0767416621 * l3 - 3.3077115913 * m3 + 0.2309699292 * s3;
    const double gl = -1.2684380046 * l3 + 2.6097574011 * m3 - 0.3413193965 * s3;
    const double bl = -0.0041960863 * l3 - 0.7034186147 * m3 + 1.7076147010 * s3;
    out = GravityCssColor{
        linear_to_srgb_u8(rl),
        linear_to_srgb_u8(gl),
        linear_to_srgb_u8(bl),
        clamp_u8(clamp_01(alpha) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
}

void color_to_oklab(GravityCssColor c, double& L, double& a, double& b) noexcept {
    const double r = srgb_to_linear(c.r);
    const double g = srgb_to_linear(c.g);
    const double bl = srgb_to_linear(c.b);
    const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * bl);
    const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * bl);
    const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * bl);
    L = 0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s;
    a = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
    b = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
}

void lab_d50_to_color(double L, double a, double b, double alpha, GravityCssColor& out) noexcept {
    /* CSS Color 4 §17 Sample Code: CIE Lab D50 -> XYZ D50 -> Linear sRGB -> sRGB */
    constexpr double kKappa = 24389.0 / 27.0;
    constexpr double kEpsilon = 216.0 / 24389.0;
    constexpr double kD50X = 0.3457 / 0.3585;
    constexpr double kD50Y = 1.0;
    constexpr double kD50Z = (1.0 - 0.3457 - 0.3585) / 0.3585;

    const double fy = (L + 16.0) / 116.0;
    const double fx = a / 500.0 + fy;
    const double fz = fy - b / 200.0;
    const double xr = (fx * fx * fx > kEpsilon) ? (fx * fx * fx) : ((116.0 * fx - 16.0) / kKappa);
    const double yr = (L > kKappa * kEpsilon) ? std::pow((L + 16.0) / 116.0, 3.0) : (L / kKappa);
    const double zr = (fz * fz * fz > kEpsilon) ? (fz * fz * fz) : ((116.0 * fz - 16.0) / kKappa);
    const double X = xr * kD50X;
    const double Y = yr * kD50Y;
    const double Z = zr * kD50Z;

    /* Bradford D50->D65 + XYZ_D65->lin_sRGB composed matrix (CSS Color 4) */
    const double rl = 3.1338561 * X - 1.6168667 * Y - 0.4906146 * Z;
    const double gl = -0.9787684 * X + 1.9161415 * Y + 0.0334540 * Z;
    const double bl = 0.0719453 * X - 0.2289914 * Y + 1.4052427 * Z;
    out = GravityCssColor{
        linear_to_srgb_u8(rl), linear_to_srgb_u8(gl), linear_to_srgb_u8(bl),
        clamp_u8(clamp_01(alpha) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
}

bool dimension_unit_to_px(std::string_view u,
                          double val,
                          const GravityCssCalcContext& ctx,
                          double& out_px,
                          bool& out_is_fr,
                          const CssFontMetricHint* metric_hint = nullptr) noexcept {
    out_is_fr = false;
    const double root_font = ctx.root_font_px > 0.0F
                                 ? static_cast<double>(ctx.root_font_px)
                                 : static_cast<double>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const double cur_font =
        (ctx.font_px > 0.0F || (ctx.font_px == 0.0F && ctx.root_font_px > 0.0F))
            ? static_cast<double>(ctx.font_px)
            : root_font;
    const double vw = static_cast<double>(ctx.viewport_width_px);
    const double vh = static_cast<double>(ctx.viewport_height_px);
    const double cqw_px =
        (ctx.container_width_px > 0.0F ||
         (ctx.container_width_px == 0.0F && ctx.container_height_px < 0.0F))
            ? static_cast<double>(ctx.container_width_px)
            : vw;
    const double cqh_px =
        (ctx.container_height_px > 0.0F) ? static_cast<double>(ctx.container_height_px) : vh;
    const double dpi = static_cast<double>(GRAVITY_CSS_DPI_BASE);
    const double zoom = (ctx.zoom_scale > 0.0F && std::isfinite(ctx.zoom_scale))
                            ? static_cast<double>(ctx.zoom_scale)
                            : 1.0;

    if (u == "px") { out_px = val * zoom; return true; }
    if (u == "em") { out_px = val * cur_font; return true; }
    if (u == "rem") { out_px = val * root_font; return true; }
    if (u == "ch") {
        double ch_r = metric_hint != nullptr
                          ? static_cast<double>(metric_hint->ch_em_ratio)
                          : (static_cast<double>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
                             static_cast<double>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN));
        if (ctx.vertical_writing_mode != 0U && ctx.text_orientation_upright != 0U) {
            const double up_r = metric_hint != nullptr
                                    ? static_cast<double>(metric_hint->ic_em_ratio)
                                    : 1.0;
            ch_r = std::max(ch_r, up_r);
        }
        out_px = val * cur_font * ch_r;
        return true;
    }
    if (u == "ic") {
        const double ic_r = metric_hint != nullptr ? static_cast<double>(metric_hint->ic_em_ratio) : 1.0;
        out_px = val * cur_font * ic_r;
        return true;
    }
    if (u == "ex") {
        const double ex_r = metric_hint != nullptr
                                ? static_cast<double>(metric_hint->ex_em_ratio)
                                : (static_cast<double>(GRAVITY_CSS_EX_HEIGHT_RATIO_NUM) /
                                   static_cast<double>(GRAVITY_CSS_EX_HEIGHT_RATIO_DEN));
        out_px = val * cur_font * ex_r;
        return true;
    }
    if (u == "cap") {
        const double cap_r = metric_hint != nullptr
                                 ? static_cast<double>(metric_hint->cap_em_ratio)
                                 : (static_cast<double>(GRAVITY_CSS_CAP_HEIGHT_RATIO_NUM) /
                                    static_cast<double>(GRAVITY_CSS_CAP_HEIGHT_RATIO_DEN));
        out_px = val * cur_font * cap_r;
        return true;
    }
    if (u == "rcap") {
        const double cap_r = static_cast<double>(GRAVITY_CSS_CAP_HEIGHT_RATIO_NUM) /
                             static_cast<double>(GRAVITY_CSS_CAP_HEIGHT_RATIO_DEN);
        out_px = val * root_font * cap_r;
        return true;
    }
    if (u == "rch") {
        const double ch_r = static_cast<double>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
                            static_cast<double>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
        out_px = val * root_font * ch_r;
        return true;
    }
    if (u == "rex") {
        const double ex_r = static_cast<double>(GRAVITY_CSS_EX_HEIGHT_RATIO_NUM) /
                            static_cast<double>(GRAVITY_CSS_EX_HEIGHT_RATIO_DEN);
        out_px = val * root_font * ex_r;
        return true;
    }
    if (u == "ric") {
        out_px = val * root_font;
        return true;
    }
    if (u == "lh") {
        const double lh =
            (metric_hint != nullptr && metric_hint->line_height_px > 0.0F)
                ? static_cast<double>(metric_hint->line_height_px)
                : (cur_font * static_cast<double>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                   static_cast<double>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN));
        out_px = val * lh;
        return true;
    }
    if (u == "rlh") {
        const double rlh =
            (metric_hint != nullptr && metric_hint->root_line_height_px > 0.0F)
                ? static_cast<double>(metric_hint->root_line_height_px)
                : (root_font * static_cast<double>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                   static_cast<double>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN));
        out_px = val * rlh;
        return true;
    }
    if (u == "in") { out_px = val * dpi * zoom; return true; }
    if (u == "pt") {
        out_px = val * dpi * zoom / static_cast<double>(GRAVITY_CSS_POINTS_PER_INCH);
        return true;
    }
    if (u == "pc") {
        out_px = val * dpi * zoom / static_cast<double>(GRAVITY_CSS_PICAS_PER_INCH);
        return true;
    }
    if (u == "cm") {
        out_px = val * dpi * zoom * static_cast<double>(GRAVITY_CSS_CM_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_CM_PER_INCH_NUM);
        return true;
    }
    if (u == "mm") {
        out_px = val * dpi * zoom * static_cast<double>(GRAVITY_CSS_MM_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_MM_PER_INCH_NUM);
        return true;
    }
    if (u == "q") {
        out_px = val * dpi * zoom * static_cast<double>(GRAVITY_CSS_Q_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_Q_PER_INCH_NUM);
        return true;
    }
    if (u == "vw" || u == "dvw" || u == "svw" || u == "lvw") {
        out_px = val * vw * zoom / kPercentDivisor;
        return true;
    }
    if (u == "vh" || u == "dvh" || u == "svh" || u == "lvh") {
        out_px = val * vh * zoom / kPercentDivisor;
        return true;
    }
    if (u == "cqw") {
        out_px = val * cqw_px * zoom / kPercentDivisor;
        return true;
    }
    if (u == "cqh") {
        out_px = val * cqh_px * zoom / kPercentDivisor;
        return true;
    }
    if (u == "vi" || u == "svi" || u == "lvi" || u == "dvi") {
        out_px = val * ((ctx.vertical_writing_mode != 0U) ? vh : vw) * zoom / kPercentDivisor;
        return true;
    }
    if (u == "cqi") {
        out_px = val * ((ctx.vertical_writing_mode != 0U) ? cqh_px : cqw_px) * zoom / kPercentDivisor;
        return true;
    }
    if (u == "vb" || u == "svb" || u == "lvb" || u == "dvb") {
        out_px = val * ((ctx.vertical_writing_mode != 0U) ? vw : vh) * zoom / kPercentDivisor;
        return true;
    }
    if (u == "cqb") {
        out_px = val * ((ctx.vertical_writing_mode != 0U) ? cqw_px : cqh_px) * zoom / kPercentDivisor;
        return true;
    }
    if (u == "vmin" || u == "dvmin" || u == "svmin" || u == "lvmin") {
        out_px = val * std::min(vw, vh) * zoom / kPercentDivisor;
        return true;
    }
    if (u == "cqmin") {
        out_px = val * std::min(cqw_px, cqh_px) * zoom / kPercentDivisor;
        return true;
    }
    if (u == "vmax" || u == "dvmax" || u == "svmax" || u == "lvmax") {
        out_px = val * std::max(vw, vh) * zoom / kPercentDivisor;
        return true;
    }
    if (u == "cqmax") {
        out_px = val * std::max(cqw_px, cqh_px) * zoom / kPercentDivisor;
        return true;
    }
    if (u == "fr") {
        out_px = val;
        out_is_fr = true;
        return true;
    }
    return false;
}

std::vector<std::vector<Token>> split_fn_args_by_comma(const std::vector<Token>& tokens,
                                                       size_t fn_idx,
                                                       bool& out_closed) {
    out_closed = false;
    std::vector<std::vector<Token>> out(1U);
    size_t depth = 1U;
    for (size_t i = fn_idx + 1U; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen) {
            ++depth;
            out.back().push_back(t);
        } else if (t.kind == TokenKind::RightParen) {
            --depth;
            if (depth == 0U) {
                out_closed = true;
                break;
            }
            out.back().push_back(t);
        } else if (depth == 1U && t.kind == TokenKind::Comma) {
            out.emplace_back();
        } else {
            if (t.kind != TokenKind::Eof) out.back().push_back(t);
        }
    }
    return out;
}

bool evaluate_scalar_or_pct_calc(const std::vector<Token>& tokens,
                                 size_t start,
                                 size_t end,
                                 const GravityCssCalcContext& ctx,
                                 bool& out_is_pct,
                                 double& out_val);

bool parse_color_function(const std::vector<Token>& tokens,
                          size_t idx,
                          GravityCssColor current_color,
                          bool prefers_dark,
                          GravityCssColor& out,
                          const GravityCssCalcContext* calc_ctx = nullptr) {
    const std::string fn = ascii_lower(tokens[idx].text);
    const bool is_rgb = (fn == "rgb" || fn == "rgba");
    const bool is_hsl = (fn == "hsl" || fn == "hsla");
    const bool is_hwb = (fn == "hwb");
    const bool is_oklab = (fn == "oklab");
    const bool is_oklch = (fn == "oklch");
    const bool is_lab = (fn == "lab");
    const bool is_lch = (fn == "lch");
    const bool is_color_fn = (fn == "color");
    const bool is_light_dark = (fn == "light-dark");
    const bool is_mix = (fn == "color-mix");
    if (!is_rgb && !is_hsl && !is_hwb && !is_oklab && !is_oklch &&
        !is_lab && !is_lch && !is_color_fn && !is_light_dark && !is_mix) {
        return false;
    }

    if (is_light_dark) {
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, idx, closed);
        if (!closed || args.size() != 2U) return false;
        return gravity::css_internal::parse_color_with_scheme(
            args[prefers_dark ? 1U : 0U], current_color, prefers_dark, out, calc_ctx);
    }

    if (is_mix) {
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, idx, closed);
        if (!closed || args.size() < 2U) return false;

        std::string space = "srgb";
        const auto space_toks = split_tokens_by_space(args[0]);
        for (const auto& st : space_toks) {
            if (!st.empty() && st[0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(st[0].text);
                if (kw != "in") space = kw;
            }
        }
        struct MixEntry {
            GravityCssColor col{};
            double pct = 0.0;
            bool has_pct = false;
        };
        auto parse_mix_item = [&](const std::vector<Token>& item, MixEntry& entry) -> bool {
            entry = MixEntry{};
            std::vector<Token> color_toks;
            for (const Token& tok : item) {
                if (tok.kind == TokenKind::Percentage) {
                    if (entry.has_pct) return false;
                    entry.pct = tok.number_value;
                    entry.has_pct = true;
                } else if (tok.kind != TokenKind::Whitespace) {
                    color_toks.push_back(tok);
                }
            }
            return !color_toks.empty() &&
                   gravity::css_internal::parse_color_with_scheme(
                       color_toks, current_color, prefers_dark, entry.col, calc_ctx);
        };
        std::vector<MixEntry> items;
        items.reserve(args.size() - 1U);
        double spec_sum = 0.0;
        size_t missing_cnt = 0U;
        for (size_t ai = 1U; ai < args.size(); ++ai) {
            MixEntry me{};
            if (!parse_mix_item(args[ai], me)) return false;
            if (me.has_pct) {
                if (me.pct < 0.0 || me.pct > kPercentDivisor) return false;
                spec_sum += me.pct;
            } else {
                ++missing_cnt;
            }
            items.push_back(me);
        }
        if (missing_cnt > 0U) {
            const double rem = std::max(0.0, kPercentDivisor - spec_sum);
            const double each = rem / static_cast<double>(missing_cnt);
            for (auto& me : items) {
                if (!me.has_pct) me.pct = each;
            }
        }
        double total_pct = 0.0;
        for (const auto& me : items) total_pct += me.pct;
        if (total_pct <= 0.0) return false;
        const double alpha_mult = (total_pct < kPercentDivisor) ? (total_pct / kPercentDivisor) : 1.0;
        const double ch_max = static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
        if (space == "oklab" || space == "oklch") {
            double lm = 0.0, am = 0.0, bm = 0.0, a_mix = 0.0;
            for (const auto& me : items) {
                const double w = me.pct / total_pct;
                double li = 0.0, ai = 0.0, bi = 0.0;
                color_to_oklab(me.col, li, ai, bi);
                lm += li * w;
                am += ai * w;
                bm += bi * w;
                a_mix += (static_cast<double>(me.col.a) / ch_max) * w;
            }
            oklab_to_color(lm, am, bm, clamp_01(a_mix * alpha_mult), out);
        } else {
            double pm_r = 0.0, pm_g = 0.0, pm_b = 0.0, a_mix = 0.0;
            for (const auto& me : items) {
                const double w = me.pct / total_pct;
                const double ca = static_cast<double>(me.col.a) / ch_max;
                pm_r += (static_cast<double>(me.col.r) / ch_max) * ca * w;
                pm_g += (static_cast<double>(me.col.g) / ch_max) * ca * w;
                pm_b += (static_cast<double>(me.col.b) / ch_max) * ca * w;
                a_mix += ca * w;
            }
            constexpr double kAlphaUnpremultiplyEpsilon = 1e-12;
            const double rr = (a_mix > kAlphaUnpremultiplyEpsilon) ? (pm_r / a_mix) : 0.0;
            const double gg = (a_mix > kAlphaUnpremultiplyEpsilon) ? (pm_g / a_mix) : 0.0;
            const double bb = (a_mix > kAlphaUnpremultiplyEpsilon) ? (pm_b / a_mix) : 0.0;
            out = GravityCssColor{
                clamp_u8(clamp_01(rr) * ch_max),
                clamp_u8(clamp_01(gg) * ch_max),
                clamp_u8(clamp_01(bb) * ch_max),
                clamp_u8(clamp_01(a_mix * alpha_mult) * ch_max)};
        }
        return true;
    }

    /* Relative Color Syntax (CSS Color 5): <color-fn>(from <origin> c0 c1 c2 [/ a]) */
    {
        size_t p_from = idx + 1U;
        while (p_from < tokens.size() && tokens[p_from].kind == TokenKind::Whitespace) ++p_from;
        if (p_from < tokens.size() && tokens[p_from].kind == TokenKind::Ident &&
            ascii_lower(tokens[p_from].text) == "from") {
            size_t fn_end = idx + 1U;
            size_t fd = 1U;
            while (fn_end < tokens.size() && fd > 0U) {
                if (tokens[fn_end].kind == TokenKind::Function ||
                    tokens[fn_end].kind == TokenKind::LeftParen) {
                    ++fd;
                } else if (tokens[fn_end].kind == TokenKind::RightParen) {
                    --fd;
                    if (fd == 0U) break;
                }
                ++fn_end;
            }
            if (fd != 0U) return false;
            size_t p_orig = p_from + 1U;
            while (p_orig < fn_end && tokens[p_orig].kind == TokenKind::Whitespace) ++p_orig;
            if (p_orig >= fn_end) return false;
            size_t orig_end = p_orig + 1U;
            if (tokens[p_orig].kind == TokenKind::Function ||
                tokens[p_orig].kind == TokenKind::LeftParen) {
                size_t od = 1U;
                while (orig_end < fn_end && od > 0U) {
                    if (tokens[orig_end].kind == TokenKind::Function ||
                        tokens[orig_end].kind == TokenKind::LeftParen) {
                        ++od;
                    } else if (tokens[orig_end].kind == TokenKind::RightParen) {
                        --od;
                    }
                    ++orig_end;
                }
                if (od != 0U) return false;
            }
            const std::vector<Token> orig_toks(tokens.begin() + static_cast<ptrdiff_t>(p_orig),
                                               tokens.begin() + static_cast<ptrdiff_t>(orig_end));
            GravityCssColor origin{};
            if (!gravity::css_internal::parse_color_with_scheme(
                    orig_toks, current_color, prefers_dark, origin, calc_ctx)) {
                return false;
            }
            std::vector<Token> rem_toks;
            rem_toks.reserve((fn_end - orig_end) + 2U);
            if (is_color_fn) {
                /* Keep optional colorspace keyword before channel substitution */
            }
            auto sub_ident = [&](const std::string& lw, double& out_v, bool& is_none_val) -> bool {
                is_none_val = false;
                if (lw == "alpha") {
                    out_v = static_cast<double>(origin.a) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
                    return true;
                }
                if (is_rgb) {
                    if (lw == "r") { out_v = static_cast<double>(origin.r); return true; }
                    if (lw == "g") { out_v = static_cast<double>(origin.g); return true; }
                    if (lw == "b") { out_v = static_cast<double>(origin.b); return true; }
                } else if (is_color_fn) {
                    if (lw == "r") { out_v = static_cast<double>(origin.r) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX); return true; }
                    if (lw == "g") { out_v = static_cast<double>(origin.g) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX); return true; }
                    if (lw == "b") { out_v = static_cast<double>(origin.b) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX); return true; }
                }
                return false;
            };
            rem_toks.push_back(tokens[idx]);
            for (size_t k = orig_end; k < fn_end; ++k) {
                const Token& tk = tokens[k];
                if (tk.kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tk.text);
                    double cv = 0.0;
                    bool is_n = false;
                    if (sub_ident(lw, cv, is_n)) {
                        rem_toks.push_back(Token{TokenKind::Number, {}, {}, cv, false, false, '\0'});
                        continue;
                    }
                }
                rem_toks.push_back(tk);
            }
            rem_toks.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
            return parse_color_function(rem_toks, 0U, current_color, prefers_dark, out, calc_ctx);
        }
    }

    std::vector<Token> args;
    size_t i = idx + 1U;
    size_t depth = 1U;
    while (i < tokens.size() && depth > 0U) {
        if (depth == 1U && tokens[i].kind == TokenKind::Function &&
            is_css_math_function_name(ascii_lower(tokens[i].text))) {
            size_t md = 1U;
            size_t m_end = i + 1U;
            while (m_end < tokens.size() && md > 0U) {
                if (tokens[m_end].kind == TokenKind::Function ||
                    tokens[m_end].kind == TokenKind::LeftParen) {
                    ++md;
                } else if (tokens[m_end].kind == TokenKind::RightParen) {
                    --md;
                }
                ++m_end;
            }
            if (md != 0U) return false;
            GravityCssCalcContext mctx{};
            if (calc_ctx != nullptr) mctx = *calc_ctx;
            mctx.percentage_basis_px = -1.0F;
            bool is_pct = false;
            double mval = 0.0;
            double ang_deg = 0.0;
            if (gravity::css_internal::evaluate_angle_calc_deg(tokens, i, m_end, mctx, ang_deg) &&
                std::isfinite(ang_deg)) {
                args.push_back(Token{TokenKind::Dimension, {}, "deg", ang_deg, false, false, '\0'});
                i = m_end;
                continue;
            }
            if (evaluate_scalar_or_pct_calc(tokens, i, m_end, mctx, is_pct, mval)) {
                if (is_pct) {
                    args.push_back(Token{TokenKind::Percentage, {}, {}, mval, false, false, '\0'});
                } else {
                    args.push_back(Token{TokenKind::Number, {}, {}, mval, false, false, '\0'});
                }
                i = m_end;
                continue;
            }
        }
        if (tokens[i].kind == TokenKind::Function || tokens[i].kind == TokenKind::LeftParen) ++depth;
        else if (tokens[i].kind == TokenKind::RightParen) {
            --depth;
            if (depth == 0U) break;
        }
        if (tokens[i].kind != TokenKind::Whitespace &&
            tokens[i].kind != TokenKind::Comma &&
            !(tokens[i].kind == TokenKind::Delim && tokens[i].delim == '/')) {
            args.push_back(tokens[i]);
        }
        ++i;
    }
    if (depth != 0U) return false;

    auto read_alpha = [](const Token& t, double& out_a) -> bool {
        if (t.kind == TokenKind::Ident && ascii_lower(t.text) == "none") {
            out_a = 0.0;
            return true;
        }
        if (t.kind == TokenKind::Number) {
            out_a = clamp_01(t.number_value);
            return true;
        }
        if (t.kind == TokenKind::Percentage) {
            out_a = clamp_01(t.number_value / kPercentDivisor);
            return true;
        }
        return false;
    };
    auto is_none_tok = [](const Token& t) noexcept {
        return t.kind == TokenKind::Ident && ascii_lower(t.text) == "none";
    };

    if (is_color_fn) {
        /* Delegate wide-gamut color() parsing and CSS Color 4 §10 conversion to css_color.cpp (DRY/SRP). */
        CssColorValue parsed_val{};
        if (!parse_css_color_value(tokens, css_color_from_u8(current_color), false, parsed_val, calc_ctx)) {
            return false;
        }
        out = css_color_to_u8(parsed_val);
        return true;
    }

    if (args.size() != 3U && args.size() != 4U) return false;
    double alpha = 1.0;
    if (args.size() == 4U && !read_alpha(args[3], alpha)) return false;

    if (is_rgb) {
        std::array<uint8_t, 3> ch{};
        for (size_t k = 0U; k < 3U; ++k) {
            if (is_none_tok(args[k])) ch[k] = 0U;
            else if (args[k].kind == TokenKind::Number) ch[k] = clamp_u8(args[k].number_value);
            else if (args[k].kind == TokenKind::Percentage) {
                ch[k] = clamp_u8(args[k].number_value * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX) /
                                 kPercentDivisor);
            } else return false;
        }
        out = GravityCssColor{ch[0], ch[1], ch[2],
                              clamp_u8(alpha * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
        return true;
    }

    if (is_hwb) {
        double hue = 0.0;
        if (!is_none_tok(args[0]) && !parse_angle_deg(args[0], hue)) return false;
        auto read_pct01 = [&](const Token& t, double& v) noexcept {
            if (is_none_tok(t)) { v = 0.0; return true; }
            if (t.kind == TokenKind::Percentage || t.kind == TokenKind::Number) {
                v = t.number_value / kPercentDivisor;
                return true;
            }
            return false;
        };
        double white = 0.0;
        double black = 0.0;
        if (!read_pct01(args[1], white) || !read_pct01(args[2], black)) return false;
        if (white + black >= 1.0) {
            const uint8_t g = clamp_u8((white / (white + black)) *
                                       static_cast<double>(GRAVITY_CSS_CHANNEL_MAX));
            out = GravityCssColor{g, g, g,
                                  clamp_u8(alpha * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
            return true;
        }
        uint8_t r0 = 0, g0 = 0, b0 = 0;
        hsl_to_rgb(hue, 100.0, 50.0, r0, g0, b0);
        const double factor = 1.0 - white - black;
        const double maxc = static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
        out = GravityCssColor{
            clamp_u8((static_cast<double>(r0) / maxc * factor + white) * maxc),
            clamp_u8((static_cast<double>(g0) / maxc * factor + white) * maxc),
            clamp_u8((static_cast<double>(b0) / maxc * factor + white) * maxc),
            clamp_u8(alpha * maxc)};
        return true;
    }

    if (is_lab || is_lch) {
        double L = 0.0;
        if (is_none_tok(args[0])) L = 0.0;
        else if (args[0].kind == TokenKind::Percentage) L = std::clamp(args[0].number_value, 0.0, 100.0);
        else if (args[0].kind == TokenKind::Number) L = std::clamp(args[0].number_value, 0.0, 100.0);
        else return false;

        if (is_lab) {
            auto read_ab = [&](const Token& t, double& v) noexcept {
                if (is_none_tok(t)) { v = 0.0; return true; }
                if (t.kind == TokenKind::Number) { v = t.number_value; return true; }
                if (t.kind == TokenKind::Percentage) {
                    v = (t.number_value / kPercentDivisor) * 125.0;
                    return true;
                }
                return false;
            };
            double a_val = 0.0, b_val = 0.0;
            if (!read_ab(args[1], a_val) || !read_ab(args[2], b_val)) return false;
            lab_d50_to_color(L, a_val, b_val, alpha, out);
            return true;
        }
        double C = 0.0;
        if (is_none_tok(args[1])) C = 0.0;
        else if (args[1].kind == TokenKind::Number) C = std::max(0.0, args[1].number_value);
        else if (args[1].kind == TokenKind::Percentage) {
            C = std::max(0.0, (args[1].number_value / kPercentDivisor) * 150.0);
        } else return false;
        double hue_deg = 0.0;
        if (!is_none_tok(args[2]) && !parse_angle_deg(args[2], hue_deg)) return false;
        const double hue_rad = hue_deg * (kPiConst / kHalfCircleDeg);
        lab_d50_to_color(L, C * std::cos(hue_rad), C * std::sin(hue_rad), alpha, out);
        return true;
    }

    if (is_oklab || is_oklch) {
        double L = 0.0;
        if (is_none_tok(args[0])) L = 0.0;
        else if (args[0].kind == TokenKind::Percentage) L = clamp_01(args[0].number_value / kPercentDivisor);
        else if (args[0].kind == TokenKind::Number) L = clamp_01(args[0].number_value);
        else return false;

        if (is_oklab) {
            auto read_ab = [&](const Token& t, double& v) -> bool {
                if (is_none_tok(t)) { v = 0.0; return true; }
                if (t.kind == TokenKind::Number) { v = t.number_value; return true; }
                if (t.kind == TokenKind::Percentage) {
                    v = (t.number_value / kPercentDivisor) * kOklabPercentChromaRef;
                    return true;
                }
                return false;
            };
            double a_val = 0.0;
            double b_val = 0.0;
            if (!read_ab(args[1], a_val) || !read_ab(args[2], b_val)) return false;
            oklab_to_color(L, a_val, b_val, alpha, out);
            return true;
        }

        double C = 0.0;
        if (is_none_tok(args[1])) C = 0.0;
        else if (args[1].kind == TokenKind::Number) C = std::max(0.0, args[1].number_value);
        else if (args[1].kind == TokenKind::Percentage) {
            C = std::max(0.0, (args[1].number_value / kPercentDivisor) * kOklabPercentChromaRef);
        } else return false;

        double hue_deg = 0.0;
        if (!is_none_tok(args[2]) && !parse_angle_deg(args[2], hue_deg)) return false;
        const double hue_rad = hue_deg * (kPiConst / kHalfCircleDeg);
        oklab_to_color(L, C * std::cos(hue_rad), C * std::sin(hue_rad), alpha, out);
        return true;
    }

    /* HSL / HSLA */
    double hue = 0.0;
    if (!is_none_tok(args[0]) && !parse_angle_deg(args[0], hue)) return false;

    double s_pct = 0.0;
    double l_pct = 0.0;
    if (!is_none_tok(args[1])) {
        if (args[1].kind != TokenKind::Percentage && args[1].kind != TokenKind::Number) return false;
        s_pct = args[1].number_value;
    }
    if (!is_none_tok(args[2])) {
        if (args[2].kind != TokenKind::Percentage && args[2].kind != TokenKind::Number) return false;
        l_pct = args[2].number_value;
    }
    uint8_t r = 0, g = 0, b = 0;
    hsl_to_rgb(hue, s_pct, l_pct, r, g, b);
    out = GravityCssColor{r, g, b, clamp_u8(alpha * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
    return true;
}

constexpr double kEulerConst = 2.71828182845904523536;
constexpr double kMsPerSec = 1000.0;
constexpr double kCmPerInch =
    static_cast<double>(GRAVITY_CSS_CM_PER_INCH_NUM) /
    static_cast<double>(GRAVITY_CSS_CM_PER_INCH_DEN);
constexpr double kDppxPerDpi = static_cast<double>(GRAVITY_CSS_DPI_BASE);
constexpr double kCanonSubUnitRoundScale = 1000000.0;
constexpr double kCanonUnitRoundScale = 100000.0;
constexpr double kCanonSubUnitThreshold = 1.0;
constexpr double kCanonIntEps = 1e-6;
constexpr double kCanonMaxExactInt = 1e15;
constexpr size_t kCalcNumFmtBufSize = 48U;

/* Dimensional signature vector for CSS Values Level 4 §10.4 Type Checking */
struct CalcDim {
    int8_t len = 0;
    int8_t pct = 0;
    int8_t angle = 0;
    int8_t time = 0;
    int8_t res = 0;
    int8_t fr = 0;

    bool operator==(const CalcDim&) const noexcept = default;
    bool is_scalar() const noexcept {
        return len == 0 && pct == 0 && angle == 0 && time == 0 && res == 0 && fr == 0;
    }
    bool is_pure_len() const noexcept {
        return len == 1 && pct == 0 && angle == 0 && time == 0 && res == 0 && fr == 0;
    }
    bool is_pure_pct() const noexcept {
        return len == 0 && pct == 1 && angle == 0 && time == 0 && res == 0 && fr == 0;
    }
    bool is_pure_angle() const noexcept {
        return len == 0 && pct == 0 && angle == 1 && time == 0 && res == 0 && fr == 0;
    }
    bool is_pure_time() const noexcept {
        return len == 0 && pct == 0 && angle == 0 && time == 1 && res == 0 && fr == 0;
    }
    bool is_pure_res() const noexcept {
        return len == 0 && pct == 0 && angle == 0 && time == 0 && res == 1 && fr == 0;
    }
    bool is_pure_fr() const noexcept {
        return len == 0 && pct == 0 && angle == 0 && time == 0 && res == 0 && fr == 1;
    }
    CalcDim operator+(const CalcDim& o) const noexcept {
        return CalcDim{static_cast<int8_t>(len + o.len), static_cast<int8_t>(pct + o.pct),
                       static_cast<int8_t>(angle + o.angle), static_cast<int8_t>(time + o.time),
                       static_cast<int8_t>(res + o.res), static_cast<int8_t>(fr + o.fr)};
    }
    CalcDim operator-(const CalcDim& o) const noexcept {
        return CalcDim{static_cast<int8_t>(len - o.len), static_cast<int8_t>(pct - o.pct),
                       static_cast<int8_t>(angle - o.angle), static_cast<int8_t>(time - o.time),
                       static_cast<int8_t>(res - o.res), static_cast<int8_t>(fr - o.fr)};
    }
};

/* Affine algebraic quantity for CSS calc(): px_part + pct_part% or pure scalar/dim */
struct CalcVal {
    double px = 0.0;
    double pct = 0.0;
    CalcDim dim{};
    bool has_deferred = false;
    bool has_pct_operand = false;
    bool has_non_affine_pct = false;
    bool is_none = false;

    bool is_scalar() const noexcept { return !is_none && dim.is_scalar(); }
    bool is_angle() const noexcept { return !is_none && dim.is_pure_angle(); }
    bool is_time() const noexcept { return !is_none && dim.is_pure_time(); }
    bool is_res() const noexcept { return !is_none && dim.is_pure_res(); }
};

bool try_parse_resolution_dppx(std::string_view u, double val, double& out_dppx) noexcept {
    if (u == "dppx" || u == "x") {
        out_dppx = val;
        return true;
    }
    if (u == "dpi") {
        out_dppx = val / kDppxPerDpi;
        return true;
    }
    if (u == "dpcm") {
        out_dppx = (val * kCmPerInch) / kDppxPerDpi;
        return true;
    }
    return false;
}

bool try_parse_math_ident_const(std::string_view kw, double& out_val) noexcept {
    if (kw == "pi") { out_val = kPiConst; return true; }
    if (kw == "-pi") { out_val = -kPiConst; return true; }
    if (kw == "e") { out_val = kEulerConst; return true; }
    if (kw == "-e") { out_val = -kEulerConst; return true; }
    if (kw == "infinity") { out_val = std::numeric_limits<double>::infinity(); return true; }
    if (kw == "-infinity") { out_val = -std::numeric_limits<double>::infinity(); return true; }
    if (kw == "nan") { out_val = std::numeric_limits<double>::quiet_NaN(); return true; }
    return false;
}

CalcDim collapse_pct_to_len(CalcDim d) noexcept {
    return CalcDim{static_cast<int8_t>(d.len + d.pct), 0, d.angle, d.time, d.res, d.fr};
}

CalcDim collapse_pct_to_angle(CalcDim d) noexcept {
    return CalcDim{d.len, 0, static_cast<int8_t>(d.angle + d.pct), d.time, d.res, d.fr};
}

double css_pow_eval(double a, double b) noexcept {
    /* CSS Values 4 Section 10.6: NaN is infectious and pow(+/-1, +/-Inf) is NaN */
    if (std::isnan(a) || std::isnan(b) || (std::fabs(a) == 1.0 && std::isinf(b))) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return std::pow(a, b);
}

bool combine_dims_additive(CalcVal& a,
                           CalcVal& b,
                           bool pct_resolves_to_len,
                           CalcDim& out_dim) noexcept {
    if (a.dim == b.dim) {
        out_dim = a.dim;
        return true;
    }
    if (pct_resolves_to_len) {
        const CalcDim ca = collapse_pct_to_len(a.dim);
        const CalcDim cb = collapse_pct_to_len(b.dim);
        if (ca == cb && (a.dim.pct != 0 || b.dim.pct != 0)) {
            a.dim = ca;
            b.dim = ca;
            a.has_pct_operand = true;
            b.has_pct_operand = true;
            out_dim = ca;
            return true;
        }
    }
    return false;
}

class CalcParser {
public:
    CalcParser(const std::vector<Token>& tokens,
               size_t start,
               size_t end,
               const GravityCssCalcContext& ctx,
               const CssFontMetricHint* metric_hint,
               bool has_size_var = false,
               double size_var_px = 0.0,
               bool pct_resolves_to_len = true)
        : tokens_(tokens),
          pos_(start),
          end_(end),
          ctx_(ctx),
          metric_hint_(metric_hint),
          has_size_var_(has_size_var),
          size_var_px_(size_var_px),
          pct_resolves_to_len_(pct_resolves_to_len) {}

    bool parse_expr(CalcVal& out, int depth, bool allow_none_kw = false) {
        if (depth > kMaxCalcRecursion) return false;
        skip_ws();
        if (allow_none_kw && pos_ < end_ && tokens_[pos_].kind == TokenKind::Ident &&
            ascii_lower(tokens_[pos_].text) == "none") {
            const size_t next = skip_ws_from(pos_ + 1U);
            if (next >= end_ || tokens_[next].kind == TokenKind::Comma ||
                tokens_[next].kind == TokenKind::RightParen ||
                tokens_[next].kind == TokenKind::Eof) {
                pos_ = next;
                out = CalcVal{};
                out.is_none = true;
                return true;
            }
        }
        if (!parse_term(out, depth)) return false;
        while (pos_ < end_) {
            skip_ws();
            if (pos_ >= end_) break;
            if (tokens_[pos_].kind == TokenKind::Delim &&
                (tokens_[pos_].delim == '+' || tokens_[pos_].delim == '-')) {
                const char op = tokens_[pos_].delim;
                ++pos_;
                CalcVal rhs;
                if (!parse_term(rhs, depth)) return false;
                CalcDim unified{};
                if (!combine_dims_additive(out, rhs, pct_resolves_to_len_, unified)) {
                    return false;
                }
                if (op == '+') {
                    out.px += rhs.px;
                    out.pct += rhs.pct;
                } else {
                    out.px -= rhs.px;
                    out.pct -= rhs.pct;
                }
                out.dim = unified;
                out.has_deferred = out.has_deferred || rhs.has_deferred;
                out.has_pct_operand = out.has_pct_operand || rhs.has_pct_operand;
                out.has_non_affine_pct = out.has_non_affine_pct || rhs.has_non_affine_pct;
            } else {
                break;
            }
        }
        return true;
    }

    bool at_end() {
        skip_ws();
        return pos_ >= end_ || tokens_[pos_].kind == TokenKind::Eof;
    }

private:
    size_t skip_ws_from(size_t idx) const noexcept {
        while (idx < end_ && tokens_[idx].kind == TokenKind::Whitespace) ++idx;
        return idx;
    }

    void skip_ws() noexcept { pos_ = skip_ws_from(pos_); }

    double to_px(const CalcVal& v) const noexcept {
        if (!v.has_pct_operand || (v.pct == 0.0 && !std::signbit(v.pct))) {
            return v.px;
        }
        return v.px + (v.pct / kPercentDivisor) * static_cast<double>(ctx_.percentage_basis_px);
    }

    bool pct_unresolved(const CalcVal& v) const noexcept {
        return (v.has_pct_operand || v.dim.pct != 0 || v.pct != 0.0) &&
               ctx_.percentage_basis_px < 0.0F;
    }

    bool parse_term(CalcVal& out, int depth) {
        if (!parse_factor(out, depth)) return false;
        while (pos_ < end_) {
            skip_ws();
            if (pos_ >= end_) break;
            if (tokens_[pos_].kind == TokenKind::Delim &&
                (tokens_[pos_].delim == '*' || tokens_[pos_].delim == '/')) {
                const char op = tokens_[pos_].delim;
                ++pos_;
                CalcVal rhs;
                if (!parse_factor(rhs, depth)) return false;
                if (op == '*') {
                    if (out.is_scalar()) {
                        const double s = out.px;
                        out.px = rhs.dim.is_pure_pct() ? 0.0 : (rhs.px * s);
                        out.pct = rhs.has_pct_operand ? (rhs.pct * s) : 0.0;
                        out.dim = rhs.dim;
                        out.has_deferred = out.has_deferred || rhs.has_deferred;
                        out.has_pct_operand = out.has_pct_operand || rhs.has_pct_operand;
                        out.has_non_affine_pct = out.has_non_affine_pct || rhs.has_non_affine_pct;
                    } else if (rhs.is_scalar()) {
                        out.px = out.dim.is_pure_pct() ? 0.0 : (out.px * rhs.px);
                        out.pct = out.has_pct_operand ? (out.pct * rhs.px) : 0.0;
                        out.has_deferred = out.has_deferred || rhs.has_deferred;
                        out.has_pct_operand = out.has_pct_operand || rhs.has_pct_operand;
                        out.has_non_affine_pct = out.has_non_affine_pct || rhs.has_non_affine_pct;
                    } else {
                        /* Typed arithmetic (CSS Values 4): length * length etc. */
                        const double lv = (out.pct != 0.0 && ctx_.percentage_basis_px >= 0.0F)
                                              ? to_px(out)
                                              : (out.dim.is_pure_pct() ? out.pct : out.px);
                        const double rv = (rhs.pct != 0.0 && ctx_.percentage_basis_px >= 0.0F)
                                              ? to_px(rhs)
                                              : (rhs.dim.is_pure_pct() ? rhs.pct : rhs.px);
                        const bool need_def = (out.pct != 0.0 || rhs.pct != 0.0) &&
                                              ctx_.percentage_basis_px < 0.0F;
                        out.dim = out.dim + rhs.dim;
                        out.px = lv * rv;
                        out.pct = 0.0;
                        out.has_deferred = out.has_deferred || rhs.has_deferred || need_def;
                        out.has_pct_operand = out.has_pct_operand || rhs.has_pct_operand;
                        out.has_non_affine_pct =
                            out.has_non_affine_pct || rhs.has_non_affine_pct || need_def;
                    }
                } else {
                    if (rhs.is_scalar()) {
                        const double den = rhs.px;
                        if (out.dim.is_pure_pct()) {
                            out.px = 0.0;
                        } else {
                            out.px = (out.px == 0.0 && den == 0.0)
                                         ? std::numeric_limits<double>::quiet_NaN()
                                         : (out.px / den);
                        }
                        out.pct = out.has_pct_operand
                                      ? ((out.pct == 0.0 && den == 0.0)
                                             ? std::numeric_limits<double>::quiet_NaN()
                                             : (out.pct / den))
                                      : 0.0;
                        out.has_deferred = out.has_deferred || rhs.has_deferred;
                        out.has_pct_operand = out.has_pct_operand || rhs.has_pct_operand;
                        out.has_non_affine_pct = out.has_non_affine_pct || rhs.has_non_affine_pct;
                    } else {
                        const bool same_nonpct = (out.dim == rhs.dim && !out.dim.is_pure_pct());
                        const bool len_and_pct = pct_resolves_to_len_ &&
                                                 ((out.dim.is_pure_len() && rhs.dim.is_pure_pct()) ||
                                                  (out.dim.is_pure_pct() && rhs.dim.is_pure_len()) ||
                                                  (out.dim.is_pure_pct() && rhs.dim.is_pure_pct()));
                        const bool both_pct = (out.dim.is_pure_pct() && rhs.dim.is_pure_pct());
                        if (both_pct) {
                            const double den = rhs.pct;
                            const double res = (rhs.has_non_affine_pct && rhs.pct == 0.0)
                                                   ? 1.0
                                                   : ((out.pct == 0.0 && den == 0.0)
                                                          ? std::numeric_limits<double>::quiet_NaN()
                                                          : (out.pct / den));
                            out = CalcVal{res, 0.0, CalcDim{},
                                          out.has_deferred || rhs.has_deferred,
                                          out.has_pct_operand || rhs.has_pct_operand,
                                          out.has_non_affine_pct || rhs.has_non_affine_pct};
                        } else if (len_and_pct && ctx_.percentage_basis_px < 0.0F) {
                            out = CalcVal{1.0, 0.0, CalcDim{}, true, true, true};
                        } else if (pct_resolves_to_len_ && ctx_.percentage_basis_px < 0.0F &&
                                   (out.dim.is_pure_pct() || rhs.dim.is_pure_pct())) {
                            const CalcDim out_ld = out.dim.is_pure_pct() ? CalcDim{1, 0, 0, 0, 0, 0} : out.dim;
                            const CalcDim rhs_ld = rhs.dim.is_pure_pct() ? CalcDim{1, 0, 0, 0, 0, 0} : rhs.dim;
                            out = CalcVal{1.0, 0.0, out_ld - rhs_ld, true, true, true};
                        } else if (len_and_pct || same_nonpct ||
                                   (std::fabs(out.pct) < kZeroEpsilon &&
                                    std::fabs(rhs.pct) < kZeroEpsilon) ||
                                   (pct_resolves_to_len_ && ctx_.percentage_basis_px >= 0.0F &&
                                    (out.dim.is_pure_pct() || rhs.dim.is_pure_pct()))) {
                            const CalcDim out_ld =
                                (pct_resolves_to_len_ && out.dim.is_pure_pct())
                                    ? CalcDim{1, 0, 0, 0, 0, 0}
                                    : out.dim;
                            const CalcDim rhs_ld =
                                (pct_resolves_to_len_ && rhs.dim.is_pure_pct())
                                    ? CalcDim{1, 0, 0, 0, 0, 0}
                                    : rhs.dim;
                            const double num = to_px(out);
                            const double den = to_px(rhs);
                            const bool defer_div_zero = (out.has_non_affine_pct || rhs.has_non_affine_pct) &&
                                                        ctx_.percentage_basis_px < 0.0F;
                            const double res = defer_div_zero
                                                   ? 1.0
                                                   : ((num == 0.0 && den == 0.0)
                                                          ? std::numeric_limits<double>::quiet_NaN()
                                                          : (num / den));
                            out = CalcVal{res, 0.0, out_ld - rhs_ld,
                                          out.has_deferred || rhs.has_deferred,
                                          out.has_pct_operand || rhs.has_pct_operand,
                                          out.has_non_affine_pct || rhs.has_non_affine_pct};
                        } else {
                            const double num = out.dim.is_pure_pct() ? out.pct : to_px(out);
                            const double den = rhs.dim.is_pure_pct() ? rhs.pct : to_px(rhs);
                            const bool defer_div_zero = (out.has_non_affine_pct || rhs.has_non_affine_pct) &&
                                                        ctx_.percentage_basis_px < 0.0F;
                            const double res = defer_div_zero
                                                   ? 1.0
                                                   : ((num == 0.0 && den == 0.0)
                                                          ? std::numeric_limits<double>::quiet_NaN()
                                                          : (num / den));
                            out = CalcVal{res, 0.0, out.dim - rhs.dim,
                                          out.has_deferred || rhs.has_deferred,
                                          out.has_pct_operand || rhs.has_pct_operand,
                                          out.has_non_affine_pct || rhs.has_non_affine_pct};
                        }
                    }
                }
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_factor(CalcVal& out, int depth) {
        skip_ws();
        if (pos_ >= end_) return false;
        const Token& t = tokens_[pos_];

        if (t.kind == TokenKind::Delim && (t.delim == '+' || t.delim == '-')) {
            if (t.delim == '+' && pos_ + 1U < end_ && tokens_[pos_ + 1U].kind == TokenKind::Whitespace) {
                return false;
            }
            const double sign = (t.delim == '-') ? -1.0 : 1.0;
            ++pos_;
            if (!parse_factor(out, depth + 1)) return false;
            out.px *= sign;
            if (out.has_pct_operand) out.pct *= sign;
            return true;
        }
        if (t.kind == TokenKind::LeftParen) {
            ++pos_;
            if (!parse_expr(out, depth + 1)) return false;
            skip_ws();
            if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Eof) {
                if (tokens_[pos_].kind != TokenKind::RightParen) return false;
                ++pos_;
            }
            return true;
        }
        if (t.kind == TokenKind::Function) {
            const std::string fn = ascii_lower(t.text);
            ++pos_;
            if (fn == "sibling-index" || fn == "sibling-count") {
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Eof) {
                    if (tokens_[pos_].kind != TokenKind::RightParen) return false;
                    ++pos_;
                }
                const uint32_t raw = (fn == "sibling-index") ? ctx_.sibling_index : ctx_.sibling_count;
                const double val = static_cast<double>(raw > 0U ? raw : 1U);
                out = CalcVal{val, 0.0, CalcDim{}, false, false, false};
                return true;
            }
            std::vector<CalcVal> args;
            std::string round_mode = "nearest";
            bool progress_no_clamp = false;
            if (fn == "calc-mix") {
                struct MixItem {
                    CalcVal val{};
                    CalcVal weight{};
                    bool has_weight = false;
                };
                std::vector<MixItem> items;
                while (pos_ < end_) {
                    skip_ws();
                    if (pos_ >= end_ || tokens_[pos_].kind == TokenKind::RightParen ||
                        tokens_[pos_].kind == TokenKind::Eof || tokens_[pos_].kind == TokenKind::Comma) {
                        return false;
                    }
                    MixItem it;
                    if (!parse_expr(it.val, depth + 1, false)) return false;
                    skip_ws();
                    if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Comma &&
                        tokens_[pos_].kind != TokenKind::RightParen &&
                        tokens_[pos_].kind != TokenKind::Eof) {
                        if (!parse_expr(it.weight, depth + 1, false)) return false;
                        if (!it.weight.dim.is_pure_pct()) return false;
                        it.has_weight = true;
                        skip_ws();
                    }
                    items.push_back(it);
                    if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Comma) {
                        ++pos_;
                        skip_ws();
                        if (pos_ >= end_ || tokens_[pos_].kind == TokenKind::RightParen ||
                            tokens_[pos_].kind == TokenKind::Eof) {
                            return false;
                        }
                        continue;
                    }
                    break;
                }
                if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Eof) {
                    if (tokens_[pos_].kind != TokenKind::RightParen || items.empty()) return false;
                    ++pos_;
                } else if (items.empty()) {
                    return false;
                }
                CalcDim udim = items[0].val.dim;
                bool any_def = false;
                bool all_pct_ops = true;
                bool any_non_aff = false;
                for (size_t k = 0U; k < items.size(); ++k) {
                    if (k > 0U &&
                        !combine_dims_additive(items[0].val, items[k].val, pct_resolves_to_len_, udim)) {
                        return false;
                    }
                    if (items[k].val.has_deferred) any_def = true;
                    if (!items[k].val.has_pct_operand) all_pct_ops = false;
                    if (items[k].val.has_non_affine_pct) any_non_aff = true;
                    if (items[k].has_weight && items[k].weight.has_deferred) any_def = true;
                }
                if (any_def) {
                    out = CalcVal{0.0, 0.0, udim, true, all_pct_ops, any_non_aff};
                    return true;
                }
                std::vector<double> ws(items.size(), 0.0);
                double sum_exp = 0.0;
                size_t miss_cnt = 0U;
                for (size_t k = 0U; k < items.size(); ++k) {
                    if (items[k].has_weight) {
                        const double w = std::clamp(items[k].weight.pct, 0.0, kPercentDivisor);
                        ws[k] = w;
                        sum_exp += w;
                    } else {
                        ++miss_cnt;
                    }
                }
                if (miss_cnt > 0U) {
                    const double rem = std::max(0.0, kPercentDivisor - sum_exp);
                    const double mw = rem / static_cast<double>(miss_cnt);
                    for (size_t k = 0U; k < items.size(); ++k) {
                        if (!items[k].has_weight) ws[k] = mw;
                    }
                }
                double sum_w = 0.0;
                for (const double w : ws) sum_w += w;
                if (sum_w <= kZeroEpsilon) {
                    const bool first_pct = items[0].val.has_pct_operand &&
                                           std::fabs(items[0].val.px) < kZeroEpsilon &&
                                           ctx_.percentage_basis_px < 0.0F;
                    out = CalcVal{0.0, 0.0, items[0].val.dim, false, first_pct, false};
                    return true;
                }
                const double norm = (sum_w > kPercentDivisor) ? sum_w : kPercentDivisor;
                double acc_px = 0.0;
                double acc_pct = 0.0;
                bool res_has_pct = false;
                for (size_t k = 0U; k < items.size(); ++k) {
                    const double f = ws[k] / norm;
                    if (f <= 0.0) continue;
                    const CalcVal& cv = items[k].val;
                    if (cv.is_scalar()) {
                        acc_px += cv.px * f;
                    } else if (ctx_.percentage_basis_px >= 0.0F && pct_resolves_to_len_) {
                        acc_px += to_px(cv) * f;
                    } else {
                        acc_px += cv.px * f;
                        acc_pct += cv.pct * f;
                        if (cv.has_pct_operand) res_has_pct = true;
                    }
                }
                out = CalcVal{acc_px, acc_pct, udim, false, res_has_pct, false};
                return true;
            }
            if (fn == "round") {
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Ident) {
                    const std::string m = ascii_lower(tokens_[pos_].text);
                    if (m == "nearest" || m == "up" || m == "down" || m == "to-zero") {
                        round_mode = m;
                        ++pos_;
                        skip_ws();
                        if (pos_ >= end_ || tokens_[pos_].kind != TokenKind::Comma) return false;
                        ++pos_;
                    }
                }
            } else if (fn == "progress") {
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Ident &&
                    ascii_lower(tokens_[pos_].text) == "no-clamp") {
                    progress_no_clamp = true;
                    ++pos_;
                    skip_ws();
                }
            }
            const bool allow_none = (fn == "clamp");
            while (pos_ < end_) {
                skip_ws();
                if (pos_ >= end_ || tokens_[pos_].kind == TokenKind::RightParen ||
                    tokens_[pos_].kind == TokenKind::Eof || tokens_[pos_].kind == TokenKind::Comma) {
                    return false;
                }
                CalcVal arg;
                if (!parse_expr(arg, depth + 1, allow_none)) return false;
                args.push_back(arg);
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Comma) {
                    ++pos_;
                    skip_ws();
                    if (pos_ >= end_ || tokens_[pos_].kind == TokenKind::RightParen ||
                        tokens_[pos_].kind == TokenKind::Eof) {
                        return false;
                    }
                    continue;
                }
                break;
            }
            if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Eof) {
                if (tokens_[pos_].kind != TokenKind::RightParen || args.empty()) return false;
                ++pos_;
            } else if (args.empty()) {
                return false;
            }
            auto any_deferred = [&]() noexcept {
                for (const CalcVal& cv : args) {
                    if (cv.has_deferred || pct_unresolved(cv)) return true;
                }
                return false;
            };
            if (fn == "calc" && args.size() == 1U) {
                if (args[0].is_none) return false;
                out = args[0];
                return true;
            }
            for (size_t i = 0U; i < args.size(); ++i) {
                if (args[i].is_none && !(fn == "clamp" && (i == 0U || i == 2U))) {
                    return false;
                }
            }
            auto unify_all_args = [&](CalcDim& unified_dim) noexcept -> bool {
                bool set = false;
                CalcVal rep{};
                for (CalcVal& cv : args) {
                    if (cv.is_none) continue;
                    if (!set) {
                        rep = cv;
                        unified_dim = cv.dim;
                        set = true;
                    } else {
                        if (!combine_dims_additive(rep, cv, pct_resolves_to_len_, unified_dim)) {
                            return false;
                        }
                        rep.dim = unified_dim;
                    }
                }
                return set;
            };
            auto all_pure_pct = [&]() noexcept -> bool {
                for (const CalcVal& cv : args) {
                    if (cv.is_none) continue;
                    if (std::fabs(cv.px) >= kZeroEpsilon || !cv.has_pct_operand) return false;
                }
                return true;
            };
            auto val_of = [&](const CalcVal& c) noexcept -> double {
                return c.is_scalar() ? c.px : (all_pure_pct() && ctx_.percentage_basis_px < 0.0F ? c.pct : to_px(c));
            };
            auto any_nan = [&]() noexcept -> bool {
                for (const CalcVal& cv : args) {
                    if (!cv.is_none && (std::isnan(cv.px) || std::isnan(cv.pct))) return true;
                }
                return false;
            };
            if (fn == "min" || fn == "max") {
                CalcDim udim{};
                if (!unify_all_args(udim)) return false;
                if (any_nan()) {
                    out = CalcVal{std::numeric_limits<double>::quiet_NaN(), 0.0, udim,
                                  false, false, false};
                    return true;
                }
                const bool pure_pct_unresolved = all_pure_pct() && ctx_.percentage_basis_px < 0.0F;
                if (pure_pct_unresolved && pct_resolves_to_len_ && args.size() > 1U) {
                    out = args[0];
                    out.dim = udim;
                    out.has_deferred = true;
                    out.has_pct_operand = true;
                    out.has_non_affine_pct = true;
                    return true;
                }
                const bool mixed_unresolved = !pure_pct_unresolved && any_deferred();
                if (mixed_unresolved) {
                    /* Preserve non-finite extrema if present, else defer evaluation to layout */
                    bool saw_dominant_inf = false;
                    CalcVal inf_winner{};
                    for (const CalcVal& cv : args) {
                        const double probe = (cv.pct != 0.0) ? cv.pct : cv.px;
                        if (std::isinf(probe) &&
                            ((fn == "max" && probe > 0.0) || (fn == "min" && probe < 0.0))) {
                            saw_dominant_inf = true;
                            inf_winner = cv;
                            break;
                        }
                    }
                    if (saw_dominant_inf) {
                        out = inf_winner;
                        return true;
                    }
                    out = args[0];
                    out.dim = udim;
                    out.has_deferred = true;
                    out.has_pct_operand = true;
                    out.has_non_affine_pct = true;
                    return true;
                }
                out = args[0];
                out.dim = udim;
                for (size_t i = 1U; i < args.size(); ++i) {
                    const double a = pure_pct_unresolved ? out.pct : val_of(out);
                    const double b = pure_pct_unresolved ? args[i].pct : val_of(args[i]);
                    const bool lt_zero =
                        (a == 0.0 && b == 0.0) && (std::signbit(b) && !std::signbit(a));
                    const bool gt_zero =
                        (a == 0.0 && b == 0.0) && (!std::signbit(b) && std::signbit(a));
                    if ((fn == "min" && (b < a || lt_zero)) ||
                        (fn == "max" && (b > a || gt_zero))) {
                        out = args[i];
                        out.dim = udim;
                    }
                }
                return true;
            }
            if (fn == "clamp" && args.size() == 3U) {
                CalcDim udim{};
                if (!unify_all_args(udim) || args[1].is_none) return false;
                if (any_nan()) {
                    out = CalcVal{std::numeric_limits<double>::quiet_NaN(), 0.0, udim,
                                  false, false, false};
                    return true;
                }
                if (args[0].is_none && args[2].is_none) {
                    out = args[1];
                    out.dim = udim;
                    return true;
                }
                const bool pure_pct_unresolved = all_pure_pct() && ctx_.percentage_basis_px < 0.0F;
                if (pure_pct_unresolved && pct_resolves_to_len_ && !args[0].is_none && !args[2].is_none) {
                    out = args[1];
                    out.dim = udim;
                    out.has_deferred = true;
                    out.has_pct_operand = true;
                    out.has_non_affine_pct = true;
                    return true;
                }
                if (!pure_pct_unresolved && any_deferred()) {
                    out = args[1];
                    out.dim = udim;
                    out.has_deferred = true;
                    out.has_pct_operand = true;
                    out.has_non_affine_pct = true;
                    return true;
                }
                auto css_less = [](double x, double y) noexcept -> bool {
                    if (x < y) return true;
                    return (x == 0.0 && y == 0.0 && std::signbit(x) && !std::signbit(y));
                };
                auto pick_v = [&](const CalcVal& c) noexcept -> double {
                    return pure_pct_unresolved ? c.pct : val_of(c);
                };
                out = args[1];
                if (!args[2].is_none && css_less(pick_v(args[2]), pick_v(out))) {
                    out = args[2];
                }
                if (!args[0].is_none && css_less(pick_v(out), pick_v(args[0]))) {
                    out = args[0];
                }
                out.dim = udim;
                return true;
            }
            if (fn == "abs" && args.size() == 1U) {
                if (pct_unresolved(args[0])) {
                    if (std::fabs(args[0].px) < kZeroEpsilon) {
                        out = args[0];
                        out.pct = std::fabs(args[0].pct);
                        return true;
                    }
                    out = CalcVal{std::fabs(args[0].px), std::fabs(args[0].pct), args[0].dim,
                                  true, true, true};
                } else {
                    const double v = val_of(args[0]);
                    out = CalcVal{std::fabs(v), 0.0, args[0].dim, false, false, false};
                }
                return true;
            }
            if (fn == "sign" && args.size() == 1U) {
                if (pct_unresolved(args[0])) {
                    if (std::fabs(args[0].px) < kZeroEpsilon && args[0].has_pct_operand) {
                        const double p = args[0].pct;
                        const double s = std::isnan(p) ? p : ((p > 0.0) ? 1.0 : ((p < 0.0) ? -1.0 : p));
                        out = CalcVal{s, 0.0, CalcDim{}, true, true, true};
                        return true;
                    }
                    out = CalcVal{1.0, 0.0, CalcDim{}, true, true, true};
                    return true;
                }
                const double v = val_of(args[0]);
                const double s = std::isnan(v) ? v : ((v > 0.0) ? 1.0 : ((v < 0.0) ? -1.0 : v));
                out = CalcVal{s, 0.0, CalcDim{}, args[0].has_deferred,
                              args[0].has_pct_operand, args[0].has_non_affine_pct};
                return true;
            }
            if ((fn == "sin" || fn == "cos" || fn == "tan") && args.size() == 1U) {
                if (!args[0].is_scalar() && !args[0].is_angle()) return false;
                const double rad = args[0].px;
                const double v = (fn == "sin") ? std::sin(rad)
                                               : (fn == "cos" ? std::cos(rad) : std::tan(rad));
                out = CalcVal{v, 0.0, CalcDim{}, args[0].has_deferred, false, false};
                return true;
            }
            if ((fn == "asin" || fn == "acos" || fn == "atan") && args.size() == 1U) {
                if (!args[0].is_scalar()) return false;
                const double x = args[0].px;
                const double v = (fn == "asin") ? std::asin(x)
                                                : (fn == "acos" ? std::acos(x) : std::atan(x));
                CalcDim adim{};
                adim.angle = 1;
                out = CalcVal{v, 0.0, adim, args[0].has_deferred, false, false};
                return true;
            }
            if (fn == "atan2" && args.size() == 2U) {
                CalcDim udim{};
                if (!unify_all_args(udim)) return false;
                CalcDim adim{};
                adim.angle = 1;
                if (any_deferred() && !all_pure_pct()) {
                    out = CalcVal{0.0, 0.0, adim, true, true, true};
                    return true;
                }
                const double y = all_pure_pct() && ctx_.percentage_basis_px < 0.0F ? args[0].pct : val_of(args[0]);
                const double x = all_pure_pct() && ctx_.percentage_basis_px < 0.0F ? args[1].pct : val_of(args[1]);
                out = CalcVal{std::atan2(y, x), 0.0, adim, any_deferred(), false, false};
                return true;
            }
            const bool all_pct_ops = [&]() noexcept {
                for (const CalcVal& cv : args) {
                    if (cv.has_pct_operand) return true;
                }
                return false;
            }();
            const bool any_non_aff = [&]() noexcept {
                for (const CalcVal& cv : args) {
                    if (cv.has_non_affine_pct) return true;
                }
                return false;
            }();
            if (fn == "sqrt" && args.size() == 1U && args[0].is_scalar()) {
                out = CalcVal{std::sqrt(args[0].px), 0.0, CalcDim{}, args[0].has_deferred,
                              args[0].has_pct_operand, args[0].has_deferred || args[0].has_non_affine_pct};
                return true;
            }
            if (fn == "pow" && args.size() == 2U && args[0].is_scalar() && args[1].is_scalar()) {
                const bool def = args[0].has_deferred || args[1].has_deferred;
                out = CalcVal{css_pow_eval(args[0].px, args[1].px), 0.0, CalcDim{}, def,
                              all_pct_ops, def || any_non_aff};
                return true;
            }
            if (fn == "exp" && args.size() == 1U && args[0].is_scalar()) {
                out = CalcVal{std::exp(args[0].px), 0.0, CalcDim{}, args[0].has_deferred,
                              args[0].has_pct_operand, args[0].has_deferred || args[0].has_non_affine_pct};
                return true;
            }
            if (fn == "log" && (args.size() == 1U || args.size() == 2U) && args[0].is_scalar()) {
                const double a = args[0].px;
                double v = std::log(a);
                if (args.size() == 2U) {
                    if (!args[1].is_scalar()) return false;
                    const double b = args[1].px;
                    if (std::isnan(a) || std::isnan(b) || a < 0.0 || b <= 0.0 || b == 1.0) {
                        v = std::numeric_limits<double>::quiet_NaN();
                    } else if (a == 1.0 && std::isfinite(b)) {
                        v = 0.0; /* CSS Values 4: log(1, B) is always +0 for valid finite B */
                    } else {
                        v = std::log(a) / std::log(b);
                    }
                }
                const bool def = any_deferred();
                out = CalcVal{v, 0.0, CalcDim{}, def, all_pct_ops, def || any_non_aff};
                return true;
            }
            if (fn == "hypot") {
                CalcDim udim{};
                if (!unify_all_args(udim)) return false;
                if (any_nan()) {
                    out = CalcVal{std::numeric_limits<double>::quiet_NaN(), 0.0, udim,
                                  false, all_pct_ops, any_non_aff};
                    return true;
                }
                if (any_deferred() && !all_pure_pct()) {
                    out = CalcVal{1.0, 0.0, udim, true, true, true};
                    return true;
                }
                const bool pp = all_pure_pct() && ctx_.percentage_basis_px < 0.0F;
                double acc = pp ? std::fabs(args[0].pct) : std::fabs(val_of(args[0]));
                for (size_t i = 1U; i < args.size(); ++i) {
                    const double v = pp ? args[i].pct : val_of(args[i]);
                    acc = std::hypot(acc, v);
                }
                out = CalcVal{pp ? 0.0 : acc, pp ? acc : 0.0, udim, any_deferred(),
                              all_pct_ops, (pp && args.size() > 1U) || any_non_aff};
                return true;
            }
            if (fn == "progress" && args.size() == 3U) {
                auto is_base_dim = [](const CalcDim& d) noexcept {
                    return d.is_scalar() || d.is_pure_len() || d.is_pure_pct() ||
                           d.is_pure_angle() || d.is_pure_time() || d.is_pure_res();
                };
                for (const CalcVal& cv : args) {
                    if (!is_base_dim(cv.dim)) return false;
                }
                CalcDim udim{};
                if (!unify_all_args(udim)) return false;
                if (any_deferred() && !all_pure_pct()) {
                    out = CalcVal{1.0, 0.0, CalcDim{}, true, true, true};
                    return true;
                }
                const bool pp = all_pure_pct() && ctx_.percentage_basis_px < 0.0F;
                const double val = pp ? args[0].pct : val_of(args[0]);
                const double lo = pp ? args[1].pct : val_of(args[1]);
                const double hi = pp ? args[2].pct : val_of(args[2]);
                const double den = hi - lo;
                const double num = val - lo;
                double p = 0.0;
                if (den == 0.0) {
                    if (progress_no_clamp) {
                        p = (num > 0.0) ? std::numeric_limits<double>::infinity()
                                        : ((num < 0.0) ? -std::numeric_limits<double>::infinity() : 0.0);
                    } else {
                        p = 0.0;
                    }
                } else {
                    p = num / den;
                    if (!progress_no_clamp && !std::isnan(p)) {
                        p = std::clamp(p, 0.0, 1.0);
                    }
                }
                out = CalcVal{p, 0.0, CalcDim{}, any_deferred(), false, false};
                return true;
            }
            if ((fn == "round" || fn == "mod" || fn == "rem") &&
                (args.size() == 1U || args.size() == 2U)) {
                if (args.size() == 1U && (fn != "round" || !args[0].is_scalar())) {
                    return false;
                }
                if (fn != "round" && args.size() != 2U) return false;
                CalcDim udim{};
                if (!unify_all_args(udim)) return false;
                if (any_deferred() && !all_pure_pct()) {
                    out = CalcVal{1.0, 0.0, udim, true, true, true};
                    return true;
                }
                const bool pp = all_pure_pct() && ctx_.percentage_basis_px < 0.0F;
                const double a = pp ? args[0].pct : val_of(args[0]);
                const double raw_b = (args.size() == 2U)
                                         ? (pp ? args[1].pct : val_of(args[1]))
                                         : 1.0;
                double res = 0.0;
                if (std::isnan(a) || std::isnan(raw_b) || raw_b == 0.0) {
                    res = std::numeric_limits<double>::quiet_NaN();
                } else if (fn == "mod") {
                    if (std::isinf(a)) {
                        res = std::numeric_limits<double>::quiet_NaN();
                    } else if (std::isinf(raw_b)) {
                        res = (std::signbit(a) != std::signbit(raw_b))
                                  ? std::numeric_limits<double>::quiet_NaN()
                                  : a;
                    } else {
                        /* CSS Values 4 §10.6.6: exact IEEE-754 remainder shifted to match sign of B */
                        res = std::fmod(a, raw_b);
                        if (res != 0.0 && std::signbit(res) != std::signbit(raw_b)) {
                            res += raw_b;
                        }
                        if (res == 0.0 || res == raw_b) {
                            res = std::signbit(raw_b) ? -0.0 : 0.0;
                        }
                    }
                } else if (fn == "rem") {
                    if (std::isinf(a)) {
                        res = std::numeric_limits<double>::quiet_NaN();
                    } else if (std::isinf(raw_b)) {
                        res = a;
                    } else {
                        /* CSS Values 4 §10.6.6: exact IEEE-754 truncated remainder matching sign of A */
                        res = std::fmod(a, raw_b);
                        if (res == 0.0) {
                            res = std::signbit(a) ? -0.0 : 0.0;
                        }
                    }
                } else {
                    const double b = std::fabs(raw_b);
                    if (std::isinf(a) && std::isinf(b)) {
                        res = std::numeric_limits<double>::quiet_NaN();
                    } else if (std::isinf(b)) {
                        const bool a_neg_z = std::signbit(a);
                        if (round_mode == "up") {
                            res = (a > 0.0) ? std::numeric_limits<double>::infinity()
                                            : (a_neg_z ? -0.0 : 0.0);
                        } else if (round_mode == "down") {
                            res = (a < 0.0) ? -std::numeric_limits<double>::infinity()
                                            : (a_neg_z ? -0.0 : 0.0);
                        } else {
                            res = (a < 0.0 || a_neg_z) ? -0.0 : 0.0;
                        }
                    } else if (std::isinf(a)) {
                        res = a;
                    } else if (std::fmod(a, b) == 0.0) {
                        /* Exact multiple of step B: preserve A and signed zero without division drift */
                        res = a;
                    } else {
                        const double q = a / b;
                        if (round_mode == "up") res = std::ceil(q) * b;
                        else if (round_mode == "down") res = std::floor(q) * b;
                        else if (round_mode == "to-zero") res = std::trunc(q) * b;
                        else res = std::floor(q + 0.5) * b;
                        if (res == 0.0) {
                            res = (a < 0.0 || std::signbit(a)) ? -0.0 : 0.0;
                        }
                    }
                }
                out = CalcVal{pp ? 0.0 : res, pp ? res : 0.0, udim, any_deferred(),
                              args[0].has_pct_operand, false};
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(t.text);
            double cval = 0.0;
            if (try_parse_math_ident_const(kw, cval)) {
                out = CalcVal{cval, 0.0, CalcDim{}, false, false, false};
                ++pos_;
                return true;
            }
            if (kw == "size" && has_size_var_) {
                out = CalcVal{size_var_px_, 0.0, CalcDim{1, 0, 0, 0, 0, 0}, false, false, false};
                ++pos_;
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Number) {
            out = CalcVal{t.number_value, 0.0, CalcDim{}, false, false, false};
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Percentage) {
            out = CalcVal{0.0, t.number_value, CalcDim{0, 1, 0, 0, 0, 0}, false, true, false};
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(t.unit);
            if (u == "s" || u == "ms") {
                const double sec = (u == "ms") ? (t.number_value / kMsPerSec) : t.number_value;
                out = CalcVal{sec, 0.0, CalcDim{0, 0, 0, 1, 0, 0}, false, false, false};
                ++pos_;
                return true;
            }
            double deg = 0.0;
            if (parse_angle_deg(t, deg) && (u == "deg" || u == "rad" || u == "grad" || u == "turn")) {
                out = CalcVal{deg * (kPiConst / kHalfCircleDeg), 0.0,
                              CalcDim{0, 0, 1, 0, 0, 0}, false, false, false};
                ++pos_;
                return true;
            }
            double dppx = 0.0;
            if (try_parse_resolution_dppx(u, t.number_value, dppx)) {
                out = CalcVal{dppx, 0.0, CalcDim{0, 0, 0, 0, 1, 0}, false, false, false};
                ++pos_;
                return true;
            }
            double px = 0.0;
            bool is_fr = false;
            if (!dimension_unit_to_px(u, t.number_value, ctx_, px, is_fr, metric_hint_)) {
                return false;
            }
            if (is_fr) {
                out = CalcVal{px, 0.0, CalcDim{0, 0, 0, 0, 0, 1}, false, false, false};
            } else {
                out = CalcVal{px, 0.0, CalcDim{1, 0, 0, 0, 0, 0}, false, false, false};
            }
            ++pos_;
            return true;
        }
        return false;
    }

    const std::vector<Token>& tokens_;
    size_t pos_;
    size_t end_;
    const GravityCssCalcContext& ctx_;
    const CssFontMetricHint* metric_hint_;
    bool has_size_var_ = false;
    double size_var_px_ = 0.0;
    bool pct_resolves_to_len_ = true;
};

bool evaluate_calc_tokens(const std::vector<Token>& tokens,
                          size_t start,
                          size_t end,
                          const GravityCssCalcContext& ctx,
                          GravityCssLength& out_len,
                          bool* out_is_deferred = nullptr,
                          const CssFontMetricHint* metric_hint = nullptr,
                          bool* out_is_scalar = nullptr,
                          bool pct_resolves_to_len = true) {
    if (out_is_deferred != nullptr) *out_is_deferred = false;
    if (out_is_scalar != nullptr) *out_is_scalar = false;
    CalcParser parser(tokens, start, end, ctx, metric_hint, false, 0.0, pct_resolves_to_len);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_none ||
        v.is_time() || v.is_angle() || v.is_res()) {
        return false;
    }
    const CalcDim collapsed = collapse_pct_to_len(v.dim);
    const bool valid_pct_len_combo =
        pct_resolves_to_len && collapsed.is_pure_len() && (v.dim.pct != 0);
    if (!v.is_scalar() && !v.dim.is_pure_len() && !v.dim.is_pure_pct() && !v.dim.is_pure_fr() &&
        !valid_pct_len_combo) {
        return false;
    }
    if (out_is_scalar != nullptr) *out_is_scalar = v.is_scalar();
    if (v.dim.is_pure_fr()) {
        out_len = GravityCssLength{GRAVITY_LEN_FR, static_cast<float>(v.px), 0.0F};
        return true;
    }
    if ((v.has_non_affine_pct || v.has_deferred) && ctx.percentage_basis_px < 0.0F) {
        if (out_is_deferred != nullptr) *out_is_deferred = true;
        out_len = GravityCssLength{GRAVITY_LEN_CALC, static_cast<float>(v.px), static_cast<float>(v.pct)};
        return true;
    }
    if ((v.has_pct_operand || v.dim.is_pure_pct()) && ctx.percentage_basis_px < 0.0F) {
        if (out_is_deferred != nullptr) *out_is_deferred = true;
    }
    if ((v.dim.is_pure_pct() || (v.dim.is_pure_len() && std::fabs(v.pct) >= kZeroEpsilon)) &&
        !v.has_non_affine_pct && !v.has_deferred &&
        std::isfinite(v.pct) && std::isfinite(v.px) &&
        std::fabs(v.px) < kZeroEpsilon && ctx.percentage_basis_px < 0.0F) {
        out_len = GravityCssLength{GRAVITY_LEN_PERCENT, static_cast<float>(v.pct), 0.0F};
        return true;
    }
    if ((v.pct != 0.0 || v.has_pct_operand || v.dim.is_pure_pct()) && ctx.percentage_basis_px < 0.0F) {
        if (out_is_deferred != nullptr) *out_is_deferred = true;
        if (std::isinf(v.px) && std::isinf(v.pct) && std::signbit(v.px) != std::signbit(v.pct)) {
            out_len = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
            return true;
        }
        out_len = GravityCssLength{GRAVITY_LEN_CALC, static_cast<float>(v.px), static_cast<float>(v.pct)};
        return true;
    }
    const double total_px =
        v.px + (v.pct / kPercentDivisor) * static_cast<double>(std::max(0.0F, ctx.percentage_basis_px));
    out_len = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(total_px), 0.0F};
    return true;
}

bool evaluate_scalar_or_pct_calc(const std::vector<Token>& tokens,
                                 size_t start,
                                 size_t end,
                                 const GravityCssCalcContext& ctx,
                                 bool& out_is_pct,
                                 double& out_val) {
    CalcParser parser(tokens, start, end, ctx, nullptr, false, 0.0, false);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_none) {
        return false;
    }
    if (v.is_scalar()) {
        out_is_pct = false;
        out_val = v.px;
        return std::isfinite(out_val);
    }
    if (v.dim.is_pure_pct() && std::fabs(v.px) < kZeroEpsilon) {
        out_is_pct = true;
        out_val = v.pct;
        return std::isfinite(out_val);
    }
    return false;
}

} /* namespace */

bool evaluate_scalar_or_pct_calc_ex(const std::vector<Token>& tokens,
                                    size_t start,
                                    size_t end,
                                    const GravityCssCalcContext& ctx,
                                    bool allow_nonfinite,
                                    bool allow_pct,
                                    bool& out_is_pct,
                                    double& out_val,
                                    const CssFontMetricHint* metric_hint) {
    const bool pct_len = allow_pct && (ctx.percentage_basis_px >= 0.0F);
    CalcParser parser(tokens, start, end, ctx, metric_hint, false, 0.0, pct_len);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_none) {
        return false;
    }
    if (v.is_scalar()) {
        if (!allow_pct && v.has_pct_operand) return false;
        out_is_pct = false;
        out_val = v.px;
        return allow_nonfinite || std::isfinite(out_val);
    }
    if (allow_pct && pct_len && collapse_pct_to_len(v.dim).is_scalar()) {
        out_is_pct = false;
        out_val = v.px + (v.pct / kPercentDivisor) * static_cast<double>(ctx.percentage_basis_px);
        return allow_nonfinite || std::isfinite(out_val);
    }
    if (allow_pct && v.dim.is_pure_pct() && std::fabs(v.px) < kZeroEpsilon) {
        out_is_pct = true;
        out_val = v.pct;
        return allow_nonfinite || std::isfinite(out_val);
    }
    return false;
}

bool resolve_relative_css_color(const std::vector<Token>& tokens,
                                GravityCssColor current_color,
                                bool prefers_dark,
                                std::array<double, 4>& out_srgb01,
                                GravityCssColor& out_color) {
    size_t s = 0U;
    while (s < tokens.size() && tokens[s].kind == TokenKind::Whitespace) ++s;
    if (s >= tokens.size() || tokens[s].kind != TokenKind::Function) return false;
    const std::string fn = ascii_lower(tokens[s].text);
    size_t p = s + 1U;
    while (p < tokens.size() && tokens[p].kind == TokenKind::Whitespace) ++p;
    const bool is_from = (p < tokens.size() && tokens[p].kind == TokenKind::Ident &&
                          ascii_lower(tokens[p].text) == "from");
    const bool is_color_srgb =
        (fn == "color" && p < tokens.size() && tokens[p].kind == TokenKind::Ident &&
         ascii_lower(tokens[p].text) == "srgb");
    const bool is_color_mix = (fn == "color-mix");
    if (!is_from && !is_color_srgb && !is_color_mix) {
        return false;
    }
    if (!parse_color_function(tokens, s, current_color, prefers_dark, out_color)) {
        return false;
    }
    out_srgb01[0] = static_cast<double>(out_color.r) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
    out_srgb01[1] = static_cast<double>(out_color.g) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
    out_srgb01[2] = static_cast<double>(out_color.b) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
    out_srgb01[3] = static_cast<double>(out_color.a) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
    if (is_color_srgb) {
        size_t cp = p + 1U;
        std::vector<double> vals;
        while (cp < tokens.size() && tokens[cp].kind != TokenKind::RightParen) {
            if (tokens[cp].kind == TokenKind::Whitespace ||
                (tokens[cp].kind == TokenKind::Delim && tokens[cp].delim == '/')) {
                ++cp;
                continue;
            }
            if (tokens[cp].kind == TokenKind::Number) {
                vals.push_back(tokens[cp].number_value);
            } else if (tokens[cp].kind == TokenKind::Percentage) {
                vals.push_back(tokens[cp].number_value / kPercentDivisor);
            } else if (tokens[cp].kind == TokenKind::Ident && ascii_lower(tokens[cp].text) == "none") {
                vals.push_back(0.0);
            } else {
                vals.clear();
                break;
            }
            ++cp;
        }
        if (vals.size() == 3U || vals.size() == 4U) {
            out_srgb01[0] = vals[0];
            out_srgb01[1] = vals[1];
            out_srgb01[2] = vals[2];
            out_srgb01[3] = (vals.size() == 4U) ? clamp_01(vals[3]) : 1.0;
        }
    }
    if (is_color_mix) {
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, s, closed);
        if (closed && args.size() >= 2U) {
            std::string space = "srgb";
            for (const auto& st : split_tokens_by_space(args[0])) {
                if (!st.empty() && st[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(st[0].text);
                    if (kw != "in") space = kw;
                }
            }
            if (space == "srgb") {
                struct MixItem {
                    GravityCssColor col{};
                    double pct = 0.0;
                    bool has_pct = false;
                };
                auto parse_mi = [&](const std::vector<Token>& item, MixItem& out_mi) -> bool {
                    out_mi = MixItem{};
                    std::vector<Token> ct;
                    for (const Token& tk : item) {
                        if (tk.kind == TokenKind::Percentage) {
                            out_mi.pct = tk.number_value;
                            out_mi.has_pct = true;
                        } else if (tk.kind != TokenKind::Whitespace) {
                            ct.push_back(tk);
                        }
                    }
                    return !ct.empty() &&
                           parse_color_with_scheme(ct, current_color, prefers_dark, out_mi.col);
                };
                std::vector<MixItem> items;
                items.reserve(args.size() - 1U);
                bool all_ok = true;
                double sum_spec = 0.0;
                size_t miss_cnt = 0U;
                for (size_t ai = 1U; ai < args.size(); ++ai) {
                    MixItem mi{};
                    if (!parse_mi(args[ai], mi)) {
                        all_ok = false;
                        break;
                    }
                    if (mi.has_pct) sum_spec += mi.pct;
                    else ++miss_cnt;
                    items.push_back(mi);
                }
                if (all_ok && !items.empty()) {
                    if (miss_cnt > 0U) {
                        const double rem = std::max(0.0, kPercentDivisor - sum_spec);
                        const double fill_pct = rem / static_cast<double>(miss_cnt);
                        for (auto& mi : items) {
                            if (!mi.has_pct) mi.pct = fill_pct;
                        }
                    }
                    double sum_p = 0.0;
                    for (const auto& mi : items) sum_p += mi.pct;
                    if (sum_p > 0.0) {
                        const double alpha_mult =
                            (sum_p < kPercentDivisor) ? (sum_p / kPercentDivisor) : 1.0;
                        const double inv255 = 1.0 / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
                        double pr = 0.0, pg = 0.0, pb = 0.0, pa = 0.0;
                        for (const auto& mi : items) {
                            const double w = mi.pct / sum_p;
                            const double a = static_cast<double>(mi.col.a) * inv255;
                            pr += (static_cast<double>(mi.col.r) * inv255) * a * w;
                            pg += (static_cast<double>(mi.col.g) * inv255) * a * w;
                            pb += (static_cast<double>(mi.col.b) * inv255) * a * w;
                            pa += a * w;
                        }
                        if (pa > 0.0) {
                            out_srgb01[0] = pr / pa;
                            out_srgb01[1] = pg / pa;
                            out_srgb01[2] = pb / pa;
                            out_srgb01[3] = pa * alpha_mult;
                        } else {
                            out_srgb01 = {0.0, 0.0, 0.0, 0.0};
                        }
                    }
                }
            }
        }
    }
    return true;
}

bool evaluate_angle_calc_deg(const std::vector<Token>& tokens,
                             size_t start,
                             size_t end,
                             const GravityCssCalcContext& ctx,
                             double& out_deg) {
    CalcParser parser(tokens, start, end, ctx, nullptr, false, 0.0, false);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || !v.is_angle() || v.has_pct_operand) {
        return false;
    }
    out_deg = v.px * (kHalfCircleDeg / kPiConst);
    return true;
}

bool evaluate_time_calc_sec(const std::vector<Token>& tokens,
                            size_t start,
                            size_t end,
                            const GravityCssCalcContext& ctx,
                            double& out_sec) {
    CalcParser parser(tokens, start, end, ctx, nullptr, false, 0.0, false);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || !v.is_time() || v.has_pct_operand) {
        return false;
    }
    out_sec = v.px;
    return true;
}

bool evaluate_resolution_calc_dppx(const std::vector<Token>& tokens,
                                   size_t start,
                                   size_t end,
                                   const GravityCssCalcContext& ctx,
                                   double& out_dppx) {
    CalcParser parser(tokens, start, end, ctx, nullptr, false, 0.0, false);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || !v.is_res() || v.has_pct_operand) {
        return false;
    }
    out_dppx = v.px;
    return true;
}

namespace {

bool trim_token_range(const std::vector<Token>& tokens, size_t& start, size_t& end) noexcept {
    while (start < end && tokens[start].kind == TokenKind::Whitespace) ++start;
    while (end > start && (tokens[end - 1U].kind == TokenKind::Whitespace ||
                           tokens[end - 1U].kind == TokenKind::Eof)) {
        --end;
    }
    return start < end;
}

bool is_calc_size_basis_keyword(std::string_view kw,
                               bool allow_content,
                               bool allow_auto,
                               GravityCssLengthUnit& out_unit,
                               bool& out_is_content) noexcept {
    out_is_content = false;
    if (kw == "auto") {
        if (!allow_auto) return false;
        out_unit = GRAVITY_LEN_AUTO;
        return true;
    }
    if (kw == "min-content") { out_unit = GRAVITY_LEN_MIN_CONTENT; return true; }
    if (kw == "max-content") { out_unit = GRAVITY_LEN_MAX_CONTENT; return true; }
    if (kw == "fit-content") { out_unit = GRAVITY_LEN_FIT_CONTENT; return true; }
    if (kw == "stretch" || kw == "-webkit-fill-available" || kw == "-moz-available") {
        out_unit = GRAVITY_LEN_STRETCH;
        return true;
    }
    if (kw == "content") {
        if (!allow_content) return false;
        out_unit = GRAVITY_LEN_AUTO;
        out_is_content = true;
        return true;
    }
    return false;
}

bool validate_calc_size_impl(const std::vector<Token>& tokens,
                             const GravityCssCalcContext& ctx,
                             bool allow_percentage,
                             bool allow_content,
                             bool allow_auto,
                             bool& out_is_any,
                             bool& out_is_content,
                             GravityCssLength& out_basis,
                             std::vector<Token>& out_expr,
                             std::vector<CalcSizeStep>* out_steps,
                             int depth) {
    if (depth > kMaxCalcRecursion) return false;
    size_t s = 0U;
    size_t e = tokens.size();
    if (!trim_token_range(tokens, s, e) || e - s < 4U) return false;
    if (tokens[s].kind != TokenKind::Function || ascii_lower(tokens[s].text) != "calc-size" ||
        tokens[e - 1U].kind != TokenKind::RightParen) {
        return false;
    }
    const std::vector<Token> inner(tokens.begin() + static_cast<ptrdiff_t>(s + 1U),
                                   tokens.begin() + static_cast<ptrdiff_t>(e - 1U));
    const auto args = split_tokens_by_comma(inner);
    if (args.size() != 2U) return false;

    size_t bs = 0U;
    size_t be = args[0].size();
    if (!trim_token_range(args[0], bs, be)) return false;
    const std::vector<Token> basis_toks(args[0].begin() + static_cast<ptrdiff_t>(bs),
                                        args[0].begin() + static_cast<ptrdiff_t>(be));

    size_t es = 0U;
    size_t ee = args[1].size();
    if (!trim_token_range(args[1], es, ee)) return false;
    out_expr.assign(args[1].begin() + static_cast<ptrdiff_t>(es),
                    args[1].begin() + static_cast<ptrdiff_t>(ee));

    out_is_any = false;
    out_is_content = false;
    out_basis = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    bool direct_basis_is_any = false;
    bool is_nested = false;
    if (basis_toks.size() == 1U && basis_toks[0].kind == TokenKind::Ident) {
        const std::string kw = ascii_lower(basis_toks[0].text);
        GravityCssLengthUnit kw_unit = GRAVITY_LEN_AUTO;
        if (kw == "any") {
            out_is_any = true;
            direct_basis_is_any = true;
        } else if (is_calc_size_basis_keyword(kw, allow_content, allow_auto, kw_unit, out_is_content)) {
            out_basis = GravityCssLength{kw_unit, 0.0F, 0.0F};
        } else {
            return false;
        }
    } else if (basis_toks[0].kind == TokenKind::Function &&
               ascii_lower(basis_toks[0].text) == "calc-size") {
        bool nested_any = false;
        bool nested_content = false;
        GravityCssLength nested_basis{};
        std::vector<Token> nested_expr;
        if (!validate_calc_size_impl(basis_toks, ctx, allow_percentage, allow_content, allow_auto,
                                     nested_any, nested_content, nested_basis, nested_expr,
                                     out_steps, depth + 1)) {
            return false;
        }
        is_nested = true;
        out_is_any = nested_any;
        out_is_content = nested_content;
        out_basis = nested_basis;
    } else {
        /* CSS Values 5: <calc-size-basis> excludes bare unitless <number> such as 0 */
        if (basis_toks.size() == 1U && basis_toks[0].kind == TokenKind::Number) {
            return false;
        }
        bool is_def = false;
        if (!parse_length_or_deferred_calc(basis_toks, ctx, false, out_basis, is_def)) {
            return false;
        }
        if (!allow_percentage &&
            (out_basis.unit == GRAVITY_LEN_PERCENT || out_basis.unit == GRAVITY_LEN_CALC)) {
            return false;
        }
    }

    if (!allow_percentage) {
        for (const Token& t : out_expr) {
            if (t.kind == TokenKind::Percentage) return false;
        }
    }
    /* Inside calc-size(basis, expr), 'size' keyword is valid whenever direct basis != 'any' */
    CalcParser parser(out_expr, 0U, out_expr.size(), ctx, nullptr, !direct_basis_is_any, 100.0,
                      allow_percentage);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_none ||
        (!v.dim.is_pure_len() && (!allow_percentage || !v.dim.is_pure_pct()))) {
        return false;
    }
    if (out_steps != nullptr) {
        CalcSizeStep step;
        step.is_any = direct_basis_is_any;
        step.is_content = is_nested ? false : out_is_content;
        step.basis = is_nested ? GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F} : out_basis;
        step.expr_tokens = out_expr;
        out_steps->push_back(std::move(step));
    }
    return true;
}

} /* namespace */

bool validate_calc_size_tokens(const std::vector<Token>& tokens,
                               bool allow_percentage,
                               bool allow_content,
                               bool allow_auto) {
    GravityCssCalcContext ctx{};
    ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    ctx.font_px = ctx.root_font_px;
    ctx.percentage_basis_px = static_cast<float>(kPercentDivisor);
    bool dummy_any = false;
    bool dummy_content = false;
    GravityCssLength dummy_basis{};
    std::vector<Token> dummy_expr;
    return validate_calc_size_impl(tokens, ctx, allow_percentage, allow_content, allow_auto,
                                   dummy_any, dummy_content, dummy_basis, dummy_expr, nullptr, 0);
}

bool extract_calc_size_parts(const std::vector<Token>& tokens,
                             const GravityCssCalcContext& ctx,
                             bool& out_is_any,
                             GravityCssLength& out_basis,
                             std::vector<Token>& out_expr_tokens,
                             bool allow_content,
                             bool allow_auto,
                             std::vector<CalcSizeStep>* out_steps) {
    if (out_steps != nullptr) out_steps->clear();
    bool dummy_content = false;
    return validate_calc_size_impl(tokens, ctx, true, allow_content, allow_auto, out_is_any,
                                   dummy_content, out_basis, out_expr_tokens, out_steps, 0);
}

bool evaluate_calc_size_expr(const std::vector<Token>& expr_tokens,
                             const GravityCssCalcContext& ctx,
                             bool has_size,
                             double size_px,
                             double& out_px,
                             bool* out_has_deferred_pct) {
    if (out_has_deferred_pct != nullptr) *out_has_deferred_pct = false;
    CalcParser parser(expr_tokens, 0U, expr_tokens.size(), ctx, nullptr, has_size, size_px, true);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_none ||
        (!v.dim.is_pure_len() && !v.dim.is_pure_pct())) {
        return false;
    }
    if (out_has_deferred_pct != nullptr &&
        (v.pct != 0.0 || v.has_pct_operand || v.has_deferred) &&
        ctx.percentage_basis_px < 0.0F) {
        *out_has_deferred_pct = true;
    }
    out_px = v.px + (v.pct / kPercentDivisor) * static_cast<double>(std::max(0.0F, ctx.percentage_basis_px));
    return true;
}

namespace {

enum class AstKind : uint8_t {
    Number,
    Dimension,
    NoneKw,
    Negate,
    Invert,
    Sum,
    Product,
    Func,
    SiblingFn,
    SizeKw,
};

struct AstNode {
    AstKind kind = AstKind::Number;
    double val = 0.0;
    std::string unit; /* "", "%", "px", "em", "deg", "s", "dppx", "fr", ... */
    std::string name; /* function name */
    std::string round_mode;
    bool is_count = false;
    bool is_explicit_zero_keep = false;
    CalcDim dim{};
    std::vector<std::shared_ptr<const AstNode>> args;
};

using AstPtr = std::shared_ptr<const AstNode>;

bool is_canonical_spec_unit(std::string_view unit) noexcept {
    return unit.empty() || unit == "px" || unit == "deg" || unit == "s" || unit == "dppx";
}

std::string fmt_ast_number(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return (v > 0.0) ? "infinity" : "-infinity";
    constexpr double kZeroSnapEps = 1e-12;
    if (std::fabs(v) < kZeroSnapEps) return std::signbit(v) ? "-0" : "0";
    const double round_scale =
        (std::fabs(v) < kCanonSubUnitThreshold) ? kCanonSubUnitRoundScale : kCanonUnitRoundScale;
    const double rv = std::round(v * round_scale) / round_scale;
    if (std::fabs(rv) < kCanonIntEps) return "0";
    if (std::fabs(rv - std::round(rv)) < kCanonIntEps && std::fabs(rv) < kCanonMaxExactInt) {
        return std::to_string(static_cast<long long>(std::llround(rv)));
    }
    char buf[kCalcNumFmtBufSize];
    const int n = std::snprintf(buf, sizeof(buf), "%.6g", rv);
    return (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string("0");
}

bool abs_unit_to_px(std::string_view u, double v, double& out_px) noexcept {
    const double dpi = static_cast<double>(GRAVITY_CSS_DPI_BASE);
    if (u == "px") { out_px = v; return true; }
    if (u == "in") { out_px = v * dpi; return true; }
    if (u == "pt") { out_px = v * dpi / static_cast<double>(GRAVITY_CSS_POINTS_PER_INCH); return true; }
    if (u == "pc") { out_px = v * dpi / static_cast<double>(GRAVITY_CSS_PICAS_PER_INCH); return true; }
    if (u == "cm") {
        out_px = v * dpi * static_cast<double>(GRAVITY_CSS_CM_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_CM_PER_INCH_NUM);
        return true;
    }
    if (u == "mm") {
        out_px = v * dpi * static_cast<double>(GRAVITY_CSS_MM_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_MM_PER_INCH_NUM);
        return true;
    }
    if (u == "q") {
        out_px = v * dpi * static_cast<double>(GRAVITY_CSS_Q_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_Q_PER_INCH_NUM);
        return true;
    }
    return false;
}

bool is_relative_length_unit_name(std::string_view u) noexcept {
    static constexpr std::array<std::string_view, 37> kRelUnits = {{
        "em", "ex", "cap", "ch", "ic", "lh",
        "rem", "rex", "rcap", "rch", "ric", "rlh",
        "vw", "vh", "vi", "vb", "vmin", "vmax",
        "svw", "svh", "svi", "svb", "svmin", "svmax",
        "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax",
        "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax",
        "cqw"
    }};
    for (std::string_view r : kRelUnits) {
        if (u == r) return true;
    }
    return u == "cqh" || u == "cqi" || u == "cqb" || u == "cqmin" || u == "cqmax";
}

bool combine_ast_dims(const CalcDim& a,
                      const CalcDim& b,
                      bool pct_resolves_to_len,
                      CalcDim& out_dim,
                      bool& out_mixed_pct_len,
                      bool pct_resolves_to_angle = false) noexcept {
    if (a == b) {
        out_dim = a;
        return true;
    }
    if (pct_resolves_to_len) {
        const CalcDim ca = collapse_pct_to_len(a);
        const CalcDim cb = collapse_pct_to_len(b);
        if (ca == cb && (a.pct != 0 || b.pct != 0)) {
            out_dim = ca;
            out_mixed_pct_len = true;
            return true;
        }
    }
    if (pct_resolves_to_angle) {
        const CalcDim ca = collapse_pct_to_angle(a);
        const CalcDim cb = collapse_pct_to_angle(b);
        if (ca == cb && (a.pct != 0 || b.pct != 0)) {
            out_dim = ca;
            out_mixed_pct_len = true;
            return true;
        }
    }
    return false;
}

AstPtr make_num_ast(double v) {
    auto n = std::make_shared<AstNode>();
    n->kind = AstKind::Number;
    n->val = v;
    n->dim = CalcDim{};
    return n;
}

AstPtr make_dim_ast(double v, std::string unit, CalcDim d) {
    if (unit == "%" && v == 0.0 && std::signbit(v)) {
        v = 0.0;
    }
    auto n = std::make_shared<AstNode>();
    n->kind = AstKind::Dimension;
    n->val = v;
    n->unit = std::move(unit);
    n->dim = d;
    return n;
}

std::string dim_canonical_unit(const CalcDim& d) {
    if (d.is_scalar()) return "";
    if (d.is_pure_len()) return "px";
    if (d.is_pure_pct()) return "%";
    if (d.is_pure_angle()) return "deg";
    if (d.is_pure_time()) return "s";
    if (d.is_pure_res()) return "dppx";
    if (d.is_pure_fr()) return "fr";
    return "px";
}

class CalcAstParser {
public:
    CalcAstParser(const std::vector<Token>& tokens,
                  size_t start,
                  size_t end,
                  bool pct_to_len,
                  const GravityCssCalcContext* resolve_ctx = nullptr,
                  const CssFontMetricHint* metric_hint = nullptr,
                  bool allow_size_kw = false,
                  bool pct_to_angle = false)
        : tokens_(tokens),
          pos_(start),
          end_(end),
          pct_to_len_(pct_to_len),
          pct_to_angle_(pct_to_angle),
          resolve_ctx_(resolve_ctx),
          metric_hint_(metric_hint),
          allow_size_kw_(allow_size_kw) {}

    bool parse_expr(AstPtr& out, int depth, bool allow_none = false) {
        if (depth > kMaxCalcRecursion) return false;
        skip_ws();
        if (allow_none && pos_ < end_ && tokens_[pos_].kind == TokenKind::Ident &&
            ascii_lower(tokens_[pos_].text) == "none") {
            const size_t next = skip_ws_from(pos_ + 1U);
            if (next >= end_ || tokens_[next].kind == TokenKind::Comma ||
                tokens_[next].kind == TokenKind::RightParen ||
                tokens_[next].kind == TokenKind::Eof) {
                pos_ = next;
                auto n = std::make_shared<AstNode>();
                n->kind = AstKind::NoneKw;
                out = n;
                return true;
            }
        }
        if (!parse_term(out, depth)) return false;
        std::vector<AstPtr> terms;
        terms.push_back(out);
        CalcDim running_dim = out->dim;
        while (pos_ < end_) {
            skip_ws();
            if (pos_ >= end_) break;
            if (tokens_[pos_].kind == TokenKind::Delim &&
                (tokens_[pos_].delim == '+' || tokens_[pos_].delim == '-')) {
                const char op = tokens_[pos_].delim;
                ++pos_;
                AstPtr rhs;
                if (!parse_term(rhs, depth)) return false;
                if (!combine_ast_dims(running_dim, rhs->dim, pct_to_len_, running_dim, saw_pct_operand_, pct_to_angle_)) {
                    return false;
                }
                if (op == '-') {
                    auto neg = std::make_shared<AstNode>();
                    neg->kind = AstKind::Negate;
                    neg->dim = rhs->dim;
                    neg->args.push_back(rhs);
                    rhs = neg;
                }
                terms.push_back(rhs);
            } else {
                break;
            }
        }
        if (terms.size() == 1U) {
            out = terms[0];
            return true;
        }
        auto sum = std::make_shared<AstNode>();
        sum->kind = AstKind::Sum;
        sum->dim = running_dim;
        sum->args = std::move(terms);
        out = sum;
        return true;
    }

    bool at_end() {
        skip_ws();
        return pos_ >= end_ || tokens_[pos_].kind == TokenKind::Eof;
    }

    bool saw_pct_operand() const noexcept { return saw_pct_operand_; }

private:
    size_t skip_ws_from(size_t idx) const noexcept {
        while (idx < end_ && tokens_[idx].kind == TokenKind::Whitespace) ++idx;
        return idx;
    }
    void skip_ws() noexcept { pos_ = skip_ws_from(pos_); }

    bool parse_term(AstPtr& out, int depth) {
        if (!parse_factor(out, depth)) return false;
        std::vector<AstPtr> factors;
        factors.push_back(out);
        CalcDim cur_dim = out->dim;
        while (pos_ < end_) {
            skip_ws();
            if (pos_ >= end_) break;
            if (tokens_[pos_].kind == TokenKind::Delim &&
                (tokens_[pos_].delim == '*' || tokens_[pos_].delim == '/')) {
                const char op = tokens_[pos_].delim;
                ++pos_;
                AstPtr rhs;
                if (!parse_factor(rhs, depth)) return false;
                if (op == '*') {
                    cur_dim = cur_dim + rhs->dim;
                    factors.push_back(rhs);
                } else {
                    if (pct_to_len_ && ((cur_dim.is_pure_len() && rhs->dim.is_pure_pct()) ||
                                        (cur_dim.is_pure_pct() && rhs->dim.is_pure_len()))) {
                        cur_dim = CalcDim{};
                        saw_pct_operand_ = true;
                    } else {
                        cur_dim = cur_dim - rhs->dim;
                    }
                    auto inv = std::make_shared<AstNode>();
                    inv->kind = AstKind::Invert;
                    inv->dim = CalcDim{} - rhs->dim;
                    inv->args.push_back(rhs);
                    factors.push_back(inv);
                }
            } else {
                break;
            }
        }
        if (factors.size() == 1U) {
            out = factors[0];
            return true;
        }
        auto prod = std::make_shared<AstNode>();
        prod->kind = AstKind::Product;
        prod->dim = cur_dim;
        prod->args = std::move(factors);
        out = prod;
        return true;
    }

    bool parse_factor(AstPtr& out, int depth) {
        skip_ws();
        if (pos_ >= end_) return false;
        const Token& t = tokens_[pos_];

        if (t.kind == TokenKind::Delim && (t.delim == '+' || t.delim == '-')) {
            if (t.delim == '+' && pos_ + 1U < end_ && tokens_[pos_ + 1U].kind == TokenKind::Whitespace) {
                return false;
            }
            const bool is_neg = (t.delim == '-');
            ++pos_;
            AstPtr inner;
            if (!parse_factor(inner, depth + 1)) return false;
            if (!is_neg) {
                out = inner;
                return true;
            }
            auto neg = std::make_shared<AstNode>();
            neg->kind = AstKind::Negate;
            neg->dim = inner->dim;
            neg->args.push_back(inner);
            out = neg;
            return true;
        }
        if (t.kind == TokenKind::LeftParen) {
            ++pos_;
            if (!parse_expr(out, depth + 1)) return false;
            skip_ws();
            if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Eof) {
                if (tokens_[pos_].kind != TokenKind::RightParen) return false;
                ++pos_;
            }
            return true;
        }
        if (t.kind == TokenKind::Function) {
            const std::string fn = ascii_lower(t.text);
            if (!is_css_math_function_name(fn)) return false;
            ++pos_;
            if (fn == "sibling-index" || fn == "sibling-count") {
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Eof) {
                    if (tokens_[pos_].kind != TokenKind::RightParen) return false;
                    ++pos_;
                }
                if (resolve_ctx_ != nullptr) {
                    const uint32_t raw = (fn == "sibling-index") ? resolve_ctx_->sibling_index
                                                                 : resolve_ctx_->sibling_count;
                    out = make_num_ast(static_cast<double>(raw > 0U ? raw : 1U));
                    return true;
                }
                auto sn = std::make_shared<AstNode>();
                sn->kind = AstKind::SiblingFn;
                sn->name = fn;
                sn->is_count = (fn == "sibling-count");
                sn->dim = CalcDim{};
                out = sn;
                return true;
            }
            std::string round_mode;
            if (fn == "round") {
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Ident) {
                    const std::string m = ascii_lower(tokens_[pos_].text);
                    if (m == "nearest" || m == "up" || m == "down" || m == "to-zero") {
                        round_mode = m;
                        ++pos_;
                        skip_ws();
                        if (pos_ >= end_ || tokens_[pos_].kind != TokenKind::Comma) return false;
                        ++pos_;
                    }
                }
            } else if (fn == "calc-mix") {
                std::vector<AstPtr> mix_args;
                CalcDim udim{};
                bool has_dim = false;
                bool local_saw_pct = false;
                while (pos_ < end_) {
                    skip_ws();
                    if (pos_ >= end_ || tokens_[pos_].kind == TokenKind::RightParen ||
                        tokens_[pos_].kind == TokenKind::Eof || tokens_[pos_].kind == TokenKind::Comma) {
                        return false;
                    }
                    AstPtr val_ast;
                    if (!parse_expr(val_ast, depth + 1, false)) return false;
                    if (!has_dim) {
                        udim = val_ast->dim;
                        has_dim = true;
                    } else if (!combine_ast_dims(udim, val_ast->dim, pct_to_len_, udim, local_saw_pct, pct_to_angle_)) {
                        return false;
                    }
                    AstPtr w_ast;
                    skip_ws();
                    if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Comma &&
                        tokens_[pos_].kind != TokenKind::RightParen &&
                        tokens_[pos_].kind != TokenKind::Eof) {
                        const bool is_fn_w = (tokens_[pos_].kind == TokenKind::Function);
                        const std::string w_fn_name =
                            is_fn_w ? ascii_lower(tokens_[pos_].text) : std::string{};
                        const bool saved_mix_pct = saw_pct_operand_;
                        if (!parse_expr(w_ast, depth + 1, false)) return false;
                        saw_pct_operand_ = saved_mix_pct;
                        if (!w_ast->dim.is_pure_pct()) return false;
                        if (is_fn_w && resolve_ctx_ == nullptr) {
                            auto wrap = std::make_shared<AstNode>();
                            wrap->kind = AstKind::Func;
                            wrap->name = w_fn_name;
                            wrap->dim = w_ast->dim;
                            wrap->args = {w_ast};
                            w_ast = wrap;
                        } else if (!is_fn_w && w_ast->kind == AstKind::Dimension &&
                                   w_ast->unit == "%" &&
                                   (w_ast->val < 0.0 || w_ast->val > kPercentDivisor)) {
                            return false;
                        } else if (resolve_ctx_ != nullptr && w_ast->kind == AstKind::Dimension &&
                                   w_ast->unit == "%" && std::isfinite(w_ast->val)) {
                            w_ast = make_dim_ast(std::clamp(w_ast->val, 0.0, kPercentDivisor), "%", w_ast->dim);
                        }
                        skip_ws();
                    } else {
                        auto nw = std::make_shared<AstNode>();
                        nw->kind = AstKind::NoneKw;
                        w_ast = nw;
                    }
                    mix_args.push_back(std::move(val_ast));
                    mix_args.push_back(std::move(w_ast));
                    if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Comma) {
                        ++pos_;
                        skip_ws();
                        if (pos_ >= end_ || tokens_[pos_].kind == TokenKind::RightParen ||
                            tokens_[pos_].kind == TokenKind::Eof) {
                            return false;
                        }
                        continue;
                    }
                    break;
                }
                if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Eof) {
                    if (tokens_[pos_].kind != TokenKind::RightParen || mix_args.empty()) return false;
                    ++pos_;
                } else if (mix_args.empty()) {
                    return false;
                }
                auto mix_node = std::make_shared<AstNode>();
                mix_node->kind = AstKind::Func;
                mix_node->name = "calc-mix";
                mix_node->dim = udim;
                mix_node->args = std::move(mix_args);
                out = mix_node;
                saw_pct_operand_ = saw_pct_operand_ || local_saw_pct;
                return true;
            }
            if (fn == "progress") {
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Ident &&
                    ascii_lower(tokens_[pos_].text) == "no-clamp") {
                    round_mode = "no-clamp";
                    ++pos_;
                    skip_ws();
                }
            }
            const bool saved_saw_pct = saw_pct_operand_;
            if (fn == "progress") saw_pct_operand_ = false;
            const bool allow_none = (fn == "clamp");
            std::vector<AstPtr> args;
            while (pos_ < end_) {
                skip_ws();
                if (pos_ >= end_ || tokens_[pos_].kind == TokenKind::RightParen ||
                    tokens_[pos_].kind == TokenKind::Eof || tokens_[pos_].kind == TokenKind::Comma) {
                    return false;
                }
                AstPtr arg;
                if (!parse_expr(arg, depth + 1, allow_none)) return false;
                args.push_back(arg);
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Comma) {
                    ++pos_;
                    skip_ws();
                    if (pos_ >= end_ || tokens_[pos_].kind == TokenKind::RightParen ||
                        tokens_[pos_].kind == TokenKind::Eof) {
                        return false;
                    }
                    continue;
                }
                break;
            }
            if (fn == "progress") {
                bool all_pure_pct_args = (args.size() == 3U);
                for (const AstPtr& pa : args) {
                    if (!pa->dim.is_pure_pct()) { all_pure_pct_args = false; break; }
                }
                saw_pct_operand_ = all_pure_pct_args ? saved_saw_pct : (saved_saw_pct || saw_pct_operand_);
            }
            if (pos_ < end_ && tokens_[pos_].kind != TokenKind::Eof) {
                if (tokens_[pos_].kind != TokenKind::RightParen || args.empty()) return false;
                ++pos_;
            } else if (args.empty()) {
                return false;
            }
            if (fn == "calc") {
                if (args.size() != 1U || args[0]->kind == AstKind::NoneKw) return false;
                out = args[0];
                return true;
            }
            for (size_t i = 0U; i < args.size(); ++i) {
                if (args[i]->kind == AstKind::NoneKw && !(fn == "clamp" && (i == 0U || i == 2U))) {
                    return false;
                }
            }
            auto unify_args = [&](CalcDim& out_d) -> bool {
                bool has = false;
                for (const AstPtr& a : args) {
                    if (a->kind == AstKind::NoneKw) continue;
                    if (!has) { out_d = a->dim; has = true; }
                    else if (!combine_ast_dims(out_d, a->dim, pct_to_len_, out_d, saw_pct_operand_, pct_to_angle_)) {
                        return false;
                    }
                }
                return has;
            };
            CalcDim res_dim{};
            if (fn == "min" || fn == "max" || fn == "hypot") {
                if (!unify_args(res_dim)) return false;
            } else if (fn == "clamp") {
                if (args.size() != 3U || args[1]->kind == AstKind::NoneKw || !unify_args(res_dim)) {
                    return false;
                }
            } else if (fn == "abs") {
                if (args.size() != 1U) return false;
                res_dim = args[0]->dim;
            } else if (fn == "sign") {
                if (args.size() != 1U) return false;
                res_dim = CalcDim{};
            } else if (fn == "sin" || fn == "cos" || fn == "tan") {
                if (args.size() != 1U || (!args[0]->dim.is_scalar() && !args[0]->dim.is_pure_angle())) {
                    return false;
                }
                res_dim = CalcDim{};
            } else if (fn == "asin" || fn == "acos" || fn == "atan") {
                if (args.size() != 1U || !args[0]->dim.is_scalar()) return false;
                res_dim.angle = 1;
            } else if (fn == "atan2") {
                CalcDim dummy{};
                if (args.size() != 2U || !unify_args(dummy)) return false;
                res_dim.angle = 1;
            } else if (fn == "sqrt" || fn == "exp") {
                if (args.size() != 1U || !args[0]->dim.is_scalar()) return false;
                res_dim = CalcDim{};
            } else if (fn == "pow") {
                if (args.size() != 2U || !args[0]->dim.is_scalar() || !args[1]->dim.is_scalar()) {
                    return false;
                }
                res_dim = CalcDim{};
            } else if (fn == "log") {
                if ((args.size() != 1U && args.size() != 2U) || !args[0]->dim.is_scalar() ||
                    (args.size() == 2U && !args[1]->dim.is_scalar())) {
                    return false;
                }
                res_dim = CalcDim{};
            } else if (fn == "round" || fn == "mod" || fn == "rem") {
                if ((args.size() != 1U && args.size() != 2U) ||
                    (fn != "round" && args.size() != 2U) ||
                    (args.size() == 1U && !args[0]->dim.is_scalar()) ||
                    !unify_args(res_dim)) {
                    return false;
                }
            } else if (fn == "progress") {
                auto is_base_dim = [](const CalcDim& d) noexcept {
                    return d.is_scalar() || d.is_pure_len() || d.is_pure_pct() ||
                           d.is_pure_angle() || d.is_pure_time() || d.is_pure_res();
                };
                for (const AstPtr& a : args) {
                    if (!is_base_dim(a->dim)) return false;
                }
                CalcDim dummy{};
                if (args.size() != 3U || !unify_args(dummy)) return false;
                res_dim = CalcDim{};
            } else {
                return false;
            }
            auto fn_node = std::make_shared<AstNode>();
            fn_node->kind = AstKind::Func;
            fn_node->name = fn;
            fn_node->round_mode = round_mode;
            fn_node->args = std::move(args);
            fn_node->dim = res_dim;
            out = fn_node;
            return true;
        }
        if (t.kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(t.text);
            double cv = 0.0;
            if (try_parse_math_ident_const(kw, cv)) {
                out = make_num_ast(cv);
                ++pos_;
                return true;
            }
            if (allow_size_kw_ && kw == "size") {
                auto sz = std::make_shared<AstNode>();
                sz->kind = AstKind::SizeKw;
                sz->dim = CalcDim{1, 0, 0, 0, 0, 0};
                out = sz;
                ++pos_;
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Number) {
            out = make_num_ast(t.number_value);
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Percentage) {
            saw_pct_operand_ = true;
            out = make_dim_ast(t.number_value, "%", CalcDim{0, 1, 0, 0, 0, 0});
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(t.unit);
            double v = 0.0;
            if (abs_unit_to_px(u, t.number_value, v)) {
                out = make_dim_ast(v, "px", CalcDim{1, 0, 0, 0, 0, 0});
                ++pos_;
                return true;
            }
            if (is_relative_length_unit_name(u)) {
                if (resolve_ctx_ != nullptr) {
                    double px = 0.0;
                    bool is_fr = false;
                    if (!dimension_unit_to_px(u, t.number_value, *resolve_ctx_, px, is_fr,
                                              metric_hint_)) {
                        return false;
                    }
                    out = make_dim_ast(px, is_fr ? "fr" : "px",
                                       is_fr ? CalcDim{0, 0, 0, 0, 0, 1} : CalcDim{1, 0, 0, 0, 0, 0});
                } else {
                    out = make_dim_ast(t.number_value, u, CalcDim{1, 0, 0, 0, 0, 0});
                }
                ++pos_;
                return true;
            }
            if (u == "s" || u == "ms") {
                const double sec = (u == "ms") ? (t.number_value / kMsPerSec) : t.number_value;
                out = make_dim_ast(sec, "s", CalcDim{0, 0, 0, 1, 0, 0});
                ++pos_;
                return true;
            }
            double deg = 0.0;
            if (parse_angle_deg(t, deg) &&
                (u == "deg" || u == "rad" || u == "grad" || u == "turn")) {
                out = make_dim_ast(deg, "deg", CalcDim{0, 0, 1, 0, 0, 0});
                ++pos_;
                return true;
            }
            double dppx = 0.0;
            if (try_parse_resolution_dppx(u, t.number_value, dppx)) {
                out = make_dim_ast(dppx, "dppx", CalcDim{0, 0, 0, 0, 1, 0});
                ++pos_;
                return true;
            }
            if (u == "fr") {
                out = make_dim_ast(t.number_value, "fr", CalcDim{0, 0, 0, 0, 0, 1});
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }

    const std::vector<Token>& tokens_;
    size_t pos_;
    size_t end_;
    bool pct_to_len_ = true;
    bool pct_to_angle_ = false;
    const GravityCssCalcContext* resolve_ctx_ = nullptr;
    const CssFontMetricHint* metric_hint_ = nullptr;
    bool allow_size_kw_ = false;
    bool saw_pct_operand_ = false;
};

AstPtr make_typed_nonfinite_ast(double nonfinite_v, const CalcDim& d, std::string_view unit_override = {}) {
    std::string u = unit_override.empty() ? dim_canonical_unit(d) : std::string(unit_override);
    if (u.empty()) {
        return make_num_ast(nonfinite_v);
    }
    auto p = std::make_shared<AstNode>();
    p->kind = AstKind::Product;
    p->dim = d;
    p->args.push_back(make_num_ast(nonfinite_v));
    p->args.push_back(make_dim_ast(1.0, std::move(u), d));
    return p;
}

AstPtr simplify_calc_ast(const AstPtr& node, bool fold_pure_pct = false) {
    if (!node) return node;
    switch (node->kind) {
        case AstKind::Number:
        case AstKind::NoneKw:
        case AstKind::SiblingFn:
        case AstKind::SizeKw:
            return node;
        case AstKind::Dimension: {
            if (!std::isfinite(node->val)) {
                return make_typed_nonfinite_ast(node->val, node->dim, node->unit);
            }
            if (node->unit == "%" && node->val == 0.0 && std::signbit(node->val)) {
                return make_dim_ast(0.0, "%", node->dim);
            }
            return node;
        }
        case AstKind::Negate: {
            AstPtr c = simplify_calc_ast(node->args[0]);
            if (c->kind == AstKind::Number) return make_num_ast(-c->val);
            if (c->kind == AstKind::Dimension) return make_dim_ast(-c->val, c->unit, c->dim);
            if (c->kind == AstKind::Negate) return c->args[0];
            if (c->kind == AstKind::Sum) {
                std::vector<AstPtr> ns;
                ns.reserve(c->args.size());
                for (const AstPtr& item : c->args) {
                    auto ng = std::make_shared<AstNode>();
                    ng->kind = AstKind::Negate;
                    ng->dim = item->dim;
                    ng->args.push_back(item);
                    ns.push_back(ng);
                }
                auto s = std::make_shared<AstNode>();
                s->kind = AstKind::Sum;
                s->dim = c->dim;
                s->args = std::move(ns);
                return simplify_calc_ast(s);
            }
            if (c->kind == AstKind::Product && !c->args.empty() && c->args[0]->kind == AstKind::Number) {
                auto p = std::make_shared<AstNode>(*c);
                p->args[0] = make_num_ast(-c->args[0]->val);
                return simplify_calc_ast(p);
            }
            auto ng = std::make_shared<AstNode>();
            ng->kind = AstKind::Negate;
            ng->dim = c->dim;
            ng->args.push_back(c);
            return ng;
        }
        case AstKind::Invert: {
            AstPtr c = simplify_calc_ast(node->args[0]);
            if (c->kind == AstKind::Number) {
                const double v = (c->val == 0.0) ? (1.0 / c->val) : (1.0 / c->val);
                return make_num_ast(v);
            }
            auto inv = std::make_shared<AstNode>();
            inv->kind = AstKind::Invert;
            inv->dim = node->dim;
            inv->args.push_back(c);
            return inv;
        }
        case AstKind::Product: {
            double num_acc = 1.0;
            bool had_num = false;
            std::vector<AstPtr> rem;
            auto push_factor = [&](auto& self_f, const AstPtr& f) -> void {
                if (f->kind == AstKind::Product) {
                    for (const AstPtr& sub : f->args) self_f(self_f, sub);
                } else if (f->kind == AstKind::Number) {
                    num_acc *= f->val;
                    had_num = true;
                } else {
                    rem.push_back(f);
                }
            };
            for (const AstPtr& ch : node->args) {
                push_factor(push_factor, simplify_calc_ast(ch));
            }
            /* Cancel literal dimension factors with inverted same-unit dimensions */
            for (size_t i = 0U; i < rem.size(); ++i) {
                if (rem[i] == nullptr) continue;
                if (rem[i]->kind == AstKind::Dimension) {
                    for (size_t j = 0U; j < rem.size(); ++j) {
                        if (j == i || rem[j] == nullptr || rem[j]->kind != AstKind::Invert) continue;
                        const AstPtr& inv_sub = rem[j]->args[0];
                        if (inv_sub->kind == AstKind::Dimension && inv_sub->unit == rem[i]->unit) {
                            const double num_v = rem[i]->val;
                            const double den_v = inv_sub->val;
                            num_acc *= (num_v == 0.0 && den_v == 0.0)
                                           ? std::numeric_limits<double>::quiet_NaN()
                                           : (num_v / den_v);
                            had_num = true;
                            rem[i].reset();
                            rem[j].reset();
                            break;
                        }
                    }
                }
            }
            std::vector<AstPtr> kept;
            for (const AstPtr& r : rem) {
                if (r != nullptr) kept.push_back(r);
            }
            if (kept.empty()) {
                return make_num_ast(num_acc);
            }
            if (!std::isfinite(num_acc)) {
                if (kept.size() == 1U && kept[0]->kind == AstKind::Dimension) {
                    return make_typed_nonfinite_ast(num_acc, kept[0]->dim, kept[0]->unit);
                }
                if (node->dim.is_scalar()) return make_num_ast(num_acc);
                return make_typed_nonfinite_ast(num_acc, node->dim);
            }
            /* Distribute scalar factor over Sum only when every Sum term is constant numeric/dimension */
            if (kept.size() == 1U && kept[0]->kind == AstKind::Sum && had_num) {
                auto is_const_term = [](const AstPtr& st) noexcept -> bool {
                    if (st->kind == AstKind::Number || st->kind == AstKind::Dimension) return true;
                    if (st->kind == AstKind::Product && st->args.size() == 2U &&
                        st->args[0]->kind == AstKind::Number && !std::isfinite(st->args[0]->val) &&
                        st->args[1]->kind == AstKind::Dimension) {
                        return true;
                    }
                    return false;
                };
                bool all_const_sum = true;
                for (const AstPtr& st : kept[0]->args) {
                    if (!is_const_term(st)) { all_const_sum = false; break; }
                }
                if (all_const_sum) {
                    std::vector<AstPtr> ns;
                    for (const AstPtr& st : kept[0]->args) {
                        auto p = std::make_shared<AstNode>();
                        p->kind = AstKind::Product;
                        p->dim = st->dim;
                        p->args = {make_num_ast(num_acc), st};
                        ns.push_back(p);
                    }
                    auto s = std::make_shared<AstNode>();
                    s->kind = AstKind::Sum;
                    s->dim = node->dim;
                    s->args = std::move(ns);
                    return simplify_calc_ast(s);
                }
            }
            /* Absorb scalar multiplier into a single Dimension factor */
            if (kept.size() == 1U && kept[0]->kind == AstKind::Dimension) {
                double prod_v = kept[0]->val * num_acc;
                if (!std::isfinite(prod_v)) {
                    return make_typed_nonfinite_ast(prod_v, kept[0]->dim, kept[0]->unit);
                }
                if (kept[0]->unit == "%" && prod_v == 0.0 && std::signbit(prod_v)) prod_v = 0.0;
                return make_dim_ast(prod_v, kept[0]->unit, kept[0]->dim);
            }
            std::vector<AstPtr> out_factors;
            if (kept.size() >= 1U) {
                /* Put any folded dimension literal into first dim slot */
                std::vector<AstPtr> dims;
                std::vector<AstPtr> others;
                for (const AstPtr& k : kept) {
                    if (k->kind == AstKind::Dimension) dims.push_back(k);
                    else others.push_back(k);
                }
                if (dims.size() == 1U && had_num && num_acc != 1.0) {
                    dims[0] = make_dim_ast(dims[0]->val * num_acc, dims[0]->unit, dims[0]->dim);
                    had_num = false;
                } else if (had_num && (!dims.empty() || !others.empty())) {
                    if (num_acc != 1.0 || dims.empty()) {
                        out_factors.push_back(make_num_ast(num_acc));
                    }
                }
                for (const AstPtr& d : dims) out_factors.push_back(d);
                for (const AstPtr& o : others) out_factors.push_back(o);
            }
            if (out_factors.size() == 1U) return out_factors[0];
            auto p = std::make_shared<AstNode>();
            p->kind = AstKind::Product;
            p->dim = node->dim;
            p->args = std::move(out_factors);
            return p;
        }
        case AstKind::Sum: {
            std::vector<AstPtr> flat;
            auto push_term = [&](auto& self_t, const AstPtr& t) -> void {
                if (t->kind == AstKind::Sum) {
                    for (const AstPtr& sub : t->args) self_t(self_t, sub);
                } else {
                    flat.push_back(t);
                }
            };
            for (const AstPtr& ch : node->args) {
                push_term(push_term, simplify_calc_ast(ch));
            }
            /* Collapse if any term is non-finite NaN or infinite constant */
            for (const AstPtr& t : flat) {
                if (t->kind == AstKind::Number && std::isnan(t->val)) {
                    return make_typed_nonfinite_ast(t->val, node->dim);
                }
                if (t->kind == AstKind::Product && t->args.size() == 2U &&
                    t->args[0]->kind == AstKind::Number && std::isnan(t->args[0]->val)) {
                    return make_typed_nonfinite_ast(t->args[0]->val, node->dim);
                }
            }
            double sum_num = 0.0;
            bool has_num = false;
            std::vector<std::pair<std::string, AstPtr>> by_unit;
            std::vector<AstPtr> symbolic;
            for (const AstPtr& t : flat) {
                if (t->kind == AstKind::Number) {
                    sum_num = has_num ? (sum_num + t->val) : t->val;
                    has_num = true;
                } else if (t->kind == AstKind::Dimension) {
                    bool merged = false;
                    for (auto& kv : by_unit) {
                        if (kv.first == t->unit) {
                            double mv = kv.second->val + t->val;
                            if (t->unit == "%" && mv == 0.0 && std::signbit(mv)) mv = 0.0;
                            kv.second = make_dim_ast(mv, t->unit, t->dim);
                            merged = true;
                            break;
                        }
                    }
                    if (!merged) by_unit.emplace_back(t->unit, t);
                } else if (t->kind == AstKind::Product && t->args.size() == 2U &&
                           t->args[0]->kind == AstKind::Number && !std::isfinite(t->args[0]->val) &&
                           t->args[1]->kind == AstKind::Dimension) {
                    const std::string& u = t->args[1]->unit;
                    const double inf_v = t->args[0]->val;
                    bool merged = false;
                    for (auto& kv : by_unit) {
                        if (kv.first == u) {
                            kv.second = simplify_calc_ast(make_dim_ast(kv.second->val + inf_v, u, t->dim));
                            merged = true;
                            break;
                        }
                    }
                    if (!merged) by_unit.emplace_back(u, t);
                } else {
                    symbolic.push_back(t);
                }
            }
            bool saw_pos_inf = false;
            bool saw_neg_inf = false;
            for (const auto& kv : by_unit) {
                if (kv.second->kind == AstKind::Product && !kv.second->args.empty() &&
                    kv.second->args[0]->kind == AstKind::Number) {
                    const double iv = kv.second->args[0]->val;
                    if (std::isnan(iv)) return make_typed_nonfinite_ast(iv, node->dim);
                    if (iv > 0.0) saw_pos_inf = true;
                    else if (iv < 0.0) saw_neg_inf = true;
                }
            }
            if (has_num && std::isinf(sum_num)) {
                if (sum_num > 0.0) saw_pos_inf = true; else saw_neg_inf = true;
            }
            if (saw_pos_inf && saw_neg_inf) {
                return make_typed_nonfinite_ast(std::numeric_limits<double>::quiet_NaN(), node->dim);
            }
            if ((saw_pos_inf || saw_neg_inf) && symbolic.empty()) {
                return make_typed_nonfinite_ast(saw_pos_inf ? std::numeric_limits<double>::infinity()
                                                            : -std::numeric_limits<double>::infinity(),
                                                node->dim,
                                                by_unit.size() == 1U ? by_unit[0].first : std::string{});
            }

            std::vector<AstPtr> ordered;
            if (has_num) ordered.push_back(make_num_ast(sum_num));
            for (const auto& kv : by_unit) {
                if (kv.first == "%") ordered.push_back(kv.second);
            }
            std::vector<std::pair<std::string, AstPtr>> dims_only;
            for (const auto& kv : by_unit) {
                if (kv.first != "%") dims_only.push_back(kv);
            }
            std::sort(dims_only.begin(), dims_only.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
            for (const auto& kv : dims_only) ordered.push_back(kv.second);
            for (const AstPtr& s : symbolic) ordered.push_back(s);
            if (ordered.size() == 1U) return ordered[0];
            auto sum = std::make_shared<AstNode>();
            sum->kind = AstKind::Sum;
            sum->dim = node->dim;
            sum->args = std::move(ordered);
            return sum;
        }
        case AstKind::Func: {
            std::vector<AstPtr> sargs;
            sargs.reserve(node->args.size());
            for (const AstPtr& a : node->args) sargs.push_back(simplify_calc_ast(a));

            if ((node->name == "min" || node->name == "max") && sargs.size() == 1U) {
                return sargs[0];
            }
            if (node->name == "clamp" && sargs.size() == 3U &&
                sargs[0]->kind == AstKind::NoneKw && sargs[2]->kind == AstKind::NoneKw) {
                return sargs[1];
            }
            if (node->name == "calc-mix" && !sargs.empty() && (sargs.size() % 2U) == 0U) {
                const size_t n_items = sargs.size() / 2U;
                bool weights_foldable = true;
                std::vector<double> ws(n_items, 0.0);
                double sum_exp = 0.0;
                size_t miss_cnt = 0U;
                for (size_t k = 0U; k < n_items; ++k) {
                    const AstPtr& wa = sargs[k * 2U + 1U];
                    if (wa->kind == AstKind::NoneKw) {
                        ++miss_cnt;
                    } else if (wa->kind == AstKind::Dimension && wa->unit == "%" &&
                               std::isfinite(wa->val) && wa->val >= 0.0 && wa->val <= kPercentDivisor) {
                        ws[k] = wa->val;
                        sum_exp += wa->val;
                    } else {
                        weights_foldable = false;
                    }
                }
                if (weights_foldable) {
                    if (miss_cnt > 0U) {
                        const double rem = std::max(0.0, kPercentDivisor - sum_exp);
                        const double mw = rem / static_cast<double>(miss_cnt);
                        for (size_t k = 0U; k < n_items; ++k) {
                            if (sargs[k * 2U + 1U]->kind == AstKind::NoneKw) ws[k] = mw;
                        }
                    }
                    double sum_w = 0.0;
                    for (const double w : ws) sum_w += w;
                    if (sum_w <= kZeroEpsilon) {
                        const AstPtr& v0 = sargs[0];
                        const std::string zu = dim_canonical_unit(v0->dim);
                        if (zu.empty()) return make_num_ast(0.0);
                        return make_dim_ast(0.0, zu, v0->dim);
                    }
                    const double scale = (sum_w > kPercentDivisor) ? (kPercentDivisor / sum_w) : 1.0;
                    for (double& w : ws) w *= scale;
                    const CalcDim pct_dim{0, 1, 0, 0, 0, 0};
                    std::vector<AstPtr> kept_args;
                    kept_args.reserve(sargs.size());
                    bool vals_foldable = true;
                    std::string first_u;
                    bool has_first_u = false;
                    for (size_t k = 0U; k < n_items; ++k) {
                        if (ws[k] <= kZeroEpsilon) continue;
                        const AstPtr& va = sargs[k * 2U];
                        kept_args.push_back(va);
                        kept_args.push_back(make_dim_ast(ws[k], "%", pct_dim));
                        if (va->kind == AstKind::Number) {
                            if (!has_first_u) { first_u.clear(); has_first_u = true; }
                            else if (!first_u.empty()) vals_foldable = false;
                        } else if (va->kind == AstKind::Dimension &&
                                   (is_canonical_spec_unit(va->unit) || va->unit == "%")) {
                            if (!has_first_u) { first_u = va->unit; has_first_u = true; }
                            else if (first_u != va->unit) vals_foldable = false;
                        } else {
                            vals_foldable = false;
                        }
                    }
                    if (vals_foldable && !kept_args.empty()) {
                        double acc = 0.0;
                        for (size_t k = 0U; k < kept_args.size(); k += 2U) {
                            acc += kept_args[k]->val * (kept_args[k + 1U]->val / kPercentDivisor);
                        }
                        if (first_u.empty()) return make_num_ast(acc);
                        return make_dim_ast(acc, first_u, kept_args[0]->dim);
                    }
                    auto fn_out = std::make_shared<AstNode>(*node);
                    fn_out->args = std::move(kept_args);
                    return fn_out;
                }
                auto fn_out = std::make_shared<AstNode>(*node);
                fn_out->args = std::move(sargs);
                return fn_out;
            }
            if (node->name == "clamp" && sargs.size() == 3U && sargs[0]->kind == AstKind::NoneKw) {
                auto mn = std::make_shared<AstNode>();
                mn->kind = AstKind::Func;
                mn->name = "min";
                mn->dim = node->dim;
                mn->args = {sargs[1], sargs[2]};
                return simplify_calc_ast(mn);
            }
            if (node->name == "clamp" && sargs.size() == 3U && sargs[2]->kind == AstKind::NoneKw) {
                auto mx = std::make_shared<AstNode>();
                mx->kind = AstKind::Func;
                mx->name = "max";
                mx->dim = node->dim;
                mx->args = {sargs[0], sargs[1]};
                return simplify_calc_ast(mx);
            }
            /* Propagate NaN constants across min/max/clamp when compatible or single-kind */
            for (const AstPtr& a : sargs) {
                if (a->kind == AstKind::Number && std::isnan(a->val)) {
                    bool all_const = true;
                    for (const AstPtr& o : sargs) {
                        if (o->kind != AstKind::Number && o->kind != AstKind::NoneKw &&
                            !(o->kind == AstKind::Dimension && is_canonical_spec_unit(o->unit)) &&
                            !(o->kind == AstKind::Product && o->args.size() == 2U &&
                              o->args[0]->kind == AstKind::Number && !std::isfinite(o->args[0]->val) &&
                              is_canonical_spec_unit(o->args[1]->unit))) {
                            all_const = false;
                            break;
                        }
                    }
                    if (all_const) return make_typed_nonfinite_ast(a->val, node->dim);
                }
            }
            bool all_spec_foldable = true;
            for (const AstPtr& a : sargs) {
                if (a->kind == AstKind::NoneKw) continue;
                if (a->kind == AstKind::Number) continue;
                if (a->kind == AstKind::Dimension &&
                    (is_canonical_spec_unit(a->unit) ||
                     ((node->name == "progress" || fold_pure_pct) && a->unit == "%"))) {
                    continue;
                }
                if (a->kind == AstKind::Product && a->args.size() == 2U &&
                    a->args[0]->kind == AstKind::Number && !std::isfinite(a->args[0]->val) &&
                    a->args[1]->kind == AstKind::Dimension && is_canonical_spec_unit(a->args[1]->unit)) {
                    continue;
                }
                all_spec_foldable = false;
                break;
            }
            if (all_spec_foldable && !sargs.empty()) {
                auto val_of = [&](const AstPtr& a) -> double {
                    if (a->kind == AstKind::Number) return a->val;
                    if (a->kind == AstKind::Dimension) return a->val;
                    return a->args[0]->val;
                };
                auto rad_of = [&](const AstPtr& a) -> double {
                    const double v = val_of(a);
                    return a->dim.is_pure_angle() ? (v * (kPiConst / kHalfCircleDeg)) : v;
                };
                const std::string& fn = node->name;
                double res = 0.0;
                bool folded = true;
                const std::string out_unit = dim_canonical_unit(node->dim);
                if (fn == "min" || fn == "max") {
                    res = val_of(sargs[0]);
                    for (size_t i = 1U; i < sargs.size(); ++i) {
                        const double b = val_of(sargs[i]);
                        if (std::isnan(res) || std::isnan(b)) {
                            res = std::numeric_limits<double>::quiet_NaN();
                            break;
                        }
                        const bool lt_z = (res == 0.0 && b == 0.0) && (std::signbit(b) && !std::signbit(res));
                        const bool gt_z = (res == 0.0 && b == 0.0) && (!std::signbit(b) && std::signbit(res));
                        if ((fn == "min" && (b < res || lt_z)) || (fn == "max" && (b > res || gt_z))) {
                            res = b;
                        }
                    }
                } else if (fn == "clamp" && sargs.size() == 3U) {
                    const double v = val_of(sargs[1]);
                    const bool has_lo = sargs[0]->kind != AstKind::NoneKw;
                    const bool has_hi = sargs[2]->kind != AstKind::NoneKw;
                    const double lo = has_lo ? val_of(sargs[0]) : 0.0;
                    const double hi = has_hi ? val_of(sargs[2]) : 0.0;
                    if (std::isnan(v) || (has_lo && std::isnan(lo)) || (has_hi && std::isnan(hi))) {
                        res = std::numeric_limits<double>::quiet_NaN();
                    } else {
                        auto css_less = [](double x, double y) noexcept -> bool {
                            return (x < y) || (x == 0.0 && y == 0.0 && std::signbit(x) && !std::signbit(y));
                        };
                        res = v;
                        if (has_hi && css_less(hi, res)) res = hi;
                        if (has_lo && css_less(res, lo)) res = lo;
                    }
                } else if (fn == "abs" && sargs.size() == 1U) {
                    res = std::fabs(val_of(sargs[0]));
                } else if (fn == "sign" && sargs.size() == 1U) {
                    const double v = val_of(sargs[0]);
                    res = std::isnan(v) ? v : ((v > 0.0) ? 1.0 : ((v < 0.0) ? -1.0 : v));
                } else if (fn == "sin" || fn == "cos" || fn == "tan") {
                    const double r = rad_of(sargs[0]);
                    res = (fn == "sin") ? std::sin(r) : (fn == "cos" ? std::cos(r) : std::tan(r));
                } else if (fn == "asin" || fn == "acos" || fn == "atan") {
                    const double x = val_of(sargs[0]);
                    const double r = (fn == "asin") ? std::asin(x) : (fn == "acos" ? std::acos(x) : std::atan(x));
                    res = r * (kHalfCircleDeg / kPiConst);
                } else if (fn == "atan2" && sargs.size() == 2U) {
                    res = std::atan2(val_of(sargs[0]), val_of(sargs[1])) * (kHalfCircleDeg / kPiConst);
                } else if (fn == "sqrt") {
                    res = std::sqrt(val_of(sargs[0]));
                } else if (fn == "pow") {
                    res = css_pow_eval(val_of(sargs[0]), val_of(sargs[1]));
                } else if (fn == "exp") {
                    res = std::exp(val_of(sargs[0]));
                } else if (fn == "log") {
                    const double a = val_of(sargs[0]);
                    if (sargs.size() == 1U) {
                        res = std::log(a);
                    } else {
                        const double b = val_of(sargs[1]);
                        if (std::isnan(a) || std::isnan(b) || a < 0.0 || b <= 0.0 || b == 1.0) {
                            res = std::numeric_limits<double>::quiet_NaN();
                        } else if (a == 1.0 && std::isfinite(b)) {
                            res = 0.0;
                        } else {
                            res = std::log(a) / std::log(b);
                        }
                    }
                } else if (fn == "hypot") {
                    bool any_nan_h = false;
                    res = std::fabs(val_of(sargs[0]));
                    if (std::isnan(val_of(sargs[0]))) any_nan_h = true;
                    for (size_t i = 1U; i < sargs.size(); ++i) {
                        const double hv = val_of(sargs[i]);
                        if (std::isnan(hv)) any_nan_h = true;
                        res = std::hypot(res, hv);
                    }
                    if (any_nan_h) res = std::numeric_limits<double>::quiet_NaN();
                } else if (fn == "progress" && sargs.size() == 3U) {
                    const double val = val_of(sargs[0]), lo = val_of(sargs[1]), hi = val_of(sargs[2]);
                    const double num = val - lo, den = hi - lo;
                    const bool no_clamp = (node->round_mode == "no-clamp");
                    if (den == 0.0) {
                        if (no_clamp) {
                            res = (num > 0.0) ? std::numeric_limits<double>::infinity()
                                              : ((num < 0.0) ? -std::numeric_limits<double>::infinity() : 0.0);
                        } else {
                            res = 0.0;
                        }
                    } else {
                        res = num / den;
                        if (!no_clamp && !std::isnan(res)) {
                            res = std::clamp(res, 0.0, 1.0);
                        }
                    }
                } else if (fn == "round" || fn == "mod" || fn == "rem") {
                    const double a = val_of(sargs[0]);
                    const double rb = (sargs.size() == 2U) ? val_of(sargs[1]) : 1.0;
                    if (std::isnan(a) || std::isnan(rb) || rb == 0.0) {
                        res = std::numeric_limits<double>::quiet_NaN();
                    } else if (fn == "mod") {
                        if (std::isinf(a)) res = std::numeric_limits<double>::quiet_NaN();
                        else if (std::isinf(rb)) {
                            res = (std::signbit(a) != std::signbit(rb))
                                      ? std::numeric_limits<double>::quiet_NaN()
                                      : a;
                        } else {
                            res = a - rb * std::floor(a / rb);
                            if (res == 0.0) res = std::signbit(rb) ? -0.0 : 0.0;
                        }
                    } else if (fn == "rem") {
                        if (std::isinf(a)) res = std::numeric_limits<double>::quiet_NaN();
                        else if (std::isinf(rb)) res = a;
                        else {
                            res = a - rb * std::trunc(a / rb);
                            if (res == 0.0 && std::signbit(a)) res = -0.0;
                        }
                    } else {
                        const double b = std::fabs(rb);
                        const std::string& rm = node->round_mode.empty() ? std::string("nearest") : node->round_mode;
                        if (std::isinf(a) && std::isinf(b)) res = std::numeric_limits<double>::quiet_NaN();
                        else if (std::isinf(b)) {
                            const bool a_neg_z = (a < 0.0 || std::signbit(a));
                            if (rm == "up") res = (a > 0.0) ? std::numeric_limits<double>::infinity() : (a_neg_z ? -0.0 : 0.0);
                            else if (rm == "down") res = (a < 0.0) ? -std::numeric_limits<double>::infinity() : (a_neg_z ? -0.0 : 0.0);
                            else res = a_neg_z ? -0.0 : 0.0;
                        } else if (std::isinf(a)) {
                            res = a;
                        } else {
                            const double q = a / b;
                            if (rm == "up") res = std::ceil(q) * b;
                            else if (rm == "down") res = std::floor(q) * b;
                            else if (rm == "to-zero") res = std::trunc(q) * b;
                            else res = std::floor(q + 0.5) * b;
                            if (res == 0.0 && (a < 0.0 || std::signbit(a))) res = -0.0;
                        }
                    }
                } else {
                    folded = false;
                }
                if (folded) {
                    if (!std::isfinite(res)) {
                        return make_typed_nonfinite_ast(res, node->dim, out_unit);
                    }
                    if (out_unit.empty()) return make_num_ast(res);
                    return make_dim_ast(res, out_unit, node->dim);
                }
            }
            auto fn_out = std::make_shared<AstNode>(*node);
            fn_out->args = std::move(sargs);
            return fn_out;
        }
    }
    return node;
}

std::string serialize_ast_inner(const AstPtr& node, bool wrap_sum_parens) {
    if (!node) return "0";
    switch (node->kind) {
        case AstKind::NoneKw: return "none";
        case AstKind::SiblingFn: return node->name + "()";
        case AstKind::SizeKw: return "size";
        case AstKind::Number: return fmt_ast_number(node->val);
        case AstKind::Dimension: {
            if (!std::isfinite(node->val)) {
                return fmt_ast_number(node->val) + " * 1" + node->unit;
            }
            return fmt_ast_number(node->val) + node->unit;
        }
        case AstKind::Negate: {
            const AstPtr& c = node->args[0];
            if (c->kind == AstKind::Sum || c->kind == AstKind::Product) {
                return "-(" + serialize_ast_inner(c, false) + ")";
            }
            return "-" + serialize_ast_inner(c, true);
        }
        case AstKind::Invert: {
            const AstPtr& c = node->args[0];
            if (c->kind == AstKind::Sum || c->kind == AstKind::Product) {
                return "(" + serialize_ast_inner(c, false) + ")";
            }
            return serialize_ast_inner(c, true);
        }
        case AstKind::Sum: {
            std::string out;
            for (size_t i = 0U; i < node->args.size(); ++i) {
                const AstPtr& ch = node->args[i];
                if (i == 0U) {
                    if (ch->kind == AstKind::Product) {
                        out.push_back('(');
                        out.append(serialize_ast_inner(ch, false));
                        out.push_back(')');
                    } else {
                        out.append(serialize_ast_inner(ch, false));
                    }
                    continue;
                }
                if (ch->kind == AstKind::Negate) {
                    out.append(" - ");
                    out.append(serialize_ast_inner(ch->args[0], true));
                } else if (ch->kind == AstKind::Number && ch->val < 0.0) {
                    out.append(" - ");
                    out.append(fmt_ast_number(-ch->val));
                } else if (ch->kind == AstKind::Dimension && std::isfinite(ch->val) && ch->val < 0.0) {
                    out.append(" - ");
                    out.append(fmt_ast_number(-ch->val));
                    out.append(ch->unit);
                } else if (ch->kind == AstKind::Product) {
                    if (!ch->args.empty() && ch->args[0]->kind == AstKind::Number &&
                        std::isfinite(ch->args[0]->val) && ch->args[0]->val < 0.0) {
                        auto pos_prod = std::make_shared<AstNode>(*ch);
                        pos_prod->args[0] = make_num_ast(-ch->args[0]->val);
                        out.append(" - (");
                        out.append(serialize_ast_inner(pos_prod, false));
                        out.push_back(')');
                    } else {
                        out.append(" + (");
                        out.append(serialize_ast_inner(ch, false));
                        out.push_back(')');
                    }
                } else {
                    out.append(" + ");
                    out.append(serialize_ast_inner(ch, false));
                }
            }
            return wrap_sum_parens ? ("(" + out + ")") : out;
        }
        case AstKind::Product: {
            std::string out;
            for (size_t i = 0U; i < node->args.size(); ++i) {
                const AstPtr& ch = node->args[i];
                if (i == 0U) {
                    out.append(serialize_ast_inner(ch, ch->kind == AstKind::Sum));
                } else if (ch->kind == AstKind::Invert) {
                    out.append(" / ");
                    out.append(serialize_ast_inner(ch, false));
                } else {
                    out.append(" * ");
                    out.append(serialize_ast_inner(ch, ch->kind == AstKind::Sum));
                }
            }
            return out;
        }
        case AstKind::Func: {
            std::string out = node->name + "(";
            bool need_comma = false;
            if (node->name == "round" && !node->round_mode.empty() && node->round_mode != "nearest") {
                out.append(node->round_mode);
                need_comma = true;
            }
            if (node->name == "calc-mix") {
                for (size_t k = 0U; k + 1U < node->args.size(); k += 2U) {
                    if (k > 0U) out.append(", ");
                    out.append(serialize_ast_inner(node->args[k], false));
                    if (node->args[k + 1U] && node->args[k + 1U]->kind != AstKind::NoneKw) {
                        out.push_back(' ');
                        out.append(serialize_ast_inner(node->args[k + 1U], false));
                    }
                }
                out.push_back(')');
                return out;
            }
            bool add_noclamp_sp = (node->name == "progress" && node->round_mode == "no-clamp");
            for (const AstPtr& a : node->args) {
                if (need_comma) out.append(", ");
                if (add_noclamp_sp) { out.append("no-clamp "); add_noclamp_sp = false; }
                out.append(serialize_ast_inner(a, false));
                need_comma = true;
            }
            out.push_back(')');
            return out;
        }
    }
    return "0";
}

bool ast_matches_domain(const CalcDim& d,
                        CalcValueDomain domain,
                        bool allow_pct,
                        bool saw_pct_operand) noexcept {
    if (!allow_pct && saw_pct_operand) return false;
    switch (domain) {
        case CalcValueDomain::Any: return true;
        case CalcValueDomain::Number:
        case CalcValueDomain::Integer:
            return d.is_scalar() || (allow_pct && collapse_pct_to_len(d).is_scalar());
        case CalcValueDomain::Length:
            return d.is_pure_len() && !saw_pct_operand;
        case CalcValueDomain::LengthPercentage:
            if (d.is_pure_len()) return allow_pct || !saw_pct_operand;
            return allow_pct && (d.is_pure_pct() || collapse_pct_to_len(d).is_pure_len());
        case CalcValueDomain::Percentage:
            return d.is_pure_pct();
        case CalcValueDomain::Angle:
            if (d.is_pure_angle()) return allow_pct || !saw_pct_operand;
            return allow_pct && (d.is_pure_pct() || collapse_pct_to_angle(d).is_pure_angle());
        case CalcValueDomain::Time:
            return d.is_pure_time();
        case CalcValueDomain::Resolution:
            return d.is_pure_res();
        case CalcValueDomain::Flex:
            return d.is_pure_fr();
    }
    return false;
}

} /* namespace */

bool evaluate_calc_specified_canonical(const std::vector<Token>& tokens,
                                       double& out_num,
                                       bool& out_is_scalar,
                                       bool& out_is_angle) {
    out_num = 0.0;
    out_is_scalar = false;
    out_is_angle = false;
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Percentage) return false;
        if (t.kind == TokenKind::Function) {
            const std::string fl = ascii_lower(t.text);
            if (fl == "sibling-index" || fl == "sibling-count") return false;
        }
        if (t.kind == TokenKind::Dimension) {
            const std::string ul = ascii_lower(t.unit);
            double dummy = 0.0;
            if (!abs_unit_to_px(ul, 1.0, dummy) &&
                ul != "deg" && ul != "rad" && ul != "grad" && ul != "turn") {
                return false;
            }
        }
    }
    GravityCssCalcContext ctx{};
    ctx.percentage_basis_px = -1.0F;
    CalcParser parser(tokens, 0U, tokens.size(), ctx, nullptr, false, 0.0, false);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.has_deferred || v.has_pct_operand || v.is_none) {
        return false;
    }
    out_is_scalar = v.is_scalar();
    out_is_angle = v.is_angle();
    out_num = v.is_angle() ? (v.px * (kHalfCircleDeg / kPiConst)) : v.px;
    return out_is_scalar || out_is_angle;
}

bool canonicalize_css_math_value(const std::vector<Token>& tokens,
                                 CalcValueDomain domain,
                                 bool allow_pct,
                                 bool allow_neg,
                                 std::string& out_canonical,
                                 bool* out_is_constant,
                                 double* out_constant_val) {
    (void)allow_neg;
    if (out_is_constant != nullptr) *out_is_constant = false;
    if (out_constant_val != nullptr) *out_constant_val = 0.0;
    size_t s = 0U, e = tokens.size();
    if (!trim_token_range(tokens, s, e) || tokens[s].kind != TokenKind::Function) return false;
    const std::string outer_fn = ascii_lower(tokens[s].text);
    if (!is_css_math_function_name(outer_fn)) return false;

    const bool pct_to_len = (domain == CalcValueDomain::LengthPercentage && allow_pct);
    const bool pct_to_angle = (domain == CalcValueDomain::Angle && allow_pct);
    CalcAstParser parser(tokens, s, e, pct_to_len, nullptr, nullptr, false, pct_to_angle);
    AstPtr root;
    if (!parser.parse_expr(root, 0) || !parser.at_end() || !root) return false;
    if (!ast_matches_domain(root->dim, domain, allow_pct, parser.saw_pct_operand())) {
        return false;
    }
    const bool fold_pure_pct =
        (domain == CalcValueDomain::Percentage || domain == CalcValueDomain::Number);
    AstPtr simp = simplify_calc_ast(root, fold_pure_pct);
    if (!simp) return false;

    if (out_is_constant != nullptr) {
        *out_is_constant = (simp->kind == AstKind::Number ||
                            (simp->kind == AstKind::Dimension && is_canonical_spec_unit(simp->unit)));
    }
    if (out_constant_val != nullptr &&
        (simp->kind == AstKind::Number || simp->kind == AstKind::Dimension)) {
        *out_constant_val = simp->val;
    }

    if ((simp->kind == AstKind::Func &&
         (simp->name == "min" || simp->name == "max" || simp->name == "clamp" ||
          outer_fn != "calc")) ||
        simp->kind == AstKind::SiblingFn) {
        out_canonical = serialize_ast_inner(simp, false);
    } else {
        out_canonical = "calc(" + serialize_ast_inner(simp, false) + ")";
    }
    return true;
}

bool canonicalize_calc_size_value(const std::vector<Token>& tokens,
                                  bool allow_pct,
                                  bool allow_content,
                                  bool allow_auto,
                                  std::string& out_canonical) {
    size_t s = 0U, e = tokens.size();
    if (!trim_token_range(tokens, s, e) || e - s < 4U) return false;
    if (tokens[s].kind != TokenKind::Function || ascii_lower(tokens[s].text) != "calc-size" ||
        tokens[e - 1U].kind != TokenKind::RightParen) {
        return false;
    }
    const std::vector<Token> inner(tokens.begin() + static_cast<ptrdiff_t>(s + 1U),
                                   tokens.begin() + static_cast<ptrdiff_t>(e - 1U));
    const auto args = split_tokens_by_comma(inner);
    if (args.size() != 2U) return false;
    size_t bs = 0U, be = args[0].size();
    size_t es = 0U, ee = args[1].size();
    if (!trim_token_range(args[0], bs, be) || !trim_token_range(args[1], es, ee)) return false;

    std::vector<Token> basis_toks(args[0].begin() + static_cast<ptrdiff_t>(bs),
                                  args[0].begin() + static_cast<ptrdiff_t>(be));
    std::vector<Token> expr_toks(args[1].begin() + static_cast<ptrdiff_t>(es),
                                 args[1].begin() + static_cast<ptrdiff_t>(ee));
    std::string basis_str;
    bool basis_is_any = false;
    if (basis_toks.size() == 1U && basis_toks[0].kind == TokenKind::Ident) {
        const std::string kw = ascii_lower(basis_toks[0].text);
        GravityCssLengthUnit dummy_u = GRAVITY_LEN_AUTO;
        bool dummy_c = false;
        if (kw == "any") {
            basis_is_any = true;
            basis_str = "any";
        } else if (is_calc_size_basis_keyword(kw, allow_content, allow_auto, dummy_u, dummy_c)) {
            basis_str = kw;
        } else {
            return false;
        }
    } else if (basis_toks[0].kind == TokenKind::Function &&
               ascii_lower(basis_toks[0].text) == "calc-size") {
        if (!canonicalize_calc_size_value(basis_toks, allow_pct, allow_content, allow_auto, basis_str)) {
            return false;
        }
    } else {
        if (basis_toks.size() == 1U && basis_toks[0].kind == TokenKind::Number) return false;
        if (token_slice_is_calc(basis_toks)) {
            if (!canonicalize_css_math_value(basis_toks,
                                             allow_pct ? CalcValueDomain::LengthPercentage
                                                       : CalcValueDomain::Length,
                                             allow_pct, true, basis_str)) {
                return false;
            }
        } else {
            GravityCssCalcContext dummy_ctx{};
            dummy_ctx.percentage_basis_px = -1.0F;
            bool is_def = false;
            GravityCssLength dummy_len{};
            if (!parse_length_or_deferred_calc(basis_toks, dummy_ctx, false, dummy_len, is_def)) {
                return false;
            }
            if (!allow_pct && dummy_len.unit == GRAVITY_LEN_PERCENT) return false;
            if (!is_def && dummy_len.unit == GRAVITY_LEN_PX && basis_toks.size() == 1U &&
                basis_toks[0].kind == TokenKind::Dimension) {
                const std::string bu = ascii_lower(basis_toks[0].unit);
                if (bu == "px" || bu == "in" || bu == "cm" || bu == "mm" || bu == "q" ||
                    bu == "pc" || bu == "pt") {
                    basis_str = fmt_ast_number(static_cast<double>(dummy_len.value)) + "px";
                } else {
                    basis_str = serialize_token_slice(basis_toks, 0U, basis_toks.size());
                }
            } else {
                basis_str = serialize_token_slice(basis_toks, 0U, basis_toks.size());
            }
        }
    }

    if (!allow_pct) {
        for (const Token& t : expr_toks) {
            if (t.kind == TokenKind::Percentage) return false;
        }
    }
    CalcAstParser parser(expr_toks, 0U, expr_toks.size(), allow_pct, nullptr, nullptr, !basis_is_any);
    AstPtr root;
    if (!parser.parse_expr(root, 0) || !parser.at_end() || !root) return false;
    if (!ast_matches_domain(root->dim,
                            allow_pct ? CalcValueDomain::LengthPercentage : CalcValueDomain::Length,
                            allow_pct, parser.saw_pct_operand())) {
        return false;
    }
    AstPtr simp = simplify_calc_ast(root);
    if (!simp) return false;
    out_canonical = "calc-size(" + basis_str + ", " + serialize_ast_inner(simp, false) + ")";
    return true;
}

bool format_deferred_calc_computed(const std::vector<Token>& tokens,
                                   const GravityCssCalcContext& ctx,
                                   const CssFontMetricHint* metric_hint,
                                   std::string& out_computed) {
    size_t s = 0U, e = tokens.size();
    if (!trim_token_range(tokens, s, e) || tokens[s].kind != TokenKind::Function) return false;
    CalcAstParser parser(tokens, s, e, true, &ctx, metric_hint, false);
    AstPtr root;
    if (!parser.parse_expr(root, 0) || !parser.at_end() || !root) return false;
    AstPtr simp = simplify_calc_ast(root);
    if (!simp) return false;
    if (simp->kind == AstKind::Number || simp->kind == AstKind::Dimension) {
        if (simp->kind == AstKind::Dimension && !std::isfinite(simp->val)) {
            out_computed = (simp->val > 0.0 || std::isinf(simp->val))
                               ? (simp->val > 0.0 ? "1e+07" : "-1e+07") + simp->unit
                               : ("0" + simp->unit);
            if (std::isnan(simp->val)) out_computed = "0" + simp->unit;
        } else {
            out_computed = serialize_ast_inner(simp, false);
        }
        return true;
    }
    if (simp->kind == AstKind::Func) {
        out_computed = serialize_ast_inner(simp, false);
    } else {
        out_computed = "calc(" + serialize_ast_inner(simp, false) + ")";
    }
    return true;
}

bool is_css_math_function_name(std::string_view fn_lower) noexcept {
    return fn_lower == "calc" || fn_lower == "min" || fn_lower == "max" ||
           fn_lower == "clamp" || fn_lower == "abs" || fn_lower == "sign" ||
           fn_lower == "round" || fn_lower == "mod" || fn_lower == "rem" ||
           fn_lower == "sin" || fn_lower == "cos" || fn_lower == "tan" ||
           fn_lower == "asin" || fn_lower == "acos" || fn_lower == "atan" ||
           fn_lower == "atan2" || fn_lower == "sqrt" || fn_lower == "pow" ||
           fn_lower == "hypot" || fn_lower == "log" || fn_lower == "exp" ||
           fn_lower == "progress" || fn_lower == "calc-mix" ||
           fn_lower == "sibling-index" || fn_lower == "sibling-count";
}

static std::string serialize_css_ident_str(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() + 4U);
    constexpr char kHex[] = "0123456789abcdef";
    const bool neg_start = (raw.size() >= 2U && raw[0] == '-' &&
                            ((raw[1] >= '0' && raw[1] <= '9') || raw[1] == '-'));
    for (size_t idx = 0U; idx < raw.size(); ++idx) {
        const unsigned char c = static_cast<unsigned char>(raw[idx]);
        const bool is_ident_char =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c >= 0x80U;
        if (c <= 0x1FU || c == 0x7FU ||
            (idx == 0U && c >= '0' && c <= '9') ||
            (idx == 1U && neg_start && c >= '0' && c <= '9')) {
            out.push_back('\\');
            if (c >= 16U) out.push_back(kHex[(c >> 4U) & 0x0FU]);
            out.push_back(kHex[c & 0x0FU]);
            out.push_back(' ');
        } else if (!is_ident_char) {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string serialize_token_slice(const std::vector<Token>& tokens, size_t start, size_t end) {
    std::string out;
    for (size_t i = start; i < end && tokens[i].kind != TokenKind::Eof; ++i) {
        const Token& t = tokens[i];
        switch (t.kind) {
            case TokenKind::Function: out.append(t.text); out.push_back('('); break;
            case TokenKind::Hash: out.push_back('#'); out.append(t.text); break;
            case TokenKind::Percentage: out.append(t.text); out.push_back('%'); break;
            case TokenKind::Dimension: out.append(t.text); out.append(t.unit); break;
            case TokenKind::String: out.push_back('"'); out.append(t.text); out.push_back('"'); break;
            case TokenKind::Url: out.append("url(\""); out.append(t.text); out.append("\")"); break;
            case TokenKind::Ident: out.append(serialize_css_ident_str(t.text)); break;
            case TokenKind::RightParen:
                if (!out.empty() && out.back() == ' ' &&
                    (out.size() < 2U || out[out.size() - 2U] != ',')) {
                    out.pop_back();
                }
                out.append(t.text);
                break;
            case TokenKind::RightSquare:
                if (!out.empty() && out.back() == ' ') out.pop_back();
                out.append(t.text);
                break;
            case TokenKind::Comma:
                if (!out.empty() && out.back() == ' ') out.pop_back();
                out.append(t.text);
                break;
            case TokenKind::Whitespace:
                if (!out.empty() && out.back() != ' ' && out.back() != '(' && out.back() != '[') {
                    out.push_back(' ');
                }
                break;
            default: out.append(t.text); break;
        }
    }
    return trim_ascii_ws(out);
}

std::string serialize_token_slice_verbatim(const std::vector<Token>& tokens, size_t start, size_t end) {
    std::string out;
    auto ends_with_ident_or_num = [](TokenKind k) noexcept {
        return k == TokenKind::Ident || k == TokenKind::Number ||
               k == TokenKind::Percentage || k == TokenKind::Dimension ||
               k == TokenKind::Hash;
    };
    auto starts_needing_sep = [](TokenKind k) noexcept {
        return k == TokenKind::Ident || k == TokenKind::Function ||
               k == TokenKind::Number || k == TokenKind::Percentage ||
               k == TokenKind::Dimension || k == TokenKind::LeftParen;
    };
    TokenKind prev_kind = TokenKind::Eof;
    for (size_t i = start; i < end && tokens[i].kind != TokenKind::Eof; ++i) {
        const Token& t = tokens[i];
        if (prev_kind != TokenKind::Eof && ends_with_ident_or_num(prev_kind) &&
            starts_needing_sep(t.kind)) {
            out.append("/**/");
        }
        switch (t.kind) {
            case TokenKind::Function: out.append(t.text); out.push_back('('); break;
            case TokenKind::Hash: out.push_back('#'); out.append(t.text); break;
            case TokenKind::Percentage: out.append(t.text); out.push_back('%'); break;
            case TokenKind::Dimension: out.append(t.text); out.append(t.unit); break;
            case TokenKind::String: out.push_back('"'); out.append(t.text); out.push_back('"'); break;
            case TokenKind::Url: out.append("url("); out.append(t.text); out.push_back(')'); break;
            default: out.append(t.text); break;
        }
        prev_kind = t.kind;
    }
    return out;
}

std::vector<std::vector<Token>> split_tokens_by_space(const std::vector<Token>& tokens) {
    std::vector<std::vector<Token>> groups;
    std::vector<Token> cur;
    size_t depth = 0U;
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Eof) break;
        if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen ||
            t.kind == TokenKind::LeftSquare) {
            ++depth;
        } else if ((t.kind == TokenKind::RightParen || t.kind == TokenKind::RightSquare) && depth > 0U) {
            --depth;
        }

        if (depth == 0U && t.kind == TokenKind::Whitespace) {
            if (!cur.empty()) {
                groups.push_back(std::move(cur));
                cur.clear();
            }
            continue;
        }
        cur.push_back(t);
    }
    if (!cur.empty()) groups.push_back(std::move(cur));
    return groups;
}

std::vector<std::vector<Token>> split_tokens_by_comma(const std::vector<Token>& tokens) {
    std::vector<std::vector<Token>> groups;
    std::vector<Token> cur;
    size_t depth = 0U;
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Eof) break;
        if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen ||
            t.kind == TokenKind::LeftSquare) {
            ++depth;
        } else if ((t.kind == TokenKind::RightParen || t.kind == TokenKind::RightSquare) && depth > 0U) {
            --depth;
        }

        if (depth == 0U && t.kind == TokenKind::Comma) {
            groups.push_back(std::move(cur));
            cur.clear();
            continue;
        }
        cur.push_back(t);
    }
    if (!cur.empty()) groups.push_back(std::move(cur));
    return groups;
}

bool evaluate_calc_token_range(const std::vector<Token>& tokens,
                               size_t start,
                               size_t end_inclusive,
                               const GravityCssCalcContext& ctx,
                               GravityCssLength& out_len,
                               const CssFontMetricHint* metric_hint) {
    const size_t end = std::min(tokens.size(), end_inclusive + 1U);
    return evaluate_calc_tokens(tokens, start, end, ctx, out_len, nullptr, metric_hint);
}

bool parse_length_or_deferred_calc(const std::vector<Token>& tokens,
                                   const GravityCssCalcContext& ctx,
                                   bool allow_auto,
                                   GravityCssLength& out_len,
                                   bool& out_is_deferred_calc,
                                   const CssFontMetricHint* metric_hint) {
    out_is_deferred_calc = false;
    size_t start = 0U;
    size_t end = tokens.size();
    while (start < end && tokens[start].kind == TokenKind::Whitespace) ++start;
    while (end > start && (tokens[end - 1U].kind == TokenKind::Whitespace ||
                           tokens[end - 1U].kind == TokenKind::Eof)) {
        --end;
    }
    if (start >= end) return false;

    if (end - start == 1U) {
        const Token& t = tokens[start];
        if (t.kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(t.text);
            if (allow_auto && kw == "auto") {
                out_len = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                return true;
            }
            if (kw == "none") {
                out_len = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                return true;
            }
            if (kw == "min-content") {
                out_len = GravityCssLength{GRAVITY_LEN_MIN_CONTENT, 0.0F, 0.0F};
                return true;
            }
            if (kw == "max-content") {
                out_len = GravityCssLength{GRAVITY_LEN_MAX_CONTENT, 0.0F, 0.0F};
                return true;
            }
            if (kw == "fit-content") {
                out_len = GravityCssLength{GRAVITY_LEN_FIT_CONTENT, 0.0F, 0.0F};
                return true;
            }
            if (kw == "stretch" || kw == "-webkit-fill-available" || kw == "-moz-available") {
                out_len = GravityCssLength{GRAVITY_LEN_STRETCH, 0.0F, 0.0F};
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Number && std::fabs(t.number_value) < kZeroEpsilon) {
            out_len = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
            return true;
        }
        if (t.kind == TokenKind::Percentage) {
            out_len = GravityCssLength{GRAVITY_LEN_PERCENT, static_cast<float>(t.number_value), 0.0F};
            return true;
        }
        if (t.kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(t.unit);
            double px = 0.0;
            bool is_fr = false;
            if (!dimension_unit_to_px(u, t.number_value, ctx, px, is_fr, metric_hint)) return false;
            out_len = GravityCssLength{is_fr ? GRAVITY_LEN_FR : GRAVITY_LEN_PX,
                                       static_cast<float>(px), 0.0F};
            return true;
        }
    }

    if (tokens[start].kind == TokenKind::Function) {
        const std::string fn = ascii_lower(tokens[start].text);
        if (is_css_math_function_name(fn)) {
            bool is_scalar_res = false;
            if (!evaluate_calc_tokens(tokens, start, end, ctx, out_len, &out_is_deferred_calc,
                                      metric_hint, &is_scalar_res)) {
                return false;
            }
            return !is_scalar_res;
        }
    }
    return false;
}

bool parse_length_from_tokens(const std::vector<Token>& tokens,
                              const GravityCssCalcContext& ctx,
                              bool allow_auto,
                              GravityCssLength& out_len,
                              const CssFontMetricHint* metric_hint) {
    bool unused_def = false;
    return parse_length_or_deferred_calc(tokens, ctx, allow_auto, out_len, unused_def, metric_hint);
}

bool parse_color_with_scheme(const std::vector<Token>& tokens,
                             GravityCssColor current_color,
                             bool prefers_dark,
                             GravityCssColor& out_color,
                             const GravityCssCalcContext* calc_ctx) {
    size_t active_count = 0U;
    size_t first_idx = tokens.size();
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Whitespace && tokens[i].kind != TokenKind::Eof) {
            if (active_count == 0U) first_idx = i;
            ++active_count;
        }
    }
    if (first_idx >= tokens.size()) return false;
    const Token& t = tokens[first_idx];
    if (t.kind == TokenKind::Hash && active_count == 1U) {
        return parse_hex_color(t.text, out_color);
    }
    if (t.kind == TokenKind::Ident && active_count == 1U) {
        const std::string name = ascii_lower(t.text);
        if (name == "currentcolor") {
            out_color = current_color;
            return true;
        }
        if (resolve_css_system_color(name, prefers_dark, out_color)) {
            return true;
        }
        auto it = std::lower_bound(
            kNamedColors.begin(), kNamedColors.end(), name,
            [](const NamedColorEntry& entry, const std::string& key) {
                return entry.name < key;
            });
        if (it != kNamedColors.end() && it->name == name) {
            out_color = it->color;
            return true;
        }
        return false;
    }
    if (t.kind == TokenKind::Function) {
        const std::string fn_lw = ascii_lower(t.text);
        if (fn_lw == "color-mix" || fn_lw == "color" || fn_lw == "lab" || fn_lw == "lch" ||
            fn_lw == "oklab" || fn_lw == "oklch" || fn_lw == "hwb" ||
            fn_lw == "rgb" || fn_lw == "rgba" || fn_lw == "hsl" || fn_lw == "hsla" ||
            fn_lw == "light-dark") {
            CssColorValue cv{};
            if (parse_css_color_value(tokens, css_color_from_u8(current_color), prefers_dark, cv, calc_ctx)) {
                out_color = css_color_to_u8(cv);
                return true;
            }
            /* CSS Values 4 §10.2: fallback to CalcParser-backed rgb()/rgba() when clamp(..., none, ...) is used. */
            if (fn_lw == "rgb" || fn_lw == "rgba") {
                bool has_clamp = false;
                for (size_t ci = first_idx + 1U; ci < tokens.size(); ++ci) {
                    if (tokens[ci].kind == TokenKind::Function && ascii_lower(tokens[ci].text) == "clamp") {
                        has_clamp = true;
                        break;
                    }
                }
                if (has_clamp) {
                    return parse_color_function(tokens, first_idx, current_color, prefers_dark, out_color, calc_ctx);
                }
            }
            return false;
        }
        return parse_color_function(tokens, first_idx, current_color, prefers_dark, out_color, calc_ctx);
    }
    return false;
}

bool parse_and_serialize_url_call(const std::vector<Token>& tokens,
                                  std::string& out_canonical,
                                  std::string* out_raw_url,
                                  bool* out_has_modifiers) {
    if (out_has_modifiers != nullptr) *out_has_modifiers = false;
    size_t s = 0U;
    size_t e = tokens.size();
    while (s < e && tokens[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && (tokens[e - 1U].kind == TokenKind::Whitespace ||
                     tokens[e - 1U].kind == TokenKind::Eof)) {
        --e;
    }
    if (s >= e) return false;
    auto esc_css_str = [](std::string_view raw) {
        std::string res;
        res.reserve(raw.size());
        for (const char ch : raw) {
            if (ch == '"' || ch == '\\') res.push_back('\\');
            res.push_back(ch);
        }
        return res;
    };
    if (e - s == 1U && tokens[s].kind == TokenKind::Url) {
        if (out_raw_url != nullptr) *out_raw_url = tokens[s].text;
        out_canonical = "url(\"" + esc_css_str(tokens[s].text) + "\")";
        return true;
    }
    if (e - s < 3U || tokens[s].kind != TokenKind::Function ||
        ascii_lower(tokens[s].text) != "url" || tokens[e - 1U].kind != TokenKind::RightParen) {
        return false;
    }
    size_t p = s + 1U;
    const size_t inner_end = e - 1U;
    while (p < inner_end && tokens[p].kind == TokenKind::Whitespace) ++p;
    if (p >= inner_end || tokens[p].kind != TokenKind::String) {
        return false;
    }
    const std::string raw_url = tokens[p].text;
    ++p;

    bool has_co = false;
    std::string co_val;
    bool has_int = false;
    std::string int_val;
    bool has_rp = false;
    std::string rp_val;
    std::vector<std::string> param_mods;
    while (p < inner_end) {
        while (p < inner_end && tokens[p].kind == TokenKind::Whitespace) ++p;
        if (p >= inner_end) break;
        if (tokens[p].kind != TokenKind::Function) return false;
        const std::string mfn = ascii_lower(tokens[p].text);
        size_t md = 1U;
        size_t mj = p + 1U;
        while (mj < inner_end && md > 0U) {
            if (tokens[mj].kind == TokenKind::Function || tokens[mj].kind == TokenKind::LeftParen) ++md;
            else if (tokens[mj].kind == TokenKind::RightParen) {
                --md;
                if (md == 0U) break;
            }
            ++mj;
        }
        if (md != 0U) return false;
        std::vector<Token> marg;
        for (size_t k = p + 1U; k < mj; ++k) {
            if (tokens[k].kind != TokenKind::Whitespace) marg.push_back(tokens[k]);
        }
        if (mfn == "param") {
            /* CSS Linked Parameters §2.1: url("..." param(--name: value)). */
            if (marg.empty() || marg[0].kind != TokenKind::Ident ||
                marg[0].text.size() <= 2U || marg[0].text[0] != '-' || marg[0].text[1] != '-') {
                return false;
            }
            std::string ptxt;
            for (size_t k = p + 1U; k < mj; ++k) {
                ptxt.append(tokens[k].text);
                if (tokens[k].kind == TokenKind::Function) ptxt.push_back('(');
            }
            param_mods.push_back("param(" + ptxt + ")");
            p = mj + 1U;
            continue;
        }
        if (marg.size() != 1U) return false;
        if (mfn == "cross-origin") {
            if (has_co || marg[0].kind != TokenKind::Ident) return false;
            const std::string v = ascii_lower(marg[0].text);
            if (v != "anonymous" && v != "use-credentials") return false;
            has_co = true;
            co_val = v;
        } else if (mfn == "integrity") {
            if (has_int || marg[0].kind != TokenKind::String) return false;
            has_int = true;
            int_val = marg[0].text;
        } else if (mfn == "referrer-policy") {
            if (has_rp || marg[0].kind != TokenKind::Ident) return false;
            const std::string v = ascii_lower(marg[0].text);
            if (v != "no-referrer" && v != "no-referrer-when-downgrade" && v != "same-origin" &&
                v != "origin" && v != "strict-origin" && v != "origin-when-cross-origin" &&
                v != "strict-origin-when-cross-origin" && v != "unsafe-url") {
                return false;
            }
            has_rp = true;
            rp_val = v;
        } else {
            return false;
        }
        p = mj + 1U;
    }
    if (out_raw_url != nullptr) *out_raw_url = raw_url;
    if (out_has_modifiers != nullptr) *out_has_modifiers = (has_co || has_int || has_rp || !param_mods.empty());
    out_canonical = "url(\"" + esc_css_str(raw_url) + "\"";
    if (has_co) out_canonical.append(" cross-origin(" + co_val + ")");
    if (has_int) out_canonical.append(" integrity(\"" + esc_css_str(int_val) + "\")");
    if (has_rp) out_canonical.append(" referrer-policy(" + rp_val + ")");
    for (const std::string& pm : param_mods) {
        out_canonical.push_back(' ');
        out_canonical.append(pm);
    }
    out_canonical.push_back(')');
    return true;
}

std::string resolve_css_relative_url(std::string_view base_url, std::string_view rel_url) {
    if (rel_url.empty()) return std::string{};
    if (base_url.empty()) return std::string(rel_url);
    /* Check if rel_url has an RFC 3986 scheme (alpha *(alpha / digit / + / - / . ) ":") */
    const size_t colon = rel_url.find(':');
    const size_t slash = rel_url.find('/');
    const size_t qmark = rel_url.find('?');
    const size_t hash = rel_url.find('#');
    if (colon != std::string_view::npos && colon > 0U &&
        (slash == std::string_view::npos || colon < slash) &&
        (qmark == std::string_view::npos || colon < qmark) &&
        (hash == std::string_view::npos || colon < hash)) {
        auto is_scheme_char = [](unsigned char c) noexcept {
            return std::isalnum(c) != 0 || c == '+' || c == '-' || c == '.';
        };
        if (std::isalpha(static_cast<unsigned char>(rel_url[0])) != 0) {
            bool all_ok = true;
            for (size_t i = 1U; i < colon; ++i) {
                if (!is_scheme_char(static_cast<unsigned char>(rel_url[i]))) {
                    all_ok = false;
                    break;
                }
            }
            if (all_ok) return std::string(rel_url);
        }
    }
    const size_t scheme_sep = base_url.find("://");
    if (scheme_sep == std::string_view::npos) return std::string(rel_url);
    const std::string_view scheme = base_url.substr(0U, scheme_sep);
    const size_t auth_start = scheme_sep + 3U;
    const size_t path_start = base_url.find_first_of("/?#", auth_start);
    const std::string_view origin =
        (path_start == std::string_view::npos) ? base_url : base_url.substr(0U, path_start);
    if (rel_url.starts_with("//")) {
        return std::string(scheme) + ":" + std::string(rel_url);
    }
    if (rel_url.front() == '#') {
        return std::string(rel_url);
    }
    if (rel_url.front() == '?') {
        const size_t base_q = base_url.find_first_of("?#");
        const std::string_view clean_base =
            (base_q == std::string_view::npos) ? base_url : base_url.substr(0U, base_q);
        return std::string(clean_base) + std::string(rel_url);
    }
    std::string_view base_path = "/";
    if (path_start != std::string_view::npos && base_url[path_start] == '/') {
        const size_t path_end = base_url.find_first_of("?#", path_start);
        base_path = (path_end == std::string_view::npos)
                        ? base_url.substr(path_start)
                        : base_url.substr(path_start, path_end - path_start);
    }
    std::string_view rel_path = rel_url;
    std::string_view rel_tail;
    const size_t rq = rel_url.find_first_of("?#");
    if (rq != std::string_view::npos) {
        rel_path = rel_url.substr(0U, rq);
        rel_tail = rel_url.substr(rq);
    }
    std::string combined;
    if (!rel_path.empty() && rel_path.front() == '/') {
        combined = std::string(rel_path);
    } else {
        const size_t last_sl = base_path.rfind('/');
        const std::string_view dir =
            (last_sl == std::string_view::npos) ? std::string_view("/")
                                                : base_path.substr(0U, last_sl + 1U);
        combined = std::string(dir) + std::string(rel_path);
    }
    /* Normalize dot segments per RFC 3986 §5.2.4 */
    std::vector<std::string_view> segs;
    size_t i = 0U;
    bool trailing_slash = combined.ends_with('/');
    while (i < combined.size()) {
        if (combined[i] == '/') { ++i; continue; }
        const size_t next = combined.find('/', i);
        const std::string_view seg = (next == std::string::npos)
                                         ? std::string_view(combined).substr(i)
                                         : std::string_view(combined).substr(i, next - i);
        i = (next == std::string::npos) ? combined.size() : (next + 1U);
        if (seg == ".") {
            if (next == std::string::npos) trailing_slash = true;
            continue;
        }
        if (seg == "..") {
            if (!segs.empty()) segs.pop_back();
            if (next == std::string::npos) trailing_slash = true;
            continue;
        }
        segs.push_back(seg);
    }
    std::string norm_path = "/";
    for (size_t si = 0U; si < segs.size(); ++si) {
        norm_path.append(segs[si]);
        if (si + 1U < segs.size() || trailing_slash) norm_path.push_back('/');
    }
    return std::string(origin) + norm_path + std::string(rel_tail);
}

bool parse_color_from_tokens(const std::vector<Token>& tokens,
                             GravityCssColor current_color,
                             GravityCssColor& out_color) {
    return parse_color_with_scheme(tokens, current_color, false, out_color);
}

bool parse_aspect_ratio_tokens(const std::vector<Token>& tokens, float& out_ratio) {
    /* CSS Sizing 4 §5.1: aspect-ratio: auto | <ratio> | auto && <ratio> */
    std::vector<Token> clean;
    for (const Token& t : tokens) {
        if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Eof) clean.push_back(t);
    }
    if (clean.empty()) return false;
    if (clean.size() == 1U && clean[0].kind == TokenKind::Ident &&
        ascii_lower(clean[0].text) == "auto") {
        out_ratio = 0.0F;
        return true;
    }
    size_t start = 0U;
    size_t end = clean.size();
    bool saw_auto = false;
    if (clean[start].kind == TokenKind::Ident && ascii_lower(clean[start].text) == "auto") {
        saw_auto = true;
        ++start;
    } else if (clean[end - 1U].kind == TokenKind::Ident &&
               ascii_lower(clean[end - 1U].text) == "auto") {
        saw_auto = true;
        --end;
    }
    if (start >= end) return false;
    /* Reject duplicate `auto` tokens inside the ratio portion. */
    if (saw_auto) {
        for (size_t k = start; k < end; ++k) {
            if (clean[k].kind == TokenKind::Ident && ascii_lower(clean[k].text) == "auto") {
                return false;
            }
        }
    }
    /* Find top-level '/' separating numerator and denominator (respecting math parens). */
    size_t slash = end;
    size_t paren_depth = 0U;
    for (size_t k = start; k < end; ++k) {
        if (clean[k].kind == TokenKind::Function || clean[k].kind == TokenKind::LeftParen) {
            ++paren_depth;
        } else if (clean[k].kind == TokenKind::RightParen && paren_depth > 0U) {
            --paren_depth;
        } else if (paren_depth == 0U && clean[k].kind == TokenKind::Delim && clean[k].delim == '/') {
            if (slash != end) return false;
            slash = k;
        }
    }
    GravityCssCalcContext ratio_ctx{};
    ratio_ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    ratio_ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    ratio_ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    ratio_ctx.font_px = ratio_ctx.root_font_px;
    auto eval_ratio_side = [&](size_t s_idx, size_t e_idx, double& out_val) -> bool {
        if (s_idx >= e_idx) return false;
        if (s_idx + 1U == e_idx && clean[s_idx].kind == TokenKind::Number) {
            out_val = clean[s_idx].number_value;
            return std::isfinite(out_val) && out_val >= 0.0;
        }
        std::vector<Token> sub(clean.begin() + static_cast<std::ptrdiff_t>(s_idx),
                               clean.begin() + static_cast<std::ptrdiff_t>(e_idx));
        return parse_scalar_number_ex(sub, ratio_ctx, false, out_val) &&
               std::isfinite(out_val) && out_val >= 0.0;
    };
    double num = 0.0;
    if (slash < end) {
        double den = 0.0;
        if (!eval_ratio_side(start, slash, num) || !eval_ratio_side(slash + 1U, end, den)) {
            return false;
        }
        /* CSS Values 4 §10.4: <ratio> permits non-negative numbers including degenerate 0. */
        out_ratio = (num > 0.0 && den > 0.0) ? static_cast<float>(num / den) : 0.0F;
        return true;
    }
    if (!eval_ratio_side(start, end, num)) return false;
    out_ratio = static_cast<float>(num);
    return true;
}

bool parse_font_family_tokens(const std::vector<Token>& tokens, std::string& out_family) {
    out_family.clear();
    const auto groups = split_tokens_by_comma(tokens);
    for (const auto& grp : groups) {
        std::string name;
        for (const Token& t : grp) {
            if (t.kind == TokenKind::String) {
                name = t.text;
                break;
            }
            if (t.kind == TokenKind::Ident) {
                if (!name.empty()) name.push_back(' ');
                name.append(t.text);
            }
        }
        if (!name.empty()) {
            if (!out_family.empty()) out_family.append(", ");
            out_family.append(name);
        }
    }
    return !out_family.empty();
}

namespace {

bool is_rect_color_interpolation_space(std::string_view space) noexcept {
    return space == "srgb" || space == "srgb-linear" || space == "display-p3" ||
           space == "display-p3-linear" || space == "a98-rgb" || space == "prophoto-rgb" ||
           space == "rec2020" || space == "lab" || space == "oklab" ||
           space == "xyz" || space == "xyz-d50" || space == "xyz-d65";
}

bool is_polar_color_interpolation_space(std::string_view space) noexcept {
    return space == "hsl" || space == "hwb" || space == "lch" || space == "oklch";
}

bool is_hue_interpolation_method_kw(std::string_view kw) noexcept {
    return kw == "shorter" || kw == "longer" || kw == "increasing" || kw == "decreasing";
}

/* CSS Color 4 §12.1: "in <color-interpolation-method>" */
bool parse_color_interpolation_method(const std::vector<std::vector<Token>>& words,
                                      size_t start_idx,
                                      size_t& out_consumed,
                                      std::string& out_canon_space,
                                      std::string& out_canon_full,
                                      bool& out_srgb_linear) {
    out_consumed = 0U;
    out_canon_space.clear();
    out_canon_full.clear();
    out_srgb_linear = false;
    if (start_idx + 1U >= words.size()) return false;
    if (words[start_idx].size() != 1U || words[start_idx][0].kind != TokenKind::Ident ||
        ascii_lower(words[start_idx][0].text) != "in") {
        return false;
    }
    if (words[start_idx + 1U].size() != 1U ||
        words[start_idx + 1U][0].kind != TokenKind::Ident) {
        return false;
    }
    const std::string raw_space = ascii_lower(words[start_idx + 1U][0].text);
    const bool is_rect = is_rect_color_interpolation_space(raw_space);
    const bool is_polar = is_polar_color_interpolation_space(raw_space);
    if (!is_rect && !is_polar) return false;

    const std::string canon_space = (raw_space == "xyz") ? "xyz-d65" : raw_space;
    out_srgb_linear = (canon_space == "srgb-linear");
    out_canon_space = canon_space;
    out_canon_full = canon_space;
    out_consumed = 2U;

    if (is_polar && start_idx + 2U < words.size() &&
        words[start_idx + 2U].size() == 1U &&
        words[start_idx + 2U][0].kind == TokenKind::Ident) {
        const std::string next_kw = ascii_lower(words[start_idx + 2U][0].text);
        if (is_hue_interpolation_method_kw(next_kw)) {
            if (start_idx + 3U >= words.size() ||
                words[start_idx + 3U].size() != 1U ||
                words[start_idx + 3U][0].kind != TokenKind::Ident ||
                ascii_lower(words[start_idx + 3U][0].text) != "hue") {
                return false;
            }
            if (next_kw != "shorter") {
                out_canon_full.push_back(' ');
                out_canon_full.append(next_kw);
                out_canon_full.append(" hue");
            }
            out_consumed = 4U;
        }
    }
    return true;
}

bool is_non_legacy_color_tokens(const std::vector<Token>& toks) {
    for (size_t i = 0U; i < toks.size(); ++i) {
        if (toks[i].kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(toks[i].text);
        if (fn == "color" || fn == "lab" || fn == "lch" ||
            fn == "oklab" || fn == "oklch" || fn == "hwb" ||
            fn == "color-mix") {
            return true;
        }
        if (fn == "rgb" || fn == "rgba" || fn == "hsl" || fn == "hsla") {
            size_t p = i + 1U;
            while (p < toks.size() && toks[p].kind == TokenKind::Whitespace) ++p;
            if (p < toks.size() && toks[p].kind == TokenKind::Ident &&
                ascii_lower(toks[p].text) == "from") {
                return true;
            }
        }
    }
    return false;
}

std::string fmt_grad_num(double v) {
    if (std::fabs(v) < 1e-6) v = 0.0;
    const double rounded = std::round(v);
    if (std::fabs(v - rounded) < 1e-5) {
        return std::to_string(static_cast<long long>(rounded));
    }
    char buf[kCalcNumFmtBufSize];
    std::snprintf(buf, sizeof(buf), "%.6g", v);
    return std::string(buf);
}

bool resolve_grad_len_or_pct_str(const std::vector<Token>& wt,
                                 const GravityCssCalcContext& ctx,
                                 bool resolve_computed,
                                 std::string& out_s,
                                 bool* out_is_pct = nullptr,
                                 float* out_pct_val = nullptr) {
    if (out_is_pct != nullptr) *out_is_pct = false;
    if (out_pct_val != nullptr) *out_pct_val = 0.0F;
    if (wt.empty()) return false;
    if (wt.size() == 1U && wt[0].kind == TokenKind::Percentage) {
        out_s = fmt_grad_num(wt[0].number_value) + "%";
        if (out_is_pct != nullptr) *out_is_pct = true;
        if (out_pct_val != nullptr) *out_pct_val = static_cast<float>(wt[0].number_value);
        return true;
    }
    if (wt.size() == 1U && wt[0].kind == TokenKind::Number && wt[0].number_value == 0.0) {
        out_s = "0px";
        return true;
    }
    if (wt.size() == 1U && wt[0].kind == TokenKind::Dimension) {
        GravityCssLength len{};
        if (!parse_length_from_tokens(wt, ctx, true, len)) return false;
        if (resolve_computed) {
            out_s = fmt_grad_num(static_cast<double>(len.value)) + "px";
        } else {
            out_s = fmt_grad_num(wt[0].number_value) + ascii_lower(wt[0].unit);
        }
        return true;
    }
    if (wt[0].kind == TokenKind::Function &&
        is_css_math_function_name(ascii_lower(wt[0].text))) {
        GravityCssLength len{};
        if (!parse_length_from_tokens(wt, ctx, true, len)) return false;
        if (resolve_computed) {
            std::string comp_s;
            if (format_deferred_calc_computed(wt, ctx, nullptr, comp_s)) {
                out_s = std::move(comp_s);
            } else if (len.unit == GRAVITY_LEN_PX) {
                out_s = fmt_grad_num(static_cast<double>(len.value)) + "px";
            } else if (len.unit == GRAVITY_LEN_PERCENT) {
                out_s = fmt_grad_num(static_cast<double>(len.value)) + "%";
                if (out_is_pct != nullptr) *out_is_pct = true;
                if (out_pct_val != nullptr) *out_pct_val = len.value;
            } else {
                out_s = serialize_token_slice(wt, 0U, wt.size());
            }
        } else {
            out_s = serialize_token_slice(wt, 0U, wt.size());
        }
        return true;
    }
    return false;
}

bool parse_grad_position_phrase(const std::vector<std::vector<Token>>& words,
                                size_t& wi,
                                const GravityCssCalcContext& ctx,
                                bool resolve_computed,
                                float& out_cx_pct,
                                float& out_cy_pct,
                                std::string& out_str,
                                bool allow_three_value = false) {
    /* Consume 1..4 tokens following "at". Stop before "in". */
    const size_t start = wi;
    size_t end = wi;
    while (end < words.size() && end - start < 4U) {
        if (words[end].size() == 1U && words[end][0].kind == TokenKind::Ident &&
            ascii_lower(words[end][0].text) == "in") {
            break;
        }
        ++end;
    }
    const size_t count = end - start;
    if (count == 0U) return false;

    auto is_pos_kw = [](const std::vector<Token>& w, std::string& kw) -> bool {
        if (w.size() != 1U || w[0].kind != TokenKind::Ident) return false;
        kw = ascii_lower(w[0].text);
        return kw == "left" || kw == "right" || kw == "top" || kw == "bottom" || kw == "center";
    };
    auto is_h_kw = [](const std::string& kw) { return kw == "left" || kw == "right"; };
    auto is_v_kw = [](const std::string& kw) { return kw == "top" || kw == "bottom"; };

    auto axis_pct = [](const std::string& kw) -> float {
        if (kw == "left" || kw == "top") return 0.0F;
        if (kw == "right" || kw == "bottom") return 100.0F;
        return 50.0F;
    };

    std::string raw_join;
    for (size_t k = start; k < end; ++k) {
        if (k > start) raw_join.push_back(' ');
        raw_join.append(serialize_token_slice(words[k], 0U, words[k].size()));
    }

    auto fmt_edge_offset = [&](const std::string& kw, const std::vector<Token>& off_tok,
                               bool& ok_out) -> std::string {
        ok_out = false;
        std::string off_s;
        bool is_pct = false;
        float pct_v = 0.0F;
        if (!resolve_grad_len_or_pct_str(off_tok, ctx, true, off_s, &is_pct, &pct_v)) {
            return {};
        }
        ok_out = true;
        if (kw == "left" || kw == "top") {
            return off_s;
        }
        if (is_pct) {
            return fmt_grad_num(100.0 - static_cast<double>(pct_v)) + "%";
        }
        return "calc(100% - " + off_s + ")";
    };

    if (count == 1U) {
        std::string kw;
        std::string ls;
        bool is_pct = false;
        float pv = 0.0F;
        if (is_pos_kw(words[start], kw)) {
            if (is_h_kw(kw)) {
                out_cx_pct = axis_pct(kw);
                out_cy_pct = 50.0F;
                out_str = resolve_computed
                              ? ("at " + fmt_grad_num(out_cx_pct) + "% 50%")
                              : ("at " + raw_join);
            } else if (is_v_kw(kw)) {
                out_cx_pct = 50.0F;
                out_cy_pct = axis_pct(kw);
                out_str = resolve_computed
                              ? ("at 50% " + fmt_grad_num(out_cy_pct) + "%")
                              : ("at " + raw_join);
            } else {
                out_cx_pct = 50.0F;
                out_cy_pct = 50.0F;
                out_str = resolve_computed ? "at 50% 50%" : ("at " + raw_join);
            }
            wi = end;
            return true;
        }
        if (resolve_grad_len_or_pct_str(words[start], ctx, resolve_computed, ls, &is_pct, &pv)) {
            if (is_pct) out_cx_pct = pv;
            out_cy_pct = 50.0F;
            out_str = resolve_computed ? ("at " + ls + " 50%") : ("at " + raw_join);
            wi = end;
            return true;
        }
        return false;
    }

    if (count == 2U) {
        std::string k0, k1;
        const bool w0_kw = is_pos_kw(words[start], k0);
        const bool w1_kw = is_pos_kw(words[start + 1U], k1);
        std::string s0, s1;
        bool p0 = false, p1 = false;
        float v0 = 0.0F, v1 = 0.0F;
        if (w0_kw && w1_kw) {
            if ((is_h_kw(k0) && is_h_kw(k1)) || (is_v_kw(k0) && is_v_kw(k1))) return false;
            std::string hx = k0;
            std::string vy = k1;
            if (is_v_kw(k0) || is_h_kw(k1)) {
                hx = k1;
                vy = k0;
                out_cx_pct = axis_pct(k1);
                out_cy_pct = axis_pct(k0);
            } else {
                out_cx_pct = axis_pct(k0);
                out_cy_pct = axis_pct(k1);
            }
            out_str = resolve_computed
                          ? ("at " + fmt_grad_num(out_cx_pct) + "% " + fmt_grad_num(out_cy_pct) + "%")
                          : ("at " + hx + " " + vy);
            wi = end;
            return true;
        }
        if (w0_kw && resolve_grad_len_or_pct_str(words[start + 1U], ctx, resolve_computed, s1, &p1, &v1)) {
            if (is_v_kw(k0)) return false;
            out_cx_pct = axis_pct(k0);
            if (p1) out_cy_pct = v1;
            out_str = resolve_computed
                          ? ("at " + fmt_grad_num(out_cx_pct) + "% " + s1)
                          : ("at " + raw_join);
            wi = end;
            return true;
        }
        if (w1_kw && resolve_grad_len_or_pct_str(words[start], ctx, resolve_computed, s0, &p0, &v0)) {
            if (is_h_kw(k1)) return false;
            if (p0) out_cx_pct = v0;
            out_cy_pct = axis_pct(k1);
            out_str = resolve_computed
                          ? ("at " + s0 + " " + fmt_grad_num(out_cy_pct) + "%")
                          : ("at " + raw_join);
            wi = end;
            return true;
        }
        if (resolve_grad_len_or_pct_str(words[start], ctx, resolve_computed, s0, &p0, &v0) &&
            resolve_grad_len_or_pct_str(words[start + 1U], ctx, resolve_computed, s1, &p1, &v1)) {
            if (p0) out_cx_pct = v0;
            if (p1) out_cy_pct = v1;
            out_str = resolve_computed ? ("at " + s0 + " " + s1) : ("at " + raw_join);
            wi = end;
            return true;
        }
        return false;
    }

    if (count == 3U) {
        if (!allow_three_value) return false;
        std::string k0, k1, k2;
        const bool w0_kw = is_pos_kw(words[start], k0);
        const bool w1_kw = is_pos_kw(words[start + 1U], k1);
        const bool w2_kw = is_pos_kw(words[start + 2U], k2);
        bool ok = false;
        if (w0_kw && (is_h_kw(k0) || is_v_kw(k0)) && !w1_kw && w2_kw) {
            if ((is_h_kw(k0) && is_h_kw(k2)) || (is_v_kw(k0) && is_v_kw(k2))) return false;
            const std::string a = fmt_edge_offset(k0, words[start + 1U], ok);
            if (!ok) return false;
            const std::string b = fmt_grad_num(axis_pct(k2)) + "%";
            if (is_h_kw(k0)) {
                out_cy_pct = axis_pct(k2);
                out_str = resolve_computed ? ("at " + a + " " + b) : ("at " + raw_join);
            } else {
                out_cx_pct = axis_pct(k2);
                out_str = resolve_computed ? ("at " + b + " " + a) : ("at " + raw_join);
            }
            wi = end;
            return true;
        }
        if (w0_kw && w1_kw && (is_h_kw(k1) || is_v_kw(k1)) && !w2_kw) {
            if ((is_h_kw(k0) && is_h_kw(k1)) || (is_v_kw(k0) && is_v_kw(k1))) return false;
            const std::string a = fmt_grad_num(axis_pct(k0)) + "%";
            const std::string b = fmt_edge_offset(k1, words[start + 2U], ok);
            if (!ok) return false;
            if (is_h_kw(k1)) {
                out_cy_pct = axis_pct(k0);
                out_str = resolve_computed ? ("at " + b + " " + a) : ("at " + raw_join);
            } else {
                out_cx_pct = axis_pct(k0);
                out_str = resolve_computed ? ("at " + a + " " + b) : ("at " + raw_join);
            }
            wi = end;
            return true;
        }
        return false;
    }

    /* count == 4U: <edge1> <offset1> <edge2> <offset2> */
    std::string k0, k2;
    if (!is_pos_kw(words[start], k0) || !is_pos_kw(words[start + 2U], k2)) return false;
    if (k0 == "center" || k2 == "center") return false;
    if ((is_h_kw(k0) && is_h_kw(k2)) || (is_v_kw(k0) && is_v_kw(k2))) return false;
    bool ok1 = false, ok2 = false;
    const std::string s1 = fmt_edge_offset(k0, words[start + 1U], ok1);
    const std::string s2 = fmt_edge_offset(k2, words[start + 3U], ok2);
    if (!ok1 || !ok2) return false;
    if (is_h_kw(k0)) {
        out_str = resolve_computed ? ("at " + s1 + " " + s2) : ("at " + raw_join);
    } else {
        const std::string raw1 = serialize_token_slice(words[start + 1U], 0U, words[start + 1U].size());
        const std::string raw3 = serialize_token_slice(words[start + 3U], 0U, words[start + 3U].size());
        out_str = resolve_computed
                      ? ("at " + s2 + " " + s1)
                      : ("at " + k2 + " " + raw3 + " " + k0 + " " + raw1);
    }
    wi = end;
    return true;
}

struct ParsedGradientPrelude {
    bool is_prelude = false;
    bool has_specifier = false;
    bool has_cim = false;
    bool srgb_linear = false;
    double angle_deg = kDefaultGradientAngleDeg;
    float cx_pct = 50.0F;
    float cy_pct = 50.0F;
    std::string specifier_str;
    std::string cim_space;
    std::string cim_full;
};

bool word_slice_is_grad_prelude_start(const std::vector<std::vector<Token>>& words,
                                      bool is_lin,
                                      bool is_rad,
                                      bool is_con,
                                      bool is_webkit_legacy = false) {
    if (words.empty()) return false;
    for (const auto& w : words) {
        if (w.size() == 1U && w[0].kind == TokenKind::Ident &&
            ascii_lower(w[0].text) == "in") {
            return true;
        }
    }
    const auto& w0 = words[0];
    if (w0.empty()) return false;
    if (w0.size() == 1U && w0[0].kind == TokenKind::Ident) {
        const std::string kw = ascii_lower(w0[0].text);
        if (is_lin && kw == "to") return true;
        if (is_webkit_legacy && is_lin &&
            (kw == "top" || kw == "bottom" || kw == "left" || kw == "right")) {
            return true;
        }
        if (is_rad && (kw == "circle" || kw == "ellipse" || kw == "closest-side" ||
                       kw == "farthest-side" || kw == "closest-corner" ||
                       kw == "farthest-corner" || kw == "at" ||
                       (is_webkit_legacy &&
                        (kw == "top" || kw == "bottom" || kw == "left" || kw == "right" ||
                         kw == "center")))) {
            return true;
        }
        if (is_con && (kw == "from" || kw == "at")) return true;
    }
    if (is_lin) {
        double d = 0.0;
        if (w0.size() == 1U && parse_angle_deg(w0[0], d)) return true;
        if (w0[0].kind == TokenKind::Function &&
            is_css_math_function_name(ascii_lower(w0[0].text))) {
            return true;
        }
    }
    if (is_rad) {
        if (w0.size() == 1U && (w0[0].kind == TokenKind::Dimension ||
                                w0[0].kind == TokenKind::Percentage ||
                                (w0[0].kind == TokenKind::Number && w0[0].number_value == 0.0))) {
            return true;
        }
        if (w0[0].kind == TokenKind::Function &&
            is_css_math_function_name(ascii_lower(w0[0].text))) {
            return true;
        }
    }
    return false;
}

bool parse_gradient_prelude(const std::vector<Token>& first_arg,
                            bool is_lin,
                            bool is_rad,
                            bool is_con,
                            const GravityCssCalcContext& ctx,
                            bool resolve_computed,
                            ParsedGradientPrelude& out,
                            bool is_webkit_legacy = false) {
    out = ParsedGradientPrelude{};
    out.angle_deg = is_con ? 0.0 : kDefaultGradientAngleDeg;
    const auto words = split_tokens_by_space(first_arg);
    if (words.empty()) return false; /* Empty first arg e.g. gradient(, red, blue) */
    if (!word_slice_is_grad_prelude_start(words, is_lin, is_rad, is_con, is_webkit_legacy)) {
        return true; /* Not a prelude; treat as first color stop */
    }
    out.is_prelude = true;

    size_t wi = 0U;
    /* Optional leading "in <color-interpolation-method>" */
    if (words[wi].size() == 1U && words[wi][0].kind == TokenKind::Ident &&
        ascii_lower(words[wi][0].text) == "in") {
        size_t consumed = 0U;
        if (!parse_color_interpolation_method(
                words, wi, consumed, out.cim_space, out.cim_full, out.srgb_linear)) {
            return false;
        }
        out.has_cim = true;
        wi += consumed;
    }

    if (wi < words.size()) {
        std::vector<std::string> spec_parts;
        if (is_lin) {
            double parsed_deg = 0.0;
            if (words[wi].size() == 1U && parse_angle_deg(words[wi][0], parsed_deg)) {
                /* WHATWG Compat §3.1.1: -webkit-linear-gradient polar angle is CCW from east (0deg -> 90deg). */
                out.angle_deg = is_webkit_legacy ? (kWebkitGradPolarOriginDeg - parsed_deg) : parsed_deg;
                if (resolve_computed) {
                    spec_parts.push_back(fmt_grad_num(out.angle_deg) + "deg");
                } else {
                    spec_parts.push_back(serialize_token_slice(words[wi], 0U, words[wi].size()));
                }
                ++wi;
            } else if (!words[wi].empty() && words[wi][0].kind == TokenKind::Function &&
                       is_css_math_function_name(ascii_lower(words[wi][0].text)) &&
                       evaluate_angle_calc_deg(words[wi], 0U, words[wi].size(), ctx, parsed_deg)) {
                out.angle_deg = is_webkit_legacy ? (kWebkitGradPolarOriginDeg - parsed_deg) : parsed_deg;
                if (resolve_computed) {
                    spec_parts.push_back(fmt_grad_num(out.angle_deg) + "deg");
                } else {
                    spec_parts.push_back(serialize_token_slice(words[wi], 0U, words[wi].size()));
                }
                ++wi;
            } else if (is_webkit_legacy && words[wi].size() == 1U &&
                       words[wi][0].kind == TokenKind::Ident &&
                       ascii_lower(words[wi][0].text) != "to") {
                /* WHATWG Compat §3.1.1: legacy -webkit-linear-gradient(<side-or-corner>) gives START edge. */
                bool from_top = false, from_bottom = false, from_left = false, from_right = false;
                size_t dir_count = 0U;
                std::string side_str;
                while (wi < words.size() && words[wi].size() == 1U &&
                       words[wi][0].kind == TokenKind::Ident) {
                    const std::string dir = ascii_lower(words[wi][0].text);
                    if (dir == "top") {
                        if (from_top || from_bottom) return false;
                        from_top = true;
                    } else if (dir == "bottom") {
                        if (from_top || from_bottom) return false;
                        from_bottom = true;
                    } else if (dir == "left") {
                        if (from_left || from_right) return false;
                        from_left = true;
                    } else if (dir == "right") {
                        if (from_left || from_right) return false;
                        from_right = true;
                    } else {
                        break;
                    }
                    if (!side_str.empty()) side_str.push_back(' ');
                    side_str.append(dir);
                    ++dir_count;
                    ++wi;
                }
                if (dir_count == 0U || dir_count > 2U) return false;
                /* Starting from X == modern "to opposite(X)". */
                const bool go_bottom = from_top;
                const bool go_top = from_bottom;
                const bool go_right = from_left;
                const bool go_left = from_right;
                if (go_right && !go_top && !go_bottom) out.angle_deg = kGradAngleRightDeg;
                else if (go_left && !go_top && !go_bottom) out.angle_deg = kGradAngleLeftDeg;
                else if (go_top && !go_left && !go_right) out.angle_deg = kGradAngleTopDeg;
                else if (go_bottom && !go_left && !go_right) out.angle_deg = kGradAngleBottomDeg;
                else if (go_top && go_right) out.angle_deg = kGradAngleTopRightDeg;
                else if (go_bottom && go_right) out.angle_deg = kGradAngleBottomRightDeg;
                else if (go_bottom && go_left) out.angle_deg = kGradAngleBottomLeftDeg;
                else if (go_top && go_left) out.angle_deg = kGradAngleTopLeftDeg;
                spec_parts.push_back(side_str);
            } else if (!is_webkit_legacy && words[wi].size() == 1U &&
                       words[wi][0].kind == TokenKind::Ident &&
                       ascii_lower(words[wi][0].text) == "to") {
                bool go_top = false, go_bottom = false, go_left = false, go_right = false;
                size_t dir_count = 0U;
                std::string to_str = "to";
                ++wi;
                while (wi < words.size() && words[wi].size() == 1U &&
                       words[wi][0].kind == TokenKind::Ident) {
                    const std::string dir = ascii_lower(words[wi][0].text);
                    if (dir == "top") {
                        if (go_top || go_bottom) return false;
                        go_top = true;
                    } else if (dir == "bottom") {
                        if (go_top || go_bottom) return false;
                        go_bottom = true;
                    } else if (dir == "left") {
                        if (go_left || go_right) return false;
                        go_left = true;
                    } else if (dir == "right") {
                        if (go_left || go_right) return false;
                        go_right = true;
                    } else {
                        break;
                    }
                    to_str.push_back(' ');
                    to_str.append(dir);
                    ++dir_count;
                    ++wi;
                }
                if (dir_count == 0U || dir_count > 2U) return false;
                if (go_right && !go_top && !go_bottom) out.angle_deg = kGradAngleRightDeg;
                else if (go_left && !go_top && !go_bottom) out.angle_deg = kGradAngleLeftDeg;
                else if (go_top && !go_left && !go_right) out.angle_deg = kGradAngleTopDeg;
                else if (go_bottom && !go_left && !go_right) out.angle_deg = kGradAngleBottomDeg;
                else if (go_top && go_right) out.angle_deg = kGradAngleTopRightDeg;
                else if (go_bottom && go_right) out.angle_deg = kGradAngleBottomRightDeg;
                else if (go_bottom && go_left) out.angle_deg = kGradAngleBottomLeftDeg;
                else if (go_top && go_left) out.angle_deg = kGradAngleTopLeftDeg;
                /* CSS Images 3 §3.2.1: default linear-gradient direction "to bottom" is omitted in serialization. */
                if (is_webkit_legacy || to_str != "to bottom") {
                    spec_parts.push_back(to_str);
                }
            } else {
                return false;
            }
            out.has_specifier = !spec_parts.empty();
        } else if (is_rad) {
            bool has_shape = false;
            std::string shape_kw;
            std::vector<std::string> size_parts;
            bool has_extent_kw = false;
            bool has_pos = false;
            std::string pos_str;
            if (is_webkit_legacy) {
                /* WHATWG Compat §3.1.2: legacy -webkit-radial-gradient(<position>, ...) allows leading position without "at". */
                size_t probe_wi = wi;
                std::string legacy_pos;
                if (parse_grad_position_phrase(
                        words, probe_wi, ctx, resolve_computed, out.cx_pct, out.cy_pct, legacy_pos) &&
                    probe_wi == words.size()) {
                    wi = probe_wi;
                    has_pos = true;
                    pos_str = std::move(legacy_pos);
                }
            }
            while (wi < words.size()) {
                if (words[wi].size() == 1U && words[wi][0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(words[wi][0].text);
                    if (lw == "in") break;
                    if (lw == "at") {
                        if (has_pos) return false;
                        ++wi;
                        if (!parse_grad_position_phrase(
                                words, wi, ctx, resolve_computed, out.cx_pct, out.cy_pct, pos_str)) {
                            return false;
                        }
                        has_pos = true;
                        continue;
                    }
                    if (lw == "circle" || lw == "ellipse") {
                        if (has_shape) return false;
                        has_shape = true;
                        shape_kw = lw;
                        ++wi;
                        continue;
                    }
                    if (lw == "closest-side" || lw == "farthest-side" ||
                        lw == "closest-corner" || lw == "farthest-corner") {
                        if (!size_parts.empty() || has_extent_kw) return false;
                        has_extent_kw = true;
                        size_parts.push_back(lw);
                        ++wi;
                        continue;
                    }
                    return false;
                }
                if (has_extent_kw || size_parts.size() >= 2U) return false;
                std::string ls;
                if (!resolve_grad_len_or_pct_str(words[wi], ctx, resolve_computed, ls)) {
                    return false;
                }
                if (resolve_computed && !ls.empty() && ls[0] == '-') {
                    /* CSS Images 3 §3.2.1: computed explicit radial-gradient radii clamp negative lengths/percentages to 0. */
                    if (ls.ends_with("px")) {
                        ls = "0px";
                    } else if (ls.ends_with("%")) {
                        ls = "0%";
                    }
                }
                size_parts.push_back(ls);
                ++wi;
            }
            if (!has_shape && size_parts.empty() && !has_pos) return false;
            if (!has_shape && !has_extent_kw && size_parts.size() == 1U &&
                size_parts[0].find('%') != std::string::npos) {
                return false;
            }
            if (has_shape && shape_kw == "circle") {
                if (size_parts.size() > 1U) return false;
                spec_parts.push_back("circle");
            } else if (has_shape && shape_kw == "ellipse") {
                /* CSS Images 4: omit default "ellipse" keyword when explicit radii or default size are present */
                if (size_parts.empty() && !has_pos) {
                    spec_parts.push_back("ellipse");
                }
            }
            for (const auto& sp : size_parts) {
                if (size_parts.size() == 1U && sp == "farthest-corner") continue;
                spec_parts.push_back(sp);
            }
            if (has_pos &&
                !(pos_str == "at center" || pos_str == "at center center" ||
                  (resolve_computed && (pos_str == "at 50% 50%" || pos_str == "at 50%")))) {
                spec_parts.push_back(pos_str);
            }
            out.has_specifier = !spec_parts.empty();
        } else if (is_con) {
            bool has_from = false;
            bool has_pos = false;
            std::string from_str;
            std::string pos_str;
            while (wi < words.size()) {
                if (words[wi].size() == 1U && words[wi][0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(words[wi][0].text);
                    if (lw == "in") break;
                    if (lw == "from") {
                        if (has_from || wi + 1U >= words.size()) return false;
                        double fd = 0.0;
                        const auto& ang_w = words[wi + 1U];
                        if (ang_w.size() == 1U && parse_angle_deg(ang_w[0], fd)) {
                            out.angle_deg = fd;
                            from_str = "from " + (resolve_computed
                                                      ? (fmt_grad_num(fd) + "deg")
                                                      : serialize_token_slice(ang_w, 0U, ang_w.size()));
                        } else if (!ang_w.empty() && ang_w[0].kind == TokenKind::Function &&
                                   is_css_math_function_name(ascii_lower(ang_w[0].text)) &&
                                   evaluate_angle_calc_deg(ang_w, 0U, ang_w.size(), ctx, fd)) {
                            out.angle_deg = fd;
                            from_str = "from " + (resolve_computed
                                                      ? (fmt_grad_num(fd) + "deg")
                                                      : serialize_token_slice(ang_w, 0U, ang_w.size()));
                        } else {
                            return false;
                        }
                        has_from = true;
                        wi += 2U;
                        continue;
                    }
                    if (lw == "at") {
                        if (has_pos) return false;
                        ++wi;
                        if (!parse_grad_position_phrase(
                                words, wi, ctx, resolve_computed, out.cx_pct, out.cy_pct, pos_str)) {
                            return false;
                        }
                        has_pos = true;
                        continue;
                    }
                    return false;
                }
                return false;
            }
            if (!has_from && !has_pos) return false;
            if (has_from) spec_parts.push_back(from_str);
            if (has_pos &&
                !(pos_str == "at center" || pos_str == "at center center" ||
                  (resolve_computed && (pos_str == "at 50% 50%" || pos_str == "at 50%")))) {
                spec_parts.push_back(pos_str);
            }
            out.has_specifier = !spec_parts.empty();
        }
        for (size_t si = 0U; si < spec_parts.size(); ++si) {
            if (si > 0U) out.specifier_str.push_back(' ');
            out.specifier_str.append(spec_parts[si]);
        }
    }

    /* Optional trailing "in <color-interpolation-method>" (only if not already parsed) */
    if (wi < words.size()) {
        if (out.has_cim) return false;
        size_t consumed = 0U;
        if (!parse_color_interpolation_method(
                words, wi, consumed, out.cim_space, out.cim_full, out.srgb_linear)) {
            return false;
        }
        out.has_cim = true;
        wi += consumed;
    }

    return wi == words.size();
}

} // namespace

bool parse_gradient_ex_from_tokens(const std::vector<Token>& tokens,
                                   GravityCssColor current_color,
                                   GravityCssGradient& out_grad,
                                   GravityCssGradientKind& out_kind,
                                   bool& out_repeating,
                                   float& out_cx_pct,
                                   float& out_cy_pct,
                                   const GravityCssCalcContext* calc_ctx) {
    out_grad = GravityCssGradient{};
    out_kind = GRAVITY_GRADIENT_LINEAR;
    out_repeating = false;
    out_cx_pct = 50.0F;
    out_cy_pct = 50.0F;

    GravityCssCalcContext stop_ctx{};
    if (calc_ctx != nullptr) {
        stop_ctx = *calc_ctx;
    } else {
        stop_ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        stop_ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        stop_ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        stop_ctx.font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    }
    /* Gradient % stops depend on the tile's painted gradient line length, never box width */
    stop_ctx.percentage_basis_px = -1.0F;

    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(tokens[i].text);
        const bool is_webkit_lin =
            (fn == "-webkit-linear-gradient" || fn == "-webkit-repeating-linear-gradient");
        const bool is_webkit_rad =
            (fn == "-webkit-radial-gradient" || fn == "-webkit-repeating-radial-gradient");
        const bool is_webkit_legacy = is_webkit_lin || is_webkit_rad;
        const bool is_lin =
            (fn == "linear-gradient" || fn == "repeating-linear-gradient" || is_webkit_lin);
        const bool is_rad =
            (fn == "radial-gradient" || fn == "repeating-radial-gradient" || is_webkit_rad);
        const bool is_con = (fn == "conic-gradient" || fn == "repeating-conic-gradient");
        if (!is_lin && !is_rad && !is_con) continue;

        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, i, closed);
        if (!closed || args.empty()) return false;

        out_repeating = (fn.find("repeating-") != std::string::npos);
        out_kind = is_rad ? GRAVITY_GRADIENT_RADIAL
                          : (is_con ? GRAVITY_GRADIENT_CONIC : GRAVITY_GRADIENT_LINEAR);

        ParsedGradientPrelude prelude{};
        if (!parse_gradient_prelude(
                args[0], is_lin, is_rad, is_con, stop_ctx, false, prelude, is_webkit_legacy)) {
            return false;
        }
        const double angle_deg = prelude.angle_deg;
        const bool srgb_linear = prelude.srgb_linear;
        out_cx_pct = prelude.cx_pct;
        out_cy_pct = prelude.cy_pct;
        const size_t stop_start = prelude.is_prelude ? 1U : 0U;

        if (args.size() <= stop_start) return false;
        std::vector<GravityCssGradientStop> stops;
        bool any_length_stop = false;
        bool prev_was_hint = true; /* First item cannot be a color hint */
        for (size_t si = stop_start;
             si < args.size() && stops.size() < static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS);
             ++si) {
            std::vector<Token> color_toks;
            struct ParsedStopPos {
                float position = 0.0F;
                float offset_px = 0.0F;
                bool is_length_px = false;
            };
            std::vector<ParsedStopPos> stop_positions;
            size_t paren_depth = 0U;
            const auto& stop_args = args[si];
            for (size_t ti = 0U; ti < stop_args.size(); ++ti) {
                const Token& tok = stop_args[ti];
                if (tok.kind == TokenKind::Function && paren_depth == 0U &&
                    is_css_math_function_name(ascii_lower(tok.text))) {
                    size_t mdepth = 1U;
                    size_t end_ti = ti + 1U;
                    while (end_ti < stop_args.size() && mdepth > 0U) {
                        if (stop_args[end_ti].kind == TokenKind::Function ||
                            stop_args[end_ti].kind == TokenKind::LeftParen) {
                            ++mdepth;
                        } else if (stop_args[end_ti].kind == TokenKind::RightParen) {
                            --mdepth;
                            if (mdepth == 0U) break;
                        }
                        ++end_ti;
                    }
                    if (mdepth != 0U || end_ti >= stop_args.size()) return false;
                    std::vector<Token> math_toks(
                        stop_args.begin() + static_cast<std::ptrdiff_t>(ti),
                        stop_args.begin() + static_cast<std::ptrdiff_t>(end_ti + 1U));
                    double deg_s = 0.0;
                    double pct_s = 0.0;
                    bool is_pct_s = false;
                    GravityCssLength len_m{};
                    if (is_con && evaluate_angle_calc_deg(math_toks, 0U, math_toks.size(), stop_ctx, deg_s)) {
                        stop_positions.push_back(ParsedStopPos{
                            static_cast<float>(deg_s / kHueCircleDeg), 0.0F, false});
                    } else if (is_con &&
                               evaluate_scalar_or_pct_calc_ex(math_toks, 0U, math_toks.size(), stop_ctx,
                                                              false, true, is_pct_s, pct_s) &&
                               is_pct_s) {
                        stop_positions.push_back(ParsedStopPos{
                            static_cast<float>(pct_s / kPercentDivisor), 0.0F, false});
                    } else if (is_con) {
                        /* CSS Images 4 §3.4: conic-gradient stops accept <angle-percentage> where 100% == 360deg. */
                        constexpr double kConicPctToDeg = kHueCircleDeg / kPercentDivisor;
                        std::vector<Token> angle_sub = math_toks;
                        bool replaced_pct = false;
                        for (Token& mt : angle_sub) {
                            if (mt.kind == TokenKind::Percentage) {
                                mt.kind = TokenKind::Dimension;
                                mt.number_value *= kConicPctToDeg;
                                mt.unit = "deg";
                                replaced_pct = true;
                            }
                        }
                        if (replaced_pct &&
                            evaluate_angle_calc_deg(angle_sub, 0U, angle_sub.size(), stop_ctx, deg_s)) {
                            stop_positions.push_back(ParsedStopPos{
                                static_cast<float>(deg_s / kHueCircleDeg), 0.0F, false});
                        } else {
                            return false;
                        }
                    } else if (!is_con &&
                               parse_length_from_tokens(math_toks, stop_ctx, false, len_m)) {
                        if (len_m.unit == GRAVITY_LEN_PX) {
                            stop_positions.push_back(ParsedStopPos{len_m.value, 0.0F, true});
                            any_length_stop = true;
                        } else if (len_m.unit == GRAVITY_LEN_PERCENT) {
                            stop_positions.push_back(ParsedStopPos{
                                static_cast<float>(len_m.value / kPercentDivisor), 0.0F, false});
                        } else if (len_m.unit == GRAVITY_LEN_CALC) {
                            stop_positions.push_back(ParsedStopPos{
                                static_cast<float>(len_m.percent / kPercentDivisor),
                                len_m.value, false});
                            any_length_stop = true;
                        } else {
                            return false;
                        }
                    } else {
                        return false;
                    }
                    ti = end_ti;
                    continue;
                }
                if (tok.kind == TokenKind::Function || tok.kind == TokenKind::LeftParen) {
                    ++paren_depth;
                    color_toks.push_back(tok);
                    continue;
                }
                if (tok.kind == TokenKind::RightParen) {
                    if (paren_depth > 0U) --paren_depth;
                    color_toks.push_back(tok);
                    continue;
                }
                if (paren_depth > 0U) {
                    color_toks.push_back(tok);
                    continue;
                }
                if (tok.kind == TokenKind::Percentage) {
                    stop_positions.push_back(ParsedStopPos{
                        static_cast<float>(tok.number_value / kPercentDivisor), 0.0F, false});
                } else if (tok.kind == TokenKind::Number && tok.number_value == 0.0) {
                    stop_positions.push_back(ParsedStopPos{0.0F, 0.0F, false});
                } else if (tok.kind == TokenKind::Dimension) {
                    double deg_s = 0.0;
                    GravityCssLength len_s{};
                    if (is_con && parse_angle_deg(tok, deg_s)) {
                        stop_positions.push_back(ParsedStopPos{
                            static_cast<float>(deg_s / kHueCircleDeg), 0.0F, false});
                    } else if (!is_con &&
                               parse_length_from_tokens(std::vector<Token>{tok}, stop_ctx, false, len_s) &&
                               len_s.unit == GRAVITY_LEN_PX) {
                        stop_positions.push_back(ParsedStopPos{len_s.value, 0.0F, true});
                        any_length_stop = true;
                    } else {
                        color_toks.push_back(tok);
                    }
                } else if (tok.kind != TokenKind::Whitespace) {
                    color_toks.push_back(tok);
                }
            }
            if (color_toks.empty()) {
                /* CSS Images 4 §3.4.3: color transition hint between two stops */
                if (prev_was_hint || stop_positions.size() != 1U || si + 1U >= args.size()) {
                    return false;
                }
                prev_was_hint = true;
                continue;
            }
            GravityCssColor sc{};
            if (!parse_color_from_tokens(color_toks, current_color, sc)) {
                return false;
            }
            prev_was_hint = false;
            if (stop_positions.empty()) {
                stops.push_back(GravityCssGradientStop{sc, 0.0F, false, false, 0.0F});
            } else {
                for (size_t pi = 0U;
                     pi < stop_positions.size() &&
                     stops.size() < static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS);
                     ++pi) {
                    stops.push_back(GravityCssGradientStop{
                        sc, stop_positions[pi].position, stop_positions[pi].is_length_px, true,
                        stop_positions[pi].offset_px});
                }
            }
        }
        if (stops.empty()) return false;
        if (!stops.front().has_position) {
            stops.front().position = 0.0F;
            stops.front().is_length_px = false;
            stops.front().has_position = true;
        }
        if (!stops.back().has_position) {
            stops.back().position = 1.0F;
            stops.back().is_length_px = false;
            stops.back().has_position = true;
        }

        if (!any_length_stop) {
            for (size_t k = 0U; k < stops.size(); ++k) {
                if (!stops[k].has_position && k > 0U && k + 1U < stops.size()) {
                    size_t next_set = k + 1U;
                    while (next_set < stops.size() - 1U && !stops[next_set].has_position) ++next_set;
                    const float p0 = stops[k - 1U].position;
                    const float p1 = stops[next_set].position;
                    const size_t span = next_set - (k - 1U);
                    for (size_t m = k; m < next_set; ++m) {
                        stops[m].position =
                            p0 + (p1 - p0) * (static_cast<float>(m - (k - 1U)) / static_cast<float>(span));
                        stops[m].has_position = true;
                    }
                }
            }
        }

        out_grad.has_gradient = true;
        out_grad.srgb_linear = srgb_linear;
        out_grad.angle_deg = static_cast<float>(angle_deg);
        out_grad.stop_count = static_cast<uint8_t>(stops.size());
        for (size_t k = 0U; k < stops.size(); ++k) out_grad.stops[k] = stops[k];
        return true;
    }
    return false;
}

bool parse_linear_gradient_from_tokens(const std::vector<Token>& tokens,
                                       GravityCssColor current_color,
                                       GravityCssGradient& out_grad) {
    GravityCssGradientKind dummy_kind{};
    bool dummy_rep = false;
    float cx = 50.0F, cy = 50.0F;
    return parse_gradient_ex_from_tokens(
        tokens, current_color, out_grad, dummy_kind, dummy_rep, cx, cy);
}

namespace {

bool format_gradient_string_impl(const std::vector<Token>& tokens,
                                 GravityCssColor current_color,
                                 bool prefers_dark,
                                 const GravityCssCalcContext* calc_ctx,
                                 bool resolve_computed,
                                 std::string& out_str) {
    GravityCssGradient dummy_g{};
    GravityCssGradientKind dummy_k{};
    bool dummy_r = false;
    float dcx = 50.0F, dcy = 50.0F;
    if (!parse_gradient_ex_from_tokens(
            tokens, current_color, dummy_g, dummy_k, dummy_r, dcx, dcy, calc_ctx)) {
        return false;
    }
    GravityCssCalcContext stop_ctx{};
    if (calc_ctx != nullptr) {
        stop_ctx = *calc_ctx;
    } else {
        stop_ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        stop_ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        stop_ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        stop_ctx.font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    }
    stop_ctx.percentage_basis_px = -1.0F;

    size_t fn_idx = 0U;
    while (fn_idx < tokens.size() && tokens[fn_idx].kind != TokenKind::Function) ++fn_idx;
    if (fn_idx >= tokens.size()) return false;
    const std::string fn = ascii_lower(tokens[fn_idx].text);
    const bool is_webkit_lin =
        (fn == "-webkit-linear-gradient" || fn == "-webkit-repeating-linear-gradient");
    const bool is_webkit_rad =
        (fn == "-webkit-radial-gradient" || fn == "-webkit-repeating-radial-gradient");
    const bool is_webkit_legacy = is_webkit_lin || is_webkit_rad;
    const bool is_lin =
        (fn == "linear-gradient" || fn == "repeating-linear-gradient" || is_webkit_lin);
    const bool is_rad =
        (fn == "radial-gradient" || fn == "repeating-radial-gradient" || is_webkit_rad);
    const bool is_con = (fn == "conic-gradient" || fn == "repeating-conic-gradient");
    bool closed = false;
    const auto args = split_fn_args_by_comma(tokens, fn_idx, closed);
    if (!closed || args.empty()) return false;

    ParsedGradientPrelude prelude{};
    if (!parse_gradient_prelude(
            args[0], is_lin, is_rad, is_con, stop_ctx, resolve_computed, prelude, is_webkit_legacy)) {
        return false;
    }
    const size_t stop_start = prelude.is_prelude ? 1U : 0U;
    if (stop_start >= args.size()) return false;

    /* CSS Images 4 §3.4: validate color stop list & interpolation hints. */
    auto is_stop_pos = [&](const std::vector<Token>& pt) -> bool {
        if (pt.empty()) return false;
        if (pt.size() == 1U) {
            const Token& tk = pt[0];
            if (tk.kind == TokenKind::Percentage) return true;
            if (tk.kind == TokenKind::Number && tk.number_value == 0.0) return true;
            if (tk.kind == TokenKind::Dimension) {
                double dummy_deg = 0.0;
                if (is_con) return parse_angle_deg(tk, dummy_deg);
                return !parse_angle_deg(tk, dummy_deg);
            }
            return false;
        }
        if (pt[0].kind == TokenKind::Function && is_css_math_function_name(ascii_lower(pt[0].text))) {
            return true;
        }
        return false;
    };
    constexpr size_t kMaxColorStopPositions = 2U;
    bool prev_was_hint = false;
    for (size_t ai = stop_start; ai < args.size(); ++ai) {
        const auto parts = split_tokens_by_space(args[ai]);
        if (parts.empty()) return false;
        bool saw_color = false;
        size_t pos_count = 0U;
        for (const auto& p : parts) {
            if (p.empty()) return false;
            if (is_stop_pos(p)) {
                ++pos_count;
                if (pos_count > kMaxColorStopPositions) return false;
                continue;
            }
            GravityCssColor dummy_c{};
            if (!saw_color && gravity::css_internal::parse_color_with_scheme(
                                  p, current_color, prefers_dark, dummy_c, &stop_ctx)) {
                if (pos_count > 0U) return false;
                saw_color = true;
                continue;
            }
            return false;
        }
        if (!saw_color) {
            /* Interpolation hint: must have exactly 1 position, cannot be first/last/consecutive. */
            if (pos_count != 1U || ai == stop_start || ai + 1U == args.size() || prev_was_hint) {
                return false;
            }
            prev_was_hint = true;
        } else {
            prev_was_hint = false;
        }
    }

    bool has_non_legacy = false;
    for (size_t ai = stop_start; ai < args.size(); ++ai) {
        if (is_non_legacy_color_tokens(args[ai])) {
            has_non_legacy = true;
            break;
        }
    }

    auto fmt_c01 = [](double v, std::string& dst) {
        if (!std::isfinite(v)) { dst.append("0"); return; }
        if (std::fabs(v) < 1e-6) v = 0.0;
        const double rounded = std::round(v);
        if (std::fabs(v - rounded) < 1e-5) {
            dst.append(std::to_string(static_cast<long long>(rounded)));
        } else {
            char buf[kCalcNumFmtBufSize];
            std::snprintf(buf, sizeof(buf), "%.6g", v);
            dst.append(buf);
        }
    };
    auto fmt_col = [&](const std::vector<Token>& ctoks, std::string& out_c) -> bool {
        GravityCssColor c{};
        if (!gravity::css_internal::parse_color_with_scheme(
                ctoks, current_color, prefers_dark, c, &stop_ctx)) {
            return false;
        }
        if (!ctoks.empty() && ctoks[0].kind == TokenKind::Function) {
            const std::string cfn = ascii_lower(ctoks[0].text);
            if (cfn == "color" || cfn == "color-mix") {
                std::array<double, 4> srgb01{};
                GravityCssColor rc{};
                if (resolve_relative_css_color(ctoks, current_color, prefers_dark, srgb01, rc)) {
                    out_c = "color(srgb ";
                    fmt_c01(srgb01[0], out_c); out_c.push_back(' ');
                    fmt_c01(srgb01[1], out_c); out_c.push_back(' ');
                    fmt_c01(srgb01[2], out_c);
                    constexpr double kOpaqueAlphaEpsilon = 1e-5;
                    if (srgb01[3] < 1.0 - kOpaqueAlphaEpsilon) {
                        out_c.append(" / ");
                        fmt_c01(srgb01[3], out_c);
                    }
                    out_c.push_back(')');
                    return true;
                }
            }
        }
        if (c.a == GRAVITY_CSS_CHANNEL_MAX) {
            out_c = "rgb(" + std::to_string(c.r) + ", " + std::to_string(c.g) + ", " +
                    std::to_string(c.b) + ")";
        } else {
            out_c = "rgba(" + std::to_string(c.r) + ", " + std::to_string(c.g) + ", " +
                    std::to_string(c.b) + ", " +
                    fmt_grad_num(static_cast<double>(c.a) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX)) +
                    ")";
        }
        return true;
    };

    out_str = fn + "(";
    bool emitted_any = false;
    if (prelude.is_prelude) {
        std::string pstr;
        if (prelude.has_specifier) {
            pstr = prelude.specifier_str;
        }
        if (prelude.has_cim) {
            /* CSS Images 4 §3.4.2: omit default interpolation space (srgb for legacy, oklab for non-legacy) */
            const bool omit_cim =
                (!has_non_legacy && prelude.cim_full == "srgb") ||
                (has_non_legacy && prelude.cim_full == "oklab");
            if (!omit_cim) {
                if (!pstr.empty()) pstr.push_back(' ');
                pstr.append("in ");
                pstr.append(prelude.cim_full);
            }
        }
        if (!pstr.empty()) {
            out_str.append(pstr);
            emitted_any = true;
        }
    }

    for (size_t ai = stop_start; ai < args.size(); ++ai) {
        if (emitted_any) out_str.append(", ");
        emitted_any = true;
        const auto parts = split_tokens_by_space(args[ai]);
        for (size_t pi = 0U; pi < parts.size(); ++pi) {
            if (pi > 0U) out_str.push_back(' ');
            const auto& p = parts[pi];
            if (resolve_computed) {
                std::string col_s;
                if (fmt_col(p, col_s)) {
                    out_str.append(col_s);
                    continue;
                }
                if (!p.empty() && p[0].kind == TokenKind::Function &&
                    is_css_math_function_name(ascii_lower(p[0].text))) {
                    double deg_s = 0.0;
                    std::string comp_s;
                    if (format_deferred_calc_computed(p, stop_ctx, nullptr, comp_s)) {
                        out_str.append(comp_s);
                        continue;
                    }
                    if (evaluate_angle_calc_deg(p, 0U, p.size(), stop_ctx, deg_s)) {
                        out_str.append(fmt_grad_num(deg_s));
                        out_str.append("deg");
                        continue;
                    }
                }
            }
            if (!resolve_computed && !p.empty()) {
                const bool is_spec_non_kw_srgb =
                    (p.size() == 1U && p[0].kind == TokenKind::Hash) ||
                    (p[0].kind == TokenKind::Function && [&]() {
                        const std::string cfn = ascii_lower(p[0].text);
                        if (cfn != "rgb" && cfn != "rgba" && cfn != "hsl" && cfn != "hsla" && cfn != "hwb") {
                            return false;
                        }
                        for (size_t ci = 1U; ci < p.size(); ++ci) {
                            if (p[ci].kind == TokenKind::Function &&
                                is_css_math_function_name(ascii_lower(p[ci].text))) {
                                return false;
                            }
                            if (p[ci].kind == TokenKind::Ident && ascii_lower(p[ci].text) == "from") {
                                return false;
                            }
                        }
                        return true;
                    }());
                if (is_spec_non_kw_srgb) {
                    std::string col_s;
                    if (fmt_col(p, col_s)) {
                        out_str.append(col_s);
                        continue;
                    }
                }
                if (p[0].kind == TokenKind::Function &&
                    is_css_math_function_name(ascii_lower(p[0].text))) {
                    std::string math_canon;
                    const CalcValueDomain mdom = is_con ? CalcValueDomain::Angle : CalcValueDomain::LengthPercentage;
                    if (canonicalize_css_math_value(p, mdom, true, true, math_canon)) {
                        out_str.append(math_canon);
                        continue;
                    }
                }
            }
            out_str.append(serialize_token_slice(p, 0U, p.size()));
        }
    }
    out_str.push_back(')');
    return true;
}

} // namespace

bool format_gradient_specified_string(const std::vector<Token>& tokens,
                                      GravityCssColor current_color,
                                      std::string& out_str) {
    return format_gradient_string_impl(tokens, current_color, false, nullptr, false, out_str);
}

bool format_gradient_computed_string(const std::vector<Token>& tokens,
                                     GravityCssColor current_color,
                                     bool prefers_dark,
                                     const GravityCssCalcContext* calc_ctx,
                                     std::string& out_str) {
    return format_gradient_string_impl(tokens, current_color, prefers_dark, calc_ctx, true, out_str);
}

bool parse_transform_ex_from_tokens(const std::vector<Token>& tokens,
                                    float font_px,
                                    GravityCssTransform2D& out_xf,
                                    GravityCssTransform3D& out_xf3d,
                                    const GravityCssCalcContext* calc_ctx) {
    out_xf = GravityCssTransform2D{false, kTransformIdentity, 0.0F, 0.0F, kTransformIdentity, 0.0F, 0.0F};
    out_xf3d = GravityCssTransform3D{};
    out_xf3d.m[0] = 1.0F; out_xf3d.m[5] = 1.0F; out_xf3d.m[10] = 1.0F; out_xf3d.m[15] = 1.0F;
    size_t trim_s = 0U, trim_e = tokens.size();
    if (!trim_token_range(tokens, trim_s, trim_e)) return false;
    if (trim_e - trim_s == 1U && tokens[trim_s].kind == TokenKind::Ident &&
        ascii_lower(tokens[trim_s].text) == "none") {
        return true;
    }

    auto mul2d = [](const GravityCssTransform2D& m1, const GravityCssTransform2D& m2) {
        GravityCssTransform2D r{};
        r.has_transform = true;
        r.a = m1.a * m2.a + m1.c * m2.b;
        r.b = m1.b * m2.a + m1.d * m2.b;
        r.c = m1.a * m2.c + m1.c * m2.d;
        r.d = m1.b * m2.c + m1.d * m2.d;
        r.tx = m1.a * m2.tx + m1.c * m2.ty + m1.tx;
        r.ty = m1.b * m2.tx + m1.d * m2.ty + m1.ty;
        return r;
    };
    auto mul4x4 = [](const float* a, const float* b, float* out) {
        float r[16]{};
        /* Standard row-major multiplication: M = A * B */
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                float s = 0.0F;
                for (int k = 0; k < 4; ++k) s += a[row * 4 + k] * b[k * 4 + col];
                r[row * 4 + col] = s;
            }
        }
        for (int i = 0; i < 16; ++i) out[i] = r[i];
    };
    GravityCssCalcContext tctx{};
    if (calc_ctx != nullptr) {
        tctx = *calc_ctx;
        if (tctx.font_px <= 0.0F && font_px > 0.0F) tctx.font_px = font_px;
    } else {
        tctx.root_font_px = font_px > 0.0F ? font_px : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        tctx.font_px = tctx.root_font_px;
        tctx.percentage_basis_px = -1.0F;
    }

    static constexpr float kTransformPctDiv = 100.0F;
    auto read_num = [&](const std::vector<Token>& vt, float& v) -> bool {
        size_t s = 0U, e = vt.size();
        if (!trim_token_range(vt, s, e)) return false;
        if (e - s == 1U && vt[s].kind == TokenKind::Number) {
            v = static_cast<float>(vt[s].number_value);
            return true;
        }
        double dv = 0.0;
        if (parse_scalar_number_ex(
                std::vector<Token>(vt.begin() + static_cast<ptrdiff_t>(s),
                                   vt.begin() + static_cast<ptrdiff_t>(e)),
                tctx, true, dv)) {
            if (std::isnan(dv)) v = 0.0F;
            else if (std::isinf(dv)) {
                constexpr float kTransformInfClamp = 1.0e7F;
                v = (dv > 0.0) ? kTransformInfClamp : -kTransformInfClamp;
            } else {
                v = static_cast<float>(dv);
            }
            return true;
        }
        return false;
    };

    bool any_fn = false;
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::Whitespace || tokens[i].kind == TokenKind::Eof) continue;
        if (tokens[i].kind != TokenKind::Function) return false;
        const std::string fn = ascii_lower(tokens[i].text);
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, i, closed);
        if (closed) {
            size_t depth = 1U;
            size_t end_i = i + 1U;
            for (; end_i < tokens.size(); ++end_i) {
                if (tokens[end_i].kind == TokenKind::Function ||
                    tokens[end_i].kind == TokenKind::LeftParen) {
                    ++depth;
                } else if (tokens[end_i].kind == TokenKind::RightParen) {
                    --depth;
                    if (depth == 0U) break;
                }
            }
            i = end_i;
        } else {
            /* CSS Syntax 3 §5.4.6: EOF closes an open function block cleanly. */
            if (i + 1U >= tokens.size()) return false;
            i = tokens.size() - 1U;
        }

        GravityCssTransform2D op{true, kTransformIdentity, 0.0F, 0.0F, kTransformIdentity, 0.0F, 0.0F};
        float op4[16]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        bool step_3d = false;
        float frac_w = 0.0F;
        float frac_h = 0.0F;
        auto extract_tr = [&](const GravityCssLength& l, float& out_px, float& out_frac) {
            if (l.unit == GRAVITY_LEN_PERCENT) {
                out_px = 0.0F;
                out_frac = l.value / kTransformPctDiv;
            } else if (l.unit == GRAVITY_LEN_CALC) {
                out_px = l.value;
                out_frac = l.percent / kTransformPctDiv;
            } else {
                out_px = l.value;
                out_frac = 0.0F;
            }
        };

        if (fn == "translate" || fn == "translatex" || fn == "translatey" || fn == "translate3d" ||
            fn == "translatez") {
            GravityCssLength lx{}, ly{}, lz{};
            if (args.empty()) return false;
            if (fn == "translatez") {
                if (args.size() != 1U || !parse_length_from_tokens(args[0], tctx, false, lz)) return false;
                if (lz.unit == GRAVITY_LEN_PERCENT) return false;
                op4[11] = lz.value;
                step_3d = true;
                any_fn = true;
            } else if (fn == "translatex") {
                if (args.size() != 1U || !parse_length_from_tokens(args[0], tctx, false, lx)) return false;
                extract_tr(lx, op.tx, frac_w);
                op4[3] = op.tx;
                any_fn = true;
            } else if (fn == "translatey") {
                if (args.size() != 1U || !parse_length_from_tokens(args[0], tctx, false, lx)) return false;
                extract_tr(lx, op.ty, frac_h);
                op4[7] = op.ty;
                any_fn = true;
            } else if (fn == "translate") {
                constexpr size_t kMaxTranslateArgs = 2U;
                if (args.size() > kMaxTranslateArgs || !parse_length_from_tokens(args[0], tctx, false, lx)) {
                    return false;
                }
                extract_tr(lx, op.tx, frac_w);
                if (args.size() == kMaxTranslateArgs) {
                    if (!parse_length_from_tokens(args[1], tctx, false, ly)) return false;
                    extract_tr(ly, op.ty, frac_h);
                }
                op4[3] = op.tx;
                op4[7] = op.ty;
                any_fn = true;
            } else {
                constexpr size_t kTranslate3dArgs = 3U;
                if (args.size() != kTranslate3dArgs ||
                    !parse_length_from_tokens(args[0], tctx, false, lx) ||
                    !parse_length_from_tokens(args[1], tctx, false, ly) ||
                    !parse_length_from_tokens(args[2], tctx, false, lz) ||
                    lz.unit == GRAVITY_LEN_PERCENT) {
                    return false;
                }
                extract_tr(lx, op.tx, frac_w);
                extract_tr(ly, op.ty, frac_h);
                op4[3] = op.tx;
                op4[7] = op.ty;
                op4[11] = lz.value;
                step_3d = true;
                any_fn = true;
            }
        } else if (fn == "scale" || fn == "scalex" || fn == "scaley" || fn == "scale3d" ||
                   fn == "scalez") {
            float s1 = kTransformIdentity, s2 = kTransformIdentity, s3 = kTransformIdentity;
            if (args.empty() || !read_num(args[0], s1)) return false;
            if (fn == "scalex") {
                if (args.size() != 1U) return false;
                op.a = s1;
            } else if (fn == "scaley") {
                if (args.size() != 1U) return false;
                op.d = s1;
            } else if (fn == "scalez") {
                if (args.size() != 1U) return false;
                op4[10] = s1;
                step_3d = true;
            } else if (fn == "scale") {
                constexpr size_t kMaxScaleArgs = 2U;
                if (args.size() > kMaxScaleArgs) return false;
                op.a = s1;
                if (args.size() == kMaxScaleArgs) {
                    if (!read_num(args[1], s2)) return false;
                    op.d = s2;
                } else {
                    op.d = s1;
                }
            } else {
                constexpr size_t kScale3dArgs = 3U;
                if (args.size() != kScale3dArgs || !read_num(args[1], s2) || !read_num(args[2], s3)) {
                    return false;
                }
                op.a = s1;
                op.d = s2;
                op4[10] = s3;
                step_3d = true;
            }
            op4[0] = op.a;
            op4[5] = op.d;
            any_fn = true;
        } else if (fn == "rotate3d" && args.size() == 4U) {
            float ax = 0.0F, ay = 0.0F, az = 0.0F;
            double deg = 0.0;
            if (!read_num(args[0], ax) || !read_num(args[1], ay) || !read_num(args[2], az) ||
                !evaluate_angle_calc_deg(args[3], 0U, args[3].size(), tctx, deg)) {
                return false;
            }
            if (!std::isfinite(deg)) deg = 0.0;
            const double len = std::sqrt(static_cast<double>(ax) * ax +
                                         static_cast<double>(ay) * ay +
                                         static_cast<double>(az) * az);
            if (len > 1e-12) {
                const double ux = ax / len, uy = ay / len, uz = az / len;
                const double rad = deg * (kPiConst / kHalfCircleDeg);
                const double c = std::cos(rad);
                const double s = std::sin(rad);
                const double omc = 1.0 - c;
                op4[0] = static_cast<float>(c + ux * ux * omc);
                op4[1] = static_cast<float>(ux * uy * omc - uz * s);
                op4[2] = static_cast<float>(ux * uz * omc + uy * s);
                op4[4] = static_cast<float>(uy * ux * omc + uz * s);
                op4[5] = static_cast<float>(c + uy * uy * omc);
                op4[6] = static_cast<float>(uy * uz * omc - ux * s);
                op4[8] = static_cast<float>(uz * ux * omc - uy * s);
                op4[9] = static_cast<float>(uz * uy * omc + ux * s);
                op4[10] = static_cast<float>(c + uz * uz * omc);
                op.a = op4[0]; op.b = op4[4]; op.c = op4[1]; op.d = op4[5];
            }
            step_3d = true;
            any_fn = true;
        } else if (fn == "rotate" || fn == "rotatez" || fn == "rotatex" || fn == "rotatey") {
            if (args.size() != 1U) return false;
            double deg = 0.0;
            if (!evaluate_angle_calc_deg(args[0], 0U, args[0].size(), tctx, deg)) return false;
            if (!std::isfinite(deg)) deg = 0.0;
            const double rad = deg * (kPiConst / kHalfCircleDeg);
            const float c = static_cast<float>(std::cos(rad));
            const float s = static_cast<float>(std::sin(rad));
            if (fn == "rotate" || fn == "rotatez") {
                op.a = c; op.b = s; op.c = -s; op.d = c;
                op4[0] = c; op4[1] = -s; op4[4] = s; op4[5] = c;
            } else if (fn == "rotatex") {
                op.d = c;
                op4[5] = c; op4[6] = -s; op4[9] = s; op4[10] = c;
                step_3d = true;
            } else {
                op.a = c;
                op4[0] = c; op4[2] = s; op4[8] = -s; op4[10] = c;
                step_3d = true;
            }
            any_fn = true;
        } else if (fn == "skew" || fn == "skewx" || fn == "skewy") {
            constexpr size_t kMaxSkewArgs = 2U;
            if (args.empty() || ((fn == "skewx" || fn == "skewy") && args.size() != 1U) ||
                (fn == "skew" && args.size() > kMaxSkewArgs)) {
                return false;
            }
            double ax = 0.0, ay = 0.0;
            if (!evaluate_angle_calc_deg(args[0], 0U, args[0].size(), tctx, ax)) return false;
            if (fn == "skewy") {
                op.b = static_cast<float>(std::tan(ax * (kPiConst / kHalfCircleDeg)));
            } else {
                op.c = static_cast<float>(std::tan(ax * (kPiConst / kHalfCircleDeg)));
                if (fn == "skew" && args.size() == kMaxSkewArgs) {
                    if (!evaluate_angle_calc_deg(args[1], 0U, args[1].size(), tctx, ay)) return false;
                    op.b = static_cast<float>(std::tan(ay * (kPiConst / kHalfCircleDeg)));
                }
            }
            op4[1] = op.c; op4[4] = op.b;
            any_fn = true;
        } else if (fn == "perspective") {
            if (args.size() != 1U) return false;
            size_t ps = 0U, pe = args[0].size();
            if (!trim_token_range(args[0], ps, pe)) return false;
            if (pe - ps == 1U && args[0][ps].kind == TokenKind::Ident &&
                ascii_lower(args[0][ps].text) == "none") {
                /* CSS Transforms 2 §11: perspective(none) is identity 2D matrix. */
                any_fn = true;
            } else {
                if (pe - ps == 1U && args[0][ps].kind == TokenKind::Number &&
                    args[0][ps].number_value != 0.0) {
                    return false;
                }
                GravityCssLength pl{};
                if (!parse_length_from_tokens(args[0], tctx, false, pl) ||
                    pl.unit == GRAVITY_LEN_PERCENT || pl.value < 0.0F) {
                    return false;
                }
                const float eff_p = std::max(1.0F, pl.value);
                op4[14] = -1.0F / eff_p;
                out_xf3d.perspective_px = eff_p;
                step_3d = true;
                any_fn = true;
            }
        } else if (fn == "matrix" && args.size() == 6U) {
            std::array<float, 6> m{};
            bool ok = true;
            for (size_t k = 0U; k < 6U; ++k) if (!read_num(args[k], m[k])) ok = false;
            if (!ok) return false;
            /* CSS Viewport §2: translation components of matrix() scale with effective zoom. */
            const float zs = (tctx.zoom_scale > 0.0F) ? tctx.zoom_scale : 1.0F;
            m[4] *= zs;
            m[5] *= zs;
            op.a = m[0]; op.b = m[1]; op.c = m[2]; op.d = m[3]; op.tx = m[4]; op.ty = m[5];
            op4[0] = m[0]; op4[4] = m[1]; op4[1] = m[2]; op4[5] = m[3]; op4[3] = m[4]; op4[7] = m[5];
            any_fn = true;
        } else if (fn == "matrix3d" && args.size() == 16U) {
            bool ok = true;
            for (size_t c = 0U; c < 4U; ++c) {
                for (size_t r = 0U; r < 4U; ++r) {
                    if (!read_num(args[c * 4U + r], op4[r * 4U + c])) ok = false;
                }
            }
            if (!ok) return false;
            /* CSS Viewport §2: translation components of matrix3d() scale with effective zoom. */
            const float zs = (tctx.zoom_scale > 0.0F) ? tctx.zoom_scale : 1.0F;
            op4[3] *= zs;
            op4[7] *= zs;
            op4[11] *= zs;
            op.a = op4[0]; op.b = op4[4]; op.c = op4[1]; op.d = op4[5]; op.tx = op4[3]; op.ty = op4[7];
            step_3d = true;
            any_fn = true;
        } else {
            return false;
        }

        if (any_fn) {
            if (frac_w != 0.0F || frac_h != 0.0F) {
                for (int r = 0; r < 4; ++r) {
                    out_xf3d.pct_w_col[r] += frac_w * out_xf3d.m[r * 4 + 0];
                    out_xf3d.pct_h_col[r] += frac_h * out_xf3d.m[r * 4 + 1];
                }
                out_xf3d.has_pct_translate = true;
            }
            out_xf = mul2d(out_xf, op);
            mul4x4(out_xf3d.m, op4, out_xf3d.m);
            if (step_3d) out_xf3d.has_3d = true;
        }
    }
    return any_fn;
}

bool parse_transform_from_tokens(const std::vector<Token>& tokens,
                                 float font_px,
                                 GravityCssTransform2D& out_xf,
                                 const GravityCssCalcContext* calc_ctx) {
    GravityCssTransform3D dummy3d{};
    return parse_transform_ex_from_tokens(tokens, font_px, out_xf, dummy3d, calc_ctx);
}

bool parse_box_shadow_list_from_tokens(const std::vector<Token>& tokens,
                                       GravityCssColor current_color,
                                       const GravityCssCalcContext& ctx,
                                       GravityCssBoxShadow& out_first,
                                       bool& out_first_inset,
                                       uint8_t& out_extra_count,
                                       GravityCssBoxShadow* out_extra,
                                       bool* out_extra_inset) {
    out_first = GravityCssBoxShadow{};
    out_first_inset = false;
    out_extra_count = 0U;
    for (const auto& t : tokens) {
        if (t.kind == TokenKind::Ident && ascii_lower(t.text) == "none") return true;
    }

    const auto shadow_items = split_tokens_by_comma(tokens);
    bool got_any = false;
    for (const auto& item : shadow_items) {
        const auto parts = split_tokens_by_space(item);
        std::array<float, 4> dims{0.0F, 0.0F, 0.0F, 0.0F};
        size_t dim_count = 0U;
        GravityCssColor col = current_color;
        bool has_col = false;
        bool is_inset = false;
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            if (grp[0].kind == TokenKind::Ident && ascii_lower(grp[0].text) == "inset") {
                is_inset = true;
                continue;
            }
            GravityCssLength l{};
            GravityCssColor parsed_col{};
            if (dim_count < dims.size() && parse_length_from_tokens(grp, ctx, false, l) &&
                l.unit == GRAVITY_LEN_PX) {
                dims[dim_count++] = l.value;
            } else if (!has_col && parse_color_from_tokens(grp, current_color, parsed_col)) {
                col = parsed_col;
                has_col = true;
            }
        }
        if (dim_count < 2U) continue;
        GravityCssBoxShadow s{true, dims[0], dims[1], std::max(0.0F, dims[2]), dims[3], col};
        if (!got_any) {
            out_first = s;
            out_first_inset = is_inset;
            got_any = true;
        } else if (out_extra != nullptr && out_extra_inset != nullptr &&
                   out_extra_count < static_cast<uint8_t>(GRAVITY_CSS_MAX_SHADOWS)) {
            out_extra[out_extra_count] = s;
            out_extra_inset[out_extra_count] = is_inset;
            ++out_extra_count;
        }
    }
    return got_any;
}

bool parse_box_shadow_from_tokens(const std::vector<Token>& tokens,
                                  GravityCssColor current_color,
                                  const GravityCssCalcContext& ctx,
                                  GravityCssBoxShadow& out_shadow) {
    bool dummy_in = false;
    uint8_t dummy_ec = 0U;
    return parse_box_shadow_list_from_tokens(
        tokens, current_color, ctx, out_shadow, dummy_in, dummy_ec, nullptr, nullptr);
}

bool parse_text_shadow_from_tokens(const std::vector<Token>& tokens,
                                   GravityCssColor current_color,
                                   const GravityCssCalcContext& ctx,
                                   GravityCssTextShadow& out_shadow) {
    out_shadow = GravityCssTextShadow{};
    for (const auto& t : tokens) {
        if (t.kind == TokenKind::Ident && ascii_lower(t.text) == "none") return true;
    }
    const auto parts = split_tokens_by_space(tokens);
    std::array<float, 3> dims{0.0F, 0.0F, 0.0F};
    size_t dim_count = 0U;
    GravityCssColor col = current_color;
    bool has_col = false;
    for (const auto& grp : parts) {
        if (grp.empty()) continue;
        GravityCssLength l{};
        GravityCssColor parsed_col{};
        if (dim_count < 3U && parse_length_from_tokens(grp, ctx, false, l) && l.unit == GRAVITY_LEN_PX) {
            dims[dim_count++] = l.value;
        } else if (!has_col && parse_color_from_tokens(grp, current_color, parsed_col)) {
            col = parsed_col;
            has_col = true;
        }
    }
    if (dim_count < 2U) return false;
    out_shadow.has_shadow = true;
    out_shadow.offset_x_px = dims[0];
    out_shadow.offset_y_px = dims[1];
    out_shadow.blur_px = std::max(0.0F, dims[2]);
    out_shadow.color = col;
    return true;
}

bool parse_clip_path_from_tokens(const std::vector<Token>& tokens,
                                 const GravityCssCalcContext& ctx,
                                 GravityCssClipPath& out_clip) {
    out_clip = GravityCssClipPath{};
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::Ident && ascii_lower(tokens[i].text) == "none") return true;
        if (tokens[i].kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(tokens[i].text);
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, i, closed);
        if (closed) {
            size_t depth = 1U;
            size_t end_i = i + 1U;
            for (; end_i < tokens.size(); ++end_i) {
                if (tokens[end_i].kind == TokenKind::Function ||
                    tokens[end_i].kind == TokenKind::LeftParen) {
                    ++depth;
                } else if (tokens[end_i].kind == TokenKind::RightParen) {
                    --depth;
                    if (depth == 0U) break;
                }
            }
            i = end_i;
        } else {
            /* CSS Syntax 3 §5.4.6: EOF closes an open function block cleanly. */
            if (i + 1U >= tokens.size()) return false;
            i = tokens.size() - 1U;
        }

        auto to_norm = [&](const Token& tk) -> float {
            if (tk.kind == TokenKind::Percentage) return static_cast<float>(tk.number_value / 100.0);
            GravityCssLength l{};
            if (parse_length_from_tokens({tk}, ctx, false, l)) return l.value;
            return 0.0F;
        };

        if (fn == "circle" && !args.empty()) {
            out_clip.kind = GRAVITY_CLIP_PATH_CIRCLE;
            out_clip.params[0] = 0.5F;
            out_clip.params[1] = 0.5F;
            out_clip.params[2] = 0.5F;
            const auto ws = split_tokens_by_space(args[0]);
            if (!ws.empty() && ws[0][0].kind != TokenKind::Ident) {
                const Token& rk = ws[0][0];
                out_clip.params[2] = (rk.kind == TokenKind::Percentage)
                                         ? static_cast<float>(rk.number_value / 100.0)
                                         : -to_norm(rk); /* negative = absolute px */
            }
            for (size_t wi = 0U; wi < ws.size(); ++wi) {
                if (ws[wi][0].kind == TokenKind::Ident && ascii_lower(ws[wi][0].text) == "at") {
                    if (wi + 1U < ws.size()) {
                        out_clip.params[0] = (ws[wi + 1U][0].kind == TokenKind::Percentage)
                                                 ? static_cast<float>(ws[wi + 1U][0].number_value / 100.0)
                                                 : 0.5F;
                    }
                    if (wi + 2U < ws.size()) {
                        out_clip.params[1] = (ws[wi + 2U][0].kind == TokenKind::Percentage)
                                                 ? static_cast<float>(ws[wi + 2U][0].number_value / 100.0)
                                                 : 0.5F;
                    }
                }
            }
            return true;
        } else if (fn == "ellipse" && !args.empty()) {
            out_clip.kind = GRAVITY_CLIP_PATH_ELLIPSE;
            out_clip.params[0] = 0.5F; out_clip.params[1] = 0.5F;
            out_clip.params[2] = 0.5F; out_clip.params[3] = 0.5F;
            const auto ws = split_tokens_by_space(args[0]);
            size_t ridx = 0U;
            for (size_t wi = 0U; wi < ws.size(); ++wi) {
                if (ws[wi][0].kind == TokenKind::Ident && ascii_lower(ws[wi][0].text) == "at") {
                    if (wi + 1U < ws.size() && ws[wi + 1U][0].kind == TokenKind::Percentage) {
                        out_clip.params[0] = static_cast<float>(ws[wi + 1U][0].number_value / 100.0);
                    }
                    if (wi + 2U < ws.size() && ws[wi + 2U][0].kind == TokenKind::Percentage) {
                        out_clip.params[1] = static_cast<float>(ws[wi + 2U][0].number_value / 100.0);
                    }
                    break;
                }
                if (ridx < 2U) {
                    out_clip.params[2U + ridx] = (ws[wi][0].kind == TokenKind::Percentage)
                                                     ? static_cast<float>(ws[wi][0].number_value / 100.0)
                                                     : -to_norm(ws[wi][0]);
                    ++ridx;
                }
            }
            return true;
        } else if (fn == "inset" && !args.empty()) {
            out_clip.kind = GRAVITY_CLIP_PATH_INSET;
            const auto ws = split_tokens_by_space(args[0]);
            std::array<float, 4> ins{};
            size_t cnt = 0U;
            for (size_t wi = 0U; wi < ws.size(); ++wi) {
                if (ws[wi][0].kind == TokenKind::Ident && ascii_lower(ws[wi][0].text) == "round") {
                    if (wi + 1U < ws.size()) out_clip.inset_radius = std::fabs(to_norm(ws[wi + 1U][0]));
                    break;
                }
                if (cnt < 4U) {
                    ins[cnt++] = (ws[wi][0].kind == TokenKind::Percentage)
                                     ? static_cast<float>(ws[wi][0].number_value / 100.0)
                                     : -std::fabs(to_norm(ws[wi][0]));
                }
            }
            if (cnt == 1U) ins[1] = ins[2] = ins[3] = ins[0];
            else if (cnt == 2U) { ins[2] = ins[0]; ins[3] = ins[1]; }
            else if (cnt == 3U) ins[3] = ins[1];
            for (size_t k = 0U; k < 4U; ++k) out_clip.params[k] = ins[k];
            return true;
        } else if (fn == "polygon" && !args.empty()) {
            out_clip.kind = GRAVITY_CLIP_PATH_POLYGON;
            out_clip.point_count = 0U;
            for (const auto& pt_toks : args) {
                if (out_clip.point_count >= static_cast<uint8_t>(GRAVITY_CSS_MAX_CLIP_POINTS)) break;
                const auto ws = split_tokens_by_space(pt_toks);
                if (ws.size() < 2U) continue;
                const float x = (ws[0][0].kind == TokenKind::Percentage)
                                    ? static_cast<float>(ws[0][0].number_value / 100.0)
                                    : -to_norm(ws[0][0]);
                const float y = (ws[1][0].kind == TokenKind::Percentage)
                                    ? static_cast<float>(ws[1][0].number_value / 100.0)
                                    : -to_norm(ws[1][0]);
                out_clip.poly_xy[out_clip.point_count * 2U + 0U] = x;
                out_clip.poly_xy[out_clip.point_count * 2U + 1U] = y;
                ++out_clip.point_count;
            }
            return out_clip.point_count >= 3U;
        }
    }
    return false;
}

bool parse_filter_from_tokens(const std::vector<Token>& tokens,
                              GravityCssColor current_color,
                              const GravityCssCalcContext& ctx,
                              GravityCssFilter& out_filter) {
    out_filter = GravityCssFilter{};
    out_filter.brightness = 1.0F;
    out_filter.contrast = 1.0F;
    out_filter.opacity = 1.0F;
    for (const auto& t : tokens) {
        if (t.kind == TokenKind::Ident && ascii_lower(t.text) == "none") return true;
    }

    bool any = false;
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(tokens[i].text);
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, i, closed);
        if (!closed || args.empty()) return false;

        auto read_factor = [](const std::vector<Token>& vt, float& v) -> bool {
            for (const auto& tk : vt) {
                if (tk.kind == TokenKind::Number) { v = static_cast<float>(tk.number_value); return true; }
                if (tk.kind == TokenKind::Percentage) { v = static_cast<float>(tk.number_value / 100.0); return true; }
            }
            return false;
        };

        if (fn == "blur") {
            GravityCssLength l{};
            if (parse_length_from_tokens(args[0], ctx, false, l)) {
                out_filter.blur_px = std::max(0.0F, l.value);
                any = true;
            }
        } else if (fn == "brightness") {
            float v = 1.0F;
            if (read_factor(args[0], v)) { out_filter.brightness = std::max(0.0F, v); any = true; }
        } else if (fn == "contrast") {
            float v = 1.0F;
            if (read_factor(args[0], v)) { out_filter.contrast = std::max(0.0F, v); any = true; }
        } else if (fn == "grayscale") {
            float v = 0.0F;
            if (read_factor(args[0], v)) { out_filter.grayscale = std::clamp(v, 0.0F, 1.0F); any = true; }
        } else if (fn == "opacity") {
            float v = 1.0F;
            if (read_factor(args[0], v)) { out_filter.opacity = std::clamp(v, 0.0F, 1.0F); any = true; }
        } else if (fn == "drop-shadow") {
            if (parse_box_shadow_from_tokens(args[0], current_color, ctx, out_filter.drop_shadow)) {
                out_filter.has_drop_shadow = true;
                any = true;
            }
        }
    }
    return any;
}

GravityCssBorderStyle parse_border_style_kw(std::string_view kw) noexcept {
    if (kw == "solid") return GRAVITY_BORDER_SOLID;
    if (kw == "dashed") return GRAVITY_BORDER_DASHED;
    if (kw == "dotted") return GRAVITY_BORDER_DOTTED;
    if (kw == "double") return GRAVITY_BORDER_DOUBLE;
    if (kw == "hidden") return GRAVITY_BORDER_HIDDEN;
    if (kw == "groove") return GRAVITY_BORDER_GROOVE;
    if (kw == "ridge") return GRAVITY_BORDER_RIDGE;
    if (kw == "inset") return GRAVITY_BORDER_INSET;
    if (kw == "outset") return GRAVITY_BORDER_OUTSET;
    return GRAVITY_BORDER_NONE;
}

void parse_grid_track_list_ex(const std::vector<Token>& tokens,
                              const GravityCssCalcContext& ctx,
                              std::vector<GravityCssGridTrack>& out_tracks,
                              GravityCssAutoRepeat& out_auto_repeat,
                              bool& out_is_subgrid,
                              bool* out_is_masonry,
                              GridParsedLineNames* out_line_names) {
    out_tracks.clear();
    out_auto_repeat = GravityCssAutoRepeat{};
    out_is_subgrid = false;
    if (out_is_masonry != nullptr) *out_is_masonry = false;
    if (out_line_names != nullptr) *out_line_names = GridParsedLineNames{};

    /* Tokenize top-level items keeping `[line-name ...]` blocks as first-class groups. */
    struct RawItem {
        bool is_brackets = false;
        std::vector<Token> toks;
    };
    std::vector<RawItem> items;
    {
        size_t i = 0U;
        const size_t n = tokens.size();
        while (i < n && tokens[i].kind != TokenKind::Eof) {
            if (tokens[i].kind == TokenKind::Whitespace) {
                ++i;
                continue;
            }
            if (tokens[i].kind == TokenKind::LeftSquare) {
                RawItem br;
                br.is_brackets = true;
                ++i;
                while (i < n && tokens[i].kind != TokenKind::RightSquare && tokens[i].kind != TokenKind::Eof) {
                    if (tokens[i].kind == TokenKind::Ident) br.toks.push_back(tokens[i]);
                    ++i;
                }
                if (i < n && tokens[i].kind == TokenKind::RightSquare) ++i;
                items.push_back(std::move(br));
                continue;
            }
            RawItem cur;
            size_t depth = 0U;
            while (i < n && tokens[i].kind != TokenKind::Eof) {
                if (depth == 0U &&
                    (tokens[i].kind == TokenKind::Whitespace || tokens[i].kind == TokenKind::LeftSquare)) {
                    break;
                }
                if (tokens[i].kind == TokenKind::Function || tokens[i].kind == TokenKind::LeftParen) ++depth;
                else if (tokens[i].kind == TokenKind::RightParen && depth > 0U) --depth;
                cur.toks.push_back(tokens[i]);
                ++i;
            }
            if (!cur.toks.empty()) items.push_back(std::move(cur));
        }
    }

    auto emit_bracket_names = [](const std::vector<Token>& toks,
                                 int32_t line_idx,
                                 bool in_rep,
                                 bool after_rep,
                                 GridParsedLineNames* dst) {
        if (dst == nullptr) return;
        for (const Token& tk : toks) {
            if (tk.kind == TokenKind::Ident) {
                dst->lines.push_back(GridParsedNamedLine{tk.text, line_idx, in_rep, after_rep});
            }
        }
    };

    bool seen_subgrid = false;
    bool seen_auto_repeat = false;
    size_t track_count_since_rep = 0U;
    size_t subgrid_line_idx = 0U;

    for (size_t i = 0U; i < items.size(); ++i) {
        if (items[i].is_brackets) {
            if (seen_subgrid) {
                if (seen_auto_repeat) {
                    emit_bracket_names(items[i].toks, static_cast<int32_t>(track_count_since_rep), false, true,
                                       out_line_names);
                    ++track_count_since_rep;
                    if (out_line_names != nullptr) {
                        out_line_names->explicit_after_repeat = track_count_since_rep;
                    }
                } else {
                    emit_bracket_names(items[i].toks, static_cast<int32_t>(subgrid_line_idx), false, false,
                                       out_line_names);
                    ++subgrid_line_idx;
                    if (out_line_names != nullptr) {
                        out_line_names->subgrid_bracket_count =
                            std::max(out_line_names->subgrid_bracket_count, subgrid_line_idx);
                    }
                }
            } else if (seen_auto_repeat) {
                emit_bracket_names(items[i].toks, static_cast<int32_t>(track_count_since_rep), false, true,
                                   out_line_names);
            } else {
                emit_bracket_names(items[i].toks, static_cast<int32_t>(out_tracks.size()), false, false,
                                   out_line_names);
                if (out_line_names != nullptr) {
                    ++out_line_names->subgrid_bracket_count;
                }
            }
            continue;
        }
        const auto& grp = items[i].toks;
        if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(grp[0].text);
            if (lw == "subgrid") {
                out_is_subgrid = true;
                seen_subgrid = true;
                continue;
            }
            if (lw == "masonry") {
                if (out_is_masonry != nullptr) *out_is_masonry = true;
                return;
            }
            if (lw == "none") return;
        }
        if (grp[0].kind == TokenKind::Function && ascii_lower(grp[0].text) == "repeat") {
            /* Parse repeat(<count | auto-fill | auto-fit>, <track-list...>) */
            std::vector<Token> inner;
            for (size_t k = 1U; k + 1U < grp.size(); ++k) inner.push_back(grp[k]);
            const auto comma_parts = split_tokens_by_comma(inner);
            if (comma_parts.size() == 2U && !comma_parts[0].empty()) {
                if (comma_parts[0][0].kind == TokenKind::Ident) {
                    const std::string mode = ascii_lower(comma_parts[0][0].text);
                    if (mode == "auto-fill" || mode == "auto-fit") {
                        std::vector<GravityCssGridTrack> rep;
                        GravityCssAutoRepeat unused_rep{};
                        bool unused_sg = false;
                        GridParsedLineNames rep_ln{};
                        parse_grid_track_list_ex(comma_parts[1], ctx, rep, unused_rep, unused_sg, nullptr,
                                                 out_line_names != nullptr ? &rep_ln : nullptr);
                        if (seen_subgrid && !seen_auto_repeat && rep_ln.subgrid_bracket_count > 0U &&
                            out_line_names != nullptr) {
                            out_line_names->explicit_before_repeat = subgrid_line_idx;
                            out_line_names->repeat_pattern_len = rep_ln.subgrid_bracket_count;
                            for (const auto& rl : rep_ln.lines) {
                                out_line_names->lines.push_back(
                                    GridParsedNamedLine{rl.name, rl.line_index, true, false});
                            }
                            seen_auto_repeat = true;
                            track_count_since_rep = 0U;
                        } else if (!rep.empty()) {
                            out_auto_repeat.mode = (mode == "auto-fill") ? 1U : 2U;
                            out_auto_repeat.insert_index = static_cast<uint8_t>(
                                std::min<size_t>(out_tracks.size(), UINT8_MAX));
                            const size_t cnt = std::min(
                                rep.size(), static_cast<size_t>(GRAVITY_CSS_MAX_AUTO_REPEAT_TRACKS));
                            out_auto_repeat.count = static_cast<uint8_t>(cnt);
                            for (size_t ti = 0U; ti < cnt; ++ti) {
                                out_auto_repeat.tracks[ti] = rep[ti];
                            }
                            if (out_line_names != nullptr) {
                                out_line_names->explicit_before_repeat = out_tracks.size();
                                out_line_names->repeat_pattern_len = cnt;
                                for (const auto& rl : rep_ln.lines) {
                                    out_line_names->lines.push_back(
                                        GridParsedNamedLine{rl.name, rl.line_index, true, false});
                                }
                            }
                            seen_auto_repeat = true;
                            track_count_since_rep = 0U;
                        }
                        continue;
                    }
                }
                int parsed_reps = 0;
                bool has_rep_count = false;
                if (comma_parts[0].size() == 1U && comma_parts[0][0].kind == TokenKind::Number &&
                    comma_parts[0][0].number_is_int) {
                    parsed_reps = static_cast<int>(comma_parts[0][0].number_value);
                    has_rep_count = true;
                } else {
                    double math_reps = 0.0;
                    if (parse_scalar_number_ex(comma_parts[0], ctx, false, math_reps) &&
                        std::isfinite(math_reps)) {
                        parsed_reps = static_cast<int>(std::llround(math_reps));
                        has_rep_count = true;
                    }
                }
                if (has_rep_count) {
                    const int reps = std::clamp(parsed_reps, 1,
                                                static_cast<int>(GRAVITY_CSS_MAX_EXPLICIT_GRID_TRACKS));
                    std::vector<GravityCssGridTrack> repeated;
                    GravityCssAutoRepeat unused_rep{};
                    bool unused_sg = false;
                    GridParsedLineNames rep_ln{};
                    parse_grid_track_list_ex(comma_parts[1], ctx, repeated, unused_rep, unused_sg, nullptr,
                                             out_line_names != nullptr ? &rep_ln : nullptr);
                    if (seen_subgrid) {
                        const int32_t stride = std::max(
                            1, static_cast<int32_t>(rep_ln.subgrid_bracket_count));
                        for (int r = 0; r < reps; ++r) {
                            for (const auto& rl : rep_ln.lines) {
                                if (seen_auto_repeat) {
                                    out_line_names->lines.push_back(GridParsedNamedLine{
                                        rl.name, static_cast<int32_t>(track_count_since_rep) + rl.line_index,
                                        false, true});
                                } else {
                                    out_line_names->lines.push_back(GridParsedNamedLine{
                                        rl.name, static_cast<int32_t>(subgrid_line_idx) + rl.line_index,
                                        false, false});
                                }
                            }
                            if (seen_auto_repeat) {
                                track_count_since_rep += static_cast<size_t>(stride);
                                out_line_names->explicit_after_repeat = track_count_since_rep;
                            } else {
                                subgrid_line_idx += static_cast<size_t>(stride);
                                out_line_names->subgrid_bracket_count =
                                    std::max(out_line_names->subgrid_bracket_count, subgrid_line_idx);
                            }
                        }
                    } else {
                        for (int r = 0; r < reps; ++r) {
                            const size_t base_t = out_tracks.size();
                            for (const auto& tr : repeated) out_tracks.push_back(tr);
                            if (out_line_names != nullptr) {
                                for (const auto& rl : rep_ln.lines) {
                                    if (seen_auto_repeat) {
                                        out_line_names->lines.push_back(GridParsedNamedLine{
                                            rl.name, static_cast<int32_t>(track_count_since_rep) + rl.line_index,
                                            false, true});
                                    } else {
                                        out_line_names->lines.push_back(GridParsedNamedLine{
                                            rl.name, static_cast<int32_t>(base_t) + rl.line_index, false, false});
                                    }
                                }
                            }
                            if (seen_auto_repeat) {
                                track_count_since_rep += repeated.size();
                                if (out_line_names != nullptr) {
                                    out_line_names->explicit_after_repeat = track_count_since_rep;
                                }
                            }
                        }
                    }
                }
            }
            continue;
        }
        if (seen_subgrid) continue;
        bool pushed_track = false;
        if (grp[0].kind == TokenKind::Function && ascii_lower(grp[0].text) == "fit-content") {
            std::vector<Token> inner;
            for (size_t k = 1U; k + 1U < grp.size(); ++k) inner.push_back(grp[k]);
            GravityCssLength lim{};
            if (parse_length_from_tokens(inner, ctx, false, lim)) {
                out_tracks.push_back(GravityCssGridTrack{
                    GravityCssLength{GRAVITY_LEN_FIT_CONTENT, 0.0F, 0.0F}, lim, false});
                pushed_track = true;
            }
        } else if (grp[0].kind == TokenKind::Function && ascii_lower(grp[0].text) == "minmax") {
            std::vector<Token> inner;
            for (size_t k = 1U; k + 1U < grp.size(); ++k) inner.push_back(grp[k]);
            const auto comma_parts = split_tokens_by_comma(inner);
            if (comma_parts.size() == 2U) {
                GravityCssLength mn{};
                GravityCssLength mx{};
                if (parse_length_from_tokens(comma_parts[0], ctx, true, mn) &&
                    parse_length_from_tokens(comma_parts[1], ctx, true, mx)) {
                    out_tracks.push_back(GravityCssGridTrack{mn, mx, true});
                    pushed_track = true;
                }
            }
        } else {
            GravityCssLength len{};
            if (parse_length_from_tokens(grp, ctx, true, len) &&
                len.unit != GRAVITY_LEN_FIT_CONTENT) {
                out_tracks.push_back(GravityCssGridTrack{len, len, false});
                pushed_track = true;
            }
        }
        if (pushed_track && seen_auto_repeat) {
            ++track_count_since_rep;
            if (out_line_names != nullptr) {
                out_line_names->explicit_after_repeat = track_count_since_rep;
            }
        }
    }
}

void parse_grid_track_list(const std::vector<Token>& tokens,
                           const GravityCssCalcContext& ctx,
                           std::vector<GravityCssGridTrack>& out_tracks) {
    GravityCssAutoRepeat rep{};
    bool sg = false;
    parse_grid_track_list_ex(tokens, ctx, out_tracks, rep, sg, nullptr, nullptr);
}

bool parse_anchor_function_tokens(const std::vector<Token>& tokens,
                                  const GravityCssCalcContext& ctx,
                                  bool is_size_fn,
                                  GravityCssAnchorSpec& out_spec,
                                  GravityCssLength& out_fallback,
                                  bool& out_has_fallback) {
    /* CSS Anchor Positioning Level 1 §4.1 / §4.2:
     * anchor( <anchor-element>? && <anchor-side>, <length-percentage>? )
     * anchor-size( [ <anchor-element> || <anchor-size> ]?, <length-percentage>? ) */
    out_spec = GravityCssAnchorSpec{};
    out_has_fallback = false;
    size_t s = 0U;
    size_t e = tokens.size();
    while (s < e && tokens[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && tokens[e - 1U].kind == TokenKind::Whitespace) --e;
    if (e < s + 2U || tokens[s].kind != TokenKind::Function) return false;
    const std::string fn = ascii_lower(tokens[s].text);
    const std::string_view expected = is_size_fn ? "anchor-size" : "anchor";
    if (fn != expected || tokens[e - 1U].kind != TokenKind::RightParen) return false;

    std::vector<Token> inner(tokens.begin() + static_cast<ptrdiff_t>(s + 1U),
                             tokens.begin() + static_cast<ptrdiff_t>(e - 1U));
    const auto comma_parts = split_tokens_by_comma(inner);
    if (comma_parts.size() > 2U) return false;
    if (comma_parts.empty()) {
        if (!is_size_fn) return false;
    } else if (comma_parts.size() == 2U && comma_parts[0].empty()) {
        return false;
    }

    const auto head_parts = comma_parts.empty() ? std::vector<std::vector<Token>>{}
                                                : split_tokens_by_space(comma_parts[0]);
    if (head_parts.size() > 2U) return false;
    if (!is_size_fn && head_parts.empty()) return false;

    std::string name_part;
    bool has_edge = false;
    GravityCssAnchorEdge edge = GRAVITY_ANCHOR_EDGE_NONE;
    float pct_ratio = 0.0F;

    auto parse_side_or_size = [&](const std::vector<Token>& grp) -> bool {
        if (grp.empty()) return false;
        if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(grp[0].text);
            if (!is_size_fn) {
                if (kw == "top") { edge = GRAVITY_ANCHOR_TOP; return true; }
                if (kw == "right") { edge = GRAVITY_ANCHOR_RIGHT; return true; }
                if (kw == "bottom") { edge = GRAVITY_ANCHOR_BOTTOM; return true; }
                if (kw == "left") { edge = GRAVITY_ANCHOR_LEFT; return true; }
                if (kw == "start" || kw == "self-start") { edge = GRAVITY_ANCHOR_START; return true; }
                if (kw == "end" || kw == "self-end") { edge = GRAVITY_ANCHOR_END; return true; }
                if (kw == "center") { edge = GRAVITY_ANCHOR_CENTER; pct_ratio = kAnchorCenterRatio; return true; }
                if (kw == "inside") { edge = GRAVITY_ANCHOR_INSIDE; return true; }
                if (kw == "outside") { edge = GRAVITY_ANCHOR_OUTSIDE; return true; }
            } else {
                if (kw == "width") { edge = GRAVITY_ANCHOR_SIZE_WIDTH; return true; }
                if (kw == "height") { edge = GRAVITY_ANCHOR_SIZE_HEIGHT; return true; }
                if (kw == "block" || kw == "self-block") { edge = GRAVITY_ANCHOR_SIZE_BLOCK; return true; }
                if (kw == "inline" || kw == "self-inline") { edge = GRAVITY_ANCHOR_SIZE_INLINE; return true; }
            }
            return false;
        }
        if (!is_size_fn) {
            double pct_val = 0.0;
            bool ok_pct = false;
            if (grp.size() == 1U && grp[0].kind == TokenKind::Percentage) {
                pct_val = grp[0].number_value;
                ok_pct = std::isfinite(pct_val);
            } else if (grp[0].kind == TokenKind::Function &&
                       is_css_math_function_name(ascii_lower(grp[0].text))) {
                bool is_pct = false;
                if (evaluate_scalar_or_pct_calc_ex(grp, 0U, grp.size(), ctx, false, true, is_pct, pct_val) &&
                    is_pct && std::isfinite(pct_val)) {
                    ok_pct = true;
                }
            }
            if (ok_pct) {
                pct_ratio = static_cast<float>(pct_val / kPercentDivisor);
                edge = (std::fabs(pct_val - kAnchorMidPct) < kAnchorMidPctEps)
                           ? GRAVITY_ANCHOR_CENTER
                           : GRAVITY_ANCHOR_START;
                return true;
            }
        }
        return false;
    };

    for (const auto& grp : head_parts) {
        if (grp.size() == 1U && grp[0].kind == TokenKind::Ident && grp[0].text.starts_with("--")) {
            if (!name_part.empty()) return false;
            name_part = grp[0].text;
        } else if (!has_edge && parse_side_or_size(grp)) {
            has_edge = true;
        } else {
            return false;
        }
    }
    if (!is_size_fn && !has_edge) return false;
    if (is_size_fn && !has_edge) {
        /* CSS Anchor Positioning 1 §4.2: omitted <anchor-size> resolves against the same axis as the property. */
        edge = GRAVITY_ANCHOR_CENTER;
    }

    if (comma_parts.size() == 2U) {
        if (!parse_length_from_tokens(comma_parts[1], ctx, true, out_fallback)) {
            return false;
        }
        out_has_fallback = true;
    }
    out_spec.has_anchor = true;
    out_spec.edge = edge;
    out_spec.ratio = pct_ratio;
    out_spec.fallback_px = (out_has_fallback && out_fallback.unit == GRAVITY_LEN_PX)
                               ? out_fallback.value
                               : 0.0F;
    if (!name_part.empty()) {
        const size_t copy_n = std::min(name_part.size(),
                                       static_cast<size_t>(GRAVITY_CSS_ANCHOR_NAME_MAX - 1));
        std::copy_n(name_part.data(), copy_n, out_spec.target_name);
        out_spec.target_name[copy_n] = '\0';
    }
    return true;
}

bool parse_scalar_number_ex(const std::vector<Token>& tokens,
                            const GravityCssCalcContext& ctx,
                            bool allow_nonfinite,
                            double& out_val) {
    GravityCssLength cl{};
    bool is_sc = false;
    if (!evaluate_calc_tokens(tokens, 0U, tokens.size(), ctx, cl, nullptr, nullptr, &is_sc) ||
        !is_sc) {
        return false;
    }
    out_val = static_cast<double>(cl.value);
    return allow_nonfinite || std::isfinite(out_val);
}

bool parse_scalar_number_from_tokens(const std::vector<Token>& tokens,
                                     const GravityCssCalcContext& ctx,
                                     double& out_val) {
    return parse_scalar_number_ex(tokens, ctx, false, out_val);
}

} /* namespace gravity::css_internal */

extern "C" {

bool gravity_css_parse_color(const char* text, size_t len, GravityCssColor* out_color) {
    if (out_color == nullptr || (text == nullptr && len > 0U)) {
        return false;
    }
    std::vector<gravity::css_internal::Token> tokens;
    gravity::css_internal::tokenize_css(std::string_view(text != nullptr ? text : "", len), tokens);
    return gravity::css_internal::parse_color_from_tokens(tokens, GravityCssColor{0, 0, 0, 255}, *out_color);
}

GravityStatus gravity_css_calc_eval(const char* expr,
                                    size_t len,
                                    const GravityCssCalcContext* ctx,
                                    GravityCssLength* out_result) {
    if (out_result == nullptr || (expr == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityCssCalcContext local_ctx{};
    if (ctx != nullptr) {
        local_ctx = *ctx;
    } else {
        local_ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        local_ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        local_ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        local_ctx.font_px = local_ctx.root_font_px;
        local_ctx.percentage_basis_px = 0.0F;
    }
    std::vector<gravity::css_internal::Token> tokens;
    gravity::css_internal::tokenize_css(std::string_view(expr != nullptr ? expr : "", len), tokens);
    if (!gravity::css_internal::evaluate_calc_tokens(
            tokens, 0U, tokens.empty() ? 0U : tokens.size() - 1U, local_ctx, *out_result)) {
        return GRAVITY_ERR_SYNTAX;
    }
    return GRAVITY_OK;
}

} /* extern "C" */
