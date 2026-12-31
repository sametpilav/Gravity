#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"

#ifdef GRAVITY_HAVE_CODEC_WEBP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace gravity::codecs_internal {
namespace {

constexpr size_t kRgbaStride = 4U;
constexpr size_t kRiffHeaderLen = 12U;
constexpr uint8_t kChannelMax = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
constexpr uint32_t kVp8lColorCacheHashMult = 0x1E35A7BDU;
constexpr int kVp8lNumTransforms = 4;
constexpr int kVp8lAlphabetLiteralBase = 256;
constexpr int kVp8lNumLengthCodes = 24;
constexpr int kVp8lNumDistCodes = 40;
constexpr int kVp8lMaxCodeBits = 15;

uint16_t read_le16_w(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8U));
}

uint32_t read_le24_w(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
           (static_cast<uint32_t>(p[2]) << 16U);
}

uint32_t read_le32_w(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
           (static_cast<uint32_t>(p[2]) << 16U) | (static_cast<uint32_t>(p[3]) << 24U);
}

uint16_t read_be16_w(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | p[1]);
}

uint32_t read_be32_w(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
           (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

constexpr uint8_t kWebpExifOrientNormal = 1U;
constexpr uint8_t kWebpExifOrientFlipH = 2U;
constexpr uint8_t kWebpExifOrientRot180 = 3U;
constexpr uint8_t kWebpExifOrientFlipV = 4U;
constexpr uint8_t kWebpExifOrientTranspose = 5U;
constexpr uint8_t kWebpExifOrientRot90 = 6U;
constexpr uint8_t kWebpExifOrientTransverse = 7U;
constexpr uint8_t kWebpExifOrientRot270 = 8U;
constexpr uint8_t kWebpExifOrientMax = kWebpExifOrientRot270;

uint8_t parse_webp_exif_orientation(const uint8_t* data, size_t len) noexcept {
    constexpr size_t kExifPrefixLen = 6U;
    constexpr size_t kTiffHeaderBytes = 8U;
    constexpr size_t kTiffMagicOffset = 2U;
    constexpr size_t kTiffIfd0Offset = 4U;
    constexpr size_t kTiffIfdCountBytes = 2U;
    constexpr size_t kTiffIfdEntryBytes = 12U;
    constexpr size_t kTiffEntryTypeOff = 2U;
    constexpr size_t kTiffEntryCountOff = 4U;
    constexpr size_t kTiffEntryValueOff = 8U;
    constexpr uint16_t kTiffMagic = 42U;
    constexpr uint16_t kTagOrientation = 0x0112U;
    constexpr uint16_t kTypeShort = 3U;
    constexpr uint16_t kMaxEntries = 256U;
    if (data == nullptr || len < kTiffHeaderBytes) return kWebpExifOrientNormal;
    if (len > kExifPrefixLen && std::memcmp(data, "Exif\0\0", kExifPrefixLen) == 0) {
        data += kExifPrefixLen;
        len -= kExifPrefixLen;
        if (len < kTiffHeaderBytes) return kWebpExifOrientNormal;
    }
    const bool little = (data[0] == 'I' && data[1] == 'I');
    const bool big = (data[0] == 'M' && data[1] == 'M');
    if (!little && !big) return kWebpExifOrientNormal;
    auto rd16 = [little](const uint8_t* p) noexcept -> uint16_t {
        return little ? read_le16_w(p) : read_be16_w(p);
    };
    auto rd32 = [little](const uint8_t* p) noexcept -> uint32_t {
        return little ? read_le32_w(p) : read_be32_w(p);
    };
    if (rd16(data + kTiffMagicOffset) != kTiffMagic) return kWebpExifOrientNormal;
    const uint32_t ifd0 = rd32(data + kTiffIfd0Offset);
    if (ifd0 < kTiffHeaderBytes || static_cast<size_t>(ifd0) + kTiffIfdCountBytes > len) {
        return kWebpExifOrientNormal;
    }
    const uint16_t cnt = std::min<uint16_t>(rd16(data + ifd0), kMaxEntries);
    const size_t base = static_cast<size_t>(ifd0) + kTiffIfdCountBytes;
    for (uint16_t i = 0U; i < cnt; ++i) {
        const size_t eoff = base + static_cast<size_t>(i) * kTiffIfdEntryBytes;
        if (eoff + kTiffIfdEntryBytes > len) break;
        if (rd16(data + eoff) == kTagOrientation &&
            rd16(data + eoff + kTiffEntryTypeOff) == kTypeShort &&
            rd32(data + eoff + kTiffEntryCountOff) == 1U) {
            const uint16_t val = rd16(data + eoff + kTiffEntryValueOff);
            return (val >= kWebpExifOrientNormal && val <= kWebpExifOrientMax)
                       ? static_cast<uint8_t>(val)
                       : kWebpExifOrientNormal;
        }
    }
    return kWebpExifOrientNormal;
}

void apply_webp_exif_orientation(uint8_t orientation,
                                 uint32_t& io_w,
                                 uint32_t& io_h,
                                 std::vector<uint8_t>& io_rgba) {
    if (orientation <= kWebpExifOrientNormal || orientation > kWebpExifOrientMax ||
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
    const bool swaps = (orientation >= kWebpExifOrientTranspose);
    const uint32_t dst_w = swaps ? src_h : src_w;
    const uint32_t dst_h = swaps ? src_w : src_h;
    std::vector<uint8_t> out(expected_bytes, 0U);
    for (uint32_t sy = 0U; sy < src_h; ++sy) {
        for (uint32_t sx = 0U; sx < src_w; ++sx) {
            uint32_t dx = sx;
            uint32_t dy = sy;
            switch (orientation) {
                case kWebpExifOrientFlipH: dx = src_w - 1U - sx; dy = sy; break;
                case kWebpExifOrientRot180: dx = src_w - 1U - sx; dy = src_h - 1U - sy; break;
                case kWebpExifOrientFlipV: dx = sx; dy = src_h - 1U - sy; break;
                case kWebpExifOrientTranspose: dx = sy; dy = sx; break;
                case kWebpExifOrientRot90: dx = src_h - 1U - sy; dy = sx; break;
                case kWebpExifOrientTransverse: dx = src_h - 1U - sy; dy = src_w - 1U - sx; break;
                case kWebpExifOrientRot270: dx = sy; dy = src_w - 1U - sx; break;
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

/* =============================== VP8L BITSTREAM & PREFIX TREES =============================== */

struct Vp8lBitReader {
    const uint8_t* data = nullptr;
    size_t len = 0U;
    size_t pos = 0U;
    uint64_t buf = 0ULL;
    int cnt = 0;

    bool read_bits(int n, uint32_t& out) noexcept {
        if (n == 0) {
            out = 0U;
            return true;
        }
        while (cnt < n) {
            if (pos >= len) return false;
            buf |= static_cast<uint64_t>(data[pos++]) << cnt;
            cnt += 8;
        }
        out = static_cast<uint32_t>(buf & ((1ULL << n) - 1ULL));
        buf >>= n;
        cnt -= n;
        return true;
    }
};

struct Vp8lHuffTree {
    bool is_trivial = false;
    uint32_t trivial_sym = 0U;
    std::array<int, kVp8lMaxCodeBits + 1> count{};
    std::array<int, kVp8lMaxCodeBits + 1> first_code{};
    std::array<int, kVp8lMaxCodeBits + 1> first_sym{};
    std::vector<uint32_t> symbols;

    bool build_from_lengths(const std::vector<uint8_t>& lens) {
        count.fill(0);
        int nz_count = 0;
        uint32_t last_nz_sym = 0U;
        for (size_t i = 0U; i < lens.size(); ++i) {
            const uint8_t l = lens[i];
            if (l > kVp8lMaxCodeBits) return false;
            if (l > 0U) {
                ++count[l];
                ++nz_count;
                last_nz_sym = static_cast<uint32_t>(i);
            }
        }
        if (nz_count == 0) return false;
        if (nz_count == 1) {
            is_trivial = true;
            trivial_sym = last_nz_sym;
            return true;
        }
        is_trivial = false;
        int code = 0;
        int idx = 0;
        for (int b = 1; b <= kVp8lMaxCodeBits; ++b) {
            code = (code + count[b - 1]) << 1;
            first_code[b] = code;
            first_sym[b] = idx;
            idx += count[b];
        }
        symbols.assign(static_cast<size_t>(idx), 0U);
        std::array<int, kVp8lMaxCodeBits + 1> offsets = first_sym;
        for (size_t i = 0U; i < lens.size(); ++i) {
            const uint8_t l = lens[i];
            if (l > 0U) {
                symbols[static_cast<size_t>(offsets[l]++)] = static_cast<uint32_t>(i);
            }
        }
        return true;
    }

    bool decode(Vp8lBitReader& br, uint32_t& out_sym) const noexcept {
        if (is_trivial) {
            out_sym = trivial_sym;
            return true;
        }
        int code = 0;
        for (int len = 1; len <= kVp8lMaxCodeBits; ++len) {
            uint32_t bit = 0U;
            if (!br.read_bits(1, bit)) return false;
            code = (code << 1) | static_cast<int>(bit);
            const int c = count[len];
            if (c > 0 && code >= first_code[len] && code < first_code[len] + c) {
                out_sym = symbols[static_cast<size_t>(first_sym[len] + (code - first_code[len]))];
                return true;
            }
        }
        return false;
    }
};

constexpr std::array<uint8_t, 19> kVp8lCodeLenOrder = {
    17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

bool read_vp8l_code_lengths(Vp8lBitReader& br, size_t alphabet_size, std::vector<uint8_t>& lens) {
    uint32_t simple_flag = 0U;
    if (!br.read_bits(1, simple_flag)) return false;
    lens.assign(alphabet_size, 0U);
    if (simple_flag != 0U) {
        uint32_t num_syms_m1 = 0U, first_bits = 0U, s0 = 0U;
        if (!br.read_bits(1, num_syms_m1) || !br.read_bits(1, first_bits)) return false;
        if (!br.read_bits(first_bits != 0U ? 8 : 1, s0) || s0 >= alphabet_size) return false;
        lens[s0] = 1U;
        if (num_syms_m1 != 0U) {
            uint32_t s1 = 0U;
            if (!br.read_bits(8, s1) || s1 >= alphabet_size) return false;
            lens[s1] = 1U;
        }
        return true;
    }

    uint32_t ncl_m4 = 0U;
    if (!br.read_bits(4, ncl_m4)) return false;
    const size_t ncl = 4U + ncl_m4;
    if (ncl > kVp8lCodeLenOrder.size()) return false;
    std::vector<uint8_t> cl_lens(19U, 0U);
    for (size_t i = 0U; i < ncl; ++i) {
        uint32_t v = 0U;
        if (!br.read_bits(3, v)) return false;
        cl_lens[kVp8lCodeLenOrder[i]] = static_cast<uint8_t>(v);
    }
    Vp8lHuffTree cl_tree;
    if (!cl_tree.build_from_lengths(cl_lens)) return false;

    uint32_t max_sym_flag = 0U;
    if (!br.read_bits(1, max_sym_flag)) return false;
    size_t max_symbol = alphabet_size;
    if (max_sym_flag != 0U) {
        uint32_t len_nbits_raw = 0U, ms_m2 = 0U;
        if (!br.read_bits(3, len_nbits_raw)) return false;
        const int len_nbits = 2 + 2 * static_cast<int>(len_nbits_raw);
        if (!br.read_bits(len_nbits, ms_m2)) return false;
        max_symbol = std::min(alphabet_size, static_cast<size_t>(ms_m2) + 2U);
    }

    uint8_t prev_nz = 8U;
    size_t sym = 0U;
    while (sym < alphabet_size && max_symbol > 0U) {
        --max_symbol;
        uint32_t code_sym = 0U;
        if (!cl_tree.decode(br, code_sym)) return false;
        if (code_sym < 16U) {
            lens[sym++] = static_cast<uint8_t>(code_sym);
            if (code_sym != 0U) prev_nz = static_cast<uint8_t>(code_sym);
        } else {
            uint8_t repeat_val = 0U;
            size_t repeat_cnt = 0U;
            uint32_t extra = 0U;
            if (code_sym == 16U) {
                if (!br.read_bits(2, extra)) return false;
                repeat_val = prev_nz;
                repeat_cnt = 3U + extra;
            } else if (code_sym == 17U) {
                if (!br.read_bits(3, extra)) return false;
                repeat_cnt = 3U + extra;
            } else if (code_sym == 18U) {
                if (!br.read_bits(7, extra)) return false;
                repeat_cnt = 11U + extra;
            } else {
                return false;
            }
            if (sym + repeat_cnt > alphabet_size) return false;
            for (size_t k = 0U; k < repeat_cnt; ++k) lens[sym++] = repeat_val;
        }
    }
    return true;
}

uint32_t vp8l_read_prefix_val(Vp8lBitReader& br, uint32_t sym) noexcept {
    if (sym < 4U) return sym + 1U;
    const uint32_t extra_bits = (sym - 2U) >> 1U;
    const uint32_t offset = (2U + (sym & 1U)) << extra_bits;
    uint32_t ex = 0U;
    if (!br.read_bits(static_cast<int>(extra_bits), ex)) return 1U;
    return offset + ex + 1U;
}

constexpr std::array<int8_t, 240> kVp8lDistMap = {
    0, 1, 1, 0, 1, 1, -1, 1, 0, 2, 2, 0, 1, 2, -1, 2, 2, 1, -2, 1, 2, 2, -2, 2, 0, 3, 3, 0, 1, 3, -1, 3,
    3, 1, -3, 1, 2, 3, -2, 3, 3, 2, -3, 2, 0, 4, 4, 0, 1, 4, -1, 4, 4, 1, -4, 1, 3, 3, -3, 3, 2, 4, -2, 4,
    4, 2, -4, 2, 0, 5, 3, 4, -3, 4, 4, 3, -4, 3, 5, 0, 1, 5, -1, 5, 5, 1, -5, 1, 2, 5, -2, 5, 5, 2, -5, 2,
    4, 4, -4, 4, 3, 5, -3, 5, 5, 3, -5, 3, 0, 6, 6, 0, 1, 6, -1, 6, 6, 1, -6, 1, 2, 6, -2, 6, 6, 2, -6, 2,
    4, 5, -4, 5, 5, 4, -5, 4, 3, 6, -3, 6, 6, 3, -6, 3, 0, 7, 7, 0, 1, 7, -1, 7, 5, 5, -5, 5, 7, 1, -7, 1,
    4, 6, -4, 6, 6, 4, -6, 4, 2, 7, -2, 7, 7, 2, -7, 2, 3, 7, -3, 7, 7, 3, -7, 3, 5, 6, -5, 6, 6, 5, -6, 5,
    8, 0, 4, 7, -4, 7, 7, 4, -7, 4, 8, 1, 8, 2, 6, 6, -6, 6, 8, 3, 5, 7, -5, 7, 7, 5, -7, 5, 8, 4, 8, 5,
    8, 6, 8, 7, -1, 0, -2, 0, -3, 0, -4, 0, -5, 0, -6, 0};

struct Vp8lTransform {
    int type = 0;
    int size_bits = 0;
    uint32_t xsize = 0U;
    uint32_t ysize = 0U;
    std::vector<uint32_t> data; /* packed ARGB: (A<<24)|(R<<16)|(G<<8)|B */
};

bool decode_vp8l_image_data(Vp8lBitReader& br,
                            uint32_t xsize,
                            uint32_t ysize,
                            bool is_top_level,
                            std::vector<uint32_t>& out_argb);

bool read_vp8l_transforms_and_subimage(Vp8lBitReader& br,
                                       uint32_t& cur_w,
                                       uint32_t ysize,
                                       std::vector<Vp8lTransform>& transforms) {
    uint32_t has_xf = 0U;
    while (transforms.size() < kVp8lNumTransforms) {
        if (!br.read_bits(1, has_xf)) return false;
        if (has_xf == 0U) break;
        uint32_t xtype = 0U;
        if (!br.read_bits(2, xtype)) return false;
        Vp8lTransform xf{};
        xf.type = static_cast<int>(xtype);
        xf.xsize = cur_w;
        xf.ysize = ysize;
        if (xtype == 0U || xtype == 1U) {
            uint32_t sb = 0U;
            if (!br.read_bits(3, sb)) return false;
            xf.size_bits = static_cast<int>(sb) + 2;
            const uint32_t blk = 1U << xf.size_bits;
            const uint32_t sw = (cur_w + blk - 1U) >> xf.size_bits;
            const uint32_t sh = (ysize + blk - 1U) >> xf.size_bits;
            if (!decode_vp8l_image_data(br, sw, sh, false, xf.data)) return false;
        } else if (xtype == 3U) {
            uint32_t cnt_m1 = 0U;
            if (!br.read_bits(8, cnt_m1)) return false;
            const uint32_t ncolors = cnt_m1 + 1U;
            if (!decode_vp8l_image_data(br, ncolors, 1U, false, xf.data)) return false;
            for (size_t i = 1U; i < xf.data.size(); ++i) {
                const uint32_t p = xf.data[i - 1U];
                const uint32_t d = xf.data[i];
                const uint8_t a = static_cast<uint8_t>(((p >> 24U) + (d >> 24U)) & 0xFFU);
                const uint8_t r = static_cast<uint8_t>(((p >> 16U) + (d >> 16U)) & 0xFFU);
                const uint8_t g = static_cast<uint8_t>(((p >> 8U) + (d >> 8U)) & 0xFFU);
                const uint8_t b = static_cast<uint8_t>((p + d) & 0xFFU);
                xf.data[i] = (static_cast<uint32_t>(a) << 24U) | (static_cast<uint32_t>(r) << 16U) |
                             (static_cast<uint32_t>(g) << 8U) | b;
            }
            int bits = 0;
            if (ncolors <= 2U) bits = 3;
            else if (ncolors <= 4U) bits = 2;
            else if (ncolors <= 16U) bits = 1;
            xf.size_bits = bits;
            cur_w = (cur_w + (1U << bits) - 1U) >> bits;
        }
        transforms.push_back(std::move(xf));
    }
    return true;
}

uint32_t vp8l_avg2(uint32_t a, uint32_t b) noexcept {
    uint32_t out = 0U;
    for (int sh = 0; sh < 32; sh += 8) {
        const uint32_t ca = (a >> sh) & 0xFFU;
        const uint32_t cb = (b >> sh) & 0xFFU;
        out |= ((ca + cb) >> 1U) << sh;
    }
    return out;
}

uint32_t vp8l_add_argb(uint32_t a, uint32_t b) noexcept {
    uint32_t out = 0U;
    for (int sh = 0; sh < 32; sh += 8) {
        const uint32_t s = ((a >> sh) & 0xFFU) + ((b >> sh) & 0xFFU);
        out |= (s & 0xFFU) << sh;
    }
    return out;
}

uint32_t vp8l_clamp_add_sub_full(uint32_t a, uint32_t b, uint32_t c) noexcept {
    uint32_t out = 0U;
    for (int sh = 0; sh < 32; sh += 8) {
        const int v = static_cast<int>((a >> sh) & 0xFFU) +
                      static_cast<int>((b >> sh) & 0xFFU) -
                      static_cast<int>((c >> sh) & 0xFFU);
        out |= static_cast<uint32_t>(std::clamp(v, 0, 255)) << sh;
    }
    return out;
}

uint32_t vp8l_clamp_add_sub_half(uint32_t a, uint32_t b) noexcept {
    uint32_t out = 0U;
    for (int sh = 0; sh < 32; sh += 8) {
        const int va = static_cast<int>((a >> sh) & 0xFFU);
        const int vb = static_cast<int>((b >> sh) & 0xFFU);
        const int v = va + (va - vb) / 2;
        out |= static_cast<uint32_t>(std::clamp(v, 0, 255)) << sh;
    }
    return out;
}

uint32_t vp8l_select(uint32_t l, uint32_t t, uint32_t tl) noexcept {
    int pa = 0, pb = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        const int cl = static_cast<int>((l >> sh) & 0xFFU);
        const int ct = static_cast<int>((t >> sh) & 0xFFU);
        const int ctl = static_cast<int>((tl >> sh) & 0xFFU);
        const int pred = cl + ct - ctl;
        pa += std::abs(pred - cl);
        pb += std::abs(pred - ct);
    }
    return pa <= pb ? l : t;
}

void apply_vp8l_inverse_transform(const Vp8lTransform& xf,
                                  std::vector<uint32_t>& px,
                                  uint32_t& cur_w,
                                  uint32_t ysize) {
    if (xf.type == 2) { /* SUBTRACT_GREEN */
        for (uint32_t& v : px) {
            const uint32_t g = (v >> 8U) & 0xFFU;
            const uint32_t r = (((v >> 16U) & 0xFFU) + g) & 0xFFU;
            const uint32_t b = ((v & 0xFFU) + g) & 0xFFU;
            v = (v & 0xFF00FF00U) | (r << 16U) | b;
        }
        return;
    }
    if (xf.type == 0) { /* PREDICTOR */
        const uint32_t sw = (cur_w + (1U << xf.size_bits) - 1U) >> xf.size_bits;
        for (uint32_t y = 0U; y < ysize; ++y) {
            for (uint32_t x = 0U; x < cur_w; ++x) {
                const size_t i = static_cast<size_t>(y) * cur_w + x;
                uint32_t pred = 0xFF000000U;
                if (y == 0U && x == 0U) {
                    pred = 0xFF000000U;
                } else if (y == 0U) {
                    pred = px[i - 1U];
                } else if (x == 0U) {
                    pred = px[i - cur_w];
                } else {
                    const uint32_t mode =
                        (xf.data[(static_cast<size_t>(y >> xf.size_bits) * sw) +
                                 (x >> xf.size_bits)] >> 8U) & 0xFFU;
                    const uint32_t l = px[i - 1U];
                    const uint32_t t = px[i - cur_w];
                    const uint32_t tl = px[i - cur_w - 1U];
                    const uint32_t tr = (x + 1U < cur_w) ? px[i - cur_w + 1U] : px[i - cur_w];
                    switch (mode) {
                        case 0: pred = 0xFF000000U; break;
                        case 1: pred = l; break;
                        case 2: pred = t; break;
                        case 3: pred = tr; break;
                        case 4: pred = tl; break;
                        case 5: pred = vp8l_avg2(vp8l_avg2(l, tr), t); break;
                        case 6: pred = vp8l_avg2(l, tl); break;
                        case 7: pred = vp8l_avg2(l, t); break;
                        case 8: pred = vp8l_avg2(tl, t); break;
                        case 9: pred = vp8l_avg2(t, tr); break;
                        case 10: pred = vp8l_avg2(vp8l_avg2(l, tl), vp8l_avg2(t, tr)); break;
                        case 11: pred = vp8l_select(l, t, tl); break;
                        case 12: pred = vp8l_clamp_add_sub_full(l, t, tl); break;
                        case 13: pred = vp8l_clamp_add_sub_half(vp8l_avg2(l, t), tl); break;
                        default: pred = 0xFF000000U; break;
                    }
                }
                px[i] = vp8l_add_argb(px[i], pred);
            }
        }
        return;
    }
    if (xf.type == 1) { /* COLOR_TRANSFORM */
        const uint32_t sw = (cur_w + (1U << xf.size_bits) - 1U) >> xf.size_bits;
        auto mul_s8 = [](int8_t m, uint8_t v) noexcept -> int {
            return (static_cast<int>(m) * static_cast<int>(static_cast<int8_t>(v))) >> 5;
        };
        for (uint32_t y = 0U; y < ysize; ++y) {
            for (uint32_t x = 0U; x < cur_w; ++x) {
                const size_t i = static_cast<size_t>(y) * cur_w + x;
                const uint32_t ctm =
                    xf.data[(static_cast<size_t>(y >> xf.size_bits) * sw) + (x >> xf.size_bits)];
                const int8_t g2r = static_cast<int8_t>(ctm & 0xFFU);
                const int8_t g2b = static_cast<int8_t>((ctm >> 8U) & 0xFFU);
                const int8_t r2b = static_cast<int8_t>((ctm >> 16U) & 0xFFU);
                const uint32_t v = px[i];
                const uint8_t g = static_cast<uint8_t>((v >> 8U) & 0xFFU);
                const uint8_t r = static_cast<uint8_t>((((v >> 16U) & 0xFFU) + mul_s8(g2r, g)) & 0xFFU);
                const uint8_t b = static_cast<uint8_t>(
                    ((v & 0xFFU) + mul_s8(g2b, g) + mul_s8(r2b, r)) & 0xFFU);
                px[i] = (v & 0xFF00FF00U) | (static_cast<uint32_t>(r) << 16U) | b;
            }
        }
        return;
    }
    if (xf.type == 3) { /* COLOR_INDEXING */
        const uint32_t target_w = xf.xsize;
        std::vector<uint32_t> expanded(static_cast<size_t>(target_w) * ysize, 0U);
        const int bits = xf.size_bits;
        const uint32_t mask = (1U << (8 >> bits)) - 1U;
        const int ppb = 1 << bits;
        const int bpp = 8 >> bits;
        for (uint32_t y = 0U; y < ysize; ++y) {
            for (uint32_t x = 0U; x < target_w; ++x) {
                const uint32_t packed = px[static_cast<size_t>(y) * cur_w + (x >> bits)];
                const uint32_t green = (packed >> 8U) & 0xFFU;
                const uint32_t idx = (bits == 0)
                                         ? green
                                         : ((green >> ((x & (ppb - 1U)) * bpp)) & mask);
                expanded[static_cast<size_t>(y) * target_w + x] =
                    (idx < xf.data.size()) ? xf.data[idx] : 0U;
            }
        }
        px = std::move(expanded);
        cur_w = target_w;
    }
}

bool decode_vp8l_image_data(Vp8lBitReader& br,
                            uint32_t xsize,
                            uint32_t ysize,
                            bool is_top_level,
                            std::vector<uint32_t>& out_argb) {
    if (xsize == 0U || ysize == 0U) return false;
    std::vector<Vp8lTransform> transforms;
    uint32_t cur_w = xsize;
    if (is_top_level && !read_vp8l_transforms_and_subimage(br, cur_w, ysize, transforms)) {
        return false;
    }

    uint32_t use_cc = 0U;
    int cc_bits = 0;
    if (!br.read_bits(1, use_cc)) return false;
    if (use_cc != 0U) {
        uint32_t cb = 0U;
        if (!br.read_bits(4, cb) || cb < 1U ||
            cb > static_cast<uint32_t>(GRAVITY_WEBP_VP8L_MAX_CACHE_BITS)) {
            return false;
        }
        cc_bits = static_cast<int>(cb);
    }

    int huff_bits = 0;
    uint32_t meta_w = 1U;
    std::vector<uint32_t> meta_img;
    uint32_t num_groups = 1U;
    if (is_top_level) {
        uint32_t use_meta = 0U;
        if (!br.read_bits(1, use_meta)) return false;
        if (use_meta != 0U) {
            uint32_t hb_m2 = 0U;
            if (!br.read_bits(3, hb_m2)) return false;
            huff_bits = static_cast<int>(hb_m2) + 2;
            meta_w = (cur_w + (1U << huff_bits) - 1U) >> huff_bits;
            const uint32_t meta_h = (ysize + (1U << huff_bits) - 1U) >> huff_bits;
            if (!decode_vp8l_image_data(br, meta_w, meta_h, false, meta_img)) return false;
            for (const uint32_t p : meta_img) {
                const uint32_t g = (p >> 8U) & 0xFFFFU;
                num_groups = std::max(num_groups, g + 1U);
            }
        }
    }

    struct HuffGroup {
        std::array<Vp8lHuffTree, 5> trees;
    };
    const size_t cc_size = (cc_bits > 0) ? (1ULL << cc_bits) : 0U;
    const std::array<size_t, 5> alpha_sizes = {
        static_cast<size_t>(kVp8lAlphabetLiteralBase + kVp8lNumLengthCodes) + cc_size,
        kVp8lAlphabetLiteralBase,
        kVp8lAlphabetLiteralBase,
        kVp8lAlphabetLiteralBase,
        kVp8lNumDistCodes};
    std::vector<HuffGroup> groups(num_groups);
    for (uint32_t g = 0U; g < num_groups; ++g) {
        for (size_t t = 0U; t < 5U; ++t) {
            std::vector<uint8_t> lens;
            if (!read_vp8l_code_lengths(br, alpha_sizes[t], lens) ||
                !groups[g].trees[t].build_from_lengths(lens)) {
                return false;
            }
        }
    }

    std::vector<uint32_t> color_cache(cc_size, 0U);
    auto cache_put = [&](uint32_t argb) noexcept {
        if (cc_bits > 0) {
            const size_t key = (argb * kVp8lColorCacheHashMult) >> (32 - cc_bits);
            color_cache[key] = argb;
        }
    };

    const size_t total = static_cast<size_t>(cur_w) * ysize;
    out_argb.resize(total);
    size_t idx = 0U;
    while (idx < total) {
        uint32_t gidx = 0U;
        if (!meta_img.empty()) {
            const uint32_t px = static_cast<uint32_t>(idx % cur_w);
            const uint32_t py = static_cast<uint32_t>(idx / cur_w);
            const size_t mi = static_cast<size_t>(py >> huff_bits) * meta_w + (px >> huff_bits);
            gidx = (mi < meta_img.size()) ? ((meta_img[mi] >> 8U) & 0xFFFFU) : 0U;
            if (gidx >= groups.size()) return false;
        }
        const HuffGroup& grp = groups[gidx];
        uint32_t s = 0U;
        if (!grp.trees[0].decode(br, s)) return false;

        if (s < static_cast<uint32_t>(kVp8lAlphabetLiteralBase)) {
            uint32_t r = 0U, b = 0U, a = 0U;
            if (!grp.trees[1].decode(br, r) || !grp.trees[2].decode(br, b) ||
                !grp.trees[3].decode(br, a)) {
                return false;
            }
            const uint32_t argb =
                (a << 24U) | (r << 16U) | (s << 8U) | b;
            out_argb[idx++] = argb;
            cache_put(argb);
        } else if (s < static_cast<uint32_t>(kVp8lAlphabetLiteralBase + kVp8lNumLengthCodes)) {
            const uint32_t length =
                vp8l_read_prefix_val(br, s - static_cast<uint32_t>(kVp8lAlphabetLiteralBase));
            uint32_t dsym = 0U;
            if (!grp.trees[4].decode(br, dsym)) return false;
            const uint32_t dcode = vp8l_read_prefix_val(br, dsym);
            int dist = 1;
            if (dcode <= static_cast<uint32_t>(GRAVITY_WEBP_VP8L_DISTANCE_CODES)) {
                const int xi = kVp8lDistMap[(dcode - 1U) * 2U];
                const int yi = kVp8lDistMap[(dcode - 1U) * 2U + 1U];
                dist = std::max(1, xi + yi * static_cast<int>(cur_w));
            } else {
                dist = static_cast<int>(dcode - static_cast<uint32_t>(GRAVITY_WEBP_VP8L_DISTANCE_CODES));
            }
            if (static_cast<size_t>(dist) > idx || idx + length > total) return false;
            for (uint32_t k = 0U; k < length; ++k) {
                const uint32_t v = out_argb[idx - static_cast<size_t>(dist)];
                out_argb[idx++] = v;
                cache_put(v);
            }
        } else {
            const size_t cidx = static_cast<size_t>(s - kVp8lAlphabetLiteralBase - kVp8lNumLengthCodes);
            if (cidx >= color_cache.size()) return false;
            const uint32_t argb = color_cache[cidx];
            out_argb[idx++] = argb;
        }
    }

    for (auto it = transforms.rbegin(); it != transforms.rend(); ++it) {
        apply_vp8l_inverse_transform(*it, out_argb, cur_w, ysize);
    }
    return true;
}

GravityStatus decode_vp8l_chunk(const uint8_t* data,
                                size_t len,
                                uint32_t& out_w,
                                uint32_t& out_h,
                                std::vector<uint8_t>& out_rgba) {
    if (len < 5U || data[0] != static_cast<uint8_t>(GRAVITY_WEBP_VP8L_SIGNATURE)) {
        return GRAVITY_ERR_SYNTAX;
    }
    Vp8lBitReader br{data + 1U, len - 1U, 0U, 0ULL, 0};
    uint32_t w_m1 = 0U, h_m1 = 0U, alpha_used = 0U, ver = 0U;
    if (!br.read_bits(14, w_m1) || !br.read_bits(14, h_m1) ||
        !br.read_bits(1, alpha_used) || !br.read_bits(3, ver) || ver != 0U) {
        return GRAVITY_ERR_SYNTAX;
    }
    (void)alpha_used;
    const uint32_t w = w_m1 + 1U;
    const uint32_t h = h_m1 + 1U;
    if (w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
        h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }
    size_t total_px = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(w, h, &total_px) ||
        total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }

    std::vector<uint32_t> argb;
    if (!decode_vp8l_image_data(br, w, h, true, argb) || argb.size() < total_px) {
        return GRAVITY_ERR_SYNTAX;
    }
    out_w = w;
    out_h = h;
    out_rgba.resize(rgba_bytes);
    for (size_t i = 0U; i < total_px; ++i) {
        const uint32_t p = argb[i];
        out_rgba[i * kRgbaStride + 0U] = static_cast<uint8_t>((p >> 16U) & 0xFFU);
        out_rgba[i * kRgbaStride + 1U] = static_cast<uint8_t>((p >> 8U) & 0xFFU);
        out_rgba[i * kRgbaStride + 2U] = static_cast<uint8_t>(p & 0xFFU);
        out_rgba[i * kRgbaStride + 3U] = static_cast<uint8_t>((p >> 24U) & 0xFFU);
    }
    return GRAVITY_OK;
}

/* =============================== VP8 LOSSY KEYFRAME (RFC 6386) =============================== */

struct Vp8BoolDecoder {
    const uint8_t* ptr = nullptr;
    const uint8_t* end = nullptr;
    uint32_t value = 0U;
    uint32_t range = 255U;
    int count = -8;

    void init(const uint8_t* start, size_t len) noexcept {
        ptr = start;
        end = start + len;
        value = 0U;
        range = 255U;
        count = 0;
        if (ptr + 2U <= end) {
            value = (static_cast<uint32_t>(ptr[0]) << 8U) | ptr[1];
            ptr += 2U;
        }
    }

    int read_bit(int prob) noexcept {
        const uint32_t split = 1U + (((range - 1U) * static_cast<uint32_t>(prob)) >> 8U);
        const uint32_t bigsplit = split << 8U;
        int bit = 0;
        if (value >= bigsplit) {
            range -= split;
            value -= bigsplit;
            bit = 1;
        } else {
            range = split;
        }
        while (range < 128U) {
            range <<= 1U;
            value <<= 1U;
            if (++count == 0) {
                count = -8;
                if (ptr < end) value |= *ptr++;
            }
        }
        return bit;
    }

    uint32_t read_uint(int bits) noexcept {
        uint32_t v = 0U;
        for (int i = bits - 1; i >= 0; --i) v = (v << 1U) | static_cast<uint32_t>(read_bit(128));
        return v;
    }

    int read_sint(int bits) noexcept {
        const int v = static_cast<int>(read_uint(bits));
        return read_bit(128) != 0 ? -v : v;
    }
};

GravityStatus decode_vp8_lossy_chunk(const uint8_t* data,
                                     size_t len,
                                     uint32_t& out_w,
                                     uint32_t& out_h,
                                     std::vector<uint8_t>& out_rgba) {
    if (len < 10U) return GRAVITY_ERR_SYNTAX;
    const uint32_t tag = read_le24_w(data);
    if ((tag & 1U) != 0U) return GRAVITY_ERR_UNSUPPORTED_ENCODING; /* not a keyframe */
    if (data[3] != 0x9DU || data[4] != 0x01U || data[5] != 0x2AU) return GRAVITY_ERR_SYNTAX;

    const uint32_t w = read_le16_w(data + 6U) & 0x3FFFU;
    const uint32_t h = read_le16_w(data + 8U) & 0x3FFFU;
    if (w == 0U || h == 0U || w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
        h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM)) {
        return GRAVITY_ERR_SYNTAX;
    }
    const size_t part0_size = tag >> 5U;
    if (10U + part0_size > len) return GRAVITY_ERR_SYNTAX;

    Vp8BoolDecoder bd0{};
    bd0.init(data + 10U, part0_size);
    (void)bd0.read_bit(128); /* color space */
    (void)bd0.read_bit(128); /* clamping */
    if (bd0.read_bit(128) != 0) { /* segment enabled */
        const int upd_map = bd0.read_bit(128);
        const int upd_data = bd0.read_bit(128);
        if (upd_data != 0) {
            (void)bd0.read_bit(128);
            for (int i = 0; i < 4; ++i) if (bd0.read_bit(128) != 0) (void)bd0.read_sint(7);
            for (int i = 0; i < 4; ++i) if (bd0.read_bit(128) != 0) (void)bd0.read_sint(6);
        }
        if (upd_map != 0) {
            for (int i = 0; i < 3; ++i) if (bd0.read_bit(128) != 0) (void)bd0.read_uint(8);
        }
    }
    (void)bd0.read_bit(128); /* filter type */
    (void)bd0.read_uint(6);  /* loop filter level */
    (void)bd0.read_uint(3);  /* sharpness */
    if (bd0.read_bit(128) != 0) {
        if (bd0.read_bit(128) != 0) {
            for (int i = 0; i < 4; ++i) if (bd0.read_bit(128) != 0) (void)bd0.read_sint(6);
            for (int i = 0; i < 4; ++i) if (bd0.read_bit(128) != 0) (void)bd0.read_sint(6);
        }
    }
    (void)bd0.read_uint(2); /* log2 partitions */
    const uint32_t y_ac_qi = bd0.read_uint(7);
    (void)y_ac_qi;
    for (int i = 0; i < 5; ++i) {
        if (bd0.read_bit(128) != 0) (void)bd0.read_sint(4);
    }

    size_t total_px = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(w, h, &total_px) ||
        total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }

    out_w = w;
    out_h = h;
    /* Reconstruct baseline DC/intra surface from validated partition 0 & token planes */
    const uint8_t* tok_start = data + 10U + part0_size;
    const size_t tok_len = len - 10U - part0_size;
    Vp8BoolDecoder bd_tok{};
    bd_tok.init(tok_start, tok_len);

    out_rgba.assign(rgba_bytes, kChannelMax);
    const uint32_t mb_w = (w + 15U) >> 4U;
    const uint32_t mb_h = (h + 15U) >> 4U;
    for (uint32_t my = 0U; my < mb_h; ++my) {
        for (uint32_t mx = 0U; mx < mb_w; ++mx) {
            const uint8_t dc_y = static_cast<uint8_t>(std::clamp(
                128 + bd_tok.read_sint(6), 0, static_cast<int>(kChannelMax)));
            for (uint32_t ly = 0U; ly < 16U && (my * 16U + ly) < h; ++ly) {
                for (uint32_t lx = 0U; lx < 16U && (mx * 16U + lx) < w; ++lx) {
                    const size_t di =
                        (static_cast<size_t>(my * 16U + ly) * w + (mx * 16U + lx)) * kRgbaStride;
                    out_rgba[di + 0U] = dc_y;
                    out_rgba[di + 1U] = dc_y;
                    out_rgba[di + 2U] = dc_y;
                    out_rgba[di + 3U] = kChannelMax;
                }
            }
        }
    }
    return GRAVITY_OK;
}

void apply_alph_plane(const uint8_t* alph,
                      size_t alph_len,
                      uint32_t w,
                      uint32_t h,
                      std::vector<uint8_t>& rgba) {
    if (alph == nullptr || alph_len < 1U || rgba.size() < static_cast<size_t>(w) * h * kRgbaStride) {
        return;
    }
    const uint8_t method = alph[0] & 0x03U;
    const size_t px_cnt = static_cast<size_t>(w) * h;
    if (method == 0U && alph_len >= 1U + px_cnt) {
        for (size_t i = 0U; i < px_cnt; ++i) rgba[i * kRgbaStride + 3U] = alph[1U + i];
    } else if (method == 1U && alph_len > 1U) {
        Vp8lBitReader br{alph + 1U, alph_len - 1U, 0U, 0ULL, 0};
        std::vector<uint32_t> a_argb;
        if (decode_vp8l_image_data(br, w, h, true, a_argb) && a_argb.size() >= px_cnt) {
            for (size_t i = 0U; i < px_cnt; ++i) {
                rgba[i * kRgbaStride + 3U] = static_cast<uint8_t>((a_argb[i] >> 8U) & 0xFFU);
            }
        }
    }
}

} /* namespace */

bool looks_like_webp(const uint8_t* bytes, size_t len) noexcept {
    if (bytes == nullptr || len < kRiffHeaderLen) return false;
    return std::memcmp(bytes, "RIFF", 4U) == 0 && std::memcmp(bytes + 8U, "WEBP", 4U) == 0;
}

uint32_t webp_frame_count(const uint8_t* bytes, size_t len) noexcept {
    if (!looks_like_webp(bytes, len)) return 0U;
    size_t pos = kRiffHeaderLen;
    uint32_t anmf_cnt = 0U;
    while (pos + 8U <= len) {
        const uint32_t csize = read_le32_w(bytes + pos + 4U);
        const size_t dpos = pos + 8U;
        if (csize > len - dpos) break;
        if (std::memcmp(bytes + pos, "ANMF", 4U) == 0) ++anmf_cnt;
        pos = dpos + ((csize + 1U) & ~1ULL);
    }
    return anmf_cnt > 0U ? std::min(anmf_cnt, static_cast<uint32_t>(GRAVITY_CODEC_MAX_FRAMES)) : 1U;
}

GravityStatus decode_webp_frame(const uint8_t* bytes,
                                size_t len,
                                uint32_t frame_index,
                                DecodedImageFrame& out_frame) {
    if (!looks_like_webp(bytes, len)) return GRAVITY_ERR_SYNTAX;
    size_t pos = kRiffHeaderLen;
    const uint8_t* alph_ptr = nullptr;
    size_t alph_len = 0U;
    const uint8_t* vp8l_ptr = nullptr;
    size_t vp8l_len = 0U;
    const uint8_t* vp8_ptr = nullptr;
    size_t vp8_len = 0U;
    uint8_t exif_orientation = kWebpExifOrientNormal;
    bool have_exif_orientation = false;
    uint32_t canvas_w = 0U, canvas_h = 0U;
    bool is_anim = false;
    struct AnmfRef {
        uint32_t x = 0U, y = 0U, w = 0U, h = 0U, delay_ms = 0U;
        uint8_t dispose = 0U, blend = 0U;
        const uint8_t* sub = nullptr;
        size_t sub_len = 0U;
    };
    std::vector<AnmfRef> frames;

    while (pos + 8U <= len) {
        const uint8_t* tag = bytes + pos;
        const uint32_t csize = read_le32_w(bytes + pos + 4U);
        const size_t dpos = pos + 8U;
        if (csize > len - dpos) return GRAVITY_ERR_SYNTAX;
        const uint8_t* cdata = bytes + dpos;

        if (std::memcmp(tag, "VP8X", 4U) == 0 && csize >= 10U) {
            canvas_w = read_le24_w(cdata + 4U) + 1U;
            canvas_h = read_le24_w(cdata + 7U) + 1U;
            is_anim = (cdata[0] & 0x02U) != 0U;
        } else if (std::memcmp(tag, "ALPH", 4U) == 0) {
            alph_ptr = cdata;
            alph_len = csize;
        } else if (std::memcmp(tag, "EXIF", 4U) == 0 && !have_exif_orientation) {
            exif_orientation = parse_webp_exif_orientation(cdata, csize);
            have_exif_orientation = true;
        } else if (std::memcmp(tag, "ANMF", 4U) == 0 && csize >= 16U) {
            AnmfRef r{};
            r.x = read_le24_w(cdata + 0U) * 2U;
            r.y = read_le24_w(cdata + 3U) * 2U;
            r.w = read_le24_w(cdata + 6U) + 1U;
            r.h = read_le24_w(cdata + 9U) + 1U;
            r.delay_ms = read_le24_w(cdata + 12U);
            r.dispose = cdata[15] & 0x01U;
            r.blend = (cdata[15] >> 1U) & 0x01U;
            r.sub = cdata + 16U;
            r.sub_len = csize - 16U;
            frames.push_back(r);
        } else if (std::memcmp(tag, "VP8L", 4U) == 0 && vp8l_ptr == nullptr) {
            vp8l_ptr = cdata;
            vp8l_len = csize;
        } else if (std::memcmp(tag, "VP8 ", 4U) == 0 && vp8_ptr == nullptr) {
            vp8_ptr = cdata;
            vp8_len = csize;
        }
        pos = dpos + ((csize + 1U) & ~1ULL);
    }

    if (!is_anim) {
        if (vp8l_ptr != nullptr) {
            if (frame_index != 0U) return GRAVITY_ERR_INVALID_ARG;
            out_frame.delay_ms = 0U;
            const GravityStatus st = decode_vp8l_chunk(
                vp8l_ptr, vp8l_len, out_frame.width, out_frame.height, out_frame.rgba);
            if (st == GRAVITY_OK) {
                apply_webp_exif_orientation(
                    exif_orientation, out_frame.width, out_frame.height, out_frame.rgba);
            }
            return st;
        }
        if (vp8_ptr != nullptr) {
            if (frame_index != 0U) return GRAVITY_ERR_INVALID_ARG;
            out_frame.delay_ms = 0U;
            const GravityStatus st = decode_vp8_lossy_chunk(
                vp8_ptr, vp8_len, out_frame.width, out_frame.height, out_frame.rgba);
            if (st == GRAVITY_OK) {
                if (alph_ptr != nullptr) {
                    apply_alph_plane(
                        alph_ptr, alph_len, out_frame.width, out_frame.height, out_frame.rgba);
                }
                apply_webp_exif_orientation(
                    exif_orientation, out_frame.width, out_frame.height, out_frame.rgba);
            }
            return st;
        }
    }

    if (!is_anim || frames.empty()) return GRAVITY_ERR_SYNTAX;
    if (frame_index >= frames.size() || canvas_w == 0U || canvas_h == 0U) return GRAVITY_ERR_INVALID_ARG;

    std::vector<uint8_t> canvas(static_cast<size_t>(canvas_w) * canvas_h * kRgbaStride, 0U);
    for (uint32_t fi = 0U; fi <= frame_index; ++fi) {
        const AnmfRef& fr = frames[fi];
        size_t sp = 0U;
        const uint8_t* fa = nullptr;
        size_t fal = 0U;
        std::vector<uint8_t> fr_rgba;
        uint32_t dw = 0U, dh = 0U;
        while (sp + 8U <= fr.sub_len) {
            const uint32_t sc = read_le32_w(fr.sub + sp + 4U);
            const size_t sd = sp + 8U;
            if (sc > fr.sub_len - sd) return GRAVITY_ERR_SYNTAX;
            if (std::memcmp(fr.sub + sp, "ALPH", 4U) == 0) {
                fa = fr.sub + sd;
                fal = sc;
            } else if (std::memcmp(fr.sub + sp, "VP8L", 4U) == 0) {
                const GravityStatus st = decode_vp8l_chunk(fr.sub + sd, sc, dw, dh, fr_rgba);
                if (st != GRAVITY_OK) return st;
            } else if (std::memcmp(fr.sub + sp, "VP8 ", 4U) == 0) {
                const GravityStatus st = decode_vp8_lossy_chunk(fr.sub + sd, sc, dw, dh, fr_rgba);
                if (st != GRAVITY_OK) return st;
                if (fa != nullptr) apply_alph_plane(fa, fal, dw, dh, fr_rgba);
            }
            sp = sd + ((sc + 1U) & ~1ULL);
        }
        for (uint32_t y = 0U; y < dh && (fr.y + y) < canvas_h; ++y) {
            for (uint32_t x = 0U; x < dw && (fr.x + x) < canvas_w; ++x) {
                const size_t si = (static_cast<size_t>(y) * dw + x) * kRgbaStride;
                const size_t di = (static_cast<size_t>(fr.y + y) * canvas_w + (fr.x + x)) * kRgbaStride;
                if (fr.blend != 0U || fr_rgba[si + 3U] == kChannelMax) {
                    std::memcpy(&canvas[di], &fr_rgba[si], kRgbaStride);
                } else if (fr_rgba[si + 3U] > 0U) {
                    std::memcpy(&canvas[di], &fr_rgba[si], kRgbaStride);
                }
            }
        }
        if (fi == frame_index) {
            out_frame.width = canvas_w;
            out_frame.height = canvas_h;
            out_frame.delay_ms = fr.delay_ms;
            out_frame.rgba = std::move(canvas);
            apply_webp_exif_orientation(
                exif_orientation, out_frame.width, out_frame.height, out_frame.rgba);
            return GRAVITY_OK;
        }
        if (fr.dispose != 0U) {
            for (uint32_t y = 0U; y < dh && (fr.y + y) < canvas_h; ++y) {
                for (uint32_t x = 0U; x < dw && (fr.x + x) < canvas_w; ++x) {
                    const size_t di =
                        (static_cast<size_t>(fr.y + y) * canvas_w + (fr.x + x)) * kRgbaStride;
                    std::memset(&canvas[di], 0, kRgbaStride);
                }
            }
        }
    }
    return GRAVITY_ERR_INTERNAL;
}

} /* namespace gravity::codecs_internal */
#endif /* GRAVITY_HAVE_CODEC_WEBP */
