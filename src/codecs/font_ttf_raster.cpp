#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <new>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

constexpr size_t kSfntHeaderSize = 12U;
constexpr size_t kSfntRecordSize = 16U;
constexpr int kGlyphSupersample = 4;
constexpr float kHalf = 0.5F;
constexpr float kQuadFlatTol = 0.25F;
constexpr uint32_t kCmapFormat4 = 4U;
constexpr uint32_t kCmapFormat12 = 12U;
constexpr uint16_t kGlyfFlagOnCurve = 0x01U;
constexpr uint16_t kGlyfFlagXShort = 0x02U;
constexpr uint16_t kGlyfFlagYShort = 0x04U;
constexpr uint16_t kGlyfFlagRepeat = 0x08U;
constexpr uint16_t kGlyfFlagXSameOrPos = 0x10U;
constexpr uint16_t kGlyfFlagYSameOrPos = 0x20U;
constexpr uint16_t kCompFlagArgWords = 0x0001U;
constexpr uint16_t kCompFlagArgsXyValues = 0x0002U;
constexpr uint16_t kCompFlagHasScale = 0x0008U;
constexpr uint16_t kCompFlagMoreComponents = 0x0020U;
constexpr uint16_t kCompFlagHasXyScale = 0x0040U;
constexpr uint16_t kCompFlagHas2x2 = 0x0080U;
constexpr float kF2Dot14Scale = 16384.0F;

uint16_t be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | p[1]);
}

int16_t be_s16(const uint8_t* p) noexcept {
    return static_cast<int16_t>(be16(p));
}

