#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

namespace gravity::codecs_internal {
namespace {

uint16_t read_le16_u(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8U));
}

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
        if (n == 0) {
            out = 0U;
            return true;
        }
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
        if (bit_cnt >= 16) {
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
        out = read_le16_u(data + byte_pos);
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

/* RFC 1951 §3.2.2: 32 KiB sliding LZ77 window + batched emit buffer for O(1)-heap streaming. */
constexpr size_t kDeflateWindowSize = 32768U;
constexpr size_t kDeflateWindowMask = kDeflateWindowSize - 1U;
constexpr size_t kDeflateEmitBatchSize = 4096U;

struct StreamingInflateSink {
    std::array<uint8_t, kDeflateWindowSize> window{};
    std::array<uint8_t, kDeflateEmitBatchSize> batch{};
    size_t win_pos = 0U;
    size_t batch_len = 0U;
    size_t total_out = 0U;
    size_t max_out = 0U;
    InflateEmitFn emit = nullptr;
    void* user_ctx = nullptr;

    bool flush() {
        if (batch_len == 0U) return true;
        const bool ok = (emit == nullptr) || emit(batch.data(), batch_len, user_ctx);
        batch_len = 0U;
        return ok;
    }

    bool push_byte(uint8_t b) {
        if (total_out >= max_out) return false;
        window[win_pos & kDeflateWindowMask] = b;
        ++win_pos;
        ++total_out;
        batch[batch_len++] = b;
        if (batch_len == kDeflateEmitBatchSize) return flush();
        return true;
    }

    bool push_bytes(const uint8_t* src, size_t n) {
        if (n > max_out - total_out) return false;
        for (size_t i = 0U; i < n; ++i) {
            if (!push_byte(src[i])) return false;
        }
        return true;
    }

    bool copy_match(size_t dist, size_t match_len) {
        if (dist == 0U || dist > kDeflateWindowSize || dist > total_out ||
            match_len > max_out - total_out) {
            return false;
        }
        for (size_t k = 0U; k < match_len; ++k) {
            const uint8_t b = window[(win_pos - dist) & kDeflateWindowMask];
            if (!push_byte(b)) return false;
        }
        return true;
    }
};

template <typename Sink>
bool decode_huff_block_sink(DeflateBitReader& br,
                            const HuffTable& lit_tree,
                            const HuffTable& dist_tree,
                            Sink& sink) {
    while (true) {
        uint16_t sym = 0U;
        if (!lit_tree.decode(br, sym)) return false;
        if (sym < 256U) {
            if (!sink.push_byte(static_cast<uint8_t>(sym))) return false;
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
            if (!sink.copy_match(dist, match_len)) return false;
        }
    }
}

struct VecInflateSink {
    std::vector<uint8_t>& out;
    size_t max_out = static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES);

    bool push_byte(uint8_t b) {
        if (out.size() >= max_out) return false;
        out.push_back(b);
        return true;
    }

    bool push_bytes(const uint8_t* src, size_t n) {
        if (n > max_out - out.size()) return false;
        out.insert(out.end(), src, src + n);
        return true;
    }

    bool copy_match(size_t dist, size_t match_len) {
        if (dist == 0U || dist > out.size() || match_len > max_out - out.size()) return false;
        for (size_t k = 0U; k < match_len; ++k) {
            out.push_back(out[out.size() - dist]);
        }
        return true;
    }
};

template <typename Sink>
GravityStatus inflate_deflate_raw_sink(const uint8_t* src, size_t len, Sink& sink) {
    if (src == nullptr || len == 0U) return GRAVITY_ERR_SYNTAX;
    DeflateBitReader br{src, len, 0U, 0U, 0};

    uint32_t bfinal = 0U;
    do {
        uint32_t btype = 0U;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) return GRAVITY_ERR_SYNTAX;
        if (btype == 0U) {
            uint16_t raw_len = 0U, raw_nlen = 0U;
            if (!br.read_aligned_u16_le(raw_len) || !br.read_aligned_u16_le(raw_nlen) ||
                static_cast<uint16_t>(raw_len ^ 0xFFFFU) != raw_nlen ||
                br.byte_pos + raw_len > br.len ||
                !sink.push_bytes(br.data + br.byte_pos, raw_len)) {
                return GRAVITY_ERR_SYNTAX;
            }
            br.byte_pos += raw_len;
        } else if (btype == 1U) {
            HuffTable lit_tree, dist_tree;
            if (!build_fixed_trees(lit_tree, dist_tree) ||
                !decode_huff_block_sink(br, lit_tree, dist_tree, sink)) {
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
                !decode_huff_block_sink(br, lit_tree, dist_tree, sink)) {
                return GRAVITY_ERR_SYNTAX;
            }
        } else {
            return GRAVITY_ERR_SYNTAX;
        }
    } while (bfinal == 0U);
    return GRAVITY_OK;
}

void default_free_frame(GravityImageFrame* frame, const GravityAllocator* alloc, void*) {
    if (frame != nullptr && frame->rgba != nullptr) {
        const GravityAllocator* a = alloc != nullptr ? alloc : gravity_default_allocator();
        gravity_free_aligned(a, frame->rgba, frame->rgba_len, alignof(uint8_t));
        frame->rgba = nullptr;
        frame->rgba_len = 0U;
    }
}

} /* namespace */

