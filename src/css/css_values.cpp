#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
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

void xyz_d65_to_linear_srgb(double X, double Y, double Z,
                            double& rl, double& gl, double& bl) noexcept {
    rl = 3.2409699419 * X - 1.5373831776 * Y - 0.4986107603 * Z;
    gl = -0.9692436363 * X + 1.8759675015 * Y + 0.0415550574 * Z;
    bl = 0.0556300797 * X - 0.2039769589 * Y + 1.0569715142 * Z;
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
    const double cur_font = ctx.font_px > 0.0F ? static_cast<double>(ctx.font_px) : root_font;
    const double vw = static_cast<double>(ctx.viewport_width_px);
    const double vh = static_cast<double>(ctx.viewport_height_px);
    const double dpi = static_cast<double>(GRAVITY_CSS_DPI_BASE);

    if (u == "px") { out_px = val; return true; }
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
    if (u == "in") { out_px = val * dpi; return true; }
    if (u == "pt") {
        out_px = val * dpi / static_cast<double>(GRAVITY_CSS_POINTS_PER_INCH);
        return true;
    }
    if (u == "pc") {
        out_px = val * dpi / static_cast<double>(GRAVITY_CSS_PICAS_PER_INCH);
        return true;
    }
    if (u == "cm") {
        out_px = val * dpi * static_cast<double>(GRAVITY_CSS_CM_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_CM_PER_INCH_NUM);
        return true;
    }
    if (u == "mm") {
        out_px = val * dpi * static_cast<double>(GRAVITY_CSS_MM_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_MM_PER_INCH_NUM);
        return true;
    }
    if (u == "q") {
        out_px = val * dpi * static_cast<double>(GRAVITY_CSS_Q_PER_INCH_DEN) /
                 static_cast<double>(GRAVITY_CSS_Q_PER_INCH_NUM);
        return true;
    }
    if (u == "vw" || u == "dvw" || u == "svw" || u == "lvw" || u == "cqw") {
        out_px = val * vw / kPercentDivisor;
        return true;
    }
    if (u == "vh" || u == "dvh" || u == "svh" || u == "lvh" || u == "cqh") {
        out_px = val * vh / kPercentDivisor;
        return true;
    }
    if (u == "vi" || u == "cqi") {
        out_px = val * ((ctx.vertical_writing_mode != 0U) ? vh : vw) / kPercentDivisor;
        return true;
    }
    if (u == "vb" || u == "cqb") {
        out_px = val * ((ctx.vertical_writing_mode != 0U) ? vw : vh) / kPercentDivisor;
        return true;
    }
    if (u == "vmin" || u == "dvmin" || u == "svmin" || u == "lvmin" || u == "cqmin") {
        out_px = val * std::min(vw, vh) / kPercentDivisor;
        return true;
    }
    if (u == "vmax" || u == "dvmax" || u == "svmax" || u == "lvmax" || u == "cqmax") {
        out_px = val * std::max(vw, vh) / kPercentDivisor;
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
                          GravityCssColor& out) {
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
            args[prefers_dark ? 1U : 0U], current_color, prefers_dark, out);
    }

    if (is_mix) {
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, idx, closed);
        if (!closed || args.size() != 3U) return false;

        std::string space = "srgb";
        const auto space_toks = split_tokens_by_space(args[0]);
        for (const auto& st : space_toks) {
            if (!st.empty() && st[0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(st[0].text);
                if (kw != "in") space = kw;
            }
        }
        auto parse_mix_item = [&](const std::vector<Token>& item, GravityCssColor& c_out,
                                  double& pct_out, bool& has_pct) -> bool {
            has_pct = false;
            pct_out = 0.0;
            std::vector<Token> color_toks;
            for (const Token& tok : item) {
                if (tok.kind == TokenKind::Percentage) {
                    pct_out = tok.number_value;
                    has_pct = true;
                } else if (tok.kind != TokenKind::Whitespace) {
                    color_toks.push_back(tok);
                }
            }
            return !color_toks.empty() &&
                   gravity::css_internal::parse_color_with_scheme(
                       color_toks, current_color, prefers_dark, c_out);
        };
        GravityCssColor c1{};
        GravityCssColor c2{};
        double p1 = 0.0;
        double p2 = 0.0;
        bool has_p1 = false;
        bool has_p2 = false;
        if (!parse_mix_item(args[1], c1, p1, has_p1) || !parse_mix_item(args[2], c2, p2, has_p2)) {
            return false;
        }
        if (!has_p1 && !has_p2) { p1 = 50.0; p2 = 50.0; }
        else if (has_p1 && !has_p2) { p2 = kPercentDivisor - p1; }
        else if (!has_p1 && has_p2) { p1 = kPercentDivisor - p2; }
        const double sum = p1 + p2;
        if (sum <= 0.0) return false;
        const double w1 = p1 / sum;
        const double w2 = p2 / sum;
        const double a_mix =
            (static_cast<double>(c1.a) * w1 + static_cast<double>(c2.a) * w2) /
            static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
        if (space == "oklab" || space == "oklch") {
            double l1 = 0.0, a1 = 0.0, b1 = 0.0;
            double l2 = 0.0, a2 = 0.0, b2 = 0.0;
            color_to_oklab(c1, l1, a1, b1);
            color_to_oklab(c2, l2, a2, b2);
            oklab_to_color(l1 * w1 + l2 * w2, a1 * w1 + a2 * w2, b1 * w1 + b2 * w2, a_mix, out);
        } else {
            out = GravityCssColor{
                clamp_u8(static_cast<double>(c1.r) * w1 + static_cast<double>(c2.r) * w2),
                clamp_u8(static_cast<double>(c1.g) * w1 + static_cast<double>(c2.g) * w2),
                clamp_u8(static_cast<double>(c1.b) * w1 + static_cast<double>(c2.b) * w2),
                clamp_u8(clamp_01(a_mix) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
        }
        return true;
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
        if ((args.size() != 4U && args.size() != 5U) || args[0].kind != TokenKind::Ident) {
            return false;
        }
        const std::string space = ascii_lower(args[0].text);
        double alpha = 1.0;
        if (args.size() == 5U && !read_alpha(args[4], alpha)) return false;
        std::array<double, 3> ch{};
        for (size_t k = 0U; k < 3U; ++k) {
            const Token& ct = args[1U + k];
            if (is_none_tok(ct)) ch[k] = 0.0;
            else if (ct.kind == TokenKind::Number) ch[k] = ct.number_value;
            else if (ct.kind == TokenKind::Percentage) ch[k] = ct.number_value / kPercentDivisor;
            else return false;
        }
        auto lin_a98 = [](double v) noexcept {
            const double sgn = (v < 0.0) ? -1.0 : 1.0;
            return sgn * std::pow(std::fabs(v), 563.0 / 256.0);
        };
        auto lin_rec2020 = [](double v) noexcept {
            constexpr double alpha_r = 1.09929682680944;
            constexpr double beta_r = 0.018053968510807;
            const double sgn = (v < 0.0) ? -1.0 : 1.0;
            const double av = std::fabs(v);
            if (av < beta_r * 4.5) return v / 4.5;
            return sgn * std::pow((av + alpha_r - 1.0) / alpha_r, 1.0 / 0.45);
        };
        auto lin_prophoto = [](double v) noexcept {
            const double sgn = (v < 0.0) ? -1.0 : 1.0;
            const double av = std::fabs(v);
            if (av <= 16.0 / 512.0) return v / 16.0;
            return sgn * std::pow(av, 1.8);
        };
        double rl = 0.0, gl = 0.0, bl = 0.0;
        if (space == "srgb") {
            out = GravityCssColor{
                clamp_u8(clamp_01(ch[0]) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX)),
                clamp_u8(clamp_01(ch[1]) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX)),
                clamp_u8(clamp_01(ch[2]) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX)),
                clamp_u8(alpha * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
            return true;
        } else if (space == "srgb-linear") {
            rl = ch[0]; gl = ch[1]; bl = ch[2];
        } else if (space == "display-p3") {
            auto p3_lin = [](double v) noexcept {
                const double av = std::fabs(v);
                if (av <= 0.04045) return v / 12.92;
                return (v < 0.0 ? -1.0 : 1.0) * std::pow((av + 0.055) / 1.055, 2.4);
            };
            const double lr = p3_lin(ch[0]);
            const double lg = p3_lin(ch[1]);
            const double lb = p3_lin(ch[2]);
            /* Display-P3 linear -> XYZ D65 -> linear sRGB */
            const double X = 0.4865709486 * lr + 0.2656676932 * lg + 0.1982172852 * lb;
            const double Y = 0.2289745641 * lr + 0.6917385218 * lg + 0.0792869141 * lb;
            const double Z = 0.0000000000 * lr + 0.0451133819 * lg + 1.0439443689 * lb;
            xyz_d65_to_linear_srgb(X, Y, Z, rl, gl, bl);
        } else if (space == "a98-rgb") {
            const double lr = lin_a98(ch[0]);
            const double lg = lin_a98(ch[1]);
            const double lb = lin_a98(ch[2]);
            const double X = 0.5766690429 * lr + 0.1855582379 * lg + 0.1882286462 * lb;
            const double Y = 0.2973449753 * lr + 0.6273635663 * lg + 0.0752914585 * lb;
            const double Z = 0.0270313614 * lr + 0.0706888525 * lg + 0.9913375368 * lb;
            xyz_d65_to_linear_srgb(X, Y, Z, rl, gl, bl);
        } else if (space == "rec2020") {
            const double lr = lin_rec2020(ch[0]);
            const double lg = lin_rec2020(ch[1]);
            const double lb = lin_rec2020(ch[2]);
            const double X = 0.6369580483 * lr + 0.1446169036 * lg + 0.1688809752 * lb;
            const double Y = 0.2627002120 * lr + 0.6779980715 * lg + 0.0593017165 * lb;
            const double Z = 0.0000000000 * lr + 0.0280726930 * lg + 1.0609850577 * lb;
            xyz_d65_to_linear_srgb(X, Y, Z, rl, gl, bl);
        } else if (space == "prophoto-rgb") {
            const double lr = lin_prophoto(ch[0]);
            const double lg = lin_prophoto(ch[1]);
            const double lb = lin_prophoto(ch[2]);
            const double X = 0.7977604897 * lr + 0.1351858372 * lg + 0.0313493496 * lb;
            const double Y = 0.2880711282 * lr + 0.7118432178 * lg + 0.0000856540 * lb;
            const double Z = 0.0000000000 * lr + 0.0000000000 * lg + 0.8251046025 * lb;
            rl = 3.1338561 * X - 1.6168667 * Y - 0.4906146 * Z;
            gl = -0.9787684 * X + 1.9161415 * Y + 0.0334540 * Z;
            bl = 0.0719453 * X - 0.2289914 * Y + 1.4052427 * Z;
        } else if (space == "xyz" || space == "xyz-d65") {
            xyz_d65_to_linear_srgb(ch[0], ch[1], ch[2], rl, gl, bl);
        } else if (space == "xyz-d50") {
            rl = 3.1338561 * ch[0] - 1.6168667 * ch[1] - 0.4906146 * ch[2];
            gl = -0.9787684 * ch[0] + 1.9161415 * ch[1] + 0.0334540 * ch[2];
            bl = 0.0719453 * ch[0] - 0.2289914 * ch[1] + 1.4052427 * ch[2];
        } else {
            return false;
        }
        out = GravityCssColor{
            linear_to_srgb_u8(rl), linear_to_srgb_u8(gl), linear_to_srgb_u8(bl),
            clamp_u8(clamp_01(alpha) * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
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

/* Affine algebraic quantity for CSS calc(): px_part + pct_part% or pure scalar */
struct CalcVal {
    double px = 0.0;
    double pct = 0.0;
    bool is_scalar = true;
    bool is_angle = false;
    bool has_deferred = false;
    bool has_pct_operand = false;
    bool is_time = false;
};

class CalcParser {
public:
    CalcParser(const std::vector<Token>& tokens,
               size_t start,
               size_t end,
               const GravityCssCalcContext& ctx,
               const CssFontMetricHint* metric_hint,
               bool has_size_var = false,
               double size_var_px = 0.0)
        : tokens_(tokens),
          pos_(start),
          end_(end),
          ctx_(ctx),
          metric_hint_(metric_hint),
          has_size_var_(has_size_var),
          size_var_px_(size_var_px) {}

    bool parse_expr(CalcVal& out, int depth) {
        if (depth > kMaxCalcRecursion) return false;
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
                if (out.is_scalar != rhs.is_scalar || out.is_angle != rhs.is_angle ||
                    out.is_time != rhs.is_time) {
                    /* CSS Values 4 §10.4: adding/subtracting mismatched dimensions or <number> is invalid */
                    return false;
                }
                if (op == '+') {
                    out.px += rhs.px;
                    out.pct += rhs.pct;
                } else {
                    out.px -= rhs.px;
                    out.pct -= rhs.pct;
                }
                out.is_scalar = out.is_scalar && rhs.is_scalar;
                out.is_angle = out.is_angle || rhs.is_angle;
                out.is_time = out.is_time || rhs.is_time;
                out.has_deferred = out.has_deferred || rhs.has_deferred;
                out.has_pct_operand = out.has_pct_operand || rhs.has_pct_operand;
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
    void skip_ws() noexcept {
        while (pos_ < end_ && tokens_[pos_].kind == TokenKind::Whitespace) ++pos_;
    }

    double to_px(const CalcVal& v) const noexcept {
        return v.px + (v.pct / kPercentDivisor) * static_cast<double>(ctx_.percentage_basis_px);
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
                    if (out.is_scalar) {
                        const double s = out.px;
                        out.px = rhs.px * s;
                        out.pct = rhs.has_pct_operand ? (rhs.pct * s) : 0.0;
                        out.is_scalar = rhs.is_scalar;
                        out.is_angle = rhs.is_angle;
                        out.is_time = rhs.is_time;
                        out.has_deferred = out.has_deferred || rhs.has_deferred;
                        out.has_pct_operand = rhs.has_pct_operand;
                    } else if (rhs.is_scalar) {
                        out.px *= rhs.px;
                        out.pct = out.has_pct_operand ? (out.pct * rhs.px) : 0.0;
                        out.has_deferred = out.has_deferred || rhs.has_deferred;
                        out.has_pct_operand = out.has_pct_operand || rhs.has_pct_operand;
                    } else {
                        return false;
                    }
                } else {
                    if (rhs.is_scalar) {
                        const double den = rhs.px;
                        out.px = (out.px == 0.0 && den == 0.0)
                                     ? std::numeric_limits<double>::quiet_NaN()
                                     : (out.px / den);
                        out.pct = out.has_pct_operand
                                      ? ((out.pct == 0.0 && den == 0.0)
                                             ? std::numeric_limits<double>::quiet_NaN()
                                             : (out.pct / den))
                                      : 0.0;
                        out.has_deferred = out.has_deferred || rhs.has_deferred;
                        out.has_pct_operand = out.has_pct_operand || rhs.has_pct_operand;
                    } else if ((out.is_angle && rhs.is_angle) || (out.is_time && rhs.is_time)) {
                        const double res = (out.px == 0.0 && rhs.px == 0.0)
                                               ? std::numeric_limits<double>::quiet_NaN()
                                               : (out.px / rhs.px);
                        out = CalcVal{res, 0.0, true, false,
                                      out.has_deferred || rhs.has_deferred};
                    } else if (!out.is_scalar && !out.is_angle && !out.is_time &&
                               !rhs.is_scalar && !rhs.is_angle && !rhs.is_time &&
                               std::fabs(out.pct) < kZeroEpsilon && std::fabs(rhs.pct) < kZeroEpsilon) {
                        const double res = (out.px == 0.0 && rhs.px == 0.0)
                                               ? std::numeric_limits<double>::quiet_NaN()
                                               : (out.px / rhs.px);
                        out = CalcVal{res, 0.0, true, false,
                                      out.has_deferred || rhs.has_deferred};
                    } else {
                        return false;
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
            if (pos_ >= end_ || tokens_[pos_].kind != TokenKind::RightParen) return false;
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Function) {
            const std::string fn = ascii_lower(t.text);
            ++pos_;
            if (fn == "sibling-index" || fn == "sibling-count") {
                skip_ws();
                if (pos_ >= end_ || tokens_[pos_].kind != TokenKind::RightParen) return false;
                ++pos_;
                const uint32_t raw = (fn == "sibling-index") ? ctx_.sibling_index : ctx_.sibling_count;
                const double val = static_cast<double>(raw > 0U ? raw : 1U);
                out = CalcVal{val, 0.0, true, false, false};
                return true;
            }
            std::vector<CalcVal> args;
            std::string round_mode = "nearest";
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
            }
            while (pos_ < end_) {
                skip_ws();
                CalcVal arg;
                if (!parse_expr(arg, depth + 1)) return false;
                args.push_back(arg);
                skip_ws();
                if (pos_ < end_ && tokens_[pos_].kind == TokenKind::Comma) {
                    ++pos_;
                    continue;
                }
                break;
            }
            if (pos_ >= end_ || tokens_[pos_].kind != TokenKind::RightParen || args.empty()) {
                return false;
            }
            ++pos_;
            auto any_deferred = [&]() noexcept {
                for (const CalcVal& cv : args) {
                    if (cv.has_deferred || (cv.pct != 0.0 && ctx_.percentage_basis_px <= 0.0F)) {
                        return true;
                    }
                }
                return false;
            };
            if (fn == "calc" && args.size() == 1U) {
                out = args[0];
                return true;
            }
            auto all_args_same_kind = [&]() noexcept -> bool {
                for (size_t i = 1U; i < args.size(); ++i) {
                    if (args[i].is_scalar != args[0].is_scalar ||
                        args[i].is_angle != args[0].is_angle ||
                        args[i].is_time != args[0].is_time) {
                        return false;
                    }
                }
                return true;
            };
            auto val_of = [&](const CalcVal& c) noexcept -> double {
                return c.is_scalar ? c.px : to_px(c);
            };
            auto any_nan = [&]() noexcept -> bool {
                for (const CalcVal& cv : args) {
                    if (std::isnan(cv.px) || std::isnan(cv.pct)) return true;
                }
                return false;
            };
            if (fn == "min" || fn == "max") {
                if (!all_args_same_kind()) return false;
                if (any_nan()) {
                    out = CalcVal{std::numeric_limits<double>::quiet_NaN(), 0.0,
                                  args[0].is_scalar, args[0].is_angle, false, false, args[0].is_time};
                    return true;
                }
                out = args[0];
                const bool has_pct_or_def = any_deferred();
                for (size_t i = 1U; i < args.size(); ++i) {
                    const double a = val_of(out);
                    const double b = val_of(args[i]);
                    const bool lt_zero = (a == 0.0 && b == 0.0) && (std::signbit(b) && !std::signbit(a));
                    const bool gt_zero = (a == 0.0 && b == 0.0) && (!std::signbit(b) && std::signbit(a));
                    if ((fn == "min" && (b < a || lt_zero)) ||
                        (fn == "max" && (b > a || gt_zero))) {
                        out = args[i];
                    }
                }
                if (args.size() > 1U && has_pct_or_def) out.has_deferred = true;
                return true;
            }
            if (fn == "clamp" && args.size() == 3U) {
                if (!all_args_same_kind()) return false;
                if (any_nan()) {
                    out = CalcVal{std::numeric_limits<double>::quiet_NaN(), 0.0,
                                  args[0].is_scalar, args[0].is_angle, false, false, args[0].is_time};
                    return true;
                }
                const double lo = val_of(args[0]);
                const double val = val_of(args[1]);
                const double hi = val_of(args[2]);
                auto css_less = [](double x, double y) noexcept -> bool {
                    if (x < y) return true;
                    return (x == 0.0 && y == 0.0 && std::signbit(x) && !std::signbit(y));
                };
                if (css_less(hi, val)) out = args[2];
                else out = args[1];
                const double mid_v = val_of(out);
                if (css_less(mid_v, lo)) out = args[0];
                if (any_deferred()) out.has_deferred = true;
                return true;
            }
            if (fn == "abs" && args.size() == 1U) {
                if (args[0].pct != 0.0 && ctx_.percentage_basis_px <= 0.0F) {
                    const bool pure_pct = (std::fabs(args[0].px) < kZeroEpsilon);
                    out = CalcVal{pure_pct ? 0.0 : std::fabs(args[0].px), std::fabs(args[0].pct),
                                  args[0].is_scalar, args[0].is_angle, !pure_pct, true, args[0].is_time};
                } else {
                    const double v = val_of(args[0]);
                    out = CalcVal{std::fabs(v), 0.0, args[0].is_scalar, args[0].is_angle,
                                  false, false, args[0].is_time};
                }
                return true;
            }
            if (fn == "sign" && args.size() == 1U) {
                const double v = val_of(args[0]);
                const double s = std::isnan(v) ? v : ((v > 0.0) ? 1.0 : ((v < 0.0) ? -1.0 : v));
                out = CalcVal{s, 0.0, true, false, any_deferred()};
                return true;
            }
            if ((fn == "sin" || fn == "cos" || fn == "tan") && args.size() == 1U) {
                if (!args[0].is_scalar && !args[0].is_angle) return false;
                const double rad = args[0].px;
                const double v = (fn == "sin") ? std::sin(rad)
                                               : (fn == "cos" ? std::cos(rad) : std::tan(rad));
                out = CalcVal{v, 0.0, true, false, false};
                return true;
            }
            if ((fn == "asin" || fn == "acos" || fn == "atan") && args.size() == 1U) {
                if (!args[0].is_scalar) return false;
                const double x = args[0].px;
                const double v = (fn == "asin") ? std::asin(x)
                                                : (fn == "acos" ? std::acos(x) : std::atan(x));
                out = CalcVal{v, 0.0, false, true, false};
                return true;
            }
            if (fn == "atan2" && args.size() == 2U) {
                if (args[0].is_scalar != args[1].is_scalar || args[0].is_angle != args[1].is_angle) {
                    return false;
                }
                const double y = val_of(args[0]);
                const double x = val_of(args[1]);
                out = CalcVal{std::atan2(y, x), 0.0, false, true, any_deferred()};
                return true;
            }
            if (fn == "sqrt" && args.size() == 1U && args[0].is_scalar) {
                out = CalcVal{std::sqrt(args[0].px), 0.0, true, false, false};
                return true;
            }
            if (fn == "pow" && args.size() == 2U && args[0].is_scalar && args[1].is_scalar) {
                out = CalcVal{std::pow(args[0].px, args[1].px), 0.0, true, false, false};
                return true;
            }
            if (fn == "exp" && args.size() == 1U && args[0].is_scalar) {
                out = CalcVal{std::exp(args[0].px), 0.0, true, false, false};
                return true;
            }
            if (fn == "log" && (args.size() == 1U || args.size() == 2U) && args[0].is_scalar) {
                double v = std::log(args[0].px);
                if (args.size() == 2U) {
                    if (!args[1].is_scalar) return false;
                    v /= std::log(args[1].px);
                }
                out = CalcVal{v, 0.0, true, false, false};
                return true;
            }
            if (fn == "hypot") {
                double sum_sq = 0.0;
                const bool all_scalar = args[0].is_scalar;
                for (const CalcVal& a : args) {
                    if (a.is_scalar != all_scalar || a.is_angle != args[0].is_angle ||
                        a.is_time != args[0].is_time) {
                        return false;
                    }
                    const double val = val_of(a);
                    sum_sq += val * val;
                }
                out = CalcVal{std::sqrt(sum_sq), 0.0, all_scalar, args[0].is_angle,
                              any_deferred(), false, args[0].is_time};
                return true;
            }
            if ((fn == "round" || fn == "mod" || fn == "rem") &&
                (args.size() == 1U || args.size() == 2U)) {
                const bool scalar = args[0].is_scalar;
                if (args.size() == 2U &&
                    (args[1].is_scalar != scalar || args[1].is_angle != args[0].is_angle ||
                     args[1].is_time != args[0].is_time)) {
                    return false;
                }
                if (args.size() == 1U &&
                    (fn != "round" || !scalar || args[0].is_angle || args[0].is_time)) {
                    return false;
                }
                if (fn != "round" && args.size() != 2U) return false;
                const double a = val_of(args[0]);
                const double b = (args.size() == 2U) ? val_of(args[1]) : 1.0;
                double res = 0.0;
                if (std::isnan(a) || std::isnan(b) || b == 0.0) {
                    res = std::numeric_limits<double>::quiet_NaN();
                } else if (fn == "mod") {
                    if (std::isinf(a)) {
                        res = std::numeric_limits<double>::quiet_NaN();
                    } else if (std::isinf(b)) {
                        if (a == 0.0) res = std::signbit(b) ? -0.0 : 0.0;
                        else res = ((a < 0.0) == (b < 0.0)) ? a : b;
                    } else {
                        res = a - b * std::floor(a / b);
                        if (res == 0.0) res = std::signbit(b) ? -0.0 : 0.0;
                    }
                } else if (fn == "rem") {
                    if (std::isinf(a)) {
                        res = std::numeric_limits<double>::quiet_NaN();
                    } else if (std::isinf(b)) {
                        res = a;
                    } else {
                        res = a - b * std::trunc(a / b);
                        if (res == 0.0 && std::signbit(a)) res = -0.0;
                    }
                } else {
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
                out = CalcVal{res, 0.0, scalar, args[0].is_angle, any_deferred(), false, args[0].is_time};
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(t.text);
            constexpr double kEulerConst = 2.71828182845904523536;
            if (kw == "pi") { out = CalcVal{kPiConst, 0.0, true, false, false}; ++pos_; return true; }
            if (kw == "e") { out = CalcVal{kEulerConst, 0.0, true, false, false}; ++pos_; return true; }
            if (kw == "infinity") {
                out = CalcVal{std::numeric_limits<double>::infinity(), 0.0, true, false, false};
                ++pos_;
                return true;
            }
            if (kw == "nan") {
                out = CalcVal{std::numeric_limits<double>::quiet_NaN(), 0.0, true, false, false};
                ++pos_;
                return true;
            }
            if (kw == "size" && has_size_var_) {
                out = CalcVal{size_var_px_, 0.0, false, false, false, false, false};
                ++pos_;
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Number) {
            out = CalcVal{t.number_value, 0.0, true, false, false};
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Percentage) {
            out = CalcVal{0.0, t.number_value, false, false, false, true};
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(t.unit);
            constexpr double kMsPerSec = 1000.0;
            if (u == "s" || u == "ms") {
                const double sec = (u == "ms") ? (t.number_value / kMsPerSec) : t.number_value;
                out = CalcVal{sec, 0.0, false, false, false, false, true};
                ++pos_;
                return true;
            }
            double deg = 0.0;
            if (parse_angle_deg(t, deg) && (u == "deg" || u == "rad" || u == "grad" || u == "turn")) {
                out = CalcVal{deg * (kPiConst / kHalfCircleDeg), 0.0, false, true, false, false};
                ++pos_;
                return true;
            }
            double px = 0.0;
            bool is_fr = false;
            if (!dimension_unit_to_px(u, t.number_value, ctx_, px, is_fr, metric_hint_) || is_fr) {
                return false;
            }
            out = CalcVal{px, 0.0, false, false, false, false};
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
};

bool evaluate_calc_tokens(const std::vector<Token>& tokens,
                          size_t start,
                          size_t end,
                          const GravityCssCalcContext& ctx,
                          GravityCssLength& out_len,
                          bool* out_is_deferred = nullptr,
                          const CssFontMetricHint* metric_hint = nullptr,
                          bool* out_is_scalar = nullptr) {
    if (out_is_deferred != nullptr) *out_is_deferred = false;
    if (out_is_scalar != nullptr) *out_is_scalar = false;
    CalcParser parser(tokens, start, end, ctx, metric_hint);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_time) {
        return false;
    }
    if (out_is_scalar != nullptr) *out_is_scalar = (v.is_scalar || v.is_angle);
    if ((v.has_deferred || v.has_pct_operand) && ctx.percentage_basis_px <= 0.0F) {
        if (out_is_deferred != nullptr) *out_is_deferred = true;
    }
    if (v.pct != 0.0 && std::fabs(v.px) < kZeroEpsilon && ctx.percentage_basis_px <= 0.0F && !v.has_deferred) {
        out_len = GravityCssLength{GRAVITY_LEN_PERCENT, static_cast<float>(v.pct), 0.0F};
        return true;
    }
    if ((v.pct != 0.0 || v.has_pct_operand) && ctx.percentage_basis_px <= 0.0F) {
        if (out_is_deferred != nullptr) *out_is_deferred = true;
        out_len = GravityCssLength{GRAVITY_LEN_CALC, static_cast<float>(v.px), static_cast<float>(v.pct)};
        return true;
    }
    const double total_px =
        v.px + (v.pct / kPercentDivisor) * static_cast<double>(ctx.percentage_basis_px);
    out_len = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(total_px), 0.0F};
    return true;
}

bool evaluate_scalar_or_pct_calc(const std::vector<Token>& tokens,
                                 size_t start,
                                 size_t end,
                                 const GravityCssCalcContext& ctx,
                                 bool& out_is_pct,
                                 double& out_val) {
    CalcParser parser(tokens, start, end, ctx, nullptr);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_time || v.is_angle) {
        return false;
    }
    if (v.is_scalar) {
        out_is_pct = false;
        out_val = v.px;
        return std::isfinite(out_val);
    }
    if ((v.pct != 0.0 || v.has_pct_operand) && std::fabs(v.px) < kZeroEpsilon) {
        out_is_pct = true;
        out_val = v.pct;
        return std::isfinite(out_val);
    }
    return false;
}

} /* namespace */

bool evaluate_angle_calc_deg(const std::vector<Token>& tokens,
                             size_t start,
                             size_t end,
                             const GravityCssCalcContext& ctx,
                             double& out_deg) {
    CalcParser parser(tokens, start, end, ctx, nullptr);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || !v.is_angle) {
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
    CalcParser parser(tokens, start, end, ctx, nullptr);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || !v.is_time) {
        return false;
    }
    out_sec = v.px;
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
    CalcParser parser(out_expr, 0U, out_expr.size(), ctx, nullptr, !direct_basis_is_any, 100.0);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_scalar || v.is_angle || v.is_time) {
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
    CalcParser parser(expr_tokens, 0U, expr_tokens.size(), ctx, nullptr, has_size, size_px);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.is_scalar || v.is_angle || v.is_time) {
        return false;
    }
    if (out_has_deferred_pct != nullptr &&
        (v.pct != 0.0 || v.has_pct_operand || v.has_deferred) &&
        ctx.percentage_basis_px <= 0.0F) {
        *out_has_deferred_pct = true;
    }
    out_px = v.px + (v.pct / kPercentDivisor) * static_cast<double>(ctx.percentage_basis_px);
    return true;
}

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
            if (ul != "px" && ul != "cm" && ul != "mm" && ul != "in" && ul != "pt" &&
                ul != "pc" && ul != "q" && ul != "deg" && ul != "rad" && ul != "grad" &&
                ul != "turn") {
                return false;
            }
        }
    }
    GravityCssCalcContext ctx{};
    ctx.percentage_basis_px = -1.0F;
    CalcParser parser(tokens, 0U, tokens.size(), ctx, nullptr);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end() || v.has_deferred || v.has_pct_operand) {
        return false;
    }
    out_is_scalar = v.is_scalar;
    out_is_angle = v.is_angle;
    out_num = v.is_angle ? (v.px * (kHalfCircleDeg / kPiConst)) : v.px;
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
           fn_lower == "sibling-index" || fn_lower == "sibling-count";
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
                             GravityCssColor& out_color) {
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
        return parse_color_function(tokens, first_idx, current_color, prefers_dark, out_color);
    }
    return false;
}

