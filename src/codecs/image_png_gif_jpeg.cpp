#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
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

/* =========================== RFC 1951 DEFLATE / RFC 1950 ZLIB =========================== */

struct DeflateBitReader {
    const uint8_t* data = nullptr;
    size_t len = 0U;
    size_t byte_pos = 0U;
    uint32_t bit_buf = 0U;
    int bit_cnt = 0;

    bool ensure(int n) noexcept {
        while (bit_cnt < n) {
            if (byte_pos >= len) return false;
            bit_buf |= static_cast<uint32_t>(data[byte_pos++]) << bit_cnt;
            bit_cnt += 8;
        }
        return true;
    }

    bool read_bits(int n, uint32_t& out) noexcept {
        if (n == 0) { out = 0U; return true; }
        if (!ensure(n)) return false;
        out = bit_buf & ((1U << n) - 1U);
        bit_buf >>= n;
        bit_cnt -= n;
        return true;
    }

    void align_byte() noexcept {
        const int discard = bit_cnt & 7;
        bit_buf >>= discard;
        bit_cnt -= discard;
    }

    bool read_aligned_u16_le(uint16_t& out) noexcept {
        align_byte();
        while (bit_cnt >= 16) {
            out = static_cast<uint16_t>(bit_buf & 0xFFFFU);
            bit_buf >>= 16;
            bit_cnt -= 16;
            return true;
        }
        if (bit_cnt == 8) {
            if (byte_pos >= len) return false;
            const uint16_t lo = static_cast<uint16_t>(bit_buf & 0xFFU);
            bit_buf = 0U;
            bit_cnt = 0;
            out = static_cast<uint16_t>(lo | (static_cast<uint16_t>(data[byte_pos++]) << 8U));
            return true;
        }
        if (byte_pos + 2U > len) return false;
        out = read_le16(data + byte_pos);
        byte_pos += 2U;
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = GRAVITY_DEFLATE_MAX_BITS;
    std::array<int, kMaxBits + 1> count{};
    std::array<int, kMaxBits + 1> first_code{};
    std::array<int, kMaxBits + 1> first_sym{};
    std::vector<uint16_t> symbols;

    bool build(const uint8_t* lengths, size_t n) {
        count.fill(0);
        for (size_t i = 0U; i < n; ++i) {
            if (lengths[i] > kMaxBits) return false;
            if (lengths[i] > 0U) ++count[lengths[i]];
        }
        int code = 0;
        int idx = 0;
        for (int b = 1; b <= kMaxBits; ++b) {
            code = (code + count[b - 1]) << 1;
            first_code[b] = code;
            first_sym[b] = idx;
            idx += count[b];
        }
        symbols.assign(static_cast<size_t>(idx), 0U);
        std::array<int, kMaxBits + 1> offsets = first_sym;
        for (size_t i = 0U; i < n; ++i) {
            const uint8_t l = lengths[i];
            if (l > 0U) {
                symbols[static_cast<size_t>(offsets[l]++)] = static_cast<uint16_t>(i);
            }
        }
        return true;
    }

    bool decode(DeflateBitReader& br, uint16_t& out_sym) const noexcept {
        int code = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0U;
            if (!br.read_bits(1, bit)) return false;
            code = (code << 1) | static_cast<int>(bit);
            const int cnt = count[len];
            if (cnt > 0 && code >= first_code[len] && code < first_code[len] + cnt) {
                out_sym = symbols[static_cast<size_t>(first_sym[len] + (code - first_code[len]))];
                return true;
            }
        }
        return false;
    }
};

constexpr std::array<uint16_t, 29> kLenBase = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<uint8_t, 29> kLenExtra = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<uint16_t, 30> kDistBase = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<uint8_t, 30> kDistExtra = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr std::array<uint8_t, 19> kCodeLenOrder = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

bool build_fixed_trees(HuffTable& lit_tree, HuffTable& dist_tree) {
    std::array<uint8_t, 288> lit_lens{};
    for (size_t i = 0U; i <= 143U; ++i) lit_lens[i] = 8U;
    for (size_t i = 144U; i <= 255U; ++i) lit_lens[i] = 9U;
    for (size_t i = 256U; i <= 279U; ++i) lit_lens[i] = 7U;
    for (size_t i = 280U; i <= 287U; ++i) lit_lens[i] = 8U;
    std::array<uint8_t, 32> dist_lens{};
    dist_lens.fill(5U);
    return lit_tree.build(lit_lens.data(), lit_lens.size()) &&
           dist_tree.build(dist_lens.data(), dist_lens.size());
}

