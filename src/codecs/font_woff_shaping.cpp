#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"

#ifdef GRAVITY_HAVE_CODEC_FONT

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

namespace gravity::codecs_internal {
namespace {

constexpr uint32_t kSfntTtfSig = static_cast<uint32_t>(GRAVITY_TTF_SFNT_VERSION_1);
constexpr uint32_t kSfntTrueSig = 0x74727565U;
constexpr uint32_t kSfntOtfSig = static_cast<uint32_t>(GRAVITY_OTF_CFF_SIGNATURE);
constexpr uint32_t kWoff1Sig = static_cast<uint32_t>(GRAVITY_WOFF1_SIGNATURE);
constexpr uint32_t kWoff2Sig = static_cast<uint32_t>(GRAVITY_WOFF2_SIGNATURE);
constexpr float kCffFlatTol = 0.25F;
constexpr float kFixed16Scale = 65536.0F;

uint16_t r_be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | p[1]);
}

int16_t r_bes16(const uint8_t* p) noexcept {
    return static_cast<int16_t>(r_be16(p));
}

uint32_t r_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
           (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

void w_be16(uint8_t* dst, uint16_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v >> 8U);
    dst[1] = static_cast<uint8_t>(v & 0xFFU);
}

void w_be32(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    dst[2] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    dst[3] = static_cast<uint8_t>(v & 0xFFU);
}

struct SfntTableInput {
    uint8_t tag[4]{};
    std::vector<uint8_t> data;
};

bool assemble_sfnt(uint32_t flavor,
                   std::vector<SfntTableInput>& tables,
                   std::vector<uint8_t>& out_sfnt) {
    if (tables.empty() || tables.size() > static_cast<size_t>(GRAVITY_WOFF2_MAX_TABLES)) return false;
    std::sort(tables.begin(), tables.end(), [](const SfntTableInput& a, const SfntTableInput& b) {
        return std::memcmp(a.tag, b.tag, 4U) < 0;
    });
    const uint16_t nt = static_cast<uint16_t>(tables.size());
    uint16_t entry_sel = 0U;
    uint16_t search_range = 16U;
    while (search_range * 2U <= static_cast<uint16_t>(nt * 16U)) {
        search_range = static_cast<uint16_t>(search_range * 2U);
        ++entry_sel;
    }
    const size_t dir_len = 12U + static_cast<size_t>(nt) * 16U;
    size_t total_len = dir_len;
    for (const auto& t : tables) {
        total_len += (t.data.size() + 3U) & ~3ULL;
        if (total_len > static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)) return false;
    }

    out_sfnt.assign(total_len, 0U);
    w_be32(out_sfnt.data(), flavor);
    w_be16(out_sfnt.data() + 4U, nt);
    w_be16(out_sfnt.data() + 6U, search_range);
    w_be16(out_sfnt.data() + 8U, entry_sel);
    w_be16(out_sfnt.data() + 10U, static_cast<uint16_t>(nt * 16U - search_range));

    size_t cur_off = dir_len;
    for (size_t i = 0U; i < tables.size(); ++i) {
        uint8_t* rec = out_sfnt.data() + 12U + i * 16U;
        std::memcpy(rec, tables[i].tag, 4U);
        w_be32(rec + 8U, static_cast<uint32_t>(cur_off));
        w_be32(rec + 12U, static_cast<uint32_t>(tables[i].data.size()));
        uint32_t csum = 0U;
        const size_t padded = (tables[i].data.size() + 3U) & ~3ULL;
        if (!tables[i].data.empty()) {
            std::memcpy(out_sfnt.data() + cur_off, tables[i].data.data(), tables[i].data.size());
        }
        for (size_t k = 0U; k + 3U < padded; k += 4U) {
            csum += r_be32(out_sfnt.data() + cur_off + k);
        }
        w_be32(rec + 4U, csum);
        cur_off += padded;
    }
    return true;
}

/* =============================== WOFF1 UNPACKER =============================== */

GravityStatus unpack_woff1(const uint8_t* data, size_t len, std::vector<uint8_t>& out_sfnt) {
    if (len < 44U) return GRAVITY_ERR_SYNTAX;
    const uint32_t flavor = r_be32(data + 4U);
    const uint16_t num_tables = r_be16(data + 12U);
    if (num_tables == 0U || num_tables > static_cast<uint16_t>(GRAVITY_WOFF2_MAX_TABLES) ||
        44U + static_cast<size_t>(num_tables) * 20U > len) {
        return GRAVITY_ERR_SYNTAX;
    }

    std::vector<SfntTableInput> tables(num_tables);
    for (uint16_t i = 0U; i < num_tables; ++i) {
        const uint8_t* rec = data + 44U + static_cast<size_t>(i) * 20U;
        std::memcpy(tables[i].tag, rec, 4U);
        const uint32_t off = r_be32(rec + 4U);
        const uint32_t comp_len = r_be32(rec + 8U);
        const uint32_t orig_len = r_be32(rec + 12U);
        if (orig_len > static_cast<uint32_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES) ||
            static_cast<size_t>(off) + comp_len > len || comp_len > orig_len) {
            return GRAVITY_ERR_SYNTAX;
        }
        if (comp_len == orig_len) {
            tables[i].data.assign(data + off, data + off + orig_len);
        } else {
            const GravityStatus zst = inflate_zlib_stream(data + off, comp_len, tables[i].data);
            if (zst != GRAVITY_OK || tables[i].data.size() != orig_len) {
                return GRAVITY_ERR_SYNTAX;
            }
        }
    }
    return assemble_sfnt(flavor, tables, out_sfnt) ? GRAVITY_OK : GRAVITY_ERR_SYNTAX;
}

/* =============================== RFC 7932 BROTLI + WOFF2 =============================== */

struct BrotliBitReader {
    const uint8_t* data = nullptr;
    size_t len = 0U;
    size_t byte_pos = 0U;
    uint64_t buf = 0ULL;
    int cnt = 0;

    bool ensure(int n) noexcept {
        while (cnt < n) {
            if (byte_pos >= len) return false;
            buf |= static_cast<uint64_t>(data[byte_pos++]) << cnt;
            cnt += 8;
        }
        return true;
    }

    bool read_bits(int n, uint32_t& out) noexcept {
        if (n == 0) {
            out = 0U;
            return true;
        }
        if (!ensure(n)) return false;
        out = static_cast<uint32_t>(buf & ((1ULL << n) - 1ULL));
        buf >>= n;
        cnt -= n;
        return true;
    }

    bool align_to_byte() noexcept {
        const int discard = cnt & 7;
        uint32_t z = 0U;
        if (!read_bits(discard, z) || z != 0U) return false;
        const size_t whole_buffered = static_cast<size_t>(cnt >> 3);
        if (whole_buffered > byte_pos) return false;
        byte_pos -= whole_buffered;
        cnt = 0;
        buf = 0ULL;
        return true;
    }
};

struct BrotliHuffTree {
    static constexpr int kMaxBrotliBits = 15;
    bool is_single = false;
    uint16_t single_sym = 0U;
    std::array<int, kMaxBrotliBits + 1> count{};
    std::array<int, kMaxBrotliBits + 1> first_code{};
    std::array<int, kMaxBrotliBits + 1> first_sym{};
    std::vector<uint16_t> symbols;

    bool build(const std::vector<uint8_t>& lens) {
        count.fill(0);
        int nz = 0;
        uint16_t last_nz = 0U;
        for (size_t i = 0U; i < lens.size(); ++i) {
            if (lens[i] > kMaxBrotliBits) return false;
            if (lens[i] > 0U) {
                ++count[lens[i]];
                ++nz;
                last_nz = static_cast<uint16_t>(i);
            }
        }
        if (nz == 0) return false;
        if (nz == 1) {
            is_single = true;
            single_sym = last_nz;
            return true;
        }
        is_single = false;
        int code = 0;
        int idx = 0;
        for (int b = 1; b <= kMaxBrotliBits; ++b) {
            code = (code + count[b - 1]) << 1;
            first_code[b] = code;
            first_sym[b] = idx;
            idx += count[b];
        }
        symbols.assign(static_cast<size_t>(idx), 0U);
        std::array<int, kMaxBrotliBits + 1> offsets = first_sym;
        for (size_t i = 0U; i < lens.size(); ++i) {
            const uint8_t l = lens[i];
            if (l > 0U) symbols[static_cast<size_t>(offsets[l]++)] = static_cast<uint16_t>(i);
        }
        return true;
    }

    bool decode(BrotliBitReader& br, uint16_t& out) const noexcept {
        if (is_single) {
            out = single_sym;
            return true;
        }
        int code = 0;
        for (int b = 1; b <= kMaxBrotliBits; ++b) {
            uint32_t bit = 0U;
            if (!br.read_bits(1, bit)) return false;
            code = (code << 1) | static_cast<int>(bit);
            const int c = count[b];
            if (c > 0 && code >= first_code[b] && code < first_code[b] + c) {
                out = symbols[static_cast<size_t>(first_sym[b] + (code - first_code[b]))];
                return true;
            }
        }
        return false;
    }
};

constexpr std::array<uint8_t, 18> kBrotliClOrder = {
    1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15};

bool read_brotli_var_u32(BrotliBitReader& br, uint32_t& out) noexcept {
    uint32_t f = 0U;
    if (!br.read_bits(1, f)) return false;
    if (f == 0U) { out = 1U; return true; }
    uint32_t n = 0U;
    if (!br.read_bits(3, n)) return false;
    if (n == 0U) { out = 2U; return true; }
    uint32_t ex = 0U;
    if (!br.read_bits(static_cast<int>(n), ex)) return false;
    out = (1U << n) + ex + 1U;
    return true;
}

bool read_brotli_prefix_code(BrotliBitReader& br, size_t alphabet_size, BrotliHuffTree& out_tree) {
    uint32_t hskip = 0U;
    if (!br.read_bits(2, hskip)) return false;
    std::vector<uint8_t> lens(alphabet_size, 0U);
    if (hskip == 1U) {
        int max_bits = 1;
        size_t s = alphabet_size - 1U;
        while (s > 1U) { s >>= 1U; ++max_bits; }
        uint32_t nsym_m1 = 0U;
        if (!br.read_bits(2, nsym_m1)) return false;
        std::array<uint16_t, 4> syms{};
        for (uint32_t i = 0U; i <= nsym_m1; ++i) {
            uint32_t sv = 0U;
            if (!br.read_bits(max_bits, sv) || sv >= alphabet_size) return false;
            syms[i] = static_cast<uint16_t>(sv);
        }
        if (nsym_m1 == 0U) {
            lens[syms[0]] = 1U;
        } else if (nsym_m1 == 1U) {
            lens[syms[0]] = 1U;
            lens[syms[1]] = 1U;
        } else if (nsym_m1 == 2U) {
            lens[syms[0]] = 1U;
            lens[syms[1]] = 2U;
            lens[syms[2]] = 2U;
        } else {
            uint32_t ts = 0U;
            if (!br.read_bits(1, ts)) return false;
            if (ts == 0U) {
                lens[syms[0]] = 2U; lens[syms[1]] = 2U;
                lens[syms[2]] = 2U; lens[syms[3]] = 2U;
            } else {
                lens[syms[0]] = 1U; lens[syms[1]] = 2U;
                lens[syms[2]] = 3U; lens[syms[3]] = 3U;
            }
        }
        return out_tree.build(lens);
    }

    constexpr std::array<uint8_t, 16> kClFixedLen = {2, 2, 2, 3, 2, 2, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4};
    (void)kClFixedLen;
    std::vector<uint8_t> cl_lens(18U, 0U);
    int cl_space = 32;
    size_t nz_cl = 0U;
    for (size_t i = hskip; i < 18U && cl_space > 0; ++i) {
        uint8_t val = 0U;
        uint32_t v2 = 0U;
        if (!br.read_bits(2, v2)) return false;
        if (v2 == 0U) val = 0U;
        else if (v2 == 1U) {
            val = 4U;
        } else if (v2 == 2U) {
            val = 3U;
        } else {
            uint32_t b1 = 0U;
            if (!br.read_bits(1, b1)) return false;
            if (b1 == 0U) val = 2U;
            else {
                uint32_t b2 = 0U;
                if (!br.read_bits(1, b2)) return false;
                val = (b2 == 0U) ? 1U : 5U;
            }
        }
        cl_lens[kBrotliClOrder[i]] = val;
        if (val != 0U) {
            cl_space -= (32 >> val);
            ++nz_cl;
        }
    }
    if (nz_cl == 0U || (cl_space != 0 && nz_cl > 1U)) return false;
    BrotliHuffTree cl_tree;
    if (!cl_tree.build(cl_lens)) return false;

    int space = 32768;
    size_t sym = 0U;
    uint8_t prev_code_len = 8U;
    uint32_t prev_rep = 0U;
    uint32_t prev_rep_sym = 0U;
    while (sym < alphabet_size && space > 0) {
        uint16_t code = 0U;
        if (!cl_tree.decode(br, code)) return false;
        if (code < 16U) {
            prev_rep = 0U;
            lens[sym++] = static_cast<uint8_t>(code);
            if (code != 0U) {
                prev_code_len = static_cast<uint8_t>(code);
                space -= (32768 >> code);
            }
        } else {
            const uint8_t rep_val = (code == 16U) ? prev_code_len : 0U;
            const int extra_bits = (code == 16U) ? 2 : 3;
            uint32_t ex = 0U;
            if (!br.read_bits(extra_bits, ex)) return false;
            const uint32_t base = (prev_rep > 0U && prev_rep_sym == code)
                                      ? ((prev_rep - 2U) << extra_bits)
                                      : 0U;
            const uint32_t total_rep = base + 3U + ex;
            const uint32_t delta = total_rep - ((prev_rep > 0U && prev_rep_sym == code) ? prev_rep : 0U);
            prev_rep = total_rep;
            prev_rep_sym = code;
            if (sym + delta > alphabet_size) return false;
            for (uint32_t k = 0U; k < delta; ++k) {
                lens[sym++] = rep_val;
                if (rep_val != 0U) space -= (32768 >> rep_val);
            }
        }
    }
    return space == 0 && out_tree.build(lens);
}

bool decode_brotli_iac(uint16_t iac_sym,
                       BrotliBitReader& br,
                       uint32_t& out_insert_len,
                       uint32_t& out_copy_len,
                       bool& out_dist_zero) noexcept {
    static constexpr std::array<uint16_t, 24> kInsBase = {
        0, 1, 2, 3, 4, 5, 6, 8, 10, 14, 18, 26, 34, 50, 66, 98,
        130, 194, 322, 578, 1090, 2114, 6210, 22594};
    static constexpr std::array<uint8_t, 24> kInsBits = {
        0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 12, 14, 24};
    static constexpr std::array<uint16_t, 24> kCopyBase = {
        2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 14, 18, 22, 30, 38, 54,
        70, 102, 134, 198, 326, 582, 1094, 2118};
    static constexpr std::array<uint8_t, 24> kCopyBits = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 24};
    static constexpr std::array<uint8_t, 11> kInsLut = {0, 0, 0, 0, 8, 8, 0, 16, 8, 16, 16};
    static constexpr std::array<uint8_t, 11> kCopyLut = {0, 8, 0, 8, 0, 8, 16, 0, 16, 8, 16};

    if (iac_sym >= 704U) return false;
    const uint16_t range = iac_sym >> 6U;
    out_dist_zero = (range < 2U);
    const size_t ic = kInsLut[range] + ((iac_sym >> 3U) & 7U);
    const size_t cc = kCopyLut[range] + (iac_sym & 7U);
    uint32_t ie = 0U, ce = 0U;
    if (!br.read_bits(kInsBits[ic], ie) || !br.read_bits(kCopyBits[cc], ce)) return false;
    out_insert_len = kInsBase[ic] + ie;
    out_copy_len = kCopyBase[cc] + ce;
    return true;
}