GravityStatus inflate_deflate_raw(const uint8_t* src, size_t len, std::vector<uint8_t>& out) {
    out.clear();
    VecInflateSink sink{out, static_cast<size_t>(GRAVITY_MAX_INFLATE_OUTPUT_BYTES)};
    return inflate_deflate_raw_sink(src, len, sink);
}

GravityStatus inflate_deflate_raw_cb(const uint8_t* src,
                                     size_t len,
                                     size_t max_output_bytes,
                                     InflateEmitFn emit,
                                     void* user_ctx) {
    if (src == nullptr || len == 0U || emit == nullptr || max_output_bytes == 0U) {
        return GRAVITY_ERR_SYNTAX;
    }
    std::unique_ptr<StreamingInflateSink> sink(new (std::nothrow) StreamingInflateSink());
    if (!sink) return GRAVITY_ERR_OOM;
    sink->max_out = max_output_bytes;
    sink->emit = emit;
    sink->user_ctx = user_ctx;
    const GravityStatus st = inflate_deflate_raw_sink(src, len, *sink);
    if (st != GRAVITY_OK) return st;
    return sink->flush() ? GRAVITY_OK : GRAVITY_ERR_BUDGET_EXCEEDED;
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
    return inflate_deflate_raw(src + start, len - start - 4U, out);
}

GravityStatus inflate_zlib_stream_cb(const uint8_t* src,
                                     size_t len,
                                     size_t max_output_bytes,
                                     InflateEmitFn emit,
                                     void* user_ctx) {
    if (src == nullptr || len < 6U || emit == nullptr || max_output_bytes == 0U) {
        return GRAVITY_ERR_SYNTAX;
    }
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
    return inflate_deflate_raw_cb(src + start, len - start - 4U, max_output_bytes, emit, user_ctx);
}

GravityStatus copy_rgba_to_frame(const DecodedImageFrame& src,
                                 const GravityAllocator* allocator,
                                 GravityImageFrame* out_frame) noexcept {
    if (out_frame == nullptr || src.width == 0U || src.height == 0U || src.rgba.empty()) {
        return GRAVITY_ERR_SYNTAX;
    }
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    uint8_t* buf =
        static_cast<uint8_t*>(gravity_alloc_aligned(alloc, src.rgba.size(), alignof(uint8_t)));
    if (buf == nullptr) return GRAVITY_ERR_OOM;
    std::memcpy(buf, src.rgba.data(), src.rgba.size());
    out_frame->width = src.width;
    out_frame->height = src.height;
    out_frame->delay_ms = src.delay_ms;
    out_frame->rgba = buf;
    out_frame->rgba_len = src.rgba.size();
    return GRAVITY_OK;
}

} /* namespace gravity::codecs_internal */

#ifdef GRAVITY_HAVE_CODEC_FONT
namespace gravity::codecs_internal {
bool font_engine_rasterize_shaped_run_subpixel(GravityLoadedFont* f,
                                               const char* utf8,
                                               size_t utf8_len,
                                               float fs,
                                               uint16_t weight,
                                               uint8_t direction,
                                               const char* font_family_utf8,
                                               size_t font_family_len,
                                               bool italic,
                                               float origin_x_subpixel,
                                               const GravityShapedGlyph** out_glyphs,
                                               size_t* out_count,
                                               void** out_run_token);
} /* namespace gravity::codecs_internal */
#endif

struct GravityCodecs {
    const GravityAllocator* allocator = nullptr;
    GravityImageDecoderRegistry* registry = nullptr;
#ifdef GRAVITY_HAVE_CODEC_FONT
    gravity::codecs_internal::GravityLoadedFont* font = nullptr;
    std::mutex font_mutex;
#endif
};

namespace {

#ifdef GRAVITY_HAVE_CODEC_FONT
struct CodecLoaderCtx {
    const GravityAllocator* allocator = nullptr;
};

struct LoadedFontFaceWrap {
    const GravityAllocator* allocator = nullptr;
    gravity::codecs_internal::GravityLoadedFont* font = nullptr;
    std::mutex mutex;
};
#endif

} /* namespace */