bool parse_color_from_tokens(const std::vector<Token>& tokens,
                             GravityCssColor current_color,
                             GravityCssColor& out_color) {
    return parse_color_with_scheme(tokens, current_color, false, out_color);
}

bool parse_aspect_ratio_tokens(const std::vector<Token>& tokens, float& out_ratio) {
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
    size_t idx = 0U;
    if (clean[0].kind == TokenKind::Ident && ascii_lower(clean[0].text) == "auto") {
        idx = 1U;
    }
    if (idx < clean.size() && clean[idx].kind == TokenKind::Number) {
        const double num = clean[idx].number_value;
        if (num <= 0.0) return false;
        if (idx + 2U < clean.size() && clean[idx + 1U].kind == TokenKind::Delim &&
            clean[idx + 1U].delim == '/' && clean[idx + 2U].kind == TokenKind::Number) {
            const double den = clean[idx + 2U].number_value;
            if (den <= 0.0) return false;
            out_ratio = static_cast<float>(num / den);
            return true;
        }
        if (idx + 1U == clean.size()) {
            out_ratio = static_cast<float>(num);
            return true;
        }
    }
    return false;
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
    stop_ctx.percentage_basis_px = 0.0F;

    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(tokens[i].text);
        const bool is_lin = (fn == "linear-gradient" || fn == "repeating-linear-gradient");
        const bool is_rad = (fn == "radial-gradient" || fn == "repeating-radial-gradient");
        const bool is_con = (fn == "conic-gradient" || fn == "repeating-conic-gradient");
        if (!is_lin && !is_rad && !is_con) continue;

        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, i, closed);
        if (!closed || args.size() < 2U) return false;

        out_repeating = (fn.rfind("repeating-", 0U) == 0U);
        out_kind = is_rad ? GRAVITY_GRADIENT_RADIAL
                          : (is_con ? GRAVITY_GRADIENT_CONIC : GRAVITY_GRADIENT_LINEAR);
        double angle_deg = is_con ? 0.0 : kDefaultGradientAngleDeg;
        size_t stop_start = 0U;

        const auto first_words = split_tokens_by_space(args[0]);
        if (is_lin && !first_words.empty()) {
            double parsed_deg = 0.0;
            if (first_words.size() == 1U && first_words[0].size() == 1U &&
                parse_angle_deg(first_words[0][0], parsed_deg)) {
                angle_deg = parsed_deg;
                stop_start = 1U;
            } else if (!args[0].empty() && args[0][0].kind == TokenKind::Function &&
                       is_css_math_function_name(ascii_lower(args[0][0].text)) &&
                       evaluate_angle_calc_deg(args[0], 0U, args[0].size(), stop_ctx, parsed_deg)) {
                angle_deg = parsed_deg;
                stop_start = 1U;
            } else if (first_words[0].size() == 1U && first_words[0][0].kind == TokenKind::Ident &&
                       ascii_lower(first_words[0][0].text) == "to") {
                bool go_top = false, go_bottom = false, go_left = false, go_right = false;
                for (size_t wi = 1U; wi < first_words.size(); ++wi) {
                    if (first_words[wi][0].kind == TokenKind::Ident) {
                        const std::string dir = ascii_lower(first_words[wi][0].text);
                        if (dir == "top") go_top = true;
                        else if (dir == "bottom") go_bottom = true;
                        else if (dir == "left") go_left = true;
                        else if (dir == "right") go_right = true;
                    }
                }
                if (go_right && !go_top && !go_bottom) angle_deg = 90.0;
                else if (go_left && !go_top && !go_bottom) angle_deg = 270.0;
                else if (go_top && !go_left && !go_right) angle_deg = 0.0;
                else if (go_top && go_right) angle_deg = 45.0;
                else if (go_bottom && go_right) angle_deg = 135.0;
                else if (go_bottom && go_left) angle_deg = 225.0;
                else if (go_top && go_left) angle_deg = 315.0;
                stop_start = 1U;
            }
        } else if ((is_rad || is_con) && !first_words.empty()) {
            bool has_prelude = false;
            for (size_t wi = 0U; wi < first_words.size(); ++wi) {
                const auto& fw = first_words[wi];
                if (fw.empty()) continue;
                if (fw[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(fw[0].text);
                    if (lw == "circle" || lw == "ellipse" || lw == "closest-side" ||
                        lw == "farthest-side" || lw == "closest-corner" || lw == "farthest-corner") {
                        has_prelude = true;
                    } else if (lw == "from" && is_con && wi + 1U < first_words.size()) {
                        double fd = 0.0;
                        if (parse_angle_deg(first_words[wi + 1U][0], fd)) {
                            angle_deg = fd;
                            has_prelude = true;
                        }
                    } else if (lw == "at") {
                        has_prelude = true;
                        auto parse_pos_coord = [](const Token& tk, bool horiz, float& out_p) {
                            if (tk.kind == TokenKind::Percentage) {
                                out_p = static_cast<float>(tk.number_value);
                            } else if (tk.kind == TokenKind::Ident) {
                                const std::string pkw = ascii_lower(tk.text);
                                if (horiz) {
                                    if (pkw == "left") out_p = 0.0F;
                                    else if (pkw == "right") out_p = 100.0F;
                                    else if (pkw == "center") out_p = 50.0F;
                                } else {
                                    if (pkw == "top") out_p = 0.0F;
                                    else if (pkw == "bottom") out_p = 100.0F;
                                    else if (pkw == "center") out_p = 50.0F;
                                }
                            }
                        };
                        if (wi + 1U < first_words.size()) {
                            parse_pos_coord(first_words[wi + 1U][0], true, out_cx_pct);
                        }
                        if (wi + 2U < first_words.size()) {
                            parse_pos_coord(first_words[wi + 2U][0], false, out_cy_pct);
                        }
                    }
                }
            }
            if (has_prelude) stop_start = 1U;
        }

        if (args.size() - stop_start < 2U) return false;
        std::vector<GravityCssGradientStop> stops;
        bool any_length_stop = false;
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
                    GravityCssLength len_m{};
                    if (is_con && evaluate_angle_calc_deg(math_toks, 0U, math_toks.size(), stop_ctx, deg_s)) {
                        stop_positions.push_back(ParsedStopPos{
                            static_cast<float>(deg_s / kHueCircleDeg), 0.0F, false});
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
            GravityCssColor sc{};
            if (color_toks.empty() || !parse_color_from_tokens(color_toks, current_color, sc)) {
                return false;
            }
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
        if (stops.size() < 2U) return false;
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

bool parse_transform_ex_from_tokens(const std::vector<Token>& tokens,
                                    float font_px,
                                    GravityCssTransform2D& out_xf,
                                    GravityCssTransform3D& out_xf3d,
                                    const GravityCssCalcContext* calc_ctx) {
    out_xf = GravityCssTransform2D{false, kTransformIdentity, 0.0F, 0.0F, kTransformIdentity, 0.0F, 0.0F};
    out_xf3d = GravityCssTransform3D{};
    out_xf3d.m[0] = 1.0F; out_xf3d.m[5] = 1.0F; out_xf3d.m[10] = 1.0F; out_xf3d.m[15] = 1.0F;
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::Ident && ascii_lower(tokens[i].text) == "none") {
            return true;
        }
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
    static constexpr float kTransformPctDiv = 100.0F;
    auto read_num = [](const std::vector<Token>& vt, float& v) -> bool {
        for (const auto& tk : vt) {
            if (tk.kind == TokenKind::Number) { v = static_cast<float>(tk.number_value); return true; }
        }
        return false;
    };

    GravityCssCalcContext tctx{};
    if (calc_ctx != nullptr) {
        tctx = *calc_ctx;
        if (tctx.font_px <= 0.0F && font_px > 0.0F) tctx.font_px = font_px;
    } else {
        tctx.root_font_px = font_px > 0.0F ? font_px : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        tctx.font_px = tctx.root_font_px;
    }

    bool any_fn = false;
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(tokens[i].text);
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, i, closed);
        if (!closed) {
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
                if (!parse_length_from_tokens(args[0], tctx, false, lz)) return false;
                op4[11] = lz.value;
                step_3d = true;
                any_fn = true;
            } else {
                if (!parse_length_from_tokens(args[0], tctx, false, lx)) return false;
                if (fn == "translatex") {
                    extract_tr(lx, op.tx, frac_w);
                } else if (fn == "translatey") {
                    extract_tr(lx, op.ty, frac_h);
                } else {
                    extract_tr(lx, op.tx, frac_w);
                    if (args.size() >= 2U && parse_length_from_tokens(args[1], tctx, false, ly)) {
                        extract_tr(ly, op.ty, frac_h);
                    }
                    if (fn == "translate3d" && args.size() >= 3U &&
                        parse_length_from_tokens(args[2], tctx, false, lz)) {
                        op4[11] = lz.value;
                        step_3d = true;
                    }
                }
                op4[3] = op.tx;
                op4[7] = op.ty;
                any_fn = true;
            }
        } else if (fn == "scale" || fn == "scalex" || fn == "scaley" || fn == "scale3d" ||
                   fn == "scalez") {
            float s1 = kTransformIdentity, s2 = kTransformIdentity, s3 = kTransformIdentity;
            if (args.empty() || !read_num(args[0], s1)) return false;
            if (fn == "scalex") op.a = s1;
            else if (fn == "scaley") op.d = s1;
            else if (fn == "scalez") { op4[10] = s1; step_3d = true; }
            else {
                op.a = s1;
                op.d = (args.size() >= 2U && read_num(args[1], s2)) ? s2 : s1;
                if (fn == "scale3d" && args.size() >= 3U && read_num(args[2], s3)) {
                    op4[10] = s3;
                    step_3d = true;
                }
            }
            op4[0] = op.a;
            op4[5] = op.d;
            any_fn = true;
        } else if (fn == "rotate" || fn == "rotatez" || fn == "rotatex" || fn == "rotatey") {
            double deg = 0.0;
            bool ok = false;
            if (!args.empty()) {
                ok = evaluate_angle_calc_deg(args[0], 0U, args[0].size(), tctx, deg);
            }
            if (!ok) return false;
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
            double ax = 0.0, ay = 0.0;
            if (args.empty() || !parse_angle_deg(args[0][0], ax)) return false;
            if (fn == "skewy") {
                op.b = static_cast<float>(std::tan(ax * (kPiConst / kHalfCircleDeg)));
            } else {
                op.c = static_cast<float>(std::tan(ax * (kPiConst / kHalfCircleDeg)));
                if (fn == "skew" && args.size() >= 2U && !args[1].empty() &&
                    parse_angle_deg(args[1][0], ay)) {
                    op.b = static_cast<float>(std::tan(ay * (kPiConst / kHalfCircleDeg)));
                }
            }
            op4[1] = op.c; op4[4] = op.b;
            any_fn = true;
        } else if (fn == "perspective") {
            GravityCssLength pl{};
            if (!args.empty() && parse_length_from_tokens(args[0], tctx, false, pl) && pl.value > 0.0F) {
                op4[14] = -1.0F / pl.value;
                out_xf3d.perspective_px = pl.value;
                step_3d = true;
                any_fn = true;
            }
        } else if (fn == "matrix" && args.size() == 6U) {
            std::array<float, 6> m{};
            bool ok = true;
            for (size_t k = 0U; k < 6U; ++k) if (!read_num(args[k], m[k])) ok = false;
            if (!ok) return false;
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
            op.a = op4[0]; op.b = op4[4]; op.c = op4[1]; op.d = op4[5]; op.tx = op4[3]; op.ty = op4[7];
            step_3d = true;
            any_fn = true;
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
        if (!closed) {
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
                            if (seen_auto_repeat) track_count_since_rep += repeated.size();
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
            if (parse_length_from_tokens(grp, ctx, true, len)) {
                out_tracks.push_back(GravityCssGridTrack{len, len, false});
                pushed_track = true;
            }
        }
        if (pushed_track && seen_auto_repeat) ++track_count_since_rep;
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
    out_spec = GravityCssAnchorSpec{};
    out_has_fallback = false;
    size_t s = 0U;
    size_t e = tokens.size();
    while (s < e && tokens[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && tokens[e - 1U].kind == TokenKind::Whitespace) --e;
    if (e < s + 3U || tokens[s].kind != TokenKind::Function) return false;
    const std::string fn = ascii_lower(tokens[s].text);
    const std::string_view expected = is_size_fn ? "anchor-size" : "anchor";
    if (fn != expected || tokens[e - 1U].kind != TokenKind::RightParen) return false;

    std::vector<Token> inner(tokens.begin() + static_cast<ptrdiff_t>(s + 1U),
                             tokens.begin() + static_cast<ptrdiff_t>(e - 1U));
    const auto comma_parts = split_tokens_by_comma(inner);
    if (comma_parts.empty() || comma_parts.size() > 2U) return false;

    const auto head_parts = split_tokens_by_space(comma_parts[0]);
    if (head_parts.empty() || head_parts.size() > 2U) return false;

    std::string name_part;
    size_t edge_idx = 0U;
    if (head_parts.size() == 2U && head_parts[0].size() == 1U &&
        head_parts[0][0].kind == TokenKind::Ident &&
        head_parts[0][0].text.starts_with("--")) {
        name_part = head_parts[0][0].text;
        edge_idx = 1U;
    } else if (head_parts.size() != 1U) {
        return false;
    }
    if (head_parts[edge_idx].size() != 1U) return false;
    const Token& et = head_parts[edge_idx][0];
    GravityCssAnchorEdge edge = GRAVITY_ANCHOR_EDGE_NONE;
    float pct_ratio = 0.0F;
    if (et.kind == TokenKind::Ident) {
        const std::string kw = ascii_lower(et.text);
        if (!is_size_fn) {
            if (kw == "top") edge = GRAVITY_ANCHOR_TOP;
            else if (kw == "right") edge = GRAVITY_ANCHOR_RIGHT;
            else if (kw == "bottom") edge = GRAVITY_ANCHOR_BOTTOM;
            else if (kw == "left") edge = GRAVITY_ANCHOR_LEFT;
            else if (kw == "start" || kw == "self-start") edge = GRAVITY_ANCHOR_START;
            else if (kw == "end" || kw == "self-end") edge = GRAVITY_ANCHOR_END;
            else if (kw == "center") { edge = GRAVITY_ANCHOR_CENTER; pct_ratio = 0.5F; }
            else if (kw == "inside") edge = GRAVITY_ANCHOR_INSIDE;
            else if (kw == "outside") edge = GRAVITY_ANCHOR_OUTSIDE;
        } else {
            if (kw == "width") edge = GRAVITY_ANCHOR_SIZE_WIDTH;
            else if (kw == "height") edge = GRAVITY_ANCHOR_SIZE_HEIGHT;
            else if (kw == "block" || kw == "self-block") edge = GRAVITY_ANCHOR_SIZE_BLOCK;
            else if (kw == "inline" || kw == "self-inline") edge = GRAVITY_ANCHOR_SIZE_INLINE;
        }
    } else if (!is_size_fn && et.kind == TokenKind::Percentage) {
        constexpr double kMidPct = 50.0;
        constexpr double kHundredPct = 100.0;
        pct_ratio = static_cast<float>(et.number_value / kHundredPct);
        if (std::fabs(et.number_value - kMidPct) < 1e-3) edge = GRAVITY_ANCHOR_CENTER;
        else if (et.number_value < kMidPct) edge = GRAVITY_ANCHOR_START;
        else edge = GRAVITY_ANCHOR_END;
    }
    if (edge == GRAVITY_ANCHOR_EDGE_NONE) return false;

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