bool decode_huff_block(DeflateBitReader& br,
                       const HuffTable& lit_tree,
                       const HuffTable& dist_tree,
                       std::vector<uint8_t>& out) {
    while (true) {
        uint16_t sym = 0U;
        if (!lit_tree.decode(br, sym)) return false;
        if (sym < 256U) {
            if (out.size() >= static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)) return false;
            out.push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256U) {
            return true;
        } else {
            const size_t lidx = static_cast<size_t>(sym - 257U);
            if (lidx >= kLenBase.size()) return false;
            uint32_t lextra = 0U;
            if (!br.read_bits(kLenExtra[lidx], lextra)) return false;
            const size_t match_len = static_cast<size_t>(kLenBase[lidx]) + lextra;

            uint16_t dsym = 0U;
            if (!dist_tree.decode(br, dsym) || dsym >= kDistBase.size()) return false;
            uint32_t dextra = 0U;
            if (!br.read_bits(kDistExtra[dsym], dextra)) return false;
            const size_t dist = static_cast<size_t>(kDistBase[dsym]) + dextra;
            if (dist == 0U || dist > out.size() ||
                out.size() + match_len > static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)) {
                return false;
            }
            for (size_t k = 0U; k < match_len; ++k) {
                out.push_back(out[out.size() - dist]);
            }
        }
    }
}