GravityStatus decompress_brotli(const uint8_t* src,
                                size_t len,
                                std::vector<uint8_t>& out) {
    out.clear();
    if (src == nullptr || len == 0U) return GRAVITY_ERR_SYNTAX;
    BrotliBitReader br{src, len, 0U, 0ULL, 0};

    /* RFC 7932 §9.1: WBITS window size encoding (10..24). */
    constexpr uint32_t kBrotliDefaultWbits = 16U;
    constexpr uint32_t kBrotliWindowBackwardReserve = 16U;
    uint32_t wbits = kBrotliDefaultWbits;
    uint32_t wb0 = 0U;
    if (!br.read_bits(1, wb0)) return GRAVITY_ERR_SYNTAX;
    if (wb0 != 0U) {
        uint32_t wb3 = 0U;
        if (!br.read_bits(3, wb3)) return GRAVITY_ERR_SYNTAX;
        if (wb3 != 0U) {
            wbits = 17U + wb3;
        } else {
            uint32_t wb3b = 0U;
            if (!br.read_bits(3, wb3b)) return GRAVITY_ERR_SYNTAX;
            if (wb3b == 0U) wbits = 17U;
            else if (wb3b >= 2U) wbits = 8U + wb3b;
            else return GRAVITY_ERR_SYNTAX;
        }
    }
    const size_t max_backward_cap =
        (static_cast<size_t>(1U) << wbits) - static_cast<size_t>(kBrotliWindowBackwardReserve);

    std::array<uint32_t, 4> dist_rb = {16U, 15U, 11U, 4U};
    size_t rb_idx = 0U;
    static constexpr std::array<int8_t, 16> kDistShortBase = {0, 1, 2, 3, -1, 1, -2, 2, -3, 3, -1, 1, -2, 2, -3, 3};

    uint32_t is_last = 0U;
    do {
        if (!br.read_bits(1, is_last)) return GRAVITY_ERR_SYNTAX;
        if (is_last != 0U) {
            uint32_t is_empty = 0U;
            if (!br.read_bits(1, is_empty)) return GRAVITY_ERR_SYNTAX;
            if (is_empty != 0U) break;
        }
        uint32_t mnib_m4 = 0U;
        if (!br.read_bits(2, mnib_m4)) return GRAVITY_ERR_SYNTAX;
        if (mnib_m4 == 3U) {
            uint32_t r0 = 0U, sk = 0U;
            if (!br.read_bits(1, r0) || r0 != 0U || !br.read_bits(2, sk)) return GRAVITY_ERR_SYNTAX;
            if (sk == 0U) continue;
            uint32_t skip_m1 = 0U;
            if (!br.read_bits(static_cast<int>(sk * 8U), skip_m1) || !br.align_to_byte()) {
                return GRAVITY_ERR_SYNTAX;
            }
            const size_t nskip = static_cast<size_t>(skip_m1) + 1U;
            if (br.byte_pos + nskip > br.len) return GRAVITY_ERR_SYNTAX;
            br.byte_pos += nskip;
            continue;
        }
        const int nibs = 4 + static_cast<int>(mnib_m4);
        uint32_t mlen_m1 = 0U;
        if (!br.read_bits(nibs * 4, mlen_m1)) return GRAVITY_ERR_SYNTAX;
        const size_t meta_len = static_cast<size_t>(mlen_m1) + 1U;
        if (out.size() + meta_len > static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)) {
            return GRAVITY_ERR_BUDGET_EXCEEDED;
        }

        if (is_last == 0U) {
            uint32_t is_uncomp = 0U;
            if (!br.read_bits(1, is_uncomp)) return GRAVITY_ERR_SYNTAX;
            if (is_uncomp != 0U) {
                if (!br.align_to_byte() || br.byte_pos + meta_len > br.len) {
                    return GRAVITY_ERR_SYNTAX;
                }
                out.insert(out.end(), br.data + br.byte_pos, br.data + br.byte_pos + meta_len);
                br.byte_pos += meta_len;
                continue;
            }
        }

        std::array<uint32_t, 3> n_bltypes{};
        std::array<BrotliHuffTree, 3> bt_trees{};
        std::array<BrotliHuffTree, 3> bc_trees{};
        std::array<uint32_t, 3> bcounts{1U << 24U, 1U << 24U, 1U << 24U};
        std::array<uint32_t, 3> cur_btype{0U, 0U, 0U};
        std::array<uint32_t, 3> prev_btype{1U, 1U, 1U};

        auto read_blk_count = [&](const BrotliHuffTree& tree, uint32_t& cnt_out) -> bool {
            uint16_t sym = 0U;
            if (!tree.decode(br, sym) || sym >= 26U) return false;
            static constexpr std::array<uint32_t, 26> kBlkBase = {
                1, 5, 9, 13, 17, 25, 33, 41, 49, 65, 81, 97, 113,
                145, 177, 209, 241, 305, 369, 497, 753, 1265, 2289, 4337, 8433, 16625};
            static constexpr std::array<uint8_t, 26> kBlkBits = {
                2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 7, 8, 9, 10, 11, 12, 13, 24};
            uint32_t ex = 0U;
            if (!br.read_bits(kBlkBits[sym], ex)) return false;
            cnt_out = kBlkBase[sym] + ex;
            return true;
        };

        for (size_t k = 0U; k < 3U; ++k) {
            if (!read_brotli_var_u32(br, n_bltypes[k])) return GRAVITY_ERR_SYNTAX;
            if (n_bltypes[k] >= 2U) {
                if (!read_brotli_prefix_code(br, n_bltypes[k] + 2U, bt_trees[k]) ||
                    !read_brotli_prefix_code(br, 26U, bc_trees[k]) ||
                    !read_blk_count(bc_trees[k], bcounts[k])) {
                    return GRAVITY_ERR_SYNTAX;
                }
            }
        }

        uint32_t npostfix = 0U, ndirect_sh = 0U;
        if (!br.read_bits(2, npostfix) || !br.read_bits(4, ndirect_sh)) return GRAVITY_ERR_SYNTAX;
        const uint32_t ndirect = ndirect_sh << npostfix;

        std::vector<uint8_t> ctx_modes(n_bltypes[0], 0U);
        for (uint32_t i = 0U; i < n_bltypes[0]; ++i) {
            uint32_t m = 0U;
            if (!br.read_bits(2, m)) return GRAVITY_ERR_SYNTAX;
            ctx_modes[i] = static_cast<uint8_t>(m);
        }

        auto read_ctx_map = [&](size_t map_len, std::vector<uint8_t>& out_map, uint32_t& out_ntrees) -> bool {
            if (!read_brotli_var_u32(br, out_ntrees)) return false;
            if (out_ntrees < 2U) {
                out_map.assign(map_len, 0U);
                return true;
            }
            uint32_t use_rle = 0U, max_rle = 0U;
            if (!br.read_bits(1, use_rle)) return false;
            if (use_rle != 0U) {
                if (!br.read_bits(4, max_rle)) return false;
                ++max_rle;
            }
            BrotliHuffTree cmap_tree;
            if (!read_brotli_prefix_code(br, out_ntrees + max_rle, cmap_tree)) return false;
            out_map.assign(map_len, 0U);
            size_t idx = 0U;
            while (idx < map_len) {
                uint16_t sym = 0U;
                if (!cmap_tree.decode(br, sym)) return false;
                if (sym == 0U) {
                    out_map[idx++] = 0U;
                } else if (sym <= max_rle) {
                    const uint32_t zeros = (1U << sym) + 0U;
                    uint32_t ex = 0U;
                    if (!br.read_bits(static_cast<int>(sym), ex)) return false;
                    const size_t run = zeros + ex;
                    if (idx + run > map_len) return false;
                    idx += run;
                } else {
                    out_map[idx++] = static_cast<uint8_t>(sym - max_rle);
                }
            }
            uint32_t mtf = 0U;
            if (!br.read_bits(1, mtf)) return false;
            if (mtf != 0U) {
                std::array<uint8_t, 256> mtfa{};
                for (size_t i = 0U; i < 256U; ++i) mtfa[i] = static_cast<uint8_t>(i);
                for (size_t i = 0U; i < map_len; ++i) {
                    const uint8_t idx_v = out_map[i];
                    const uint8_t val = mtfa[idx_v];
                    for (size_t j = idx_v; j > 0U; --j) mtfa[j] = mtfa[j - 1U];
                    mtfa[0] = val;
                    out_map[i] = val;
                }
            }
            return true;
        };

        std::vector<uint8_t> lit_cmap, dist_cmap;
        uint32_t num_lit_trees = 0U, num_dist_trees = 0U;
        if (!read_ctx_map(static_cast<size_t>(n_bltypes[0]) * 64U, lit_cmap, num_lit_trees) ||
            !read_ctx_map(static_cast<size_t>(n_bltypes[2]) * 4U, dist_cmap, num_dist_trees)) {
            return GRAVITY_ERR_SYNTAX;
        }

        std::vector<BrotliHuffTree> lit_trees(num_lit_trees);
        std::vector<BrotliHuffTree> iac_trees(n_bltypes[1]);
        std::vector<BrotliHuffTree> dist_trees(num_dist_trees);
        for (uint32_t i = 0U; i < num_lit_trees; ++i) {
            if (!read_brotli_prefix_code(br, 256U, lit_trees[i])) return GRAVITY_ERR_SYNTAX;
        }
        for (uint32_t i = 0U; i < n_bltypes[1]; ++i) {
            if (!read_brotli_prefix_code(br, 704U, iac_trees[i])) return GRAVITY_ERR_SYNTAX;
        }
        const size_t dist_alpha = 16U + ndirect + (48U << npostfix);
        for (uint32_t i = 0U; i < num_dist_trees; ++i) {
            if (!read_brotli_prefix_code(br, dist_alpha, dist_trees[i])) return GRAVITY_ERR_SYNTAX;
        }

        auto step_btype = [&](size_t k) -> bool {
            if (bcounts[k] == 0U && n_bltypes[k] >= 2U) {
                uint16_t bsym = 0U;
                if (!bt_trees[k].decode(br, bsym)) return false;
                uint32_t next_bt = 0U;
                if (bsym == 0U) next_bt = prev_btype[k];
                else if (bsym == 1U) next_bt = (cur_btype[k] + 1U) % n_bltypes[k];
                else next_bt = static_cast<uint32_t>(bsym - 2U);
                prev_btype[k] = cur_btype[k];
                cur_btype[k] = next_bt;
                if (!read_blk_count(bc_trees[k], bcounts[k])) return false;
            }
            return true;
        };

        size_t meta_done = 0U;
        while (meta_done < meta_len) {
            if (!step_btype(1U)) return GRAVITY_ERR_SYNTAX;
            --bcounts[1U];
            uint16_t iac_sym = 0U;
            if (!iac_trees[cur_btype[1U]].decode(br, iac_sym)) return GRAVITY_ERR_SYNTAX;
            uint32_t ins_len = 0U, copy_len = 0U;
            bool dist_zero = false;
            if (!decode_brotli_iac(iac_sym, br, ins_len, copy_len, dist_zero)) {
                return GRAVITY_ERR_SYNTAX;
            }
            if (meta_done + ins_len > meta_len) return GRAVITY_ERR_SYNTAX;
            for (uint32_t li = 0U; li < ins_len; ++li) {
                if (!step_btype(0U)) return GRAVITY_ERR_SYNTAX;
                --bcounts[0U];
                const uint8_t p1 = out.empty() ? 0U : out.back();
                const uint8_t p2 = (out.size() < 2U) ? 0U : out[out.size() - 2U];
                const uint8_t cmode = ctx_modes[cur_btype[0U]];
                /* RFC 7932 §7.1: literal context lookup for LSB6 (0), MSB6 (1), UTF8 (2), SIGNED (3). */
                static constexpr std::array<uint8_t, 256> kUtf8Lut0 = {
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 4, 0, 0, 4, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    8, 12, 16, 12, 12, 20, 12, 16, 24, 28, 12, 12, 32, 12, 36, 12,
                    44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 32, 32, 24, 40, 28, 12,
                    12, 48, 52, 52, 52, 48, 52, 52, 52, 48, 52, 52, 52, 52, 52, 48,
                    52, 52, 52, 52, 52, 48, 52, 52, 52, 52, 52, 24, 12, 28, 12, 12,
                    12, 56, 60, 60, 60, 56, 60, 60, 60, 56, 60, 60, 60, 60, 60, 56,
                    60, 60, 60, 60, 60, 56, 60, 60, 60, 60, 60, 24, 12, 28, 12, 0,
                    0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1,
                    0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1,
                    0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1,
                    0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1,
                    2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3,
                    2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3,
                    2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3,
                    2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3
                };
                static constexpr std::array<uint8_t, 256> kUtf8Lut1 = {
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1,
                    1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
                    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1,
                    1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
                    3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
                    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2
                };
                auto signed_bucket = [](uint8_t b) noexcept -> uint8_t {
                    if (b == 0U) return 0U;
                    if (b <= 15U) return 1U;
                    if (b <= 63U) return 2U;
                    if (b <= 127U) return 3U;
                    if (b <= 191U) return 4U;
                    if (b <= 239U) return 5U;
                    if (b <= 254U) return 6U;
                    return 7U;
                };
                size_t ctx_id = 0U;
                if (cmode == 0U) ctx_id = static_cast<size_t>(p1 & 0x3FU);
                else if (cmode == 1U) ctx_id = static_cast<size_t>((p1 >> 2U) & 0x3FU);
                else if (cmode == 2U) ctx_id = static_cast<size_t>(kUtf8Lut0[p1] | kUtf8Lut1[p2]);
                else ctx_id = static_cast<size_t>((signed_bucket(p1) << 3U) | signed_bucket(p2));
                const uint8_t tid = lit_cmap[static_cast<size_t>(cur_btype[0U]) * 64U + ctx_id];
                uint16_t ch = 0U;
                if (tid >= lit_trees.size() || !lit_trees[tid].decode(br, ch)) {
                    return GRAVITY_ERR_SYNTAX;
                }
                out.push_back(static_cast<uint8_t>(ch));
                ++meta_done;
            }
            if (meta_done >= meta_len) break;

            const size_t max_backward = std::min(out.size(), max_backward_cap);
            uint32_t distance = 0U;
            if (dist_zero) {
                distance = dist_rb[(rb_idx + 3U) & 3U];
            } else {
                if (!step_btype(2U)) return GRAVITY_ERR_SYNTAX;
                --bcounts[2U];
                const size_t dctx = (copy_len <= 4U) ? (copy_len - 2U) : 3U;
                const uint8_t dtid = dist_cmap[static_cast<size_t>(cur_btype[2U]) * 4U + dctx];
                uint16_t dsym = 0U;
                if (dtid >= dist_trees.size() || !dist_trees[dtid].decode(br, dsym)) {
                    return GRAVITY_ERR_SYNTAX;
                }
                bool push_rb = true;
                if (dsym < 16U) {
                    if (dsym < 4U) {
                        distance = dist_rb[(rb_idx + 3U - dsym) & 3U];
                        /* RFC 7932 §4: distance code 0 does not update the ring buffer; 1..3 do. */
                        push_rb = (dsym > 0U);
                    } else {
                        const int base_off = (dsym < 10U) ? 0 : 1;
                        const int delta = kDistShortBase[dsym];
                        const int d_signed =
                            static_cast<int>(dist_rb[(rb_idx + 3U - base_off) & 3U]) + delta;
                        if (d_signed <= 0) return GRAVITY_ERR_SYNTAX;
                        distance = static_cast<uint32_t>(d_signed);
                    }
                } else if (dsym < 16U + ndirect) {
                    distance = (dsym - 15U);
                } else {
                    const uint32_t drem = dsym - 16U - ndirect;
                    const uint32_t hcode = drem >> npostfix;
                    const uint32_t lcode = drem & ((1U << npostfix) - 1U);
                    const uint32_t nbits = 1U + (hcode >> 1U);
                    const uint32_t offset = ((2U + (hcode & 1U)) << nbits) - 4U;
                    uint32_t ex = 0U;
                    if (!br.read_bits(static_cast<int>(nbits), ex)) return GRAVITY_ERR_SYNTAX;
                    distance = ((offset + ex) << npostfix) + lcode + ndirect + 1U;
                }
                /* RFC 7932 §4: static dictionary references (distance > max_backward) do not update dist_rb. */
                if (push_rb && distance <= max_backward) {
                    dist_rb[rb_idx & 3U] = distance;
                    ++rb_idx;
                }
            }
            if (distance == 0U) return GRAVITY_ERR_SYNTAX;
            if (distance > max_backward) {
                /* RFC 7932 §8: static dictionary word + Appendix B transform. */
                const uint32_t dict_idx = static_cast<uint32_t>(distance - max_backward - 1U);
                size_t dict_written = 0U;
                if (!brotli_apply_static_dict_word(copy_len, dict_idx, meta_len - meta_done,
                                                   out, dict_written)) {
                    return GRAVITY_ERR_SYNTAX;
                }
                meta_done += dict_written;
            } else {
                if (meta_done + copy_len > meta_len) return GRAVITY_ERR_SYNTAX;
                for (uint32_t ci = 0U; ci < copy_len; ++ci) {
                    out.push_back(out[out.size() - distance]);
                    ++meta_done;
                }
            }
        }
    } while (is_last == 0U);
    return GRAVITY_OK;
}

bool read_u128(const uint8_t* p, size_t len, size_t& pos, uint32_t& out) noexcept {
    out = 0U;
    for (int i = 0; i < 5; ++i) {
        if (pos >= len) return false;
        const uint8_t b = p[pos++];
        if (i == 0 && b == 0x80U) return false;
        out = (out << 7U) | (b & 0x7FU);
        if ((b & 0x80U) == 0U) return true;
    }
    return false;
}

bool read_255u16(const uint8_t* p, size_t len, size_t& pos, uint16_t& out) noexcept {
    if (pos >= len) return false;
    const uint8_t c = p[pos++];
    if (c == 253U) {
        if (pos + 2U > len) return false;
        out = r_be16(p + pos);
        pos += 2U;
        return true;
    }
    if (c == 254U) {
        if (pos >= len) return false;
        out = static_cast<uint16_t>(p[pos++] + 253U * 2U);
        return true;
    }
    if (c == 255U) {
        if (pos >= len) return false;
        out = static_cast<uint16_t>(p[pos++] + 253U);
        return true;
    }
    out = c;
    return true;
}

constexpr std::array<const char*, 63> kWoff2KnownTags = {
    "cmap", "head", "hhea", "hmtx", "maxp", "name", "OS/2", "post",
    "cvt ", "fpgm", "glyf", "loca", "prep", "CFF ", "VORG", "EBDT",
    "EBLC", "gasp", "hdmx", "kern", "LTSH", "PCLT", "VDMX", "vhea",
    "vmtx", "BASE", "GDEF", "GPOS", "GSUB", "EBSC", "JSTF", "MATH",
    "CBDT", "CBLC", "COLR", "CPAL", "SVG ", "sbix", "acnt", "avar",
    "bdat", "bloc", "bsln", "cvar", "fdsc", "feat", "fmtx", "fvar",
    "gvar", "hsty", "just", "lcar", "mort", "morx", "opbd", "prop",
    "trak", "Zapf", "Silf", "Glat", "Gloc", "Feat", "Sill"};