extern "C" {

GravityImageCodecPort gravity_codec_port_png(void) {
    GravityImageCodecPort p{};
    p.name = "png";
#ifdef GRAVITY_HAVE_CODEC_PNG
    p.probe = [](const uint8_t* bytes, size_t len, void*) -> bool {
        return gravity::codecs_internal::looks_like_png(bytes, len);
    };
    p.frame_count = [](const uint8_t* bytes, size_t len, void*) -> uint32_t {
        return gravity::codecs_internal::png_frame_count(bytes, len);
    };
    p.decode_frame = [](const uint8_t* bytes, size_t len, uint32_t fidx, GravityImageFrame* out,
                        const GravityAllocator* alloc, void*) -> GravityStatus {
        gravity::codecs_internal::DecodedImageFrame df;
        const GravityStatus st = gravity::codecs_internal::decode_png_frame(bytes, len, fidx, df);
        if (st != GRAVITY_OK) return st;
        return gravity::codecs_internal::copy_rgba_to_frame(df, alloc, out);
    };
    p.free_frame = gravity::codecs_internal::default_free_frame;
#endif
    return p;
}

GravityImageCodecPort gravity_codec_port_gif(void) {
    GravityImageCodecPort p{};
    p.name = "gif";
#ifdef GRAVITY_HAVE_CODEC_GIF
    p.probe = [](const uint8_t* bytes, size_t len, void*) -> bool {
        return gravity::codecs_internal::looks_like_gif(bytes, len);
    };
    p.frame_count = [](const uint8_t* bytes, size_t len, void*) -> uint32_t {
        return gravity::codecs_internal::gif_frame_count(bytes, len);
    };
    p.decode_frame = [](const uint8_t* bytes, size_t len, uint32_t fidx, GravityImageFrame* out,
                        const GravityAllocator* alloc, void*) -> GravityStatus {
        gravity::codecs_internal::DecodedImageFrame df;
        const GravityStatus st = gravity::codecs_internal::decode_gif_frame(bytes, len, fidx, df);
        if (st != GRAVITY_OK) return st;
        return gravity::codecs_internal::copy_rgba_to_frame(df, alloc, out);
    };
    p.free_frame = gravity::codecs_internal::default_free_frame;
#endif
    return p;
}

GravityImageCodecPort gravity_codec_port_jpeg(void) {
    GravityImageCodecPort p{};
    p.name = "jpeg";
#ifdef GRAVITY_HAVE_CODEC_JPEG
    p.probe = [](const uint8_t* bytes, size_t len, void*) -> bool {
        return gravity::codecs_internal::looks_like_jpeg(bytes, len);
    };
    p.frame_count = [](const uint8_t* bytes, size_t len, void*) -> uint32_t {
        return gravity::codecs_internal::looks_like_jpeg(bytes, len) ? 1U : 0U;
    };
    p.decode_frame = [](const uint8_t* bytes, size_t len, uint32_t fidx, GravityImageFrame* out,
                        const GravityAllocator* alloc, void*) -> GravityStatus {
        if (fidx > 0U) return GRAVITY_ERR_INVALID_ARG;
        gravity::codecs_internal::DecodedImageFrame df;
        const GravityStatus st =
            gravity::codecs_internal::decode_jpeg(bytes, len, df.width, df.height, df.rgba);
        if (st != GRAVITY_OK) return st;
        return gravity::codecs_internal::copy_rgba_to_frame(df, alloc, out);
    };
    p.free_frame = gravity::codecs_internal::default_free_frame;
#endif
    return p;
}

GravityImageCodecPort gravity_codec_port_svg(void) {
    GravityImageCodecPort p{};
    p.name = "svg";
#ifdef GRAVITY_HAVE_CODEC_SVG
    p.probe = [](const uint8_t* bytes, size_t len, void*) -> bool {
        return gravity::codecs_internal::looks_like_svg(bytes, len);
    };
    p.frame_count = [](const uint8_t* bytes, size_t len, void*) -> uint32_t {
        return gravity::codecs_internal::looks_like_svg(bytes, len) ? 1U : 0U;
    };
    p.decode_frame = [](const uint8_t* bytes, size_t len, uint32_t fidx, GravityImageFrame* out,
                        const GravityAllocator* alloc, void*) -> GravityStatus {
        if (fidx > 0U) return GRAVITY_ERR_INVALID_ARG;
        gravity::codecs_internal::DecodedImageFrame df;
        const GravityStatus st =
            gravity::codecs_internal::decode_svg_vector(bytes, len, df.width, df.height, df.rgba);
        if (st != GRAVITY_OK) return st;
        return gravity::codecs_internal::copy_rgba_to_frame(df, alloc, out);
    };
    p.free_frame = gravity::codecs_internal::default_free_frame;
#endif
    return p;
}

GravityImageCodecPort gravity_codec_port_webp(void) {
    GravityImageCodecPort p{};
    p.name = "webp";
#ifdef GRAVITY_HAVE_CODEC_WEBP
    p.probe = [](const uint8_t* bytes, size_t len, void*) -> bool {
        return gravity::codecs_internal::looks_like_webp(bytes, len);
    };
    p.frame_count = [](const uint8_t* bytes, size_t len, void*) -> uint32_t {
        return gravity::codecs_internal::webp_frame_count(bytes, len);
    };
    p.decode_frame = [](const uint8_t* bytes, size_t len, uint32_t fidx, GravityImageFrame* out,
                        const GravityAllocator* alloc, void*) -> GravityStatus {
        gravity::codecs_internal::DecodedImageFrame df;
        const GravityStatus st = gravity::codecs_internal::decode_webp_frame(bytes, len, fidx, df);
        if (st != GRAVITY_OK) return st;
        return gravity::codecs_internal::copy_rgba_to_frame(df, alloc, out);
    };
    p.free_frame = gravity::codecs_internal::default_free_frame;
#endif
    return p;
}

GravityImageCodecPort gravity_codec_port_ico(void) {
    GravityImageCodecPort p{};
    p.name = "ico";
    p.probe = [](const uint8_t* bytes, size_t len, void*) -> bool {
        return gravity::codecs_internal::looks_like_ico(bytes, len);
    };
    p.frame_count = [](const uint8_t* bytes, size_t len, void*) -> uint32_t {
        return gravity::codecs_internal::ico_frame_count(bytes, len);
    };
    p.decode_frame = [](const uint8_t* bytes, size_t len, uint32_t fidx, GravityImageFrame* out,
                        const GravityAllocator* alloc, void*) -> GravityStatus {
        gravity::codecs_internal::DecodedImageFrame df;
        const GravityStatus st = gravity::codecs_internal::decode_ico_frame(bytes, len, fidx, df);
        if (st != GRAVITY_OK) return st;
        return gravity::codecs_internal::copy_rgba_to_frame(df, alloc, out);
    };
    p.free_frame = gravity::codecs_internal::default_free_frame;
    return p;
}

GravityStatus gravity_codecs_register_all(GravityImageDecoderRegistry* registry) {
    if (registry == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityImageCodecPort candidates[] = {
        gravity_codec_port_png(),
        gravity_codec_port_gif(),
        gravity_codec_port_jpeg(),
        gravity_codec_port_webp(),
        gravity_codec_port_ico(),
        gravity_codec_port_svg(),
    };
    for (const GravityImageCodecPort& c : candidates) {
        if (c.probe != nullptr && c.decode_frame != nullptr) {
            const GravityStatus st = gravity_image_registry_register(registry, &c);
            if (st != GRAVITY_OK) return st;
        }
    }
    return GRAVITY_OK;
}

GravityCodecs* gravity_codecs_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCodecs), alignof(GravityCodecs));
    if (mem == nullptr) return nullptr;
    auto* c = new (mem) GravityCodecs();
    c->allocator = alloc;
    c->registry = gravity_image_registry_create(alloc);
    if (c->registry != nullptr) {
        (void)gravity_codecs_register_all(c->registry);
    }
