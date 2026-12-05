#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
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

/* Sorted lexicographically for O(log N) binary search */
constexpr std::array<NamedColorEntry, 37> kNamedColors = {{
    {"aliceblue", {240, 248, 255, 255}},
    {"aqua", {0, 255, 255, 255}},
    {"black", {0, 0, 0, 255}},
    {"blue", {0, 0, 255, 255}},
    {"brown", {165, 42, 42, 255}},
    {"coral", {255, 127, 80, 255}},
    {"crimson", {220, 20, 60, 255}},
    {"cyan", {0, 255, 255, 255}},
    {"darkblue", {0, 0, 139, 255}},
    {"darkgray", {169, 169, 169, 255}},
    {"darkgreen", {0, 100, 0, 255}},
    {"darkred", {139, 0, 0, 255}},
    {"fuchsia", {255, 0, 255, 255}},
    {"gold", {255, 215, 0, 255}},
    {"gray", {128, 128, 128, 255}},
    {"green", {0, 128, 0, 255}},
    {"grey", {128, 128, 128, 255}},
    {"indigo", {75, 0, 130, 255}},
    {"ivory", {255, 255, 240, 255}},
    {"khaki", {240, 230, 140, 255}},
    {"lime", {0, 255, 0, 255}},
    {"magenta", {255, 0, 255, 255}},
    {"maroon", {128, 0, 0, 255}},
    {"navy", {0, 0, 128, 255}},
    {"olive", {128, 128, 0, 255}},
    {"orange", {255, 165, 0, 255}},
    {"orangered", {255, 69, 0, 255}},
    {"pink", {255, 192, 203, 255}},
    {"purple", {128, 0, 128, 255}},
    {"rebeccapurple", {102, 51, 153, 255}},
    {"red", {255, 0, 0, 255}},
    {"silver", {192, 192, 192, 255}},
    {"teal", {0, 128, 128, 255}},
    {"tomato", {255, 99, 71, 255}},
    {"transparent", {0, 0, 0, 0}},
    {"white", {255, 255, 255, 255}},
    {"yellow", {255, 255, 0, 255}}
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
            out.back().push_back(t);
        }
    }
    return out;
}

