#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace gravity::codecs_internal {
namespace {

constexpr size_t kRgbaStride = 4U;
constexpr std::array<uint8_t, 8> kPngSig = {0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU};

uint16_t read_be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | p[1]);
}

uint16_t read_le16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8U));
}

uint32_t read_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
           (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

int32_t read_be_s32(const uint8_t* p) noexcept {
    return static_cast<int32_t>(read_be32(p));
}

uint32_t read_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
           (static_cast<uint32_t>(p[2]) << 16U) | (static_cast<uint32_t>(p[3]) << 24U);
}

#if defined(GRAVITY_HAVE_CODEC_PNG) || defined(GRAVITY_HAVE_CODEC_JPEG)
/* ================== ICC.1 v2/v4 RGB MATRIX-SHAPER & EXIF ORIENTATION ================== */

constexpr size_t kIccHeaderBytes = 128U;
constexpr size_t kIccTagCountOffset = kIccHeaderBytes;
constexpr size_t kIccTagTableOffset = 132U;
constexpr size_t kIccTagRecordBytes = 12U;
constexpr size_t kIccColorSpaceOffset = 16U;
constexpr size_t kIccPcsOffset = 20U;
constexpr uint32_t kIccMaxTagCount = 256U;
constexpr uint32_t kIccMaxCurvEntries = 65536U;
constexpr size_t kIccMaxProfileBytes = 4U * 1024U * 1024U;
constexpr size_t kIccXyzTagMinBytes = 20U;
constexpr size_t kIccCurvHeaderBytes = 12U;
constexpr size_t kIccParaHeaderBytes = 12U;
constexpr size_t kIccTagSigBytes = 4U;
constexpr size_t kIccCurvCountOff = 8U;
constexpr size_t kIccParaFuncTypeOff = 8U;
constexpr size_t kIccXyzDataOff = 8U;
constexpr size_t kIccParaMaxParams = 7U;
constexpr size_t kIccS15Fixed16Bytes = 4U;
constexpr size_t kIccU16Bytes = 2U;
constexpr size_t kIccTagOffsetFieldOff = 4U;
constexpr size_t kIccTagSizeFieldOff = 8U;
constexpr uint16_t kIccParaFuncTypeLinear = 0U;
constexpr uint16_t kIccParaFuncTypeCie = 1U;
constexpr uint16_t kIccParaFuncTypeCieOffset = 2U;
constexpr uint16_t kIccParaFuncTypeSrgb = 3U;
constexpr double kIccS15Fixed16Scale = 65536.0;
constexpr double kIccU8Fixed8Scale = 256.0;
constexpr double kIccU16Max = 65535.0;
constexpr double kSrgbEotfThreshold = 0.04045;
constexpr double kSrgbEotfGamma = 2.4;
constexpr double kSrgbOetfLinearThreshold = 0.0031308;
constexpr double kSrgbOetfLinearSlope = 12.92;
constexpr double kSrgbOetfScale = 1.055;
constexpr double kSrgbOetfOffset = 0.055;
constexpr double kSrgbOetfInvGamma = 1.0 / 2.4;
constexpr double kIccIdentityMatEps = 2.0e-3;
constexpr double kIccIdentityTrcEps = 5.0e-3;
constexpr size_t kRgbChannelCount = 3U;
constexpr size_t kChannelLutSize = 256U;

/* ICC.1:2010 PCS (D50 XYZ) -> Linear sRGB (D65) via Bradford chromatic adaptation. */
constexpr std::array<std::array<double, kRgbChannelCount>, kRgbChannelCount> kPcsD50ToLinearSrgb = {{
    { 3.1338561, -1.6168667, -0.4906146},
    {-0.9787684,  1.9161415,  0.0334540},
    { 0.0719453, -0.2289914,  1.4052427},
}};

struct IccRgbProfile {
    bool valid = false;
    bool is_srgb_identity = false;
    std::array<std::array<float, kChannelLutSize>, kRgbChannelCount> trc_lut{};
    std::array<std::array<float, kRgbChannelCount>, kRgbChannelCount> mat{};
};

double srgb_u8_to_linear(uint8_t v) noexcept {
    const double s = static_cast<double>(v) / static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
    if (s <= kSrgbEotfThreshold) return s / kSrgbOetfLinearSlope;
    return std::pow((s + kSrgbOetfOffset) / kSrgbOetfScale, kSrgbEotfGamma);
}

uint8_t linear_to_srgb_u8(double lin) noexcept {
    if (!std::isfinite(lin) || lin <= 0.0) return 0U;
    if (lin >= 1.0) return static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
    const double encoded = (lin <= kSrgbOetfLinearThreshold)
                               ? (lin * kSrgbOetfLinearSlope)
                               : (kSrgbOetfScale * std::pow(lin, kSrgbOetfInvGamma) - kSrgbOetfOffset);
    const double scaled = encoded * static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
    if (!std::isfinite(scaled)) return 0U;
    const long rounded = std::lround(std::clamp(scaled, 0.0, static_cast<double>(GRAVITY_CSS_CHANNEL_MAX)));
    return static_cast<uint8_t>(std::clamp(rounded, 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
}

bool parse_icc_trc_tag(const uint8_t* tag,
                       size_t tag_len,
                       std::array<float, kChannelLutSize>& out_lut) noexcept {
    if (tag == nullptr || tag_len < kIccCurvHeaderBytes) return false;
    const double max_u8 = static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);

    if (std::memcmp(tag, "curv", kIccTagSigBytes) == 0) {
        const uint32_t cnt = read_be32(tag + kIccCurvCountOff);
        if (cnt > kIccMaxCurvEntries) return false;
        if (cnt == 0U) {
            for (size_t i = 0U; i < kChannelLutSize; ++i) {
                out_lut[i] = static_cast<float>(static_cast<double>(i) / max_u8);
            }
            return true;
        }
        if (cnt == 1U) {
            if (tag_len < kIccCurvHeaderBytes + kIccU16Bytes) return false;
            const double gamma = static_cast<double>(read_be16(tag + kIccCurvHeaderBytes)) / kIccU8Fixed8Scale;
            if (!std::isfinite(gamma) || gamma <= 0.0) return false;
            for (size_t i = 0U; i < kChannelLutSize; ++i) {
                const double v = static_cast<double>(i) / max_u8;
                const double y = (v > 0.0) ? std::pow(v, gamma) : 0.0;
                out_lut[i] = static_cast<float>(std::clamp(std::isfinite(y) ? y : 0.0, 0.0, 1.0));
            }
            return true;
        }
        if (static_cast<size_t>(cnt) * kIccU16Bytes > tag_len - kIccCurvHeaderBytes) return false;
        const double last_idx = static_cast<double>(cnt - 1U);
        for (size_t i = 0U; i < kChannelLutSize; ++i) {
            const double fpos = (static_cast<double>(i) / max_u8) * last_idx;
            const size_t idx0 = std::min<size_t>(static_cast<size_t>(fpos), static_cast<size_t>(cnt - 1U));
            const size_t idx1 = std::min<size_t>(idx0 + 1U, static_cast<size_t>(cnt - 1U));
            const double frac = fpos - static_cast<double>(idx0);
            const double y0 =
                static_cast<double>(read_be16(tag + kIccCurvHeaderBytes + idx0 * kIccU16Bytes)) / kIccU16Max;
            const double y1 =
                static_cast<double>(read_be16(tag + kIccCurvHeaderBytes + idx1 * kIccU16Bytes)) / kIccU16Max;
            const double y = y0 + (y1 - y0) * frac;
            out_lut[i] = static_cast<float>(std::clamp(y, 0.0, 1.0));
        }
        return true;
    }

    if (std::memcmp(tag, "para", kIccTagSigBytes) == 0 && tag_len >= kIccParaHeaderBytes) {
        const uint16_t func_type = read_be16(tag + kIccParaFuncTypeOff);
        constexpr std::array<size_t, 5> kParaParamCounts = {1U, 3U, 4U, 5U, 7U};
        if (func_type >= kParaParamCounts.size()) return false;
        const size_t nparams = kParaParamCounts[func_type];
        if (nparams * kIccS15Fixed16Bytes > tag_len - kIccParaHeaderBytes) return false;
        std::array<double, kIccParaMaxParams> p{};
        for (size_t k = 0U; k < nparams; ++k) {
            p[k] = static_cast<double>(
                       read_be_s32(tag + kIccParaHeaderBytes + k * kIccS15Fixed16Bytes)) /
                   kIccS15Fixed16Scale;
            if (!std::isfinite(p[k])) return false;
        }
        const double g = p[0];
        const double a = p[1];
        const double b = p[2];
        const double c = p[3];
        const double d = p[4];
        const double e = p[5];
        const double f = p[6];
        for (size_t i = 0U; i < kChannelLutSize; ++i) {
            const double x = static_cast<double>(i) / max_u8;
            double y = 0.0;
            if (func_type == kIccParaFuncTypeLinear) {
                y = (x > 0.0) ? std::pow(x, g) : 0.0;
            } else if (func_type == kIccParaFuncTypeCie) {
                const double base = a * x + b;
                y = (base > 0.0) ? std::pow(base, g) : 0.0;
            } else if (func_type == kIccParaFuncTypeCieOffset) {
                const double base = a * x + b;
                y = (base > 0.0) ? (std::pow(base, g) + c) : c;
            } else if (func_type == kIccParaFuncTypeSrgb) {
                if (x >= d) {
                    const double base = a * x + b;
                    y = (base > 0.0) ? std::pow(base, g) : 0.0;
                } else {
                    y = c * x;
                }
            } else {
                if (x >= d) {
                    const double base = a * x + b;
                    y = (base > 0.0) ? (std::pow(base, g) + e) : e;
                } else {
                    y = c * x + f;
                }
            }
            out_lut[i] = static_cast<float>(std::clamp(std::isfinite(y) ? y : 0.0, 0.0, 1.0));
        }
        return true;
    }
    return false;
}

bool parse_icc_xyz_tag(const uint8_t* tag,
                       size_t tag_len,
                       std::array<double, kRgbChannelCount>& out_xyz) noexcept {
    if (tag == nullptr || tag_len < kIccXyzTagMinBytes ||
        std::memcmp(tag, "XYZ ", kIccTagSigBytes) != 0) {
        return false;
    }
    for (size_t k = 0U; k < kRgbChannelCount; ++k) {
        out_xyz[k] = static_cast<double>(read_be_s32(tag + kIccXyzDataOff + k * kIccS15Fixed16Bytes)) /
                     kIccS15Fixed16Scale;
        if (!std::isfinite(out_xyz[k])) return false;
    }
    return true;
}

bool parse_icc_rgb_profile(const uint8_t* icc, size_t icc_len, IccRgbProfile& out_prof) noexcept {
    out_prof = IccRgbProfile{};
    if (icc == nullptr || icc_len < kIccTagTableOffset || icc_len > kIccMaxProfileBytes) {
        return false;
    }
    if (std::memcmp(icc + kIccColorSpaceOffset, "RGB ", kIccTagSigBytes) != 0 ||
        std::memcmp(icc + kIccPcsOffset, "XYZ ", kIccTagSigBytes) != 0) {
        return false;
    }
    const uint32_t tag_cnt = read_be32(icc + kIccTagCountOffset);
    if (tag_cnt == 0U || tag_cnt > kIccMaxTagCount ||
        static_cast<size_t>(tag_cnt) * kIccTagRecordBytes > icc_len - kIccTagTableOffset) {
        return false;
    }

    auto find_tag = [&](const char sig[4], const uint8_t*& ptr, size_t& sz) noexcept -> bool {
        for (uint32_t i = 0U; i < tag_cnt; ++i) {
            const size_t rec = kIccTagTableOffset + static_cast<size_t>(i) * kIccTagRecordBytes;
            if (std::memcmp(icc + rec, sig, kIccTagSigBytes) == 0) {
                const uint32_t toff = read_be32(icc + rec + kIccTagOffsetFieldOff);
                const uint32_t tsz = read_be32(icc + rec + kIccTagSizeFieldOff);
                if (static_cast<size_t>(toff) <= icc_len &&
                    static_cast<size_t>(tsz) <= icc_len - static_cast<size_t>(toff)) {
                    ptr = icc + toff;
                    sz = tsz;
                    return true;
                }
                return false;
            }
        }
        return false;
    };

    static constexpr std::array<const char*, kRgbChannelCount> kXyzTags = {"rXYZ", "gXYZ", "bXYZ"};
    static constexpr std::array<const char*, kRgbChannelCount> kTrcTags = {"rTRC", "gTRC", "bTRC"};
    std::array<std::array<double, kRgbChannelCount>, kRgbChannelCount> src_xyz{};
    for (size_t c = 0U; c < kRgbChannelCount; ++c) {
        const uint8_t* xp = nullptr;
        size_t xl = 0U;
        const uint8_t* tp = nullptr;
        size_t tl = 0U;
        if (!find_tag(kXyzTags[c], xp, xl) || !parse_icc_xyz_tag(xp, xl, src_xyz[c]) ||
            !find_tag(kTrcTags[c], tp, tl) || !parse_icc_trc_tag(tp, tl, out_prof.trc_lut[c])) {
            return false;
        }
    }

    /* Compose M_total = kPcsD50ToLinearSrgb * M_src_to_PCS_D50 (columns are rXYZ, gXYZ, bXYZ). */
    bool near_id = true;
    for (size_t r = 0U; r < kRgbChannelCount; ++r) {
        for (size_t c = 0U; c < kRgbChannelCount; ++c) {
            double acc = 0.0;
            for (size_t k = 0U; k < kRgbChannelCount; ++k) {
                acc += kPcsD50ToLinearSrgb[r][k] * src_xyz[c][k];
            }
            if (!std::isfinite(acc)) return false;
            out_prof.mat[r][c] = static_cast<float>(acc);
            const double expected = (r == c) ? 1.0 : 0.0;
            if (std::fabs(acc - expected) > kIccIdentityMatEps) near_id = false;
        }
    }
    if (near_id) {
        for (size_t i = 0U; i < kChannelLutSize && near_id; ++i) {
            const double srgb_lin = srgb_u8_to_linear(static_cast<uint8_t>(i));
            for (size_t c = 0U; c < kRgbChannelCount; ++c) {
                if (std::fabs(static_cast<double>(out_prof.trc_lut[c][i]) - srgb_lin) > kIccIdentityTrcEps) {
                    near_id = false;
                    break;
                }
            }
        }
    }
    out_prof.is_srgb_identity = near_id;
    out_prof.valid = true;
    return true;
}

void apply_icc_rgb_profile(const IccRgbProfile& prof, std::vector<uint8_t>& rgba) noexcept {
    if (!prof.valid || prof.is_srgb_identity || rgba.size() < kRgbaStride) return;
    const size_t n = rgba.size() - (rgba.size() % kRgbaStride);
    for (size_t i = 0U; i < n; i += kRgbaStride) {
        const double rl = static_cast<double>(prof.trc_lut[0][rgba[i + 0U]]);
        const double gl = static_cast<double>(prof.trc_lut[1][rgba[i + 1U]]);
        const double bl = static_cast<double>(prof.trc_lut[2][rgba[i + 2U]]);
        const double sr = prof.mat[0][0] * rl + prof.mat[0][1] * gl + prof.mat[0][2] * bl;
        const double sg = prof.mat[1][0] * rl + prof.mat[1][1] * gl + prof.mat[1][2] * bl;
        const double sb = prof.mat[2][0] * rl + prof.mat[2][1] * gl + prof.mat[2][2] * bl;
        rgba[i + 0U] = linear_to_srgb_u8(sr);
        rgba[i + 1U] = linear_to_srgb_u8(sg);
        rgba[i + 2U] = linear_to_srgb_u8(sb);
    }
}

/* JEITA CP-3451C (Exif 2.32) TIFF IFD0 Orientation tag (0x0112, values 1..8). */
constexpr uint8_t kExifOrientNormal = 1U;
constexpr uint8_t kExifOrientFlipH = 2U;
constexpr uint8_t kExifOrientRot180 = 3U;
constexpr uint8_t kExifOrientFlipV = 4U;
constexpr uint8_t kExifOrientTranspose = 5U;
constexpr uint8_t kExifOrientRot90 = 6U;
constexpr uint8_t kExifOrientTransverse = 7U;
constexpr uint8_t kExifOrientRot270 = 8U;
constexpr uint8_t kExifOrientMax = kExifOrientRot270;
constexpr size_t kExifApp1PrefixLen = 6U;
constexpr uint16_t kTiffMagic = 42U;
constexpr uint16_t kExifTagOrientation = 0x0112U;
constexpr uint16_t kTiffTypeShort = 3U;
constexpr size_t kTiffHeaderBytes = 8U;
constexpr size_t kTiffMagicOffset = 2U;
constexpr size_t kTiffIfd0Offset = 4U;
constexpr size_t kTiffIfdCountBytes = 2U;
constexpr size_t kTiffIfdEntryBytes = 12U;
constexpr size_t kTiffEntryTypeOff = 2U;
constexpr size_t kTiffEntryCountOff = 4U;
constexpr size_t kTiffEntryValueOff = 8U;
constexpr uint16_t kMaxExifIfdEntries = 256U;

uint8_t parse_exif_orientation_from_tiff(const uint8_t* data, size_t len) noexcept {
    if (data == nullptr || len < kTiffHeaderBytes) return kExifOrientNormal;
    if (len > kExifApp1PrefixLen && std::memcmp(data, "Exif\0\0", kExifApp1PrefixLen) == 0) {
        data += kExifApp1PrefixLen;
        len -= kExifApp1PrefixLen;
        if (len < kTiffHeaderBytes) return kExifOrientNormal;
    }
    const bool little = (data[0] == 'I' && data[1] == 'I');
    const bool big = (data[0] == 'M' && data[1] == 'M');
    if (!little && !big) return kExifOrientNormal;
    auto rd16 = [little](const uint8_t* p) noexcept -> uint16_t {
        return little ? read_le16(p) : read_be16(p);
    };
    auto rd32 = [little](const uint8_t* p) noexcept -> uint32_t {
        return little ? read_le32(p) : read_be32(p);
    };
    if (rd16(data + kTiffMagicOffset) != kTiffMagic) return kExifOrientNormal;
    const uint32_t ifd0_off = rd32(data + kTiffIfd0Offset);
    if (ifd0_off < kTiffHeaderBytes || static_cast<size_t>(ifd0_off) + kTiffIfdCountBytes > len) {
        return kExifOrientNormal;
    }
    const uint16_t count = std::min<uint16_t>(rd16(data + ifd0_off), kMaxExifIfdEntries);
    const size_t base = static_cast<size_t>(ifd0_off) + kTiffIfdCountBytes;
    for (uint16_t i = 0U; i < count; ++i) {
        const size_t eoff = base + static_cast<size_t>(i) * kTiffIfdEntryBytes;
        if (eoff + kTiffIfdEntryBytes > len) break;
        const uint16_t tag = rd16(data + eoff);
        const uint16_t type = rd16(data + eoff + kTiffEntryTypeOff);
        const uint32_t cnt = rd32(data + eoff + kTiffEntryCountOff);
        if (tag == kExifTagOrientation && type == kTiffTypeShort && cnt == 1U) {
            const uint16_t val = rd16(data + eoff + kTiffEntryValueOff);
            if (val >= kExifOrientNormal && val <= kExifOrientMax) {
                return static_cast<uint8_t>(val);
            }
            return kExifOrientNormal;
        }
    }
    return kExifOrientNormal;
}

void apply_exif_orientation(uint8_t orientation,
                            uint32_t& io_w,
                            uint32_t& io_h,
                            std::vector<uint8_t>& io_rgba) {
    if (orientation <= kExifOrientNormal || orientation > kExifOrientMax ||
        io_w == 0U || io_h == 0U) {
        return;
    }
    size_t px_cnt = 0U, expected_bytes = 0U;
    if (!gravity_checked_mul_size(io_w, io_h, &px_cnt) ||
        !gravity_checked_mul_size(px_cnt, kRgbaStride, &expected_bytes) ||
        io_rgba.size() != expected_bytes) {
        return;
    }
    const uint32_t src_w = io_w;
    const uint32_t src_h = io_h;
    const bool swaps_dims = (orientation >= kExifOrientTranspose);
    const uint32_t dst_w = swaps_dims ? src_h : src_w;
    const uint32_t dst_h = swaps_dims ? src_w : src_h;
    std::vector<uint8_t> out(expected_bytes, 0U);
    for (uint32_t sy = 0U; sy < src_h; ++sy) {
        for (uint32_t sx = 0U; sx < src_w; ++sx) {
            uint32_t dx = sx;
            uint32_t dy = sy;
            switch (orientation) {
                case kExifOrientFlipH: dx = src_w - 1U - sx; dy = sy; break;
                case kExifOrientRot180: dx = src_w - 1U - sx; dy = src_h - 1U - sy; break;
                case kExifOrientFlipV: dx = sx; dy = src_h - 1U - sy; break;
                case kExifOrientTranspose: dx = sy; dy = sx; break;
                case kExifOrientRot90: dx = src_h - 1U - sy; dy = sx; break;
                case kExifOrientTransverse: dx = src_h - 1U - sy; dy = src_w - 1U - sx; break;
                case kExifOrientRot270: dx = sy; dy = src_w - 1U - sx; break;
                default: break;
            }
            const size_t si = (static_cast<size_t>(sy) * src_w + sx) * kRgbaStride;
            const size_t di = (static_cast<size_t>(dy) * dst_w + dx) * kRgbaStride;
            std::memcpy(&out[di], &io_rgba[si], kRgbaStride);
        }
    }
    io_w = dst_w;
    io_h = dst_h;
    io_rgba = std::move(out);
}
#endif /* GRAVITY_HAVE_CODEC_PNG || GRAVITY_HAVE_CODEC_JPEG */

#ifdef GRAVITY_HAVE_CODEC_PNG
/* =========================== PNG & APNG DECODER =========================== */

uint8_t paeth_predictor(int a, int b, int c) noexcept {
    const int p = a + b - c;
    const int pa = std::abs(p - a);
    const int pb = std::abs(p - b);
    const int pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) return static_cast<uint8_t>(a);
    if (pb <= pc) return static_cast<uint8_t>(b);
    return static_cast<uint8_t>(c);
}