uint32_t be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
           (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

struct TableSlice {
    const uint8_t* ptr = nullptr;
    size_t len = 0U;
};

struct FontPt {
    float x = 0.0F;
    float y = 0.0F;
    bool on_curve = true;
};

struct GlyphEdge {
    float x0 = 0.0F;
    float y0 = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
    int dir = 1;
};

struct CachedGlyph {
    int32_t bearing_x = 0;
    int32_t bearing_y = 0;
    uint32_t width = 0U;
    uint32_t height = 0U;
    float advance_px = 0.0F;
    std::vector<uint8_t> alpha;
};

struct ParsedTrueTypeFont {
    std::vector<uint8_t> storage;
    TableSlice head;
    TableSlice maxp;
    TableSlice hhea;
    TableSlice hmtx;
    TableSlice cmap;
    TableSlice loca;
    TableSlice glyf;

    uint16_t units_per_em = static_cast<uint16_t>(GRAVITY_DEFAULT_FONT_UPEM);
    int16_t ascent = 800;
    int16_t descent = -200;
    uint16_t num_glyphs = 0U;
    uint16_t num_h_metrics = 0U;
    int16_t index_to_loc_format = 0;
    size_t cmap_subtable_off = 0U;
    uint16_t cmap_format = 0U;
    bool valid = false;
};

bool find_table(const uint8_t* data, size_t len, const char tag[4], TableSlice& out) noexcept {
    if (len < kSfntHeaderSize) return false;
    const uint16_t num_tables = be16(data + 4U);
    if (kSfntHeaderSize + static_cast<size_t>(num_tables) * kSfntRecordSize > len) return false;
    for (uint16_t i = 0U; i < num_tables; ++i) {
        const uint8_t* rec = data + kSfntHeaderSize + static_cast<size_t>(i) * kSfntRecordSize;
        if (std::memcmp(rec, tag, 4U) == 0) {
            const uint32_t off = be32(rec + 8U);
            const uint32_t tlen = be32(rec + 12U);
            if (static_cast<size_t>(off) + tlen <= len) {
                out.ptr = data + off;
                out.len = tlen;
                return true;
            }
            return false;
        }
    }
    return false;
}

bool load_truetype(const uint8_t* bytes, size_t len, ParsedTrueTypeFont& font) {
    if (bytes == nullptr || len < kSfntHeaderSize) return false;
    const uint32_t sfnt = be32(bytes);
    if (sfnt != static_cast<uint32_t>(GRAVITY_TTF_SFNT_VERSION_1) &&
        sfnt != 0x74727565U /* 'true' */) {
        return false;
    }

    font = ParsedTrueTypeFont{};
    font.storage.assign(bytes, bytes + len);
    const uint8_t* d = font.storage.data();
    const size_t n = font.storage.size();

    if (!find_table(d, n, "head", font.head) || font.head.len < 54U ||
        !find_table(d, n, "maxp", font.maxp) || font.maxp.len < 6U ||
        !find_table(d, n, "hhea", font.hhea) || font.hhea.len < 36U ||
        !find_table(d, n, "hmtx", font.hmtx) ||
        !find_table(d, n, "cmap", font.cmap) || font.cmap.len < 4U) {
        return false;
    }
    find_table(d, n, "loca", font.loca);
    find_table(d, n, "glyf", font.glyf);

    font.units_per_em = be16(font.head.ptr + 18U);
    if (font.units_per_em == 0U) font.units_per_em = static_cast<uint16_t>(GRAVITY_DEFAULT_FONT_UPEM);
    font.index_to_loc_format = be_s16(font.head.ptr + 50U);

    font.ascent = be_s16(font.hhea.ptr + 4U);
    font.descent = be_s16(font.hhea.ptr + 6U);
    font.num_h_metrics = be16(font.hhea.ptr + 34U);
    font.num_glyphs = be16(font.maxp.ptr + 4U);

    const uint16_t cmap_tables = be16(font.cmap.ptr + 2U);
    for (uint16_t i = 0U; i < cmap_tables; ++i) {
        const size_t rec_off = 4U + static_cast<size_t>(i) * 8U;
        if (rec_off + 8U > font.cmap.len) break;
        const uint16_t plat = be16(font.cmap.ptr + rec_off);
        const uint16_t enc = be16(font.cmap.ptr + rec_off + 2U);
        const uint32_t sub_off = be32(font.cmap.ptr + rec_off + 4U);
        if (sub_off + 4U > font.cmap.len) continue;
        const uint16_t fmt = be16(font.cmap.ptr + sub_off);
        const bool unicode_pid = (plat == 0U || (plat == 3U && (enc == 1U || enc == 10U)));
        if (unicode_pid && (fmt == kCmapFormat12 || (fmt == kCmapFormat4 && font.cmap_format != kCmapFormat12))) {
            font.cmap_subtable_off = sub_off;
            font.cmap_format = fmt;
        }
    }
    font.valid = (font.cmap_format != 0U && font.num_glyphs > 0U);
    return font.valid;
}

uint16_t lookup_glyph_index(const ParsedTrueTypeFont& f, uint32_t cp) noexcept {
    if (!f.valid || f.cmap_subtable_off == 0U) return 0U;
    const uint8_t* sub = f.cmap.ptr + f.cmap_subtable_off;
    const size_t avail = f.cmap.len - f.cmap_subtable_off;

    if (f.cmap_format == kCmapFormat12 && avail >= 16U) {
        const uint32_t ngroups = be32(sub + 12U);
        for (uint32_t i = 0U; i < ngroups && 16U + static_cast<size_t>(i) * 12U + 12U <= avail; ++i) {
            const uint8_t* g = sub + 16U + static_cast<size_t>(i) * 12U;
            const uint32_t start_cc = be32(g);
            const uint32_t end_cc = be32(g + 4U);
            const uint32_t start_gid = be32(g + 8U);
            if (cp >= start_cc && cp <= end_cc) {
                return static_cast<uint16_t>(start_gid + (cp - start_cc));
            }
        }
        return 0U;
    }

    if (f.cmap_format == kCmapFormat4 && avail >= 14U && cp <= 0xFFFFU) {
        const uint16_t seg_count_x2 = be16(sub + 6U);
        const size_t seg_count = seg_count_x2 / 2U;
        const size_t end_codes_off = 14U;
        const size_t start_codes_off = end_codes_off + seg_count_x2 + 2U;
        const size_t id_delta_off = start_codes_off + seg_count_x2;
        const size_t id_range_off = id_delta_off + seg_count_x2;
        if (id_range_off + seg_count_x2 > avail) return 0U;

        const uint16_t c16 = static_cast<uint16_t>(cp);
        for (size_t i = 0U; i < seg_count; ++i) {
            const uint16_t end_c = be16(sub + end_codes_off + i * 2U);
            if (c16 > end_c) continue;
            const uint16_t start_c = be16(sub + start_codes_off + i * 2U);
            if (c16 < start_c) break;
            const uint16_t delta = be16(sub + id_delta_off + i * 2U);
            const uint16_t range_off = be16(sub + id_range_off + i * 2U);
            if (range_off == 0U) {
                return static_cast<uint16_t>(c16 + delta);
            }
            const size_t roff_pos = id_range_off + i * 2U;
            const size_t gidx_pos = roff_pos + range_off + static_cast<size_t>(c16 - start_c) * 2U;
            if (gidx_pos + 2U > avail) return 0U;
            const uint16_t gid = be16(sub + gidx_pos);
            return gid == 0U ? 0U : static_cast<uint16_t>(gid + delta);
        }
    }
    return 0U;
}

float glyph_advance_units(const ParsedTrueTypeFont& f, uint16_t gid) noexcept {
    if (f.num_h_metrics == 0U || f.hmtx.ptr == nullptr) return 0.0F;
    const uint16_t clamped = std::min<uint16_t>(gid, static_cast<uint16_t>(f.num_h_metrics - 1U));
    const size_t off = static_cast<size_t>(clamped) * 4U;
    if (off + 4U > f.hmtx.len) return 0.0F;
    return static_cast<float>(be16(f.hmtx.ptr + off));
}

bool glyph_offset_range(const ParsedTrueTypeFont& f,
                        uint16_t gid,
                        size_t& out_start,
                        size_t& out_end) noexcept {
    if (f.glyf.ptr == nullptr || f.loca.ptr == nullptr || gid >= f.num_glyphs) return false;
    if (f.index_to_loc_format == 0) {
        if (static_cast<size_t>(gid + 1U) * 2U + 2U > f.loca.len) return false;
        out_start = static_cast<size_t>(be16(f.loca.ptr + static_cast<size_t>(gid) * 2U)) * 2U;
        out_end = static_cast<size_t>(be16(f.loca.ptr + static_cast<size_t>(gid + 1U) * 2U)) * 2U;
    } else {
        if (static_cast<size_t>(gid + 1U) * 4U + 4U > f.loca.len) return false;
        out_start = static_cast<size_t>(be32(f.loca.ptr + static_cast<size_t>(gid) * 4U));
        out_end = static_cast<size_t>(be32(f.loca.ptr + static_cast<size_t>(gid + 1U) * 4U));
    }
    return out_start <= out_end && out_end <= f.glyf.len;
}

void flatten_ttf_quad(FontPt p0, FontPt p1, FontPt p2, std::vector<FontPt>& out) {
    const float mx = (p0.x + 2.0F * p1.x + p2.x) * 0.25F;
    const float my = (p0.y + 2.0F * p1.y + p2.y) * 0.25F;
    const float lx = (p0.x + p2.x) * kHalf;
    const float ly = (p0.y + p2.y) * kHalf;
    if (std::hypot(mx - lx, my - ly) <= kQuadFlatTol || out.size() > 4096U) {
        out.push_back(p2);
        return;
    }
    const FontPt q0{(p0.x + p1.x) * kHalf, (p0.y + p1.y) * kHalf, true};
    const FontPt q1{(p1.x + p2.x) * kHalf, (p1.y + p2.y) * kHalf, true};
    const FontPt m{(q0.x + q1.x) * kHalf, (q0.y + q1.y) * kHalf, true};
    flatten_ttf_quad(p0, q0, m, out);
    flatten_ttf_quad(m, q1, p2, out);
}

bool extract_glyph_contours(const ParsedTrueTypeFont& f,
                            uint16_t gid,
                            float scale_px,
                            float a,
                            float b,
                            float c,
                            float d,
                            float tx,
                            float ty,
                            int depth,
                            std::vector<GlyphEdge>& out_edges) {
    if (depth > 8) return false;
    size_t gs = 0U, ge = 0U;
    if (!glyph_offset_range(f, gid, gs, ge)) return false;
    if (gs == ge) return true; /* Blank space glyph */
    if (gs + 10U > ge) return false;

    const uint8_t* g = f.glyf.ptr + gs;
    const size_t glen = ge - gs;
    const int16_t num_contours = be_s16(g);

    if (num_contours < 0) {
        size_t pos = 10U;
        bool more = true;
        while (more && pos + 4U <= glen) {
            const uint16_t flags = be16(g + pos);
            const uint16_t sub_gid = be16(g + pos + 2U);
            pos += 4U;
            float dx_u = 0.0F;
            float dy_u = 0.0F;
            if ((flags & kCompFlagArgWords) != 0U) {
                if (pos + 4U > glen) break;
                dx_u = static_cast<float>(be_s16(g + pos));
                dy_u = static_cast<float>(be_s16(g + pos + 2U));
                pos += 4U;
            } else {
                if (pos + 2U > glen) break;
                dx_u = static_cast<float>(static_cast<int8_t>(g[pos]));
                dy_u = static_cast<float>(static_cast<int8_t>(g[pos + 1U]));
                pos += 2U;
            }
            float ma = 1.0F, mb = 0.0F, mc = 0.0F, md = 1.0F;
            if ((flags & kCompFlagHasScale) != 0U) {
                if (pos + 2U > glen) break;
                ma = md = static_cast<float>(be_s16(g + pos)) / kF2Dot14Scale;
                pos += 2U;
            } else if ((flags & kCompFlagHasXyScale) != 0U) {
                if (pos + 4U > glen) break;
                ma = static_cast<float>(be_s16(g + pos)) / kF2Dot14Scale;
                md = static_cast<float>(be_s16(g + pos + 2U)) / kF2Dot14Scale;
                pos += 4U;
            } else if ((flags & kCompFlagHas2x2) != 0U) {
                if (pos + 8U > glen) break;
                ma = static_cast<float>(be_s16(g + pos)) / kF2Dot14Scale;
                mb = static_cast<float>(be_s16(g + pos + 2U)) / kF2Dot14Scale;
                mc = static_cast<float>(be_s16(g + pos + 4U)) / kF2Dot14Scale;
                md = static_cast<float>(be_s16(g + pos + 6U)) / kF2Dot14Scale;
                pos += 8U;
            }
            const float off_x = ((flags & kCompFlagArgsXyValues) != 0U) ? (dx_u * scale_px) : 0.0F;
            const float off_y = ((flags & kCompFlagArgsXyValues) != 0U) ? (dy_u * scale_px) : 0.0F;
            extract_glyph_contours(
                f, sub_gid, scale_px, a * ma + c * mb, b * ma + d * mb, a * mc + c * md,
                b * mc + d * md, tx + off_x, ty + off_y, depth + 1, out_edges);
            more = (flags & kCompFlagMoreComponents) != 0U;
        }
        return true;
    }

    if (num_contours == 0) return true;
    const size_t hdr_end = 10U + static_cast<size_t>(num_contours) * 2U;
    if (hdr_end + 2U > glen) return false;
    std::vector<uint16_t> end_pts(static_cast<size_t>(num_contours));
    for (int16_t i = 0; i < num_contours; ++i) {
        end_pts[static_cast<size_t>(i)] = be16(g + 10U + static_cast<size_t>(i) * 2U);
    }
    const uint16_t npts = static_cast<uint16_t>(end_pts.back() + 1U);
    const uint16_t instr_len = be16(g + hdr_end);
    size_t pos = hdr_end + 2U + instr_len;
    if (pos > glen || npts == 0U) return false;

    std::vector<uint8_t> flags(npts, 0U);
    size_t fi = 0U;
    while (fi < npts && pos < glen) {
        const uint8_t fl = g[pos++];
        flags[fi++] = fl;
        if ((fl & kGlyfFlagRepeat) != 0U && pos < glen) {
            const uint8_t rep = g[pos++];
            for (uint8_t r = 0U; r < rep && fi < npts; ++r) flags[fi++] = fl;
        }
    }
    if (fi != npts) return false;

    std::vector<int32_t> xs(npts, 0);
    std::vector<int32_t> ys(npts, 0);
    int32_t cur_x = 0;
    for (size_t i = 0U; i < npts; ++i) {
        const uint8_t fl = flags[i];
        if ((fl & kGlyfFlagXShort) != 0U) {
            if (pos >= glen) return false;
            const int32_t v = g[pos++];
            cur_x += ((fl & kGlyfFlagXSameOrPos) != 0U) ? v : -v;
        } else if ((fl & kGlyfFlagXSameOrPos) == 0U) {
            if (pos + 2U > glen) return false;
            cur_x += be_s16(g + pos);
            pos += 2U;
        }
        xs[i] = cur_x;
    }
    int32_t cur_y = 0;
    for (size_t i = 0U; i < npts; ++i) {
        const uint8_t fl = flags[i];
        if ((fl & kGlyfFlagYShort) != 0U) {
            if (pos >= glen) return false;
            const int32_t v = g[pos++];
            cur_y += ((fl & kGlyfFlagYSameOrPos) != 0U) ? v : -v;
        } else if ((fl & kGlyfFlagYSameOrPos) == 0U) {
            if (pos + 2U > glen) return false;
            cur_y += be_s16(g + pos);
            pos += 2U;
        }
        ys[i] = cur_y;
    }

    /* Reconstruct contours into flattened line edges in font-y-up pixel space */
    size_t cstart = 0U;
    for (int16_t ci = 0; ci < num_contours; ++ci) {
        const size_t cend = end_pts[static_cast<size_t>(ci)];
        if (cend < cstart || cend >= npts) break;
        std::vector<FontPt> raw_pts;
        for (size_t pi = cstart; pi <= cend; ++pi) {
            const float px_u = static_cast<float>(xs[pi]) * scale_px;
            const float py_u = static_cast<float>(ys[pi]) * scale_px;
            const float fx = a * px_u + c * py_u + tx;
            const float fy = -(b * px_u + d * py_u + ty); /* invert Y-up to Y-down raster space */
            raw_pts.push_back(FontPt{fx, fy, (flags[pi] & kGlyfFlagOnCurve) != 0U});
        }
        cstart = cend + 1U;
        if (raw_pts.size() < 2U) continue;

        /* Normalize contour starting strictly at an on-curve point */
        std::vector<FontPt> norm;
        const size_t n = raw_pts.size();
        size_t first_on = n;
        for (size_t k = 0U; k < n; ++k) {
            if (raw_pts[k].on_curve) { first_on = k; break; }
        }
        if (first_on == n) {
            norm.push_back(FontPt{
                (raw_pts.back().x + raw_pts[0].x) * kHalf,
                (raw_pts.back().y + raw_pts[0].y) * kHalf, true});
            first_on = 0U;
        }
        for (size_t k = 0U; k < n; ++k) {
            norm.push_back(raw_pts[(first_on + k) % n]);
        }

        std::vector<FontPt> poly;
        poly.push_back(norm[0]);
        for (size_t k = 1U; k < norm.size(); ++k) {
            const FontPt& p = norm[k];
            if (p.on_curve) {
                poly.push_back(p);
            } else {
                const FontPt& next = (k + 1U < norm.size()) ? norm[k + 1U] : norm[0];
                if (next.on_curve) {
                    flatten_ttf_quad(poly.back(), p, next, poly);
                    ++k;
                } else {
                    const FontPt mid{(p.x + next.x) * kHalf, (p.y + next.y) * kHalf, true};
                    flatten_ttf_quad(poly.back(), p, mid, poly);
                }
            }
        }
        if (!norm[0].on_curve || poly.size() > 1U) {
            /* Ensure closed back to poly[0] */
        }
        for (size_t k = 0U; k < poly.size(); ++k) {
            const FontPt& pa = poly[k];
            const FontPt& pb = poly[(k + 1U) % poly.size()];
            if (std::fabs(pa.y - pb.y) < 1e-5F) continue;
            if (pa.y < pb.y) {
                out_edges.push_back(GlyphEdge{pa.x, pa.y, pb.x, pb.y, 1});
            } else {
                out_edges.push_back(GlyphEdge{pb.x, pb.y, pa.x, pa.y, -1});
            }
        }
    }
    return true;
}

CachedGlyph rasterize_ttf_glyph(const ParsedTrueTypeFont& f, uint32_t cp, float font_size_px) {
    CachedGlyph out{};
    const float fs = font_size_px > 0.0F ? font_size_px
                                         : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const float scale = fs / static_cast<float>(f.units_per_em);
    const uint16_t gid = lookup_glyph_index(f, cp);
    out.advance_px = glyph_advance_units(f, gid) * scale;

    std::vector<GlyphEdge> edges;
    if (!extract_glyph_contours(f, gid, scale, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0, edges) ||
        edges.empty()) {
        return out;
    }

    float min_x = edges[0].x0, min_y = edges[0].y0;
    float max_x = edges[0].x0, max_y = edges[0].y0;
    for (const GlyphEdge& e : edges) {
        min_x = std::min({min_x, e.x0, e.x1});
        min_y = std::min(min_y, e.y0);
        max_x = std::max({max_x, e.x0, e.x1});
        max_y = std::max(max_y, e.y1);
    }

    const int ix0 = static_cast<int>(std::floor(min_x));
    const int iy0 = static_cast<int>(std::floor(min_y));
    const int ix1 = static_cast<int>(std::ceil(max_x));
    const int iy1 = static_cast<int>(std::ceil(max_y));
    if (ix1 <= ix0 || iy1 <= iy0) return out;

    const uint32_t bw = static_cast<uint32_t>(std::min(ix1 - ix0, 512));
    const uint32_t bh = static_cast<uint32_t>(std::min(iy1 - iy0, 512));
    out.bearing_x = ix0;
    out.bearing_y = -iy0; /* raster space had Y downward from baseline -> upward offset is -iy0 */
    out.width = bw;
    out.height = bh;
    out.alpha.assign(static_cast<size_t>(bw) * bh, 0U);

    struct CrossX {
        float x = 0.0F;
        int dir = 1;
    };
    std::vector<CrossX> xs;
    for (uint32_t py = 0U; py < bh; ++py) {
        std::vector<int> row_hits(bw, 0);
        for (int sy = 0; sy < kGlyphSupersample; ++sy) {
            const float scan_y =
                static_cast<float>(iy0 + static_cast<int>(py)) +
                (static_cast<float>(sy) + kHalf) / static_cast<float>(kGlyphSupersample);
            xs.clear();
            for (const GlyphEdge& e : edges) {
                if (scan_y >= e.y0 && scan_y < e.y1) {
                    const float t = (scan_y - e.y0) / (e.y1 - e.y0);
                    xs.push_back(CrossX{e.x0 + t * (e.x1 - e.x0), e.dir});
                }
            }
            if (xs.empty()) continue;
            std::sort(xs.begin(), xs.end(), [](const CrossX& a, const CrossX& b) { return a.x < b.x; });
            for (uint32_t px = 0U; px < bw; ++px) {
                for (int sx = 0; sx < kGlyphSupersample; ++sx) {
                    const float sample_x =
                        static_cast<float>(ix0 + static_cast<int>(px)) +
                        (static_cast<float>(sx) + kHalf) / static_cast<float>(kGlyphSupersample);
                    int wind = 0;
                    for (const CrossX& cx : xs) {
                        if (cx.x > sample_x) break;
                        wind += cx.dir;
                    }
                    if (wind != 0) ++row_hits[px];
                }
            }
        }
        const float denom = static_cast<float>(kGlyphSupersample * kGlyphSupersample);
        for (uint32_t px = 0U; px < bw; ++px) {
            const uint8_t a8 = static_cast<uint8_t>(std::lround(
                (static_cast<float>(row_hits[px]) / denom) *
                static_cast<float>(GRAVITY_CSS_CHANNEL_MAX)));
            out.alpha[static_cast<size_t>(py) * bw + px] = a8;
        }
    }
    return out;
}

uint32_t decode_utf8_step(const char* s, size_t len, size_t& i) noexcept {
    const uint8_t b = static_cast<uint8_t>(s[i++]);
    if (b < 0x80U) return b;
    if ((b & 0xE0U) == 0xC0U && i < len) {
        return ((b & 0x1FU) << 6U) | (static_cast<uint8_t>(s[i++]) & 0x3FU);
    }
    if ((b & 0xF0U) == 0xE0U && i + 1U < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        const uint8_t b2 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
    }
    if ((b & 0xF8U) == 0xF0U && i + 2U < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        const uint8_t b2 = static_cast<uint8_t>(s[i++]);
        const uint8_t b3 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
    }
    return static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
}

} /* namespace */

