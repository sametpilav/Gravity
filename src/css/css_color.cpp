#include "css_color.hpp"
#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::css_internal {

namespace {

/* CSS Color 4 & CSS Color 5 specification constants (no magic numbers). */
constexpr uint32_t kMaxColorRecursionDepth = 16U;
constexpr double kPercentScale = 100.0;
constexpr double kRgbChannelMax = 255.0;
constexpr double kHueFullTurnDeg = 360.0;
constexpr double kHueHalfTurnDeg = 180.0;
constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / kHueHalfTurnDeg;
constexpr double kRadToDeg = kHueHalfTurnDeg / kPi;

/* CSS Color 4 §17: CIE Lab D50 constants. */
constexpr double kLabKappa = 24389.0 / 27.0;
constexpr double kLabEpsilon = 216.0 / 24389.0;
constexpr double kLabWhiteX = 0.3457 / 0.3585;
constexpr double kLabWhiteY = 1.0;
constexpr double kLabWhiteZ = (1.0 - 0.3457 - 0.3585) / 0.3585;
constexpr double kLabAbPctScale = static_cast<double>(GRAVITY_CSS_COLOR_LAB_AB_REF);
constexpr double kLchChromaPctScale = static_cast<double>(GRAVITY_CSS_COLOR_LCH_C_REF);
constexpr double kOklabAbPctScale = GRAVITY_CSS_COLOR_OKLAB_AB_REF;
constexpr double kLabLightnessMax = static_cast<double>(GRAVITY_CSS_COLOR_LAB_L_MAX);

/* CSS Color 4 §17: Transfer function constants. */
constexpr double kSrgbLinearThreshold = 0.04045;
constexpr double kSrgbGammaThreshold = 0.0031308;
constexpr double kSrgbLinearSlope = 12.92;
constexpr double kSrgbOffset = 0.055;
constexpr double kSrgbGamma = 2.4;
constexpr double kA98Gamma = 563.0 / 256.0;
constexpr double kProPhotoLinearThreshold = 16.0 / 512.0;
constexpr double kProPhotoGammaThreshold = 1.0 / 512.0;
constexpr double kProPhotoSlope = 16.0;
constexpr double kProPhotoGamma = 1.8;
/* W3C CSS Color 4 (csswg-drafts#12574): Rec.2020 uses BT.1886 display-referred gamma 2.4. */
constexpr double kRec2020Gamma = 2.4;

/* WCAG 2.1 relative luminance coefficients & contrast-color() midpoint (CSS Color 5 §7). */
constexpr double kWcagLumR = 0.2126;
constexpr double kWcagLumG = 0.7152;
constexpr double kWcagLumB = 0.0722;
constexpr double kWcagContrastMidLum = 0.17912878474779204; /* sqrt(1.05 * 0.05) - 0.05 */
constexpr int kColorSigDigits = 6;
constexpr int kColorMaxFixedDecimals = 8;

/* CSS Color 4 §4.4: Powerless component thresholds (aligned with WPT color-computed-powerless). */
constexpr double kHslPowerlessSatEps = 0.001;          /* 0.001% */
constexpr double kHwbPowerlessSumEps = 99.999;         /* W + B >= 99.999% */
constexpr double kLchPowerlessChromaEps = 0.0015;      /* C <= 0.0015 */
constexpr double kOklchPowerlessChromaEps = 0.000004;  /* C <= 4e-6 */
constexpr double kZeroSnapEps = 1.0e-9;
constexpr double kAlphaOmitEps = 1.0e-6;
constexpr double kRoundSnapEps = 1.0e-8;
constexpr size_t kNumFmtBufSize = 64U;

struct Mat3 {
    double m[3][3];
};

inline std::array<double, 3> mul_mat3(const Mat3& M, const std::array<double, 3>& v) noexcept {
    return {
        M.m[0][0] * v[0] + M.m[0][1] * v[1] + M.m[0][2] * v[2],
        M.m[1][0] * v[0] + M.m[1][1] * v[1] + M.m[1][2] * v[2],
        M.m[2][0] * v[0] + M.m[2][1] * v[1] + M.m[2][2] * v[2]
    };
}

/* Exact CSS Color 4 §17 / ICC 3x3 conversion matrices. */
constexpr Mat3 kLinSrgbToXyzD65 = {{
    { 0.4123907992659595, 0.3575843393838780, 0.1804807884018343},
    { 0.2126390058715103, 0.7151686787677560, 0.0721923153607337},
    { 0.0193308187155918, 0.1191947797946260, 0.9505321522496607}
}};
constexpr Mat3 kXyzD65ToLinSrgb = {{
    { 3.2409699419045213, -1.5373831775700935, -0.4986107602930033},
    {-0.9692436362808798,  1.8759675015077206,  0.0415550574071756},
    { 0.0556300796969936, -0.2039769588889765,  1.0569715142428786}
}};
constexpr Mat3 kLinP3ToXyzD65 = {{
    {0.4865709486482162, 0.2656676931690931, 0.1982172852343625},
    {0.2289745640697488, 0.6917385218365064, 0.0792869140937450},
    {0.0000000000000000, 0.0451133818589026, 1.0439443689009760}
}};
constexpr Mat3 kXyzD65ToLinP3 = {{
    { 2.4934969119414250, -0.9313836179191239, -0.4027107844507168},
    {-0.8294889695615747,  1.7626640603183463,  0.0236246858419436},
    { 0.0358458302437845, -0.0761723892680418,  0.9568845240076872}
}};
constexpr Mat3 kLinA98ToXyzD65 = {{
    {0.5766690429101305, 0.1855582379065463, 0.1882286462349947},
    {0.2973449752505360, 0.6273635662554661, 0.0752914584939979},
    {0.0270313613864123, 0.0706888525358272, 0.9913375368376388}
}};
constexpr Mat3 kXyzD65ToLinA98 = {{
    { 2.0415879038107465, -0.5650069742788596, -0.3447313507783296},
    {-0.9692436362808798,  1.8759675015077206,  0.0415550574071756},
    { 0.0134442806320312, -0.1183623922310184,  1.0151749943912054}
}};
constexpr Mat3 kLinRec2020ToXyzD65 = {{
    {0.6369580483012914, 0.1446169035862083, 0.1688809751641721},
    {0.2627002120112671, 0.6779980715188708, 0.0593017164698619},
    {0.0000000000000000, 0.0280726930490874, 1.0609850577107910}
}};
constexpr Mat3 kXyzD65ToLinRec2020 = {{
    { 1.7166511879712674, -0.3556707837763923, -0.2533662813736597},
    {-0.6666843518324892,  1.6164812366349395,  0.0157685458139111},
    { 0.0176398574453108, -0.0427706132578085,  0.9421031212354738}
}};
constexpr Mat3 kLinProPhotoToXyzD50 = {{
    {0.7977604896723027, 0.1351858371757403, 0.0313493495823925},
    {0.2880711282292934, 0.7118432178101014, 0.0000856539606052},
    {0.0000000000000000, 0.0000000000000000, 0.8251046025104602}
}};
constexpr Mat3 kXyzD50ToLinProPhoto = {{
    { 1.3457868816471583, -0.2555720873797946, -0.0511018649755453},
    {-0.5446307051249019,  1.5082477428451468,  0.0205274474360614},
    { 0.0000000000000000,  0.0000000000000000,  1.2119675456389454}
}};
/* Bradford D65 <-> D50 chromatic adaptation (CSS Color 4 §17). */
constexpr Mat3 kXyzD65ToXyzD50 = {{
    { 1.0479298208405488,  0.0229467933410191, -0.0501922295431356},
    { 0.0296278156881593,  0.9904344845732490, -0.0170738250293851},
    {-0.0092430581525912,  0.0150551448965779,  0.7518742899580008}
}};
constexpr Mat3 kXyzD50ToXyzD65 = {{
    { 0.9554734527042182, -0.0230985368742614,  0.0632593086610217},
    {-0.0283697069632081,  1.0099954580058226,  0.0210413989669430},
    { 0.0123140016883199, -0.0205076964334779,  1.3303659366080753}
}};
/* Oklab <-> XYZ D65 (CSS Color 4 §17). */
constexpr Mat3 kXyzD65ToOklabM1 = {{
    { 0.8190224379967030,  0.3619062600528904, -0.1288737815209879},
    { 0.0329836539323885,  0.9292868615863434,  0.0361446663506424},
    { 0.0481771893596242,  0.2642395317527308,  0.6335478284694309}
}};
constexpr Mat3 kOklabM1Inv = {{
    { 1.2268798758459243, -0.5578149944602171,  0.2813910456659647},
    {-0.0405757452148008,  1.1122868032803170, -0.0717110580655164},
    {-0.0763729366746601, -0.4214933324022432,  1.5869240198367816}
}};
constexpr Mat3 kOklabM2 = {{
    { 0.2104542683093140,  0.7936177747023054, -0.0040720430116193},
    { 1.9779985324311684, -2.4285922420485799,  0.4505937096174110},
    { 0.0259040424655478,  0.7827717124575296, -0.8086757549230774}
}};
constexpr Mat3 kOklabM2Inv = {{
    { 1.0,  0.3963377773761749,  0.2158037573099136},
    { 1.0, -0.1055613458156586, -0.0638541728258133},
    { 1.0, -0.0894841775298119, -1.2914855480194092}
}};

inline double srgb_to_lin(double v) noexcept {
    const double av = std::fabs(v);
    if (av <= kSrgbLinearThreshold) return v / kSrgbLinearSlope;
    return (v < 0.0 ? -1.0 : 1.0) * std::pow((av + kSrgbOffset) / (1.0 + kSrgbOffset), kSrgbGamma);
}

inline double lin_to_srgb(double v) noexcept {
    const double av = std::fabs(v);
    if (av <= kSrgbGammaThreshold) return v * kSrgbLinearSlope;
    return (v < 0.0 ? -1.0 : 1.0) * ((1.0 + kSrgbOffset) * std::pow(av, 1.0 / kSrgbGamma) - kSrgbOffset);
}

inline double a98_to_lin(double v) noexcept {
    return (v < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(v), kA98Gamma);
}

inline double lin_to_a98(double v) noexcept {
    return (v < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(v), 1.0 / kA98Gamma);
}

inline double prophoto_to_lin(double v) noexcept {
    const double av = std::fabs(v);
    if (av <= kProPhotoLinearThreshold) return v / kProPhotoSlope;
    return (v < 0.0 ? -1.0 : 1.0) * std::pow(av, kProPhotoGamma);
}

inline double lin_to_prophoto(double v) noexcept {
    const double av = std::fabs(v);
    if (av <= kProPhotoGammaThreshold) return v * kProPhotoSlope;
    return (v < 0.0 ? -1.0 : 1.0) * std::pow(av, 1.0 / kProPhotoGamma);
}

inline double rec2020_to_lin(double v) noexcept {
    return (v < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(v), kRec2020Gamma);
}

inline double lin_to_rec2020(double v) noexcept {
    return (v < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(v), 1.0 / kRec2020Gamma);
}

inline double normalize_hue_deg(double h) noexcept {
    if (!std::isfinite(h)) return 0.0;
    double r = std::fmod(h, kHueFullTurnDeg);
    if (r < 0.0) r += kHueFullTurnDeg;
    return r;
}

inline double clamp01(double v) noexcept {
    if (!std::isfinite(v)) return 0.0;
    return std::clamp(v, 0.0, 1.0);
}

constexpr double kRoundHalfUpEps = 1.0e-12;
constexpr double kAchromaticEps = 1.0e-12;

inline uint8_t to_u8(double v) noexcept {
    return static_cast<uint8_t>(std::floor(clamp01(v) * kRgbChannelMax + 0.5 + kRoundHalfUpEps));
}

inline std::string lower_ascii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

inline std::string fmt_color_num(double v) {
    if (!std::isfinite(v)) return "0";
    if (std::fabs(v) < kZeroSnapEps) v = 0.0;
    const double r = std::round(v);
    if (std::fabs(v - r) < kRoundSnapEps) {
        return std::to_string(static_cast<long long>(r));
    }
    /* CSS Color 4 / CSSOM serialization: fixed-point decimal with 6 significant digits, no scientific notation. */
    const double av = std::fabs(v);
    const int exp10 = static_cast<int>(std::floor(std::log10(av)));
    const int dec = std::clamp(kColorSigDigits - 1 - exp10, 0, kColorMaxFixedDecimals);
    char buf[kNumFmtBufSize];
    std::snprintf(buf, sizeof(buf), "%.*f", dec, v);
    std::string out(buf);
    if (out.find('.') != std::string::npos) {
        while (!out.empty() && out.back() == '0') out.pop_back();
        if (!out.empty() && out.back() == '.') out.pop_back();
    }
    if (out.empty() || out == "-0") return "0";
    return out;
}

inline bool is_polar_space(CssColorSpace sp) noexcept {
    return sp == CssColorSpace::Hsl || sp == CssColorSpace::Hwb ||
           sp == CssColorSpace::Lch || sp == CssColorSpace::Oklch;
}

inline int hue_index(CssColorSpace sp) noexcept {
    if (sp == CssColorSpace::Hsl || sp == CssColorSpace::Hwb) return 0;
    if (sp == CssColorSpace::Lch || sp == CssColorSpace::Oklch) return 2;
    return -1;
}

/* CSS Color 4 §17: sRGB <-> HSL (supports unclamped extended-gamut values). */
std::array<double, 3> srgb_to_hsl(const std::array<double, 3>& rgb) noexcept {
    const double r = rgb[0], g = rgb[1], b = rgb[2];
    const double mx = std::max({r, g, b});
    const double mn = std::min({r, g, b});
    const double d = mx - mn;
    double l = (mx + mn) * 0.5;
    if (std::fabs(l) < kAchromaticEps) l = 0.0;
    else if (std::fabs(l - 1.0) < kAchromaticEps) l = 1.0;
    double h = 0.0;
    double s = 0.0;
    if (d > kAchromaticEps) {
        const double denom = std::min(l, 1.0 - l);
        s = (std::fabs(denom) <= kAchromaticEps) ? 0.0 : (mx - l) / denom;
        if (mx == r) h = (g - b) / d + (g < b ? 6.0 : 0.0);
        else if (mx == g) h = (b - r) / d + 2.0;
        else h = (r - g) / d + 4.0;
        h *= 60.0;
    }
    if (s < 0.0) {
        h += kHueHalfTurnDeg;
        s = std::fabs(s);
    }
    h = normalize_hue_deg(h);
    return {h, s * kPercentScale, l * kPercentScale};
}

std::array<double, 3> hsl_to_srgb(const std::array<double, 3>& hsl) noexcept {
    const double h = normalize_hue_deg(hsl[0]);
    const double s = hsl[1] / kPercentScale;
    const double l = hsl[2] / kPercentScale;
    auto f = [&](double n) noexcept {
        const double k = std::fmod(n + h / 30.0, 12.0);
        const double a = s * std::min(l, 1.0 - l);
        return l - a * std::max(-1.0, std::min({k - 3.0, 9.0 - k, 1.0}));
    };
    return {f(0.0), f(8.0), f(4.0)};
}

/* CSS Color 4 §17: sRGB <-> HWB (supports unclamped extended-gamut values;
   unlike HSL, HWB hue is never rotated 180deg for negative lightness). */
std::array<double, 3> srgb_to_hwb(const std::array<double, 3>& rgb) noexcept {
    const double r = rgb[0], g = rgb[1], b = rgb[2];
    const double mx = std::max({r, g, b});
    const double mn = std::min({r, g, b});
    const double d = mx - mn;
    double h = 0.0;
    if (d > kAchromaticEps) {
        if (mx == r) h = (g - b) / d + (g < b ? 6.0 : 0.0);
        else if (mx == g) h = (b - r) / d + 2.0;
        else h = (r - g) / d + 4.0;
        h = normalize_hue_deg(h * 60.0);
    }
    const double w = mn * kPercentScale;
    const double bl = (1.0 - mx) * kPercentScale;
    return {h, w, bl};
}

std::array<double, 3> hwb_to_srgb(const std::array<double, 3>& hwb) noexcept {
    const double h = normalize_hue_deg(hwb[0]);
    const double w = hwb[1] / kPercentScale;
    const double b = hwb[2] / kPercentScale;
    if (w + b >= 1.0) {
        const double gray = (w + b > 0.0) ? (w / (w + b)) : 0.0;
        return {gray, gray, gray};
    }
    const auto rgb = hsl_to_srgb({h, kPercentScale, 50.0});
    const double f = 1.0 - w - b;
    return {rgb[0] * f + w, rgb[1] * f + w, rgb[2] * f + w};
}

std::array<double, 3> xyz_d50_to_lab(const std::array<double, 3>& xyz) noexcept {
    auto f = [](double t) noexcept {
        return (t > kLabEpsilon) ? std::cbrt(t) : ((kLabKappa * t + 16.0) / 116.0);
    };
    const double fx = f(xyz[0] / kLabWhiteX);
    const double fy = f(xyz[1] / kLabWhiteY);
    const double fz = f(xyz[2] / kLabWhiteZ);
    return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

std::array<double, 3> lab_to_xyz_d50(const std::array<double, 3>& lab) noexcept {
    const double fy = (lab[0] + 16.0) / 116.0;
    const double fx = lab[1] / 500.0 + fy;
    const double fz = fy - lab[2] / 200.0;
    const double fx3 = fx * fx * fx;
    const double fz3 = fz * fz * fz;
    const double xr = (fx3 > kLabEpsilon) ? fx3 : ((116.0 * fx - 16.0) / kLabKappa);
    const double yr = (lab[0] > kLabKappa * kLabEpsilon) ? (fy * fy * fy) : (lab[0] / kLabKappa);
    const double zr = (fz3 > kLabEpsilon) ? fz3 : ((116.0 * fz - 16.0) / kLabKappa);
    return {xr * kLabWhiteX, yr * kLabWhiteY, zr * kLabWhiteZ};
}

std::array<double, 3> xyz_d65_to_oklab(const std::array<double, 3>& xyz) noexcept {
    const auto lms = mul_mat3(kXyzD65ToOklabM1, xyz);
    const std::array<double, 3> cbrt_lms{
        std::cbrt(lms[0]), std::cbrt(lms[1]), std::cbrt(lms[2])
    };
    return mul_mat3(kOklabM2, cbrt_lms);
}

std::array<double, 3> oklab_to_xyz_d65(const std::array<double, 3>& lab) noexcept {
    const auto lms_ = mul_mat3(kOklabM2Inv, lab);
    const std::array<double, 3> lms{
        lms_[0] * lms_[0] * lms_[0],
        lms_[1] * lms_[1] * lms_[1],
        lms_[2] * lms_[2] * lms_[2]
    };
    return mul_mat3(kOklabM1Inv, lms);
}

std::array<double, 3> lab_to_lch(const std::array<double, 3>& lab) noexcept {
    const double C = std::hypot(lab[1], lab[2]);
    const double H = normalize_hue_deg(std::atan2(lab[2], lab[1]) * kRadToDeg);
    return {lab[0], C, H};
}

std::array<double, 3> lch_to_lab(const std::array<double, 3>& lch) noexcept {
    const double rad = lch[2] * kDegToRad;
    return {lch[0], lch[1] * std::cos(rad), lch[1] * std::sin(rad)};
}

std::array<double, 3> to_xyz_d65(CssColorSpace sp, const std::array<double, 3>& c) noexcept {
    switch (sp) {
        case CssColorSpace::XyzD65: return c;
        case CssColorSpace::XyzD50: return mul_mat3(kXyzD50ToXyzD65, c);
        case CssColorSpace::Srgb:
            return mul_mat3(kLinSrgbToXyzD65, {srgb_to_lin(c[0]), srgb_to_lin(c[1]), srgb_to_lin(c[2])});
        case CssColorSpace::SrgbLinear:
            return mul_mat3(kLinSrgbToXyzD65, c);
        case CssColorSpace::DisplayP3:
            return mul_mat3(kLinP3ToXyzD65, {srgb_to_lin(c[0]), srgb_to_lin(c[1]), srgb_to_lin(c[2])});
        case CssColorSpace::DisplayP3Linear:
            return mul_mat3(kLinP3ToXyzD65, c);
        case CssColorSpace::A98Rgb:
            return mul_mat3(kLinA98ToXyzD65, {a98_to_lin(c[0]), a98_to_lin(c[1]), a98_to_lin(c[2])});
        case CssColorSpace::Rec2020:
            return mul_mat3(kLinRec2020ToXyzD65, {rec2020_to_lin(c[0]), rec2020_to_lin(c[1]), rec2020_to_lin(c[2])});
        case CssColorSpace::ProphotoRgb: {
            const auto d50 = mul_mat3(kLinProPhotoToXyzD50,
                                      {prophoto_to_lin(c[0]), prophoto_to_lin(c[1]), prophoto_to_lin(c[2])});
            return mul_mat3(kXyzD50ToXyzD65, d50);
        }
        case CssColorSpace::Lab:
            return mul_mat3(kXyzD50ToXyzD65, lab_to_xyz_d50(c));
        case CssColorSpace::Lch:
            return mul_mat3(kXyzD50ToXyzD65, lab_to_xyz_d50(lch_to_lab(c)));
        case CssColorSpace::Oklab:
            return oklab_to_xyz_d65(c);
        case CssColorSpace::Oklch:
            return oklab_to_xyz_d65(lch_to_lab(c));
        case CssColorSpace::Hsl: {
            const auto srgb = hsl_to_srgb(c);
            return mul_mat3(kLinSrgbToXyzD65, {srgb_to_lin(srgb[0]), srgb_to_lin(srgb[1]), srgb_to_lin(srgb[2])});
        }
        case CssColorSpace::Hwb: {
            const auto srgb = hwb_to_srgb(c);
            return mul_mat3(kLinSrgbToXyzD65, {srgb_to_lin(srgb[0]), srgb_to_lin(srgb[1]), srgb_to_lin(srgb[2])});
        }
    }
    return c;
}

std::array<double, 3> from_xyz_d65(CssColorSpace dst, const std::array<double, 3>& xyz) noexcept {
    switch (dst) {
        case CssColorSpace::XyzD65: return xyz;
        case CssColorSpace::XyzD50: return mul_mat3(kXyzD65ToXyzD50, xyz);
        case CssColorSpace::Srgb: {
            const auto lin = mul_mat3(kXyzD65ToLinSrgb, xyz);
            return {lin_to_srgb(lin[0]), lin_to_srgb(lin[1]), lin_to_srgb(lin[2])};
        }
        case CssColorSpace::SrgbLinear:
            return mul_mat3(kXyzD65ToLinSrgb, xyz);
        case CssColorSpace::DisplayP3: {
            const auto lin = mul_mat3(kXyzD65ToLinP3, xyz);
            return {lin_to_srgb(lin[0]), lin_to_srgb(lin[1]), lin_to_srgb(lin[2])};
        }
        case CssColorSpace::DisplayP3Linear:
            return mul_mat3(kXyzD65ToLinP3, xyz);
        case CssColorSpace::A98Rgb: {
            const auto lin = mul_mat3(kXyzD65ToLinA98, xyz);
            return {lin_to_a98(lin[0]), lin_to_a98(lin[1]), lin_to_a98(lin[2])};
        }
        case CssColorSpace::Rec2020: {
            const auto lin = mul_mat3(kXyzD65ToLinRec2020, xyz);
            return {lin_to_rec2020(lin[0]), lin_to_rec2020(lin[1]), lin_to_rec2020(lin[2])};
        }
        case CssColorSpace::ProphotoRgb: {
            const auto d50 = mul_mat3(kXyzD65ToXyzD50, xyz);
            const auto lin = mul_mat3(kXyzD50ToLinProPhoto, d50);
            return {lin_to_prophoto(lin[0]), lin_to_prophoto(lin[1]), lin_to_prophoto(lin[2])};
        }
        case CssColorSpace::Lab:
            return xyz_d50_to_lab(mul_mat3(kXyzD65ToXyzD50, xyz));
        case CssColorSpace::Lch:
            return lab_to_lch(xyz_d50_to_lab(mul_mat3(kXyzD65ToXyzD50, xyz)));
        case CssColorSpace::Oklab:
            return xyz_d65_to_oklab(xyz);
        case CssColorSpace::Oklch:
            return lab_to_lch(xyz_d65_to_oklab(xyz));
        case CssColorSpace::Hsl: {
            const auto lin = mul_mat3(kXyzD65ToLinSrgb, xyz);
            return srgb_to_hsl({lin_to_srgb(lin[0]), lin_to_srgb(lin[1]), lin_to_srgb(lin[2])});
        }
        case CssColorSpace::Hwb: {
            const auto lin = mul_mat3(kXyzD65ToLinSrgb, xyz);
            return srgb_to_hwb({lin_to_srgb(lin[0]), lin_to_srgb(lin[1]), lin_to_srgb(lin[2])});
        }
    }
    return xyz;
}

/* CSS Color 4 §4.5: analogous component categories for missing carry-forward. */
enum class AnalogCat : uint8_t { None, Red, Green, Blue, Lightness, Colorfulness, Hue, OppA, OppB };

AnalogCat analog_category(CssColorSpace sp, size_t idx) noexcept {
    switch (sp) {
        case CssColorSpace::Srgb:
        case CssColorSpace::SrgbLinear:
        case CssColorSpace::DisplayP3:
        case CssColorSpace::DisplayP3Linear:
        case CssColorSpace::A98Rgb:
        case CssColorSpace::ProphotoRgb:
        case CssColorSpace::Rec2020:
            if (idx == 0U) return AnalogCat::Red;
            if (idx == 1U) return AnalogCat::Green;
            return AnalogCat::Blue;
        case CssColorSpace::Lab:
        case CssColorSpace::Oklab:
            if (idx == 0U) return AnalogCat::Lightness;
            if (idx == 1U) return AnalogCat::OppA;
            return AnalogCat::OppB;
        case CssColorSpace::Lch:
        case CssColorSpace::Oklch:
            if (idx == 0U) return AnalogCat::Lightness;
            if (idx == 1U) return AnalogCat::Colorfulness;
            return AnalogCat::Hue;
        case CssColorSpace::Hsl:
            if (idx == 0U) return AnalogCat::Hue;
            if (idx == 1U) return AnalogCat::Colorfulness;
            return AnalogCat::Lightness;
        case CssColorSpace::Hwb:
            if (idx == 0U) return AnalogCat::Hue;
            return AnalogCat::None;
        default:
            return AnalogCat::None;
    }
}

void mark_powerless_missing(CssColorValue& c) noexcept {
    switch (c.space) {
        case CssColorSpace::Hsl:
            if (!c.missing[1] && c.c[1] <= kHslPowerlessSatEps) {
                c.missing[0] = true;
                c.c[0] = 0.0;
            }
            break;
        case CssColorSpace::Hwb:
            if (!c.missing[1] && !c.missing[2] && (c.c[1] + c.c[2]) >= kHwbPowerlessSumEps) {
                c.missing[0] = true;
                c.c[0] = 0.0;
            }
            break;
        case CssColorSpace::Lch:
            if (!c.missing[1] && c.c[1] <= kLchPowerlessChromaEps) {
                c.missing[2] = true;
                c.c[2] = 0.0;
            }
            break;
        case CssColorSpace::Oklch:
            if (!c.missing[1] && c.c[1] <= kOklchPowerlessChromaEps) {
                c.missing[2] = true;
                c.c[2] = 0.0;
            }
            break;
        default:
            break;
    }
}

bool parse_space_name(std::string_view name, CssColorSpace& out) noexcept {
    if (name == "srgb") { out = CssColorSpace::Srgb; return true; }
    if (name == "srgb-linear") { out = CssColorSpace::SrgbLinear; return true; }
    if (name == "display-p3") { out = CssColorSpace::DisplayP3; return true; }
    if (name == "display-p3-linear") { out = CssColorSpace::DisplayP3Linear; return true; }
    if (name == "a98-rgb") { out = CssColorSpace::A98Rgb; return true; }
    if (name == "prophoto-rgb") { out = CssColorSpace::ProphotoRgb; return true; }
    if (name == "rec2020") { out = CssColorSpace::Rec2020; return true; }
    if (name == "xyz" || name == "xyz-d65") { out = CssColorSpace::XyzD65; return true; }
    if (name == "xyz-d50") { out = CssColorSpace::XyzD50; return true; }
    if (name == "lab") { out = CssColorSpace::Lab; return true; }
    if (name == "lch") { out = CssColorSpace::Lch; return true; }
    if (name == "oklab") { out = CssColorSpace::Oklab; return true; }
    if (name == "oklch") { out = CssColorSpace::Oklch; return true; }
    if (name == "hsl") { out = CssColorSpace::Hsl; return true; }
    if (name == "hwb") { out = CssColorSpace::Hwb; return true; }
    return false;
}

const char* space_serial_name(CssColorSpace sp) noexcept {
    switch (sp) {
        case CssColorSpace::Srgb: return "srgb";
        case CssColorSpace::SrgbLinear: return "srgb-linear";
        case CssColorSpace::DisplayP3: return "display-p3";
        case CssColorSpace::DisplayP3Linear: return "display-p3-linear";
        case CssColorSpace::A98Rgb: return "a98-rgb";
        case CssColorSpace::ProphotoRgb: return "prophoto-rgb";
        case CssColorSpace::Rec2020: return "rec2020";
        case CssColorSpace::XyzD50: return "xyz-d50";
        case CssColorSpace::XyzD65: return "xyz-d65";
        case CssColorSpace::Lab: return "lab";
        case CssColorSpace::Lch: return "lch";
        case CssColorSpace::Oklab: return "oklab";
        case CssColorSpace::Oklch: return "oklch";
        case CssColorSpace::Hsl: return "hsl";
        case CssColorSpace::Hwb: return "hwb";
    }
    return "srgb";
}

bool is_rect_color_space_name(std::string_view name) noexcept {
    return name == "srgb" || name == "srgb-linear" || name == "display-p3" ||
           name == "display-p3-linear" || name == "a98-rgb" || name == "prophoto-rgb" ||
           name == "rec2020" || name == "xyz" || name == "xyz-d50" || name == "xyz-d65" ||
           name == "lab" || name == "oklab";
}

bool is_polar_color_space_name(std::string_view name) noexcept {
    return name == "hsl" || name == "hwb" || name == "lch" || name == "oklch";
}

std::vector<std::vector<Token>> split_comma_args(const std::vector<Token>& tokens,
                                                 size_t fn_idx,
                                                 bool& out_closed) {
    out_closed = false;
    std::vector<std::vector<Token>> args(1U);
    size_t depth = 1U;
    for (size_t i = fn_idx + 1U; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen) {
            ++depth;
            args.back().push_back(t);
        } else if (t.kind == TokenKind::RightParen) {
            --depth;
            if (depth == 0U) {
                out_closed = true;
                break;
            }
            args.back().push_back(t);
        } else if (depth == 1U && t.kind == TokenKind::Comma) {
            args.emplace_back();
        } else if (t.kind != TokenKind::Eof) {
            args.back().push_back(t);
        }
    }
    return args;
}

std::vector<std::vector<Token>> split_space_groups(const std::vector<Token>& tokens,
                                                   size_t start,
                                                   size_t end) {
    std::vector<std::vector<Token>> out;
    size_t depth = 0U;
    bool in_group = false;
    for (size_t i = start; i < end; ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Eof) break;
        if (depth == 0U && t.kind == TokenKind::Whitespace) {
            in_group = false;
            continue;
        }
        if (depth == 0U && t.kind == TokenKind::Delim && t.delim == '/') {
            out.emplace_back();
            out.back().push_back(t);
            in_group = false;
            continue;
        }
        if (!in_group) {
            out.emplace_back();
            in_group = true;
        }
        out.back().push_back(t);
        if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen) {
            ++depth;
        } else if (t.kind == TokenKind::RightParen && depth > 0U) {
            --depth;
            if (depth == 0U) {
                /* CSS Syntax 3: close group at top-level ')' so adjacent tokens separated by comments split cleanly. */
                in_group = false;
            }
        } else if (depth == 0U) {
            /* CSS Syntax 3: atomic component values at depth 0 (e.g., comment-separated tokens) are distinct groups. */
            in_group = false;
        }
    }
    return out;
}