bool unfilter_png_pass(const uint8_t* raw,
                       size_t raw_avail,
                       uint32_t pass_w,
                       uint32_t pass_h,
                       uint8_t color_type,
                       uint8_t bit_depth,
                       size_t& out_consumed,
                       std::vector<uint8_t>& out_scanlines) {
    out_consumed = 0U;
    if (pass_w == 0U || pass_h == 0U) return true;
    uint32_t channels = 1U;
    if (color_type == 2U) channels = 3U;
    else if (color_type == 4U) channels = 2U;
    else if (color_type == 6U) channels = 4U;
    const size_t bits_per_pixel = static_cast<size_t>(channels) * bit_depth;
    const size_t row_bytes = (static_cast<size_t>(pass_w) * bits_per_pixel + 7U) / 8U;
    const size_t filter_bpp = std::max<size_t>(1U, bits_per_pixel / 8U);
    const size_t need = static_cast<size_t>(pass_h) * (1U + row_bytes);
    if (raw_avail < need) return false;

    out_scanlines.assign(static_cast<size_t>(pass_h) * row_bytes, 0U);
    for (uint32_t y = 0U; y < pass_h; ++y) {
        const uint8_t* src_row = raw + static_cast<size_t>(y) * (1U + row_bytes);
        const uint8_t ftype = src_row[0];
        const uint8_t* cur_in = src_row + 1U;
        uint8_t* cur_out = &out_scanlines[static_cast<size_t>(y) * row_bytes];
        const uint8_t* prev_out = (y > 0U) ? (cur_out - row_bytes) : nullptr;
        for (size_t x = 0U; x < row_bytes; ++x) {
            const uint8_t raw_b = cur_in[x];
            const int a = (x >= filter_bpp) ? cur_out[x - filter_bpp] : 0;
            const int b = (prev_out != nullptr) ? prev_out[x] : 0;
            const int c = (prev_out != nullptr && x >= filter_bpp) ? prev_out[x - filter_bpp] : 0;
            uint8_t recon = raw_b;
            switch (ftype) {
                case 0U: recon = raw_b; break;
                case 1U: recon = static_cast<uint8_t>((raw_b + a) & 0xFF); break;
                case 2U: recon = static_cast<uint8_t>((raw_b + b) & 0xFF); break;
                case 3U: recon = static_cast<uint8_t>((raw_b + ((a + b) >> 1)) & 0xFF); break;
                case 4U: recon = static_cast<uint8_t>((raw_b + paeth_predictor(a, b, c)) & 0xFF); break;
                default: return false;
            }
            cur_out[x] = recon;
        }
    }
    out_consumed = need;
    return true;
}

void write_png_pixel_rgba(const uint8_t* row_bytes,
                          uint32_t px,
                          uint8_t color_type,
                          uint8_t bit_depth,
                          const std::vector<uint8_t>& plte,
                          const std::vector<uint8_t>& trns,
                          uint8_t* dst_rgba) noexcept {
    if (bit_depth < 8U) {
        const size_t ppb = 8U / bit_depth;
        const size_t byte_idx = static_cast<size_t>(px) / ppb;
        const size_t shift = (ppb - 1U - (static_cast<size_t>(px) % ppb)) * bit_depth;
        const uint8_t mask = static_cast<uint8_t>((1U << bit_depth) - 1U);
        const uint8_t sample = static_cast<uint8_t>((row_bytes[byte_idx] >> shift) & mask);
        if (color_type == 3U) {
            const size_t pi = static_cast<size_t>(sample) * 3U;
            if (pi + 2U < plte.size()) {
                dst_rgba[0] = plte[pi + 0U];
                dst_rgba[1] = plte[pi + 1U];
                dst_rgba[2] = plte[pi + 2U];
                dst_rgba[3] = (sample < trns.size()) ? trns[sample]
                                                     : static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
            }
        } else {
            const uint8_t gray = static_cast<uint8_t>(
                (static_cast<uint32_t>(sample) * GRAVITY_CSS_CHANNEL_MAX) / mask);
            dst_rgba[0] = gray;
            dst_rgba[1] = gray;
            dst_rgba[2] = gray;
            const bool is_trns = (trns.size() >= 2U && read_be16(trns.data()) == sample);
            dst_rgba[3] = is_trns ? 0U : static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        }
        return;
    }
    const size_t step = (bit_depth == 16U) ? 2U : 1U;
    switch (color_type) {
        case 0U: {
            const size_t p = static_cast<size_t>(px) * step;
            const uint8_t g = row_bytes[p];
            const uint16_t raw_g = (step == 2U) ? read_be16(row_bytes + p) : static_cast<uint16_t>(g);
            const bool is_trns = (trns.size() >= 2U && read_be16(trns.data()) == raw_g);
            dst_rgba[0] = g;
            dst_rgba[1] = g;
            dst_rgba[2] = g;
            dst_rgba[3] = is_trns ? 0U : static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
            break;
        }
        case 2U: {
            const size_t p = static_cast<size_t>(px) * 3U * step;
            const uint8_t r8 = row_bytes[p + 0U * step];
            const uint8_t g8 = row_bytes[p + 1U * step];
            const uint8_t b8 = row_bytes[p + 2U * step];
            const uint16_t r16 = (step == 2U) ? read_be16(row_bytes + p + 0U) : static_cast<uint16_t>(r8);
            const uint16_t g16 = (step == 2U) ? read_be16(row_bytes + p + 2U) : static_cast<uint16_t>(g8);
            const uint16_t b16 = (step == 2U) ? read_be16(row_bytes + p + 4U) : static_cast<uint16_t>(b8);
            const bool is_trns =
                (trns.size() >= 6U && read_be16(trns.data()) == r16 &&
                 read_be16(trns.data() + 2U) == g16 && read_be16(trns.data() + 4U) == b16);
            dst_rgba[0] = r8;
            dst_rgba[1] = g8;
            dst_rgba[2] = b8;
            dst_rgba[3] = is_trns ? 0U : static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
            break;
        }
        case 3U: {
            const uint8_t idx = row_bytes[px];
            const size_t pi = static_cast<size_t>(idx) * 3U;
            if (pi + 2U < plte.size()) {
                dst_rgba[0] = plte[pi + 0U];
                dst_rgba[1] = plte[pi + 1U];
                dst_rgba[2] = plte[pi + 2U];
                dst_rgba[3] = (idx < trns.size()) ? trns[idx]
                                                  : static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
            }
            break;
        }
        case 4U: {
            const size_t p = static_cast<size_t>(px) * 2U * step;
            const uint8_t g = row_bytes[p + 0U];
            dst_rgba[0] = g;
            dst_rgba[1] = g;
            dst_rgba[2] = g;
            dst_rgba[3] = row_bytes[p + step];
            break;
        }
        case 6U: {
            const size_t p = static_cast<size_t>(px) * 4U * step;
            dst_rgba[0] = row_bytes[p + 0U * step];
            dst_rgba[1] = row_bytes[p + 1U * step];
            dst_rgba[2] = row_bytes[p + 2U * step];
            dst_rgba[3] = row_bytes[p + 3U * step];
            break;
        }
        default: break;
    }
}