struct GravityCodecs {
    const GravityAllocator* allocator = nullptr;
    ParsedTrueTypeFont font{};
    std::mutex glyph_mutex;
    std::unordered_map<uint64_t, CachedGlyph> glyph_cache;
};

extern "C" {

GravityCodecs* gravity_codecs_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCodecs), alignof(GravityCodecs));
    if (mem == nullptr) return nullptr;
    auto* c = new (mem) GravityCodecs();
    c->allocator = alloc;
    return c;
}

void gravity_codecs_destroy(GravityCodecs* codecs) {
    if (codecs == nullptr) return;
    const GravityAllocator* alloc = codecs->allocator;
    codecs->~GravityCodecs();
    gravity_free_aligned(alloc, codecs, sizeof(GravityCodecs), alignof(GravityCodecs));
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
    *out_width = 0U;
    *out_height = 0U;
    *out_rgba = nullptr;
    *out_rgba_len = 0U;

    uint32_t w = 0U, h = 0U;
    std::vector<uint8_t> rgba;
    GravityStatus st = GRAVITY_ERR_SYNTAX;
    if (gravity::codecs_internal::looks_like_png(bytes, len)) {
        st = gravity::codecs_internal::decode_png(bytes, len, w, h, rgba);
    } else if (gravity::codecs_internal::looks_like_gif(bytes, len)) {
        st = gravity::codecs_internal::decode_gif(bytes, len, w, h, rgba);
    } else if (gravity::codecs_internal::looks_like_jpeg(bytes, len)) {
        st = gravity::codecs_internal::decode_jpeg_baseline(bytes, len, w, h, rgba);
    } else if (gravity::codecs_internal::looks_like_svg(bytes, len)) {
        st = gravity::codecs_internal::decode_svg_vector(bytes, len, w, h, rgba);
    }
    if (st != GRAVITY_OK) return st;
    if (rgba.empty() || w == 0U || h == 0U) return GRAVITY_ERR_SYNTAX;

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    uint8_t* buf = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, rgba.size(), alignof(uint8_t)));
    if (buf == nullptr) return GRAVITY_ERR_OOM;
    std::memcpy(buf, rgba.data(), rgba.size());

    *out_width = w;
    *out_height = h;
    *out_rgba = buf;
    *out_rgba_len = rgba.size();
    return GRAVITY_OK;
}

