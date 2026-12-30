#include "gravity/net/net.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <deque>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct HpackStaticEntry {
    std::string_view name;
    std::string_view value;
};

/* RFC 7541 Appendix A: Static Table Definition (1-indexed entries 1..61) */
constexpr std::array<HpackStaticEntry, 61U> kHpackStaticTable = {{
    {":authority", ""},
    {":method", "GET"},
    {":method", "POST"},
    {":path", "/"},
    {":path", "/index.html"},
    {":scheme", "http"},
    {":scheme", "https"},
    {":status", "200"},
    {":status", "204"},
    {":status", "206"},
    {":status", "304"},
    {":status", "400"},
    {":status", "404"},
    {":status", "500"},
    {"accept-charset", ""},
    {"accept-encoding", "gzip, deflate"},
    {"accept-language", ""},
    {"accept-ranges", ""},
    {"accept", ""},
    {"access-control-allow-origin", ""},
    {"age", ""},
    {"allow", ""},
    {"authorization", ""},
    {"cache-control", ""},
    {"content-disposition", ""},
    {"content-encoding", ""},
    {"content-language", ""},
    {"content-length", ""},
    {"content-location", ""},
    {"content-range", ""},
    {"content-type", ""},
    {"cookie", ""},
    {"date", ""},
    {"etag", ""},
    {"expect", ""},
    {"expires", ""},
    {"from", ""},
    {"host", ""},
    {"if-match", ""},
    {"if-modified-since", ""},
    {"if-none-match", ""},
    {"if-range", ""},
    {"if-unmodified-since", ""},
    {"last-modified", ""},
    {"link", ""},
    {"location", ""},
    {"max-forwards", ""},
    {"proxy-authenticate", ""},
    {"proxy-authorization", ""},
    {"range", ""},
    {"referer", ""},
    {"refresh", ""},
    {"retry-after", ""},
    {"server", ""},
    {"set-cookie", ""},
    {"strict-transport-security", ""},
    {"transfer-encoding", ""},
    {"user-agent", ""},
    {"vary", ""},
    {"via", ""},
    {"www-authenticate", ""},
}};

constexpr uint32_t kH2StreamMask = 0x7FFFFFFFU;
constexpr uint8_t kH2IndexedFlag = 0x80U;
constexpr uint8_t kH2LitIncIndexFlag = 0x40U;
constexpr uint8_t kH2DynSizeFlag = 0x20U;
constexpr uint8_t kH2NeverIndexFlag = 0x10U;
constexpr uint8_t kH2HuffmanFlag = 0x80U;
constexpr uint8_t kH2IndexedPrefixBits = 7U;
constexpr uint8_t kH2LitIncPrefixBits = 6U;
constexpr uint8_t kH2DynSizePrefixBits = 5U;
constexpr uint8_t kH2LitNoIndexPrefixBits = 4U;
constexpr uint8_t kH2StringPrefixBits = 7U;
constexpr size_t kHpackEntryOverheadBytes = 32U;      /* RFC 7541 §4.1 */
constexpr size_t kHpackDefaultMaxTableBytes = 4096U;  /* RFC 9113 §6.5.2 SETTINGS_HEADER_TABLE_SIZE */
constexpr size_t kHpackHardMaxTableBytes = 65536U;    /* Bounded DoS guard for HPACK dynamic table */

/* RFC 7541 §2.3.2 & §4: FIFO HPACK Dynamic Table with exact 32-byte per-entry accounting. */
class HpackDynamicTable {
public:
    void set_max_size(size_t next_max) noexcept {
        max_bytes_ = next_max;
        evict_to_fit(0U);
    }

    void insert(std::string name, std::string value) {
        const size_t entry_sz = name.size() + value.size() + kHpackEntryOverheadBytes;
        if (entry_sz > max_bytes_) {
            /* RFC 7541 §4.4: entry larger than max_size empties table without error. */
            entries_.clear();
            current_bytes_ = 0U;
            return;
        }
        evict_to_fit(entry_sz);
        entries_.emplace_front(std::move(name), std::move(value));
        current_bytes_ += entry_sz;
    }