GravityStatus reconstruct_woff2_glyf_hmtx(const std::vector<uint8_t>& glyf_in,
                                          std::vector<uint8_t>& glyf_out,
                                          std::vector<uint8_t>& loca_out,
                                          int16_t& index_format,
                                          std::vector<int16_t>& out_xmin) {
    if (glyf_in.size() < 36U) return GRAVITY_ERR_SYNTAX;
    const uint16_t nglyphs = r_be16(glyf_in.data() + 4U);
    index_format = r_bes16(glyf_in.data() + 6U);
    std::array<uint32_t, 7> ss_sizes{};
    for (size_t i = 0U; i < 7U; ++i) ss_sizes[i] = r_be32(glyf_in.data() + 8U + i * 4U);

    size_t off = 36U;
    std::array<const uint8_t*, 7> ss_ptrs{};
    for (size_t i = 0U; i < 7U; ++i) {
        if (off + ss_sizes[i] > glyf_in.size()) return GRAVITY_ERR_SYNTAX;
        ss_ptrs[i] = glyf_in.data() + off;
        off += ss_sizes[i];
    }

    size_t nc_pos = 0U, np_pos = 0U, fl_pos = 0U, gl_pos = 0U, comp_pos = 0U, inst_pos = 0U;
    const size_t bm_bytes = ((static_cast<size_t>(nglyphs) + 31U) >> 5U) * 4U;
    if (ss_sizes[5] < bm_bytes) return GRAVITY_ERR_SYNTAX;
    size_t bx_pos = bm_bytes;

    glyf_out.clear();
    out_xmin.assign(nglyphs, 0);
    std::vector<uint32_t> glyph_offs(static_cast<size_t>(nglyphs) + 1U, 0U);

    for (uint16_t g = 0U; g < nglyphs; ++g) {
        glyph_offs[g] = static_cast<uint32_t>(glyf_out.size());
        if (nc_pos + 2U > ss_sizes[0]) return GRAVITY_ERR_SYNTAX;
        const int16_t nc = r_bes16(ss_ptrs[0] + nc_pos);
        nc_pos += 2U;
        if (nc == 0) continue;

        const bool has_bbox =
            ((ss_ptrs[5][g >> 3U] >> (7U - (g & 7U))) & 1U) != 0U;
        if (nc < 0) {
            /* W3C WOFF2 §5.1: reconstruct composite glyph from compositeStream (ss_ptrs[4]) + bboxStream. */
            if (!has_bbox || bx_pos + 8U > ss_sizes[5]) return GRAVITY_ERR_SYNTAX;
            const int16_t minx = r_bes16(ss_ptrs[5] + bx_pos);
            const int16_t miny = r_bes16(ss_ptrs[5] + bx_pos + 2U);
            const int16_t maxx = r_bes16(ss_ptrs[5] + bx_pos + 4U);
            const int16_t maxy = r_bes16(ss_ptrs[5] + bx_pos + 6U);
            bx_pos += 8U;
            out_xmin[g] = minx;

            constexpr uint16_t kCompArgWords = 0x0001U;
            constexpr uint16_t kCompScale = 0x0008U;
            constexpr uint16_t kCompMore = 0x0020U;
            constexpr uint16_t kCompXyScale = 0x0040U;
            constexpr uint16_t kComp2x2 = 0x0080U;
            constexpr uint16_t kCompWeHaveInstr = 0x0100U;

            const size_t comp_start = comp_pos;
            bool has_instr = false;
            bool more = true;
            while (more) {
                if (comp_pos + 4U > ss_sizes[4]) return GRAVITY_ERR_SYNTAX;
                const uint16_t cflags = r_be16(ss_ptrs[4] + comp_pos);
                comp_pos += 4U; /* flags + glyphIndex */
                const size_t arg_bytes = ((cflags & kCompArgWords) != 0U) ? 4U : 2U;
                size_t xform_bytes = 0U;
                if ((cflags & kCompScale) != 0U) xform_bytes = 2U;
                else if ((cflags & kCompXyScale) != 0U) xform_bytes = 4U;
                else if ((cflags & kComp2x2) != 0U) xform_bytes = 8U;
                if (comp_pos + arg_bytes + xform_bytes > ss_sizes[4]) return GRAVITY_ERR_SYNTAX;
                comp_pos += arg_bytes + xform_bytes;
                if ((cflags & kCompWeHaveInstr) != 0U) has_instr = true;
                more = ((cflags & kCompMore) != 0U);
            }
            if (has_instr) {
                uint16_t inst_len = 0U;
                if (!read_255u16(ss_ptrs[3], ss_sizes[3], gl_pos, inst_len)) return GRAVITY_ERR_SYNTAX;
                if (inst_pos + inst_len <= ss_sizes[6]) inst_pos += inst_len;
            }
            const size_t comp_bytes = comp_pos - comp_start;
            const size_t gstart = glyf_out.size();
            glyf_out.resize(gstart + 10U + comp_bytes + (has_instr ? 2U : 0U), 0U);
            w_be16(&glyf_out[gstart], static_cast<uint16_t>(nc));
            w_be16(&glyf_out[gstart + 2U], static_cast<uint16_t>(minx));
            w_be16(&glyf_out[gstart + 4U], static_cast<uint16_t>(miny));
            w_be16(&glyf_out[gstart + 6U], static_cast<uint16_t>(maxx));
            w_be16(&glyf_out[gstart + 8U], static_cast<uint16_t>(maxy));
            std::memcpy(&glyf_out[gstart + 10U], ss_ptrs[4] + comp_start, comp_bytes);
            if (has_instr) {
                w_be16(&glyf_out[gstart + 10U + comp_bytes], 0U);
            }
            while ((glyf_out.size() & 3U) != 0U) glyf_out.push_back(0U);
            continue;
        }
        if (nc > 0) {
            std::vector<uint16_t> end_pts(static_cast<size_t>(nc), 0U);
            uint32_t total_pts = 0U;
            for (int16_t c = 0; c < nc; ++c) {
                uint16_t pcnt = 0U;
                if (!read_255u16(ss_ptrs[1], ss_sizes[1], np_pos, pcnt)) return GRAVITY_ERR_SYNTAX;
                total_pts += pcnt;
                end_pts[static_cast<size_t>(c)] = static_cast<uint16_t>(total_pts - 1U);
            }
            if (fl_pos + total_pts > ss_sizes[2]) return GRAVITY_ERR_SYNTAX;

            std::vector<uint8_t> sf_flags(total_pts, 0U);
            std::vector<int16_t> xs(total_pts, 0);
            std::vector<int16_t> ys(total_pts, 0);
            int32_t cur_x = 0, cur_y = 0;
            int16_t minx = 32767, miny = 32767, maxx = -32768, maxy = -32768;

            for (uint32_t pi = 0U; pi < total_pts; ++pi) {
                const uint8_t f = ss_ptrs[2][fl_pos++];
                const uint8_t on_curve = ((f & 0x80U) == 0U) ? 1U : 0U;
                const uint8_t sub = f & 0x7FU;
                int32_t dx = 0, dy = 0;

                if (sub < 10U) {
                    if (gl_pos >= ss_sizes[3]) return GRAVITY_ERR_SYNTAX;
                    const int b = ss_ptrs[3][gl_pos++];
                    const int s = (sub & 1U) != 0U ? 1 : -1;
                    dy = s * (static_cast<int>(sub >> 1U) * 256 + b);
                } else if (sub < 20U) {
                    if (gl_pos >= ss_sizes[3]) return GRAVITY_ERR_SYNTAX;
                    const int b = ss_ptrs[3][gl_pos++];
                    const int s = (sub & 1U) != 0U ? 1 : -1;
                    dx = s * (static_cast<int>((sub - 10U) >> 1U) * 256 + b);
                } else if (sub < 84U) {
                    /* W3C WOFF2 §5.2 Table 1 (sub 20..83): 1 byte, 4-bit dx + 4-bit dy. */
                    if (gl_pos >= ss_sizes[3]) return GRAVITY_ERR_SYNTAX;
                    const uint8_t b = ss_ptrs[3][gl_pos++];
                    const uint8_t k = sub - 20U;
                    const int sx = (k & 1U) != 0U ? 1 : -1;
                    const int sy = ((k >> 1U) & 1U) != 0U ? 1 : -1;
                    dx = sx * (static_cast<int>(k >> 4U) * 16 + (b >> 4U) + 1);
                    dy = sy * (static_cast<int>((k >> 2U) & 3U) * 16 + (b & 0x0FU) + 1);
                } else if (sub < 120U) {
                    /* W3C WOFF2 §5.2 Table 1 (sub 84..119): 2 bytes, 3x3 high bands. */
                    if (gl_pos + 2U > ss_sizes[3]) return GRAVITY_ERR_SYNTAX;
                    const uint8_t k = sub - 84U;
                    const int sx = (k & 1U) != 0U ? 1 : -1;
                    const int sy = ((k >> 1U) & 1U) != 0U ? 1 : -1;
                    dx = sx * (static_cast<int>(k / 12U) * 256 + ss_ptrs[3][gl_pos++] + 1);
                    dy = sy * (static_cast<int>((k / 4U) % 3U) * 256 + ss_ptrs[3][gl_pos++] + 1);
                } else if (sub < 124U) {
                    /* W3C WOFF2 §5.2 Table 1 (sub 120..123): 3 bytes, 12-bit dx + 12-bit dy. */
                    if (gl_pos + 3U > ss_sizes[3]) return GRAVITY_ERR_SYNTAX;
                    const uint8_t k = sub - 120U;
                    const int sx = (k & 1U) != 0U ? 1 : -1;
                    const int sy = ((k >> 1U) & 1U) != 0U ? 1 : -1;
                    const uint8_t b0 = ss_ptrs[3][gl_pos++];
                    const uint8_t b1 = ss_ptrs[3][gl_pos++];
                    const uint8_t b2 = ss_ptrs[3][gl_pos++];
                    const uint32_t rx = (static_cast<uint32_t>(b0) << 4U) | (b1 >> 4U);
                    const uint32_t ry = (static_cast<uint32_t>(b1 & 0x0FU) << 8U) | b2;
                    dx = sx * static_cast<int>(rx);
                    dy = sy * static_cast<int>(ry);
                } else {
                    /* W3C WOFF2 §5.2 Table 1 (sub 124..127): 4 bytes, 16-bit dx + 16-bit dy. */
                    if (gl_pos + 4U > ss_sizes[3]) return GRAVITY_ERR_SYNTAX;
                    const uint8_t k = sub - 124U;
                    const int sx = (k & 1U) != 0U ? 1 : -1;
                    const int sy = ((k >> 1U) & 1U) != 0U ? 1 : -1;
                    const uint32_t rx = r_be16(ss_ptrs[3] + gl_pos);
                    const uint32_t ry = r_be16(ss_ptrs[3] + gl_pos + 2U);
                    gl_pos += 4U;
                    dx = sx * static_cast<int>(rx);
                    dy = sy * static_cast<int>(ry);
                }
                cur_x += dx;
                cur_y += dy;
                xs[pi] = static_cast<int16_t>(dx);
                ys[pi] = static_cast<int16_t>(dy);
                sf_flags[pi] = on_curve;
                minx = std::min(minx, static_cast<int16_t>(cur_x));
                maxx = std::max(maxx, static_cast<int16_t>(cur_x));
                miny = std::min(miny, static_cast<int16_t>(cur_y));
                maxy = std::max(maxy, static_cast<int16_t>(cur_y));
            }
            if (has_bbox && bx_pos + 8U <= ss_sizes[5]) {
                minx = r_bes16(ss_ptrs[5] + bx_pos);
                miny = r_bes16(ss_ptrs[5] + bx_pos + 2U);
                maxx = r_bes16(ss_ptrs[5] + bx_pos + 4U);
                maxy = r_bes16(ss_ptrs[5] + bx_pos + 6U);
                bx_pos += 8U;
            }
            out_xmin[g] = minx;
            uint16_t inst_len = 0U;
            (void)read_255u16(ss_ptrs[3], ss_sizes[3], gl_pos, inst_len);
            if (inst_pos + inst_len <= ss_sizes[6]) inst_pos += inst_len;

            const size_t gstart = glyf_out.size();
            glyf_out.resize(gstart + 10U + static_cast<size_t>(nc) * 2U + 2U + total_pts * 5U, 0U);
            w_be16(&glyf_out[gstart], static_cast<uint16_t>(nc));
            w_be16(&glyf_out[gstart + 2U], static_cast<uint16_t>(minx));
            w_be16(&glyf_out[gstart + 4U], static_cast<uint16_t>(miny));
            w_be16(&glyf_out[gstart + 6U], static_cast<uint16_t>(maxx));
            w_be16(&glyf_out[gstart + 8U], static_cast<uint16_t>(maxy));
            size_t wo = gstart + 10U;
            for (int16_t c = 0; c < nc; ++c) { w_be16(&glyf_out[wo], end_pts[c]); wo += 2U; }
            w_be16(&glyf_out[wo], 0U);
            wo += 2U;
            for (uint32_t pi = 0U; pi < total_pts; ++pi) glyf_out[wo++] = sf_flags[pi];
            for (uint32_t pi = 0U; pi < total_pts; ++pi) { w_be16(&glyf_out[wo], static_cast<uint16_t>(xs[pi])); wo += 2U; }
            for (uint32_t pi = 0U; pi < total_pts; ++pi) { w_be16(&glyf_out[wo], static_cast<uint16_t>(ys[pi])); wo += 2U; }
            while ((wo & 3U) != 0U) ++wo;
            glyf_out.resize(wo);
        }
    }
    glyph_offs[nglyphs] = static_cast<uint32_t>(glyf_out.size());
    constexpr size_t kWoff2ShortLocaMaxBytes = 131070U;
    if (index_format == 0 && glyf_out.size() > kWoff2ShortLocaMaxBytes) {
        index_format = 1;
    }
    loca_out.resize((static_cast<size_t>(nglyphs) + 1U) * (index_format == 0 ? 2U : 4U));
    for (uint16_t g = 0U; g <= nglyphs; ++g) {
        if (index_format == 0) w_be16(&loca_out[g * 2U], static_cast<uint16_t>(glyph_offs[g] >> 1U));
        else w_be32(&loca_out[g * 4U], glyph_offs[g]);
    }
    return GRAVITY_OK;
}

GravityStatus unpack_woff2(const uint8_t* data, size_t len, std::vector<uint8_t>& out_sfnt) {
    if (len < 48U) return GRAVITY_ERR_SYNTAX;
    const uint32_t flavor = r_be32(data + 4U);
    const uint16_t num_tables = r_be16(data + 12U);
    const uint32_t total_comp_size = r_be32(data + 20U);
    if (num_tables == 0U || num_tables > static_cast<uint16_t>(GRAVITY_WOFF2_MAX_TABLES)) {
        return GRAVITY_ERR_SYNTAX;
    }

    struct W2Dir {
        uint8_t tag[4]{};
        uint32_t orig_len = 0U;
        uint32_t tx_len = 0U;
        bool transformed = false;
    };
    std::vector<W2Dir> dirs(num_tables);
    size_t pos = 48U;
    for (uint16_t i = 0U; i < num_tables; ++i) {
        if (pos >= len) return GRAVITY_ERR_SYNTAX;
        const uint8_t f = data[pos++];
        const uint8_t tag_idx = f & 0x3FU;
        const uint8_t tx_ver = (f >> 6U) & 0x03U;
        if (tag_idx < 63U) {
            std::memcpy(dirs[i].tag, kWoff2KnownTags[tag_idx], 4U);
        } else {
            if (pos + 4U > len) return GRAVITY_ERR_SYNTAX;
            std::memcpy(dirs[i].tag, data + pos, 4U);
            pos += 4U;
        }
        if (!read_u128(data, len, pos, dirs[i].orig_len)) return GRAVITY_ERR_SYNTAX;
        const bool is_glyf_loca =
            (std::memcmp(dirs[i].tag, "glyf", 4U) == 0 || std::memcmp(dirs[i].tag, "loca", 4U) == 0);
        const bool is_tx = is_glyf_loca ? (tx_ver == 0U) : (tx_ver != 0U);
        dirs[i].transformed = is_tx;
        dirs[i].tx_len = dirs[i].orig_len;
        if (is_tx && !read_u128(data, len, pos, dirs[i].tx_len)) return GRAVITY_ERR_SYNTAX;
    }
    if (pos + total_comp_size > len) return GRAVITY_ERR_SYNTAX;

    std::vector<uint8_t> decomp;
    const GravityStatus bst = decompress_brotli(data + pos, total_comp_size, decomp);
    if (bst != GRAVITY_OK) return bst;

    std::vector<SfntTableInput> out_tables;
    std::vector<int16_t> glyph_xmins;
    size_t doff = 0U;
    int glyf_idx = -1, loca_idx = -1, hmtx_idx = -1, hhea_idx = -1, maxp_idx = -1, head_idx = -1;
    std::vector<uint8_t> raw_hmtx;

    for (uint16_t i = 0U; i < num_tables; ++i) {
        if (doff + dirs[i].tx_len > decomp.size()) return GRAVITY_ERR_SYNTAX;
        SfntTableInput t;
        std::memcpy(t.tag, dirs[i].tag, 4U);
        t.data.assign(decomp.data() + doff, decomp.data() + doff + dirs[i].tx_len);
        doff += dirs[i].tx_len;
        if (std::memcmp(t.tag, "glyf", 4U) == 0) glyf_idx = static_cast<int>(out_tables.size());
        else if (std::memcmp(t.tag, "loca", 4U) == 0) loca_idx = static_cast<int>(out_tables.size());
        else if (std::memcmp(t.tag, "hmtx", 4U) == 0 && dirs[i].transformed) hmtx_idx = static_cast<int>(out_tables.size());
        else if (std::memcmp(t.tag, "hhea", 4U) == 0) hhea_idx = static_cast<int>(out_tables.size());
        else if (std::memcmp(t.tag, "maxp", 4U) == 0) maxp_idx = static_cast<int>(out_tables.size());
        else if (std::memcmp(t.tag, "head", 4U) == 0) head_idx = static_cast<int>(out_tables.size());
        out_tables.push_back(std::move(t));
    }

    if (glyf_idx >= 0 && loca_idx >= 0 && dirs[glyf_idx].transformed) {
        std::vector<uint8_t> g_rec, l_rec;
        int16_t idx_fmt = 0;
        const GravityStatus gst = reconstruct_woff2_glyf_hmtx(
            out_tables[glyf_idx].data, g_rec, l_rec, idx_fmt, glyph_xmins);
        if (gst != GRAVITY_OK) return gst;
        out_tables[glyf_idx].data = std::move(g_rec);
        out_tables[loca_idx].data = std::move(l_rec);
        constexpr size_t kHeadIndexToLocFormatOffset = 50U;
        if (head_idx >= 0 && out_tables[head_idx].data.size() >= kHeadIndexToLocFormatOffset + 2U) {
            w_be16(&out_tables[head_idx].data[kHeadIndexToLocFormatOffset],
                   static_cast<uint16_t>(idx_fmt));
        }
    }
    if (hmtx_idx >= 0 && hhea_idx >= 0 && maxp_idx >= 0 &&
        out_tables[hhea_idx].data.size() >= 36U && out_tables[maxp_idx].data.size() >= 6U) {
        const uint16_t nhm = r_be16(&out_tables[hhea_idx].data[34U]);
        const uint16_t ng = r_be16(&out_tables[maxp_idx].data[4U]);
        const std::vector<uint8_t>& hm_in = out_tables[hmtx_idx].data;
        if (!hm_in.empty()) {
            const uint8_t flags = hm_in[0];
            size_t hp = 1U;
            std::vector<uint16_t> advs(nhm, 0U);
            for (uint16_t i = 0U; i < nhm && hp + 2U <= hm_in.size(); ++i, hp += 2U) {
                advs[i] = r_be16(&hm_in[hp]);
            }
            std::vector<uint8_t> hm_out(static_cast<size_t>(nhm) * 4U + (ng > nhm ? (ng - nhm) * 2U : 0U), 0U);
            for (uint16_t i = 0U; i < ng; ++i) {
                int16_t lsb = (i < glyph_xmins.size()) ? glyph_xmins[i] : 0;
                if ((i < nhm && (flags & 1U) == 0U && hp + 2U <= hm_in.size()) ||
                    (i >= nhm && (flags & 2U) == 0U && hp + 2U <= hm_in.size())) {
                    lsb = r_bes16(&hm_in[hp]);
                    hp += 2U;
                }
                if (i < nhm) {
                    w_be16(&hm_out[i * 4U], advs[i]);
                    w_be16(&hm_out[i * 4U + 2U], static_cast<uint16_t>(lsb));
                } else {
                    w_be16(&hm_out[static_cast<size_t>(nhm) * 4U + (i - nhm) * 2U], static_cast<uint16_t>(lsb));
                }
            }
            out_tables[hmtx_idx].data = std::move(hm_out);
        }
    }
    return assemble_sfnt(flavor, out_tables, out_sfnt) ? GRAVITY_OK : GRAVITY_ERR_SYNTAX;
}

/* =============================== CFF TYPE 2 OUTLINES =============================== */

bool parse_cff_index(const uint8_t* data,
                     size_t len,
                     size_t& pos,
                     std::vector<std::pair<size_t, size_t>>& out_items) {
    out_items.clear();
    if (pos + 2U > len) return false;
    const uint16_t count = r_be16(data + pos);
    pos += 2U;
    if (count == 0U) return true;
    if (pos + 1U > len) return false;
    const uint8_t off_size = data[pos++];
    if (off_size < 1U || off_size > 4U || pos + static_cast<size_t>(count + 1U) * off_size > len) {
        return false;
    }
    auto read_off = [&](size_t idx) -> uint32_t {
        uint32_t v = 0U;
        for (uint8_t b = 0U; b < off_size; ++b) v = (v << 8U) | data[pos + idx * off_size + b];
        return v;
    };
    const size_t data_base = pos + static_cast<size_t>(count + 1U) * off_size - 1U;
    uint32_t prev = read_off(0U);
    for (size_t i = 0U; i < count; ++i) {
        const uint32_t cur = read_off(i + 1U);
        if (cur < prev || data_base + cur > len) return false;
        out_items.emplace_back(data_base + prev, static_cast<size_t>(cur - prev));
        prev = cur;
    }
    pos = data_base + prev;
    return true;
}

void parse_cff_dict(const uint8_t* ptr,
                    size_t len,
                    int32_t& out_charstrings_off,
                    int32_t& out_priv_size,
                    int32_t& out_priv_off,
                    int32_t& out_subrs_off,
                    int32_t& out_def_w,
                    int32_t& out_nom_w) noexcept {
    std::array<double, 48> stack{};
    size_t sp = 0U;
    size_t i = 0U;
    while (i < len) {
        const uint8_t b0 = ptr[i++];
        if (b0 <= 21U) {
            uint16_t op = b0;
            if (b0 == 12U && i < len) op = static_cast<uint16_t>(1200U + ptr[i++]);
            if (op == 17U && sp >= 1U) out_charstrings_off = static_cast<int32_t>(stack[0]);
            else if (op == 18U && sp >= 2U) {
                out_priv_size = static_cast<int32_t>(stack[0]);
                out_priv_off = static_cast<int32_t>(stack[1]);
            } else if (op == 19U && sp >= 1U) out_subrs_off = static_cast<int32_t>(stack[0]);
            else if (op == 20U && sp >= 1U) out_def_w = static_cast<int32_t>(stack[0]);
            else if (op == 21U && sp >= 1U) out_nom_w = static_cast<int32_t>(stack[0]);
            sp = 0U;
        } else if (b0 >= 32U && b0 <= 246U) {
            if (sp < 48U) stack[sp++] = static_cast<double>(static_cast<int>(b0) - 139);
        } else if (b0 >= 247U && b0 <= 250U && i < len) {
            if (sp < 48U) stack[sp++] = static_cast<double>((static_cast<int>(b0) - 247) * 256 + ptr[i] + 108);
            ++i;
        } else if (b0 >= 251U && b0 <= 254U && i < len) {
            if (sp < 48U) stack[sp++] = static_cast<double>(-(static_cast<int>(b0) - 251) * 256 - ptr[i] - 108);
            ++i;
        } else if (b0 == 28U && i + 2U <= len) {
            if (sp < 48U) stack[sp++] = static_cast<double>(r_bes16(ptr + i));
            i += 2U;
        } else if (b0 == 29U && i + 4U <= len) {
            if (sp < 48U) stack[sp++] = static_cast<double>(static_cast<int32_t>(r_be32(ptr + i)));
            i += 4U;
        } else if (b0 == 30U) {
            while (i < len) {
                const uint8_t nib = ptr[i++];
                if ((nib >> 4U) == 0x0FU || (nib & 0x0FU) == 0x0FU) break;
            }
            if (sp < 48U) stack[sp++] = 0.0;
        }
    }
}