void gravity_codecs_free_image(const GravityAllocator* allocator,
                               uint8_t* rgba,
                               size_t rgba_len) {
    if (rgba == nullptr) return;
    gravity_free_aligned(allocator, rgba, rgba_len, alignof(uint8_t));
}

GravityImageDecoderPort gravity_codecs_image_port(GravityCodecs* codecs) {
    GravityImageDecoderPort port{};
    port.user_ctx = codecs;
    port.decode_image = [](const uint8_t* bytes, size_t len, uint32_t* ow, uint32_t* oh,
                           uint8_t** orgba, size_t* olen, void* ctx) -> GravityStatus {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        return gravity_codecs_decode_image(
            bytes, len, c != nullptr ? c->allocator : nullptr, ow, oh, orgba, olen);
    };
    port.free_image = [](uint8_t* rgba, size_t len, void* ctx) {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        gravity_codecs_free_image(c != nullptr ? c->allocator : nullptr, rgba, len);
    };
    return port;
}

GravityStatus gravity_codecs_load_ttf(GravityCodecs* codecs,
                                      const uint8_t* ttf_bytes,
                                      size_t ttf_len) {
    if (codecs == nullptr || ttf_bytes == nullptr || ttf_len == 0U) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    ParsedTrueTypeFont parsed;
    if (!load_truetype(ttf_bytes, ttf_len, parsed)) {
        return GRAVITY_ERR_SYNTAX;
    }
    codecs->font = std::move(parsed);
    codecs->glyph_cache.clear();
    return GRAVITY_OK;
}