bool parse_color_function(const std::vector<Token>& tokens,
                          size_t idx,
                          GravityCssColor current_color,
                          GravityCssColor& out) {
    const std::string fn = ascii_lower(tokens[idx].text);
    const bool is_rgb = (fn == "rgb" || fn == "rgba");
    const bool is_hsl = (fn == "hsl" || fn == "hsla");
    const bool is_oklab = (fn == "oklab");
    const bool is_oklch = (fn == "oklch");
    const bool is_mix = (fn == "color-mix");
    if (!is_rgb && !is_hsl && !is_oklab && !is_oklch && !is_mix) return false;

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
            return !color_toks.empty() && parse_color_from_tokens(color_toks, current_color, c_out);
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
    if (depth != 0U || (args.size() != 3U && args.size() != 4U)) return false;

    auto read_alpha = [](const Token& t, double& out_a) -> bool {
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

    double alpha = 1.0;
    if (args.size() == 4U && !read_alpha(args[3], alpha)) return false;

    if (is_rgb) {
        std::array<uint8_t, 3> ch{};
        for (size_t k = 0U; k < 3U; ++k) {
            if (args[k].kind == TokenKind::Number) {
                ch[k] = clamp_u8(args[k].number_value);
            } else if (args[k].kind == TokenKind::Percentage) {
                ch[k] = clamp_u8(args[k].number_value * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX) /
                                 kPercentDivisor);
            } else {
                return false;
            }
        }
        out = GravityCssColor{ch[0], ch[1], ch[2],
                              clamp_u8(alpha * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
        return true;
    }

    if (is_oklab || is_oklch) {
        double L = 0.0;
        if (args[0].kind == TokenKind::Percentage) L = clamp_01(args[0].number_value / kPercentDivisor);
        else if (args[0].kind == TokenKind::Number) L = clamp_01(args[0].number_value);
        else return false;

        if (is_oklab) {
            auto read_ab = [](const Token& t, double& v) -> bool {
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
        if (args[1].kind == TokenKind::Number) C = std::max(0.0, args[1].number_value);
        else if (args[1].kind == TokenKind::Percentage) {
            C = std::max(0.0, (args[1].number_value / kPercentDivisor) * kOklabPercentChromaRef);
        } else return false;

        double hue_deg = 0.0;
        if (!parse_angle_deg(args[2], hue_deg)) return false;
        const double hue_rad = hue_deg * (kPiConst / kHalfCircleDeg);
        oklab_to_color(L, C * std::cos(hue_rad), C * std::sin(hue_rad), alpha, out);
        return true;
    }

    /* HSL / HSLA */
    double hue = 0.0;
    if (!parse_angle_deg(args[0], hue)) return false;

    if ((args[1].kind != TokenKind::Percentage && args[1].kind != TokenKind::Number) ||
        (args[2].kind != TokenKind::Percentage && args[2].kind != TokenKind::Number)) {
        return false;
    }
    uint8_t r = 0, g = 0, b = 0;
    hsl_to_rgb(hue, args[1].number_value, args[2].number_value, r, g, b);
    out = GravityCssColor{r, g, b, clamp_u8(alpha * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX))};
    return true;
}

/* Affine algebraic quantity for CSS calc(): px_part + pct_part% or pure scalar */
struct CalcVal {
    double px = 0.0;
    double pct = 0.0;
    bool is_scalar = true;
};

class CalcParser {
public:
    CalcParser(const std::vector<Token>& tokens, size_t start, size_t end, const GravityCssCalcContext& ctx)
        : tokens_(tokens), pos_(start), end_(end), ctx_(ctx) {}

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
                if (out.is_scalar != rhs.is_scalar && !(out.px == 0.0 && out.pct == 0.0) &&
                    !(rhs.px == 0.0 && rhs.pct == 0.0)) {
                    /* Mixing pure 0 with dimension is valid; otherwise require matching scalarness */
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
                        out.pct = rhs.pct * s;
                        out.is_scalar = rhs.is_scalar;
                    } else if (rhs.is_scalar) {
                        out.px *= rhs.px;
                        out.pct *= rhs.px;
                    } else {
                        return false;
                    }
                } else {
                    if (!rhs.is_scalar || std::fabs(rhs.px) < kZeroEpsilon) {
                        return false;
                    }
                    out.px /= rhs.px;
                    out.pct /= rhs.px;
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
            out.pct *= sign;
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
            std::vector<CalcVal> args;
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
            if (fn == "calc" && args.size() == 1U) {
                out = args[0];
                return true;
            }
            if (fn == "min" || fn == "max") {
                out = args[0];
                for (size_t i = 1U; i < args.size(); ++i) {
                    const double a = to_px(out);
                    const double b = to_px(args[i]);
                    if ((fn == "min" && b < a) || (fn == "max" && b > a)) {
                        out = args[i];
                    }
                }
                return true;
            }
            if (fn == "clamp" && args.size() == 3U) {
                const double lo = to_px(args[0]);
                const double val = to_px(args[1]);
                const double hi = to_px(args[2]);
                if (val < lo) out = args[0];
                else if (val > hi) out = args[2];
                else out = args[1];
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Number) {
            out = CalcVal{t.number_value, 0.0, true};
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Percentage) {
            out = CalcVal{0.0, t.number_value, false};
            ++pos_;
            return true;
        }
        if (t.kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(t.unit);
            double px = 0.0;
            const double root_font =
                ctx_.root_font_px > 0.0F ? ctx_.root_font_px : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
            const double cur_font = ctx_.font_px > 0.0F ? ctx_.font_px : root_font;
            const double vw = ctx_.viewport_width_px;
            const double vh = ctx_.viewport_height_px;
            if (u == "px") px = t.number_value;
            else if (u == "em") px = t.number_value * cur_font;
            else if (u == "rem") px = t.number_value * root_font;
            else if (u == "vw") px = t.number_value * vw / kPercentDivisor;
            else if (u == "vh") px = t.number_value * vh / kPercentDivisor;
            else if (u == "vmin") px = t.number_value * std::min(vw, vh) / kPercentDivisor;
            else if (u == "vmax") px = t.number_value * std::max(vw, vh) / kPercentDivisor;
            else return false;
            out = CalcVal{px, 0.0, false};
            ++pos_;
            return true;
        }
        return false;
    }

    const std::vector<Token>& tokens_;
    size_t pos_;
    size_t end_;
    const GravityCssCalcContext& ctx_;
};

bool evaluate_calc_tokens(const std::vector<Token>& tokens,
                          size_t start,
                          size_t end,
                          const GravityCssCalcContext& ctx,
                          GravityCssLength& out_len) {
    CalcParser parser(tokens, start, end, ctx);
    CalcVal v;
    if (!parser.parse_expr(v, 0) || !parser.at_end()) {
        return false;
    }
    if (v.pct != 0.0 && std::fabs(v.px) < kZeroEpsilon && ctx.percentage_basis_px <= 0.0F) {
        out_len = GravityCssLength{GRAVITY_LEN_PERCENT, static_cast<float>(v.pct), 0.0F};
        return true;
    }
    if (v.pct != 0.0 && ctx.percentage_basis_px <= 0.0F) {
        out_len = GravityCssLength{GRAVITY_LEN_CALC, static_cast<float>(v.px), static_cast<float>(v.pct)};
        return true;
    }
    const double total_px =
        v.px + (v.pct / kPercentDivisor) * static_cast<double>(ctx.percentage_basis_px);
    out_len = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(total_px), 0.0F};
    return true;
}

} /* namespace */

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
            case TokenKind::Whitespace:
                if (!out.empty() && out.back() != ' ') out.push_back(' ');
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
        if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen) ++depth;
        else if (t.kind == TokenKind::RightParen && depth > 0U) --depth;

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
        if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen) ++depth;
        else if (t.kind == TokenKind::RightParen && depth > 0U) --depth;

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