#ifdef GRAVITY_HAVE_CODEC_FONT
    c->font = gravity::codecs_internal::font_engine_create();
#endif
    return c;
}

void gravity_codecs_destroy(GravityCodecs* codecs) {
    if (codecs == nullptr) return;
    const GravityAllocator* alloc = codecs->allocator;
#ifdef GRAVITY_HAVE_CODEC_FONT
    gravity::codecs_internal::font_engine_destroy(codecs->font);
    codecs->font = nullptr;
#endif
    gravity_image_registry_destroy(codecs->registry);
    codecs->registry = nullptr;
    codecs->~GravityCodecs();
    gravity_free_aligned(alloc, codecs, sizeof(GravityCodecs), alignof(GravityCodecs));
}

const GravityImageDecoderRegistry* gravity_codecs_registry(const GravityCodecs* codecs) {
    return codecs != nullptr ? codecs->registry : nullptr;
}

GravityStatus gravity_codecs_decode_image(const uint8_t* bytes,
                                          size_t len,
                                          const GravityAllocator* allocator,
                                          uint32_t* out_width,
                                          uint32_t* out_height,
                                          uint8_t** out_rgba,
                                          size_t* out_rgba_len) {
    if (bytes == nullptr || len == 0U || out_width == nullptr || out_height == nullptr ||
        out_rgba == nullptr || out_rgba_len == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityImageDecoderRegistry* temp = gravity_image_registry_create(allocator);
    if (temp == nullptr) return GRAVITY_ERR_OOM;
    (void)gravity_codecs_register_all(temp);

    GravityImageFrame frame{};
    const GravityStatus st = gravity_image_registry_decode_frame(temp, bytes, len, 0U, &frame);
    gravity_image_registry_destroy(temp);
    if (st != GRAVITY_OK) return st;

    *out_width = frame.width;
    *out_height = frame.height;
    *out_rgba = frame.rgba;
    *out_rgba_len = frame.rgba_len;
    return GRAVITY_OK;
}

GravityStatus gravity_codecs_decode_image_frame(const GravityCodecs* codecs,
                                                const uint8_t* bytes,
                                                size_t len,
                                                uint32_t frame_index,
                                                GravityImageFrame* out_frame) {
    if (codecs == nullptr || codecs->registry == nullptr) return GRAVITY_ERR_INVALID_ARG;
    return gravity_image_registry_decode_frame(codecs->registry, bytes, len, frame_index, out_frame);
}

uint32_t gravity_codecs_image_frame_count(const GravityCodecs* codecs,
                                          const uint8_t* bytes,
                                          size_t len) {
    if (codecs == nullptr || codecs->registry == nullptr) return 0U;
    return gravity_image_registry_frame_count(codecs->registry, bytes, len);
}

void gravity_codecs_free_image_frame(const GravityCodecs* codecs, GravityImageFrame* frame) {
    gravity_image_registry_free_frame(codecs != nullptr ? codecs->registry : nullptr, frame);
}

void gravity_codecs_free_image(const GravityAllocator* allocator,
                               uint8_t* rgba,
                               size_t rgba_len) {
    if (rgba == nullptr) return;
    gravity_free_aligned(allocator, rgba, rgba_len, alignof(uint8_t));
}

GravityImageDecoderPort gravity_codecs_image_port(GravityCodecs* codecs) {
    if (codecs == nullptr || codecs->registry == nullptr) return GravityImageDecoderPort{};
    GravityImageDecoderPort port = gravity_image_registry_as_image_port(codecs->registry);
#if defined(GRAVITY_HAVE_CODEC_SVG) && defined(GRAVITY_HAVE_CODEC_FONT)
    port.user_ctx = codecs;
    port.decode_image = [](const uint8_t* bytes, size_t len, uint32_t* out_w, uint32_t* out_h,
                           uint8_t** out_rgba, size_t* out_rgba_len, void* ctx) -> GravityStatus {
        auto* c = static_cast<GravityCodecs*>(ctx);
        if (c == nullptr || bytes == nullptr || len == 0U) return GRAVITY_ERR_INVALID_ARG;
        if (gravity::codecs_internal::looks_like_svg(bytes, len) &&
            gravity::codecs_internal::font_engine_has_any_font(c->font)) {
            gravity::codecs_internal::DecodedImageFrame df;
            const GravityStatus st = gravity::codecs_internal::decode_svg_vector(
                bytes, len, df.width, df.height, df.rgba, c->font);
            if (st != GRAVITY_OK) return st;
            GravityImageFrame frame{};
            const GravityStatus cst =
                gravity::codecs_internal::copy_rgba_to_frame(df, c->allocator, &frame);
            if (cst != GRAVITY_OK) return cst;
            if (out_w != nullptr) *out_w = frame.width;
            if (out_h != nullptr) *out_h = frame.height;
            if (out_rgba != nullptr) *out_rgba = frame.rgba;
            if (out_rgba_len != nullptr) *out_rgba_len = frame.rgba_len;
            return GRAVITY_OK;
        }
        return gravity_image_registry_as_image_port(c->registry)
            .decode_image(bytes, len, out_w, out_h, out_rgba, out_rgba_len, c->registry);
    };
    port.free_image = [](uint8_t* rgba, size_t len, void* ctx) {
        auto* c = static_cast<GravityCodecs*>(ctx);
        gravity_codecs_free_image(c != nullptr ? c->allocator : nullptr, rgba, len);
    };
#endif
    return port;
}

GravityStatus gravity_codecs_load_ttf(GravityCodecs* codecs,
                                      const uint8_t* ttf_bytes,
                                      size_t ttf_len) {
    return gravity_codecs_load_font(codecs, ttf_bytes, ttf_len);
}

GravityStatus gravity_codecs_load_font(GravityCodecs* codecs,
                                       const uint8_t* font_bytes,
                                       size_t font_len) {
#ifdef GRAVITY_HAVE_CODEC_FONT
    if (codecs == nullptr || font_bytes == nullptr || font_len == 0U || codecs->font == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(codecs->font_mutex);
    return gravity::codecs_internal::font_engine_load(codecs->font, font_bytes, font_len);
#else
    (void)codecs;
    (void)font_bytes;
    (void)font_len;
    return GRAVITY_ERR_UNSUPPORTED_ENCODING;
#endif
}

GravityStatus gravity_codecs_add_font(GravityCodecs* codecs,
                                      const uint8_t* font_bytes,
                                      size_t font_len) {
#ifdef GRAVITY_HAVE_CODEC_FONT
    if (codecs == nullptr || font_bytes == nullptr || font_len == 0U || codecs->font == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(codecs->font_mutex);
    return gravity::codecs_internal::font_engine_add(codecs->font, font_bytes, font_len);
#else
    (void)codecs;
    (void)font_bytes;
    (void)font_len;
    return GRAVITY_ERR_UNSUPPORTED_ENCODING;
#endif
}

GravityStatus gravity_codecs_add_font_for_lang(GravityCodecs* codecs,
                                               const uint8_t* font_bytes,
                                               size_t font_len,
                                               const char* lang_tag_utf8,
                                               size_t lang_tag_len) {
#ifdef GRAVITY_HAVE_CODEC_FONT
    if (codecs == nullptr || font_bytes == nullptr || font_len == 0U || codecs->font == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(codecs->font_mutex);
    return gravity::codecs_internal::font_engine_add_for_lang(
        codecs->font, font_bytes, font_len, lang_tag_utf8, lang_tag_len);
#else
    (void)codecs;
    (void)font_bytes;
    (void)font_len;
    (void)lang_tag_utf8;
    (void)lang_tag_len;
    return GRAVITY_ERR_UNSUPPORTED_ENCODING;
#endif
}

GravityStatus gravity_codecs_add_font_for_family(GravityCodecs* codecs,
                                                 const uint8_t* font_bytes,
                                                 size_t font_len,
                                                 const char* family_utf8,
                                                 size_t family_len,
                                                 uint16_t weight_override,
                                                 bool italic_override) {
#ifdef GRAVITY_HAVE_CODEC_FONT
    if (codecs == nullptr || font_bytes == nullptr || font_len == 0U || codecs->font == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(codecs->font_mutex);
    return gravity::codecs_internal::font_engine_add_for_family(
        codecs->font, font_bytes, font_len, family_utf8, family_len,
        weight_override, italic_override);
#else
    (void)codecs;
    (void)font_bytes;
    (void)font_len;
    (void)family_utf8;
    (void)family_len;
    (void)weight_override;
    (void)italic_override;
    return GRAVITY_ERR_UNSUPPORTED_ENCODING;
#endif
}

bool gravity_codecs_has_font(const GravityCodecs* codecs) {
#ifdef GRAVITY_HAVE_CODEC_FONT
    return codecs != nullptr && codecs->font != nullptr &&
           gravity::codecs_internal::font_engine_has_font(codecs->font);
#else
    (void)codecs;
    return false;
#endif
}

GravityGlyphPort gravity_codecs_glyph_port(GravityCodecs* codecs) {
    GravityGlyphPort port{};
#ifdef GRAVITY_HAVE_CODEC_FONT
    port.user_ctx = codecs;
    port.rasterize_codepoint = [](uint32_t cp, float fs, uint16_t weight,
                                  GravityGlyphBitmap* out_bmp, void** out_tok,
                                  void* ctx) -> bool {
        auto* c = static_cast<GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr) return false;
        std::lock_guard<std::mutex> lock(c->font_mutex);
        return gravity::codecs_internal::font_engine_rasterize(
            c->font, cp, fs, weight, out_bmp, out_tok);
    };
    port.free_glyph = [](void*, void*) {};
    port.rasterize_shaped_run = [](const char* utf8, size_t utf8_len, float fs, uint16_t weight,
                                   uint8_t direction, const GravityShapedGlyph** out_glyphs,
                                   size_t* out_count, void** out_run_token, void* ctx) -> bool {
        auto* c = static_cast<GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr) return false;
        std::lock_guard<std::mutex> lock(c->font_mutex);
        return gravity::codecs_internal::font_engine_rasterize_shaped_run(
            c->font, utf8, utf8_len, fs, weight, direction, out_glyphs, out_count, out_run_token);
    };
    port.free_shaped_run = [](void* run_token, void*) {
        gravity::codecs_internal::font_engine_free_shaped_run(run_token);
    };
    port.rasterize_codepoint_family = [](uint32_t cp, float fs, uint16_t weight,
                                         const char* fam, size_t fam_len, bool italic,
                                         GravityGlyphBitmap* out_bmp, void** out_tok,
                                         void* ctx) -> bool {
        auto* c = static_cast<GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr) return false;
        std::lock_guard<std::mutex> lock(c->font_mutex);
        return gravity::codecs_internal::font_engine_rasterize_family(
            c->font, cp, fs, weight, fam, fam_len, italic, out_bmp, out_tok);
    };
    port.rasterize_shaped_run_family = [](const char* utf8, size_t utf8_len, float fs, uint16_t weight,
                                          uint8_t direction, const char* fam, size_t fam_len, bool italic,
                                          const GravityShapedGlyph** out_glyphs, size_t* out_count,
                                          void** out_run_token, void* ctx) -> bool {
        auto* c = static_cast<GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr) return false;
        std::lock_guard<std::mutex> lock(c->font_mutex);
        return gravity::codecs_internal::font_engine_rasterize_shaped_run_family(
            c->font, utf8, utf8_len, fs, weight, direction, fam, fam_len, italic,
            out_glyphs, out_count, out_run_token);
    };
    port.has_glyph = [](uint32_t cp, void* ctx) -> bool {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr) return false;
        return gravity::codecs_internal::font_engine_has_glyph(c->font, cp);
    };
    port.rasterize_shaped_run_subpixel =
        [](const char* utf8, size_t utf8_len, float fs, uint16_t weight,
           uint8_t direction, const char* fam, size_t fam_len, bool italic,
           float origin_x_subpixel, const GravityShapedGlyph** out_glyphs,
           size_t* out_count, void** out_run_token, void* ctx) -> bool {
        auto* c = static_cast<GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr) return false;
        std::lock_guard<std::mutex> lock(c->font_mutex);
        return gravity::codecs_internal::font_engine_rasterize_shaped_run_subpixel(
            c->font, utf8, utf8_len, fs, weight, direction, fam, fam_len, italic,
            origin_x_subpixel, out_glyphs, out_count, out_run_token);
    };