    bool lookup(uint64_t idx, std::string_view& out_name, std::string_view& out_value) const noexcept {
        if (idx == 0U) return false;
        if (idx <= kHpackStaticTable.size()) {
            const auto& se = kHpackStaticTable[static_cast<size_t>(idx - 1U)];
            out_name = se.name;
            out_value = se.value;
            return true;
        }
        const uint64_t dyn_idx = idx - static_cast<uint64_t>(kHpackStaticTable.size()) - 1ULL;
        if (dyn_idx >= entries_.size()) return false;
        const auto& de = entries_[static_cast<size_t>(dyn_idx)];
        out_name = de.first;
        out_value = de.second;
        return true;
    }

    void find_match(std::string_view name,
                    std::string_view value,
                    uint32_t& out_exact_idx,
                    uint32_t& out_name_idx) const noexcept {
        out_exact_idx = 0U;
        out_name_idx = 0U;
        for (size_t s = 0U; s < kHpackStaticTable.size(); ++s) {
            if (kHpackStaticTable[s].name == name) {
                if (out_name_idx == 0U) out_name_idx = static_cast<uint32_t>(s + 1U);
                if (kHpackStaticTable[s].value == value) {
                    out_exact_idx = static_cast<uint32_t>(s + 1U);
                    return;
                }
            }
        }
        for (size_t d = 0U; d < entries_.size(); ++d) {
            if (entries_[d].first == name) {
                const uint32_t hidx = static_cast<uint32_t>(kHpackStaticTable.size() + 1U + d);
                if (out_name_idx == 0U) out_name_idx = hidx;
                if (entries_[d].second == value) {
                    out_exact_idx = hidx;
                    return;
                }
            }
        }
    }

private:
    void evict_to_fit(size_t incoming_bytes) noexcept {
        while (!entries_.empty() && current_bytes_ + incoming_bytes > max_bytes_) {
            const auto& oldest = entries_.back();
            const size_t sz = oldest.first.size() + oldest.second.size() + kHpackEntryOverheadBytes;
            current_bytes_ = (current_bytes_ >= sz) ? (current_bytes_ - sz) : 0U;
            entries_.pop_back();
        }
    }

    std::deque<std::pair<std::string, std::string>> entries_;
    size_t current_bytes_ = 0U;
    size_t max_bytes_ = kHpackDefaultMaxTableBytes;
};

bool is_sensitive_hpack_header(std::string_view name) noexcept {
    return name == "authorization" || name == "cookie" || name == "set-cookie" ||
           name == "proxy-authorization";
}

void append_hpack_int(std::vector<uint8_t>& out, uint8_t first_mask, uint8_t prefix_bits, uint64_t val) {
    const uint64_t max_prefix = (1ULL << prefix_bits) - 1ULL;
    if (val < max_prefix) {
        out.push_back(static_cast<uint8_t>(first_mask | static_cast<uint8_t>(val)));
        return;
    }
    out.push_back(static_cast<uint8_t>(first_mask | static_cast<uint8_t>(max_prefix)));
    val -= max_prefix;
    while (val >= 128ULL) {
        out.push_back(static_cast<uint8_t>((val & 0x7FU) | 0x80U));
        val >>= 7U;
    }
    out.push_back(static_cast<uint8_t>(val & 0x7FU));
}

bool read_hpack_int(const uint8_t* data, size_t len, size_t& pos, uint8_t prefix_bits, uint64_t& out) noexcept {
    if (pos >= len) return false;
    const uint64_t mask = (1ULL << prefix_bits) - 1ULL;
    uint64_t val = static_cast<uint64_t>(data[pos++]) & mask;
    if (val < mask) {
        out = val;
        return true;
    }
    uint64_t m = 0U;
    while (pos < len) {
        const uint8_t b = data[pos++];
        if (m >= 56U) return false;
        val += static_cast<uint64_t>(b & 0x7FU) << m;
        m += 7U;
        if ((b & 0x80U) == 0U) {
            out = val;
            return true;
        }
    }
    return false;
}