void flatten_cubic(float x0, float y0, float x1, float y1,
                   float x2, float y2, float x3, float y3,
                   float scale,
                   std::vector<CffContourSegment>& out,
                   int depth = 0) {
    const float dx = x3 - x0, dy = y3 - y0;
    const float d2 = std::fabs((x1 - x3) * dy - (y1 - y3) * dx);
    const float d3 = std::fabs((x2 - x3) * dy - (y2 - y3) * dx);
    if ((d2 + d3) * (d2 + d3) <= kCffFlatTol * kCffFlatTol * (dx * dx + dy * dy) || depth >= 8) {
        out.push_back(CffContourSegment{x0 * scale, -y0 * scale, x3 * scale, -y3 * scale});
        return;
    }
    const float x01 = (x0 + x1) * 0.5F, y01 = (y0 + y1) * 0.5F;
    const float x12 = (x1 + x2) * 0.5F, y12 = (y1 + y2) * 0.5F;
    const float x23 = (x2 + x3) * 0.5F, y23 = (y2 + y3) * 0.5F;
    const float x012 = (x01 + x12) * 0.5F, y012 = (y01 + y12) * 0.5F;
    const float x123 = (x12 + x23) * 0.5F, y123 = (y12 + y23) * 0.5F;
    const float xm = (x012 + x123) * 0.5F, ym = (y012 + y123) * 0.5F;
    flatten_cubic(x0, y0, x01, y01, x012, y012, xm, ym, scale, out, depth + 1);
    flatten_cubic(xm, ym, x123, y123, x23, y23, x3, y3, scale, out, depth + 1);
}

/* =============================== OPENTYPE SHAPER HELPERS =============================== */

std::vector<uint16_t> read_coverage(const uint8_t* tbl, size_t len) {
    std::vector<uint16_t> out;
    if (len < 4U) return out;
    const uint16_t fmt = r_be16(tbl);
    if (fmt == 1U) {
        const uint16_t cnt = r_be16(tbl + 2U);
        for (uint16_t i = 0U; i < cnt && 4U + static_cast<size_t>(i) * 2U + 2U <= len; ++i) {
            out.push_back(r_be16(tbl + 4U + static_cast<size_t>(i) * 2U));
        }
    } else if (fmt == 2U) {
        const uint16_t n = r_be16(tbl + 2U);
        for (uint16_t i = 0U; i < n && 4U + static_cast<size_t>(i) * 6U + 6U <= len; ++i) {
            const uint16_t sg = r_be16(tbl + 4U + static_cast<size_t>(i) * 6U);
            const uint16_t eg = r_be16(tbl + 4U + static_cast<size_t>(i) * 6U + 2U);
            for (uint32_t g = sg; g <= eg && out.size() < static_cast<size_t>(GRAVITY_OT_MAX_KERNING_PAIRS); ++g) {
                out.push_back(static_cast<uint16_t>(g));
            }
        }
    }
    return out;
}

bool find_sfnt_tbl(const uint8_t* sfnt, size_t len, const char tag[4],
                   const uint8_t*& ptr, size_t& tlen) noexcept {
    if (sfnt == nullptr || len < 12U) return false;
    const uint16_t nt = r_be16(sfnt + 4U);
    if (12U + static_cast<size_t>(nt) * 16U > len) return false;
    for (uint16_t i = 0U; i < nt; ++i) {
        const uint8_t* r = sfnt + 12U + static_cast<size_t>(i) * 16U;
        if (std::memcmp(r, tag, 4U) == 0) {
            const uint32_t off = r_be32(r + 8U);
            const uint32_t sz = r_be32(r + 12U);
            if (static_cast<size_t>(off) + sz <= len) {
                ptr = sfnt + off;
                tlen = sz;
                return true;
            }
            return false;
        }
    }
    return false;
}

/* Compact OpenType ClassDef parser & O(log R) lookup (OpenType 1.9 Layout Common Tables). */
bool parse_compact_class_def(const uint8_t* tbl,
                             size_t len,
                             FontShapingContext::CompactClassDef& out) {
    out = FontShapingContext::CompactClassDef{};
    if (tbl == nullptr || len < 4U) return false;
    const uint16_t fmt = r_be16(tbl);
    out.format = fmt;
    if (fmt == 1U && len >= 6U) {
        out.start_gid = r_be16(tbl + 2U);
        const uint16_t cnt = r_be16(tbl + 4U);
        const size_t avail = (len - 6U) / 2U;
        const size_t n = std::min<size_t>(cnt, avail);
        out.fmt1_classes.resize(n);
        for (size_t i = 0U; i < n; ++i) {
            out.fmt1_classes[i] = r_be16(tbl + 6U + i * 2U);
        }
        return true;
    }
    if (fmt == 2U) {
        const uint16_t nrec = r_be16(tbl + 2U);
        const size_t avail = (len - 4U) / 6U;
        const size_t n = std::min<size_t>(nrec, avail);
        out.fmt2_ranges.reserve(n);
        for (size_t i = 0U; i < n; ++i) {
            const uint8_t* rec = tbl + 4U + i * 6U;
            out.fmt2_ranges.push_back(FontShapingContext::ClassRange{
                r_be16(rec), r_be16(rec + 2U), r_be16(rec + 4U)});
        }
        std::sort(out.fmt2_ranges.begin(), out.fmt2_ranges.end(),
                  [](const FontShapingContext::ClassRange& a,
                     const FontShapingContext::ClassRange& b) {
                      return a.start_gid < b.start_gid;
                  });
        return true;
    }
    return false;
}

uint16_t lookup_compact_class_def(const FontShapingContext::CompactClassDef& cd,
                                  uint16_t gid) noexcept {
    if (cd.format == 1U) {
        if (gid >= cd.start_gid) {
            const size_t idx = static_cast<size_t>(gid - cd.start_gid);
            if (idx < cd.fmt1_classes.size()) return cd.fmt1_classes[idx];
        }
        return 0U;
    }
    if (cd.format == 2U && !cd.fmt2_ranges.empty()) {
        size_t lo = 0U;
        size_t hi = cd.fmt2_ranges.size();
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2U;
            const auto& r = cd.fmt2_ranges[mid];
            if (gid < r.start_gid) {
                hi = mid;
            } else if (gid > r.end_gid) {
                lo = mid + 1U;
            } else {
                return r.cls;
            }
        }
    }
    return 0U;
}

/* OpenType 1.9 Variable Font horizontal metrics variations (fvar + avar + HVAR). */
void parse_fvar_avar_hvar(const uint8_t* sfnt_bytes,
                          size_t sfnt_len,
                          FontShapingContext::HvarTable& out) {
    out = FontShapingContext::HvarTable{};
    constexpr float kFixed1616Divisor = 65536.0F;
    constexpr float kF2Dot14Divisor = 16384.0F;
    constexpr size_t kFvarHeaderMinBytes = 16U;
    constexpr size_t kFvarAxisRecordMinBytes = 20U;
    constexpr size_t kAvarHeaderMinBytes = 8U;
    constexpr size_t kHvarHeaderMinBytes = 20U;
    constexpr uint16_t kMaxVarAxes = 64U;
    constexpr uint16_t kMaxVarRegions = 4096U;
    constexpr uint32_t kMaxAdvMapEntries = 65536U;
    constexpr uint16_t kWordDeltaLongBit = 0x8000U;
    constexpr uint16_t kWordDeltaCountMask = 0x7FFFU;

    const uint8_t* fp = nullptr;
    size_t fl = 0U;
    if (!find_sfnt_tbl(sfnt_bytes, sfnt_len, "fvar", fp, fl) || fl < kFvarHeaderMinBytes) {
        return;
    }
    const uint16_t axes_off = r_be16(fp + 4U);
    const uint16_t axis_cnt = r_be16(fp + 8U);
    const uint16_t axis_sz = r_be16(fp + 10U);
    if (axis_cnt == 0U || axis_cnt > kMaxVarAxes || axis_sz < kFvarAxisRecordMinBytes ||
        static_cast<size_t>(axes_off) + static_cast<size_t>(axis_cnt) * axis_sz > fl) {
        return;
    }
    out.axes.reserve(axis_cnt);
    for (uint16_t a = 0U; a < axis_cnt; ++a) {
        const uint8_t* rec = fp + axes_off + static_cast<size_t>(a) * axis_sz;
        FontShapingContext::VarAxis va{};
        std::memcpy(va.tag, rec, 4U);
        va.min_value = static_cast<float>(static_cast<int32_t>(r_be32(rec + 4U))) / kFixed1616Divisor;
        va.default_value = static_cast<float>(static_cast<int32_t>(r_be32(rec + 8U))) / kFixed1616Divisor;
        va.max_value = static_cast<float>(static_cast<int32_t>(r_be32(rec + 12U))) / kFixed1616Divisor;
        if (std::memcmp(va.tag, "wght", 4U) == 0) out.has_wght_axis = true;
        out.axes.push_back(std::move(va));
    }

    const uint8_t* ap = nullptr;
    size_t al = 0U;
    if (find_sfnt_tbl(sfnt_bytes, sfnt_len, "avar", ap, al) && al >= kAvarHeaderMinBytes) {
        const uint16_t avar_axes = r_be16(ap + 6U);
        if (avar_axes == axis_cnt) {
            size_t pos = kAvarHeaderMinBytes;
            for (uint16_t a = 0U; a < axis_cnt && pos + 2U <= al; ++a) {
                const uint16_t pair_cnt = r_be16(ap + pos);
                pos += 2U;
                if (pos + static_cast<size_t>(pair_cnt) * 4U > al) break;
                out.axes[a].avar_map.reserve(pair_cnt);
                for (uint16_t p = 0U; p < pair_cnt; ++p) {
                    const float from_c = static_cast<float>(r_bes16(ap + pos)) / kF2Dot14Divisor;
                    const float to_c = static_cast<float>(r_bes16(ap + pos + 2U)) / kF2Dot14Divisor;
                    out.axes[a].avar_map.emplace_back(from_c, to_c);
                    pos += 4U;
                }
            }
        }
    }

    const uint8_t* hp = nullptr;
    size_t hl = 0U;
    if (!find_sfnt_tbl(sfnt_bytes, sfnt_len, "HVAR", hp, hl) || hl < kHvarHeaderMinBytes) {
        return;
    }
    const uint32_t ivs_off = r_be32(hp + 4U);
    const uint32_t adv_map_off = r_be32(hp + 8U);
    if (ivs_off == 0U || static_cast<size_t>(ivs_off) + 8U > hl) return;

    const uint8_t* ivs = hp + ivs_off;
    const size_t ivs_len = hl - ivs_off;
    if (r_be16(ivs) != 1U) return;
    const uint32_t vrl_off = r_be32(ivs + 2U);
    const uint16_t ivd_cnt = r_be16(ivs + 6U);
    if (static_cast<size_t>(vrl_off) + 4U > ivs_len ||
        8U + static_cast<size_t>(ivd_cnt) * 4U > ivs_len) {
        return;
    }

    const uint8_t* vrl = ivs + vrl_off;
    const size_t vrl_len = ivs_len - vrl_off;
    const uint16_t reg_axis_cnt = r_be16(vrl);
    const uint16_t reg_cnt = r_be16(vrl + 2U);
    if (reg_axis_cnt != axis_cnt || reg_cnt > kMaxVarRegions ||
        4U + static_cast<size_t>(reg_cnt) * reg_axis_cnt * 6U > vrl_len) {
        return;
    }
    out.region_axis_count = reg_axis_cnt;
    out.region_count = reg_cnt;
    out.regions.resize(static_cast<size_t>(reg_cnt) * reg_axis_cnt);
    for (size_t i = 0U; i < out.regions.size(); ++i) {
        const uint8_t* rc = vrl + 4U + i * 6U;
        out.regions[i].start_coord = static_cast<float>(r_bes16(rc)) / kF2Dot14Divisor;
        out.regions[i].peak_coord = static_cast<float>(r_bes16(rc + 2U)) / kF2Dot14Divisor;
        out.regions[i].end_coord = static_cast<float>(r_bes16(rc + 4U)) / kF2Dot14Divisor;
    }

    out.item_data.resize(ivd_cnt);
    for (uint16_t di = 0U; di < ivd_cnt; ++di) {
        const uint32_t doff = r_be32(ivs + 8U + static_cast<size_t>(di) * 4U);
        if (doff == 0U || static_cast<size_t>(doff) + 6U > ivs_len) continue;
        const uint8_t* ivd = ivs + doff;
        const size_t ivd_len = ivs_len - doff;
        const uint16_t item_cnt = r_be16(ivd);
        const uint16_t word_delta_raw = r_be16(ivd + 2U);
        const uint16_t reg_idx_cnt = r_be16(ivd + 4U);
        const bool long_words = ((word_delta_raw & kWordDeltaLongBit) != 0U);
        const uint16_t word_cnt = static_cast<uint16_t>(word_delta_raw & kWordDeltaCountMask);
        if (word_cnt > reg_idx_cnt) continue;
        const size_t hdr_bytes = 6U + static_cast<size_t>(reg_idx_cnt) * 2U;
        const size_t row_bytes = long_words
            ? (static_cast<size_t>(word_cnt) * 4U + static_cast<size_t>(reg_idx_cnt - word_cnt) * 2U)
            : (static_cast<size_t>(word_cnt) * 2U + static_cast<size_t>(reg_idx_cnt - word_cnt));
        if (hdr_bytes > ivd_len ||
            static_cast<size_t>(item_cnt) * row_bytes > ivd_len - hdr_bytes) {
            continue;
        }
        auto& dst = out.item_data[di];
        dst.item_count = item_cnt;
        dst.region_indices.resize(reg_idx_cnt);
        for (uint16_t ri = 0U; ri < reg_idx_cnt; ++ri) {
            dst.region_indices[ri] = r_be16(ivd + 6U + static_cast<size_t>(ri) * 2U);
        }
        dst.deltas.resize(static_cast<size_t>(item_cnt) * reg_idx_cnt);
        size_t dp = hdr_bytes;
        for (uint16_t it = 0U; it < item_cnt; ++it) {
            const size_t row_base = static_cast<size_t>(it) * reg_idx_cnt;
            for (uint16_t ri = 0U; ri < reg_idx_cnt; ++ri) {
                int32_t dv = 0;
                if (long_words) {
                    if (ri < word_cnt) {
                        dv = static_cast<int32_t>(r_be32(ivd + dp));
                        dp += 4U;
                    } else {
                        dv = static_cast<int32_t>(r_bes16(ivd + dp));
                        dp += 2U;
                    }
                } else {
                    if (ri < word_cnt) {
                        dv = static_cast<int32_t>(r_bes16(ivd + dp));
                        dp += 2U;
                    } else {
                        dv = static_cast<int32_t>(static_cast<int8_t>(ivd[dp]));
                        dp += 1U;
                    }
                }
                dst.deltas[row_base + ri] = dv;
            }
        }
    }

    if (adv_map_off != 0U && static_cast<size_t>(adv_map_off) + 4U <= hl) {
        const uint8_t* mp = hp + adv_map_off;
        const size_t ml = hl - adv_map_off;
        const uint8_t fmt = mp[0];
        const uint8_t ef = mp[1];
        const uint32_t inner_bits = static_cast<uint32_t>(ef & 0x0FU) + 1U;
        const uint32_t entry_sz = static_cast<uint32_t>((ef & 0x30U) >> 4U) + 1U;
        uint32_t map_cnt = 0U;
        size_t mpos = 0U;
        if (fmt == 0U && ml >= 4U) {
            map_cnt = r_be16(mp + 2U);
            mpos = 4U;
        } else if (fmt == 1U && ml >= 6U) {
            map_cnt = r_be32(mp + 2U);
            mpos = 6U;
        }
        if (map_cnt > 0U && map_cnt <= kMaxAdvMapEntries && entry_sz >= 1U && entry_sz <= 4U &&
            mpos + static_cast<size_t>(map_cnt) * entry_sz <= ml) {
            const uint32_t inner_mask =
                (inner_bits >= 32U) ? 0xFFFFFFFFU : ((1U << inner_bits) - 1U);
            out.adv_map_outer_inner.resize(map_cnt);
            for (uint32_t mi = 0U; mi < map_cnt; ++mi) {
                uint32_t raw = 0U;
                for (uint32_t b = 0U; b < entry_sz; ++b) {
                    raw = (raw << 8U) | mp[mpos + static_cast<size_t>(mi) * entry_sz + b];
                }
                const uint16_t outer_i = static_cast<uint16_t>(raw >> inner_bits);
                const uint16_t inner_i = static_cast<uint16_t>(raw & inner_mask);
                out.adv_map_outer_inner[mi] =
                    (static_cast<uint32_t>(outer_i) << 16U) | static_cast<uint32_t>(inner_i);
            }
            out.has_adv_map = true;
        }
    }
    out.valid = !out.axes.empty() && !out.regions.empty() && !out.item_data.empty();
}