GravityStatus decode_png_region(uint32_t w,
                                uint32_t h,
                                uint8_t color_type,
                                uint8_t bit_depth,
                                uint8_t interlace,
                                const std::vector<uint8_t>& plte,
                                const std::vector<uint8_t>& trns,
                                const std::vector<uint8_t>& zdata,
                                std::vector<uint8_t>& out_rgba) {
    if (w == 0U || h == 0U || zdata.empty()) return GRAVITY_ERR_SYNTAX;
    size_t total_px = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(w, h, &total_px) ||
        total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }
    std::vector<uint8_t> raw;
    const GravityStatus zst = inflate_zlib_stream(zdata.data(), zdata.size(), raw);
    if (zst != GRAVITY_OK) return zst;

    out_rgba.assign(rgba_bytes, 0U);
    if (interlace == 0U) {
        size_t consumed = 0U;
        std::vector<uint8_t> pixels_raw;
        if (!unfilter_png_pass(raw.data(), raw.size(), w, h, color_type, bit_depth, consumed,
                               pixels_raw)) {
            return GRAVITY_ERR_SYNTAX;
        }
        const size_t row_bytes = pixels_raw.size() / h;
        for (uint32_t y = 0U; y < h; ++y) {
            const uint8_t* src_row = &pixels_raw[static_cast<size_t>(y) * row_bytes];
            for (uint32_t x = 0U; x < w; ++x) {
                const size_t di = (static_cast<size_t>(y) * w + static_cast<size_t>(x)) * kRgbaStride;
                write_png_pixel_rgba(src_row, x, color_type, bit_depth, plte, trns, &out_rgba[di]);
            }
        }
    } else {
        static constexpr std::array<uint32_t, 7> kStartX = {0, 4, 0, 2, 0, 1, 0};
        static constexpr std::array<uint32_t, 7> kStartY = {0, 0, 4, 0, 2, 0, 1};
        static constexpr std::array<uint32_t, 7> kStepX = {8, 8, 4, 4, 2, 2, 1};
        static constexpr std::array<uint32_t, 7> kStepY = {8, 8, 8, 4, 4, 2, 2};
        size_t offset = 0U;
        for (size_t pass = 0U; pass < 7U; ++pass) {
            if (w <= kStartX[pass] || h <= kStartY[pass]) continue;
            const uint32_t pw = (w - kStartX[pass] + kStepX[pass] - 1U) / kStepX[pass];
            const uint32_t ph = (h - kStartY[pass] + kStepY[pass] - 1U) / kStepY[pass];
            size_t consumed = 0U;
            std::vector<uint8_t> pass_raw;
            if (!unfilter_png_pass(raw.data() + offset, raw.size() - offset, pw, ph, color_type,
                                   bit_depth, consumed, pass_raw)) {
                return GRAVITY_ERR_SYNTAX;
            }
            offset += consumed;
            const size_t row_bytes = pass_raw.size() / ph;
            for (uint32_t py = 0U; py < ph; ++py) {
                const uint32_t dy = kStartY[pass] + py * kStepY[pass];
                const uint8_t* src_row = &pass_raw[static_cast<size_t>(py) * row_bytes];
                for (uint32_t px = 0U; px < pw; ++px) {
                    const uint32_t dx = kStartX[pass] + px * kStepX[pass];
                    const size_t di =
                        (static_cast<size_t>(dy) * w + static_cast<size_t>(dx)) * kRgbaStride;
                    write_png_pixel_rgba(
                        src_row, px, color_type, bit_depth, plte, trns, &out_rgba[di]);
                }
            }
        }
    }
    return GRAVITY_OK;
}

void composite_apng_region(std::vector<uint8_t>& canvas,
                           uint32_t cw,
                           uint32_t ch,
                           const std::vector<uint8_t>& src,
                           uint32_t fw,
                           uint32_t fh,
                           uint32_t x_off,
                           uint32_t y_off,
                           uint8_t blend_op) noexcept {
    constexpr float kMaxC = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    for (uint32_t y = 0U; y < fh && (y_off + y) < ch; ++y) {
        for (uint32_t x = 0U; x < fw && (x_off + x) < cw; ++x) {
            const size_t si = (static_cast<size_t>(y) * fw + x) * kRgbaStride;
            const size_t di =
                (static_cast<size_t>(y_off + y) * cw + (x_off + x)) * kRgbaStride;
            if (blend_op == 0U) {
                std::memcpy(&canvas[di], &src[si], kRgbaStride);
            } else {
                const uint8_t sa = src[si + 3U];
                if (sa == 0U) continue;
                if (sa == static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)) {
                    std::memcpy(&canvas[di], &src[si], kRgbaStride);
                } else {
                    const float af = static_cast<float>(sa) / kMaxC;
                    const float ad = static_cast<float>(canvas[di + 3U]) / kMaxC;
                    const float ao = af + ad * (1.0F - af);
                    if (ao > 0.0F) {
                        for (size_t k = 0U; k < 3U; ++k) {
                            const float v =
                                (src[si + k] * af + canvas[di + k] * ad * (1.0F - af)) / ao;
                            canvas[di + k] = static_cast<uint8_t>(std::clamp(
                                std::lround(v), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                        }
                        canvas[di + 3U] = static_cast<uint8_t>(std::clamp(
                            std::lround(ao * kMaxC), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                    }
                }
            }
        }
    }
}

#endif /* GRAVITY_HAVE_CODEC_PNG */

#ifdef GRAVITY_HAVE_CODEC_GIF
/* =========================== GIF & ANIMATED GIF =========================== */

struct LzwBitReader {
    const uint8_t* data = nullptr;
    size_t len = 0U;
    size_t byte_pos = 0U;
    uint32_t bit_buf = 0U;
    int bit_cnt = 0;

    bool read_bits(int n, uint32_t& out) noexcept {
        while (bit_cnt < n) {
            if (byte_pos >= len) return false;
            bit_buf |= static_cast<uint32_t>(data[byte_pos++]) << bit_cnt;
            bit_cnt += 8;
        }
        out = bit_buf & ((1U << n) - 1U);
        bit_buf >>= n;
        bit_cnt -= n;
        return true;
    }
};
#endif

#ifdef GRAVITY_HAVE_CODEC_JPEG
/* ===================== JPEG BASELINE (SOF0) + PROGRESSIVE (SOF2) ===================== */

constexpr std::array<uint8_t, 64> kJpegZigzag = {
    0,  1,  8,  16, 9,  2,  3,  10,
    17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63};

struct JpegHuffTable {
    bool valid = false;
    std::array<int, 17> mincode{};
    std::array<int, 17> maxcode{};
    std::array<int, 17> valptr{};
    std::vector<uint8_t> huffval;
};

struct JpegBitReader {
    const uint8_t* data = nullptr;
    size_t len = 0U;
    size_t pos = 0U;
    uint32_t bit_buf = 0U;
    int bit_cnt = 0;

    void reset_scan(size_t new_pos) noexcept {
        pos = new_pos;
        bit_buf = 0U;
        bit_cnt = 0;
    }

    bool fill_byte() noexcept {
        if (pos >= len) return false;
        const uint8_t b = data[pos++];
        if (b == 0xFFU) {
            if (pos >= len) return false;
            const uint8_t nxt = data[pos++];
            if (nxt != 0x00U) {
                pos -= 2U;
                return false;
            }
        }
        bit_buf = (bit_buf << 8U) | b;
        bit_cnt += 8;
        return true;
    }

    bool read_bits(int n, uint32_t& out) noexcept {
        if (n == 0) {
            out = 0U;
            return true;
        }
        while (bit_cnt < n) {
            if (!fill_byte()) return false;
        }
        bit_cnt -= n;
        out = (bit_buf >> bit_cnt) & ((1U << n) - 1U);
        return true;
    }

    bool decode_huff(const JpegHuffTable& ht, uint8_t& sym) noexcept {
        int code = 0;
        for (int len_b = 1; len_b <= 16; ++len_b) {
            uint32_t bit = 0U;
            if (!read_bits(1, bit)) return false;
            code = (code << 1) | static_cast<int>(bit);
            if (ht.maxcode[len_b] >= 0 && code <= ht.maxcode[len_b]) {
                const int idx = ht.valptr[len_b] + (code - ht.mincode[len_b]);
                if (idx < 0 || static_cast<size_t>(idx) >= ht.huffval.size()) return false;
                sym = ht.huffval[static_cast<size_t>(idx)];
                return true;
            }
        }
        return false;
    }

    bool read_signed_ext(int nbits, int& out_val) noexcept {
        if (nbits == 0) {
            out_val = 0;
            return true;
        }
        uint32_t raw = 0U;
        if (!read_bits(nbits, raw)) return false;
        const uint32_t half = 1U << (nbits - 1);
        out_val = (raw < half) ? (static_cast<int>(raw) - static_cast<int>((1U << nbits) - 1U))
                               : static_cast<int>(raw);
        return true;
    }
};

void idct_8x8(const std::array<float, 64>& coef, std::array<uint8_t, 64>& out_px) noexcept {
    constexpr float kInvSqrt2 = 0.70710678118654752440F;
    constexpr float kPi16 = 3.14159265358979323846F / 16.0F;
    std::array<float, 64> tmp{};

    for (int r = 0; r < 8; ++r) {
        for (int x = 0; x < 8; ++x) {
            float sum = 0.0F;
            for (int u = 0; u < 8; ++u) {
                const float cu = (u == 0) ? kInvSqrt2 : 1.0F;
                sum += cu * coef[static_cast<size_t>(r * 8 + u)] *
                       std::cos(static_cast<float>(2 * x + 1) * static_cast<float>(u) * kPi16);
            }
            tmp[static_cast<size_t>(r * 8 + x)] = sum * 0.5F;
        }
    }
    for (int x = 0; x < 8; ++x) {
        for (int y = 0; y < 8; ++y) {
            float sum = 0.0F;
            for (int v = 0; v < 8; ++v) {
                const float cv = (v == 0) ? kInvSqrt2 : 1.0F;
                sum += cv * tmp[static_cast<size_t>(v * 8 + x)] *
                       std::cos(static_cast<float>(2 * y + 1) * static_cast<float>(v) * kPi16);
            }
            const long shifted = std::lround(sum * 0.5F + 128.0F);
            out_px[static_cast<size_t>(y * 8 + x)] = static_cast<uint8_t>(
                std::clamp(shifted, 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
        }
    }
}

void build_jpeg_huff(JpegHuffTable& ht, const uint8_t* mdata, size_t hoff, int total_vals) {
    ht.valid = true;
    std::array<uint8_t, 16> bits{};
    for (int b = 0; b < 16; ++b) bits[static_cast<size_t>(b)] = mdata[hoff - 16U + static_cast<size_t>(b)];
    ht.huffval.assign(mdata + hoff, mdata + hoff + total_vals);
    int code = 0;
    int vptr = 0;
    for (int b = 1; b <= 16; ++b) {
        const int cnt = bits[static_cast<size_t>(b - 1)];
        if (cnt == 0) {
            ht.maxcode[b] = -1;
        } else {
            ht.valptr[b] = vptr;
            ht.mincode[b] = code;
            ht.maxcode[b] = code + cnt - 1;
            vptr += cnt;
            code += cnt;
        }
        code <<= 1;
    }
}
#endif

} /* namespace */

#ifdef GRAVITY_HAVE_CODEC_PNG
bool looks_like_png(const uint8_t* bytes, size_t len) noexcept {
    return bytes != nullptr && len >= static_cast<size_t>(GRAVITY_PNG_SIGNATURE_LEN) &&
           std::memcmp(bytes, kPngSig.data(), kPngSig.size()) == 0;
}

uint32_t png_frame_count(const uint8_t* bytes, size_t len) noexcept {
    if (!looks_like_png(bytes, len)) return 0U;
    size_t pos = static_cast<size_t>(GRAVITY_PNG_SIGNATURE_LEN);
    uint32_t num_frames = 1U;
    while (pos + 12U <= len) {
        const uint32_t clen = read_be32(bytes + pos);
        const uint8_t* ctype = bytes + pos + 4U;
        const size_t dpos = pos + 8U;
        if (clen > len - dpos - 4U) break;
        if (std::memcmp(ctype, "acTL", 4U) == 0 && clen == 8U) {
            const uint32_t nf = read_be32(bytes + dpos);
            if (nf > 0U) {
                num_frames = std::min(nf, static_cast<uint32_t>(GRAVITY_CODEC_MAX_FRAMES));
            }
            break;
        }
        if (std::memcmp(ctype, "IEND", 4U) == 0) break;
        pos = dpos + clen + 4U;
    }
    return num_frames;
}

/* Hard limits for streaming oversized non-interlaced PNG downsampling (keeps heap O(out_w * out_h)). */
constexpr uint32_t kPngOversizedHardMaxDim = 65536U;
constexpr uint32_t kPngOversizedTargetDim = 1024U;
constexpr size_t kPngOversizedMaxStreamBytes = 512U * 1024U * 1024U;

GravityStatus decode_png_oversized_downsampled(uint32_t src_w,
                                               uint32_t src_h,
                                               uint8_t color_type,
                                               uint8_t bit_depth,
                                               const std::vector<uint8_t>& plte,
                                               const std::vector<uint8_t>& trns,
                                               const std::vector<uint8_t>& zdata,
                                               uint32_t& out_w,
                                               uint32_t& out_h,
                                               std::vector<uint8_t>& out_rgba) {
    if (src_w == 0U || src_h == 0U || zdata.empty() ||
        src_w > kPngOversizedHardMaxDim || src_h > kPngOversizedHardMaxDim) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }
    uint32_t channels = 1U;
    if (color_type == 2U) channels = 3U;
    else if (color_type == 4U) channels = 2U;
    else if (color_type == 6U) channels = 4U;
    const size_t bpp = static_cast<size_t>(channels) * bit_depth;
    const size_t row_bytes = (static_cast<size_t>(src_w) * bpp + 7U) / 8U;
    const size_t filter_bpp = std::max<size_t>(1U, bpp / 8U);
    size_t scan_bytes = 0U, expected_raw = 0U;
    if (!gravity_checked_add_size(1U, row_bytes, &scan_bytes) ||
        !gravity_checked_mul_size(scan_bytes, src_h, &expected_raw) ||
        expected_raw > kPngOversizedMaxStreamBytes) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }

    const uint32_t max_src = std::max(src_w, src_h);
    const double scale = static_cast<double>(kPngOversizedTargetDim) / static_cast<double>(max_src);
    out_w = std::max<uint32_t>(1U, static_cast<uint32_t>(std::lround(static_cast<double>(src_w) * scale)));
    out_h = std::max<uint32_t>(1U, static_cast<uint32_t>(std::lround(static_cast<double>(src_h) * scale)));
    if (out_w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM)) out_w = static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM);
    if (out_h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM)) out_h = static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM);

    size_t out_px = 0U, out_bytes = 0U;
    if (!gravity_checked_mul_size(out_w, out_h, &out_px) ||
        out_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(out_px, kRgbaStride, &out_bytes)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }

    struct StreamCtx {
        uint32_t src_w = 0U, src_h = 0U;
        uint32_t out_w = 0U, out_h = 0U;
        uint8_t color_type = 0U, bit_depth = 0U;
        const std::vector<uint8_t>* plte = nullptr;
        const std::vector<uint8_t>* trns = nullptr;
        size_t row_bytes = 0U;
        size_t filter_bpp = 1U;
        uint32_t cur_y = 0U;
        uint32_t cur_dy = 0U;
        size_t row_fill = 0U;
        uint8_t cur_filter = 0U;
        bool have_filter = false;
        bool bad_filter = false;
        std::vector<uint8_t> prev_row;
        std::vector<uint8_t> cur_row;
        std::vector<uint32_t> x_to_dx;
        std::vector<uint64_t> acc_rgba;
        std::vector<uint64_t> acc_cnt;
        std::vector<uint8_t>* out_rgba = nullptr;

        void flush_out_row(uint32_t dy) noexcept {
            for (uint32_t dx = 0U; dx < out_w; ++dx) {
                const uint64_t cnt = acc_cnt[dx];
                uint8_t* dst = &(*out_rgba)[(static_cast<size_t>(dy) * out_w + dx) * kRgbaStride];
                if (cnt > 0U) {
                    const size_t ai = static_cast<size_t>(dx) * kRgbaStride;
                    dst[0] = static_cast<uint8_t>((acc_rgba[ai + 0U] + cnt / 2U) / cnt);
                    dst[1] = static_cast<uint8_t>((acc_rgba[ai + 1U] + cnt / 2U) / cnt);
                    dst[2] = static_cast<uint8_t>((acc_rgba[ai + 2U] + cnt / 2U) / cnt);
                    dst[3] = static_cast<uint8_t>((acc_rgba[ai + 3U] + cnt / 2U) / cnt);
                }
            }
            std::fill(acc_rgba.begin(), acc_rgba.end(), 0ULL);
            std::fill(acc_cnt.begin(), acc_cnt.end(), 0ULL);
        }

        bool finish_scanline() noexcept {
            if (cur_y >= src_h) return false;
            const uint8_t* prev_ptr = (cur_y > 0U) ? prev_row.data() : nullptr;
            for (size_t x = 0U; x < row_bytes; ++x) {
                const uint8_t raw_b = cur_row[x];
                const int a = (x >= filter_bpp) ? cur_row[x - filter_bpp] : 0;
                const int b = (prev_ptr != nullptr) ? prev_ptr[x] : 0;
                const int c = (prev_ptr != nullptr && x >= filter_bpp) ? prev_ptr[x - filter_bpp] : 0;
                switch (cur_filter) {
                    case 0U: cur_row[x] = raw_b; break;
                    case 1U: cur_row[x] = static_cast<uint8_t>((raw_b + a) & 0xFF); break;
                    case 2U: cur_row[x] = static_cast<uint8_t>((raw_b + b) & 0xFF); break;
                    case 3U: cur_row[x] = static_cast<uint8_t>((raw_b + ((a + b) >> 1)) & 0xFF); break;
                    case 4U: cur_row[x] = static_cast<uint8_t>((raw_b + paeth_predictor(a, b, c)) & 0xFF); break;
                    default: bad_filter = true; return false;
                }
            }
            const uint32_t dy = static_cast<uint32_t>(
                (static_cast<uint64_t>(cur_y) * out_h) / src_h);
            if (dy != cur_dy) {
                flush_out_row(cur_dy);
                cur_dy = dy;
            }
            uint8_t px_rgba[4]{};
            for (uint32_t x = 0U; x < src_w; ++x) {
                write_png_pixel_rgba(cur_row.data(), x, color_type, bit_depth, *plte, *trns, px_rgba);
                const uint32_t dx = x_to_dx[x];
                const size_t ai = static_cast<size_t>(dx) * kRgbaStride;
                acc_rgba[ai + 0U] += px_rgba[0];
                acc_rgba[ai + 1U] += px_rgba[1];
                acc_rgba[ai + 2U] += px_rgba[2];
                acc_rgba[ai + 3U] += px_rgba[3];
                acc_cnt[dx] += 1ULL;
            }
            prev_row.swap(cur_row);
            ++cur_y;
            row_fill = 0U;
            have_filter = false;
            return true;
        }
    };

    out_rgba.assign(out_bytes, 0U);
    StreamCtx sctx;
    sctx.src_w = src_w;
    sctx.src_h = src_h;
    sctx.out_w = out_w;
    sctx.out_h = out_h;
    sctx.color_type = color_type;
    sctx.bit_depth = bit_depth;
    sctx.plte = &plte;
    sctx.trns = &trns;
    sctx.row_bytes = row_bytes;
    sctx.filter_bpp = filter_bpp;
    sctx.prev_row.assign(row_bytes, 0U);
    sctx.cur_row.assign(row_bytes, 0U);
    sctx.x_to_dx.resize(src_w);
    for (uint32_t x = 0U; x < src_w; ++x) {
        sctx.x_to_dx[x] = static_cast<uint32_t>((static_cast<uint64_t>(x) * out_w) / src_w);
    }
    sctx.acc_rgba.assign(static_cast<size_t>(out_w) * kRgbaStride, 0ULL);
    sctx.acc_cnt.assign(out_w, 0ULL);
    sctx.out_rgba = &out_rgba;

    auto emit_cb = [](const uint8_t* data, size_t n, void* vctx) -> bool {
        StreamCtx* sc = static_cast<StreamCtx*>(vctx);
        size_t i = 0U;
        while (i < n) {
            if (!sc->have_filter) {
                sc->cur_filter = data[i++];
                sc->have_filter = true;
                if (sc->cur_filter > 4U) { sc->bad_filter = true; return false; }
                continue;
            }
            const size_t take = std::min(n - i, sc->row_bytes - sc->row_fill);
            std::memcpy(sc->cur_row.data() + sc->row_fill, data + i, take);
            sc->row_fill += take;
            i += take;
            if (sc->row_fill == sc->row_bytes) {
                if (!sc->finish_scanline()) return false;
            }
        }
        return true;
    };

    const GravityStatus zst =
        inflate_zlib_stream_cb(zdata.data(), zdata.size(), expected_raw, emit_cb, &sctx);
    if (zst != GRAVITY_OK || sctx.bad_filter || sctx.cur_y != src_h) {
        out_rgba.clear();
        return GRAVITY_ERR_SYNTAX;
    }
    if (sctx.cur_dy < out_h) sctx.flush_out_row(sctx.cur_dy);
    return GRAVITY_OK;
}