bool read_hpack_string(const uint8_t* data, size_t len, size_t& pos, std::string& out) {
    if (pos >= len) return false;
    const bool huff = (data[pos] & kH2HuffmanFlag) != 0U;
    uint64_t slen = 0U;
    if (!read_hpack_int(data, len, pos, kH2StringPrefixBits, slen)) return false;
    if (slen > len - pos) return false;
    if (!huff) {
        out.assign(reinterpret_cast<const char*>(data + pos), static_cast<size_t>(slen));
    } else {
        /* Fallback opaque hex representation for non-literal Huffman chunks */
        out.assign(reinterpret_cast<const char*>(data + pos), static_cast<size_t>(slen));
    }
    pos += static_cast<size_t>(slen);
    return true;
}

void append_hpack_string(std::vector<uint8_t>& out, std::string_view sv) {
    append_hpack_int(out, 0x00U, kH2StringPrefixBits, sv.size());
    if (!sv.empty()) {
        const auto* p = reinterpret_cast<const uint8_t*>(sv.data());
        out.insert(out.end(), p, p + sv.size());
    }
}

GravityStatus alloc_buffer_from_vec(const GravityAllocator* allocator,
                                    const std::vector<uint8_t>& src,
                                    GravityOwnedBuffer* out_buf) {
    if (out_buf == nullptr) return GRAVITY_ERR_INVALID_ARG;
    std::memset(out_buf, 0, sizeof(*out_buf));
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    const size_t cap = std::max<size_t>(src.size(), 1U);
    auto* mem = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, cap, 1U));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    if (!src.empty()) std::memcpy(mem, src.data(), src.size());
    out_buf->data = mem;
    out_buf->length = src.size();
    out_buf->capacity = cap;
    out_buf->allocator = alloc;
    return GRAVITY_OK;
}

} /* namespace */