/* OpenType 1.9 Variable Font glyph outline variation table (gvar). */
void parse_gvar_table(const uint8_t* sfnt_bytes,
                      size_t sfnt_len,
                      const FontShapingContext::HvarTable& fvar_axes,
                      FontShapingContext::GvarTable& out) {
    out = FontShapingContext::GvarTable{};
    constexpr size_t kGvarHeaderMinBytes = 20U;
    constexpr float kF2Dot14Divisor = 16384.0F;
    constexpr uint16_t kGvarFlag32BitOffsets = 0x0001U;
    constexpr size_t kMaxGvarDataBytes = 8U * 1024U * 1024U;
    constexpr uint16_t kMaxSharedTuples = 4096U;
    if (fvar_axes.axes.empty()) return;

    const uint8_t* gp = nullptr;
    size_t gl = 0U;
    if (!find_sfnt_tbl(sfnt_bytes, sfnt_len, "gvar", gp, gl) || gl < kGvarHeaderMinBytes) {
        return;
    }
    const uint16_t major = r_be16(gp);
    const uint16_t axis_cnt = r_be16(gp + 4U);
    const uint16_t shared_cnt = r_be16(gp + 6U);
    const uint32_t shared_off = r_be32(gp + 8U);
    const uint16_t glyph_cnt = r_be16(gp + 12U);
    const uint16_t flags = r_be16(gp + 14U);
    const uint32_t data_off = r_be32(gp + 16U);
    if (major != 1U || axis_cnt == 0U || axis_cnt != fvar_axes.axes.size() ||
        glyph_cnt == 0U || shared_cnt > kMaxSharedTuples ||
        static_cast<size_t>(data_off) > gl || (gl - data_off) > kMaxGvarDataBytes) {
        return;
    }
    const bool long_offs = ((flags & kGvarFlag32BitOffsets) != 0U);
    const size_t off_entry_bytes = long_offs ? 4U : 2U;
    const size_t offs_total = (static_cast<size_t>(glyph_cnt) + 1U) * off_entry_bytes;
    if (kGvarHeaderMinBytes + offs_total > gl) return;

    out.axis_count = axis_cnt;
    out.shared_tuple_count = shared_cnt;
    out.glyph_count = glyph_cnt;
    if (shared_cnt > 0U) {
        const size_t shared_bytes = static_cast<size_t>(shared_cnt) * axis_cnt * 2U;
        if (static_cast<size_t>(shared_off) + shared_bytes > gl) return;
        out.shared_tuples.resize(static_cast<size_t>(shared_cnt) * axis_cnt);
        for (size_t i = 0U; i < out.shared_tuples.size(); ++i) {
            out.shared_tuples[i] = static_cast<float>(r_bes16(gp + shared_off + i * 2U)) / kF2Dot14Divisor;
        }
    }
    const size_t data_len = gl - data_off;
    out.glyph_offsets.resize(static_cast<size_t>(glyph_cnt) + 1U);
    for (size_t i = 0U; i <= glyph_cnt; ++i) {
        const uint32_t raw_o = long_offs
            ? r_be32(gp + kGvarHeaderMinBytes + i * 4U)
            : (static_cast<uint32_t>(r_be16(gp + kGvarHeaderMinBytes + i * 2U)) * 2U);
        if (static_cast<size_t>(raw_o) > data_len) return;
        out.glyph_offsets[i] = raw_o;
    }
    out.glyph_data.assign(gp + data_off, gp + gl);
    out.valid = !out.glyph_data.empty();
}

size_t compute_var_norm_coords(const FontShapingContext::HvarTable& hv,
                               float font_size_px,
                               uint16_t font_weight,
                               float* norm_coords,
                               size_t max_axes,
                               bool& out_any_nonzero) noexcept {
    out_any_nonzero = false;
    const size_t n_axes = std::min(hv.axes.size(), max_axes);
    for (size_t a = 0U; a < n_axes; ++a) {
        const auto& ax = hv.axes[a];
        if (!std::isfinite(ax.min_value) || !std::isfinite(ax.default_value) ||
            !std::isfinite(ax.max_value) || ax.min_value > ax.max_value) {
            norm_coords[a] = 0.0F;
            continue;
        }
        float user_val = ax.default_value;
        /* CSS Fonts 4 §4.6 / Blink+Gecko+WebKit parity: font-optical-sizing: auto maps used
           font-size directly in CSS px onto the OpenType 'opsz' variation axis. */
        constexpr size_t kOtTagBytes = 4U;
        if (std::memcmp(ax.tag, "opsz", kOtTagBytes) == 0 && std::isfinite(font_size_px) &&
            font_size_px > 0.0F) {
            user_val = font_size_px;
        } else if (std::memcmp(ax.tag, "wght", kOtTagBytes) == 0 && font_weight > 0U) {
            user_val = static_cast<float>(font_weight);
        }
        user_val = std::clamp(user_val, ax.min_value, ax.max_value);
        float nc = 0.0F;
        if (user_val < ax.default_value && ax.default_value > ax.min_value) {
            nc = (user_val - ax.default_value) / (ax.default_value - ax.min_value);
        } else if (user_val > ax.default_value && ax.max_value > ax.default_value) {
            nc = (user_val - ax.default_value) / (ax.max_value - ax.default_value);
        }
        /* OpenType avar piecewise-linear axis normalization */
        if (ax.avar_map.size() >= 2U) {
            if (nc <= ax.avar_map.front().first) {
                nc = ax.avar_map.front().second;
            } else if (nc >= ax.avar_map.back().first) {
                nc = ax.avar_map.back().second;
            } else {
                for (size_t m = 1U; m < ax.avar_map.size(); ++m) {
                    const float x0 = ax.avar_map[m - 1U].first;
                    const float x1 = ax.avar_map[m].first;
                    if (nc <= x1) {
                        const float y0 = ax.avar_map[m - 1U].second;
                        const float y1 = ax.avar_map[m].second;
                        const float span = x1 - x0;
                        nc = (span > 0.0F) ? (y0 + (y1 - y0) * ((nc - x0) / span)) : y1;
                        break;
                    }
                }
            }
        }
        norm_coords[a] = std::clamp(nc, -1.0F, 1.0F);
        if (norm_coords[a] != 0.0F) out_any_nonzero = true;
    }
    return n_axes;
}

bool decode_gvar_packed_points(const uint8_t* p,
                               size_t len,
                               size_t& pos,
                               bool& out_all_points,
                               std::vector<uint16_t>& out_pts) {
    out_pts.clear();
    out_all_points = false;
    if (pos >= len) return false;
    const uint8_t b0 = p[pos++];
    if (b0 == 0U) {
        out_all_points = true;
        return true;
    }
    uint16_t count = b0;
    if ((b0 & 0x80U) != 0U) {
        if (pos >= len) return false;
        count = static_cast<uint16_t>((static_cast<uint16_t>(b0 & 0x7FU) << 8U) | p[pos++]);
    }
    out_pts.reserve(count);
    uint16_t cur = 0U;
    while (out_pts.size() < count) {
        if (pos >= len) return false;
        const uint8_t ctrl = p[pos++];
        const bool words = ((ctrl & 0x80U) != 0U);
        const size_t run_len = static_cast<size_t>(ctrl & 0x7FU) + 1U;
        for (size_t r = 0U; r < run_len && out_pts.size() < count; ++r) {
            if (words) {
                if (pos + 2U > len) return false;
                cur = static_cast<uint16_t>(cur + r_be16(p + pos));
                pos += 2U;
            } else {
                if (pos >= len) return false;
                cur = static_cast<uint16_t>(cur + p[pos++]);
            }
            out_pts.push_back(cur);
        }
    }
    return true;
}

bool decode_gvar_packed_deltas(const uint8_t* p,
                               size_t len,
                               size_t& pos,
                               size_t expected_count,
                               std::vector<int32_t>& out_deltas) {
    out_deltas.clear();
    out_deltas.reserve(expected_count);
    constexpr uint8_t kDeltasAreZero = 0x80U;
    constexpr uint8_t kDeltasAreWords = 0x40U;
    constexpr uint8_t kDeltaRunMask = 0x3FU;
    while (out_deltas.size() < expected_count) {
        if (pos >= len) return false;
        const uint8_t ctrl = p[pos++];
        const size_t run_len = static_cast<size_t>(ctrl & kDeltaRunMask) + 1U;
        if ((ctrl & kDeltasAreZero) != 0U) {
            for (size_t r = 0U; r < run_len && out_deltas.size() < expected_count; ++r) {
                out_deltas.push_back(0);
            }
        } else if ((ctrl & kDeltasAreWords) != 0U) {
            if (pos + run_len * 2U > len) return false;
            for (size_t r = 0U; r < run_len && out_deltas.size() < expected_count; ++r) {
                out_deltas.push_back(static_cast<int32_t>(r_bes16(p + pos)));
                pos += 2U;
            }
        } else {
            if (pos + run_len > len) return false;
            for (size_t r = 0U; r < run_len && out_deltas.size() < expected_count; ++r) {
                out_deltas.push_back(static_cast<int32_t>(static_cast<int8_t>(p[pos++])));
            }
        }
    }
    return out_deltas.size() == expected_count;
}

void iup_contour_axis(size_t cstart,
                      size_t cend,
                      const std::vector<int32_t>& orig,
                      const std::vector<uint8_t>& touched,
                      std::vector<float>& delta) {
    std::vector<size_t> t_idx;
    t_idx.reserve(cend - cstart + 1U);
    for (size_t i = cstart; i <= cend; ++i) {
        if (touched[i] != 0U) t_idx.push_back(i);
    }
    if (t_idx.empty()) return;
    if (t_idx.size() == 1U) {
        const float d0 = delta[t_idx[0]];
        for (size_t i = cstart; i <= cend; ++i) {
            if (touched[i] == 0U) delta[i] = d0;
        }
        return;
    }
    const size_t m = t_idx.size();
    const size_t clen = cend - cstart + 1U;
    for (size_t ti = 0U; ti < m; ++ti) {
        const size_t p1 = t_idx[ti];
        const size_t p2 = t_idx[(ti + 1U) % m];
        const float c1 = static_cast<float>(orig[p1]);
        const float c2 = static_cast<float>(orig[p2]);
        const float d1 = delta[p1];
        const float d2 = delta[p2];
        const float c_lo = (c1 <= c2) ? c1 : c2;
        const float c_hi = (c1 <= c2) ? c2 : c1;
        const float d_lo = (c1 <= c2) ? d1 : d2;
        const float d_hi = (c1 <= c2) ? d2 : d1;
        const float span = c_hi - c_lo;
        size_t k = cstart + ((p1 - cstart + 1U) % clen);
        while (k != p2) {
            if (touched[k] == 0U) {
                const float ck = static_cast<float>(orig[k]);
                if (ck <= c_lo || span <= 0.0F) {
                    delta[k] = d_lo;
                } else if (ck >= c_hi) {
                    delta[k] = d_hi;
                } else {
                    delta[k] = d_lo + (d_hi - d_lo) * ((ck - c_lo) / span);
                }
            }
            k = cstart + ((k - cstart + 1U) % clen);
        }
    }
}

} /* namespace */

namespace {
constexpr uint32_t kTtcSig = 0x74746366U; /* 'ttcf' */

GravityStatus unpack_ttc_face0(const uint8_t* data, size_t len, std::vector<uint8_t>& out_sfnt) {
    if (len < 16U) return GRAVITY_ERR_SYNTAX;
    const uint32_t num_fonts = r_be32(data + 8U);
    if (num_fonts == 0U) return GRAVITY_ERR_SYNTAX;
    const uint32_t face_off = r_be32(data + 12U);
    if (static_cast<size_t>(face_off) + 12U > len) return GRAVITY_ERR_SYNTAX;
    const uint32_t sfnt_ver = r_be32(data + face_off);
    if (sfnt_ver != kSfntTtfSig && sfnt_ver != kSfntTrueSig && sfnt_ver != kSfntOtfSig) {
        return GRAVITY_ERR_SYNTAX;
    }
    const uint16_t num_tables =
        static_cast<uint16_t>((static_cast<uint16_t>(data[face_off + 4U]) << 8U) |
                              data[face_off + 5U]);
    const size_t dir_size = 12U + static_cast<size_t>(num_tables) * 16U;
    if (static_cast<size_t>(face_off) + dir_size > len) return GRAVITY_ERR_SYNTAX;

    size_t total_size = dir_size;
    for (uint16_t i = 0U; i < num_tables; ++i) {
        const uint8_t* rec = data + face_off + 12U + static_cast<size_t>(i) * 16U;
        const uint32_t t_off = r_be32(rec + 8U);
        const uint32_t t_len = r_be32(rec + 12U);
        if (static_cast<size_t>(t_off) + static_cast<size_t>(t_len) > len) {
            return GRAVITY_ERR_SYNTAX;
        }
        const size_t pad = (4U - (static_cast<size_t>(t_len) & 3U)) & 3U;
        if (total_size > (static_cast<size_t>(64U) * 1024U * 1024U) ||
            static_cast<size_t>(t_len) + pad > (static_cast<size_t>(64U) * 1024U * 1024U) - total_size) {
            return GRAVITY_ERR_BUDGET_EXCEEDED;
        }
        total_size += static_cast<size_t>(t_len) + pad;
    }
    out_sfnt.assign(total_size, 0U);
    std::memcpy(out_sfnt.data(), data + face_off, dir_size);
    size_t cur_off = dir_size;
    for (uint16_t i = 0U; i < num_tables; ++i) {
        const uint8_t* src_rec = data + face_off + 12U + static_cast<size_t>(i) * 16U;
        uint8_t* dst_rec = out_sfnt.data() + 12U + static_cast<size_t>(i) * 16U;
        const uint32_t t_off = r_be32(src_rec + 8U);
        const uint32_t t_len = r_be32(src_rec + 12U);
        if (t_len > 0U) {
            std::memcpy(out_sfnt.data() + cur_off, data + t_off, t_len);
        }
        const uint32_t w_off = static_cast<uint32_t>(cur_off);
        dst_rec[8] = static_cast<uint8_t>((w_off >> 24U) & 0xFFU);
        dst_rec[9] = static_cast<uint8_t>((w_off >> 16U) & 0xFFU);
        dst_rec[10] = static_cast<uint8_t>((w_off >> 8U) & 0xFFU);
        dst_rec[11] = static_cast<uint8_t>(w_off & 0xFFU);
        const size_t pad = (4U - (static_cast<size_t>(t_len) & 3U)) & 3U;
        cur_off += static_cast<size_t>(t_len) + pad;
    }
    return GRAVITY_OK;
}
} /* namespace */

GravityStatus unpack_font_to_sfnt(const uint8_t* font_bytes,
                                  size_t font_len,
                                  std::vector<uint8_t>& out_sfnt) {
    out_sfnt.clear();
    if (font_bytes == nullptr || font_len < 12U) return GRAVITY_ERR_SYNTAX;
    const uint32_t sig = r_be32(font_bytes);
    if (sig == kSfntTtfSig || sig == kSfntTrueSig || sig == kSfntOtfSig) {
        out_sfnt.assign(font_bytes, font_bytes + font_len);
        return GRAVITY_OK;
    }
    if (sig == kTtcSig) return unpack_ttc_face0(font_bytes, font_len, out_sfnt);
    if (sig == kWoff1Sig) return unpack_woff1(font_bytes, font_len, out_sfnt);
    if (sig == kWoff2Sig) return unpack_woff2(font_bytes, font_len, out_sfnt);
    return GRAVITY_ERR_UNSUPPORTED_ENCODING;
}

bool parse_cff_table(const uint8_t* cff_bytes, size_t cff_len, CffParsedTable& out_cff) {
    out_cff = CffParsedTable{};
    if (cff_bytes == nullptr || cff_len < 4U) return false;
    out_cff.raw_cff.assign(cff_bytes, cff_bytes + cff_len);
    const uint8_t* d = out_cff.raw_cff.data();
    size_t pos = d[2]; /* hdrSize */
    std::vector<std::pair<size_t, size_t>> names, top_dicts, strings;
    if (!parse_cff_index(d, cff_len, pos, names) ||
        !parse_cff_index(d, cff_len, pos, top_dicts) || top_dicts.empty() ||
        !parse_cff_index(d, cff_len, pos, strings) ||
        !parse_cff_index(d, cff_len, pos, out_cff.global_subrs)) {
        return false;
    }
    int32_t cs_off = -1, priv_sz = 0, priv_off = 0, lsub_off = 0;
    int32_t dummy0 = 0, dummy1 = 0;
    parse_cff_dict(d + top_dicts[0].first, top_dicts[0].second,
                   cs_off, priv_sz, priv_off, dummy0, dummy1, dummy0);
    if (cs_off < 0 || static_cast<size_t>(cs_off) >= cff_len) return false;
    size_t csp = static_cast<size_t>(cs_off);
    if (!parse_cff_index(d, cff_len, csp, out_cff.charstrings) || out_cff.charstrings.empty()) {
        return false;
    }
    out_cff.num_glyphs = static_cast<uint16_t>(out_cff.charstrings.size());
    if (priv_sz > 0 && priv_off > 0 && static_cast<size_t>(priv_off) + priv_sz <= cff_len) {
        int32_t dcs = 0, dps = 0, dpo = 0;
        parse_cff_dict(d + priv_off, static_cast<size_t>(priv_sz),
                       dcs, dps, dpo, lsub_off, out_cff.default_width_x, out_cff.nominal_width_x);
        if (lsub_off > 0 && static_cast<size_t>(priv_off + lsub_off) < cff_len) {
            size_t lsp = static_cast<size_t>(priv_off + lsub_off);
            (void)parse_cff_index(d, cff_len, lsp, out_cff.local_subrs);
        }
    }
    out_cff.valid = true;
    return true;
}