bool parse_length_from_tokens(const std::vector<Token>& tokens,
                              const GravityCssCalcContext& ctx,
                              bool allow_auto,
                              GravityCssLength& out_len) {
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
            const float root_font =
                ctx.root_font_px > 0.0F ? ctx.root_font_px : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
            const float cur_font = ctx.font_px > 0.0F ? ctx.font_px : root_font;
            const float v = static_cast<float>(t.number_value);
            if (u == "px") { out_len = {GRAVITY_LEN_PX, v, 0.0F}; return true; }
            if (u == "em") { out_len = {GRAVITY_LEN_PX, v * cur_font, 0.0F}; return true; }
            if (u == "rem") { out_len = {GRAVITY_LEN_PX, v * root_font, 0.0F}; return true; }
            if (u == "vw") { out_len = {GRAVITY_LEN_PX, v * ctx.viewport_width_px / 100.0F, 0.0F}; return true; }
            if (u == "vh") { out_len = {GRAVITY_LEN_PX, v * ctx.viewport_height_px / 100.0F, 0.0F}; return true; }
            if (u == "vmin") {
                out_len = {GRAVITY_LEN_PX, v * std::min(ctx.viewport_width_px, ctx.viewport_height_px) / 100.0F, 0.0F};
                return true;
            }
            if (u == "vmax") {
                out_len = {GRAVITY_LEN_PX, v * std::max(ctx.viewport_width_px, ctx.viewport_height_px) / 100.0F, 0.0F};
                return true;
            }
            if (u == "fr") { out_len = {GRAVITY_LEN_FR, v, 0.0F}; return true; }
            return false;
        }
    }

    if (tokens[start].kind == TokenKind::Function) {
        const std::string fn = ascii_lower(tokens[start].text);
        if (fn == "calc" || fn == "min" || fn == "max" || fn == "clamp") {
            return evaluate_calc_tokens(tokens, start, end, ctx, out_len);
        }
    }
    return false;
}

bool parse_color_from_tokens(const std::vector<Token>& tokens,
                             GravityCssColor current_color,
                             GravityCssColor& out_color) {
    for (size_t i = 0U; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Whitespace) continue;
        if (t.kind == TokenKind::Hash) {
            return parse_hex_color(t.text, out_color);
        }
        if (t.kind == TokenKind::Ident) {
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
            return parse_color_function(tokens, i, current_color, out_color);
        }
        return false;
    }
    return false;
}