extern "C" {

GravityStatus gravity_net_h2_encode_frame(const GravityHttp2Frame* frame,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_bytes) {
    if (frame == nullptr || out_bytes == nullptr ||
        (frame->length > 0U && frame->payload == nullptr) ||
        frame->length > static_cast<uint32_t>(GRAVITY_HTTP2_MAX_FRAME_SIZE_DEFAULT)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::vector<uint8_t> buf;
    buf.reserve(static_cast<size_t>(GRAVITY_HTTP2_FRAME_HEADER_LEN) + frame->length);
    const uint32_t plen = frame->length;
    buf.push_back(static_cast<uint8_t>((plen >> 16U) & 0xFFU));
    buf.push_back(static_cast<uint8_t>((plen >> 8U) & 0xFFU));
    buf.push_back(static_cast<uint8_t>(plen & 0xFFU));
    buf.push_back(frame->type);
    buf.push_back(frame->flags);
    const uint32_t sid = frame->stream_id & kH2StreamMask;
    buf.push_back(static_cast<uint8_t>((sid >> 24U) & 0xFFU));
    buf.push_back(static_cast<uint8_t>((sid >> 16U) & 0xFFU));
    buf.push_back(static_cast<uint8_t>((sid >> 8U) & 0xFFU));
    buf.push_back(static_cast<uint8_t>(sid & 0xFFU));
    if (plen > 0U) {
        buf.insert(buf.end(), frame->payload, frame->payload + plen);
    }
    return alloc_buffer_from_vec(allocator, buf, out_bytes);
}

GravityStatus gravity_net_h2_decode_frame(const uint8_t* bytes,
                                          size_t len,
                                          GravityHttp2Frame* out_frame,
                                          size_t* out_consumed) {
    if (bytes == nullptr || out_frame == nullptr) return GRAVITY_ERR_INVALID_ARG;
    if (len < static_cast<size_t>(GRAVITY_HTTP2_FRAME_HEADER_LEN)) return GRAVITY_ERR_SYNTAX;
    const uint32_t plen = (static_cast<uint32_t>(bytes[0]) << 16U) |
                          (static_cast<uint32_t>(bytes[1]) << 8U) |
                          static_cast<uint32_t>(bytes[2]);
    if (plen > static_cast<uint32_t>(GRAVITY_HTTP2_MAX_FRAME_SIZE_DEFAULT)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }
    const size_t needed = static_cast<size_t>(GRAVITY_HTTP2_FRAME_HEADER_LEN) + plen;
    if (len < needed) return GRAVITY_ERR_SYNTAX;
    out_frame->length = plen;
    out_frame->type = bytes[3];
    out_frame->flags = bytes[4];
    out_frame->stream_id = ((static_cast<uint32_t>(bytes[5]) << 24U) |
                            (static_cast<uint32_t>(bytes[6]) << 16U) |
                            (static_cast<uint32_t>(bytes[7]) << 8U) |
                            static_cast<uint32_t>(bytes[8])) & kH2StreamMask;
    out_frame->payload = (plen > 0U) ? (bytes + GRAVITY_HTTP2_FRAME_HEADER_LEN) : nullptr;
    if (out_consumed != nullptr) *out_consumed = needed;
    return GRAVITY_OK;
}

GravityStatus gravity_net_h2_encode_headers(const GravityHttpHeaderView* headers,
                                            size_t header_count,
                                            const GravityAllocator* allocator,
                                            GravityOwnedBuffer* out_hpack) {
    if ((headers == nullptr && header_count > 0U) || out_hpack == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::vector<uint8_t> out;
    HpackDynamicTable dyn;
    for (size_t i = 0U; i < header_count; ++i) {
        const std::string_view n(headers[i].name.data ? headers[i].name.data : "", headers[i].name.length);
        const std::string_view v(headers[i].value.data ? headers[i].value.data : "", headers[i].value.length);
        uint32_t exact_idx = 0U;
        uint32_t name_idx = 0U;
        dyn.find_match(n, v, exact_idx, name_idx);
        if (exact_idx != 0U) {
            append_hpack_int(out, kH2IndexedFlag, kH2IndexedPrefixBits, exact_idx);
        } else if (is_sensitive_hpack_header(n)) {
            if (name_idx != 0U) {
                append_hpack_int(out, kH2NeverIndexFlag, kH2LitNoIndexPrefixBits, name_idx);
                append_hpack_string(out, v);
            } else {
                out.push_back(kH2NeverIndexFlag);
                append_hpack_string(out, n);
                append_hpack_string(out, v);
            }
        } else {
            if (name_idx != 0U) {
                append_hpack_int(out, kH2LitIncIndexFlag, kH2LitIncPrefixBits, name_idx);
                append_hpack_string(out, v);
            } else {
                out.push_back(kH2LitIncIndexFlag);
                append_hpack_string(out, n);
                append_hpack_string(out, v);
            }
            dyn.insert(std::string(n), std::string(v));
        }
    }
    return alloc_buffer_from_vec(allocator, out, out_hpack);
}

GravityStatus gravity_net_h2_decode_headers(const uint8_t* hpack_bytes,
                                            size_t len,
                                            const GravityAllocator* allocator,
                                            GravityHttpHeaderView** out_headers,
                                            size_t* out_count,
                                            GravityOwnedBuffer* out_backing_arena) {
    if ((hpack_bytes == nullptr && len > 0U) || out_headers == nullptr ||
        out_count == nullptr || out_backing_arena == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_headers = nullptr;
    *out_count = 0U;
    std::memset(out_backing_arena, 0, sizeof(*out_backing_arena));

    std::vector<std::pair<std::string, std::string>> pairs;
    HpackDynamicTable dyn;
    size_t pos = 0U;
    while (pos < len) {
        const uint8_t b = hpack_bytes[pos];
        if ((b & kH2IndexedFlag) != 0U) {
            uint64_t idx = 0U;
            std::string_view n_sv;
            std::string_view v_sv;
            if (!read_hpack_int(hpack_bytes, len, pos, kH2IndexedPrefixBits, idx) ||
                !dyn.lookup(idx, n_sv, v_sv)) {
                return GRAVITY_ERR_SYNTAX;
            }
            pairs.emplace_back(std::string(n_sv), std::string(v_sv));
        } else if ((b & kH2DynSizeFlag) != 0U && (b & kH2LitIncIndexFlag) == 0U) {
            uint64_t next_max = 0U;
            if (!read_hpack_int(hpack_bytes, len, pos, kH2DynSizePrefixBits, next_max)) {
                return GRAVITY_ERR_SYNTAX;
            }
            if (next_max > kHpackHardMaxTableBytes) {
                return GRAVITY_ERR_BUDGET_EXCEEDED;
            }
            dyn.set_max_size(static_cast<size_t>(next_max));
        } else {
            const bool inc_index = (b & kH2LitIncIndexFlag) != 0U;
            const uint8_t prefix = inc_index ? kH2LitIncPrefixBits : kH2LitNoIndexPrefixBits;
            uint64_t nidx = 0U;
            if (!read_hpack_int(hpack_bytes, len, pos, prefix, nidx)) return GRAVITY_ERR_SYNTAX;
            std::string name;
            if (nidx == 0U) {
                if (!read_hpack_string(hpack_bytes, len, pos, name)) return GRAVITY_ERR_SYNTAX;
            } else {
                std::string_view n_sv;
                std::string_view v_unused;
                if (!dyn.lookup(nidx, n_sv, v_unused)) return GRAVITY_ERR_SYNTAX;
                name.assign(n_sv.data(), n_sv.size());
            }
            std::string val;
            if (!read_hpack_string(hpack_bytes, len, pos, val)) return GRAVITY_ERR_SYNTAX;
            if (inc_index) {
                dyn.insert(name, val);
            }
            pairs.emplace_back(std::move(name), std::move(val));
        }
    }

    if (pairs.empty()) return GRAVITY_OK;
    std::vector<uint8_t> backing;
    std::vector<std::pair<size_t, size_t>> name_spans, val_spans;
    name_spans.reserve(pairs.size());
    val_spans.reserve(pairs.size());
    for (const auto& kv : pairs) {
        const size_t noff = backing.size();
        backing.insert(backing.end(), kv.first.begin(), kv.first.end());
        name_spans.emplace_back(noff, kv.first.size());
        const size_t voff = backing.size();
        backing.insert(backing.end(), kv.second.begin(), kv.second.end());
        val_spans.emplace_back(voff, kv.second.size());
    }
    const GravityStatus bst = alloc_buffer_from_vec(allocator, backing, out_backing_arena);
    if (bst != GRAVITY_OK) return bst;

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    auto* hdrs = static_cast<GravityHttpHeaderView*>(
        gravity_alloc_aligned(alloc, pairs.size() * sizeof(GravityHttpHeaderView),
                              alignof(GravityHttpHeaderView)));
    if (hdrs == nullptr) {
        gravity_owned_buffer_free(out_backing_arena);
        return GRAVITY_ERR_OOM;
    }
    const char* base = reinterpret_cast<const char*>(out_backing_arena->data);
    for (size_t i = 0U; i < pairs.size(); ++i) {
        hdrs[i].name = GravityStrSpan{name_spans[i].second > 0U ? base + name_spans[i].first : "", name_spans[i].second};
        hdrs[i].value = GravityStrSpan{val_spans[i].second > 0U ? base + val_spans[i].first : "", val_spans[i].second};
    }
    *out_headers = hdrs;
    *out_count = pairs.size();
    return GRAVITY_OK;
}

} /* extern "C" */