bool parse_angle_token_deg(const Token& tk, double& out_deg) noexcept {
    if (tk.kind == TokenKind::Number) { out_deg = tk.number_value; return true; }
    if (tk.kind == TokenKind::Dimension) {
        const std::string u = lower_ascii(tk.unit);
        if (u == "deg") { out_deg = tk.number_value; return true; }
        if (u == "rad") { out_deg = tk.number_value * kRadToDeg; return true; }
        if (u == "grad") { out_deg = tk.number_value * (kHueFullTurnDeg / 400.0); return true; }
        if (u == "turn") { out_deg = tk.number_value * kHueFullTurnDeg; return true; }
    }
    return false;
}

bool is_none_group(const std::vector<Token>& g) noexcept {
    return g.size() == 1U && g[0].kind == TokenKind::Ident && lower_ascii(g[0].text) == "none";
}

bool parse_color_cim(const std::vector<std::vector<Token>>& words,
                     CssColorSpace& out_space,
                     CssHueMethod& out_hue_method,
                     std::string& out_canon) {
    out_hue_method = CssHueMethod::Shorter;
    out_canon.clear();
    if (words.size() < 2U) return false;
    if (words[0].size() != 1U || words[0][0].kind != TokenKind::Ident ||
        lower_ascii(words[0][0].text) != "in") {
        return false;
    }
    if (words[1].size() != 1U || words[1][0].kind != TokenKind::Ident) return false;
    const std::string raw_sp = lower_ascii(words[1][0].text);
    const bool is_rect = is_rect_color_space_name(raw_sp);
    const bool is_polar = is_polar_color_space_name(raw_sp);
    if (!is_rect && !is_polar) return false;
    if (!parse_space_name(raw_sp, out_space)) return false;

    const std::string canon_sp = (raw_sp == "xyz") ? "xyz-d65" : raw_sp;
    out_canon = "in " + canon_sp;
    if (words.size() == 2U) return true;
    if (!is_polar || words.size() != 4U) return false;
    if (words[2].size() != 1U || words[2][0].kind != TokenKind::Ident ||
        words[3].size() != 1U || words[3][0].kind != TokenKind::Ident ||
        lower_ascii(words[3][0].text) != "hue") {
        return false;
    }
    const std::string hm = lower_ascii(words[2][0].text);
    if (hm == "shorter") { out_hue_method = CssHueMethod::Shorter; return true; }
    if (hm == "longer") {
        out_hue_method = CssHueMethod::Longer;
        out_canon.append(" longer hue");
        return true;
    }
    if (hm == "increasing") {
        out_hue_method = CssHueMethod::Increasing;
        out_canon.append(" increasing hue");
        return true;
    }
    if (hm == "decreasing") {
        out_hue_method = CssHueMethod::Decreasing;
        out_canon.append(" decreasing hue");
        return true;
    }
    return false;
}