bool extract_cff_glyph_segments(const CffParsedTable& cff,
                                uint16_t glyph_id,
                                float scale,
                                std::vector<CffContourSegment>& out_segments,
                                float& out_advance_scaled) {
    out_segments.clear();
    out_advance_scaled = static_cast<float>(cff.default_width_x) * scale;
    if (!cff.valid || glyph_id >= cff.charstrings.size()) return false;

    std::vector<float> stack;
    float cx = 0.0F, cy = 0.0F, sx = 0.0F, sy = 0.0F;
    bool open_path = false;
    bool got_width = false;
    int nhint = 0;

    auto close_path = [&]() {
        if (open_path && (std::fabs(cx - sx) > 1e-4F || std::fabs(cy - sy) > 1e-4F)) {
            out_segments.push_back(
                CffContourSegment{cx * scale, -cy * scale, sx * scale, -sy * scale});
        }
        open_path = false;
    };
    auto line_to = [&](float nx, float ny) {
        out_segments.push_back(CffContourSegment{cx * scale, -cy * scale, nx * scale, -ny * scale});
        cx = nx;
        cy = ny;
    };
    auto move_to = [&](float nx, float ny) {
        close_path();
        cx = nx; cy = ny; sx = nx; sy = ny;
        open_path = true;
    };
    auto consume_width_if = [&](bool odd_arg_has_width) {
        if (got_width) return;
        got_width = true;
        if ((stack.size() % 2U == 1U) == odd_arg_has_width && !stack.empty()) {
            out_advance_scaled = (static_cast<float>(cff.nominal_width_x) + stack[0]) * scale;
            stack.erase(stack.begin());
        }
    };

    auto exec_cs = [&](auto& self, const uint8_t* ptr, size_t len, int depth) -> bool {
        if (depth > GRAVITY_CFF_MAX_SUBR_DEPTH) return false;
        size_t i = 0U;
        while (i < len) {
            const uint8_t b0 = ptr[i++];
            if (b0 == 28U && i + 2U <= len) {
                if (stack.size() < static_cast<size_t>(GRAVITY_CFF_MAX_STACK)) {
                    stack.push_back(static_cast<float>(r_bes16(ptr + i)));
                }
                i += 2U;
            } else if (b0 >= 32U && b0 <= 246U) {
                if (stack.size() < static_cast<size_t>(GRAVITY_CFF_MAX_STACK)) {
                    stack.push_back(static_cast<float>(static_cast<int>(b0) - 139));
                }
            } else if (b0 >= 247U && b0 <= 250U && i < len) {
                if (stack.size() < static_cast<size_t>(GRAVITY_CFF_MAX_STACK)) {
                    stack.push_back(static_cast<float>((static_cast<int>(b0) - 247) * 256 + ptr[i] + 108));
                }
                ++i;
            } else if (b0 >= 251U && b0 <= 254U && i < len) {
                if (stack.size() < static_cast<size_t>(GRAVITY_CFF_MAX_STACK)) {
                    stack.push_back(static_cast<float>(-(static_cast<int>(b0) - 251) * 256 - ptr[i] - 108));
                }
                ++i;
            } else if (b0 == 255U && i + 4U <= len) {
                if (stack.size() < static_cast<size_t>(GRAVITY_CFF_MAX_STACK)) {
                    stack.push_back(static_cast<float>(static_cast<int32_t>(r_be32(ptr + i))) / kFixed16Scale);
                }
                i += 4U;
            } else {
                uint16_t op = b0;
                if (b0 == 12U && i < len) op = static_cast<uint16_t>(1200U + ptr[i++]);
                switch (op) {
                    case 1U: case 3U: case 18U: case 23U:
                        consume_width_if(true);
                        nhint += static_cast<int>(stack.size() / 2U);
                        stack.clear();
                        break;
                    case 19U: case 20U:
                        consume_width_if(true);
                        nhint += static_cast<int>(stack.size() / 2U);
                        stack.clear();
                        i += static_cast<size_t>((nhint + 7) / 8);
                        break;
                    case 21U: /* rmoveto */
                        consume_width_if(false);
                        if (stack.size() >= 2U) move_to(cx + stack[0], cy + stack[1]);
                        stack.clear();
                        break;
                    case 22U: /* hmoveto */
                        consume_width_if(true);
                        if (!stack.empty()) move_to(cx + stack[0], cy);
                        stack.clear();
                        break;
                    case 4U: /* vmoveto */
                        consume_width_if(true);
                        if (!stack.empty()) move_to(cx, cy + stack[0]);
                        stack.clear();
                        break;
                    case 5U: /* rlineto */
                        for (size_t k = 0U; k + 1U < stack.size(); k += 2U) line_to(cx + stack[k], cy + stack[k + 1U]);
                        stack.clear();
                        break;
                    case 6U: case 7U: { /* hlineto / vlineto */
                        bool horiz = (op == 6U);
                        for (const float v : stack) {
                            line_to(horiz ? (cx + v) : cx, horiz ? cy : (cy + v));
                            horiz = !horiz;
                        }
                        stack.clear();
                        break;
                    }
                    case 8U: /* rrcurveto */
                        for (size_t k = 0U; k + 5U < stack.size(); k += 6U) {
                            const float x1 = cx + stack[k], y1 = cy + stack[k + 1U];
                            const float x2 = x1 + stack[k + 2U], y2 = y1 + stack[k + 3U];
                            const float x3 = x2 + stack[k + 4U], y3 = y2 + stack[k + 5U];
                            flatten_cubic(cx, cy, x1, y1, x2, y2, x3, y3, scale, out_segments);
                            cx = x3; cy = y3;
                        }
                        stack.clear();
                        break;
                    case 24U: /* rcurveline */
                        if (stack.size() >= 8U) {
                            size_t k = 0U;
                            for (; k + 7U < stack.size(); k += 6U) {
                                const float x1 = cx + stack[k], y1 = cy + stack[k + 1U];
                                const float x2 = x1 + stack[k + 2U], y2 = y1 + stack[k + 3U];
                                const float x3 = x2 + stack[k + 4U], y3 = y2 + stack[k + 5U];
                                flatten_cubic(cx, cy, x1, y1, x2, y2, x3, y3, scale, out_segments);
                                cx = x3; cy = y3;
                            }
                            if (k + 1U < stack.size()) line_to(cx + stack[k], cy + stack[k + 1U]);
                        }
                        stack.clear();
                        break;
                    case 25U: /* rlinecurve */
                        if (stack.size() >= 8U) {
                            size_t k = 0U;
                            for (; k + 7U < stack.size(); k += 2U) line_to(cx + stack[k], cy + stack[k + 1U]);
                            if (k + 5U < stack.size()) {
                                const float x1 = cx + stack[k], y1 = cy + stack[k + 1U];
                                const float x2 = x1 + stack[k + 2U], y2 = y1 + stack[k + 3U];
                                const float x3 = x2 + stack[k + 4U], y3 = y2 + stack[k + 5U];
                                flatten_cubic(cx, cy, x1, y1, x2, y2, x3, y3, scale, out_segments);
                                cx = x3; cy = y3;
                            }
                        }
                        stack.clear();
                        break;
                    case 26U: { /* vvcurveto */
                        size_t k = 0U;
                        float dx1 = (stack.size() % 4U == 1U) ? stack[k++] : 0.0F;
                        for (; k + 3U < stack.size(); k += 4U) {
                            const float x1 = cx + dx1, y1 = cy + stack[k];
                            const float x2 = x1 + stack[k + 1U], y2 = y1 + stack[k + 2U];
                            const float x3 = x2, y3 = y2 + stack[k + 3U];
                            flatten_cubic(cx, cy, x1, y1, x2, y2, x3, y3, scale, out_segments);
                            cx = x3; cy = y3;
                            dx1 = 0.0F;
                        }
                        stack.clear();
                        break;
                    }
                    case 27U: { /* hhcurveto */
                        size_t k = 0U;
                        float dy1 = (stack.size() % 4U == 1U) ? stack[k++] : 0.0F;
                        for (; k + 3U < stack.size(); k += 4U) {
                            const float x1 = cx + stack[k], y1 = cy + dy1;
                            const float x2 = x1 + stack[k + 1U], y2 = y1 + stack[k + 2U];
                            const float x3 = x2 + stack[k + 3U], y3 = y2;
                            flatten_cubic(cx, cy, x1, y1, x2, y2, x3, y3, scale, out_segments);
                            cx = x3; cy = y3;
                            dy1 = 0.0F;
                        }
                        stack.clear();
                        break;
                    }
                    case 30U: case 31U: { /* vhcurveto / hvcurveto */
                        bool horiz = (op == 31U);
                        size_t k = 0U;
                        while (k + 3U < stack.size()) {
                            const float d1 = stack[k], d2 = stack[k + 1U], d3 = stack[k + 2U], d4 = stack[k + 3U];
                            const bool last5 = (k + 5U == stack.size());
                            const float ex = last5 ? stack[k + 4U] : 0.0F;
                            float x1 = cx, y1 = cy, x2 = 0.0F, y2 = 0.0F, x3 = 0.0F, y3 = 0.0F;
                            if (horiz) {
                                x1 += d1; x2 = x1 + d2; y2 = y1 + d3;
                                x3 = x2 + (last5 ? ex : 0.0F); y3 = y2 + d4;
                            } else {
                                y1 += d1; x2 = x1 + d2; y2 = y1 + d3;
                                x3 = x2 + d4; y3 = y2 + (last5 ? ex : 0.0F);
                            }
                            flatten_cubic(cx, cy, x1, y1, x2, y2, x3, y3, scale, out_segments);
                            cx = x3; cy = y3;
                            horiz = !horiz;
                            k += last5 ? 5U : 4U;
                        }
                        stack.clear();
                        break;
                    }
                    case 10U: case 29U: { /* callsubr / callgsubr */
                        const auto& subrs = (op == 10U) ? cff.local_subrs : cff.global_subrs;
                        if (!stack.empty() && !subrs.empty()) {
                            const int bias = (subrs.size() < 1240U) ? 107 : ((subrs.size() < 33900U) ? 1131 : 32768);
                            const int idx = static_cast<int>(stack.back()) + bias;
                            stack.pop_back();
                            if (idx >= 0 && static_cast<size_t>(idx) < subrs.size()) {
                                if (!self(self, cff.raw_cff.data() + subrs[idx].first, subrs[idx].second, depth + 1)) {
                                    return false;
                                }
                            }
                        }
                        break;
                    }
                    case 11U: return true;
                    case 14U:
                        consume_width_if(true);
                        close_path();
                        return true;
                    default: stack.clear(); break;
                }
            }
        }
        close_path();
        return true;
    };

    const auto& cs = cff.charstrings[glyph_id];
    const bool ok = exec_cs(exec_cs, cff.raw_cff.data() + cs.first, cs.second, 0);
    close_path();
    return ok;
}

