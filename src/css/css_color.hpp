#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "gravity/css/css.h"

namespace gravity::css_internal {

struct Token;

enum class CssColorSpace : uint8_t {
    Srgb = 0,
    SrgbLinear,
    DisplayP3,
    DisplayP3Linear,
    A98Rgb,
    ProphotoRgb,
    Rec2020,
    XyzD50,
    XyzD65,
    Lab,
    Lch,
    Oklab,
    Oklch,
    Hsl,
    Hwb
};

enum class CssHueMethod : uint8_t {
    Shorter = 0,
    Longer,
    Increasing,
    Decreasing
};

struct CssColorValue {
    CssColorSpace space = CssColorSpace::Srgb;
    std::array<double, 3> c{0.0, 0.0, 0.0};
    double alpha = 1.0;
    std::array<bool, 3> missing{false, false, false};
    bool missing_alpha = false;
    bool is_legacy_srgb = false;

    bool has_missing_channel() const noexcept {
        return missing[0] || missing[1] || missing[2] || missing_alpha;
    }
};

/* Parse any CSS Color 4/5 expression into a full-precision CssColorValue.
 * Returns false on invalid syntax or disallowed nesting depth. */
bool parse_css_color_value(const std::vector<Token>& tokens,
                           const CssColorValue& current_color,
                           bool prefers_dark,
                           CssColorValue& out,
                           const GravityCssCalcContext* calc_ctx = nullptr,
                           bool* out_is_currentcolor = nullptr);

/* Convert CssColorValue to target space with CSS Color 4 §4.4/§4.5 powerless
 * detection and analogous missing component carry-forward. */
CssColorValue convert_css_color(const CssColorValue& src,
                                CssColorSpace dst,
                                bool for_interpolation = false);

/* Convert CssColorValue to 8-bit clamped sRGB GravityCssColor for painting. */
GravityCssColor css_color_to_u8(const CssColorValue& c) noexcept;

/* Create CssColorValue from 8-bit legacy GravityCssColor. */
CssColorValue css_color_from_u8(GravityCssColor c) noexcept;

/* CSS Color 4 §15 / CSS Color 5 computed-value serialization. */
std::string serialize_computed_css_color(const CssColorValue& c);

/* Canonical specified-value serialization for CSS Color 4/5 inline validation.
 * Returns false if invalid. */
bool format_specified_css_color(const std::vector<Token>& tokens,
                                std::string& out_canonical);

/* Identify CSS Color 4/5 modern (non-legacy) color tokens. */
bool is_modern_css_color_tokens(const std::vector<Token>& tokens);

} // namespace gravity::css_internal