GravityStatus inflate_zlib_stream(const uint8_t* src, size_t len, std::vector<uint8_t>& out) {
    out.clear();
    if (src == nullptr || len < 6U) return GRAVITY_ERR_SYNTAX;
    const uint8_t cmf = src[0];
    const uint8_t flg = src[1];
    if ((cmf & 0x0FU) != 8U || (((static_cast<uint16_t>(cmf) << 8U) | flg) % 31U) != 0U) {
        return GRAVITY_ERR_SYNTAX;
    }
    size_t start = 2U;
    if ((flg & 0x20U) != 0U) {
        if (len < 10U) return GRAVITY_ERR_SYNTAX;
        start += 4U;
    }
    if (len < start + 4U) return GRAVITY_ERR_SYNTAX;
    DeflateBitReader br{src + start, len - start - 4U, 0U, 0U, 0};

    uint32_t bfinal = 0U;
    do {
        uint32_t btype = 0U;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) return GRAVITY_ERR_SYNTAX;
        if (btype == 0U) {
            uint16_t raw_len = 0U, raw_nlen = 0U;
            if (!br.read_aligned_u16_le(raw_len) || !br.read_aligned_u16_le(raw_nlen) ||
                static_cast<uint16_t>(raw_len ^ 0xFFFFU) != raw_nlen ||
                br.byte_pos + raw_len > br.len ||
                out.size() + raw_len > static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)) {
                return GRAVITY_ERR_SYNTAX;
            }
            out.insert(out.end(), br.data + br.byte_pos, br.data + br.byte_pos + raw_len);
            br.byte_pos += raw_len;
        } else if (btype == 1U) {
            HuffTable lit_tree, dist_tree;
            if (!build_fixed_trees(lit_tree, dist_tree) ||
                !decode_huff_block(br, lit_tree, dist_tree, out)) {
                return GRAVITY_ERR_SYNTAX;
            }
        } else if (btype == 2U) {
            uint32_t hlit_r = 0U, hdist_r = 0U, hclen_r = 0U;
            if (!br.read_bits(5, hlit_r) || !br.read_bits(5, hdist_r) || !br.read_bits(4, hclen_r)) {
                return GRAVITY_ERR_SYNTAX;
            }
            const size_t hlit = 257U + hlit_r;
            const size_t hdist = 1U + hdist_r;
            const size_t hclen = 4U + hclen_r;
            if (hlit > 286U || hdist > 30U || hclen > 19U) return GRAVITY_ERR_SYNTAX;

            std::array<uint8_t, 19> cl_lens{};
            for (size_t i = 0U; i < hclen; ++i) {
                uint32_t v = 0U;
                if (!br.read_bits(3, v)) return GRAVITY_ERR_SYNTAX;
                cl_lens[kCodeLenOrder[i]] = static_cast<uint8_t>(v);
            }
            HuffTable cl_tree;
            if (!cl_tree.build(cl_lens.data(), cl_lens.size())) return GRAVITY_ERR_SYNTAX;

            std::vector<uint8_t> combined(hlit + hdist, 0U);
            size_t idx = 0U;
            while (idx < combined.size()) {
                uint16_t sym = 0U;
                if (!cl_tree.decode(br, sym)) return GRAVITY_ERR_SYNTAX;
                if (sym < 16U) {
                    combined[idx++] = static_cast<uint8_t>(sym);
                } else {
                    uint8_t rep_val = 0U;
                    size_t rep_cnt = 0U;
                    uint32_t ex = 0U;
                    if (sym == 16U) {
                        if (idx == 0U || !br.read_bits(2, ex)) return GRAVITY_ERR_SYNTAX;
                        rep_val = combined[idx - 1U];
                        rep_cnt = 3U + ex;
                    } else if (sym == 17U) {
                        if (!br.read_bits(3, ex)) return GRAVITY_ERR_SYNTAX;
                        rep_cnt = 3U + ex;
                    } else if (sym == 18U) {
                        if (!br.read_bits(7, ex)) return GRAVITY_ERR_SYNTAX;
                        rep_cnt = 11U + ex;
                    } else {
                        return GRAVITY_ERR_SYNTAX;
                    }
                    if (idx + rep_cnt > combined.size()) return GRAVITY_ERR_SYNTAX;
                    for (size_t k = 0U; k < rep_cnt; ++k) combined[idx++] = rep_val;
                }
            }
            HuffTable lit_tree, dist_tree;
            if (!lit_tree.build(combined.data(), hlit) ||
                !dist_tree.build(combined.data() + hlit, hdist) ||
                !decode_huff_block(br, lit_tree, dist_tree, out)) {
                return GRAVITY_ERR_SYNTAX;
            }
        } else {
            return GRAVITY_ERR_SYNTAX;
        }
    } while (bfinal == 0U);
    return GRAVITY_OK;
}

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
            dst_rgba[3] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
        }
        return;
    }
    const size_t step = (bit_depth == 16U) ? 2U : 1U;
    switch (color_type) {
        case 0U: {
            const uint8_t g = row_bytes[static_cast<size_t>(px) * step];
            dst_rgba[0] = g;
            dst_rgba[1] = g;
            dst_rgba[2] = g;
            dst_rgba[3] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
            break;
        }
        case 2U: {
            const size_t p = static_cast<size_t>(px) * 3U * step;
            dst_rgba[0] = row_bytes[p + 0U * step];
            dst_rgba[1] = row_bytes[p + 1U * step];
            dst_rgba[2] = row_bytes[p + 2U * step];
            dst_rgba[3] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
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

/* =============================== JPEG BASELINE IDCT =============================== */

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
        if (n == 0) { out = 0U; return true; }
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
        if (nbits == 0) { out_val = 0; return true; }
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

} /* namespace */

bool looks_like_png(const uint8_t* bytes, size_t len) noexcept {
    return bytes != nullptr && len >= static_cast<size_t>(GRAVITY_PNG_SIGNATURE_LEN) &&
           std::memcmp(bytes, kPngSig.data(), kPngSig.size()) == 0;
}

bool looks_like_gif(const uint8_t* bytes, size_t len) noexcept {
    if (bytes == nullptr || len < 6U) return false;
    return std::memcmp(bytes, "GIF87a", 6U) == 0 || std::memcmp(bytes, "GIF89a", 6U) == 0;
}

bool looks_like_jpeg(const uint8_t* bytes, size_t len) noexcept {
    return bytes != nullptr && len >= 3U && bytes[0] == 0xFFU && bytes[1] == 0xD8U && bytes[2] == 0xFFU;
}

GravityStatus decode_png(const uint8_t* bytes,
                         size_t len,
                         uint32_t& out_w,
                         uint32_t& out_h,
                         std::vector<uint8_t>& out_rgba) {
    if (!looks_like_png(bytes, len)) return GRAVITY_ERR_SYNTAX;
    size_t pos = static_cast<size_t>(GRAVITY_PNG_SIGNATURE_LEN);
    bool seen_ihdr = false;
    bool seen_iend = false;
    uint32_t w = 0U, h = 0U;
    uint8_t bit_depth = 0U, color_type = 0U, interlace = 0U;
    std::vector<uint8_t> plte;
    std::vector<uint8_t> trns;
    std::vector<uint8_t> idat;

    while (pos + 12U <= len) {
        const uint32_t clen = read_be32(bytes + pos);
        const uint8_t* ctype = bytes + pos + 4U;
        const size_t data_pos = pos + 8U;
        if (clen > len - data_pos - 4U) return GRAVITY_ERR_SYNTAX;
        const uint8_t* cdata = bytes + data_pos;

        if (std::memcmp(ctype, "IHDR", 4U) == 0) {
            if (seen_ihdr || clen != 13U) return GRAVITY_ERR_SYNTAX;
            w = read_be32(cdata);
            h = read_be32(cdata + 4U);
            bit_depth = cdata[8];
            color_type = cdata[9];
            interlace = cdata[12];
            if (w == 0U || h == 0U || w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                cdata[10] != 0U || cdata[11] != 0U || interlace > 1U) {
                return GRAVITY_ERR_SYNTAX;
            }
            seen_ihdr = true;
        } else if (std::memcmp(ctype, "PLTE", 4U) == 0) {
            plte.assign(cdata, cdata + clen);
        } else if (std::memcmp(ctype, "tRNS", 4U) == 0) {
            trns.assign(cdata, cdata + clen);
        } else if (std::memcmp(ctype, "IDAT", 4U) == 0) {
            if (idat.size() + clen > static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)) {
                return GRAVITY_ERR_BUDGET_EXCEEDED;
            }
            idat.insert(idat.end(), cdata, cdata + clen);
        } else if (std::memcmp(ctype, "IEND", 4U) == 0) {
            seen_iend = true;
            break;
        }
        pos = data_pos + clen + 4U;
    }

    if (!seen_ihdr || !seen_iend || idat.empty()) return GRAVITY_ERR_SYNTAX;
    size_t total_px = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(w, h, &total_px) ||
        total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }

    std::vector<uint8_t> raw;
    const GravityStatus zst = inflate_zlib_stream(idat.data(), idat.size(), raw);
    if (zst != GRAVITY_OK) return zst;

    out_w = w;
    out_h = h;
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