bool parse_linear_gradient_from_tokens(const std::vector<Token>& tokens,
                                       GravityCssColor current_color,
                                       GravityCssGradient& out_grad) {
    out_grad = GravityCssGradient{};
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Function ||
            ascii_lower(tokens[i].text) != "linear-gradient") {
            continue;
        }
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, i, closed);
        if (!closed || args.size() < 2U) return false;

        double angle_deg = kDefaultGradientAngleDeg;
        size_t stop_start = 0U;

        const auto first_words = split_tokens_by_space(args[0]);
        if (!first_words.empty() && first_words[0].size() == 1U) {
            double parsed_deg = 0.0;
            if (parse_angle_deg(first_words[0][0], parsed_deg)) {
                angle_deg = parsed_deg;
                stop_start = 1U;
            } else if (first_words[0][0].kind == TokenKind::Ident &&
                       ascii_lower(first_words[0][0].text) == "to") {
                bool go_top = false;
                bool go_bottom = false;
                bool go_left = false;
                bool go_right = false;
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
        }

        if (args.size() - stop_start < 2U) return false;
        std::vector<GravityCssGradientStop> stops;
        std::vector<bool> has_pos;
        for (size_t si = stop_start; si < args.size() &&
                                     stops.size() < static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS);
             ++si) {
            std::vector<Token> color_toks;
            float pos = 0.0F;
            bool explicit_pos = false;
            for (const Token& tok : args[si]) {
                if (tok.kind == TokenKind::Percentage) {
                    pos = static_cast<float>(clamp_01(tok.number_value / kPercentDivisor));
                    explicit_pos = true;
                } else if (tok.kind != TokenKind::Whitespace) {
                    color_toks.push_back(tok);
                }
            }
            GravityCssColor sc{};
            if (color_toks.empty() || !parse_color_from_tokens(color_toks, current_color, sc)) {
                return false;
            }
            stops.push_back(GravityCssGradientStop{sc, pos});
            has_pos.push_back(explicit_pos);
        }
        if (stops.size() < 2U) return false;
        if (!has_pos.front()) stops.front().position = 0.0F;
        if (!has_pos.back()) stops.back().position = 1.0F;

        for (size_t k = 0U; k < stops.size(); ++k) {
            if (!has_pos[k] && k > 0U && k + 1U < stops.size()) {
                size_t next_set = k + 1U;
                while (next_set < stops.size() - 1U && !has_pos[next_set]) ++next_set;
                const float p0 = stops[k - 1U].position;
                const float p1 = stops[next_set].position;
                const size_t span = next_set - (k - 1U);
                for (size_t m = k; m < next_set; ++m) {
                    stops[m].position =
                        p0 + (p1 - p0) * (static_cast<float>(m - (k - 1U)) / static_cast<float>(span));
                    has_pos[m] = true;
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

bool parse_transform_from_tokens(const std::vector<Token>& tokens,
                                 float font_px,
                                 GravityCssTransform2D& out_xf) {
    out_xf = GravityCssTransform2D{false, kTransformIdentity, 0.0F, 0.0F, kTransformIdentity, 0.0F, 0.0F};
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::Ident && ascii_lower(tokens[i].text) == "none") {
            out_xf.has_transform = false;
            return true;
        }
    }

    auto mul = [](const GravityCssTransform2D& m1, const GravityCssTransform2D& m2) {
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

    GravityCssCalcContext tctx{};
    tctx.root_font_px = font_px > 0.0F ? font_px : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    tctx.font_px = tctx.root_font_px;

    bool any_fn = false;
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(tokens[i].text);
        bool closed = false;
        const auto args = split_fn_args_by_comma(tokens, i, closed);
        if (!closed) return false;

        GravityCssTransform2D op{true, kTransformIdentity, 0.0F, 0.0F, kTransformIdentity, 0.0F, 0.0F};
        if (fn == "translate" || fn == "translatex" || fn == "translatey") {
            GravityCssLength lx{};
            GravityCssLength ly{};
            if (args.empty() || !parse_length_from_tokens(args[0], tctx, false, lx)) return false;
            if (fn == "translatex") op.tx = lx.value;
            else if (fn == "translatey") op.ty = lx.value;
            else {
                op.tx = lx.value;
                if (args.size() >= 2U && parse_length_from_tokens(args[1], tctx, false, ly)) {
                    op.ty = ly.value;
                }
            }
            any_fn = true;
        } else if (fn == "scale" || fn == "scalex" || fn == "scaley") {
            auto read_num = [](const std::vector<Token>& vt, float& v) -> bool {
                for (const auto& tk : vt) {
                    if (tk.kind == TokenKind::Number) { v = static_cast<float>(tk.number_value); return true; }
                }
                return false;
            };
            float s1 = kTransformIdentity;
            float s2 = kTransformIdentity;
            if (args.empty() || !read_num(args[0], s1)) return false;
            if (fn == "scalex") op.a = s1;
            else if (fn == "scaley") op.d = s1;
            else {
                op.a = s1;
                op.d = (args.size() >= 2U && read_num(args[1], s2)) ? s2 : s1;
            }
            any_fn = true;
        } else if (fn == "rotate") {
            double deg = 0.0;
            bool ok = false;
            if (!args.empty()) {
                for (const auto& tk : args[0]) {
                    if (parse_angle_deg(tk, deg)) { ok = true; break; }
                }
            }
            if (!ok) return false;
            const double rad = deg * (kPiConst / kHalfCircleDeg);
            const float c = static_cast<float>(std::cos(rad));
            const float s = static_cast<float>(std::sin(rad));
            op.a = c; op.b = s; op.c = -s; op.d = c;
            any_fn = true;
        }
        if (op.has_transform && any_fn) {
            out_xf = mul(out_xf, op);
        }
    }
    return any_fn;
}

bool parse_box_shadow_from_tokens(const std::vector<Token>& tokens,
                                  GravityCssColor current_color,
                                  const GravityCssCalcContext& ctx,
                                  GravityCssBoxShadow& out_shadow) {
    out_shadow = GravityCssBoxShadow{};
    for (const auto& t : tokens) {
        if (t.kind == TokenKind::Ident && ascii_lower(t.text) == "none") return true;
    }

    const auto parts = split_tokens_by_space(tokens);
    std::array<float, 4> dims{0.0F, 0.0F, 0.0F, 0.0F};
    size_t dim_count = 0U;
    GravityCssColor col = current_color;
    bool has_col = false;
    for (const auto& grp : parts) {
        if (grp.empty()) continue;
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
    if (dim_count < 2U) return false;
    out_shadow.has_shadow = true;
    out_shadow.offset_x_px = dims[0];
    out_shadow.offset_y_px = dims[1];
    out_shadow.blur_px = std::max(0.0F, dims[2]);
    out_shadow.spread_px = dims[3];
    out_shadow.color = col;
    return true;
}

GravityCssBorderStyle parse_border_style_kw(std::string_view kw) noexcept {
    if (kw == "solid") return GRAVITY_BORDER_SOLID;
    if (kw == "dashed") return GRAVITY_BORDER_DASHED;
    if (kw == "dotted") return GRAVITY_BORDER_DOTTED;
    if (kw == "double") return GRAVITY_BORDER_DOUBLE;
    return GRAVITY_BORDER_NONE;
}

void parse_grid_track_list(const std::vector<Token>& tokens,
                           const GravityCssCalcContext& ctx,
                           std::vector<GravityCssGridTrack>& out_tracks) {
    out_tracks.clear();
    const auto groups = split_tokens_by_space(tokens);
    for (size_t i = 0U; i < groups.size(); ++i) {
        const auto& grp = groups[i];
        if (grp.empty()) continue;
        if (grp[0].kind == TokenKind::Function && ascii_lower(grp[0].text) == "repeat") {
            /* Parse repeat(<count>, <track...>) */
            std::vector<Token> inner;
            for (size_t k = 1U; k + 1U < grp.size(); ++k) inner.push_back(grp[k]);
            const auto comma_parts = split_tokens_by_comma(inner);
            if (comma_parts.size() == 2U && !comma_parts[0].empty() &&
                comma_parts[0][0].kind == TokenKind::Number) {
                const int reps = std::clamp(static_cast<int>(comma_parts[0][0].number_value), 1,
                                            static_cast<int>(GRAVITY_CSS_MAX_INLINE_TRACKS));
                std::vector<GravityCssGridTrack> repeated;
                parse_grid_track_list(comma_parts[1], ctx, repeated);
                for (int r = 0; r < reps; ++r) {
                    for (const auto& tr : repeated) {
                        out_tracks.push_back(tr);
                    }
                }
            }
            continue;
        }
        if (grp[0].kind == TokenKind::Function && ascii_lower(grp[0].text) == "minmax") {
            std::vector<Token> inner;
            for (size_t k = 1U; k + 1U < grp.size(); ++k) inner.push_back(grp[k]);
            const auto comma_parts = split_tokens_by_comma(inner);
            if (comma_parts.size() == 2U) {
                GravityCssLength mn{};
                GravityCssLength mx{};
                if (parse_length_from_tokens(comma_parts[0], ctx, true, mn) &&
                    parse_length_from_tokens(comma_parts[1], ctx, true, mx)) {
                    out_tracks.push_back(GravityCssGridTrack{mn, mx, true});
                }
            }
            continue;
        }
        GravityCssLength len{};
        if (parse_length_from_tokens(grp, ctx, true, len)) {
            out_tracks.push_back(GravityCssGridTrack{len, len, false});
        }
    }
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