#else
    (void)codecs;
#endif
    return port;
}

GravityTextPort gravity_codecs_text_port(GravityCodecs* codecs) {
    GravityTextPort port{};
#ifdef GRAVITY_HAVE_CODEC_FONT
    port.user_ctx = codecs;
    port.measure_text = [](const char* utf8, size_t len, float fs, uint16_t weight,
                           void* ctx) -> GravityTextMetrics {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr ||
            !gravity::codecs_internal::font_engine_has_font(c->font) || utf8 == nullptr || len == 0U) {
            return gravity_layout_default_measure_text(utf8, len, fs, weight);
        }
        return gravity::codecs_internal::font_engine_measure(c->font, utf8, len, fs, weight);
    };
    port.measure_text_family = [](const char* utf8, size_t len, float fs, uint16_t weight,
                                  const char* fam, size_t fam_len, bool italic,
                                  void* ctx) -> GravityTextMetrics {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr ||
            !gravity::codecs_internal::font_engine_has_font(c->font) || utf8 == nullptr || len == 0U) {
            return gravity_layout_default_measure_text(utf8, len, fs, weight);
        }
        return gravity::codecs_internal::font_engine_measure_family(
            c->font, utf8, len, fs, weight, fam, fam_len, italic);
    };
    port.normal_line_height_family = [](float fs, uint16_t weight,
                                        const char* fam, size_t fam_len, bool italic,
                                        void* ctx) -> float {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr ||
            !gravity::codecs_internal::font_engine_has_font(c->font)) {
            return 0.0F;
        }
        return gravity::codecs_internal::font_engine_normal_line_height_family(
            c->font, fs, weight, fam, fam_len, italic);
    };
    port.ex_height_family = [](float fs, uint16_t weight,
                               const char* fam, size_t fam_len, bool italic,
                               void* ctx) -> float {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr ||
            !gravity::codecs_internal::font_engine_has_font(c->font)) {
            return 0.0F;
        }
        return gravity::codecs_internal::font_engine_x_height_family(
            c->font, fs, weight, fam, fam_len, italic);
    };
    port.cap_height_family = [](float fs, uint16_t weight,
                                const char* fam, size_t fam_len, bool italic,
                                void* ctx) -> float {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr ||
            !gravity::codecs_internal::font_engine_has_font(c->font)) {
            return 0.0F;
        }
        return gravity::codecs_internal::font_engine_cap_height_family(
            c->font, fs, weight, fam, fam_len, italic);
    };