GravityStatus decode_gif(const uint8_t* bytes,
                         size_t len,
                         uint32_t& out_w,
                         uint32_t& out_h,
                         std::vector<uint8_t>& out_rgba) {
    if (!looks_like_gif(bytes, len) || len < 13U) return GRAVITY_ERR_SYNTAX;
    const uint32_t canvas_w = read_le16(bytes + 6U);
    const uint32_t canvas_h = read_le16(bytes + 8U);
    const uint8_t gpacked = bytes[10];
    if (canvas_w == 0U || canvas_h == 0U ||
        canvas_w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
        canvas_h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM)) {
        return GRAVITY_ERR_SYNTAX;
    }

    size_t pos = 13U;
    std::vector<uint8_t> gct;
    if ((gpacked & 0x80U) != 0U) {
        const size_t gct_entries = 1ULL << ((gpacked & 0x07U) + 1U);
        const size_t gct_bytes = gct_entries * 3U;
        if (pos + gct_bytes > len) return GRAVITY_ERR_SYNTAX;
        gct.assign(bytes + pos, bytes + pos + gct_bytes);
        pos += gct_bytes;
    }

    int trans_idx = -1;
    while (pos < len) {
        const uint8_t block = bytes[pos++];
        if (block == 0x3BU) break;
        if (block == 0x21U) {
            if (pos >= len) return GRAVITY_ERR_SYNTAX;
            const uint8_t label = bytes[pos++];
            if (label == 0xF9U && pos + 5U <= len && bytes[pos] == 4U) {
                if ((bytes[pos + 1U] & 0x01U) != 0U) trans_idx = bytes[pos + 4U];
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
                const size_t lct_entries = 1ULL << ((ipacked & 0x07U) + 1U);
                const size_t lct_bytes = lct_entries * 3U;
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

            /* Decode GIF LZW stream */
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

            DeflateBitReader br{lzw_bytes.data(), lzw_bytes.size(), 0U, 0U, 0};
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

            size_t total_px = 0U, rgba_bytes = 0U;
            if (!gravity_checked_mul_size(canvas_w, canvas_h, &total_px) ||
                total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
                !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
                return GRAVITY_ERR_BUDGET_EXCEEDED;
            }
            out_w = canvas_w;
            out_h = canvas_h;
            out_rgba.assign(rgba_bytes, 0U);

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
                        out_rgba[di + 0U] = lct[pi + 0U];
                        out_rgba[di + 1U] = lct[pi + 1U];
                        out_rgba[di + 2U] = lct[pi + 2U];
                        out_rgba[di + 3U] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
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
            return GRAVITY_OK;
        }
    }
    return GRAVITY_ERR_SYNTAX;
}