void build_shaping_context(const uint8_t* sfnt_bytes,
                           size_t sfnt_len,
                           FontShapingContext& out_ctx) {
    out_ctx = FontShapingContext{};
    const uint8_t* kp = nullptr;
    size_t kl = 0U;
    if (find_sfnt_tbl(sfnt_bytes, sfnt_len, "kern", kp, kl) && kl >= 4U) {
        const uint16_t ntables = r_be16(kp + 2U);
        size_t pos = 4U;
        for (uint16_t t = 0U; t < ntables && pos + 6U <= kl; ++t) {
            const uint16_t tlen = r_be16(kp + pos + 2U);
            const uint16_t cov = r_be16(kp + pos + 4U);
            if ((cov >> 8U) == 0U && pos + 14U <= kl && tlen >= 14U) {
                const uint16_t npairs = r_be16(kp + pos + 6U);
                size_t p = pos + 14U;
                for (uint16_t i = 0U; i < npairs && p + 6U <= kl && out_ctx.kern_pairs.size() < GRAVITY_OT_MAX_KERNING_PAIRS; ++i, p += 6U) {
                    const uint32_t k = (static_cast<uint32_t>(r_be16(kp + p)) << 16U) | r_be16(kp + p + 2U);
                    out_ctx.kern_pairs.push_back(FontShapingContext::KernPair{k, r_bes16(kp + p + 4U)});
                }
            }
            pos += tlen;
        }
    }

    /* GPOS Pair Adjustment (LookupType 2 formats 1 & 2) */
    const uint8_t* gp = nullptr;
    size_t gl = 0U;
    if (find_sfnt_tbl(sfnt_bytes, sfnt_len, "GPOS", gp, gl) && gl >= 10U) {
        const uint16_t fl_off = r_be16(gp + 6U);
        const uint16_t ll_off = r_be16(gp + 8U);
        if (fl_off + 2U <= gl && ll_off + 2U <= gl) {
            const uint16_t fcnt = r_be16(gp + fl_off);
            const uint16_t lcnt = r_be16(gp + ll_off);
            for (uint16_t fi = 0U; fi < fcnt && fl_off + 2U + static_cast<size_t>(fi + 1U) * 6U <= gl; ++fi) {
                const uint8_t* fr = gp + fl_off + 2U + static_cast<size_t>(fi) * 6U;
                if (std::memcmp(fr, "mark", 4U) == 0 || std::memcmp(fr, "mkmk", 4U) == 0) {
                    out_ctx.has_gpos_mark = true;
                }
                if (std::memcmp(fr, "kern", 4U) != 0) continue;
                const size_t f_tbl = fl_off + r_be16(fr + 4U);
                if (f_tbl + 4U > gl) continue;
                const uint16_t lc = r_be16(gp + f_tbl + 2U);
                for (uint16_t li = 0U; li < lc && f_tbl + 4U + static_cast<size_t>(li + 1U) * 2U <= gl; ++li) {
                    const uint16_t lidx = r_be16(gp + f_tbl + 4U + static_cast<size_t>(li) * 2U);
                    if (lidx >= lcnt || ll_off + 2U + static_cast<size_t>(lidx + 1U) * 2U > gl) continue;
                    const size_t lk_off = ll_off + r_be16(gp + ll_off + 2U + static_cast<size_t>(lidx) * 2U);
                    if (lk_off + 6U > gl) continue;
                    constexpr uint16_t kGposPairAdjustment = 2U;
                    constexpr uint16_t kGposExtensionPositioning = 9U;
                    constexpr uint16_t kOtExtensionFormat1 = 1U;
                    const uint16_t lk_type = r_be16(gp + lk_off);
                    if (lk_type != kGposPairAdjustment && lk_type != kGposExtensionPositioning) continue;
                    const uint16_t sc = r_be16(gp + lk_off + 4U);
                    for (uint16_t si = 0U; si < sc && lk_off + 6U + static_cast<size_t>(si + 1U) * 2U <= gl; ++si) {
                        size_t sub = lk_off + r_be16(gp + lk_off + 6U + static_cast<size_t>(si) * 2U);
                        if (lk_type == kGposExtensionPositioning) {
                            /* OpenType 1.9 GPOS LookupType 9: Extension Positioning Format 1
                               unwraps 32-bit offsets for GPOS tables exceeding 64 KiB (e.g. Inter). */
                            if (sub + 8U > gl) continue;
                            const uint16_t ext_fmt = r_be16(gp + sub);
                            const uint16_t ext_type = r_be16(gp + sub + 2U);
                            const uint32_t ext_off = r_be32(gp + sub + 4U);
                            if (ext_fmt != kOtExtensionFormat1 || ext_type != kGposPairAdjustment ||
                                static_cast<size_t>(ext_off) > gl - sub) {
                                continue;
                            }
                            sub += static_cast<size_t>(ext_off);
                        }
                        if (sub + 10U > gl) continue;
                        const uint16_t fmt = r_be16(gp + sub);
                        const uint16_t cov_off = r_be16(gp + sub + 2U);
                        if (sub + cov_off >= gl) continue;
                        const auto cov_glyphs = read_coverage(gp + sub + cov_off, gl - (sub + cov_off));
                        const uint16_t vf1 = r_be16(gp + sub + 4U);
                        const uint16_t vf2 = r_be16(gp + sub + 6U);
                        auto val_rec_bytes = [](uint16_t vf) noexcept -> size_t {
                            size_t c = 0U;
                            for (int b = 0; b < 8; ++b) if ((vf & (1U << b)) != 0U) ++c;
                            return c * 2U;
                        };
                        const size_t vr1_sz = val_rec_bytes(vf1);
                        const size_t vr2_sz = val_rec_bytes(vf2);
                        if (fmt == 1U && sub + 10U <= gl) {
                            const uint16_t psc = r_be16(gp + sub + 8U);
                            const int xadv1_idx = ((vf1 & 0x04U) != 0U)
                                                      ? ((vf1 & 0x01U ? 1 : 0) + (vf1 & 0x02U ? 1 : 0))
                                                      : -1;
                            for (uint16_t pi = 0U; pi < psc && pi < cov_glyphs.size() && sub + 10U + static_cast<size_t>(pi + 1U) * 2U <= gl; ++pi) {
                                const size_t pso = sub + r_be16(gp + sub + 10U + static_cast<size_t>(pi) * 2U);
                                if (pso + 2U > gl) continue;
                                const uint16_t pvc = r_be16(gp + pso);
                                const size_t stride = 2U + vr1_sz + vr2_sz;
                                for (uint16_t k = 0U; k < pvc && pso + 2U + static_cast<size_t>(k + 1U) * stride <= gl; ++k) {
                                    const uint8_t* pv = gp + pso + 2U + static_cast<size_t>(k) * stride;
                                    const uint16_t g2 = r_be16(pv);
                                    const int16_t dx = (xadv1_idx >= 0) ? r_bes16(pv + 2U + xadv1_idx * 2) : 0;
                                    if (dx != 0 && out_ctx.kern_pairs.size() < GRAVITY_OT_MAX_KERNING_PAIRS) {
                                        out_ctx.kern_pairs.push_back(FontShapingContext::KernPair{
                                            (static_cast<uint32_t>(cov_glyphs[pi]) << 16U) | g2, dx});
                                    }
                                }
                            }
                        } else if (fmt == 2U && sub + 16U <= gl) {
                            const uint16_t cd1_off = r_be16(gp + sub + 8U);
                            const uint16_t cd2_off = r_be16(gp + sub + 10U);
                            const uint16_t c1_cnt = r_be16(gp + sub + 12U);
                            const uint16_t c2_cnt = r_be16(gp + sub + 14U);
                            const size_t rec_sz = vr1_sz + vr2_sz;
                            const int xadv1_idx = ((vf1 & 0x04U) != 0U)
                                                      ? ((vf1 & 0x01U ? 1 : 0) + (vf1 & 0x02U ? 1 : 0))
                                                      : -1;
                            constexpr size_t kMaxClassMatrixCells = 262144U;
                            const size_t total_cells = static_cast<size_t>(c1_cnt) * c2_cnt;
                            if (xadv1_idx >= 0 && sub + cd1_off < gl && sub + cd2_off < gl &&
                                rec_sz > 0U && c1_cnt > 0U && c2_cnt > 0U &&
                                total_cells <= kMaxClassMatrixCells &&
                                sub + 16U + total_cells * rec_sz <= gl) {
                                FontShapingContext::KernClassSubtable kcs{};
                                kcs.coverage_sorted = cov_glyphs;
                                std::sort(kcs.coverage_sorted.begin(), kcs.coverage_sorted.end());
                                if (parse_compact_class_def(gp + sub + cd1_off, gl - (sub + cd1_off), kcs.class1) &&
                                    parse_compact_class_def(gp + sub + cd2_off, gl - (sub + cd2_off), kcs.class2)) {
                                    kcs.class1_count = c1_cnt;
                                    kcs.class2_count = c2_cnt;
                                    kcs.deltas.resize(total_cells, 0);
                                    const size_t mbase = sub + 16U;
                                    bool any_nonzero = false;
                                    for (size_t idx = 0U; idx < total_cells; ++idx) {
                                        const int16_t dx = r_bes16(gp + mbase + idx * rec_sz + xadv1_idx * 2);
                                        kcs.deltas[idx] = dx;
                                        if (dx != 0) any_nonzero = true;
                                    }
                                    if (any_nonzero) {
                                        out_ctx.kern_class_tables.push_back(std::move(kcs));
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    std::sort(out_ctx.kern_pairs.begin(), out_ctx.kern_pairs.end(),
              [](const FontShapingContext::KernPair& a, const FontShapingContext::KernPair& b) {
                  return a.key < b.key;
              });

    /* GSUB Default Substitutions (CSS Fonts 3 §7.1 / OpenType 1.9):
       SingleSubst (LookupType 1) for Arabic joining ('init','medi','fina','isol') and default
       always-on features ('ccmp','rlig','liga','clig','calt','mark','mkmk'), plus LigatureSubst
       (LookupType 4) for 'liga','rlig','clig'. */
    const uint8_t* sp = nullptr;
    size_t sl = 0U;
    if (find_sfnt_tbl(sfnt_bytes, sfnt_len, "GSUB", sp, sl) && sl >= 10U) {
        const uint16_t fl_off = r_be16(sp + 6U);
        const uint16_t ll_off = r_be16(sp + 8U);
        if (fl_off + 2U <= sl && ll_off + 2U <= sl) {
            const uint16_t fcnt = r_be16(sp + fl_off);
            const uint16_t lcnt = r_be16(sp + ll_off);
            for (uint16_t fi = 0U; fi < fcnt && fl_off + 2U + static_cast<size_t>(fi + 1U) * 6U <= sl; ++fi) {
                constexpr size_t kGsubTagBytes = 4U;
                const uint8_t* fr = sp + fl_off + 2U + static_cast<size_t>(fi) * 6U;
                const bool is_liga = (std::memcmp(fr, "liga", kGsubTagBytes) == 0 ||
                                      std::memcmp(fr, "rlig", kGsubTagBytes) == 0 ||
                                      std::memcmp(fr, "clig", kGsubTagBytes) == 0);
                const bool is_default_single = (std::memcmp(fr, "ccmp", kGsubTagBytes) == 0 ||
                                                std::memcmp(fr, "rlig", kGsubTagBytes) == 0 ||
                                                std::memcmp(fr, "liga", kGsubTagBytes) == 0 ||
                                                std::memcmp(fr, "clig", kGsubTagBytes) == 0 ||
                                                std::memcmp(fr, "calt", kGsubTagBytes) == 0 ||
                                                std::memcmp(fr, "mark", kGsubTagBytes) == 0 ||
                                                std::memcmp(fr, "mkmk", kGsubTagBytes) == 0);
                const bool is_ctx = (std::memcmp(fr, "init", kGsubTagBytes) == 0 ||
                                     std::memcmp(fr, "medi", kGsubTagBytes) == 0 ||
                                     std::memcmp(fr, "fina", kGsubTagBytes) == 0 ||
                                     std::memcmp(fr, "isol", kGsubTagBytes) == 0);
                if (!is_liga && !is_default_single && !is_ctx) continue;
                const size_t f_tbl = fl_off + r_be16(fr + 4U);
                if (f_tbl + 4U > sl) continue;
                const uint16_t lc = r_be16(sp + f_tbl + 2U);
                for (uint16_t li = 0U; li < lc && f_tbl + 4U + static_cast<size_t>(li + 1U) * 2U <= sl; ++li) {
                    const uint16_t lidx = r_be16(sp + f_tbl + 4U + static_cast<size_t>(li) * 2U);
                    if (lidx >= lcnt || ll_off + 2U + static_cast<size_t>(lidx + 1U) * 2U > sl) continue;
                    const size_t lk_off = ll_off + r_be16(sp + ll_off + 2U + static_cast<size_t>(lidx) * 2U);
                    if (lk_off + 6U > sl) continue;
                    constexpr uint16_t kGsubSingleSubst = 1U;
                    constexpr uint16_t kGsubLigatureSubst = 4U;
                    constexpr uint16_t kGsubExtensionSubst = 7U;
                    constexpr uint16_t kGsubExtensionFormat1 = 1U;
                    const uint16_t lk_type = r_be16(sp + lk_off);
                    const uint16_t sc = r_be16(sp + lk_off + 4U);
                    auto resolve_gsub_sub = [&](uint16_t si, uint16_t want_type, size_t& out_sub) noexcept -> bool {
                        size_t sub = lk_off + r_be16(sp + lk_off + 6U + static_cast<size_t>(si) * 2U);
                        if (lk_type == kGsubExtensionSubst) {
                            if (sub + 8U > sl) return false;
                            if (r_be16(sp + sub) != kGsubExtensionFormat1 ||
                                r_be16(sp + sub + 2U) != want_type) {
                                return false;
                            }
                            const uint32_t ext_off = r_be32(sp + sub + 4U);
                            if (static_cast<size_t>(ext_off) > sl - sub) return false;
                            sub += static_cast<size_t>(ext_off);
                        } else if (lk_type != want_type) {
                            return false;
                        }
                        out_sub = sub;
                        return true;
                    };
                    if ((is_ctx || is_default_single) &&
                        (lk_type == kGsubSingleSubst || lk_type == kGsubExtensionSubst)) {
                        for (uint16_t si = 0U; si < sc && lk_off + 6U + static_cast<size_t>(si + 1U) * 2U <= sl; ++si) {
                            size_t sub = 0U;
                            if (!resolve_gsub_sub(si, kGsubSingleSubst, sub)) continue;
                            if (sub + 6U > sl) continue;
                            const uint16_t sfmt = r_be16(sp + sub);
                            const uint16_t cov_off = r_be16(sp + sub + 2U);
                            if (sub + cov_off >= sl) continue;
                            const auto cov = read_coverage(sp + sub + cov_off, sl - (sub + cov_off));
                            if (sfmt == 1U) {
                                const int16_t delta = r_bes16(sp + sub + 4U);
                                for (const uint16_t gid : cov) {
                                    FontShapingContext::SingleSubst ss{};
                                    ss.from_gid = gid;
                                    ss.to_gid = static_cast<uint16_t>(static_cast<int32_t>(gid) + delta);
                                    std::memcpy(ss.feature_tag, fr, 4U);
                                    out_ctx.single_substs.push_back(ss);
                                }
                            } else if (sfmt == 2U && sub + 6U + cov.size() * 2U <= sl) {
                                const uint16_t gc = r_be16(sp + sub + 4U);
                                const size_t m = std::min<size_t>(gc, cov.size());
                                for (size_t gi = 0U; gi < m; ++gi) {
                                    FontShapingContext::SingleSubst ss{};
                                    ss.from_gid = cov[gi];
                                    ss.to_gid = r_be16(sp + sub + 6U + gi * 2U);
                                    std::memcpy(ss.feature_tag, fr, 4U);
                                    out_ctx.single_substs.push_back(ss);
                                }
                            }
                        }
                        if (lk_type == kGsubSingleSubst) continue;
                    }
                    if (!is_liga || (lk_type != kGsubLigatureSubst && lk_type != kGsubExtensionSubst)) continue;
                    for (uint16_t si = 0U; si < sc && lk_off + 6U + static_cast<size_t>(si + 1U) * 2U <= sl; ++si) {
                        size_t sub = 0U;
                        if (!resolve_gsub_sub(si, kGsubLigatureSubst, sub)) continue;
                        if (sub + 6U > sl || r_be16(sp + sub) != 1U) continue;
                        const uint16_t cov_off = r_be16(sp + sub + 2U);
                        if (sub + cov_off >= sl) continue;
                        const auto cov = read_coverage(sp + sub + cov_off, sl - (sub + cov_off));
                        const uint16_t lsc = r_be16(sp + sub + 4U);
                        for (uint16_t lsi = 0U; lsi < lsc && lsi < cov.size() && sub + 6U + static_cast<size_t>(lsi + 1U) * 2U <= sl; ++lsi) {
                            const size_t lset = sub + r_be16(sp + sub + 6U + static_cast<size_t>(lsi) * 2U);
                            if (lset + 2U > sl) continue;
                            const uint16_t lgc = r_be16(sp + lset);
                            for (uint16_t k = 0U; k < lgc && lset + 2U + static_cast<size_t>(k + 1U) * 2U <= sl; ++k) {
                                const size_t lo = lset + r_be16(sp + lset + 2U + static_cast<size_t>(k) * 2U);
                                if (lo + 4U > sl) continue;
                                const uint16_t lig_g = r_be16(sp + lo);
                                const uint16_t comp_cnt = r_be16(sp + lo + 2U);
                                if (comp_cnt < 2U || lo + 4U + static_cast<size_t>(comp_cnt - 1U) * 2U > sl) {
                                    continue;
                                }
                                FontShapingContext::LigatureEntry le;
                                le.first_glyph = cov[lsi];
                                le.lig_glyph = lig_g;
                                for (uint16_t ci = 0U; ci + 1U < comp_cnt; ++ci) {
                                    le.comp_glyphs.push_back(r_be16(sp + lo + 4U + static_cast<size_t>(ci) * 2U));
                                }
                                out_ctx.ligatures.push_back(std::move(le));
                            }
                        }
                    }
                }
            }
        }
    }
    std::sort(out_ctx.ligatures.begin(), out_ctx.ligatures.end(),
              [](const FontShapingContext::LigatureEntry& a,
                 const FontShapingContext::LigatureEntry& b) {
                  return a.comp_glyphs.size() > b.comp_glyphs.size();
              });
    parse_fvar_avar_hvar(sfnt_bytes, sfnt_len, out_ctx.hvar);
    parse_gvar_table(sfnt_bytes, sfnt_len, out_ctx.hvar, out_ctx.gvar);
    out_ctx.valid = true;
}

int16_t lookup_kern_delta(const FontShapingContext& ctx,
                          uint16_t left_gid,
                          uint16_t right_gid) noexcept {
    if (!ctx.kern_pairs.empty()) {
        const uint32_t target = (static_cast<uint32_t>(left_gid) << 16U) | right_gid;
        auto it = std::lower_bound(
            ctx.kern_pairs.begin(), ctx.kern_pairs.end(), target,
            [](const FontShapingContext::KernPair& p, uint32_t k) { return p.key < k; });
        if (it != ctx.kern_pairs.end() && it->key == target) return it->value;
    }
    for (const auto& kcs : ctx.kern_class_tables) {
        if (!std::binary_search(kcs.coverage_sorted.begin(), kcs.coverage_sorted.end(), left_gid)) {
            continue;
        }
        const uint16_t c1 = lookup_compact_class_def(kcs.class1, left_gid);
        const uint16_t c2 = lookup_compact_class_def(kcs.class2, right_gid);
        if (c1 < kcs.class1_count && c2 < kcs.class2_count) {
            const int16_t dx = kcs.deltas[static_cast<size_t>(c1) * kcs.class2_count + c2];
            if (dx != 0) return dx;
        }
    }
    return 0;
}

float lookup_hvar_advance_delta(const FontShapingContext& ctx,
                                uint16_t gid,
                                float font_size_px,
                                uint16_t font_weight) noexcept {
    const auto& hv = ctx.hvar;
    if (!hv.valid || hv.axes.empty()) return 0.0F;

    constexpr size_t kStackAxisMax = 64U;
    float norm_coords[kStackAxisMax]{};
    bool any_nonzero = false;
    const size_t n_axes = compute_var_norm_coords(
        hv, font_size_px, font_weight, norm_coords, kStackAxisMax, any_nonzero);
    if (!any_nonzero) return 0.0F;

    uint16_t outer_i = 0U;
    uint16_t inner_i = gid;
    if (hv.has_adv_map && !hv.adv_map_outer_inner.empty()) {
        const size_t midx = std::min<size_t>(gid, hv.adv_map_outer_inner.size() - 1U);
        const uint32_t packed = hv.adv_map_outer_inner[midx];
        outer_i = static_cast<uint16_t>(packed >> 16U);
        inner_i = static_cast<uint16_t>(packed & 0xFFFFU);
    }
    if (outer_i >= hv.item_data.size()) return 0.0F;
    const auto& ivd = hv.item_data[outer_i];
    if (inner_i >= ivd.item_count || ivd.region_indices.empty()) return 0.0F;

    const size_t row_base = static_cast<size_t>(inner_i) * ivd.region_indices.size();
    float total_delta = 0.0F;
    for (size_t k = 0U; k < ivd.region_indices.size(); ++k) {
        const uint16_t ridx = ivd.region_indices[k];
        if (ridx >= hv.region_count) continue;
        const int32_t dval = ivd.deltas[row_base + k];
        if (dval == 0) continue;
        float scalar = 1.0F;
        const size_t rbase = static_cast<size_t>(ridx) * hv.region_axis_count;
        for (size_t a = 0U; a < n_axes && a < hv.region_axis_count; ++a) {
            const auto& ra = hv.regions[rbase + a];
            const float c = norm_coords[a];
            if (ra.peak_coord == 0.0F || c == ra.peak_coord) {
                continue;
            }
            if (c <= ra.start_coord || c >= ra.end_coord) {
                scalar = 0.0F;
                break;
            }
            if (c < ra.peak_coord) {
                scalar *= (c - ra.start_coord) / (ra.peak_coord - ra.start_coord);
            } else {
                scalar *= (ra.end_coord - c) / (ra.end_coord - ra.peak_coord);
            }
        }
        if (scalar != 0.0F) {
            total_delta += static_cast<float>(dval) * scalar;
        }
    }
    return total_delta;
}

bool apply_gvar_glyph_deltas(const FontShapingContext& ctx,
                             uint16_t gid,
                             float font_size_px,
                             uint16_t font_weight,
                             const std::vector<uint16_t>& end_pts,
                             const std::vector<int32_t>& in_xs,
                             const std::vector<int32_t>& in_ys,
                             std::vector<float>& out_fx,
                             std::vector<float>& out_fy) {
    const auto& gv = ctx.gvar;
    const size_t npts = in_xs.size();
    if (!gv.valid || npts == 0U || in_ys.size() != npts || gid >= gv.glyph_count ||
        ctx.hvar.axes.size() != gv.axis_count) {
        return false;
    }
    const uint32_t g_start = gv.glyph_offsets[gid];
    const uint32_t g_end = gv.glyph_offsets[static_cast<size_t>(gid) + 1U];
    if (g_end <= g_start + 4U || static_cast<size_t>(g_end) > gv.glyph_data.size()) {
        return false;
    }

    constexpr size_t kStackAxisMax = 64U;
    float norm_coords[kStackAxisMax]{};
    bool any_nonzero = false;
    const size_t n_axes = compute_var_norm_coords(
        ctx.hvar, font_size_px, font_weight, norm_coords, kStackAxisMax, any_nonzero);
    if (!any_nonzero || n_axes != gv.axis_count) return false;

    const uint8_t* gd = gv.glyph_data.data() + g_start;
    const size_t glen = static_cast<size_t>(g_end - g_start);
    constexpr uint16_t kSharedPointNumbersBit = 0x8000U;
    constexpr uint16_t kTupleCountMask = 0x0FFFU;
    constexpr uint16_t kEmbeddedPeakTupleBit = 0x8000U;
    constexpr uint16_t kIntermediateRegionBit = 0x4000U;
    constexpr uint16_t kPrivatePointNumbersBit = 0x2000U;
    constexpr uint16_t kTupleIndexMask = 0x0FFFU;
    constexpr float kF2Dot14Divisor = 16384.0F;
    constexpr size_t kPhantomPointCount = 4U;

    const uint16_t tv_raw = r_be16(gd);
    const bool has_shared_pts = ((tv_raw & kSharedPointNumbersBit) != 0U);
    const uint16_t tuple_cnt = static_cast<uint16_t>(tv_raw & kTupleCountMask);
    const uint16_t data_off = r_be16(gd + 2U);
    if (tuple_cnt == 0U || static_cast<size_t>(data_off) > glen) return false;

    size_t hdr_pos = 4U;
    size_t ser_pos = data_off;
    bool shared_all_pts = true;
    std::vector<uint16_t> shared_pts;
    if (has_shared_pts) {
        if (!decode_gvar_packed_points(gd, glen, ser_pos, shared_all_pts, shared_pts)) {
            return false;
        }
    }

    std::vector<float> acc_dx(npts, 0.0F);
    std::vector<float> acc_dy(npts, 0.0F);
    const size_t total_glyph_pts = npts + kPhantomPointCount;
    bool modified = false;

    for (uint16_t ti = 0U; ti < tuple_cnt; ++ti) {
        if (hdr_pos + 4U > data_off) break;
        const uint16_t var_sz = r_be16(gd + hdr_pos);
        const uint16_t tidx_raw = r_be16(gd + hdr_pos + 2U);
        hdr_pos += 4U;

        const bool embedded_peak = ((tidx_raw & kEmbeddedPeakTupleBit) != 0U);
        const bool has_inter = ((tidx_raw & kIntermediateRegionBit) != 0U);
        const bool private_pts = ((tidx_raw & kPrivatePointNumbersBit) != 0U);
        const uint16_t shared_idx = static_cast<uint16_t>(tidx_raw & kTupleIndexMask);

        float peak_buf[kStackAxisMax]{};
        float start_buf[kStackAxisMax]{};
        float end_buf[kStackAxisMax]{};
        bool peak_ok = true;
        if (embedded_peak) {
            if (hdr_pos + n_axes * 2U > data_off) break;
            for (size_t a = 0U; a < n_axes; ++a) {
                peak_buf[a] = static_cast<float>(r_bes16(gd + hdr_pos)) / kF2Dot14Divisor;
                hdr_pos += 2U;
            }
        } else if (shared_idx < gv.shared_tuple_count) {
            const size_t sb = static_cast<size_t>(shared_idx) * n_axes;
            for (size_t a = 0U; a < n_axes; ++a) peak_buf[a] = gv.shared_tuples[sb + a];
        } else {
            peak_ok = false;
        }
        if (has_inter) {
            if (hdr_pos + n_axes * 4U > data_off) break;
            for (size_t a = 0U; a < n_axes; ++a) {
                start_buf[a] = static_cast<float>(r_bes16(gd + hdr_pos)) / kF2Dot14Divisor;
                hdr_pos += 2U;
            }
            for (size_t a = 0U; a < n_axes; ++a) {
                end_buf[a] = static_cast<float>(r_bes16(gd + hdr_pos)) / kF2Dot14Divisor;
                hdr_pos += 2U;
            }
        }

        const size_t tuple_ser_start = ser_pos;
        const size_t tuple_ser_end = tuple_ser_start + var_sz;
        if (tuple_ser_end > glen) break;
        ser_pos = tuple_ser_end;
        if (!peak_ok || var_sz == 0U) continue;

        /* OpenType 1.9 §gvar tuple scalar computation */
        float scalar = 1.0F;
        for (size_t a = 0U; a < n_axes; ++a) {
            const float p = peak_buf[a];
            const float c = norm_coords[a];
            if (p == 0.0F) continue;
            if (has_inter) {
                const float st = start_buf[a];
                const float en = end_buf[a];
                if (c < st || c > en) { scalar = 0.0F; break; }
                if (c < p) {
                    scalar *= (p > st) ? ((c - st) / (p - st)) : 1.0F;
                } else if (c > p) {
                    scalar *= (en > p) ? ((en - c) / (en - p)) : 1.0F;
                }
            } else {
                if (c == 0.0F || (c < 0.0F && p > 0.0F) || (c > 0.0F && p < 0.0F)) {
                    scalar = 0.0F;
                    break;
                }
                if (std::fabs(c) > std::fabs(p)) {
                    scalar = 0.0F;
                    break;
                }
                scalar *= c / p;
            }
        }
        if (scalar == 0.0F) continue;

        size_t tpos = tuple_ser_start;
        bool use_all = shared_all_pts;
        std::vector<uint16_t> priv_pts;
        const std::vector<uint16_t>* pts_ptr = &shared_pts;
        if (private_pts) {
            if (!decode_gvar_packed_points(gd, tuple_ser_end, tpos, use_all, priv_pts)) continue;
            pts_ptr = &priv_pts;
        }
        const size_t delta_cnt = use_all ? total_glyph_pts : pts_ptr->size();
        std::vector<int32_t> dx_raw, dy_raw;
        if (!decode_gvar_packed_deltas(gd, tuple_ser_end, tpos, delta_cnt, dx_raw) ||
            !decode_gvar_packed_deltas(gd, tuple_ser_end, tpos, delta_cnt, dy_raw)) {
            continue;
        }
        if (use_all) {
            for (size_t i = 0U; i < npts; ++i) {
                acc_dx[i] += static_cast<float>(dx_raw[i]) * scalar;
                acc_dy[i] += static_cast<float>(dy_raw[i]) * scalar;
            }
        } else {
            std::vector<uint8_t> touched(npts, 0U);
            std::vector<float> tdx(npts, 0.0F);
            std::vector<float> tdy(npts, 0.0F);
            for (size_t k = 0U; k < pts_ptr->size(); ++k) {
                const uint16_t pi = (*pts_ptr)[k];
                if (pi < npts) {
                    touched[pi] = 1U;
                    tdx[pi] = static_cast<float>(dx_raw[k]);
                    tdy[pi] = static_cast<float>(dy_raw[k]);
                }
            }
            size_t cstart = 0U;
            for (const uint16_t cend_u16 : end_pts) {
                const size_t cend = cend_u16;
                if (cend < cstart || cend >= npts) break;
                iup_contour_axis(cstart, cend, in_xs, touched, tdx);
                iup_contour_axis(cstart, cend, in_ys, touched, tdy);
                cstart = cend + 1U;
            }
            for (size_t i = 0U; i < npts; ++i) {
                acc_dx[i] += tdx[i] * scalar;
                acc_dy[i] += tdy[i] * scalar;
            }
        }
        modified = true;
    }

    if (!modified) return false;
    out_fx.resize(npts);
    out_fy.resize(npts);
    for (size_t i = 0U; i < npts; ++i) {
        out_fx[i] = static_cast<float>(in_xs[i]) + acc_dx[i];
        out_fy[i] = static_cast<float>(in_ys[i]) + acc_dy[i];
    }
    return true;
}

void apply_gsub_ligatures(const FontShapingContext& ctx, std::vector<uint16_t>& gids) {
    if (ctx.ligatures.empty() || gids.size() < 2U) return;
    std::vector<uint16_t> out;
    out.reserve(gids.size());
    size_t i = 0U;
    while (i < gids.size()) {
        bool matched = false;
        for (const auto& lig : ctx.ligatures) {
            if (lig.first_glyph != gids[i] || i + 1U + lig.comp_glyphs.size() > gids.size()) {
                continue;
            }
            bool all_ok = true;
            for (size_t k = 0U; k < lig.comp_glyphs.size(); ++k) {
                if (gids[i + 1U + k] != lig.comp_glyphs[k]) {
                    all_ok = false;
                    break;
                }
            }
            if (all_ok) {
                out.push_back(lig.lig_glyph);
                i += 1U + lig.comp_glyphs.size();
                matched = true;
                break;
            }
        }
        if (!matched) out.push_back(gids[i++]);
    }
    gids = std::move(out);
}

uint16_t lookup_gsub_feature_single(const FontShapingContext& ctx,
                                    uint16_t gid,
                                    const char tag[4]) noexcept {
    for (const auto& ss : ctx.single_substs) {
        if (ss.from_gid == gid && std::memcmp(ss.feature_tag, tag, 4U) == 0) {
            return ss.to_gid;
        }
    }
    return gid;
}

/* OpenType 1.9 GPOS Extended Positioning: LookupType 3 (Cursive), 4 (MarkToBase), 6 (MarkToMark). */
struct GposAnchor {
    int16_t x = 0;
    int16_t y = 0;
    bool valid = false;
};

struct GposMarkRecord {
    uint16_t glyph_id = 0U;
    uint16_t mark_class = 0U;
    GposAnchor anchor{};
};

struct GposBaseRecord {
    uint16_t glyph_id = 0U;
    std::vector<GposAnchor> class_anchors;
};

struct GposMarkAttachSubtable {
    uint16_t class_count = 0U;
    std::vector<GposMarkRecord> marks;
    std::vector<GposBaseRecord> bases;
};

struct GposCursiveEntry {
    uint16_t glyph_id = 0U;
    GposAnchor entry{};
    GposAnchor exit{};
};

struct GposCursiveSubtable {
    std::vector<GposCursiveEntry> entries;
};

struct GposExtendedTable {
    std::vector<GposCursiveSubtable> cursive_tables;
    std::vector<GposMarkAttachSubtable> mark_to_base_tables;
    std::vector<GposMarkAttachSubtable> mark_to_mark_tables;
    bool valid = false;
};

namespace {

constexpr uint16_t kGposExtensionLookupType = 9U;
constexpr uint16_t kGposSubtableFormat1 = 1U;
constexpr size_t kGposHeaderMinBytes = 10U;
constexpr size_t kGposFeatureRecBytes = 6U;
constexpr size_t kGposLookupHdrBytes = 6U;
constexpr size_t kGposExtSubHdrBytes = 8U;
constexpr size_t kGposAnchorMinBytes = 6U;
constexpr size_t kGposCursiveHdrBytes = 6U;
constexpr size_t kGposCursiveRecBytes = 4U;
constexpr size_t kGposMarkAttachHdrBytes = 12U;
constexpr size_t kGposMarkRecBytes = 4U;
constexpr uint16_t kGposMaxAnchorFormat = 3U;
constexpr uint16_t kGposMaxSubtableRecords = 32768U;
constexpr size_t kGposMaxMarkClasses = 512U;
constexpr size_t kGposHdrFeatureListOff = 6U;
constexpr size_t kGposHdrLookupListOff = 8U;
constexpr size_t kGposFeatureTagBytes = 4U;
constexpr size_t kGposFeatureTblOff = 4U;
constexpr size_t kGposFeatureTblMinBytes = 4U;
constexpr size_t kGposFeatureLookupCntOff = 2U;
constexpr size_t kGposFeatureLookupListOff = 4U;
constexpr size_t kGposLookupSubtableCntOff = 4U;
constexpr size_t kGposExtTypeOff = 2U;
constexpr size_t kGposExtOffsetOff = 4U;

GposAnchor read_gpos_anchor(const uint8_t* gp, size_t gl, size_t anchor_off) noexcept {
    GposAnchor a{};
    if (anchor_off == 0U || anchor_off + kGposAnchorMinBytes > gl) return a;
    const uint16_t fmt = r_be16(gp + anchor_off);
    if (fmt < 1U || fmt > kGposMaxAnchorFormat) return a;
    a.x = r_bes16(gp + anchor_off + 2U);
    a.y = r_bes16(gp + anchor_off + 4U);
    a.valid = true;
    return a;
}

bool parse_gpos_mark_attach_subtable(const uint8_t* gp,
                                     size_t gl,
                                     size_t sub,
                                     GposMarkAttachSubtable& out_st) {
    if (sub + kGposMarkAttachHdrBytes > gl) return false;
    const uint16_t fmt = r_be16(gp + sub);
    if (fmt != kGposSubtableFormat1) return false;

    constexpr size_t kGposMarkCovOff = 2U;
    constexpr size_t kGposBaseCovOff = 4U;
    constexpr size_t kGposClassCntOff = 6U;
    constexpr size_t kGposMarkArrOff = 8U;
    constexpr size_t kGposBaseArrOff = 10U;
    const uint16_t mark_cov_rel = r_be16(gp + sub + kGposMarkCovOff);
    const uint16_t base_cov_rel = r_be16(gp + sub + kGposBaseCovOff);
    const uint16_t class_cnt = r_be16(gp + sub + kGposClassCntOff);
    const uint16_t mark_arr_rel = r_be16(gp + sub + kGposMarkArrOff);
    const uint16_t base_arr_rel = r_be16(gp + sub + kGposBaseArrOff);
    if (class_cnt == 0U || class_cnt > kGposMaxMarkClasses ||
        sub + mark_cov_rel >= gl || sub + base_cov_rel >= gl ||
        sub + mark_arr_rel + 2U > gl || sub + base_arr_rel + 2U > gl) {
        return false;
    }

    const auto mark_cov = read_coverage(gp + sub + mark_cov_rel, gl - (sub + mark_cov_rel));
    const auto base_cov = read_coverage(gp + sub + base_cov_rel, gl - (sub + base_cov_rel));
    const size_t mark_arr = sub + mark_arr_rel;
    const size_t base_arr = sub + base_arr_rel;
    const uint16_t mark_cnt = r_be16(gp + mark_arr);
    const uint16_t base_cnt = r_be16(gp + base_arr);
    if (mark_cnt == 0U || base_cnt == 0U ||
        mark_cnt > kGposMaxSubtableRecords || base_cnt > kGposMaxSubtableRecords) {
        return false;
    }

    const size_t eff_marks = std::min<size_t>(mark_cnt, mark_cov.size());
    const size_t eff_bases = std::min<size_t>(base_cnt, base_cov.size());
    if (mark_arr + 2U + eff_marks * kGposMarkRecBytes > gl) return false;
    const size_t base_stride = static_cast<size_t>(class_cnt) * 2U;
    if (eff_bases > (gl - (base_arr + 2U)) / base_stride) return false;

    out_st = GposMarkAttachSubtable{};
    out_st.class_count = class_cnt;
    out_st.marks.reserve(eff_marks);
    for (size_t i = 0U; i < eff_marks; ++i) {
        const size_t ro = mark_arr + 2U + i * kGposMarkRecBytes;
        const uint16_t mc = r_be16(gp + ro);
        const uint16_t a_rel = r_be16(gp + ro + 2U);
        if (mc >= class_cnt || a_rel == 0U) continue;
        const GposAnchor anc = read_gpos_anchor(gp, gl, mark_arr + a_rel);
        if (!anc.valid) continue;
        out_st.marks.push_back(GposMarkRecord{mark_cov[i], mc, anc});
    }

    out_st.bases.reserve(eff_bases);
    for (size_t i = 0U; i < eff_bases; ++i) {
        const size_t bo = base_arr + 2U + i * base_stride;
        GposBaseRecord br{};
        br.glyph_id = base_cov[i];
        br.class_anchors.resize(class_cnt);
        bool any_valid = false;
        for (uint16_t c = 0U; c < class_cnt; ++c) {
            const uint16_t a_rel = r_be16(gp + bo + static_cast<size_t>(c) * 2U);
            if (a_rel != 0U) {
                const GposAnchor anc = read_gpos_anchor(gp, gl, base_arr + a_rel);
                if (anc.valid) {
                    br.class_anchors[c] = anc;
                    any_valid = true;
                }
            }
        }
        if (any_valid) {
            out_st.bases.push_back(std::move(br));
        }
    }

    if (out_st.marks.empty() || out_st.bases.empty()) return false;
    std::sort(out_st.marks.begin(), out_st.marks.end(),
              [](const GposMarkRecord& a, const GposMarkRecord& b) noexcept {
                  return a.glyph_id < b.glyph_id;
              });
    std::sort(out_st.bases.begin(), out_st.bases.end(),
              [](const GposBaseRecord& a, const GposBaseRecord& b) noexcept {
                  return a.glyph_id < b.glyph_id;
              });
    return true;
}

bool parse_gpos_cursive_subtable(const uint8_t* gp,
                                 size_t gl,
                                 size_t sub,
                                 GposCursiveSubtable& out_st) {
    if (sub + kGposCursiveHdrBytes > gl) return false;
    const uint16_t fmt = r_be16(gp + sub);
    if (fmt != kGposSubtableFormat1) return false;

    const uint16_t cov_rel = r_be16(gp + sub + 2U);
    const uint16_t ee_cnt = r_be16(gp + sub + 4U);
    if (ee_cnt == 0U || ee_cnt > kGposMaxSubtableRecords || sub + cov_rel >= gl) {
        return false;
    }
    const auto cov = read_coverage(gp + sub + cov_rel, gl - (sub + cov_rel));
    const size_t eff = std::min<size_t>(ee_cnt, cov.size());
    if (sub + kGposCursiveHdrBytes + eff * kGposCursiveRecBytes > gl) return false;

    out_st = GposCursiveSubtable{};
    out_st.entries.reserve(eff);
    for (size_t i = 0U; i < eff; ++i) {
        const size_t ro = sub + kGposCursiveHdrBytes + i * kGposCursiveRecBytes;
        const uint16_t entry_rel = r_be16(gp + ro);
        const uint16_t exit_rel = r_be16(gp + ro + 2U);
        GposCursiveEntry ce{};
        ce.glyph_id = cov[i];
        if (entry_rel != 0U) ce.entry = read_gpos_anchor(gp, gl, sub + entry_rel);
        if (exit_rel != 0U) ce.exit = read_gpos_anchor(gp, gl, sub + exit_rel);
        if (ce.entry.valid || ce.exit.valid) {
            out_st.entries.push_back(ce);
        }
    }
    if (out_st.entries.empty()) return false;
    std::sort(out_st.entries.begin(), out_st.entries.end(),
              [](const GposCursiveEntry& a, const GposCursiveEntry& b) noexcept {
                  return a.glyph_id < b.glyph_id;
              });
    return true;
}

bool lookup_mark_attach_list(const std::vector<GposMarkAttachSubtable>& tables,
                             uint16_t base_gid,
                             uint16_t mark_gid,
                             int16_t& out_dx_units,
                             int16_t& out_dy_units) noexcept {
    for (const GposMarkAttachSubtable& st : tables) {
        const auto mit = std::lower_bound(
            st.marks.begin(), st.marks.end(), mark_gid,
            [](const GposMarkRecord& rec, uint16_t g) noexcept { return rec.glyph_id < g; });
        if (mit == st.marks.end() || mit->glyph_id != mark_gid || !mit->anchor.valid) continue;
        const auto bit = std::lower_bound(
            st.bases.begin(), st.bases.end(), base_gid,
            [](const GposBaseRecord& rec, uint16_t g) noexcept { return rec.glyph_id < g; });
        if (bit == st.bases.end() || bit->glyph_id != base_gid) continue;
        if (mit->mark_class >= bit->class_anchors.size()) continue;
        const GposAnchor& banc = bit->class_anchors[mit->mark_class];
        if (!banc.valid) continue;
        out_dx_units = static_cast<int16_t>(banc.x - mit->anchor.x);
        out_dy_units = static_cast<int16_t>(banc.y - mit->anchor.y);
        return true;
    }
    return false;
}

} /* namespace */

GposExtendedTable* create_gpos_extended_table(const uint8_t* sfnt_bytes, size_t sfnt_len) {
    const uint8_t* gp = nullptr;
    size_t gl = 0U;
    if (!find_sfnt_tbl(sfnt_bytes, sfnt_len, "GPOS", gp, gl) || gl < kGposHeaderMinBytes) {
        return nullptr;
    }
    const uint16_t fl_off = r_be16(gp + kGposHdrFeatureListOff);
    const uint16_t ll_off = r_be16(gp + kGposHdrLookupListOff);
    if (fl_off + 2U > gl || ll_off + 2U > gl) return nullptr;

    const uint16_t fcnt = r_be16(gp + fl_off);
    const uint16_t lcnt = r_be16(gp + ll_off);
    std::vector<uint16_t> seen_lookups;
    auto tbl = std::unique_ptr<GposExtendedTable>(new (std::nothrow) GposExtendedTable());
    if (tbl == nullptr) return nullptr;

    for (uint16_t fi = 0U;
         fi < fcnt && fl_off + 2U + static_cast<size_t>(fi + 1U) * kGposFeatureRecBytes <= gl;
         ++fi) {
        const uint8_t* fr = gp + fl_off + 2U + static_cast<size_t>(fi) * kGposFeatureRecBytes;
        const bool is_curs = (std::memcmp(fr, "curs", kGposFeatureTagBytes) == 0);
        const bool is_mark = (std::memcmp(fr, "mark", kGposFeatureTagBytes) == 0);
        const bool is_mkmk = (std::memcmp(fr, "mkmk", kGposFeatureTagBytes) == 0);
        if (!is_curs && !is_mark && !is_mkmk) continue;

        const size_t f_tbl = fl_off + r_be16(fr + kGposFeatureTblOff);
        if (f_tbl + kGposFeatureTblMinBytes > gl) continue;
        const uint16_t lc = r_be16(gp + f_tbl + kGposFeatureLookupCntOff);
        for (uint16_t li = 0U;
             li < lc && f_tbl + kGposFeatureLookupListOff + static_cast<size_t>(li + 1U) * 2U <= gl;
             ++li) {
            const uint16_t lidx =
                r_be16(gp + f_tbl + kGposFeatureLookupListOff + static_cast<size_t>(li) * 2U);
            if (lidx >= lcnt || ll_off + 2U + static_cast<size_t>(lidx + 1U) * 2U > gl) continue;
            if (std::find(seen_lookups.begin(), seen_lookups.end(), lidx) != seen_lookups.end()) {
                continue;
            }
            seen_lookups.push_back(lidx);

            const size_t lk_off = ll_off + r_be16(gp + ll_off + 2U + static_cast<size_t>(lidx) * 2U);
            if (lk_off + kGposLookupHdrBytes > gl) continue;
            const uint16_t lk_type = r_be16(gp + lk_off);
            const uint16_t sc = r_be16(gp + lk_off + kGposLookupSubtableCntOff);
            for (uint16_t si = 0U;
                 si < sc && lk_off + kGposLookupHdrBytes + static_cast<size_t>(si + 1U) * 2U <= gl;
                 ++si) {
                size_t sub = lk_off + r_be16(gp + lk_off + kGposLookupHdrBytes + static_cast<size_t>(si) * 2U);
                uint16_t eff_type = lk_type;
                if (lk_type == kGposExtensionLookupType) {
                    if (sub + kGposExtSubHdrBytes > gl) continue;
                    if (r_be16(gp + sub) != kGposSubtableFormat1) continue;
                    eff_type = r_be16(gp + sub + kGposExtTypeOff);
                    const uint32_t ext_off = r_be32(gp + sub + kGposExtOffsetOff);
                    if (static_cast<size_t>(ext_off) > gl - sub) continue;
                    sub += static_cast<size_t>(ext_off);
                }
                if (eff_type == static_cast<uint16_t>(GRAVITY_OT_GPOS_LOOKUP_CURSIVE)) {
                    GposCursiveSubtable cst{};
                    if (parse_gpos_cursive_subtable(gp, gl, sub, cst)) {
                        tbl->cursive_tables.push_back(std::move(cst));
                    }
                } else if (eff_type == static_cast<uint16_t>(GRAVITY_OT_GPOS_LOOKUP_MARK_TO_BASE)) {
                    GposMarkAttachSubtable mst{};
                    if (parse_gpos_mark_attach_subtable(gp, gl, sub, mst)) {
                        tbl->mark_to_base_tables.push_back(std::move(mst));
                    }
                } else if (eff_type == static_cast<uint16_t>(GRAVITY_OT_GPOS_LOOKUP_MARK_TO_MARK)) {
                    GposMarkAttachSubtable mst{};
                    if (parse_gpos_mark_attach_subtable(gp, gl, sub, mst)) {
                        tbl->mark_to_mark_tables.push_back(std::move(mst));
                    }
                }
            }
        }
    }

    if (tbl->cursive_tables.empty() && tbl->mark_to_base_tables.empty() &&
        tbl->mark_to_mark_tables.empty()) {
        return nullptr;
    }
    tbl->valid = true;
    return tbl.release();
}

void destroy_gpos_extended_table(GposExtendedTable* tbl) noexcept {
    delete tbl;
}

bool lookup_gpos_mark_to_base(const GposExtendedTable* tbl,
                              uint16_t base_gid,
                              uint16_t mark_gid,
                              int16_t& out_dx_units,
                              int16_t& out_dy_units) noexcept {
    out_dx_units = 0;
    out_dy_units = 0;
    if (tbl == nullptr || !tbl->valid) return false;
    return lookup_mark_attach_list(tbl->mark_to_base_tables, base_gid, mark_gid,
                                   out_dx_units, out_dy_units);
}

bool lookup_gpos_mark_to_mark(const GposExtendedTable* tbl,
                              uint16_t mark1_gid,
                              uint16_t mark2_gid,
                              int16_t& out_dx_units,
                              int16_t& out_dy_units) noexcept {
    out_dx_units = 0;
    out_dy_units = 0;
    if (tbl == nullptr || !tbl->valid) return false;
    return lookup_mark_attach_list(tbl->mark_to_mark_tables, mark1_gid, mark2_gid,
                                   out_dx_units, out_dy_units);
}

bool lookup_gpos_cursive(const GposExtendedTable* tbl,
                         uint16_t prev_gid,
                         uint16_t curr_gid,
                         int16_t& out_prev_exit_x,
                         int16_t& out_prev_exit_y,
                         int16_t& out_curr_entry_x,
                         int16_t& out_curr_entry_y) noexcept {
    out_prev_exit_x = 0;
    out_prev_exit_y = 0;
    out_curr_entry_x = 0;
    out_curr_entry_y = 0;
    if (tbl == nullptr || !tbl->valid) return false;
    for (const GposCursiveSubtable& st : tbl->cursive_tables) {
        const auto pit = std::lower_bound(
            st.entries.begin(), st.entries.end(), prev_gid,
            [](const GposCursiveEntry& e, uint16_t g) noexcept { return e.glyph_id < g; });
        if (pit == st.entries.end() || pit->glyph_id != prev_gid || !pit->exit.valid) continue;
        const auto cit = std::lower_bound(
            st.entries.begin(), st.entries.end(), curr_gid,
            [](const GposCursiveEntry& e, uint16_t g) noexcept { return e.glyph_id < g; });
        if (cit == st.entries.end() || cit->glyph_id != curr_gid || !cit->entry.valid) continue;
        out_prev_exit_x = pit->exit.x;
        out_prev_exit_y = pit->exit.y;
        out_curr_entry_x = cit->entry.x;
        out_curr_entry_y = cit->entry.y;
        return true;
    }
    return false;
}

} /* namespace gravity::codecs_internal */
#endif /* GRAVITY_HAVE_CODEC_FONT */