GravityStatus decode_png_frame(const uint8_t* bytes,
                               size_t len,
                               uint32_t frame_index,
                               DecodedImageFrame& out_frame) {
    if (!looks_like_png(bytes, len)) return GRAVITY_ERR_SYNTAX;
    size_t pos = static_cast<size_t>(GRAVITY_PNG_SIGNATURE_LEN);
    bool seen_ihdr = false;
    bool seen_idat = false;
    bool seen_iend = false;
    bool seen_srgb_chunk = false;
    bool is_apng = false;
    bool is_oversized = false;
    uint32_t canvas_w = 0U, canvas_h = 0U;
    uint8_t bit_depth = 0U, color_type = 0U, interlace = 0U;
    uint8_t exif_orientation = kExifOrientNormal;
    bool have_exif_orientation = false;
    std::vector<uint8_t> icc_bytes;
    std::vector<uint8_t> plte;
    std::vector<uint8_t> trns;

    auto decode_hex_nibble = [](uint8_t ch, uint8_t& out) noexcept -> bool {
        constexpr uint8_t kHexLetterBase = 10U;
        if (ch >= '0' && ch <= '9') { out = static_cast<uint8_t>(ch - '0'); return true; }
        if (ch >= 'a' && ch <= 'f') { out = static_cast<uint8_t>(kHexLetterBase + (ch - 'a')); return true; }
        if (ch >= 'A' && ch <= 'F') { out = static_cast<uint8_t>(kHexLetterBase + (ch - 'A')); return true; }
        return false;
    };

    auto parse_raw_profile_exif_text = [&](const uint8_t* txt, size_t tlen) -> uint8_t {
        /* ImageMagick PNG zTXt 'Raw profile type exif': \nexif\n <decimal_len>\n<hex>... */
        constexpr size_t kMaxRawExifDecodedBytes = 65536U;
        constexpr size_t kExifHeaderWordLen = 4U;
        constexpr unsigned int kHexHighNibbleShift = 4U;
        size_t p = 0U;
        auto skip_ws = [&]() noexcept {
            while (p < tlen && (txt[p] == ' ' || txt[p] == '\t' || txt[p] == '\r' || txt[p] == '\n')) {
                ++p;
            }
        };
        skip_ws();
        if (p + kExifHeaderWordLen > tlen) return kExifOrientNormal;
        auto to_lower_ascii = [](uint8_t ch) noexcept -> uint8_t {
            return (ch >= 'A' && ch <= 'Z') ? static_cast<uint8_t>(ch + ('a' - 'A')) : ch;
        };
        if (to_lower_ascii(txt[p]) != 'e' || to_lower_ascii(txt[p + 1U]) != 'x' ||
            to_lower_ascii(txt[p + 2U]) != 'i' || to_lower_ascii(txt[p + 3U]) != 'f') {
            return kExifOrientNormal;
        }
        p += kExifHeaderWordLen;
        skip_ws();
        while (p < tlen && txt[p] >= '0' && txt[p] <= '9') ++p;
        skip_ws();
        std::vector<uint8_t> bin;
        bin.reserve(std::min<size_t>((tlen - p) / 2U, kMaxRawExifDecodedBytes));
        bool have_hi = false;
        uint8_t hi = 0U;
        while (p < tlen && bin.size() < kMaxRawExifDecodedBytes) {
            const uint8_t ch = txt[p++];
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') continue;
            uint8_t nib = 0U;
            if (!decode_hex_nibble(ch, nib)) break;
            if (!have_hi) {
                hi = nib;
                have_hi = true;
            } else {
                bin.push_back(static_cast<uint8_t>((hi << kHexHighNibbleShift) | nib));
                have_hi = false;
            }
        }
        return parse_exif_orientation_from_tiff(bin.data(), bin.size());
    };

    struct ApngFrame {
        uint32_t fw = 0U, fh = 0U, x_off = 0U, y_off = 0U;
        uint32_t delay_ms = 0U;
        uint8_t dispose_op = 0U;
        uint8_t blend_op = 0U;
        std::vector<uint8_t> zdata;
    };
    std::vector<ApngFrame> frames;
    std::vector<uint8_t> idat_bytes;
    int active_fctl_idx = -1;

    while (pos + 12U <= len) {
        const uint32_t clen = read_be32(bytes + pos);
        const uint8_t* ctype = bytes + pos + 4U;
        const size_t data_pos = pos + 8U;
        if (clen > len - data_pos - 4U) return GRAVITY_ERR_SYNTAX;
        const uint8_t* cdata = bytes + data_pos;

        if (std::memcmp(ctype, "IHDR", 4U) == 0) {
            if (seen_ihdr || clen != 13U) return GRAVITY_ERR_SYNTAX;
            canvas_w = read_be32(cdata);
            canvas_h = read_be32(cdata + 4U);
            bit_depth = cdata[8];
            color_type = cdata[9];
            interlace = cdata[12];
            if (canvas_w == 0U || canvas_h == 0U ||
                canvas_w > kPngOversizedHardMaxDim ||
                canvas_h > kPngOversizedHardMaxDim ||
                cdata[10] != 0U || cdata[11] != 0U || interlace > 1U) {
                return GRAVITY_ERR_SYNTAX;
            }
            size_t total_px = 0U;
            is_oversized = (canvas_w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                            canvas_h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                            !gravity_checked_mul_size(canvas_w, canvas_h, &total_px) ||
                            total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS));
            if (is_oversized && interlace != 0U) return GRAVITY_ERR_BUDGET_EXCEEDED;
            seen_ihdr = true;
        } else if (std::memcmp(ctype, "PLTE", 4U) == 0) {
            plte.assign(cdata, cdata + clen);
        } else if (std::memcmp(ctype, "tRNS", 4U) == 0) {
            trns.assign(cdata, cdata + clen);
        } else if (std::memcmp(ctype, "sRGB", 4U) == 0 && !seen_idat) {
            seen_srgb_chunk = true;
        } else if (std::memcmp(ctype, "iCCP", 4U) == 0 && !seen_idat && icc_bytes.empty()) {
            /* PNG §11.3.3.3: profile_name(1..79) + NUL + compression_method(0=zlib) + compressed ICC. */
            constexpr size_t kPngMaxKeywordBytes = 79U;
            size_t nul_pos = 0U;
            const size_t scan_lim = std::min<size_t>(clen, kPngMaxKeywordBytes + 1U);
            while (nul_pos < scan_lim && cdata[nul_pos] != 0U) ++nul_pos;
            if (nul_pos > 0U && nul_pos + 2U < clen && cdata[nul_pos] == 0U &&
                cdata[nul_pos + 1U] == 0U) {
                std::vector<uint8_t> inflated;
                if (inflate_zlib_stream(cdata + nul_pos + 2U, clen - (nul_pos + 2U), inflated) ==
                        GRAVITY_OK &&
                    inflated.size() <= kIccMaxProfileBytes) {
                    icc_bytes = std::move(inflated);
                }
            }
        } else if (std::memcmp(ctype, "eXIf", 4U) == 0 && !seen_idat && !have_exif_orientation) {
            /* W3C PNG 3rd Ed. §11.3.7 & CSS Images 3 #url-metadata: honor eXIf only before IDAT. */
            exif_orientation = parse_exif_orientation_from_tiff(cdata, clen);
            have_exif_orientation = true;
        } else if (std::memcmp(ctype, "zTXt", 4U) == 0 && !seen_idat && !have_exif_orientation) {
            static constexpr char kRawExifKeyword[] = "Raw profile type exif";
            constexpr size_t kRawExifKwLen = sizeof(kRawExifKeyword) - 1U;
            if (clen > kRawExifKwLen + 2U &&
                std::memcmp(cdata, kRawExifKeyword, kRawExifKwLen) == 0 &&
                cdata[kRawExifKwLen] == 0U && cdata[kRawExifKwLen + 1U] == 0U) {
                std::vector<uint8_t> inflated;
                if (inflate_zlib_stream(cdata + kRawExifKwLen + 2U, clen - (kRawExifKwLen + 2U),
                                        inflated) == GRAVITY_OK) {
                    exif_orientation = parse_raw_profile_exif_text(inflated.data(), inflated.size());
                    have_exif_orientation = true;
                }
            }
        } else if (std::memcmp(ctype, "acTL", 4U) == 0 && clen == 8U) {
            is_apng = true;
        } else if (std::memcmp(ctype, "fcTL", 4U) == 0 && clen == 26U) {
            if (frames.size() >= static_cast<size_t>(GRAVITY_CODEC_MAX_FRAMES)) {
                return GRAVITY_ERR_BUDGET_EXCEEDED;
            }
            ApngFrame fr{};
            fr.fw = read_be32(cdata + 4U);
            fr.fh = read_be32(cdata + 8U);
            fr.x_off = read_be32(cdata + 12U);
            fr.y_off = read_be32(cdata + 16U);
            const uint16_t dnum = read_be16(cdata + 20U);
            uint16_t dden = read_be16(cdata + 22U);
            if (dden == 0U) dden = 100U;
            fr.delay_ms = (static_cast<uint32_t>(dnum) * 1000U) / dden;
            fr.dispose_op = cdata[24];
            fr.blend_op = cdata[25];
            active_fctl_idx = static_cast<int>(frames.size());
            frames.push_back(std::move(fr));
        } else if (std::memcmp(ctype, "IDAT", 4U) == 0) {
            seen_idat = true;
            if (idat_bytes.size() + clen > static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)) {
                return GRAVITY_ERR_BUDGET_EXCEEDED;
            }
            idat_bytes.insert(idat_bytes.end(), cdata, cdata + clen);
        } else if (std::memcmp(ctype, "fdAT", 4U) == 0 && clen > 4U) {
            if (active_fctl_idx >= 0 && static_cast<size_t>(active_fctl_idx) < frames.size()) {
                auto& dst = frames[static_cast<size_t>(active_fctl_idx)].zdata;
                if (dst.size() + (clen - 4U) > static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)) {
                    return GRAVITY_ERR_BUDGET_EXCEEDED;
                }
                dst.insert(dst.end(), cdata + 4U, cdata + clen);
            }
        } else if (std::memcmp(ctype, "IEND", 4U) == 0) {
            seen_iend = true;
            break;
        }
        pos = data_pos + clen + 4U;
    }

    if (!seen_ihdr || !seen_iend) return GRAVITY_ERR_SYNTAX;
    IccRgbProfile icc_prof{};
    if (!seen_srgb_chunk && !icc_bytes.empty()) {
        (void)parse_icc_rgb_profile(icc_bytes.data(), icc_bytes.size(), icc_prof);
    }
    auto finalize_png_frame = [&](DecodedImageFrame& fr) {
        apply_icc_rgb_profile(icc_prof, fr.rgba);
        apply_exif_orientation(exif_orientation, fr.width, fr.height, fr.rgba);
    };

    if (is_oversized) {
        if (is_apng || frame_index != 0U || idat_bytes.empty()) {
            return GRAVITY_ERR_BUDGET_EXCEEDED;
        }
        out_frame.delay_ms = 0U;
        const GravityStatus st = decode_png_oversized_downsampled(
            canvas_w, canvas_h, color_type, bit_depth, plte, trns, idat_bytes,
            out_frame.width, out_frame.height, out_frame.rgba);
        if (st == GRAVITY_OK) finalize_png_frame(out_frame);
        return st;
    }
    if (!is_apng || frames.empty()) {
        if (frame_index != 0U || idat_bytes.empty()) {
            return frame_index != 0U ? GRAVITY_ERR_INVALID_ARG : GRAVITY_ERR_SYNTAX;
        }
        out_frame.width = canvas_w;
        out_frame.height = canvas_h;
        out_frame.delay_ms = 0U;
        const GravityStatus st = decode_png_region(
            canvas_w, canvas_h, color_type, bit_depth, interlace, plte, trns, idat_bytes,
            out_frame.rgba);
        if (st == GRAVITY_OK) finalize_png_frame(out_frame);
        return st;
    }

    if (frame_index >= frames.size()) return GRAVITY_ERR_INVALID_ARG;
    if (frames[0].zdata.empty()) frames[0].zdata = std::move(idat_bytes);

    std::vector<uint8_t> canvas(static_cast<size_t>(canvas_w) * canvas_h * kRgbaStride, 0U);
    std::vector<uint8_t> prev_canvas;
    for (uint32_t fi = 0U; fi <= frame_index; ++fi) {
        const ApngFrame& fr = frames[fi];
        if (fr.dispose_op == 2U) prev_canvas = canvas;
        std::vector<uint8_t> sub_rgba;
        const GravityStatus st = decode_png_region(
            fr.fw, fr.fh, color_type, bit_depth, interlace, plte, trns, fr.zdata, sub_rgba);
        if (st != GRAVITY_OK) return st;
        composite_apng_region(
            canvas, canvas_w, canvas_h, sub_rgba, fr.fw, fr.fh, fr.x_off, fr.y_off, fr.blend_op);
        if (fi == frame_index) {
            out_frame.width = canvas_w;
            out_frame.height = canvas_h;
            out_frame.delay_ms = fr.delay_ms;
            out_frame.rgba = std::move(canvas);
            finalize_png_frame(out_frame);
            return GRAVITY_OK;
        }
        if (fr.dispose_op == 1U) {
            for (uint32_t y = 0U; y < fr.fh && (fr.y_off + y) < canvas_h; ++y) {
                for (uint32_t x = 0U; x < fr.fw && (fr.x_off + x) < canvas_w; ++x) {
                    const size_t di =
                        (static_cast<size_t>(fr.y_off + y) * canvas_w + (fr.x_off + x)) * kRgbaStride;
                    std::memset(&canvas[di], 0, kRgbaStride);
                }
            }
        } else if (fr.dispose_op == 2U && prev_canvas.size() == canvas.size()) {
            canvas = prev_canvas;
        }
    }
    return GRAVITY_ERR_INTERNAL;
}
#endif