#else
    (void)codecs;
#endif
    return port;
}

GravityTextShapingPort gravity_codecs_shaping_port(GravityCodecs* codecs) {
    GravityTextShapingPort port{};
#ifdef GRAVITY_HAVE_CODEC_FONT
    port.user_ctx = codecs;
    port.shape_run = [](const char* utf8, size_t len, float fs, uint16_t weight,
                        GravityCssDirection dir, float* out_w, void* ctx) {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr ||
            !gravity::codecs_internal::font_engine_has_font(c->font) ||
            utf8 == nullptr || out_w == nullptr) {
            return;
        }
        gravity::codecs_internal::font_engine_shape_run(c->font, utf8, len, fs, weight, dir, out_w);
    };
    port.shape_run_family = [](const char* utf8, size_t len, float fs, uint16_t weight,
                               GravityCssDirection dir, const char* fam, size_t fam_len, bool italic,
                               float* out_w, void* ctx) {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || c->font == nullptr ||
            !gravity::codecs_internal::font_engine_has_font(c->font) ||
            utf8 == nullptr || out_w == nullptr) {
            return;
        }
        gravity::codecs_internal::font_engine_shape_run_family(
            c->font, utf8, len, fs, weight, dir, fam, fam_len, italic, out_w);
    };
#else
    (void)codecs;