double interp_hue(double h1, double h2, double w2, CssHueMethod method) noexcept {
    h1 = normalize_hue_deg(h1);
    h2 = normalize_hue_deg(h2);
    double diff = h2 - h1;
    switch (method) {
        case CssHueMethod::Shorter:
            if (diff > kHueHalfTurnDeg) h1 += kHueFullTurnDeg;
            else if (diff < -kHueHalfTurnDeg) h2 += kHueFullTurnDeg;
            break;
        case CssHueMethod::Longer:
            if (diff > 0.0 && diff < kHueHalfTurnDeg) h1 += kHueFullTurnDeg;
            else if (diff > -kHueHalfTurnDeg && diff <= 0.0) h2 += kHueFullTurnDeg;
            break;
        case CssHueMethod::Increasing:
            if (h2 < h1) h2 += kHueFullTurnDeg;
            break;
        case CssHueMethod::Decreasing:
            if (h1 < h2) h1 += kHueFullTurnDeg;
            break;
    }
    return normalize_hue_deg(h1 + (h2 - h1) * w2);
}

CssColorValue interpolate_mix_pair(CssColorSpace space,
                                   CssHueMethod hue_method,
                                   const CssColorValue& c1,
                                   const CssColorValue& c2,
                                   double w2) {
    const double w1 = 1.0 - w2;
    CssColorValue out{};
    out.space = space;
    out.is_legacy_srgb = false;

    /* Alpha interpolation */
    double a1 = c1.alpha;
    double a2 = c2.alpha;
    bool ma = false;
    if (c1.missing_alpha && c2.missing_alpha) {
        out.alpha = 0.0;
        out.missing_alpha = true;
        ma = true;
    } else if (c1.missing_alpha) {
        a1 = a2;
    } else if (c2.missing_alpha) {
        a2 = a1;
    }
    const double interp_alpha = ma ? 1.0 : (a1 * w1 + a2 * w2);
    if (!ma) out.alpha = clamp01(interp_alpha);

    /* Channel interpolation */
    const int hi = hue_index(space);
    for (size_t k = 0U; k < 3U; ++k) {
        if (c1.missing[k] && c2.missing[k]) {
            out.missing[k] = true;
            out.c[k] = 0.0;
            continue;
        }
        const double v1 = c1.missing[k] ? c2.c[k] : c1.c[k];
        const double v2 = c2.missing[k] ? c1.c[k] : c2.c[k];
        if (static_cast<int>(k) == hi) {
            out.c[k] = interp_hue(v1, v2, w2, hue_method);
        } else if (!ma && interp_alpha > 0.0 && (a1 != a2 || a1 < 1.0)) {
            /* Premultiplied alpha interpolation (CSS Color 4 §12.3). */
            const double pv = (v1 * a1) * w1 + (v2 * a2) * w2;
            out.c[k] = pv / interp_alpha;
        } else {
            out.c[k] = v1 * w1 + v2 * w2;
        }
    }
    return out;
}

CssColorValue interpolate_mix_list(CssColorSpace space,
                                   CssHueMethod hue_method,
                                   const std::vector<CssColorValue>& raw_colors,
                                   const std::vector<double>& raw_pcts,
                                   const std::vector<bool>& has_pcts) {
    const size_t n = raw_colors.size();
    std::vector<double> pcts(n, 0.0);
    double sum_spec = 0.0;
    size_t num_omitted = 0U;
    for (size_t i = 0U; i < n; ++i) {
        if (has_pcts[i]) {
            pcts[i] = raw_pcts[i];
            sum_spec += pcts[i];
        } else {
            ++num_omitted;
        }
    }
    if (num_omitted > 0U) {
        const double rem = std::max(0.0, kPercentScale - sum_spec);
        const double each = rem / static_cast<double>(num_omitted);
        for (size_t i = 0U; i < n; ++i) {
            if (!has_pcts[i]) pcts[i] = each;
        }
    }
    double total_sum = 0.0;
    for (double p : pcts) total_sum += p;
    const double alpha_mult = (total_sum < kPercentScale) ? (total_sum / kPercentScale) : 1.0;

    /* CSS Color 4 §12.2: convert each input to interpolation space (same-space keeps powerless). */
    CssColorValue acc = convert_css_color(raw_colors[0], space, true);
    acc.is_legacy_srgb = false;
    double w_acc = pcts[0];
    for (size_t i = 1U; i < n; ++i) {
        const CssColorValue ci = convert_css_color(raw_colors[i], space, true);
        const double denom = w_acc + pcts[i];
        const double t = (denom <= 0.0) ? 0.5 : (pcts[i] / denom);
        acc = interpolate_mix_pair(space, hue_method, acc, ci, t);
        w_acc = denom;
    }
    if (!acc.missing_alpha) {
        acc.alpha = clamp01(acc.alpha * alpha_mult);
    }
    return acc;
}

bool parse_component_num_or_pct(const std::vector<Token>& g,
                                const GravityCssCalcContext* calc_ctx,
                                bool is_angle,
                                bool is_pct_allowed,
                                bool allow_number,
                                double pct_scale,
                                bool& out_is_missing,
                                double& out_val,
                                bool preserve_inf = false) {
    out_is_missing = false;
    out_val = 0.0;
    if (g.empty()) return false;
    if (is_none_group(g)) {
        out_is_missing = true;
        return true;
    }
    if (g.size() == 1U) {
        const Token& tk = g[0];
        if (is_angle) {
            if (parse_angle_token_deg(tk, out_val)) return true;
            return false;
        }
        if (tk.kind == TokenKind::Percentage && is_pct_allowed) {
            out_val = (tk.number_value / kPercentScale) * pct_scale;
            return true;
        }
        if (tk.kind == TokenKind::Number && allow_number) {
            out_val = tk.number_value;
            return true;
        }
        return false;
    }
    if (g[0].kind == TokenKind::Function &&
        is_css_math_function_name(lower_ascii(g[0].text))) {
        GravityCssCalcContext ctx{};
        if (calc_ctx != nullptr) ctx = *calc_ctx;
        else {
            ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
            ctx.font_px = ctx.root_font_px;
        }
        ctx.percentage_basis_px = -1.0F;
        if (is_angle) {
            double deg = 0.0;
            if (evaluate_angle_calc_deg(g, 0U, g.size(), ctx, deg)) {
                out_val = std::isfinite(deg) ? deg : 0.0;
                return true;
            }
            /* CSS Color 4: hue accepts <number> | <angle>; allow scalar math (calc(infinity), sign(...)). */
            bool is_pct = false;
            double mv = 0.0;
            if (evaluate_scalar_or_pct_calc_ex(g, 0U, g.size(), ctx, true, false, is_pct, mv) && !is_pct) {
                out_val = std::isfinite(mv) ? mv : 0.0;
                return true;
            }
            return false;
        }
        bool is_pct = false;
        double mv = 0.0;
        if (!evaluate_scalar_or_pct_calc_ex(g, 0U, g.size(), ctx, true, is_pct_allowed, is_pct, mv)) {
            return false;
        }
        if (is_pct) {
            out_val = (mv / kPercentScale) * pct_scale;
        } else if (allow_number) {
            out_val = mv;
        } else {
            return false;
        }
        if (std::isnan(out_val)) {
            out_val = 0.0;
        } else if (!preserve_inf && !std::isfinite(out_val)) {
            out_val = (out_val < 0.0) ? 0.0 : pct_scale;
        }
        return true;
    }
    return false;
}

bool parse_component_with_channels(const std::vector<Token>& g,
                                   const std::array<std::pair<std::string_view, std::pair<double, bool>>, 4>& chs,
                                   const GravityCssCalcContext* calc_ctx,
                                   bool is_angle,
                                   bool is_pct_allowed,
                                   double pct_scale,
                                   bool& out_is_missing,
                                   double& out_val) {
    out_is_missing = false;
    out_val = 0.0;
    if (g.empty()) return false;
    if (is_none_group(g)) {
        out_is_missing = true;
        return true;
    }
    /* Direct channel keyword preserves missing flag per CSS Color 5 §3. */
    if (g.size() == 1U && g[0].kind == TokenKind::Ident) {
        const std::string kw = lower_ascii(g[0].text);
        for (const auto& [name, val_pair] : chs) {
            if (kw == name) {
                out_is_missing = val_pair.second;
                out_val = val_pair.second ? 0.0 : val_pair.first;
                return true;
            }
        }
        return false;
    }
    /* Substitute channel keywords inside math expressions (missing -> 0). */
    std::vector<Token> sub;
    sub.reserve(g.size());
    bool had_channel = false;
    for (const Token& tk : g) {
        if (tk.kind == TokenKind::Ident) {
            const std::string kw = lower_ascii(tk.text);
            bool matched = false;
            for (const auto& [name, val_pair] : chs) {
                if (kw == name) {
                    sub.push_back(Token{TokenKind::Number, {}, {},
                                        val_pair.second ? 0.0 : val_pair.first,
                                        false, false, '\0'});
                    matched = true;
                    had_channel = true;
                    break;
                }
            }
            if (matched) continue;
        }
        sub.push_back(tk);
    }
    if (!had_channel) {
        return parse_component_num_or_pct(
            g, calc_ctx, is_angle, is_pct_allowed, true, pct_scale, out_is_missing, out_val);
    }
    GravityCssCalcContext ctx{};
    if (calc_ctx != nullptr) ctx = *calc_ctx;
    else {
        ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        ctx.font_px = ctx.root_font_px;
    }
    ctx.percentage_basis_px = -1.0F;
    if (sub[0].kind == TokenKind::Function &&
        is_css_math_function_name(lower_ascii(sub[0].text))) {
        if (is_angle) {
            double deg = 0.0;
            if (evaluate_angle_calc_deg(sub, 0U, sub.size(), ctx, deg)) {
                out_val = std::isfinite(deg) ? deg : 0.0;
                return true;
            }
        }
        bool is_pct = false;
        double mv = 0.0;
        if (evaluate_scalar_or_pct_calc_ex(sub, 0U, sub.size(), ctx, true, is_pct_allowed, is_pct, mv)) {
            if (is_pct) out_val = (mv / kPercentScale) * pct_scale;
            else out_val = mv;
            if (!std::isfinite(out_val)) {
                out_val = std::isnan(out_val) ? 0.0 : (out_val < 0.0 ? 0.0 : pct_scale);
            }
            return true;
        }
    }
    return false;
}