#ifdef GRAVITY_HAVE_CODEC_GIF
bool looks_like_gif(const uint8_t* bytes, size_t len) noexcept {
    if (bytes == nullptr || len < 6U) return false;
    return std::memcmp(bytes, "GIF87a", 6U) == 0 || std::memcmp(bytes, "GIF89a", 6U) == 0;
}

uint32_t gif_frame_count(const uint8_t* bytes, size_t len) noexcept {
    if (!looks_like_gif(bytes, len) || len < 13U) return 0U;
    const uint8_t gpacked = bytes[10];
    size_t pos = 13U;
    if ((gpacked & 0x80U) != 0U) {
        const size_t gct_bytes = (1ULL << ((gpacked & 0x07U) + 1U)) * 3U;
        if (pos + gct_bytes > len) return 0U;
        pos += gct_bytes;
    }
    uint32_t frames = 0U;
    while (pos < len) {
        const uint8_t block = bytes[pos++];
        if (block == 0x3BU) break;
        if (block == 0x21U) {
            if (pos >= len) break;
            ++pos;
            while (pos < len) {
                const uint8_t sub = bytes[pos++];
                if (sub == 0U) break;
                if (pos + sub > len) return frames;
                pos += sub;
            }
        } else if (block == 0x2CU) {
            if (pos + 9U > len) break;
            const uint8_t ipacked = bytes[pos + 8U];
            pos += 9U;
            if ((ipacked & 0x80U) != 0U) {
                const size_t lct_bytes = (1ULL << ((ipacked & 0x07U) + 1U)) * 3U;
                if (pos + lct_bytes > len) break;
                pos += lct_bytes;
            }
            if (pos >= len) break;
            ++pos;
            while (pos < len) {
                const uint8_t sub = bytes[pos++];
                if (sub == 0U) break;
                if (pos + sub > len) return frames;
                pos += sub;
            }
            ++frames;
            if (frames >= static_cast<uint32_t>(GRAVITY_CODEC_MAX_FRAMES)) break;
        } else {
            break;
        }
    }
    return frames;
}

GravityStatus decode_gif_frame(const uint8_t* bytes,
                               size_t len,
                               uint32_t frame_index,
                               DecodedImageFrame& out_frame) {
    if (!looks_like_gif(bytes, len) || len < 13U) return GRAVITY_ERR_SYNTAX;
    const uint32_t canvas_w = read_le16(bytes + 6U);
    const uint32_t canvas_h = read_le16(bytes + 8U);
    const uint8_t gpacked = bytes[10];
    if (canvas_w == 0U || canvas_h == 0U ||
        canvas_w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
        canvas_h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM)) {
        return GRAVITY_ERR_SYNTAX;
    }

    size_t total_px = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(canvas_w, canvas_h, &total_px) ||
        total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }

    size_t pos = 13U;
    std::vector<uint8_t> gct;
    if ((gpacked & 0x80U) != 0U) {
        const size_t gct_bytes = (1ULL << ((gpacked & 0x07U) + 1U)) * 3U;
        if (pos + gct_bytes > len) return GRAVITY_ERR_SYNTAX;
        gct.assign(bytes + pos, bytes + pos + gct_bytes);
        pos += gct_bytes;
    }

    std::vector<uint8_t> canvas(rgba_bytes, 0U);
    std::vector<uint8_t> prev_canvas;
    int trans_idx = -1;
    uint8_t disposal = 0U;
    uint32_t delay_ms = 0U;
    uint32_t cur_frame = 0U;

    while (pos < len) {
        const uint8_t block = bytes[pos++];
        if (block == 0x3BU) break;
        if (block == 0x21U) {
            if (pos >= len) return GRAVITY_ERR_SYNTAX;
            const uint8_t label = bytes[pos++];
            if (label == 0xF9U && pos + 5U <= len && bytes[pos] == 4U) {
                const uint8_t gce = bytes[pos + 1U];
                disposal = (gce >> 2U) & 0x07U;
                delay_ms = static_cast<uint32_t>(read_le16(bytes + pos + 2U)) * 10U;
                trans_idx = ((gce & 0x01U) != 0U) ? static_cast<int>(bytes[pos + 4U]) : -1;
            }
            while (pos < len) {
                const uint8_t sub_len = bytes[pos++];
                if (sub_len == 0U) break;
                if (pos + sub_len > len) return GRAVITY_ERR_SYNTAX;
                pos += sub_len;
            }
        } else if (block == 0x2CU) {
            if (pos + 9U > len) return GRAVITY_ERR_SYNTAX;
            const uint32_t ix = read_le16(bytes + pos);
            const uint32_t iy = read_le16(bytes + pos + 2U);
            const uint32_t iw = read_le16(bytes + pos + 4U);
            const uint32_t ih = read_le16(bytes + pos + 6U);
            const uint8_t ipacked = bytes[pos + 8U];
            pos += 9U;

            std::vector<uint8_t> lct = gct;
            if ((ipacked & 0x80U) != 0U) {
                const size_t lct_bytes = (1ULL << ((ipacked & 0x07U) + 1U)) * 3U;
                if (pos + lct_bytes > len) return GRAVITY_ERR_SYNTAX;
                lct.assign(bytes + pos, bytes + pos + lct_bytes);
                pos += lct_bytes;
            }
            if (pos >= len || iw == 0U || ih == 0U || ix + iw > canvas_w || iy + ih > canvas_h) {
                return GRAVITY_ERR_SYNTAX;
            }
            const uint8_t min_cs = bytes[pos++];
            if (min_cs < 2U || min_cs > 8U) return GRAVITY_ERR_SYNTAX;

            std::vector<uint8_t> lzw_bytes;
            while (pos < len) {
                const uint8_t sz = bytes[pos++];
                if (sz == 0U) break;
                if (pos + sz > len) return GRAVITY_ERR_SYNTAX;
                lzw_bytes.insert(lzw_bytes.end(), bytes + pos, bytes + pos + sz);
                pos += sz;
            }

            if (disposal == 3U) prev_canvas = canvas;

            const uint16_t clear_code = static_cast<uint16_t>(1U << min_cs);
            const uint16_t eoi_code = static_cast<uint16_t>(clear_code + 1U);
            constexpr uint16_t kMaxDict = 1U << GRAVITY_GIF_MAX_LZW_BITS;
            std::array<uint16_t, kMaxDict> prefix{};
            std::array<uint8_t, kMaxDict> suffix{};
            std::array<uint8_t, kMaxDict> stack{};
            for (uint16_t i = 0U; i < clear_code; ++i) suffix[i] = static_cast<uint8_t>(i);

            uint16_t avail = static_cast<uint16_t>(eoi_code + 1U);
            int code_size = static_cast<int>(min_cs) + 1;
            uint16_t old_code = UINT16_MAX;
            uint8_t first_char = 0U;

            LzwBitReader br{lzw_bytes.data(), lzw_bytes.size(), 0U, 0U, 0};
            std::vector<uint8_t> indices;
            indices.reserve(static_cast<size_t>(iw) * ih);

            while (indices.size() < static_cast<size_t>(iw) * ih) {
                uint32_t code_u32 = 0U;
                if (!br.read_bits(code_size, code_u32)) break;
                const uint16_t code = static_cast<uint16_t>(code_u32);
                if (code == clear_code) {
                    code_size = static_cast<int>(min_cs) + 1;
                    avail = static_cast<uint16_t>(eoi_code + 1U);
                    old_code = UINT16_MAX;
                    continue;
                }
                if (code == eoi_code) break;
                if (old_code == UINT16_MAX) {
                    if (code >= clear_code) return GRAVITY_ERR_SYNTAX;
                    indices.push_back(static_cast<uint8_t>(code));
                    old_code = code;
                    first_char = static_cast<uint8_t>(code);
                    continue;
                }
                uint16_t cur = code;
                size_t sp = 0U;
                if (cur >= avail) {
                    if (cur != avail) return GRAVITY_ERR_SYNTAX;
                    stack[sp++] = first_char;
                    cur = old_code;
                }
                while (cur >= clear_code && sp < kMaxDict) {
                    stack[sp++] = suffix[cur];
                    cur = prefix[cur];
                }
                if (sp >= kMaxDict) return GRAVITY_ERR_SYNTAX;
                first_char = suffix[cur];
                stack[sp++] = first_char;
                while (sp > 0U && indices.size() < static_cast<size_t>(iw) * ih) {
                    indices.push_back(stack[--sp]);
                }
                if (avail < kMaxDict) {
                    prefix[avail] = old_code;
                    suffix[avail] = first_char;
                    ++avail;
                    if (avail == (1U << code_size) && code_size < GRAVITY_GIF_MAX_LZW_BITS) {
                        ++code_size;
                    }
                }
                old_code = code;
            }
            if (indices.size() < static_cast<size_t>(iw) * ih) return GRAVITY_ERR_SYNTAX;

            const bool interlaced = (ipacked & 0x40U) != 0U;
            static constexpr std::array<uint32_t, 4> kGifStart = {0U, 4U, 2U, 1U};
            static constexpr std::array<uint32_t, 4> kGifStep = {8U, 8U, 4U, 2U};
            size_t src_row = 0U;
            auto emit_row = [&](uint32_t local_y) {
                for (uint32_t x = 0U; x < iw; ++x) {
                    const uint8_t cidx = indices[src_row * iw + x];
                    if (static_cast<int>(cidx) == trans_idx) continue;
                    const size_t pi = static_cast<size_t>(cidx) * 3U;
                    if (pi + 2U < lct.size()) {
                        const size_t di =
                            (static_cast<size_t>(iy + local_y) * canvas_w + (ix + x)) * kRgbaStride;
                        canvas[di + 0U] = lct[pi + 0U];
                        canvas[di + 1U] = lct[pi + 1U];
                        canvas[di + 2U] = lct[pi + 2U];
                        canvas[di + 3U] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
                    }
                }
                ++src_row;
            };
            if (!interlaced) {
                for (uint32_t y = 0U; y < ih; ++y) emit_row(y);
            } else {
                for (size_t pass = 0U; pass < 4U; ++pass) {
                    for (uint32_t y = kGifStart[pass]; y < ih; y += kGifStep[pass]) emit_row(y);
                }
            }

            if (cur_frame == frame_index) {
                out_frame.width = canvas_w;
                out_frame.height = canvas_h;
                out_frame.delay_ms = delay_ms;
                out_frame.rgba = std::move(canvas);
                return GRAVITY_OK;
            }
            if (disposal == 2U) {
                for (uint32_t y = 0U; y < ih; ++y) {
                    for (uint32_t x = 0U; x < iw; ++x) {
                        const size_t di =
                            (static_cast<size_t>(iy + y) * canvas_w + (ix + x)) * kRgbaStride;
                        std::memset(&canvas[di], 0, kRgbaStride);
                    }
                }
            } else if (disposal == 3U && prev_canvas.size() == canvas.size()) {
                canvas = prev_canvas;
            }
            trans_idx = -1;
            disposal = 0U;
            delay_ms = 0U;
            ++cur_frame;
        }
    }
    return GRAVITY_ERR_INVALID_ARG;
}
#endif

#ifdef GRAVITY_HAVE_CODEC_JPEG
bool looks_like_jpeg(const uint8_t* bytes, size_t len) noexcept {
    return bytes != nullptr && len >= 3U && bytes[0] == 0xFFU && bytes[1] == 0xD8U && bytes[2] == 0xFFU;
}