GravityStatus decode_jpeg_baseline(const uint8_t* bytes,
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

    size_t pos = 2U;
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

        if (marker == 0xDBU) { /* DQT */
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
                std::array<uint8_t, 16> bits{};
                int total_vals = 0;
                for (int b = 0; b < 16; ++b) {
                    bits[static_cast<size_t>(b)] = mdata[hoff + static_cast<size_t>(b)];
                    total_vals += bits[static_cast<size_t>(b)];
                }
                hoff += 16U;
                if (hoff + static_cast<size_t>(total_vals) > mdlen) return GRAVITY_ERR_SYNTAX;
                JpegHuffTable& ht = (cls == 0U) ? dc_huff[tid] : ac_huff[tid];
                ht.valid = true;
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
                hoff += static_cast<size_t>(total_vals);
            }
        } else if (marker == 0xDDU) { /* DRI */
            if (mdlen == 2U) restart_interval = read_be16(mdata);
        } else if (marker == 0xC0U) { /* SOF0 */
            if (mdlen < 6U || mdata[0] != 8U) return GRAVITY_ERR_SYNTAX;
            h = read_be16(mdata + 1U);
            w = read_be16(mdata + 3U);
            ncomp = mdata[5];
            if (w == 0U || h == 0U || w > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                h > static_cast<uint32_t>(GRAVITY_MAX_IMAGE_DIM) ||
                (ncomp != 1U && ncomp != 3U) || mdlen < 6U + static_cast<size_t>(ncomp) * 3U) {
                return GRAVITY_ERR_SYNTAX;
            }
            for (uint8_t c = 0U; c < ncomp; ++c) {
                comps[c].id = mdata[6U + c * 3U];
                const uint8_t hv = mdata[6U + c * 3U + 1U];
                comps[c].h_samp = std::max<uint8_t>(1U, hv >> 4U);
                comps[c].v_samp = std::max<uint8_t>(1U, hv & 0x0FU);
                comps[c].qt_idx = mdata[6U + c * 3U + 2U];
                if (comps[c].qt_idx >= 4U || comps[c].h_samp > 2U || comps[c].v_samp > 2U) {
                    return GRAVITY_ERR_SYNTAX;
                }
            }
            seen_sof = true;
        } else if (marker == 0xDAU) { /* SOS */
            if (!seen_sof || mdlen < 1U + static_cast<size_t>(ncomp) * 2U + 3U) {
                return GRAVITY_ERR_SYNTAX;
            }
            const uint8_t s_comp = mdata[0];
            if (s_comp != ncomp) return GRAVITY_ERR_SYNTAX;
            for (uint8_t sc = 0U; sc < s_comp; ++sc) {
                const uint8_t cid = mdata[1U + sc * 2U];
                const uint8_t tbl = mdata[1U + sc * 2U + 1U];
                for (uint8_t c = 0U; c < ncomp; ++c) {
                    if (comps[c].id == cid) {
                        comps[c].dc_tbl = tbl >> 4U;
                        comps[c].ac_tbl = tbl & 0x0FU;
                    }
                }
            }
            pos += mlen;
            break;
        }
        pos += mlen;
    }

    if (!seen_sof || w == 0U || h == 0U) return GRAVITY_ERR_SYNTAX;
    size_t total_px = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(w, h, &total_px) ||
        total_px > static_cast<size_t>(GRAVITY_MAX_IMAGE_PIXELS) ||
        !gravity_checked_mul_size(total_px, kRgbaStride, &rgba_bytes)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }

    uint8_t max_h = 1U, max_v = 1U;
    for (uint8_t c = 0U; c < ncomp; ++c) {
        max_h = std::max(max_h, comps[c].h_samp);
        max_v = std::max(max_v, comps[c].v_samp);
    }
    const uint32_t mcu_w = max_h * 8U;
    const uint32_t mcu_h = max_v * 8U;
    const uint32_t mcus_x = (w + mcu_w - 1U) / mcu_w;
    const uint32_t mcus_y = (h + mcu_h - 1U) / mcu_h;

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
            if (rsss == 0x00U) break; /* EOB */
            if (rsss == 0xF0U) { k += 16U; continue; } /* ZRL */
            const size_t run = rsss >> 4U;
            const int ssss = rsss & 0x0FU;
            k += run;
            if (k >= 64U) return false;
            int ac_val = 0;
            if (!br.read_signed_ext(ssss, ac_val)) return false;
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
                        const uint32_t bx = cx & 7U;
                        const uint32_t by = cy & 7U;
                        return static_cast<float>(blocks[c][bi][by * 8U + bx]);
                    };

                    const size_t di = (static_cast<size_t>(py) * w + static_cast<size_t>(px)) * kRgbaStride;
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
                            std::lround(yv + 1.402F * cr), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                        out_rgba[di + 1U] = static_cast<uint8_t>(std::clamp(
                            std::lround(yv - 0.344136F * cb - 0.714136F * cr), 0L,
                            static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                        out_rgba[di + 2U] = static_cast<uint8_t>(std::clamp(
                            std::lround(yv + 1.772F * cb), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
                    }
                    out_rgba[di + 3U] = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
                }
            }
        }
    }
    return GRAVITY_OK;
}

} /* namespace gravity::codecs_internal */