bool gravity_codecs_has_font(const GravityCodecs* codecs) {
    return codecs != nullptr && codecs->font.valid;
}

GravityGlyphPort gravity_codecs_glyph_port(GravityCodecs* codecs) {
    GravityGlyphPort port{};
    port.user_ctx = codecs;
    port.rasterize_codepoint = [](uint32_t cp, float fs, uint16_t /*weight*/,
                                  GravityGlyphBitmap* out_bmp, void** out_tok,
                                  void* ctx) -> bool {
        auto* c = static_cast<GravityCodecs*>(ctx);
        if (c == nullptr || !c->font.valid || out_bmp == nullptr) return false;
        const uint32_t qpx = static_cast<uint32_t>(std::lround(fs * 4.0F));
        const uint64_t key = (static_cast<uint64_t>(qpx) << 32U) | cp;
        std::lock_guard<std::mutex> lock(c->glyph_mutex);
        auto it = c->glyph_cache.find(key);
        if (it == c->glyph_cache.end()) {
            it = c->glyph_cache.emplace(key, rasterize_ttf_glyph(c->font, cp, fs)).first;
        }
        const CachedGlyph& cg = it->second;
        out_bmp->bearing_x = cg.bearing_x;
        out_bmp->bearing_y = cg.bearing_y;
        out_bmp->width = cg.width;
        out_bmp->height = cg.height;
        out_bmp->advance_px = cg.advance_px;
        out_bmp->alpha_coverage = cg.alpha.empty() ? nullptr : cg.alpha.data();
        if (out_tok != nullptr) *out_tok = nullptr; /* owned by glyph_cache */
        return true;
    };
    port.free_glyph = [](void*, void*) {};
    return port;
}