GravityStatus decode_jpeg(const uint8_t* bytes,
                          size_t len,
                          uint32_t& out_w,
                          uint32_t& out_h,
                          std::vector<uint8_t>& out_rgba) {
    if (!looks_like_jpeg(bytes, len)) return GRAVITY_ERR_SYNTAX;

    struct CompInfo {
        uint8_t id = 0U;
        uint8_t h_samp = 1U;
        uint8_t v_samp = 1U;
        uint8_t qt_idx = 0U;
        uint8_t dc_tbl = 0U;
        uint8_t ac_tbl = 0U;
        int dc_pred = 0;
        std::vector<int> prog_coefs; /* mcus_x * mcus_y * h_samp * v_samp * 64 */
    };
    std::array<std::array<uint16_t, 64>, 4> qtables{};
    std::array<bool, 4> qt_valid{};
    std::array<JpegHuffTable, 4> dc_huff{};
    std::array<JpegHuffTable, 4> ac_huff{};
    std::array<CompInfo, 3> comps{};
    uint8_t ncomp = 0U;
    uint32_t w = 0U, h = 0U;
    uint16_t restart_interval = 0U;
    bool seen_sof = false;
    bool is_progressive = false;

    uint8_t max_h = 1U, max_v = 1U;
    uint32_t mcu_w = 8U, mcu_h = 8U, mcus_x = 0U, mcus_y = 0U;

    size_t pos = 2U;
    bool handled_baseline = false;
    uint8_t exif_orientation = kExifOrientNormal;
    bool have_exif_orientation = false;
    constexpr size_t kMaxJpegIccChunks = 64U;
    constexpr size_t kJpegIccHeaderLen = 14U;
    constexpr uint8_t kJpegMarkerApp1 = 0xE1U;
    constexpr uint8_t kJpegMarkerApp2 = 0xE2U;
    constexpr size_t kJpegIccSigLen = 12U;
    uint8_t icc_chunk_total = 0U;
    std::vector<std::vector<uint8_t>> icc_chunks;

    while (pos + 1U < len) {
        while (pos < len && bytes[pos] != 0xFFU) ++pos;
        while (pos < len && bytes[pos] == 0xFFU) ++pos;
        if (pos >= len) break;
        const uint8_t marker = bytes[pos++];
        if (marker == 0xD9U || marker == 0x00U) break;
        if (marker >= 0xD0U && marker <= 0xD7U) continue;
        if (pos + 2U > len) return GRAVITY_ERR_SYNTAX;
        const uint16_t mlen = read_be16(bytes + pos);
        if (mlen < 2U || pos + mlen > len) return GRAVITY_ERR_SYNTAX;
        const uint8_t* mdata = bytes + pos + 2U;
        const size_t mdlen = mlen - 2U;

        if (marker == kJpegMarkerApp1) { /* APP1: Exif orientation */
            if (!have_exif_orientation && mdlen > kExifApp1PrefixLen &&
                std::memcmp(mdata, "Exif\0\0", kExifApp1PrefixLen) == 0) {
                exif_orientation = parse_exif_orientation_from_tiff(
                    mdata + kExifApp1PrefixLen, mdlen - kExifApp1PrefixLen);
                have_exif_orientation = true;
            }
            pos += mlen;
            continue;
        } else if (marker == kJpegMarkerApp2) { /* APP2: ICC_PROFILE multi-chunk */
            if (mdlen > kJpegIccHeaderLen && std::memcmp(mdata, "ICC_PROFILE\0", kJpegIccSigLen) == 0) {
                const uint8_t seq = mdata[kJpegIccSigLen];
                const uint8_t total = mdata[kJpegIccSigLen + 1U];
                if (seq >= 1U && total >= 1U && seq <= total && total <= kMaxJpegIccChunks) {
                    if (icc_chunk_total == 0U) {
                        icc_chunk_total = total;
                        icc_chunks.resize(total);
                    }
                    if (icc_chunk_total == total && icc_chunks[seq - 1U].empty()) {
                        icc_chunks[seq - 1U].assign(mdata + kJpegIccHeaderLen, mdata + mdlen);
                    }
                }
            }
            pos += mlen;
            continue;
        } else if (marker == 0xDBU) { /* DQT */
            size_t qoff = 0U;
            while (qoff < mdlen) {
                const uint8_t pq_tq = mdata[qoff++];
                const uint8_t prec = pq_tq >> 4U;
                const uint8_t tid = pq_tq & 0x0FU;
                const size_t need = (prec == 0U) ? 64U : 128U;
                if (tid >= 4U || qoff + need > mdlen) return GRAVITY_ERR_SYNTAX;
                for (size_t k = 0U; k < 64U; ++k) {
                    qtables[tid][k] = (prec == 0U) ? mdata[qoff + k] : read_be16(mdata + qoff + 2U * k);
                }
                qt_valid[tid] = true;
                qoff += need;
            }
        } else if (marker == 0xC4U) { /* DHT */
            size_t hoff = 0U;
            while (hoff < mdlen) {
                if (hoff + 17U > mdlen) return GRAVITY_ERR_SYNTAX;
                const uint8_t tc_th = mdata[hoff++];
                const uint8_t cls = tc_th >> 4U;
                const uint8_t tid = tc_th & 0x0FU;
                if (cls > 1U || tid >= 4U) return GRAVITY_ERR_SYNTAX;
                int total_vals = 0;
                for (int b = 0; b < 16; ++b) total_vals += mdata[hoff + static_cast<size_t>(b)];
                hoff += 16U;
                constexpr int kMaxJpegHuffSymbols = 256;
                if (total_vals > kMaxJpegHuffSymbols || hoff + static_cast<size_t>(total_vals) > mdlen) {
                    return GRAVITY_ERR_SYNTAX;
                }
                JpegHuffTable& ht = (cls == 0U) ? dc_huff[tid] : ac_huff[tid];
                build_jpeg_huff(ht, mdata, hoff, total_vals);
                hoff += static_cast<size_t>(total_vals);
            }
        } else if (marker == 0xDDU) { /* DRI */
            if (mdlen == 2U) restart_interval = read_be16(mdata);
        } else if (marker == 0xC0U || marker == 0xC2U) { /* SOF0 Baseline or SOF2 Progressive */
            if (mdlen < 6U || mdata[0] != 8U) return GRAVITY_ERR_SYNTAX;
            is_progressive = (marker == 0xC2U);
            h = read_be16(mdata + 1U);
            w = read_be16(mdata + 3U);
            ncomp = mdata[5];
            if (w == 0U || h == 0U || w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                (ncomp != 1U && ncomp != 3U) || mdlen < 6U + static_cast<size_t>(ncomp) * 3U) {
                return GRAVITY_ERR_SYNTAX;
            }
            max_h = 1U;
            max_v = 1U;
            for (uint8_t c = 0U; c < ncomp; ++c) {
                comps[c].id = mdata[6U + c * 3U];
                const uint8_t hv = mdata[6U + c * 3U + 1U];
                comps[c].h_samp = std::max<uint8_t>(1U, hv >> 4U);
                comps[c].v_samp = std::max<uint8_t>(1U, hv & 0x0FU);
                comps[c].qt_idx = mdata[6U + c * 3U + 2U];
                if (comps[c].qt_idx >= 4U || comps[c].h_samp > 2U || comps[c].v_samp > 2U) {
                    return GRAVITY_ERR_SYNTAX;
                }
                max_h = std::max(max_h, comps[c].h_samp);
                max_v = std::max(max_v, comps[c].v_samp);
            }
            mcu_w = max_h * 8U;
            mcu_h = max_v * 8U;
            mcus_x = (w + mcu_w - 1U) / mcu_w;
            mcus_y = (h + mcu_h - 1U) / mcu_h;
            if (is_progressive) {
                for (uint8_t c = 0U; c < ncomp; ++c) {
                    const size_t blk_cnt = static_cast<size_t>(mcus_x) * mcus_y *
                                           comps[c].h_samp * comps[c].v_samp;
                    comps[c].prog_coefs.assign(blk_cnt * 64U, 0);
                }
            }
            seen_sof = true;
        } else if (marker == 0xDAU) { /* SOS */
            if (!seen_sof || mdlen < 4U) return GRAVITY_ERR_SYNTAX;
            const uint8_t s_comp = mdata[0];
            if (s_comp == 0U || s_comp > ncomp || mdlen < 1U + static_cast<size_t>(s_comp) * 2U + 3U) {
                return GRAVITY_ERR_SYNTAX;
            }
            std::array<uint8_t, 3> scan_cidx{};
            for (uint8_t sc = 0U; sc < s_comp; ++sc) {
                const uint8_t cid = mdata[1U + sc * 2U];
                const uint8_t tbl = mdata[1U + sc * 2U + 1U];
                uint8_t found = ncomp;
                for (uint8_t c = 0U; c < ncomp; ++c) {
                    if (comps[c].id == cid) {
                        comps[c].dc_tbl = tbl >> 4U;
                        comps[c].ac_tbl = tbl & 0x0FU;
                        found = c;
                        break;
                    }
                }
                if (found >= ncomp) return GRAVITY_ERR_SYNTAX;
                scan_cidx[sc] = found;
            }
            const uint8_t ss = mdata[1U + s_comp * 2U];
            const uint8_t se = mdata[2U + s_comp * 2U];
            const uint8_t ah_al = mdata[3U + s_comp * 2U];
            const uint8_t ah = ah_al >> 4U;
            const uint8_t al = ah_al & 0x0FU;
            pos += mlen;

            if (!is_progressive) {
                if (s_comp != ncomp) return GRAVITY_ERR_SYNTAX;
                size_t total_px = 0U, rgba_bytes = 0U;
                if (!gravity_checked_mul_size(w, h, &total_px) ||
                    total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
                    !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
                    return GRAVITY_ERR_BUDGET_EXCEEDED;
                }
                out_w = w;
                out_h = h;
                out_rgba.assign(rgba_bytes, static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX));
                JpegBitReader br{bytes, len, pos, 0U, 0};

                auto decode_block = [&](CompInfo& comp, std::array<uint8_t, 64>& px_out) -> bool {
                    if (comp.dc_tbl >= 4U || comp.ac_tbl >= 4U || !dc_huff[comp.dc_tbl].valid ||
                        !ac_huff[comp.ac_tbl].valid || !qt_valid[comp.qt_idx]) {
                        return false;
                    }
                    std::array<int, 64> zz{};
                    uint8_t dcsym = 0U;
                    if (!br.decode_huff(dc_huff[comp.dc_tbl], dcsym)) return false;
                    int dc_diff = 0;
                    if (!br.read_signed_ext(dcsym & 0x0FU, dc_diff)) return false;
                    comp.dc_pred += dc_diff;
                    zz[0] = comp.dc_pred;
                    size_t k = 1U;
                    while (k < 64U) {
                        uint8_t rsss = 0U;
                        if (!br.decode_huff(ac_huff[comp.ac_tbl], rsss)) return false;
                        if (rsss == 0x00U) break;
                        if (rsss == 0xF0U) { k += 16U; continue; }
                        k += (rsss >> 4U);
                        if (k >= 64U) return false;
                        int ac_val = 0;
                        if (!br.read_signed_ext(rsss & 0x0FU, ac_val)) return false;
                        zz[k++] = ac_val;
                    }
                    std::array<float, 64> coef{};
                    const auto& qt = qtables[comp.qt_idx];
                    for (size_t i = 0U; i < 64U; ++i) {
                        coef[kJpegZigzag[i]] = static_cast<float>(zz[i] * static_cast<int>(qt[i]));
                    }
                    idct_8x8(coef, px_out);
                    return true;
                };

                uint32_t mcu_idx = 0U;
                std::array<std::array<std::array<uint8_t, 64>, 4>, 3> blocks{};
                for (uint32_t my = 0U; my < mcus_y; ++my) {
                    for (uint32_t mx = 0U; mx < mcus_x; ++mx) {
                        if (restart_interval > 0U && mcu_idx > 0U && (mcu_idx % restart_interval) == 0U) {
                            for (uint8_t c = 0U; c < ncomp; ++c) comps[c].dc_pred = 0;
                            size_t rpos = br.pos;
                            while (rpos + 1U < len && bytes[rpos] != 0xFFU) ++rpos;
                            if (rpos + 1U < len && bytes[rpos] == 0xFFU &&
                                bytes[rpos + 1U] >= 0xD0U && bytes[rpos + 1U] <= 0xD7U) {
                                br.reset_scan(rpos + 2U);
                            }
                        }
                        ++mcu_idx;
                        for (uint8_t c = 0U; c < ncomp; ++c) {
                            const uint8_t cnt = comps[c].h_samp * comps[c].v_samp;
                            for (uint8_t bi = 0U; bi < cnt; ++bi) {
                                if (!decode_block(comps[c], blocks[c][bi])) return GRAVITY_ERR_SYNTAX;
                            }
                        }
                        for (uint32_t ly = 0U; ly < mcu_h; ++ly) {
                            const uint32_t py = my * mcu_h + ly;
                            if (py >= h) continue;
                            for (uint32_t lx = 0U; lx < mcu_w; ++lx) {
                                const uint32_t px = mx * mcu_w + lx;
                                if (px >= w) continue;
                                auto sample_comp = [&](uint8_t c) -> float {
                                    const uint32_t cx = (lx * comps[c].h_samp) / max_h;
                                    const uint32_t cy = (ly * comps[c].v_samp) / max_v;
                                    const uint32_t bi = (cy / 8U) * comps[c].h_samp + (cx / 8U);
                                    return static_cast<float>(blocks[c][bi][(cy & 7U) * 8U + (cx & 7U)]);
                                };
                                const size_t di = (static_cast<size_t>(py) * w + px) * kRgbaStride;
                                if (ncomp == 1U) {
                                    const uint8_t yv = static_cast<uint8_t>(sample_comp(0U));
                                    out_rgba[di + 0U] = yv;
                                    out_rgba[di + 1U] = yv;
                                    out_rgba[di + 2U] = yv;
                                } else {
                                    const float yv = sample_comp(0U);
                                    const float cb = sample_comp(1U) - 128.0F;
                                    const float cr = sample_comp(2U) - 128.0F;
                                    out_rgba[di + 0U] = static_cast<uint8_t>(std::clamp(
                                        std::lround(yv + 1.402F * cr), 0L,
                                        static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                                    out_rgba[di + 1U] = static_cast<uint8_t>(std::clamp(
                                        std::lround(yv - 0.344136F * cb - 0.714136F * cr), 0L,
                                        static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                                    out_rgba[di + 2U] = static_cast<uint8_t>(std::clamp(
                                        std::lround(yv + 1.772F * cb), 0L,
                                        static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                                }
                                out_rgba[di + 3U] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
                            }
                        }
                    }
                }
                handled_baseline = true;
                break;
            }

            /* Progressive scan decoder */
            if (ss > se || se >= 64U) return GRAVITY_ERR_SYNTAX;
            for (uint8_t c = 0U; c < ncomp; ++c) comps[c].dc_pred = 0;
            JpegBitReader br{bytes, len, pos, 0U, 0};
            uint32_t eobrun = 0U;
            uint32_t rst_idx = 0U;

            auto handle_restart = [&]() {
                if (restart_interval > 0U && rst_idx > 0U && (rst_idx % restart_interval) == 0U) {
                    for (uint8_t c = 0U; c < ncomp; ++c) comps[c].dc_pred = 0;
                    eobrun = 0U;
                    size_t rpos = br.pos;
                    while (rpos + 1U < len && bytes[rpos] != 0xFFU) ++rpos;
                    if (rpos + 1U < len && bytes[rpos] == 0xFFU &&
                        bytes[rpos + 1U] >= 0xD0U && bytes[rpos + 1U] <= 0xD7U) {
                        br.reset_scan(rpos + 2U);
                    }
                }
                ++rst_idx;
            };

            if (ss == 0U) {
                for (uint32_t my = 0U; my < mcus_y; ++my) {
                    for (uint32_t mx = 0U; mx < mcus_x; ++mx) {
                        handle_restart();
                        for (uint8_t si = 0U; si < s_comp; ++si) {
                            CompInfo& comp = comps[scan_cidx[si]];
                            if (comp.dc_tbl >= 4U || (ah == 0U && !dc_huff[comp.dc_tbl].valid)) {
                                return GRAVITY_ERR_SYNTAX;
                            }
                            const size_t mcu_base =
                                (static_cast<size_t>(my) * mcus_x + mx) * comp.h_samp * comp.v_samp;
                            const uint8_t cnt = comp.h_samp * comp.v_samp;
                            for (uint8_t bi = 0U; bi < cnt; ++bi) {
                                int* coef = &comp.prog_coefs[(mcu_base + bi) * 64U];
                                if (ah == 0U) {
                                    uint8_t dcsym = 0U;
                                    if (!br.decode_huff(dc_huff[comp.dc_tbl], dcsym)) {
                                        return GRAVITY_ERR_SYNTAX;
                                    }
                                    int dc_diff = 0;
                                    if (!br.read_signed_ext(dcsym & 0x0FU, dc_diff)) {
                                        return GRAVITY_ERR_SYNTAX;
                                    }
                                    comp.dc_pred += dc_diff;
                                    coef[0] = comp.dc_pred << al;
                                } else {
                                    uint32_t bit = 0U;
                                    if (!br.read_bits(1, bit)) return GRAVITY_ERR_SYNTAX;
                                    if (bit != 0U) coef[0] |= (1 << al);
                                }
                            }
                        }
                    }
                }
            } else {
                if (s_comp != 1U) return GRAVITY_ERR_SYNTAX;
                CompInfo& comp = comps[scan_cidx[0]];
                if (comp.ac_tbl >= 4U || !ac_huff[comp.ac_tbl].valid) return GRAVITY_ERR_SYNTAX;
                const uint32_t bx_cnt = mcus_x * comp.h_samp;
                const uint32_t by_cnt = mcus_y * comp.v_samp;
                const uint32_t valid_bx =
                    std::min(bx_cnt, ((w * comp.h_samp) / max_h + 7U) / 8U);
                const uint32_t valid_by =
                    std::min(by_cnt, ((h * comp.v_samp) / max_v + 7U) / 8U);
                const int p1 = 1 << al;
                const int m1 = -(1 << al);

                for (uint32_t by = 0U; by < valid_by; ++by) {
                    for (uint32_t bx = 0U; bx < valid_bx; ++bx) {
                        handle_restart();
                        const uint32_t my = by / comp.v_samp;
                        const uint32_t mx = bx / comp.h_samp;
                        const uint32_t bi = (by % comp.v_samp) * comp.h_samp + (bx % comp.h_samp);
                        const size_t block_idx =
                            (static_cast<size_t>(my) * mcus_x + mx) * comp.h_samp * comp.v_samp + bi;
                        int* coef = &comp.prog_coefs[block_idx * 64U];

                        if (ah == 0U) {
                            if (eobrun > 0U) {
                                --eobrun;
                                continue;
                            }
                            uint8_t k = ss;
                            while (k <= se) {
                                uint8_t rsss = 0U;
                                if (!br.decode_huff(ac_huff[comp.ac_tbl], rsss)) {
                                    return GRAVITY_ERR_SYNTAX;
                                }
                                const uint8_t r = rsss >> 4U;
                                const uint8_t s = rsss & 0x0FU;
                                if (s != 0U) {
                                    k = static_cast<uint8_t>(k + r);
                                    if (k > se) return GRAVITY_ERR_SYNTAX;
                                    int val = 0;
                                    if (!br.read_signed_ext(s, val)) return GRAVITY_ERR_SYNTAX;
                                    coef[k++] = val * p1;
                                } else {
                                    if (r == 15U) {
                                        k = static_cast<uint8_t>(k + 16U);
                                    } else {
                                        uint32_t ex = 0U;
                                        if (!br.read_bits(r, ex)) return GRAVITY_ERR_SYNTAX;
                                        eobrun = (1U << r) + ex - 1U;
                                        break;
                                    }
                                }
                            }
                        } else {
                            uint8_t k = ss;
                            if (eobrun > 0U) {
                                while (k <= se) {
                                    if (coef[k] != 0) {
                                        uint32_t bit = 0U;
                                        if (!br.read_bits(1, bit)) return GRAVITY_ERR_SYNTAX;
                                        if (bit != 0U && (coef[k] & p1) == 0) {
                                            coef[k] += (coef[k] > 0) ? p1 : m1;
                                        }
                                    }
                                    ++k;
                                }
                                --eobrun;
                                continue;
                            }
                            while (k <= se) {
                                uint8_t rsss = 0U;
                                if (!br.decode_huff(ac_huff[comp.ac_tbl], rsss)) {
                                    return GRAVITY_ERR_SYNTAX;
                                }
                                uint8_t r = rsss >> 4U;
                                const uint8_t s = rsss & 0x0FU;
                                int new_val = 0;
                                if (s != 0U) {
                                    if (s != 1U) return GRAVITY_ERR_SYNTAX;
                                    uint32_t sign_bit = 0U;
                                    if (!br.read_bits(1, sign_bit)) return GRAVITY_ERR_SYNTAX;
                                    new_val = (sign_bit != 0U) ? p1 : m1;
                                } else if (r != 15U) {
                                    uint32_t ex = 0U;
                                    if (!br.read_bits(r, ex)) return GRAVITY_ERR_SYNTAX;
                                    eobrun = (1U << r) + ex;
                                    while (k <= se) {
                                        if (coef[k] != 0) {
                                            uint32_t bit = 0U;
                                            if (!br.read_bits(1, bit)) return GRAVITY_ERR_SYNTAX;
                                            if (bit != 0U && (coef[k] & p1) == 0) {
                                                coef[k] += (coef[k] > 0) ? p1 : m1;
                                            }
                                        }
                                        ++k;
                                    }
                                    if (eobrun > 0U) --eobrun;
                                    break;
                                }
                                while (k <= se) {
                                    if (coef[k] != 0) {
                                        uint32_t bit = 0U;
                                        if (!br.read_bits(1, bit)) return GRAVITY_ERR_SYNTAX;
                                        if (bit != 0U && (coef[k] & p1) == 0) {
                                            coef[k] += (coef[k] > 0) ? p1 : m1;
                                        }
                                        ++k;
                                    } else {
                                        if (r == 0U) {
                                            if (s != 0U) coef[k] = new_val;
                                            ++k;
                                            break;
                                        }
                                        --r;
                                        ++k;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            pos = br.pos;
            continue;
        }
        pos += mlen;
    }

    auto finalize_jpeg_output = [&]() {
        if (icc_chunk_total > 0U && icc_chunks.size() == icc_chunk_total) {
            std::vector<uint8_t> icc_buf;
            bool complete = true;
            for (const auto& ch : icc_chunks) {
                if (ch.empty() || icc_buf.size() + ch.size() > kIccMaxProfileBytes) {
                    complete = false;
                    break;
                }
                icc_buf.insert(icc_buf.end(), ch.begin(), ch.end());
            }
            if (complete) {
                IccRgbProfile prof{};
                if (parse_icc_rgb_profile(icc_buf.data(), icc_buf.size(), prof)) {
                    apply_icc_rgb_profile(prof, out_rgba);
                }
            }
        }
        apply_exif_orientation(exif_orientation, out_w, out_h, out_rgba);
    };

    if (handled_baseline) {
        finalize_jpeg_output();
        return GRAVITY_OK;
    }
    if (!seen_sof || !is_progressive || w == 0U || h == 0U) return GRAVITY_ERR_SYNTAX;

    size_t total_px = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(w, h, &total_px) ||
        total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }
    out_w = w;
    out_h = h;
    out_rgba.assign(rgba_bytes, static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX));

    std::array<std::array<std::array<uint8_t, 64>, 4>, 3> blocks{};
    for (uint32_t my = 0U; my < mcus_y; ++my) {
        for (uint32_t mx = 0U; mx < mcus_x; ++mx) {
            for (uint8_t c = 0U; c < ncomp; ++c) {
                if (!qt_valid[comps[c].qt_idx]) return GRAVITY_ERR_SYNTAX;
                const auto& qt = qtables[comps[c].qt_idx];
                const size_t mcu_base =
                    (static_cast<size_t>(my) * mcus_x + mx) * comps[c].h_samp * comps[c].v_samp;
                const uint8_t cnt = comps[c].h_samp * comps[c].v_samp;
                for (uint8_t bi = 0U; bi < cnt; ++bi) {
                    const int* src_c = &comps[c].prog_coefs[(mcu_base + bi) * 64U];
                    std::array<float, 64> coef{};
                    for (size_t i = 0U; i < 64U; ++i) {
                        coef[kJpegZigzag[i]] = static_cast<float>(src_c[i] * static_cast<int>(qt[i]));
                    }
                    idct_8x8(coef, blocks[c][bi]);
                }
            }
            for (uint32_t ly = 0U; ly < mcu_h; ++ly) {
                const uint32_t py = my * mcu_h + ly;
                if (py >= h) continue;
                for (uint32_t lx = 0U; lx < mcu_w; ++lx) {
                    const uint32_t px = mx * mcu_w + lx;
                    if (px >= w) continue;
                    auto sample_comp = [&](uint8_t c) -> float {
                        const uint32_t cx = (lx * comps[c].h_samp) / max_h;
                        const uint32_t cy = (ly * comps[c].v_samp) / max_v;
                        const uint32_t bi = (cy / 8U) * comps[c].h_samp + (cx / 8U);
                        return static_cast<float>(blocks[c][bi][(cy & 7U) * 8U + (cx & 7U)]);
                    };
                    const size_t di = (static_cast<size_t>(py) * w + px) * kRgbaStride;
                    if (ncomp == 1U) {
                        const uint8_t yv = static_cast<uint8_t>(sample_comp(0U));
                        out_rgba[di + 0U] = yv;
                        out_rgba[di + 1U] = yv;
                        out_rgba[di + 2U] = yv;
                    } else {
                        const float yv = sample_comp(0U);
                        const float cb = sample_comp(1U) - 128.0F;
                        const float cr = sample_comp(2U) - 128.0F;
                        out_rgba[di + 0U] = static_cast<uint8_t>(std::clamp(
                            std::lround(yv + 1.402F * cr), 0L,
                            static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                        out_rgba[di + 1U] = static_cast<uint8_t>(std::clamp(
                            std::lround(yv - 0.344136F * cb - 0.714136F * cr), 0L,
                            static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                        out_rgba[di + 2U] = static_cast<uint8_t>(std::clamp(
                            std::lround(yv + 1.772F * cb), 0L,
                            static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                    }
                    out_rgba[di + 3U] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
                }
            }
        }
    }
    finalize_jpeg_output();
    return GRAVITY_OK;
}
#endif

bool looks_like_ico(const uint8_t* bytes, size_t len) noexcept {
    constexpr size_t kIcoHeaderSize = 6U;
    constexpr size_t kIcoDirEntrySize = 16U;
    constexpr uint16_t kIcoTypeIcon = 1U;
    if (bytes == nullptr || len < kIcoHeaderSize + kIcoDirEntrySize) return false;
    const uint16_t reserved = read_le16(bytes);
    const uint16_t img_type = read_le16(bytes + 2U);
    const uint16_t img_count = read_le16(bytes + 4U);
    return reserved == 0U && img_type == kIcoTypeIcon && img_count > 0U;
}

uint32_t ico_frame_count(const uint8_t* bytes, size_t len) noexcept {
    if (!looks_like_ico(bytes, len)) return 0U;
    return 1U;
}

GravityStatus decode_ico_frame(const uint8_t* bytes,
                               size_t len,
                               uint32_t frame_index,
                               DecodedImageFrame& out_frame) {
    if (!looks_like_ico(bytes, len) || frame_index > 0U) return GRAVITY_ERR_INVALID_ARG;
    constexpr size_t kIcoHeaderSize = 6U;
    constexpr size_t kIcoDirEntrySize = 16U;
    constexpr uint32_t kIcoDim256 = 256U;
    constexpr uint32_t kMaxIconDim = 4096U;
    constexpr size_t kBmpInfoHeaderSize = 40U;
    constexpr uint32_t kBmpRgb = 0U;
    constexpr uint32_t kBmpBitfields = 3U;
    constexpr size_t kRgbQuadBytes = 4U;
    constexpr size_t kRowAlignBits = 31U;
    constexpr size_t kBitsPerByte = 8U;
    constexpr uint16_t kBpp1 = 1U;
    constexpr uint16_t kBpp4 = 4U;
    constexpr uint16_t kBpp8 = 8U;
    constexpr uint16_t kBpp24 = 24U;
    constexpr uint16_t kBpp32 = 32U;

    auto read_le32_u = [](const uint8_t* p) noexcept -> uint32_t {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
               (static_cast<uint32_t>(p[2]) << 16U) | (static_cast<uint32_t>(p[3]) << 24U);
    };

    const uint16_t count = read_le16(bytes + 4U);
    size_t best_off = 0U;
    size_t best_size = 0U;
    uint32_t best_w = 0U;
    uint32_t best_h = 0U;
    for (uint16_t idx = 0U; idx < count; ++idx) {
        const size_t eoff = kIcoHeaderSize + static_cast<size_t>(idx) * kIcoDirEntrySize;
        if (eoff + kIcoDirEntrySize > len) break;
        const uint32_t ew = (bytes[eoff + 0U] == 0U) ? kIcoDim256 : bytes[eoff + 0U];
        const uint32_t eh = (bytes[eoff + 1U] == 0U) ? kIcoDim256 : bytes[eoff + 1U];
        const uint32_t data_sz = read_le32_u(bytes + eoff + 8U);
        const uint32_t data_off = read_le32_u(bytes + eoff + 12U);
        if (data_sz == 0U || static_cast<size_t>(data_off) > len ||
            static_cast<size_t>(data_sz) > len - static_cast<size_t>(data_off)) {
            continue;
        }
        if (ew >= best_w && eh >= best_h) {
            best_w = ew;
            best_h = eh;
            best_off = static_cast<size_t>(data_off);
            best_size = static_cast<size_t>(data_sz);
        }
    }
    if (best_size == 0U) return GRAVITY_ERR_SYNTAX;
    const uint8_t* pay = bytes + best_off;

#ifdef GRAVITY_HAVE_CODEC_PNG
    if (looks_like_png(pay, best_size)) {
        return decode_png_frame(pay, best_size, 0U, out_frame);
    }
#endif

    if (best_size < kBmpInfoHeaderSize) return GRAVITY_ERR_SYNTAX;
    const uint32_t hdr_size = read_le32_u(pay + 0U);
    if (hdr_size < kBmpInfoHeaderSize || hdr_size > best_size) return GRAVITY_ERR_SYNTAX;
    const int32_t dib_w_signed = static_cast<int32_t>(read_le32_u(pay + 4U));
    const int32_t dib_h_signed = static_cast<int32_t>(read_le32_u(pay + 8U));
    const uint16_t bpp = read_le16(pay + 14U);
    const uint32_t comp = read_le32_u(pay + 16U);
    const uint32_t clr_used = read_le32_u(pay + 32U);
    if (dib_w_signed <= 0 || dib_h_signed == INT32_MIN ||
        (comp != kBmpRgb && comp != kBmpBitfields)) {
        return GRAVITY_ERR_SYNTAX;
    }

    const uint32_t w = static_cast<uint32_t>(dib_w_signed);
    /* In ICO DIBs biHeight encodes XOR+AND heights (2x icon height). */
    const uint32_t raw_h = (dib_h_signed >= 0) ? static_cast<uint32_t>(dib_h_signed)
                                               : static_cast<uint32_t>(-dib_h_signed);
    const uint32_t h = (best_h > 0U && raw_h == best_h * 2U) ? best_h : (raw_h / 2U);
    const bool top_down = (dib_h_signed < 0);
    if (w == 0U || h == 0U || w > kMaxIconDim || h > kMaxIconDim) return GRAVITY_ERR_SYNTAX;

    size_t pos = hdr_size;
    uint32_t pal_cnt = 0U;
    if (bpp <= kBpp8) {
        pal_cnt = (clr_used > 0U) ? std::min(clr_used, 1U << bpp) : (1U << bpp);
    }
    const size_t pal_bytes = static_cast<size_t>(pal_cnt) * kRgbQuadBytes;
    if (pos + pal_bytes > best_size) return GRAVITY_ERR_SYNTAX;
    const uint8_t* palette = pay + pos;
    pos += pal_bytes;

    const size_t xor_stride =
        ((static_cast<size_t>(w) * bpp + kRowAlignBits) / (kRowAlignBits + 1U)) * kRgbQuadBytes;
    const size_t xor_bytes = xor_stride * h;
    if (pos + xor_bytes > best_size) return GRAVITY_ERR_SYNTAX;
    const uint8_t* xor_pixels = pay + pos;
    pos += xor_bytes;

    const size_t and_stride =
        ((static_cast<size_t>(w) + kRowAlignBits) / (kRowAlignBits + 1U)) * kRgbQuadBytes;
    const bool has_and_mask = (pos + and_stride * h <= best_size);
    const uint8_t* and_mask = has_and_mask ? (pay + pos) : nullptr;

    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * kRgbaStride, 0U);
    for (uint32_t y = 0U; y < h; ++y) {
        const uint32_t sy = top_down ? y : (h - 1U - y);
        const uint8_t* row = xor_pixels + static_cast<size_t>(sy) * xor_stride;
        const uint8_t* mrow = has_and_mask ? (and_mask + static_cast<size_t>(sy) * and_stride) : nullptr;
        for (uint32_t x = 0U; x < w; ++x) {
            uint8_t r = 0U, g = 0U, b = 0U;
            uint8_t a = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
            if (bpp == kBpp1 || bpp == kBpp4 || bpp == kBpp8) {
                uint32_t idx = 0U;
                if (bpp == kBpp8) {
                    idx = row[x];
                } else if (bpp == kBpp4) {
                    const uint8_t bv = row[x >> 1U];
                    idx = ((x & 1U) == 0U) ? (bv >> 4U) : (bv & 0x0FU);
                } else {
                    const uint8_t bv = row[x / kBitsPerByte];
                    const uint32_t shift = (kBitsPerByte - 1U) - (x % kBitsPerByte);
                    idx = (bv >> shift) & 1U;
                }
                if (idx < pal_cnt) {
                    const size_t po = static_cast<size_t>(idx) * kRgbQuadBytes;
                    b = palette[po + 0U];
                    g = palette[po + 1U];
                    r = palette[po + 2U];
                }
            } else if (bpp == kBpp24) {
                const size_t po = static_cast<size_t>(x) * 3U;
                b = row[po + 0U];
                g = row[po + 1U];
                r = row[po + 2U];
            } else if (bpp == kBpp32) {
                const size_t po = static_cast<size_t>(x) * 4U;
                b = row[po + 0U];
                g = row[po + 1U];
                r = row[po + 2U];
                a = row[po + 3U];
            } else {
                return GRAVITY_ERR_SYNTAX;
            }
            if (mrow != nullptr && bpp != kBpp32) {
                const uint8_t mb = mrow[x / kBitsPerByte];
                const uint32_t mshift = (kBitsPerByte - 1U) - (x % kBitsPerByte);
                if (((mb >> mshift) & 1U) != 0U) a = 0U;
            }
            const size_t di = (static_cast<size_t>(y) * w + x) * kRgbaStride;
            rgba[di + 0U] = r;
            rgba[di + 1U] = g;
            rgba[di + 2U] = b;
            rgba[di + 3U] = a;
        }
    }

    out_frame.width = w;
    out_frame.height = h;
    out_frame.delay_ms = 0U;
    out_frame.rgba = std::move(rgba);
    return GRAVITY_OK;
}

/* Separable premultiplied-alpha image resampling (Bilinear, Mitchell-Netravali B=1/3 C=1/3, Lanczos-3). */
namespace {

constexpr double kResamplePi = 3.14159265358979323846;
constexpr double kResampleZeroEps = 1.0e-8;
constexpr double kResampleAlphaEps = 1.0e-6;
constexpr double kResampleBilinearRadius = 1.0;
constexpr double kResampleMitchellRadius = 2.0;
constexpr double kResampleLanczosRadius = static_cast<double>(GRAVITY_IMAGE_RESAMPLE_LANCZOS_A);
constexpr double kMitchellB =
    static_cast<double>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_B_NUM) /
    static_cast<double>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_B_DEN);
constexpr double kMitchellC =
    static_cast<double>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_C_NUM) /
    static_cast<double>(GRAVITY_IMAGE_RESAMPLE_MITCHELL_C_DEN);
constexpr double kMitchellDivisor = 6.0;
constexpr double kResampleHalf = 0.5;
constexpr uint32_t kMaxResampleDim = static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM);

double eval_resample_kernel(double x, GravityImageResampleFilter filter) noexcept {
    const double ax = std::fabs(x);
    if (filter == GRAVITY_IMAGE_RESAMPLE_BILINEAR) {
        return ax < kResampleBilinearRadius ? (1.0 - ax) : 0.0;
    }
    if (filter == GRAVITY_IMAGE_RESAMPLE_MITCHELL) {
        if (ax < 1.0) {
            return (((12.0 - 9.0 * kMitchellB - 6.0 * kMitchellC) * ax +
                     (-18.0 + 12.0 * kMitchellB + 6.0 * kMitchellC)) *
                        ax * ax +
                    (6.0 - 2.0 * kMitchellB)) /
                   kMitchellDivisor;
        }
        if (ax < kResampleMitchellRadius) {
            return ((((-kMitchellB - 6.0 * kMitchellC) * ax +
                      (6.0 * kMitchellB + 30.0 * kMitchellC)) *
                         ax +
                     (-12.0 * kMitchellB - 48.0 * kMitchellC)) *
                        ax +
                    (8.0 * kMitchellB + 24.0 * kMitchellC)) /
                   kMitchellDivisor;
        }
        return 0.0;
    }
    /* GRAVITY_IMAGE_RESAMPLE_LANCZOS3 */
    if (ax < kResampleZeroEps) return 1.0;
    if (ax >= kResampleLanczosRadius) return 0.0;
    const double pix = kResamplePi * ax;
    const double pix_a = pix / kResampleLanczosRadius;
    return (std::sin(pix) / pix) * (std::sin(pix_a) / pix_a);
}

double kernel_radius_for(GravityImageResampleFilter filter) noexcept {
    if (filter == GRAVITY_IMAGE_RESAMPLE_BILINEAR) return kResampleBilinearRadius;
    if (filter == GRAVITY_IMAGE_RESAMPLE_MITCHELL) return kResampleMitchellRadius;
    return kResampleLanczosRadius;
}

struct ResampleTapRow {
    int start_idx = 0;
    uint32_t tap_count = 0U;
    size_t weight_offset = 0U;
};

void build_1d_resample_table(uint32_t src_dim,
                             uint32_t dst_dim,
                             GravityImageResampleFilter filter,
                             std::vector<ResampleTapRow>& out_rows,
                             std::vector<float>& out_weights) {
    out_rows.resize(dst_dim);
    out_weights.clear();
    const double scale = static_cast<double>(src_dim) / static_cast<double>(dst_dim);
    const double filter_scale = (scale > 1.0) ? scale : 1.0;
    const double inv_filter_scale = 1.0 / filter_scale;
    const double support = kernel_radius_for(filter) * filter_scale;

    for (uint32_t d = 0U; d < dst_dim; ++d) {
        const double center = (static_cast<double>(d) + kResampleHalf) * scale - kResampleHalf;
        const int left = std::max(0, static_cast<int>(std::floor(center - support)));
        const int right = std::min(static_cast<int>(src_dim) - 1,
                                   static_cast<int>(std::ceil(center + support)));
        ResampleTapRow row{};
        row.start_idx = left;
        row.weight_offset = out_weights.size();
        double wsum = 0.0;
        for (int s = left; s <= right; ++s) {
            const double w = eval_resample_kernel((static_cast<double>(s) - center) * inv_filter_scale, filter);
            out_weights.push_back(static_cast<float>(w));
            wsum += w;
        }
        row.tap_count = static_cast<uint32_t>(right - left + 1);
        if (std::fabs(wsum) > kResampleZeroEps) {
            const double inv_sum = 1.0 / wsum;
            for (uint32_t t = 0U; t < row.tap_count; ++t) {
                out_weights[row.weight_offset + t] =
                    static_cast<float>(static_cast<double>(out_weights[row.weight_offset + t]) * inv_sum);
            }
        } else if (row.tap_count > 0U) {
            const float uniform_w = 1.0F / static_cast<float>(row.tap_count);
            for (uint32_t t = 0U; t < row.tap_count; ++t) {
                out_weights[row.weight_offset + t] = uniform_w;
            }
        }
        out_rows[d] = row;
    }
}

} /* namespace */

GravityStatus resample_rgba_image(const uint8_t* src_rgba,
                                  uint32_t src_w,
                                  uint32_t src_h,
                                  uint32_t dst_w,
                                  uint32_t dst_h,
                                  GravityImageResampleFilter filter,
                                  std::vector<uint8_t>& out_rgba) {
    if (src_rgba == nullptr || src_w == 0U || src_h == 0U || dst_w == 0U || dst_h == 0U ||
        src_w > kMaxResampleDim || src_h > kMaxResampleDim ||
        dst_w > kMaxResampleDim || dst_h > kMaxResampleDim) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    size_t dst_pixels = 0U;
    size_t dst_bytes = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(dst_w), static_cast<size_t>(dst_h), &dst_pixels) ||
        !gravity_checked_mul_size(dst_pixels, kRgbaStride, &dst_bytes)) {
        return GRAVITY_ERR_OVERFLOW;
    }
    if (src_w == dst_w && src_h == dst_h) {
        out_rgba.assign(src_rgba, src_rgba + dst_bytes);
        return GRAVITY_OK;
    }

    GravityImageResampleFilter eff_filter = filter;
    if (eff_filter == GRAVITY_IMAGE_RESAMPLE_AUTO) {
        const bool is_downscale = (dst_w < src_w || dst_h < src_h);
        eff_filter = is_downscale ? GRAVITY_IMAGE_RESAMPLE_LANCZOS3 : GRAVITY_IMAGE_RESAMPLE_MITCHELL;
    }

    std::vector<ResampleTapRow> x_rows;
    std::vector<float> x_weights;
    build_1d_resample_table(src_w, dst_w, eff_filter, x_rows, x_weights);

    std::vector<ResampleTapRow> y_rows;
    std::vector<float> y_weights;
    build_1d_resample_table(src_h, dst_h, eff_filter, y_rows, y_weights);

    const float max_c = static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
    const float inv_max_c = 1.0F / max_c;

    /* Pass 1: Horizontal premultiplied-alpha pass (src_w x src_h -> dst_w x src_h). */
    size_t tmp_floats = 0U;
    size_t tmp_pixels = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(dst_w), static_cast<size_t>(src_h), &tmp_pixels) ||
        !gravity_checked_mul_size(tmp_pixels, kRgbaStride, &tmp_floats)) {
        return GRAVITY_ERR_OVERFLOW;
    }
    std::vector<float> tmp(tmp_floats, 0.0F);
    for (uint32_t y = 0U; y < src_h; ++y) {
        const uint8_t* srow = src_rgba + static_cast<size_t>(y) * src_w * kRgbaStride;
        float* drow = tmp.data() + static_cast<size_t>(y) * dst_w * kRgbaStride;
        for (uint32_t dx = 0U; dx < dst_w; ++dx) {
            const ResampleTapRow& tr = x_rows[dx];
            const float* wptr = x_weights.data() + tr.weight_offset;
            float pr = 0.0F;
            float pg = 0.0F;
            float pb = 0.0F;
            float pa = 0.0F;
            for (uint32_t t = 0U; t < tr.tap_count; ++t) {
                const float w = wptr[t];
                const uint8_t* sp = srow + static_cast<size_t>(tr.start_idx + static_cast<int>(t)) * kRgbaStride;
                const float a = static_cast<float>(sp[3]) * inv_max_c;
                const float wa = w * a;
                pr += (static_cast<float>(sp[0]) * inv_max_c) * wa;
                pg += (static_cast<float>(sp[1]) * inv_max_c) * wa;
                pb += (static_cast<float>(sp[2]) * inv_max_c) * wa;
                pa += wa;
            }
            const size_t di = static_cast<size_t>(dx) * kRgbaStride;
            drow[di + 0U] = pr;
            drow[di + 1U] = pg;
            drow[di + 2U] = pb;
            drow[di + 3U] = pa;
        }
    }

    /* Pass 2: Vertical premultiplied-alpha pass & un-premultiply (dst_w x src_h -> dst_w x dst_h). */
    out_rgba.resize(dst_bytes);
    for (uint32_t dy = 0U; dy < dst_h; ++dy) {
        const ResampleTapRow& tr = y_rows[dy];
        const float* wptr = y_weights.data() + tr.weight_offset;
        uint8_t* orow = out_rgba.data() + static_cast<size_t>(dy) * dst_w * kRgbaStride;
        for (uint32_t dx = 0U; dx < dst_w; ++dx) {
            float pr = 0.0F;
            float pg = 0.0F;
            float pb = 0.0F;
            float pa = 0.0F;
            for (uint32_t t = 0U; t < tr.tap_count; ++t) {
                const float w = wptr[t];
                const float* tp =
                    tmp.data() +
                    (static_cast<size_t>(tr.start_idx + static_cast<int>(t)) * dst_w + dx) * kRgbaStride;
                pr += tp[0] * w;
                pg += tp[1] * w;
                pb += tp[2] * w;
                pa += tp[3] * w;
            }
            const float ca = std::clamp(pa, 0.0F, 1.0F);
            uint8_t r8 = 0U;
            uint8_t g8 = 0U;
            uint8_t b8 = 0U;
            const uint8_t a8 = static_cast<uint8_t>(std::clamp(
                std::lround(ca * max_c), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            if (static_cast<double>(ca) > kResampleAlphaEps) {
                const float inv_a = 1.0F / ca;
                const float cr = std::clamp(pr * inv_a, 0.0F, 1.0F);
                const float cg = std::clamp(pg * inv_a, 0.0F, 1.0F);
                const float cb = std::clamp(pb * inv_a, 0.0F, 1.0F);
                r8 = static_cast<uint8_t>(std::clamp(
                    std::lround(cr * max_c), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                g8 = static_cast<uint8_t>(std::clamp(
                    std::lround(cg * max_c), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                b8 = static_cast<uint8_t>(std::clamp(
                    std::lround(cb * max_c), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
            }
            const size_t oi = static_cast<size_t>(dx) * kRgbaStride;
            orow[oi + 0U] = r8;
            orow[oi + 1U] = g8;
            orow[oi + 2U] = b8;
            orow[oi + 3U] = a8;
        }
    }
    return GRAVITY_OK;
}

} /* namespace gravity::codecs_internal */