bool parse_color_value_impl(const std::vector<Token>& tokens,
                            const CssColorValue& current_color,
                            bool prefers_dark,
                            CssColorValue& out,
                            const GravityCssCalcContext* calc_ctx,
                            uint32_t depth,
                            bool* out_is_currentcolor) {
    if (depth > kMaxColorRecursionDepth) return false;
    if (out_is_currentcolor != nullptr) *out_is_currentcolor = false;

    size_t s = 0U;
    size_t e = tokens.size();
    while (s < e && tokens[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && (tokens[e - 1U].kind == TokenKind::Whitespace ||
                     tokens[e - 1U].kind == TokenKind::Eof)) {
        --e;
    }
    if (s >= e) return false;

    /* Single keyword / hash color fallback */
    if (e - s == 1U) {
        const Token& tk = tokens[s];
        if (tk.kind == TokenKind::Ident && lower_ascii(tk.text) == "currentcolor") {
            out = current_color;
            if (out_is_currentcolor != nullptr) *out_is_currentcolor = true;
            return true;
        }
        if (tk.kind == TokenKind::Ident) {
            const std::string lw = lower_ascii(tk.text);
            GravityCssColor c8{};
            if (resolve_css_system_color(lw, prefers_dark, c8)) {
                /* CSS Color 4 §7.1 / §7.2 / §14: system & deprecated system colors compute to legacy sRGB. */
                out = CssColorValue{};
                out.space = CssColorSpace::Srgb;
                out.is_legacy_srgb = true;
                out.alpha = 1.0;
                out.c = {static_cast<double>(c8.r) / kRgbChannelMax,
                         static_cast<double>(c8.g) / kRgbChannelMax,
                         static_cast<double>(c8.b) / kRgbChannelMax};
                return true;
            }
        }
        if (tk.kind == TokenKind::Ident || tk.kind == TokenKind::Hash) {
            GravityCssColor c8{};
            const std::vector<Token> single{tk};
            if (!parse_color_with_scheme(single, css_color_to_u8(current_color), prefers_dark, c8, calc_ctx)) {
                return false;
            }
            out = css_color_from_u8(c8);
            return true;
        }
        return false;
    }

    if (tokens[s].kind != TokenKind::Function || tokens[e - 1U].kind != TokenKind::RightParen) {
        return false;
    }
    /* Verify outer function closes at e - 1 */
    size_t fn_d = 1U;
    size_t close_pos = s + 1U;
    while (close_pos < e && fn_d > 0U) {
        if (tokens[close_pos].kind == TokenKind::Function ||
            tokens[close_pos].kind == TokenKind::LeftParen) {
            ++fn_d;
        } else if (tokens[close_pos].kind == TokenKind::RightParen) {
            --fn_d;
            if (fn_d == 0U) break;
        }
        ++close_pos;
    }
    if (fn_d != 0U || close_pos != e - 1U) return false;

    const std::string fn = lower_ascii(tokens[s].text);

    if (fn == "light-dark") {
        bool closed = false;
        const auto args = split_comma_args(tokens, s, closed);
        if (!closed || args.size() != 2U) return false;
        return parse_color_value_impl(
            args[prefers_dark ? 1U : 0U], current_color, prefers_dark, out, calc_ctx, depth + 1U, out_is_currentcolor);
    }

    if (fn == "color-layers") {
        /* CSS Color 6: color-layers( [<blend-mode>,]? <color># ) */
        static constexpr std::string_view kBlendModes[] = {
            "normal", "multiply", "screen", "overlay", "darken", "lighten",
            "color-dodge", "color-burn", "hard-light", "soft-light",
            "difference", "exclusion", "hue", "saturation", "color", "luminosity",
        };
        auto is_blend_mode = [](const std::vector<Token>& grp, std::string& out_bm) -> bool {
            if (grp.size() != 1U || grp[0].kind != TokenKind::Ident) return false;
            const std::string lw = lower_ascii(grp[0].text);
            for (const std::string_view bm : kBlendModes) {
                if (lw == bm) {
                    out_bm = lw;
                    return true;
                }
            }
            return false;
        };
        bool closed = false;
        const auto args = split_comma_args(tokens, s, closed);
        if (!closed || args.empty()) return false;
        size_t start_idx = 0U;
        std::string bm;
        if (is_blend_mode(args[0], bm)) {
            start_idx = 1U;
            if (args.size() < 2U) return false;
        }
        CssColorValue first{};
        bool have_first = false;
        for (size_t i = start_idx; i < args.size(); ++i) {
            CssColorValue lc{};
            if (!parse_color_value_impl(args[i], current_color, prefers_dark, lc, calc_ctx, depth + 1U, nullptr)) {
                return false;
            }
            if (!have_first) {
                first = lc;
                have_first = true;
            }
        }
        if (!have_first) return false;
        out = first;
        return true;
    }

    if (fn == "contrast-color") {
        /* CSS Color 5 §7: contrast-color( <color> ) -> WCAG 2.1 luminance black or white */
        bool closed = false;
        const auto args = split_comma_args(tokens, s, closed);
        if (!closed || args.size() != 1U) return false;
        CssColorValue inner{};
        if (!parse_color_value_impl(args[0], current_color, prefers_dark, inner, calc_ctx, depth + 1U, nullptr)) {
            return false;
        }
        const CssColorValue srgb = convert_css_color(inner, CssColorSpace::Srgb, false);
        const double r = clamp01(srgb.missing[0] ? 0.0 : srgb.c[0]);
        const double g = clamp01(srgb.missing[1] ? 0.0 : srgb.c[1]);
        const double b = clamp01(srgb.missing[2] ? 0.0 : srgb.c[2]);
        const double lum = kWcagLumR * srgb_to_lin(r) +
                           kWcagLumG * srgb_to_lin(g) +
                           kWcagLumB * srgb_to_lin(b);
        const double ch = (lum < kWcagContrastMidLum) ? 1.0 : 0.0;
        out = CssColorValue{};
        out.space = CssColorSpace::Srgb;
        out.is_legacy_srgb = true;
        out.c = {ch, ch, ch};
        out.alpha = 1.0;
        return true;
    }

    if (fn == "alpha") {
        /* CSS Color 5 §3.6: alpha( from <color> / <alpha> ) */
        const auto agroups = split_space_groups(tokens, s + 1U, e - 1U);
        if (agroups.size() != 4U) return false;
        if (agroups[0].size() != 1U || agroups[0][0].kind != TokenKind::Ident ||
            lower_ascii(agroups[0][0].text) != "from") {
            return false;
        }
        if (agroups[2].size() != 1U || agroups[2][0].kind != TokenKind::Delim ||
            agroups[2][0].delim != '/') {
            return false;
        }
        CssColorValue origin{};
        if (!parse_color_value_impl(agroups[1], current_color, prefers_dark, origin, calc_ctx, depth + 1U, nullptr)) {
            return false;
        }
        std::array<std::pair<std::string_view, std::pair<double, bool>>, 4> chs{};
        chs[0] = {"", {0.0, false}};
        chs[1] = {"", {0.0, false}};
        chs[2] = {"", {0.0, false}};
        chs[3] = {"alpha", {origin.alpha, origin.missing_alpha}};
        bool ma = false;
        double av = 1.0;
        if (!parse_component_with_channels(agroups[3], chs, calc_ctx, false, true, 1.0, ma, av)) {
            return false;
        }
        out = origin;
        out.is_legacy_srgb = false;
        out.missing_alpha = ma;
        out.alpha = ma ? 0.0 : clamp01(av);
        return true;
    }

    if (fn == "color-mix") {
        bool closed = false;
        const auto args = split_comma_args(tokens, s, closed);
        if (!closed || args.empty()) return false;
        CssColorSpace mix_space = CssColorSpace::Oklab;
        CssHueMethod hue_method = CssHueMethod::Shorter;
        std::string cim_canon;
        size_t first_color_arg = 0U;
        const auto first_words = split_space_groups(args[0], 0U, args[0].size());
        if (first_words.empty()) return false;
        if (first_words[0].size() == 1U && first_words[0][0].kind == TokenKind::Ident &&
            lower_ascii(first_words[0][0].text) == "in") {
            if (!parse_color_cim(first_words, mix_space, hue_method, cim_canon)) return false;
            first_color_arg = 1U;
        }
        if (first_color_arg >= args.size()) return false;

        auto parse_item = [&](const std::vector<Token>& item,
                              CssColorValue& c_out,
                              double& p_out,
                              bool& has_p) -> bool {
            has_p = false;
            p_out = 0.0;
            const auto parts = split_space_groups(item, 0U, item.size());
            if (parts.empty() || parts.size() > 2U) return false;
            std::vector<Token> ctoks;
            for (const auto& pt : parts) {
                if (pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                    if (has_p || pt[0].number_value < 0.0 || pt[0].number_value > kPercentScale) return false;
                    p_out = pt[0].number_value;
                    has_p = true;
                } else if (!pt.empty() && pt[0].kind == TokenKind::Function &&
                           is_css_math_function_name(lower_ascii(pt[0].text))) {
                    if (has_p) return false;
                    GravityCssCalcContext ctx{};
                    if (calc_ctx != nullptr) ctx = *calc_ctx;
                    else {
                        ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
                        ctx.font_px = ctx.root_font_px;
                    }
                    ctx.percentage_basis_px = -1.0F;
                    bool is_pct = false;
                    double mv = 0.0;
                    if (!evaluate_scalar_or_pct_calc_ex(pt, 0U, pt.size(), ctx, false, true, is_pct, mv) || !is_pct) {
                        return false;
                    }
                    /* CSS Values 4 §10.10.3: out-of-range calc() percentages clamp to [0%, 100%]. */
                    p_out = std::clamp(mv, 0.0, kPercentScale);
                    has_p = true;
                } else {
                    if (!ctoks.empty()) return false;
                    ctoks = pt;
                }
            }
            return !ctoks.empty() &&
                   parse_color_value_impl(ctoks, current_color, prefers_dark, c_out, calc_ctx, depth + 1U, nullptr);
        };

        std::vector<CssColorValue> colors;
        std::vector<double> pcts;
        std::vector<bool> hpcts;
        colors.reserve(args.size() - first_color_arg);
        pcts.reserve(args.size() - first_color_arg);
        hpcts.reserve(args.size() - first_color_arg);
        for (size_t ai = first_color_arg; ai < args.size(); ++ai) {
            CssColorValue ci{};
            double pi = 0.0;
            bool hpi = false;
            if (!parse_item(args[ai], ci, pi, hpi)) return false;
            colors.push_back(ci);
            pcts.push_back(pi);
            hpcts.push_back(hpi);
        }
        out = interpolate_mix_list(mix_space, hue_method, colors, pcts, hpcts);
        return true;
    }

    const bool is_rgb = (fn == "rgb" || fn == "rgba");
    const bool is_hsl = (fn == "hsl" || fn == "hsla");
    const bool is_hwb = (fn == "hwb");
    const bool is_lab = (fn == "lab");
    const bool is_lch = (fn == "lch");
    const bool is_oklab = (fn == "oklab");
    const bool is_oklch = (fn == "oklch");
    const bool is_color = (fn == "color");
    if (!is_rgb && !is_hsl && !is_hwb && !is_lab && !is_lch && !is_oklab && !is_oklch && !is_color) {
        return false;
    }

    /* Split outer arguments by whitespace at depth 0 inside fn(...) */
    const auto groups = split_space_groups(tokens, s + 1U, e - 1U);
    if (groups.empty()) return false;

    /* Check Relative Color Syntax (CSS Color 5 §3): <fn>(from <origin> ...) */
    if (groups[0].size() == 1U && groups[0][0].kind == TokenKind::Ident &&
        lower_ascii(groups[0][0].text) == "from") {
        if (groups.size() < 5U) return false;
        CssColorValue origin{};
        if (!parse_color_value_impl(
                groups[1], current_color, prefers_dark, origin, calc_ctx, depth + 1U, nullptr)) {
            return false;
        }
        size_t gi = 2U;
        CssColorSpace target_space = CssColorSpace::Srgb;
        if (is_rgb) target_space = CssColorSpace::Srgb;
        else if (is_hsl) target_space = CssColorSpace::Hsl;
        else if (is_hwb) target_space = CssColorSpace::Hwb;
        else if (is_lab) target_space = CssColorSpace::Lab;
        else if (is_lch) target_space = CssColorSpace::Lch;
        else if (is_oklab) target_space = CssColorSpace::Oklab;
        else if (is_oklch) target_space = CssColorSpace::Oklch;
        else if (is_color) {
            if (groups[gi].size() != 1U || groups[gi][0].kind != TokenKind::Ident ||
                !parse_space_name(lower_ascii(groups[gi][0].text), target_space) ||
                target_space == CssColorSpace::Lab || target_space == CssColorSpace::Lch ||
                target_space == CssColorSpace::Oklab || target_space == CssColorSpace::Oklch ||
                target_space == CssColorSpace::Hsl || target_space == CssColorSpace::Hwb) {
                return false;
            }
            ++gi;
        }
        if (groups.size() - gi != 3U && groups.size() - gi != 5U) return false;
        if (groups.size() - gi == 5U) {
            if (groups[gi + 3U].size() != 1U || groups[gi + 3U][0].kind != TokenKind::Delim ||
                groups[gi + 3U][0].delim != '/') {
                return false;
            }
        }
        const CssColorValue src = convert_css_color(origin, target_space, origin.space != target_space);
        /* Build channel keyword map for this space */
        std::array<std::pair<std::string_view, std::pair<double, bool>>, 4> chs{};
        chs[3] = {"alpha", {src.alpha, src.missing_alpha}};
        double scale[3] = {1.0, 1.0, 1.0};
        bool is_ang[3] = {false, false, false};
        if (is_rgb) {
            chs[0] = {"r", {src.c[0] * kRgbChannelMax, src.missing[0]}};
            chs[1] = {"g", {src.c[1] * kRgbChannelMax, src.missing[1]}};
            chs[2] = {"b", {src.c[2] * kRgbChannelMax, src.missing[2]}};
            scale[0] = scale[1] = scale[2] = kRgbChannelMax;
        } else if (is_hsl) {
            chs[0] = {"h", {src.c[0], src.missing[0]}};
            chs[1] = {"s", {src.c[1], src.missing[1]}};
            chs[2] = {"l", {src.c[2], src.missing[2]}};
            is_ang[0] = true;
            scale[1] = scale[2] = kPercentScale;
        } else if (is_hwb) {
            chs[0] = {"h", {src.c[0], src.missing[0]}};
            chs[1] = {"w", {src.c[1], src.missing[1]}};
            chs[2] = {"b", {src.c[2], src.missing[2]}};
            is_ang[0] = true;
            scale[1] = scale[2] = kPercentScale;
        } else if (is_lab) {
            chs[0] = {"l", {src.c[0], src.missing[0]}};
            chs[1] = {"a", {src.c[1], src.missing[1]}};
            chs[2] = {"b", {src.c[2], src.missing[2]}};
            scale[0] = kPercentScale;
            scale[1] = scale[2] = kLabAbPctScale;
        } else if (is_lch) {
            chs[0] = {"l", {src.c[0], src.missing[0]}};
            chs[1] = {"c", {src.c[1], src.missing[1]}};
            chs[2] = {"h", {src.c[2], src.missing[2]}};
            scale[0] = kPercentScale;
            scale[1] = kLchChromaPctScale;
            is_ang[2] = true;
        } else if (is_oklab) {
            chs[0] = {"l", {src.c[0], src.missing[0]}};
            chs[1] = {"a", {src.c[1], src.missing[1]}};
            chs[2] = {"b", {src.c[2], src.missing[2]}};
            scale[0] = 1.0;
            scale[1] = scale[2] = kOklabAbPctScale;
        } else if (is_oklch) {
            chs[0] = {"l", {src.c[0], src.missing[0]}};
            chs[1] = {"c", {src.c[1], src.missing[1]}};
            chs[2] = {"h", {src.c[2], src.missing[2]}};
            scale[0] = 1.0;
            scale[1] = kOklabAbPctScale;
            is_ang[2] = true;
        } else {
            const bool is_xyz = (target_space == CssColorSpace::XyzD50 || target_space == CssColorSpace::XyzD65);
            chs[0] = {is_xyz ? "x" : "r", {src.c[0], src.missing[0]}};
            chs[1] = {is_xyz ? "y" : "g", {src.c[1], src.missing[1]}};
            chs[2] = {is_xyz ? "z" : "b", {src.c[2], src.missing[2]}};
        }

        out = CssColorValue{};
        out.space = target_space;
        out.is_legacy_srgb = false; /* CSS Color 5: RCS is never legacy */
        for (size_t k = 0U; k < 3U; ++k) {
            if (!parse_component_with_channels(
                    groups[gi + k], chs, calc_ctx, is_ang[k], true, scale[k], out.missing[k], out.c[k])) {
                return false;
            }
        }
        if (is_rgb) {
            for (size_t k = 0U; k < 3U; ++k) {
                if (!out.missing[k]) out.c[k] /= kRgbChannelMax;
            }
        } else if (is_hsl) {
            if (!out.missing[0]) out.c[0] = normalize_hue_deg(out.c[0]);
            if (!out.missing[1]) out.c[1] = std::max(0.0, out.c[1]);
        } else if (is_hwb) {
            if (!out.missing[0]) out.c[0] = normalize_hue_deg(out.c[0]);
        } else if (is_lab) {
            if (!out.missing[0]) out.c[0] = std::clamp(out.c[0], 0.0, kPercentScale);
        } else if (is_lch) {
            if (!out.missing[0]) out.c[0] = std::clamp(out.c[0], 0.0, kPercentScale);
            if (!out.missing[1]) out.c[1] = std::max(0.0, out.c[1]);
            if (!out.missing[2]) out.c[2] = normalize_hue_deg(out.c[2]);
        } else if (is_oklab) {
            if (!out.missing[0]) out.c[0] = clamp01(out.c[0]);
        } else if (is_oklch) {
            if (!out.missing[0]) out.c[0] = clamp01(out.c[0]);
            if (!out.missing[1]) out.c[1] = std::max(0.0, out.c[1]);
            if (!out.missing[2]) out.c[2] = normalize_hue_deg(out.c[2]);
        }
        if (groups.size() - gi == 5U) {
            if (!parse_component_with_channels(
                    groups[gi + 4U], chs, calc_ctx, false, true, 1.0, out.missing_alpha, out.alpha)) {
                return false;
            }
            if (!out.missing_alpha) out.alpha = clamp01(out.alpha);
        } else {
            out.alpha = src.alpha;
            out.missing_alpha = src.missing_alpha;
        }
        return true;
    }

    /* Non-relative syntax: check comma vs space syntax */
    bool has_comma = false;
    for (size_t i = s + 1U; i < e - 1U; ++i) {
        if (tokens[i].kind == TokenKind::Comma) { has_comma = true; break; }
    }

    /* Extract 3 channels + optional alpha */
    std::array<std::vector<Token>, 3> ch_toks;
    std::vector<Token> alpha_toks;
    bool has_alpha = false;

    if (is_color) {
        if (has_comma) return false;
        if (groups.size() != 4U && groups.size() != 6U) return false;
        if (groups.size() == 6U) {
            if (groups[4].size() != 1U || groups[4][0].kind != TokenKind::Delim ||
                groups[4][0].delim != '/') {
                return false;
            }
            alpha_toks = groups[5];
            has_alpha = true;
        }
        CssColorSpace sp = CssColorSpace::Srgb;
        if (groups[0].size() != 1U || groups[0][0].kind != TokenKind::Ident ||
            !parse_space_name(lower_ascii(groups[0][0].text), sp) ||
            sp == CssColorSpace::Lab || sp == CssColorSpace::Lch ||
            sp == CssColorSpace::Oklab || sp == CssColorSpace::Oklch ||
            sp == CssColorSpace::Hsl || sp == CssColorSpace::Hwb) {
            return false;
        }
        out = CssColorValue{};
        out.space = sp;
        out.is_legacy_srgb = false;
        for (size_t k = 0U; k < 3U; ++k) {
            if (!parse_component_num_or_pct(
                    groups[1U + k], calc_ctx, false, true, true, 1.0, out.missing[k], out.c[k], true)) {
                return false;
            }
        }
        if (has_alpha) {
            if (!parse_component_num_or_pct(
                    alpha_toks, calc_ctx, false, true, true, 1.0, out.missing_alpha, out.alpha)) {
                return false;
            }
            if (!out.missing_alpha) out.alpha = clamp01(out.alpha);
        }
        return true;
    }

    if (has_comma) {
        if (!is_rgb && !is_hsl) return false;
        bool closed = false;
        const auto cargs = split_comma_args(tokens, s, closed);
        if (!closed || (cargs.size() != 3U && cargs.size() != 4U)) return false;
        for (size_t k = 0U; k < 3U; ++k) {
            const auto sg = split_space_groups(cargs[k], 0U, cargs[k].size());
            if (sg.size() != 1U || is_none_group(sg[0])) return false; /* no 'none' in legacy comma syntax */
            ch_toks[k] = sg[0];
        }
        if (cargs.size() == 4U) {
            const auto ag = split_space_groups(cargs[3], 0U, cargs[3].size());
            if (ag.size() != 1U || is_none_group(ag[0])) return false;
            alpha_toks = ag[0];
            has_alpha = true;
        }
    } else {
        if (groups.size() != 3U && groups.size() != 5U) return false;
        for (size_t k = 0U; k < 3U; ++k) ch_toks[k] = groups[k];
        if (groups.size() == 5U) {
            if (groups[3].size() != 1U || groups[3][0].kind != TokenKind::Delim ||
                groups[3][0].delim != '/') {
                return false;
            }
            alpha_toks = groups[4];
            has_alpha = true;
        }
    }

    out = CssColorValue{};
    if (is_rgb) {
        out.space = CssColorSpace::Srgb;
        bool any_missing = false;
        bool saw_comma_pct = false;
        bool saw_comma_num = false;
        for (size_t k = 0U; k < 3U; ++k) {
            if (has_comma && ch_toks[k].size() == 1U) {
                if (ch_toks[k][0].kind == TokenKind::Percentage) saw_comma_pct = true;
                else if (ch_toks[k][0].kind == TokenKind::Number) saw_comma_num = true;
            }
            if (!parse_component_num_or_pct(
                    ch_toks[k], calc_ctx, false, true, true, kRgbChannelMax, out.missing[k], out.c[k])) {
                return false;
            }
            if (out.missing[k]) any_missing = true;
            else out.c[k] = clamp01(out.c[k] / kRgbChannelMax);
        }
        /* CSS Color 4 §5.1: legacy comma rgb()/rgba() cannot mix percentages and numbers. */
        if (has_comma && saw_comma_pct && saw_comma_num) return false;
        if (has_alpha) {
            if (!parse_component_num_or_pct(
                    alpha_toks, calc_ctx, false, true, true, 1.0, out.missing_alpha, out.alpha)) {
                return false;
            }
            if (out.missing_alpha) any_missing = true;
            else out.alpha = clamp01(out.alpha);
        }
        out.is_legacy_srgb = !any_missing;
        return true;
    }

    if (is_hsl) {
        out.space = CssColorSpace::Hsl;
        bool any_missing = false;
        if (!parse_component_num_or_pct(ch_toks[0], calc_ctx, true, false, true, kHueFullTurnDeg, out.missing[0], out.c[0])) {
            return false;
        }
        if (!out.missing[0]) out.c[0] = normalize_hue_deg(out.c[0]);
        else any_missing = true;
        for (size_t k = 1U; k < 3U; ++k) {
            if (!parse_component_num_or_pct(
                    ch_toks[k], calc_ctx, false, true, !has_comma, kPercentScale, out.missing[k], out.c[k])) {
                return false;
            }
            if (out.missing[k]) any_missing = true;
            /* CSS Color 4 §7: clamp negative saturation to 0%, leave lightness unclamped for wide gamut. */
            else if (k == 1U) out.c[k] = std::max(0.0, out.c[k]);
        }
        if (has_alpha) {
            if (!parse_component_num_or_pct(
                    alpha_toks, calc_ctx, false, true, true, 1.0, out.missing_alpha, out.alpha)) {
                return false;
            }
            if (out.missing_alpha) any_missing = true;
            else out.alpha = clamp01(out.alpha);
        }
        out.is_legacy_srgb = !any_missing;
        return true;
    }

    if (is_hwb) {
        out.space = CssColorSpace::Hwb;
        bool any_missing = false;
        if (!parse_component_num_or_pct(ch_toks[0], calc_ctx, true, false, true, kHueFullTurnDeg, out.missing[0], out.c[0])) {
            return false;
        }
        if (!out.missing[0]) out.c[0] = normalize_hue_deg(out.c[0]);
        else any_missing = true;
        for (size_t k = 1U; k < 3U; ++k) {
            if (!parse_component_num_or_pct(
                    ch_toks[k], calc_ctx, false, true, true, kPercentScale, out.missing[k], out.c[k])) {
                return false;
            }
            if (out.missing[k]) any_missing = true;
        }
        if (has_alpha) {
            if (!parse_component_num_or_pct(
                    alpha_toks, calc_ctx, false, true, true, 1.0, out.missing_alpha, out.alpha)) {
                return false;
            }
            if (out.missing_alpha) any_missing = true;
            else out.alpha = clamp01(out.alpha);
        }
        out.is_legacy_srgb = !any_missing;
        return true;
    }

    if (is_lab || is_lch) {
        out.space = is_lab ? CssColorSpace::Lab : CssColorSpace::Lch;
        out.is_legacy_srgb = false;
        if (!parse_component_num_or_pct(ch_toks[0], calc_ctx, false, true, true, kPercentScale, out.missing[0], out.c[0])) {
            return false;
        }
        if (!out.missing[0]) out.c[0] = std::clamp(out.c[0], 0.0, kPercentScale);
        if (is_lab) {
            for (size_t k = 1U; k < 3U; ++k) {
                if (!parse_component_num_or_pct(
                        ch_toks[k], calc_ctx, false, true, true, kLabAbPctScale, out.missing[k], out.c[k], true)) {
                    return false;
                }
            }
        } else {
            if (!parse_component_num_or_pct(
                    ch_toks[1], calc_ctx, false, true, true, kLchChromaPctScale, out.missing[1], out.c[1], true)) {
                return false;
            }
            if (!out.missing[1]) out.c[1] = std::max(0.0, out.c[1]);
            if (!parse_component_num_or_pct(
                    ch_toks[2], calc_ctx, true, false, true, kHueFullTurnDeg, out.missing[2], out.c[2])) {
                return false;
            }
            if (!out.missing[2]) out.c[2] = normalize_hue_deg(out.c[2]);
        }
        if (has_alpha) {
            if (!parse_component_num_or_pct(
                    alpha_toks, calc_ctx, false, true, true, 1.0, out.missing_alpha, out.alpha)) {
                return false;
            }
            if (!out.missing_alpha) out.alpha = clamp01(out.alpha);
        }
        return true;
    }

    if (is_oklab || is_oklch) {
        out.space = is_oklab ? CssColorSpace::Oklab : CssColorSpace::Oklch;
        out.is_legacy_srgb = false;
        if (!parse_component_num_or_pct(ch_toks[0], calc_ctx, false, true, true, 1.0, out.missing[0], out.c[0])) {
            return false;
        }
        if (!out.missing[0]) out.c[0] = clamp01(out.c[0]);
        if (is_oklab) {
            for (size_t k = 1U; k < 3U; ++k) {
                if (!parse_component_num_or_pct(
                        ch_toks[k], calc_ctx, false, true, true, kOklabAbPctScale, out.missing[k], out.c[k], true)) {
                    return false;
                }
            }
        } else {
            if (!parse_component_num_or_pct(
                    ch_toks[1], calc_ctx, false, true, true, kOklabAbPctScale, out.missing[1], out.c[1], true)) {
                return false;
            }
            if (!out.missing[1]) out.c[1] = std::max(0.0, out.c[1]);
            if (!parse_component_num_or_pct(
                    ch_toks[2], calc_ctx, true, false, true, kHueFullTurnDeg, out.missing[2], out.c[2])) {
                return false;
            }
            if (!out.missing[2]) out.c[2] = normalize_hue_deg(out.c[2]);
        }
        if (has_alpha) {
            if (!parse_component_num_or_pct(
                    alpha_toks, calc_ctx, false, true, true, 1.0, out.missing_alpha, out.alpha)) {
                return false;
            }
            if (!out.missing_alpha) out.alpha = clamp01(out.alpha);
        }
        return true;
    }

    return false;
}

bool format_specified_color_impl(const std::vector<Token>& tokens,
                                 uint32_t depth,
                                 std::string& out_canon,
                                 bool preserve_lossless = false) {
    (void)preserve_lossless;
    if (depth > kMaxColorRecursionDepth) return false;
    size_t s = 0U, e = tokens.size();
    while (s < e && tokens[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && (tokens[e - 1U].kind == TokenKind::Whitespace ||
                     tokens[e - 1U].kind == TokenKind::Eof)) {
        --e;
    }
    if (s >= e) return false;
    if (e - s == 1U) {
        const Token& tk = tokens[s];
        if (tk.kind == TokenKind::Ident) {
            const std::string lw = lower_ascii(tk.text);
            if (lw == "currentcolor") { out_canon = "currentcolor"; return true; }
            GravityCssColor c8{};
            if (resolve_css_system_color(lw, false, c8)) {
                out_canon = lw;
                return true;
            }
            if (!parse_color_with_scheme({tk}, GravityCssColor{0, 0, 0, 255}, false, c8)) return false;
            out_canon = lw;
            return true;
        }
        if (tk.kind == TokenKind::Hash) {
            GravityCssColor c8{};
            if (!parse_color_with_scheme({tk}, GravityCssColor{0, 0, 0, 255}, false, c8)) return false;
            out_canon = (c8.a == 255U)
                            ? ("rgb(" + std::to_string(c8.r) + ", " + std::to_string(c8.g) + ", " + std::to_string(c8.b) + ")")
                            : ("rgba(" + std::to_string(c8.r) + ", " + std::to_string(c8.g) + ", " + std::to_string(c8.b) + ", " +
                               fmt_color_num(static_cast<double>(c8.a) / kRgbChannelMax) + ")");
            return true;
        }
        return false;
    }
    if (tokens[s].kind != TokenKind::Function || tokens[e - 1U].kind != TokenKind::RightParen) {
        return false;
    }
    const std::string fn = lower_ascii(tokens[s].text);

    if (fn == "light-dark") {
        bool closed = false;
        const auto args = split_comma_args(tokens, s, closed);
        if (!closed || args.size() != 2U) return false;
        std::string c1s, c2s;
        if (!format_specified_color_impl(args[0], depth + 1U, c1s, false) ||
            !format_specified_color_impl(args[1], depth + 1U, c2s, false)) {
            return false;
        }
        out_canon = "light-dark(" + c1s + ", " + c2s + ")";
        return true;
    }

    if (fn == "color-layers") {
        /* CSS Color 6: color-layers( [<blend-mode>,]? <color># ) */
        static constexpr std::string_view kBlendModes[] = {
            "normal", "multiply", "screen", "overlay", "darken", "lighten",
            "color-dodge", "color-burn", "hard-light", "soft-light",
            "difference", "exclusion", "hue", "saturation", "color", "luminosity",
        };
        auto is_blend_mode = [](const std::vector<Token>& grp, std::string& out_bm) -> bool {
            if (grp.size() != 1U || grp[0].kind != TokenKind::Ident) return false;
            const std::string lw = lower_ascii(grp[0].text);
            for (const std::string_view bm : kBlendModes) {
                if (lw == bm) {
                    out_bm = lw;
                    return true;
                }
            }
            return false;
        };
        bool closed = false;
        const auto args = split_comma_args(tokens, s, closed);
        if (!closed || args.empty()) return false;
        size_t start_idx = 0U;
        std::string bm;
        if (is_blend_mode(args[0], bm)) {
            start_idx = 1U;
            if (args.size() < 2U) return false;
        }
        std::vector<std::string> parts;
        parts.reserve(args.size());
        if (!bm.empty() && bm != "normal") {
            parts.push_back(bm);
        }
        for (size_t i = start_idx; i < args.size(); ++i) {
            std::string cs;
            if (!format_specified_color_impl(args[i], depth + 1U, cs, true)) {
                return false;
            }
            parts.push_back(std::move(cs));
        }
        out_canon = "color-layers(";
        for (size_t i = 0U; i < parts.size(); ++i) {
            if (i > 0U) out_canon.append(", ");
            out_canon.append(parts[i]);
        }
        out_canon.push_back(')');
        return true;
    }

    if (fn == "contrast-color") {
        bool closed = false;
        const auto args = split_comma_args(tokens, s, closed);
        if (!closed || args.size() != 1U) return false;
        std::string inner_s;
        if (!format_specified_color_impl(args[0], depth + 1U, inner_s, false)) return false;
        out_canon = "contrast-color(" + inner_s + ")";
        return true;
    }

    if (fn == "alpha") {
        const auto agroups = split_space_groups(tokens, s + 1U, e - 1U);
        if (agroups.size() != 4U) return false;
        if (agroups[0].size() != 1U || agroups[0][0].kind != TokenKind::Ident ||
            lower_ascii(agroups[0][0].text) != "from") {
            return false;
        }
        if (agroups[2].size() != 1U || agroups[2][0].kind != TokenKind::Delim ||
            agroups[2][0].delim != '/') {
            return false;
        }
        std::string orig_s;
        if (!format_specified_color_impl(agroups[1], depth + 1U, orig_s, false)) return false;
        std::string alpha_s;
        const auto& ag = agroups[3];
        if (ag.size() == 1U && ag[0].kind == TokenKind::Ident) {
            const std::string lw = lower_ascii(ag[0].text);
            if (lw != "none" && lw != "alpha") return false;
            alpha_s = lw;
        } else if (ag.size() == 1U && ag[0].kind == TokenKind::Number) {
            alpha_s = fmt_color_num(ag[0].number_value);
        } else if (ag.size() == 1U && ag[0].kind == TokenKind::Percentage) {
            alpha_s = fmt_color_num(ag[0].number_value) + "%";
        } else if (!ag.empty() && ag[0].kind == TokenKind::Function) {
            const std::string afn = lower_ascii(ag[0].text);
            if (afn == "var" || afn == "sibling-index" || afn == "sibling-count") {
                alpha_s = serialize_token_slice(ag, 0U, ag.size());
            } else if (is_css_math_function_name(afn)) {
                /* Verify valid math expression with alpha channel keyword substituted. */
                std::array<std::pair<std::string_view, std::pair<double, bool>>, 4> chs{};
                chs[3] = {"alpha", {1.0, false}};
                bool ma = false;
                double av = 0.0;
                bool has_tree_or_var = false;
                for (const Token& tk : ag) {
                    if (tk.kind == TokenKind::Function) {
                        const std::string fnl = lower_ascii(tk.text);
                        if (fnl == "var" || fnl == "sibling-index" || fnl == "sibling-count") {
                            has_tree_or_var = true;
                            break;
                        }
                    }
                }
                if (!has_tree_or_var && !parse_component_with_channels(ag, chs, nullptr, false, true, 1.0, ma, av)) {
                    return false;
                }
                alpha_s = serialize_token_slice(ag, 0U, ag.size());
            } else {
                return false;
            }
        } else {
            return false;
        }
        out_canon = "alpha(from " + orig_s + " / " + alpha_s + ")";
        return true;
    }

    if (fn == "color-mix") {
        bool closed = false;
        const auto args = split_comma_args(tokens, s, closed);
        if (!closed || args.empty()) return false;
        CssColorSpace mix_sp = CssColorSpace::Oklab;
        CssHueMethod mix_hm = CssHueMethod::Shorter;
        std::string cim_canon;
        size_t first_color_arg = 0U;
        const auto first_words = split_space_groups(args[0], 0U, args[0].size());
        if (first_words.empty()) return false;
        if (first_words[0].size() == 1U && first_words[0][0].kind == TokenKind::Ident &&
            lower_ascii(first_words[0][0].text) == "in") {
            if (!parse_color_cim(first_words, mix_sp, mix_hm, cim_canon)) return false;
            first_color_arg = 1U;
        }
        if (first_color_arg >= args.size()) return false;
        /* CSS Color 5 §2.1: default `in oklab` is omitted when serializing specified value. */
        if (cim_canon == "in oklab") cim_canon.clear();

        auto fmt_mix_item = [&](const std::vector<Token>& item,
                                std::string& color_s,
                                std::string& pct_s,
                                bool& has_pct,
                                bool& is_lit_pct,
                                double& lit_pct) -> bool {
            has_pct = false;
            is_lit_pct = false;
            lit_pct = 0.0;
            const auto parts = split_space_groups(item, 0U, item.size());
            if (parts.empty() || parts.size() > 2U) return false;
            std::vector<Token> ctoks;
            for (const auto& pt : parts) {
                if (pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                    if (has_pct || pt[0].number_value < 0.0 || pt[0].number_value > kPercentScale) return false;
                    has_pct = true;
                    is_lit_pct = true;
                    lit_pct = pt[0].number_value;
                    pct_s = fmt_color_num(lit_pct) + "%";
                } else if (!pt.empty() && pt[0].kind == TokenKind::Function &&
                           is_css_math_function_name(lower_ascii(pt[0].text))) {
                    if (has_pct) return false;
                    has_pct = true;
                    std::string mc;
                    if (canonicalize_css_math_value(pt, CalcValueDomain::Percentage, true, true, mc)) {
                        pct_s = std::move(mc);
                    } else {
                        pct_s = serialize_token_slice(pt, 0U, pt.size());
                    }
                } else {
                    if (!ctoks.empty()) return false;
                    ctoks = pt;
                }
            }
            return !ctoks.empty() && format_specified_color_impl(ctoks, depth + 1U, color_s, false);
        };

        struct MixFmtItem {
            std::string color_s;
            std::string pct_s;
            bool has_pct = false;
            bool is_lit_pct = false;
            double lit_pct = 0.0;
        };
        std::vector<MixFmtItem> items;
        items.reserve(args.size() - first_color_arg);
        bool any_calc_pct = false;
        size_t num_omitted = 0U;
        double sum_lit = 0.0;
        for (size_t ai = first_color_arg; ai < args.size(); ++ai) {
            MixFmtItem it{};
            if (!fmt_mix_item(args[ai], it.color_s, it.pct_s, it.has_pct, it.is_lit_pct, it.lit_pct)) {
                return false;
            }
            if (!it.has_pct) ++num_omitted;
            else if (it.is_lit_pct) sum_lit += it.lit_pct;
            else any_calc_pct = true;
            items.push_back(std::move(it));
        }

        const size_t n = items.size();
        if (!any_calc_pct && num_omitted > 0U && num_omitted < n) {
            const double rem = std::max(0.0, kPercentScale - sum_lit);
            const double each = rem / static_cast<double>(num_omitted);
            for (auto& it : items) {
                if (!it.has_pct) {
                    it.has_pct = true;
                    it.is_lit_pct = true;
                    it.lit_pct = each;
                    it.pct_s = fmt_color_num(each) + "%";
                }
            }
        }
        /* CSS Color 5 §2.1: equal literal percentages >= 100% / N are omitted. */
        if (!any_calc_pct && n >= 1U) {
            bool all_lit = true;
            for (const auto& it : items) {
                if (!it.is_lit_pct) { all_lit = false; break; }
            }
            if (all_lit) {
                const double p0 = items[0].lit_pct;
                const double min_eq = kPercentScale / static_cast<double>(n);
                bool all_eq_ge = (p0 + kRoundSnapEps >= min_eq);
                for (size_t i = 1U; i < n && all_eq_ge; ++i) {
                    if (std::fabs(items[i].lit_pct - p0) > kRoundSnapEps) all_eq_ge = false;
                }
                if (all_eq_ge) {
                    for (auto& it : items) it.pct_s.clear();
                }
            }
        }

        out_canon = "color-mix(";
        if (!cim_canon.empty()) {
            out_canon.append(cim_canon);
            out_canon.append(", ");
        }
        for (size_t i = 0U; i < n; ++i) {
            if (i > 0U) out_canon.append(", ");
            out_canon.append(items[i].color_s);
            if (!items[i].pct_s.empty()) {
                out_canon.push_back(' ');
                out_canon.append(items[i].pct_s);
            }
        }
        out_canon.push_back(')');
        return true;
    }

    /* Validate semantically first via full parser */
    CssColorValue parsed{};
    if (!parse_color_value_impl(tokens, CssColorValue{}, false, parsed, nullptr, depth, nullptr)) {
        return false;
    }

    /* Legacy rgb()/rgba()/hsl()/hsla() non-relative without missing -> rgb/rgba */
    const auto groups = split_space_groups(tokens, s + 1U, e - 1U);
    const bool is_rcs = (!groups.empty() && groups[0].size() == 1U &&
                         groups[0][0].kind == TokenKind::Ident &&
                         lower_ascii(groups[0][0].text) == "from");

    if (is_rcs) {
        const std::string out_fn = (fn == "rgba") ? "rgb" : ((fn == "hsla") ? "hsl" : fn);
        std::string orig_canon;
        if (!format_specified_color_impl(groups[1], depth + 1U, orig_canon, false)) {
            orig_canon = serialize_token_slice(groups[1], 0U, groups[1].size());
        }
        out_canon = out_fn + "(from " + orig_canon;
        for (size_t gi = 2U; gi < groups.size(); ++gi) {
            out_canon.push_back(' ');
            if (groups[gi].size() == 1U && groups[gi][0].kind == TokenKind::Number) {
                out_canon.append(fmt_color_num(groups[gi][0].number_value));
            } else {
                out_canon.append(serialize_token_slice(groups[gi], 0U, groups[gi].size()));
            }
        }
        out_canon.push_back(')');
        return true;
    }

    if (parsed.is_legacy_srgb && (fn == "rgb" || fn == "rgba" || fn == "hsl" || fn == "hsla" || fn == "hwb")) {
        /* CSS Values 4 §10.10.2: do not fold calc() containing font/container-relative units at parse time. */
        bool has_rel_unit_math = false;
        for (size_t k = s + 1U; k < e; ++k) {
            if (tokens[k].kind == TokenKind::Dimension) {
                const std::string ul = lower_ascii(tokens[k].unit);
                if (ul == "em" || ul == "rem" || ul == "ex" || ul == "rex" ||
                    ul == "ch" || ul == "rch" || ul == "ic" || ul == "ric" ||
                    ul == "cap" || ul == "rcap" || ul == "lh" || ul == "rlh" ||
                    ul == "px" || ul == "vw" || ul == "vh" || ul == "cqw" || ul == "cqh") {
                    has_rel_unit_math = true;
                    break;
                }
            }
        }
        if (has_rel_unit_math) {
            out_canon = serialize_token_slice(tokens, s, e);
            return true;
        }
        const GravityCssColor c8 = css_color_to_u8(parsed);
        out_canon = (c8.a == 255U)
                        ? ("rgb(" + std::to_string(c8.r) + ", " + std::to_string(c8.g) + ", " + std::to_string(c8.b) + ")")
                        : ("rgba(" + std::to_string(c8.r) + ", " + std::to_string(c8.g) + ", " + std::to_string(c8.b) + ", " +
                           fmt_color_num(parsed.alpha) + ")");
        return true;
    }

    /* CSS Values 4 §10.10.2 & CSS Color 4 §13: preserve calc(...) wrappers and skip range clamping
       for specified-value serialization of color(), lab(), oklab(), lch(), and oklch(). */
    const bool is_modern_fn = (fn == "color" || fn == "lab" || fn == "oklab" || fn == "lch" || fn == "oklch");
    if (is_modern_fn) {
        bool any_math_fn = false;
        for (size_t gi = 0U; gi < groups.size(); ++gi) {
            if (!groups[gi].empty() && groups[gi][0].kind == TokenKind::Function &&
                is_css_math_function_name(lower_ascii(groups[gi][0].text))) {
                any_math_fn = true;
                break;
            }
        }
        if (any_math_fn) {
            auto fmt_spec_ch = [](const std::vector<Token>& g,
                                  bool is_angle,
                                  bool is_alpha,
                                  bool has_min,
                                  double min_val,
                                  bool has_max,
                                  double max_val,
                                  double pct_scale,
                                  bool& out_omit_alpha) -> std::string {
                out_omit_alpha = false;
                if (is_none_group(g)) return "none";
                if (!g.empty() && g[0].kind == TokenKind::Function &&
                    is_css_math_function_name(lower_ascii(g[0].text))) {
                    GravityCssCalcContext ctx{};
                    ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
                    ctx.font_px = ctx.root_font_px;
                    ctx.percentage_basis_px = -1.0F;
                    /* Check for font-relative/container units that cannot simplify eagerly. */
                    bool has_rel_unit = false;
                    for (const Token& tk : g) {
                        if (tk.kind == TokenKind::Dimension) {
                            const std::string ul = lower_ascii(tk.unit);
                            if (ul == "em" || ul == "rem" || ul == "ex" || ul == "rex" ||
                                ul == "ch" || ul == "rch" || ul == "ic" || ul == "ric" ||
                                ul == "cap" || ul == "rcap" || ul == "lh" || ul == "rlh" ||
                                ul == "px" || ul == "vw" || ul == "vh" || ul == "cqw" || ul == "cqh") {
                                has_rel_unit = true;
                                break;
                            }
                        }
                    }
                    if (!has_rel_unit) {
                        if (is_angle) {
                            double deg = 0.0;
                            if (evaluate_angle_calc_deg(g, 0U, g.size(), ctx, deg)) {
                                if (std::isnan(deg)) return "calc(NaN)";
                                if (std::isinf(deg)) return deg < 0.0 ? "calc(-infinity)" : "calc(infinity)";
                                return "calc(" + fmt_color_num(deg) + "deg)";
                            }
                            bool is_pct_a = false;
                            double mva = 0.0;
                            if (evaluate_scalar_or_pct_calc_ex(g, 0U, g.size(), ctx, true, false, is_pct_a, mva) && !is_pct_a) {
                                if (std::isnan(mva)) return "calc(NaN)";
                                if (std::isinf(mva)) return mva < 0.0 ? "calc(-infinity)" : "calc(infinity)";
                                return "calc(" + fmt_color_num(mva) + ")";
                            }
                        } else {
                            bool is_pct = false;
                            double mv = 0.0;
                            if (evaluate_scalar_or_pct_calc_ex(g, 0U, g.size(), ctx, true, true, is_pct, mv)) {
                                if (std::isnan(mv)) return "calc(NaN)";
                                if (std::isinf(mv)) return mv < 0.0 ? "calc(-infinity)" : "calc(infinity)";
                                return is_pct ? ("calc(" + fmt_color_num(mv) + "%)")
                                              : ("calc(" + fmt_color_num(mv) + ")");
                            }
                        }
                    }
                    return serialize_token_slice(g, 0U, g.size());
                }
                if (g.size() == 1U) {
                    const Token& tk = g[0];
                    if (is_angle) {
                        double deg = 0.0;
                        if (parse_angle_token_deg(tk, deg)) {
                            const double norm_deg = std::fmod(std::fmod(deg, kHueFullTurnDeg) + kHueFullTurnDeg, kHueFullTurnDeg);
                            return fmt_color_num(std::fabs(norm_deg) < kRoundSnapEps ? 0.0 : norm_deg);
                        }
                    }
                    if (tk.kind == TokenKind::Percentage || tk.kind == TokenKind::Number) {
                        double v = (tk.kind == TokenKind::Percentage)
                                       ? ((tk.number_value / kPercentScale) * pct_scale)
                                       : tk.number_value;
                        if (is_alpha) {
                            v = std::max(0.0, std::min(1.0, v));
                            if (std::fabs(v - 1.0) < kRoundSnapEps) { out_omit_alpha = true; return ""; }
                            return fmt_color_num(v);
                        }
                        if (has_min && v < min_val) v = min_val;
                        if (has_max && v > max_val) v = max_val;
                        return fmt_color_num(v);
                    }
                }
                return serialize_token_slice(g, 0U, g.size());
            };
            const size_t ch_start = (fn == "color") ? 1U : 0U;
            std::string prefix = fn + "(";
            if (fn == "color" && !groups.empty() && groups[0].size() == 1U) {
                std::string sp = lower_ascii(groups[0][0].text);
                if (sp == "xyz") sp = "xyz-d65";
                prefix += sp + " ";
            }
            if (groups.size() >= ch_start + 3U) {
                bool dummy_omit = false;
                const bool is_col_fn = (fn == "color");
                const bool is_polar = (fn == "lch" || fn == "oklch");
                const double l_scale = (fn == "lab" || fn == "lch") ? kPercentScale : ((fn == "oklab" || fn == "oklch") ? 1.0 : kPercentScale);
                const double c0_scale = is_col_fn ? 1.0 : l_scale;
                const double ab_scale = is_col_fn ? 1.0
                                                  : ((fn == "oklab" || fn == "oklch") ? kOklabAbPctScale
                                                     : (fn == "lch" ? kLchChromaPctScale : kLabAbPctScale));
                const std::string c0s = fmt_spec_ch(groups[ch_start], false, false,
                                                    !is_col_fn, 0.0, !is_col_fn, l_scale, c0_scale, dummy_omit);
                const std::string c1s = fmt_spec_ch(groups[ch_start + 1U], false, false,
                                                    is_polar, 0.0, false, 0.0, ab_scale, dummy_omit);
                const std::string c2s = fmt_spec_ch(groups[ch_start + 2U], is_polar, false,
                                                    false, 0.0, false, 0.0,
                                                    is_col_fn ? 1.0 : ((fn == "oklab") ? kOklabAbPctScale : kLabAbPctScale),
                                                    dummy_omit);
                std::string res = prefix + c0s + " " + c1s + " " + c2s;
                if (groups.size() >= ch_start + 5U && groups[ch_start + 3U].size() == 1U &&
                    groups[ch_start + 3U][0].kind == TokenKind::Delim && groups[ch_start + 3U][0].delim == '/') {
                    bool omit_a = false;
                    const std::string as = fmt_spec_ch(groups[ch_start + 4U], false, true, false, 0.0, false, 0.0, 1.0, omit_a);
                    if (!omit_a && !as.empty()) {
                        res += " / " + as;
                    }
                }
                res.push_back(')');
                out_canon = std::move(res);
                return true;
            }
        }
    }

    /* Non-legacy specified serialization: canonical numbers, omit / 1 */
    out_canon = serialize_computed_css_color(parsed);
    return true;
}

std::string_view canonicalize_system_color_name(std::string_view lower_name) noexcept {
    /* CSS Color 4 §7.1: Active system colors */
    static constexpr std::array<std::string_view, 19> kSystemColors = {{
        "canvas", "canvastext", "linktext", "visitedtext", "activetext",
        "buttonface", "buttontext", "buttonborder", "field", "fieldtext",
        "highlight", "highlighttext", "selecteditem", "selecteditemtext",
        "mark", "marktext", "graytext", "accentcolor", "accentcolortext",
    }};
    for (const std::string_view sc : kSystemColors) {
        if (lower_name == sc) return sc;
    }
    /* CSS Color 4 §7.2: Deprecated system colors mapped to canonical §7.1 equivalents */
    struct DeprecatedMap {
        std::string_view deprecated;
        std::string_view canonical;
    };
    static constexpr std::array<DeprecatedMap, 23> kDeprecatedSystemColors = {{
        {"activeborder", "buttonborder"},
        {"activecaption", "canvas"},
        {"appworkspace", "canvas"},
        {"background", "canvas"},
        {"buttonhighlight", "buttonface"},
        {"buttonshadow", "buttonface"},
        {"captiontext", "canvastext"},
        {"inactiveborder", "buttonborder"},
        {"inactivecaption", "canvas"},
        {"inactivecaptiontext", "graytext"},
        {"infobackground", "canvas"},
        {"infotext", "canvastext"},
        {"menu", "canvas"},
        {"menutext", "canvastext"},
        {"scrollbar", "canvas"},
        {"threeddarkshadow", "buttonborder"},
        {"threedface", "buttonface"},
        {"threedhighlight", "buttonborder"},
        {"threedlightshadow", "buttonborder"},
        {"threedshadow", "buttonborder"},
        {"window", "canvas"},
        {"windowframe", "buttonborder"},
        {"windowtext", "canvastext"},
    }};
    for (const auto& entry : kDeprecatedSystemColors) {
        if (lower_name == entry.deprecated) return entry.canonical;
    }
    return {};
}

} // namespace

bool resolve_css_system_color(std::string_view lower_name,
                              bool prefers_dark,
                              GravityCssColor& out_color) noexcept {
    const std::string_view canonical = canonicalize_system_color_name(lower_name);
    if (canonical.empty()) return false;
    constexpr uint8_t kOpaque = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
    constexpr uint8_t kLinkLightB = 238U;
    constexpr uint8_t kLinkDarkRg = 158U;
    constexpr uint8_t kVisitedLightR = 85U;
    constexpr uint8_t kVisitedLightG = 26U;
    constexpr uint8_t kVisitedLightB = 139U;
    constexpr uint8_t kVisitedDarkR = 208U;
    constexpr uint8_t kVisitedDarkG = 173U;
    constexpr uint8_t kVisitedDarkB = 240U;
    constexpr uint8_t kActiveLightR = 238U;
    constexpr uint8_t kActiveDarkGb = 102U;
    if (canonical == "linktext") {
        out_color = prefers_dark ? GravityCssColor{kLinkDarkRg, kLinkDarkRg, kOpaque, kOpaque}
                                 : GravityCssColor{0U, 0U, kLinkLightB, kOpaque};
    } else if (canonical == "visitedtext") {
        out_color = prefers_dark ? GravityCssColor{kVisitedDarkR, kVisitedDarkG, kVisitedDarkB, kOpaque}
                                 : GravityCssColor{kVisitedLightR, kVisitedLightG, kVisitedLightB, kOpaque};
    } else if (canonical == "activetext") {
        out_color = prefers_dark ? GravityCssColor{kOpaque, kActiveDarkGb, kActiveDarkGb, kOpaque}
                                 : GravityCssColor{kActiveLightR, 0U, 0U, kOpaque};
    } else if (canonical == "mark") {
        out_color = GravityCssColor{kOpaque, kOpaque, 0U, kOpaque};
    } else if (canonical == "marktext") {
        out_color = GravityCssColor{0U, 0U, 0U, kOpaque};
    } else if (canonical == "canvas" || canonical == "buttonface" || canonical == "field") {
        const uint8_t v = prefers_dark ? 0U : kOpaque;
        out_color = GravityCssColor{v, v, v, kOpaque};
    } else {
        const uint8_t v = prefers_dark ? kOpaque : 0U;
        out_color = GravityCssColor{v, v, v, kOpaque};
    }
    return true;
}

bool parse_css_color_value(const std::vector<Token>& tokens,
                           const CssColorValue& current_color,
                           bool prefers_dark,
                           CssColorValue& out,
                           const GravityCssCalcContext* calc_ctx,
                           bool* out_is_currentcolor) {
    return parse_color_value_impl(
        tokens, current_color, prefers_dark, out, calc_ctx, 0U, out_is_currentcolor);
}

CssColorValue convert_css_color(const CssColorValue& src,
                                CssColorSpace dst,
                                bool for_interpolation) {
    if (src.space == dst) {
        /* CSS Color 4 §4.4 & §12.2: no conversion occurs when spaces match; keep powerless components. */
        return src;
    }
    CssColorValue norm = src;
    if (for_interpolation) mark_powerless_missing(norm);

    /* Also detect powerless hue when source is achromatic converting to another space (CSS Color 4 §4.4). */
    const bool src_is_achromatic_lab =
        ((norm.space == CssColorSpace::Lab || norm.space == CssColorSpace::Oklab) &&
         norm.missing[1] && norm.missing[2]);
    const bool src_is_achromatic_lch =
        (norm.space == CssColorSpace::Lch && (norm.missing[1] || norm.c[1] <= kLchPowerlessChromaEps));
    const bool src_is_achromatic_oklch =
        (norm.space == CssColorSpace::Oklch && (norm.missing[1] || norm.c[1] <= kOklchPowerlessChromaEps));
    const bool src_is_achromatic_hsl =
        (norm.space == CssColorSpace::Hsl && (norm.missing[1] || norm.c[1] <= kHslPowerlessSatEps));
    const bool src_is_achromatic_hwb =
        (norm.space == CssColorSpace::Hwb && !norm.missing[1] && !norm.missing[2] &&
         (norm.c[1] + norm.c[2]) >= kHwbPowerlessSumEps);
    if (src_is_achromatic_hsl || src_is_achromatic_hwb) {
        norm.missing[0] = true;
    }
    if (src_is_achromatic_lch || src_is_achromatic_oklch) {
        norm.missing[2] = true;
    }
    const bool src_hwb_both_wb_missing =
        (norm.space == CssColorSpace::Hwb && norm.missing[1] && norm.missing[2]);
    const bool src_hsl_both_sl_missing =
        (norm.space == CssColorSpace::Hsl && norm.missing[1] && norm.missing[2]);
    const bool src_lab_all_missing =
        ((norm.space == CssColorSpace::Lab || norm.space == CssColorSpace::Oklab) &&
         norm.missing[0] && norm.missing[1] && norm.missing[2]);
    const bool src_lch_lc_missing =
        ((norm.space == CssColorSpace::Lch || norm.space == CssColorSpace::Oklch) &&
         norm.missing[0] && norm.missing[1]);
    const bool src_is_rgb =
        (norm.space == CssColorSpace::Srgb || norm.space == CssColorSpace::SrgbLinear ||
         norm.space == CssColorSpace::DisplayP3 || norm.space == CssColorSpace::DisplayP3Linear ||
         norm.space == CssColorSpace::A98Rgb || norm.space == CssColorSpace::ProphotoRgb ||
         norm.space == CssColorSpace::Rec2020);
    const bool src_rgb_all_missing =
        (src_is_rgb && norm.missing[0] && norm.missing[1] && norm.missing[2]);
    std::array<double, 3> c_in{
        norm.missing[0] ? 0.0 : norm.c[0],
        norm.missing[1] ? 0.0 : norm.c[1],
        norm.missing[2] ? 0.0 : norm.c[2]
    };
    /* CSS Color 4 §4.4: near-achromatic powerless thresholds clamp chroma/saturation to exact 0. */
    if (src_is_achromatic_hsl || src_is_achromatic_lch || src_is_achromatic_oklch) {
        c_in[1] = 0.0;
    }
    /* Direct sRGB <-> HSL <-> HWB fast paths avoid XYZ matrix round-trip noise on grays/whites. */
    std::array<double, 3> c_out{};
    if (norm.space == CssColorSpace::Srgb && dst == CssColorSpace::Hsl) {
        c_out = srgb_to_hsl(c_in);
    } else if (norm.space == CssColorSpace::Hsl && dst == CssColorSpace::Srgb) {
        c_out = hsl_to_srgb(c_in);
    } else if (norm.space == CssColorSpace::Srgb && dst == CssColorSpace::Hwb) {
        c_out = srgb_to_hwb(c_in);
    } else if (norm.space == CssColorSpace::Hwb && dst == CssColorSpace::Srgb) {
        c_out = hwb_to_srgb(c_in);
    } else if (norm.space == CssColorSpace::Hsl && dst == CssColorSpace::Hwb) {
        c_out = srgb_to_hwb(hsl_to_srgb(c_in));
    } else if (norm.space == CssColorSpace::Hwb && dst == CssColorSpace::Hsl) {
        if (src_is_achromatic_hwb) {
            const double wsum = c_in[1] + c_in[2];
            const double gray = (wsum > 0.0) ? (c_in[1] / wsum) : 0.0;
            c_out = {0.0, 0.0, gray * kPercentScale};
        } else {
            c_out = srgb_to_hsl(hwb_to_srgb(c_in));
        }
    } else {
        const auto xyz = to_xyz_d65(norm.space, c_in);
        c_out = from_xyz_d65(dst, xyz);
        /* Avoid Bradford matrix round-off noise producing tiny non-zero saturation on achromatic sources. */
        if (dst == CssColorSpace::Hsl &&
            (src_is_achromatic_hsl || src_is_achromatic_lch || src_is_achromatic_oklch || src_is_achromatic_lab)) {
            c_out[1] = 0.0;
        }
    }

    CssColorValue res{};
    res.space = dst;
    res.c = c_out;
    res.alpha = norm.alpha;
    res.missing_alpha = norm.missing_alpha;
    res.is_legacy_srgb = false;

    /* Carry forward analogous missing components (CSS Color 4 §4.5). */
    for (size_t di = 0U; di < 3U; ++di) {
        const AnalogCat dcat = analog_category(dst, di);
        if (dcat == AnalogCat::None) continue;
        for (size_t si = 0U; si < 3U; ++si) {
            if (norm.missing[si] && analog_category(norm.space, si) == dcat) {
                res.missing[di] = true;
                res.c[di] = 0.0;
                break;
            }
        }
    }
    if (src_is_achromatic_lab && is_polar_space(dst)) {
        const int hi = hue_index(dst);
        if (hi >= 0) {
            res.missing[static_cast<size_t>(hi)] = true;
            res.c[static_cast<size_t>(hi)] = 0.0;
        }
        if (dst == CssColorSpace::Hsl) {
            res.missing[1] = true;
            res.c[1] = 0.0;
        }
    }
    if (src_rgb_all_missing || (src_lab_all_missing && dst == CssColorSpace::Hsl)) {
        res.missing = {true, true, true};
        res.c = {0.0, 0.0, 0.0};
    }
    if (dst == CssColorSpace::Hsl && (src_hwb_both_wb_missing || src_lch_lc_missing)) {
        /* Preserve analogous hue channel (e.g., hwb(180 none none) -> hsl(180 none none)). */
        res.missing[1] = true;
        res.missing[2] = true;
        res.c[1] = 0.0;
        res.c[2] = 0.0;
    }
    if (dst == CssColorSpace::Hwb &&
        (src_hsl_both_sl_missing || src_lab_all_missing || src_lch_lc_missing)) {
        res.missing[1] = true;
        res.missing[2] = true;
        res.c[1] = 0.0;
        res.c[2] = 0.0;
    }
    /* Powerless components in target space become missing for interpolation / cross-space RCS */
    if (for_interpolation ||
        (norm.space == CssColorSpace::Hsl && dst == CssColorSpace::Hwb && !res.missing[1] && !res.missing[2] &&
         (res.c[1] + res.c[2]) >= kHwbPowerlessSumEps)) {
        mark_powerless_missing(res);
    }
    return res;
}

GravityCssColor css_color_to_u8(const CssColorValue& c) noexcept {
    const uint8_t a8 = c.missing_alpha ? uint8_t{0} : to_u8(c.alpha);
    constexpr uint8_t kMaxCh = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);

    /* CSS Color 4 §9.1 / §9.2: Lab/LCH and OKLab/OKLCH lightness boundaries map directly to black/white. */
    if ((c.space == CssColorSpace::Lab || c.space == CssColorSpace::Lch) && !c.missing[0]) {
        if (!std::isfinite(c.c[0]) || c.c[0] <= 0.0) {
            return GravityCssColor{0U, 0U, 0U, a8};
        }
        if (c.c[0] >= kLabLightnessMax) {
            return GravityCssColor{kMaxCh, kMaxCh, kMaxCh, a8};
        }
    }
    if ((c.space == CssColorSpace::Oklab || c.space == CssColorSpace::Oklch) && !c.missing[0]) {
        if (!std::isfinite(c.c[0]) ||
            c.c[0] <= GRAVITY_CSS_COLOR_OKLAB_L_MIN + GRAVITY_CSS_COLOR_GAMUT_EPSILON) {
            return GravityCssColor{0U, 0U, 0U, a8};
        }
        if (c.c[0] >= GRAVITY_CSS_COLOR_OKLAB_L_MAX - GRAVITY_CSS_COLOR_GAMUT_EPSILON) {
            return GravityCssColor{kMaxCh, kMaxCh, kMaxCh, a8};
        }
    }

    const CssColorValue srgb = (c.space == CssColorSpace::Srgb)
                                   ? c
                                   : convert_css_color(c, CssColorSpace::Srgb, false);
    const double r = srgb.missing[0] ? 0.0 : srgb.c[0];
    const double g = srgb.missing[1] ? 0.0 : srgb.c[1];
    const double b = srgb.missing[2] ? 0.0 : srgb.c[2];

    /* Fast path: color is already within the sRGB [0, 1] gamut. */
    if (std::isfinite(r) && std::isfinite(g) && std::isfinite(b) &&
        r >= 0.0 && r <= 1.0 && g >= 0.0 && g <= 1.0 && b >= 0.0 && b <= 1.0) {
        return GravityCssColor{to_u8(r), to_u8(g), to_u8(b), a8};
    }

    /* CSS Color 4 §13.2: Binary-search chroma reduction in OKLCH to map wide-gamut colors into sRGB. */
    const CssColorValue oklch_val = (c.space == CssColorSpace::Oklch)
                                        ? c
                                        : convert_css_color(c, CssColorSpace::Oklch, false);
    const double L = oklch_val.missing[0] ? 0.0 : oklch_val.c[0];
    const double C = oklch_val.missing[1] ? 0.0 : std::max(0.0, oklch_val.c[1]);
    const double H = oklch_val.missing[2] ? 0.0 : oklch_val.c[2];
    if (!std::isfinite(L) || L <= GRAVITY_CSS_COLOR_OKLAB_L_MIN + GRAVITY_CSS_COLOR_GAMUT_EPSILON) {
        return GravityCssColor{0U, 0U, 0U, a8};
    }
    if (L >= GRAVITY_CSS_COLOR_OKLAB_L_MAX - GRAVITY_CSS_COLOR_GAMUT_EPSILON) {
        return GravityCssColor{kMaxCh, kMaxCh, kMaxCh, a8};
    }

    auto oklch_to_srgb_arr = [](double l_v, double c_v, double h_v) noexcept -> std::array<double, 3> {
        const auto xyz = oklab_to_xyz_d65(lch_to_lab({l_v, c_v, h_v}));
        const auto lin = mul_mat3(kXyzD65ToLinSrgb, xyz);
        return {lin_to_srgb(lin[0]), lin_to_srgb(lin[1]), lin_to_srgb(lin[2])};
    };
    auto srgb_in_gamut = [](const std::array<double, 3>& rgb) noexcept -> bool {
        return rgb[0] >= 0.0 && rgb[0] <= 1.0 &&
               rgb[1] >= 0.0 && rgb[1] <= 1.0 &&
               rgb[2] >= 0.0 && rgb[2] <= 1.0;
    };
    auto clip_srgb = [](const std::array<double, 3>& rgb) noexcept -> std::array<double, 3> {
        return {clamp01(rgb[0]), clamp01(rgb[1]), clamp01(rgb[2])};
    };
    auto srgb_to_oklab_arr = [](const std::array<double, 3>& rgb) noexcept -> std::array<double, 3> {
        const auto xyz = mul_mat3(kLinSrgbToXyzD65,
                                  {srgb_to_lin(rgb[0]), srgb_to_lin(rgb[1]), srgb_to_lin(rgb[2])});
        return xyz_d65_to_oklab(xyz);
    };
    auto delta_e_ok = [](const std::array<double, 3>& p, const std::array<double, 3>& q) noexcept -> double {
        const double dl = p[0] - q[0];
        const double da = p[1] - q[1];
        const double db = p[2] - q[2];
        return std::sqrt(dl * dl + da * da + db * db);
    };

    const std::array<double, 3> origin_oklab = lch_to_lab({L, C, H});
    const std::array<double, 3> direct_clip = clip_srgb({r, g, b});
    if (delta_e_ok(srgb_to_oklab_arr(direct_clip), origin_oklab) < GRAVITY_CSS_COLOR_GAMUT_JND) {
        return GravityCssColor{to_u8(direct_clip[0]), to_u8(direct_clip[1]), to_u8(direct_clip[2]), a8};
    }

    double lo = 0.0;
    double hi = C;
    bool min_in_gamut = true;
    std::array<double, 3> best = direct_clip;
    for (int iter = 0; iter < GRAVITY_CSS_COLOR_GAMUT_MAX_ITER &&
                       (hi - lo) > GRAVITY_CSS_COLOR_GAMUT_EPSILON; ++iter) {
        const double mid = 0.5 * (lo + hi);
        const std::array<double, 3> cur_srgb = oklch_to_srgb_arr(L, mid, H);
        if (min_in_gamut && srgb_in_gamut(cur_srgb)) {
            lo = mid;
            best = cur_srgb;
            continue;
        }
        const std::array<double, 3> clipped = clip_srgb(cur_srgb);
        const std::array<double, 3> cur_oklab = lch_to_lab({L, mid, H});
        const double dist = delta_e_ok(srgb_to_oklab_arr(clipped), cur_oklab);
        if (dist < GRAVITY_CSS_COLOR_GAMUT_JND) {
            best = clipped;
            if ((GRAVITY_CSS_COLOR_GAMUT_JND - dist) < GRAVITY_CSS_COLOR_GAMUT_EPSILON) {
                break;
            }
            min_in_gamut = false;
            lo = mid;
        } else {
            hi = mid;
        }
    }
    if (min_in_gamut) {
        best = clip_srgb(oklch_to_srgb_arr(L, lo, H));
    }
    return GravityCssColor{to_u8(best[0]), to_u8(best[1]), to_u8(best[2]), a8};
}