#endif
    return port;
}

GravityFontLoaderPort gravity_codecs_font_loader_port(const GravityAllocator* allocator) {
    GravityFontLoaderPort port{};
#ifdef GRAVITY_HAVE_CODEC_FONT
    port.user_ctx = const_cast<GravityAllocator*>(
        allocator != nullptr ? allocator : gravity_default_allocator());
    port.load_font = [](const uint8_t* bytes, size_t len, GravityFontFaceData* out_face,
                        void* ctx) -> GravityStatus {
        if (bytes == nullptr || len == 0U || out_face == nullptr) return GRAVITY_ERR_INVALID_ARG;
        std::memset(out_face, 0, sizeof(*out_face));
        const auto* alloc = static_cast<const GravityAllocator*>(ctx);
        const GravityAllocator* a = alloc != nullptr ? alloc : gravity_default_allocator();
        void* mem = gravity_alloc_aligned(a, sizeof(LoadedFontFaceWrap), alignof(LoadedFontFaceWrap));
        if (mem == nullptr) return GRAVITY_ERR_OOM;
        auto* wrap = new (mem) LoadedFontFaceWrap();
        wrap->allocator = a;
        wrap->font = gravity::codecs_internal::font_engine_create();
        if (wrap->font == nullptr) {
            wrap->~LoadedFontFaceWrap();
            gravity_free_aligned(a, wrap, sizeof(LoadedFontFaceWrap), alignof(LoadedFontFaceWrap));
            return GRAVITY_ERR_OOM;
        }
        const GravityStatus st = gravity::codecs_internal::font_engine_load(wrap->font, bytes, len);
        if (st != GRAVITY_OK) {
            gravity::codecs_internal::font_engine_destroy(wrap->font);
            wrap->~LoadedFontFaceWrap();
            gravity_free_aligned(a, wrap, sizeof(LoadedFontFaceWrap), alignof(LoadedFontFaceWrap));
            return st;
        }
        out_face->font_handle = wrap;
        out_face->glyph_port.user_ctx = wrap;
        out_face->glyph_port.rasterize_codepoint = [](uint32_t cp, float fs, uint16_t weight,
                                                      GravityGlyphBitmap* out_bmp, void** out_tok,
                                                      void* wctx) -> bool {
            auto* w = static_cast<LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr) return false;
            std::lock_guard<std::mutex> lock(w->mutex);
            return gravity::codecs_internal::font_engine_rasterize(
                w->font, cp, fs, weight, out_bmp, out_tok);
        };
        out_face->glyph_port.free_glyph = [](void*, void*) {};
        out_face->glyph_port.rasterize_shaped_run = [](const char* utf8, size_t utf8_len, float fs, uint16_t weight,
                                                       uint8_t direction, const GravityShapedGlyph** out_glyphs,
                                                       size_t* out_count, void** out_run_token, void* wctx) -> bool {
            auto* w = static_cast<LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr) return false;
            std::lock_guard<std::mutex> lock(w->mutex);
            return gravity::codecs_internal::font_engine_rasterize_shaped_run(
                w->font, utf8, utf8_len, fs, weight, direction, out_glyphs, out_count, out_run_token);
        };
        out_face->glyph_port.free_shaped_run = [](void* run_token, void*) {
            gravity::codecs_internal::font_engine_free_shaped_run(run_token);
        };
        out_face->glyph_port.has_glyph = [](uint32_t cp, void* wctx) -> bool {
            const auto* w = static_cast<const LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr) return false;
            return gravity::codecs_internal::font_engine_has_glyph(w->font, cp);
        };
        out_face->glyph_port.rasterize_shaped_run_subpixel =
            [](const char* utf8, size_t utf8_len, float fs, uint16_t weight,
               uint8_t direction, const char* fam, size_t fam_len, bool italic,
               float origin_x_subpixel, const GravityShapedGlyph** out_glyphs,
               size_t* out_count, void** out_run_token, void* wctx) -> bool {
            auto* w = static_cast<LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr) return false;
            std::lock_guard<std::mutex> lock(w->mutex);
            return gravity::codecs_internal::font_engine_rasterize_shaped_run_subpixel(
                w->font, utf8, utf8_len, fs, weight, direction, fam, fam_len, italic,
                origin_x_subpixel, out_glyphs, out_count, out_run_token);
        };

        out_face->text_port.user_ctx = wrap;
        out_face->text_port.measure_text = [](const char* utf8, size_t l, float fs, uint16_t wt,
                                              void* wctx) -> GravityTextMetrics {
            const auto* w = static_cast<const LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr || utf8 == nullptr || l == 0U) {
                return gravity_layout_default_measure_text(utf8, l, fs, wt);
            }
            return gravity::codecs_internal::font_engine_measure(w->font, utf8, l, fs, wt);
        };
        out_face->text_port.normal_line_height_family = [](float fs, uint16_t wt,
                                                           const char* fam, size_t fam_len, bool italic,
                                                           void* wctx) -> float {
            const auto* w = static_cast<const LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr) return 0.0F;
            return gravity::codecs_internal::font_engine_normal_line_height_family(
                w->font, fs, wt, fam, fam_len, italic);
        };
        out_face->text_port.ex_height_family = [](float fs, uint16_t wt,
                                                  const char* fam, size_t fam_len, bool italic,
                                                  void* wctx) -> float {
            const auto* w = static_cast<const LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr) return 0.0F;
            return gravity::codecs_internal::font_engine_x_height_family(
                w->font, fs, wt, fam, fam_len, italic);
        };
        out_face->text_port.cap_height_family = [](float fs, uint16_t wt,
                                                   const char* fam, size_t fam_len, bool italic,
                                                   void* wctx) -> float {
            const auto* w = static_cast<const LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr) return 0.0F;
            return gravity::codecs_internal::font_engine_cap_height_family(
                w->font, fs, wt, fam, fam_len, italic);
        };

        out_face->shaping_port.user_ctx = wrap;
        out_face->shaping_port.shape_run = [](const char* utf8, size_t l, float fs, uint16_t wt,
                                              GravityCssDirection dir, float* out_w,
                                              void* wctx) {
            const auto* w = static_cast<const LoadedFontFaceWrap*>(wctx);
            if (w == nullptr || w->font == nullptr || utf8 == nullptr || out_w == nullptr) {
                return;
            }
            gravity::codecs_internal::font_engine_shape_run(w->font, utf8, l, fs, wt, dir, out_w);
        };
        return GRAVITY_OK;
    };
    port.unload_font = [](GravityFontFaceData* face, void*) {
        if (face == nullptr || face->font_handle == nullptr) return;
        auto* wrap = static_cast<LoadedFontFaceWrap*>(face->font_handle);
        const GravityAllocator* a = wrap->allocator;
        gravity::codecs_internal::font_engine_destroy(wrap->font);
        wrap->~LoadedFontFaceWrap();
        gravity_free_aligned(a, wrap, sizeof(LoadedFontFaceWrap), alignof(LoadedFontFaceWrap));
        std::memset(face, 0, sizeof(*face));
    };
#else
    (void)allocator;
#endif
    return port;
}

} /* extern "C" */