GravityTextPort gravity_codecs_text_port(GravityCodecs* codecs) {
    GravityTextPort port{};
    port.user_ctx = codecs;
    port.measure_text = [](const char* utf8, size_t len, float font_size_px,
                           uint16_t font_weight, void* ctx) -> GravityTextMetrics {
        const auto* c = static_cast<const GravityCodecs*>(ctx);
        if (c == nullptr || !c->font.valid || utf8 == nullptr || len == 0U) {
            return gravity_layout_default_measure_text(utf8, len, font_size_px, font_weight);
        }
        const float fs = font_size_px > 0.0F ? font_size_px
                                             : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        const float scale = fs / static_cast<float>(c->font.units_per_em);
        float total_w = 0.0F;
        size_t i = 0U;
        while (i < len) {
            const uint32_t cp = decode_utf8_step(utf8, len, i);
            const uint16_t gid = lookup_glyph_index(c->font, cp);
            total_w += glyph_advance_units(c->font, gid) * scale;
        }
        GravityTextMetrics tm{};
        tm.width_px = total_w;
        tm.ascent_px = static_cast<float>(c->font.ascent) * scale;
        tm.descent_px = std::fabs(static_cast<float>(c->font.descent) * scale);
        return tm;
    };
    return port;
}

} /* extern "C" */