CssColorValue css_color_from_u8(GravityCssColor c) noexcept {
    CssColorValue v{};
    v.space = CssColorSpace::Srgb;
    v.c = {
        static_cast<double>(c.r) / kRgbChannelMax,
        static_cast<double>(c.g) / kRgbChannelMax,
        static_cast<double>(c.b) / kRgbChannelMax
    };
    v.alpha = static_cast<double>(c.a) / kRgbChannelMax;
    v.is_legacy_srgb = true;
    return v;
}

std::string serialize_computed_css_color(const CssColorValue& c) {
    auto fmt_ch = [](double v, bool is_miss, const char* suffix = "") -> std::string {
        if (is_miss) return "none";
        if (std::isinf(v)) return (v < 0.0) ? "calc(-infinity)" : "calc(infinity)";
        return fmt_color_num(v) + suffix;
    };
    auto append_alpha = [&](std::string& dst) {
        if (c.missing_alpha) {
            dst.append(" / none");
        } else if (c.alpha < 1.0 - kAlphaOmitEps) {
            dst.append(" / ");
            dst.append(fmt_color_num(c.alpha));
        }
    };

    if (c.is_legacy_srgb && !c.has_missing_channel()) {
        const GravityCssColor c8 = css_color_to_u8(c);
        if (c8.a == 255U) {
            return "rgb(" + std::to_string(c8.r) + ", " + std::to_string(c8.g) + ", " +
                   std::to_string(c8.b) + ")";
        }
        return "rgba(" + std::to_string(c8.r) + ", " + std::to_string(c8.g) + ", " +
               std::to_string(c8.b) + ", " + fmt_color_num(c.alpha) + ")";
    }

    std::string out;
    if (c.space == CssColorSpace::Hsl && c.has_missing_channel()) {
        out = "hsl(" + fmt_ch(c.c[0], c.missing[0]) + " " +
              fmt_ch(c.c[1], c.missing[1], "%") + " " +
              fmt_ch(c.c[2], c.missing[2], "%");
        append_alpha(out);
        out.push_back(')');
        return out;
    }
    if (c.space == CssColorSpace::Hwb && c.has_missing_channel()) {
        out = "hwb(" + fmt_ch(c.c[0], c.missing[0]) + " " +
              fmt_ch(c.c[1], c.missing[1], "%") + " " +
              fmt_ch(c.c[2], c.missing[2], "%");
        append_alpha(out);
        out.push_back(')');
        return out;
    }
    switch (c.space) {
        case CssColorSpace::Hsl:
            /* Non-missing modern hsl() -> color(srgb ...) per CSS Color 4/5 */
            return serialize_computed_css_color(convert_css_color(c, CssColorSpace::Srgb, false));
        case CssColorSpace::Hwb:
            return serialize_computed_css_color(convert_css_color(c, CssColorSpace::Srgb, false));
        case CssColorSpace::Lab:
            out = "lab(" + fmt_ch(c.c[0], c.missing[0]) + " " +
                  fmt_ch(c.c[1], c.missing[1]) + " " +
                  fmt_ch(c.c[2], c.missing[2]);
            append_alpha(out);
            out.push_back(')');
            return out;
        case CssColorSpace::Lch:
            out = "lch(" + fmt_ch(c.c[0], c.missing[0]) + " " +
                  fmt_ch(c.c[1], c.missing[1]) + " " +
                  fmt_ch(c.c[2], c.missing[2]);
            append_alpha(out);
            out.push_back(')');
            return out;
        case CssColorSpace::Oklab:
            out = "oklab(" + fmt_ch(c.c[0], c.missing[0]) + " " +
                  fmt_ch(c.c[1], c.missing[1]) + " " +
                  fmt_ch(c.c[2], c.missing[2]);
            append_alpha(out);
            out.push_back(')');
            return out;
        case CssColorSpace::Oklch:
            out = "oklch(" + fmt_ch(c.c[0], c.missing[0]) + " " +
                  fmt_ch(c.c[1], c.missing[1]) + " " +
                  fmt_ch(c.c[2], c.missing[2]);
            append_alpha(out);
            out.push_back(')');
            return out;
        default:
            out = std::string("color(") + space_serial_name(c.space) + " " +
                  fmt_ch(c.c[0], c.missing[0]) + " " +
                  fmt_ch(c.c[1], c.missing[1]) + " " +
                  fmt_ch(c.c[2], c.missing[2]);
            append_alpha(out);
            out.push_back(')');
            return out;
    }
}

bool format_specified_css_color(const std::vector<Token>& tokens,
                                std::string& out_canonical) {
    return format_specified_color_impl(tokens, 0U, out_canonical);
}

bool is_modern_css_color_tokens(const std::vector<Token>& tokens) {
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Function) continue;
        const std::string fn = lower_ascii(tokens[i].text);
        if (fn == "color" || fn == "lab" || fn == "lch" ||
            fn == "oklab" || fn == "oklch" || fn == "hwb" ||
            fn == "color-mix" || fn == "color-layers" ||
            fn == "contrast-color" || fn == "alpha") {
            return true;
        }
        if (fn == "rgb" || fn == "rgba" || fn == "hsl" || fn == "hsla") {
            size_t p = i + 1U;
            while (p < tokens.size() && tokens[p].kind == TokenKind::Whitespace) ++p;
            if (p < tokens.size() && tokens[p].kind == TokenKind::Ident &&
                lower_ascii(tokens[p].text) == "from") {
                return true;
            }
            for (size_t k = i + 1U; k < tokens.size() && tokens[k].kind != TokenKind::RightParen; ++k) {
                if (tokens[k].kind == TokenKind::Ident && lower_ascii(tokens[k].text) == "none") {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace gravity::css_internal
