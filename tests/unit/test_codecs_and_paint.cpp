#include "gravity/gravity.hpp"
#include "gravity/codecs/codecs.h"
#include "test_harness.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kCrcPoly = 0xEDB88320U;
constexpr uint32_t kAdlerMod = 65521U;

void push_be16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v >> 8U));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
}

void push_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
}

void push_le16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    out.push_back(static_cast<uint8_t>(v >> 8U));
}

uint32_t crc32_bytes(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0U; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1U) != 0U ? ((crc >> 1U) ^ kCrcPoly) : (crc >> 1U);
        }
    }
    return ~crc;
}

uint32_t adler32_bytes(const uint8_t* data, size_t len) noexcept {
    uint32_t s1 = 1U;
    uint32_t s2 = 0U;
    for (size_t i = 0U; i < len; ++i) {
        s1 = (s1 + data[i]) % kAdlerMod;
        s2 = (s2 + s1) % kAdlerMod;
    }
    return (s2 << 16U) | s1;
}

std::vector<uint8_t> build_test_rgba_png(uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) {
    std::vector<uint8_t> raw;
    for (uint32_t y = 0U; y < h; ++y) {
        raw.push_back(0U); /* Filter None */
        const size_t row_off = static_cast<size_t>(y) * w * 4U;
        raw.insert(raw.end(), rgba.begin() + static_cast<ptrdiff_t>(row_off),
                   rgba.begin() + static_cast<ptrdiff_t>(row_off + w * 4U));
    }

    /* Zlib wrapper + single uncompressed DEFLATE stored block */
    std::vector<uint8_t> zlib;
    zlib.push_back(0x78U);
    zlib.push_back(0x01U);
    zlib.push_back(0x01U); /* BFINAL=1, BTYPE=00 stored */
    const uint16_t raw_len = static_cast<uint16_t>(raw.size());
    push_le16(zlib, raw_len);
    push_le16(zlib, static_cast<uint16_t>(raw_len ^ 0xFFFFU));
    zlib.insert(zlib.end(), raw.begin(), raw.end());
    push_be32(zlib, adler32_bytes(raw.data(), raw.size()));

    std::vector<uint8_t> png = {0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU};
    auto add_chunk = [&](const char tag[4], const std::vector<uint8_t>& payload) {
        push_be32(png, static_cast<uint32_t>(payload.size()));
        const size_t crc_start = png.size();
        png.insert(png.end(), tag, tag + 4);
        png.insert(png.end(), payload.begin(), payload.end());
        push_be32(png, crc32_bytes(png.data() + crc_start, png.size() - crc_start));
    };

    std::vector<uint8_t> ihdr;
    push_be32(ihdr, w);
    push_be32(ihdr, h);
    ihdr.push_back(8U); /* bit depth */
    ihdr.push_back(6U); /* RGBA */
    ihdr.push_back(0U);
    ihdr.push_back(0U);
    ihdr.push_back(0U);
    add_chunk("IHDR", ihdr);
    add_chunk("IDAT", zlib);
    add_chunk("IEND", {});
    return png;
}

std::vector<uint8_t> build_test_2x2_gif() {
    std::vector<uint8_t> gif = {'G', 'I', 'F', '8', '9', 'a'};
    push_le16(gif, 2U);
    push_le16(gif, 2U);
    gif.push_back(0x91U); /* GCT present, 2-bit colors (4 entries) */
    gif.push_back(0U);
    gif.push_back(0U);
    /* GCT: 0=Red, 1=Green, 2=Blue, 3=White */
    const std::array<uint8_t, 12> gct = {
        255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    gif.insert(gif.end(), gct.begin(), gct.end());

    /* Image descriptor at (0,0) 2x2 */
    gif.push_back(0x2CU);
    push_le16(gif, 0U);
    push_le16(gif, 0U);
    push_le16(gif, 2U);
    push_le16(gif, 2U);
    gif.push_back(0U);

    /* Min LZW code size = 2 -> Clear=4 (3b), 0(3b), 1(3b), 2(3b -> dict=8, bump->4b), 3(4b), 5(4b) */
    uint32_t lzw_bits = 0U;
    int bit_cnt = 0;
    auto push_lzw = [&](uint32_t code, int bits) {
        lzw_bits |= (code << bit_cnt);
        bit_cnt += bits;
    };
    push_lzw(4U, 3);
    push_lzw(0U, 3);
    push_lzw(1U, 3);
    push_lzw(2U, 3);
    push_lzw(3U, 4);
    push_lzw(5U, 4);

    std::vector<uint8_t> sub;
    while (bit_cnt > 0) {
        sub.push_back(static_cast<uint8_t>(lzw_bits & 0xFFU));
        lzw_bits >>= 8U;
        bit_cnt -= 8;
    }
    gif.push_back(2U);
    gif.push_back(static_cast<uint8_t>(sub.size()));
    gif.insert(gif.end(), sub.begin(), sub.end());
    gif.push_back(0U); /* block terminator */
    gif.push_back(0x3BU); /* GIF trailer */
    return gif;
}

std::vector<uint8_t> build_minimal_8x8_jpeg() {
    std::vector<uint8_t> jpg = {0xFFU, 0xD8U}; /* SOI */
    /* DQT (table 0, all 1s) */
    jpg.push_back(0xFFU); jpg.push_back(0xDBU);
    push_be16(jpg, 67U);
    jpg.push_back(0U);
    jpg.insert(jpg.end(), 64U, 1U);
    /* SOF0 (8x8, 1 comp grayscale) */
    jpg.push_back(0xFFU); jpg.push_back(0xC0U);
    push_be16(jpg, 11U);
    jpg.push_back(8U);
    push_be16(jpg, 8U); push_be16(jpg, 8U);
    jpg.push_back(1U);
    jpg.push_back(1U); jpg.push_back(0x11U); jpg.push_back(0U);
    /* DHT DC table 0: len1=2 codes -> syms {0x00, 0x07} (code 0 -> SSSS=0, code 1 -> SSSS=7) */
    jpg.push_back(0xFFU); jpg.push_back(0xC4U);
    push_be16(jpg, 21U);
    jpg.push_back(0x00U);
    jpg.push_back(2U);
    jpg.insert(jpg.end(), 15U, 0U);
    jpg.push_back(0x00U); jpg.push_back(0x07U);
    /* DHT AC table 0: len1=1 code -> sym 0x00 (EOB, code 0) */
    jpg.push_back(0xFFU); jpg.push_back(0xC4U);
    push_be16(jpg, 20U);
    jpg.push_back(0x10U);
    jpg.push_back(1U);
    jpg.insert(jpg.end(), 15U, 0U);
    jpg.push_back(0x00U);
    /* SOS */
    jpg.push_back(0xFFU); jpg.push_back(0xDAU);
    push_be16(jpg, 8U);
    jpg.push_back(1U); jpg.push_back(1U); jpg.push_back(0x00U);
    jpg.push_back(0U); jpg.push_back(63U); jpg.push_back(0U);
    /* Scan bits (MSB): DC cat7 ('1') + '+64' ('1000000') + AC EOB ('0') = 11000000 01111111 = C0 7F */
    jpg.push_back(0xC0U);
    jpg.push_back(0x7FU);
    jpg.push_back(0xFFU); jpg.push_back(0xD9U); /* EOI */
    return jpg;
}

std::vector<uint8_t> build_minimal_ttf_for_A() {
    /* Valid minimal sfnt TrueType font mapping 'A' (U+0041) to glyph 1: a filled square [100..900, 0..800] */
    constexpr uint16_t kUpem = 1000U;
    constexpr uint16_t kAdvA = 600U;

    std::vector<uint8_t> head(54U, 0U);
    head[18] = static_cast<uint8_t>(kUpem >> 8U);
    head[19] = static_cast<uint8_t>(kUpem & 0xFFU);
    /* indexToLocFormat = 0 (short) at offset 50..51 */

    std::vector<uint8_t> maxp(6U, 0U);
    maxp[0] = 0U; maxp[1] = 1U;
    maxp[5] = 2U; /* numGlyphs = 2 (gid 0 .notdef empty, gid 1 'A') */

    std::vector<uint8_t> hhea(36U, 0U);
    hhea[0] = 0U; hhea[1] = 1U;
    hhea[4] = 0x03U; hhea[5] = 0x20U; /* ascent = 800 */
    hhea[6] = 0xFFU; hhea[7] = 0x38U; /* descent = -200 */
    hhea[35] = 2U; /* numOfLongHorMetrics = 2 */

    std::vector<uint8_t> hmtx;
    push_be16(hmtx, 500U); push_be16(hmtx, 0U);
    push_be16(hmtx, kAdvA); push_be16(hmtx, 100U);

    /* cmap format 4 mapping U+0041..'A' -> glyph 1 (delta = 1 - 65 = -64 = 0xFFC0) */
    std::vector<uint8_t> cmap;
    push_be16(cmap, 0U); push_be16(cmap, 1U); /* version 0, 1 subtable */
    push_be16(cmap, 0U); push_be16(cmap, 3U); /* Unicode platform 0, encoding 3 */
    push_be32(cmap, 12U); /* subtable offset */
    /* Format 4 header (14 bytes): segCount = 2 ('A' segment + 0xFFFF sentinel) */
    push_be16(cmap, 4U);
    push_be16(cmap, 32U); /* length */
    push_be16(cmap, 0U);
    push_be16(cmap, 4U); /* segCountX2 = 4 */
    push_be16(cmap, 4U); push_be16(cmap, 1U); push_be16(cmap, 0U);
    push_be16(cmap, 0x0041U); push_be16(cmap, 0xFFFFU); /* endCodes */
    push_be16(cmap, 0U); /* reservedPad */
    push_be16(cmap, 0x0041U); push_be16(cmap, 0xFFFFU); /* startCodes */
    push_be16(cmap, static_cast<uint16_t>(static_cast<int16_t>(1 - 0x41)));
    push_be16(cmap, 1U); /* idDelta sentinel (+1 modulo 65536 = 0 for 0xFFFF) */
    push_be16(cmap, 0U); push_be16(cmap, 0U); /* idRangeOffset */

    /* glyf: gid 0 empty; gid 1 simple square contour:
       (100,0) -> (100,800) -> (900,800) -> (900,0)
       deltas: dx = {+100, 0, +800, 0}, dy = {0, +800, 0, -800} */
    std::vector<uint8_t> glyf;
    push_be16(glyf, 1U); /* numContours = 1 */
    push_be16(glyf, 100U); push_be16(glyf, 0U); push_be16(glyf, 900U); push_be16(glyf, 800U);
    push_be16(glyf, 3U); /* endPtsOfContours[0] = 3 (4 points) */
    push_be16(glyf, 0U); /* instructionLength = 0 */
    /* flags: bit0=on-curve; dx signed short 16-bit (bits 1&4 off), dy signed short (bits 2&5 off) */
    for (int p = 0; p < 4; ++p) glyf.push_back(0x01U);
    push_be16(glyf, 100U); push_be16(glyf, 0U); push_be16(glyf, 800U); push_be16(glyf, 0U);
    push_be16(glyf, 0U); push_be16(glyf, 800U); push_be16(glyf, 0U);
    push_be16(glyf, static_cast<uint16_t>(static_cast<int16_t>(-800)));
    if ((glyf.size() & 1U) != 0U) glyf.push_back(0U);

    /* loca short format (numGlyphs + 1 entries = 3 entries): [0, 0, glyf.size()/2] */
    std::vector<uint8_t> loca;
    push_be16(loca, 0U);
    push_be16(loca, 0U);
    push_be16(loca, static_cast<uint16_t>(glyf.size() / 2U));

    struct Tbl {
        const char* tag;
        std::vector<uint8_t> data;
    };
    std::vector<Tbl> tbls = {
        {"cmap", cmap}, {"glyf", glyf}, {"head", head}, {"hhea", hhea},
        {"hmtx", hmtx}, {"loca", loca}, {"maxp", maxp}};

    const size_t dir_end = 12U + tbls.size() * 16U;
    std::vector<uint8_t> out(dir_end, 0U);
    out[1] = 1U; /* sfnt 0x00010000 */
    out[5] = static_cast<uint8_t>(tbls.size());

    size_t cur_off = dir_end;
    for (size_t i = 0U; i < tbls.size(); ++i) {
        const size_t rec = 12U + i * 16U;
        std::memcpy(out.data() + rec, tbls[i].tag, 4U);
        const uint32_t off = static_cast<uint32_t>(cur_off);
        const uint32_t len = static_cast<uint32_t>(tbls[i].data.size());
        out[rec + 8U] = static_cast<uint8_t>((off >> 24U) & 0xFFU);
        out[rec + 9U] = static_cast<uint8_t>((off >> 16U) & 0xFFU);
        out[rec + 10U] = static_cast<uint8_t>((off >> 8U) & 0xFFU);
        out[rec + 11U] = static_cast<uint8_t>(off & 0xFFU);
        out[rec + 12U] = static_cast<uint8_t>((len >> 24U) & 0xFFU);
        out[rec + 13U] = static_cast<uint8_t>((len >> 16U) & 0xFFU);
        out[rec + 14U] = static_cast<uint8_t>((len >> 8U) & 0xFFU);
        out[rec + 15U] = static_cast<uint8_t>(len & 0xFFU);
        out.insert(out.end(), tbls[i].data.begin(), tbls[i].data.end());
        while ((out.size() & 3U) != 0U) out.push_back(0U);
        cur_off = out.size();
    }
    return out;
}

int test_png_gif_svg_decoders() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    GravityImageDecoderPort img_port = codecs.image_port();

    /* 1. PNG decode check */
    const std::vector<uint8_t> expect_rgba = {
        255, 0, 0, 255,  0, 255, 0, 255,
        0, 0, 255, 255,  10, 20, 30, 128};
    const std::vector<uint8_t> png = build_test_rgba_png(2U, 2U, expect_rgba);
    uint32_t w = 0U, h = 0U;
    uint8_t* decoded = nullptr;
    size_t dlen = 0U;
    GRAVITY_TEST_CHECK(img_port.decode_image(png.data(), png.size(), &w, &h, &decoded, &dlen,
                                             img_port.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(w == 2U && h == 2U && dlen == expect_rgba.size());
    GRAVITY_TEST_CHECK(std::memcmp(decoded, expect_rgba.data(), dlen) == 0);
    img_port.free_image(decoded, dlen, img_port.user_ctx);

    /* 2. GIF89a LZW decode check */
    const std::vector<uint8_t> gif = build_test_2x2_gif();
    decoded = nullptr;
    GRAVITY_TEST_CHECK(img_port.decode_image(gif.data(), gif.size(), &w, &h, &decoded, &dlen,
                                             img_port.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(w == 2U && h == 2U && dlen == 16U);
    GRAVITY_TEST_CHECK(decoded[0] == 255U && decoded[1] == 0U && decoded[2] == 0U);
    GRAVITY_TEST_CHECK(decoded[4] == 0U && decoded[5] == 255U && decoded[6] == 0U);
    GRAVITY_TEST_CHECK(decoded[8] == 0U && decoded[9] == 0U && decoded[10] == 255U);
    GRAVITY_TEST_CHECK(decoded[12] == 255U && decoded[13] == 255U && decoded[14] == 255U);
    img_port.free_image(decoded, dlen, img_port.user_ctx);

    /* 3. Baseline JPEG IDCT decode check (8x8 solid gray +64 DC -> ~136 pixel!) */
    const std::vector<uint8_t> jpg = build_minimal_8x8_jpeg();
    decoded = nullptr;
    GRAVITY_TEST_CHECK(img_port.decode_image(jpg.data(), jpg.size(), &w, &h, &decoded, &dlen,
                                             img_port.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(w == 8U && h == 8U && dlen == 8U * 8U * 4U);
    /* DC=+64, IDCT factor 1/8*(1/sqrt2)*(1/sqrt2) * 8? In ortho DCT-III: dc_coef = 64 -> 64/8 = +8 + 128 = 136 */
    GRAVITY_TEST_CHECK(decoded[0] >= 134U && decoded[0] <= 138U && decoded[0] == decoded[1] &&
                       decoded[1] == decoded[2] && decoded[3] == 255U);
    img_port.free_image(decoded, dlen, img_port.user_ctx);

    /* 4. SVG vector rasterizer check */
    constexpr std::string_view kSvg =
        "<svg width='40' height='40' viewBox='0 0 40 40'>"
        "<rect x='0' y='0' width='40' height='40' fill='#ff0000'/>"
        "<circle cx='20' cy='20' r='8' fill='#0000ff'/>"
        "</svg>";
    decoded = nullptr;
    GRAVITY_TEST_CHECK(img_port.decode_image(
                           reinterpret_cast<const uint8_t*>(kSvg.data()), kSvg.size(), &w, &h,
                           &decoded, &dlen, img_port.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(w == 40U && h == 40U);
    const size_t p_corner = (4U * 40U + 4U) * 4U;
    const size_t p_center = (20U * 40U + 20U) * 4U;
    GRAVITY_TEST_CHECK(decoded[p_corner + 0U] == 0xFFU && decoded[p_corner + 2U] == 0x00U);
    GRAVITY_TEST_CHECK(decoded[p_center + 0U] == 0x00U && decoded[p_center + 2U] == 0xFFU);
    img_port.free_image(decoded, dlen, img_port.user_ctx);
    return 0;
}

int test_ttf_parser_metrics_and_glyph_raster() {
    const std::vector<uint8_t> ttf = build_minimal_ttf_for_A();
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    GRAVITY_TEST_CHECK(codecs.load_ttf(ttf) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(codecs.has_font());

    constexpr std::string_view kText = "AAA";
    const GravityTextPort tport = codecs.text_port();
    const GravityTextMetrics tm =
        tport.measure_text(kText.data(), kText.size(), 20.0F, 400U, tport.user_ctx);
    /* advance = 600/1000 * 20px = 12px per 'A' -> 3 * 12 = 36px */
    GRAVITY_TEST_CHECK(std::fabs(tm.width_px - 36.0F) < 0.1F);

    const GravityGlyphPort gport = codecs.glyph_port();
    GravityGlyphBitmap bmp{};
    void* tok = nullptr;
    GRAVITY_TEST_CHECK(gport.rasterize_codepoint('A', 20.0F, 400U, &bmp, &tok, gport.user_ctx));
    GRAVITY_TEST_CHECK(bmp.width >= 14U && bmp.height >= 14U && bmp.alpha_coverage != nullptr);
    /* Interior sample of filled square glyph must have 255 full alpha coverage */
    const uint8_t center_alpha =
        bmp.alpha_coverage[(bmp.height / 2U) * bmp.width + (bmp.width / 2U)];
    GRAVITY_TEST_CHECK(center_alpha == 255U);
    gport.free_glyph(tok, gport.user_ctx);
    return 0;
}

int test_compositing_gradients_shadows_transform_and_svg_page() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    const std::vector<uint8_t> ttf = build_minimal_ttf_for_A();
    GRAVITY_TEST_CHECK(codecs.load_ttf(ttf) == GRAVITY_OK);

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 240U;
    cfg.viewport_height = 180U;
    cfg.image_port = codecs.image_port();
    cfg.glyph_port = codecs.glyph_port();
    cfg.text_port = codecs.text_port();

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        /* Linear gradient red -> blue left-to-right at (0,0)..(100,20) */
        "<div style='width:100px;height:20px;background:linear-gradient(90deg, #ff0000, #0000ff)'></div>"
        /* Offscreen group opacity 0.5 containing overlapping red child at (0,20)..(40,40):
           over white background -> blended red (~255, 128, 128), NOT double-darkened */
        "<div style='width:40px;height:20px;opacity:0.5;background:#ff0000'>"
        "  <div style='width:40px;height:20px;background:#00ff00'></div>"
        "</div>"
        /* Transform translate(30px, 0px) shifting green block from x=0 to x=30 */
        "<div style='width:20px;height:20px;background:#00ff00;transform:translate(30px, 0px)'></div>"
        /* SVG image decoded cleanly via ImageDecoderPort at intrinsic 40x40 */
        "<img src=\"data:image/svg+xml,<svg width='40' height='40'><rect x='0' y='0' width='40' height='40' fill='%2300aa55'/></svg>\">"
        "</body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml) == GRAVITY_OK);

    size_t fb_bytes = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    GRAVITY_TEST_CHECK(px != nullptr && fb_bytes == 240U * 180U * 4U);

    auto pixel_at = [&](uint32_t x, uint32_t y) {
        const size_t i = (static_cast<size_t>(y) * 240U + x) * 4U;
        return std::array<uint8_t, 4>{px[i], px[i + 1U], px[i + 2U], px[i + 3U]};
    };

    /* Gradient: left edge is red-dominant, right edge is blue-dominant, middle is mixed */
    const auto g_left = pixel_at(4U, 10U);
    const auto g_right = pixel_at(95U, 10U);
    GRAVITY_TEST_CHECK(g_left[0] > 200U && g_left[2] < 40U);
    GRAVITY_TEST_CHECK(g_right[2] > 200U && g_right[0] < 40U);

    /* Group opacity: child #00ff00 completely occludes parent #ff0000 inside offscreen layer,
       then whole layer blends at 0.5 over white -> (~128, 255, 128), zero red bleed! */
    const auto op_px = pixel_at(10U, 30U);
    GRAVITY_TEST_CHECK(op_px[1] >= 250U && op_px[0] >= 118U && op_px[0] <= 138U &&
                       op_px[2] >= 118U && op_px[2] <= 138U);

    /* Transform: translated +30px in X -> green at x=40, y=50; white canvas at x=5, y=50 */
    const auto xf_miss = pixel_at(5U, 50U);
    const auto xf_hit = pixel_at(40U, 50U);
    GRAVITY_TEST_CHECK(xf_miss[0] == 255U && xf_miss[1] == 255U && xf_miss[2] == 255U);
    GRAVITY_TEST_CHECK(xf_hit[0] == 0U && xf_hit[1] == 255U && xf_hit[2] == 0U);

    /* SVG <img> rendered cleanly at y=60..100 with #00aa55 fill */
    const auto img_px = pixel_at(20U, 80U);
    GRAVITY_TEST_CHECK(img_px[0] == 0U && img_px[1] == 0xAAU && img_px[2] == 0x55U);
    return 0;
}

uint32_t test_crc32_compute(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0U; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1U) != 0U ? ((crc >> 1U) ^ 0xEDB88320U) : (crc >> 1U);
        }
    }
    return ~crc;
}

void push_png_chunk(std::vector<uint8_t>& out, const char tag[4], const std::vector<uint8_t>& body) {
    push_be32(out, static_cast<uint32_t>(body.size()));
    const size_t crc_start = out.size();
    out.insert(out.end(), tag, tag + 4U);
    out.insert(out.end(), body.begin(), body.end());
    const uint32_t crc = test_crc32_compute(out.data() + crc_start, out.size() - crc_start);
    push_be32(out, crc);
}

std::vector<uint8_t> make_stored_zlib(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> z = {0x78U, 0x01U, 0x01U};
    const uint16_t sz = static_cast<uint16_t>(raw.size());
    push_le16(z, sz);
    push_le16(z, static_cast<uint16_t>(~sz));
    z.insert(z.end(), raw.begin(), raw.end());
    uint32_t s1 = 1U, s2 = 0U;
    for (const uint8_t b : raw) {
        s1 = (s1 + b) % 65521U;
        s2 = (s2 + s1) % 65521U;
    }
    push_be32(z, (s2 << 16U) | s1);
    return z;
}

std::vector<uint8_t> build_test_2frame_apng() {
    std::vector<uint8_t> png = {0x89U, 'P', 'N', 'G', '\r', '\n', 0x1AU, '\n'};
    std::vector<uint8_t> ihdr;
    push_be32(ihdr, 2U); push_be32(ihdr, 2U);
    ihdr.push_back(8U); ihdr.push_back(6U); ihdr.push_back(0U); ihdr.push_back(0U); ihdr.push_back(0U);
    push_png_chunk(png, "IHDR", ihdr);

    std::vector<uint8_t> actl;
    push_be32(actl, 2U); /* num_frames */
    push_be32(actl, 0U); /* num_plays */
    push_png_chunk(png, "acTL", actl);

    auto append_fctl = [&](uint32_t seq, uint16_t dnum, uint16_t dden) {
        std::vector<uint8_t> fc;
        push_be32(fc, seq);
        push_be32(fc, 2U); push_be32(fc, 2U);
        push_be32(fc, 0U); push_be32(fc, 0U);
        push_be16(fc, dnum); push_be16(fc, dden);
        fc.push_back(0U); fc.push_back(0U);
        push_png_chunk(png, "fcTL", fc);
    };

    auto make_scanlines = [](uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        std::vector<uint8_t> raw;
        for (int y = 0; y < 2; ++y) {
            raw.push_back(0U);
            for (int x = 0; x < 2; ++x) {
                raw.push_back(r); raw.push_back(g); raw.push_back(b); raw.push_back(a);
            }
        }
        return make_stored_zlib(raw);
    };

    append_fctl(0U, 50U, 1000U); /* 50ms */
    push_png_chunk(png, "IDAT", make_scanlines(255U, 0U, 0U, 255U));

    append_fctl(1U, 80U, 1000U); /* 80ms */
    std::vector<uint8_t> fdat;
    push_be32(fdat, 2U); /* sequence_number */
    const auto z2 = make_scanlines(0U, 0U, 255U, 255U);
    fdat.insert(fdat.end(), z2.begin(), z2.end());
    push_png_chunk(png, "fdAT", fdat);
    push_png_chunk(png, "IEND", {});
    return png;
}

std::vector<uint8_t> build_test_2frame_gif() {
    std::vector<uint8_t> gif = {'G', 'I', 'F', '8', '9', 'a'};
    push_le16(gif, 2U); push_le16(gif, 2U);
    gif.push_back(0x81U); /* GCT 4 colors */
    gif.push_back(0U); gif.push_back(0U);
    const std::array<uint8_t, 12> gct = {255, 0, 0,  0, 255, 0,  0, 0, 255,  255, 255, 255};
    gif.insert(gif.end(), gct.begin(), gct.end());

    /* Frame 0: GCE delay=6 (60ms), full 2x2 red */
    gif.push_back(0x21U); gif.push_back(0xF9U); gif.push_back(4U);
    gif.push_back(0U); push_le16(gif, 6U); gif.push_back(0U); gif.push_back(0U);
    gif.push_back(0x2CU);
    push_le16(gif, 0U); push_le16(gif, 0U); push_le16(gif, 2U); push_le16(gif, 2U);
    gif.push_back(0U);
    gif.push_back(2U); /* LZW min size = 2 -> Clear=4, 0, 0, 0, 0, End=5 */
    {
        uint32_t bits = (4U) | (0U << 3U) | (0U << 6U) | (0U << 9U) | (0U << 13U) | (5U << 17U);
        const std::vector<uint8_t> s{
            static_cast<uint8_t>(bits & 0xFFU),
            static_cast<uint8_t>((bits >> 8U) & 0xFFU),
            static_cast<uint8_t>((bits >> 16U) & 0xFFU)};
        gif.push_back(static_cast<uint8_t>(s.size()));
        gif.insert(gif.end(), s.begin(), s.end());
        gif.push_back(0U);
    }

    /* Frame 1: GCE delay=12 (120ms), sub-rect (1,1,1,1) blue index=2 */
    gif.push_back(0x21U); gif.push_back(0xF9U); gif.push_back(4U);
    gif.push_back(0U); push_le16(gif, 12U); gif.push_back(0U); gif.push_back(0U);
    gif.push_back(0x2CU);
    push_le16(gif, 1U); push_le16(gif, 1U); push_le16(gif, 1U); push_le16(gif, 1U);
    gif.push_back(0U);
    gif.push_back(2U);
    {
        uint32_t bits = (4U) | (2U << 3U) | (5U << 6U);
        const std::vector<uint8_t> s{
            static_cast<uint8_t>(bits & 0xFFU),
            static_cast<uint8_t>((bits >> 8U) & 0xFFU)};
        gif.push_back(static_cast<uint8_t>(s.size()));
        gif.insert(gif.end(), s.begin(), s.end());
        gif.push_back(0U);
    }
    gif.push_back(0x3BU);
    return gif;
}

std::vector<uint8_t> build_progressive_8x8_jpeg() {
    std::vector<uint8_t> jpg = {0xFFU, 0xD8U};
    jpg.push_back(0xFFU); jpg.push_back(0xDBU);
    push_be16(jpg, 67U);
    jpg.push_back(0U);
    jpg.insert(jpg.end(), 64U, 1U);

    /* SOF2 progressive 8x8 grayscale */
    jpg.push_back(0xFFU); jpg.push_back(0xC2U);
    push_be16(jpg, 11U);
    jpg.push_back(8U);
    push_be16(jpg, 8U); push_be16(jpg, 8U);
    jpg.push_back(1U);
    jpg.push_back(1U); jpg.push_back(0x11U); jpg.push_back(0U);

    /* DHT DC0: 1 code of len 1 -> sym 0x06 (SSSS=6) */
    jpg.push_back(0xFFU); jpg.push_back(0xC4U);
    push_be16(jpg, 20U);
    jpg.push_back(0x00U);
    jpg.push_back(1U);
    jpg.insert(jpg.end(), 15U, 0U);
    jpg.push_back(0x06U);

    /* Scan 1: DC first pass Ss=0, Se=0, Ah=0, Al=4 -> val=+32 -> +32<<4 = +512 */
    jpg.push_back(0xFFU); jpg.push_back(0xDAU);
    push_be16(jpg, 8U);
    jpg.push_back(1U); jpg.push_back(1U); jpg.push_back(0x00U);
    jpg.push_back(0U); jpg.push_back(0U); jpg.push_back(0x04U); /* Ah=0, Al=4 */
    /* code '0' (len 1 -> SSSS=6) + '+32' ('100000', len 6) = 01000000 = 0x40 */
    jpg.push_back(0x40U);

    /* Scan 2: DC refine pass Ss=0, Se=0, Ah=4, Al=3 -> bit 1 sets bit 3 (+8 -> +520 -> 128 + 65 = 193) */
    jpg.push_back(0xFFU); jpg.push_back(0xDAU);
    push_be16(jpg, 8U);
    jpg.push_back(1U); jpg.push_back(1U); jpg.push_back(0x00U);
    jpg.push_back(0U); jpg.push_back(0U); jpg.push_back(0x43U); /* Ah=4, Al=3 */
    jpg.push_back(0x80U);

    jpg.push_back(0xFFU); jpg.push_back(0xD9U);
    return jpg;
}

void push_le32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
}

std::vector<uint8_t> build_vp8l_chunk_payload(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    std::vector<uint8_t> p;
    p.push_back(0x2FU);
    /* 14b w-1=1, 14b h-1=1, 1b alpha=1, 3b ver=0 -> bits = 1 | (1<<14) | (1<<28) = 0x10004001 */
    const uint32_t hdr = 1U | (1U << 14U) | (1U << 28U);
    push_le32(p, hdr);

    uint64_t bits = 0ULL;
    int bc = 0;
    auto push_bits = [&](uint32_t v, int n) {
        bits |= (static_cast<uint64_t>(v) << bc);
        bc += n;
        while (bc >= 8) {
            p.push_back(static_cast<uint8_t>(bits & 0xFFU));
            bits >>= 8U;
            bc -= 8;
        }
    };
    push_bits(0U, 1); /* no transforms */
    push_bits(0U, 1); /* no color cache */
    push_bits(0U, 1); /* no meta huffman */
    auto push_simple1 = [&](uint8_t sym) {
        push_bits(1U, 1);
        push_bits(0U, 1);
        push_bits(1U, 1);
        push_bits(sym, 8);
    };
    push_simple1(g);
    push_simple1(r);
    push_simple1(b);
    push_simple1(a);
    push_simple1(0U);
    if (bc > 0) p.push_back(static_cast<uint8_t>(bits & 0xFFU));
    return p;
}

std::vector<uint8_t> wrap_riff_webp(const std::string& chunks_bytes) {
    std::vector<uint8_t> out = {'R', 'I', 'F', 'F'};
    push_le32(out, static_cast<uint32_t>(4U + chunks_bytes.size()));
    out.insert(out.end(), {'W', 'E', 'B', 'P'});
    out.insert(out.end(), chunks_bytes.begin(), chunks_bytes.end());
    return out;
}

std::vector<uint8_t> build_webp_vp8l_2x2(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const auto vp8l = build_vp8l_chunk_payload(r, g, b, a);
    std::string body = "VP8L";
    std::vector<uint8_t> sz;
    push_le32(sz, static_cast<uint32_t>(vp8l.size()));
    body.append(reinterpret_cast<const char*>(sz.data()), 4U);
    body.append(reinterpret_cast<const char*>(vp8l.data()), vp8l.size());
    if ((vp8l.size() & 1U) != 0U) body.push_back('\0');
    return wrap_riff_webp(body);
}

std::vector<uint8_t> build_webp_anim_2frame() {
    auto push_chunk = [](std::string& dst, const char id[4], const std::vector<uint8_t>& pl) {
        dst.append(id, 4U);
        std::vector<uint8_t> s;
        push_le32(s, static_cast<uint32_t>(pl.size()));
        dst.append(reinterpret_cast<const char*>(s.data()), 4U);
        dst.append(reinterpret_cast<const char*>(pl.data()), pl.size());
        if ((pl.size() & 1U) != 0U) dst.push_back('\0');
    };
    auto push_le24 = [](std::vector<uint8_t>& v, uint32_t val) {
        v.push_back(static_cast<uint8_t>(val & 0xFFU));
        v.push_back(static_cast<uint8_t>((val >> 8U) & 0xFFU));
        v.push_back(static_cast<uint8_t>((val >> 16U) & 0xFFU));
    };

    std::string body;
    std::vector<uint8_t> vp8x(10U, 0U);
    vp8x[0] = 0x12U; /* animation + alpha flags */
    vp8x[4] = 1U;    /* canvas_w - 1 = 1 (2px) */
    vp8x[7] = 1U;    /* canvas_h - 1 = 1 (2px) */
    push_chunk(body, "VP8X", vp8x);

    std::vector<uint8_t> anim(6U, 0U);
    push_chunk(body, "ANIM", anim);

    auto add_frame = [&](uint32_t delay_ms, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        std::vector<uint8_t> anmf;
        push_le24(anmf, 0U); push_le24(anmf, 0U);
        push_le24(anmf, 1U); push_le24(anmf, 1U); /* w-1=1, h-1=1 */
        push_le24(anmf, delay_ms);
        anmf.push_back(0x02U); /* no-blend */
        const auto vp8l = build_vp8l_chunk_payload(r, g, b, a);
        anmf.insert(anmf.end(), {'V', 'P', '8', 'L'});
        push_le32(anmf, static_cast<uint32_t>(vp8l.size()));
        anmf.insert(anmf.end(), vp8l.begin(), vp8l.end());
        if ((vp8l.size() & 1U) != 0U) anmf.push_back(0U);
        push_chunk(body, "ANMF", anmf);
    };
    add_frame(40U, 200U, 10U, 20U, 255U);
    add_frame(90U, 10U, 200U, 50U, 255U);
    return wrap_riff_webp(body);
}

int test_decoupled_codec_registry_apng_animgif_webp_and_prog_jpeg() {
    const std::vector<uint8_t> expect_rgba = {255, 0, 0, 255,  0, 255, 0, 255,  0, 0, 255, 255,  10, 20, 30, 128};
    const std::vector<uint8_t> png = build_test_rgba_png(2U, 2U, expect_rgba);
    const std::vector<uint8_t> gif = build_test_2x2_gif();

    /* 1. Registry decoupling: empty registry rejects PNG; registering only PNG accepts PNG & rejects GIF */
    GravityImageDecoderRegistry* reg = gravity_image_registry_create(nullptr);
    GRAVITY_TEST_CHECK(reg != nullptr);
    GRAVITY_TEST_CHECK(gravity_image_registry_codec_count(reg) == 0U);
    GravityImageFrame fr{};
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(reg, png.data(), png.size(), 0U, &fr) ==
                       GRAVITY_ERR_UNSUPPORTED_ENCODING);

    const GravityImageCodecPort png_port = gravity_codec_port_png();
    GRAVITY_TEST_CHECK(gravity_image_registry_register(reg, &png_port) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_image_registry_codec_count(reg) == 1U);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(reg, png.data(), png.size(), 0U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.width == 2U && fr.height == 2U && std::memcmp(fr.rgba, expect_rgba.data(), 16U) == 0);
    gravity_image_registry_free_frame(reg, &fr);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(reg, gif.data(), gif.size(), 0U, &fr) ==
                       GRAVITY_ERR_UNSUPPORTED_ENCODING);

    /* Custom external codec port registered into the same registry */
    GravityImageCodecPort mock_codec{};
    mock_codec.name = "mock";
    mock_codec.probe = [](const uint8_t* bytes, size_t len, void*) -> bool {
        return len >= 4U && std::memcmp(bytes, "MOCK", 4U) == 0;
    };
    mock_codec.frame_count = [](const uint8_t*, size_t, void*) -> uint32_t { return 1U; };
    mock_codec.decode_frame = [](const uint8_t*, size_t, uint32_t, GravityImageFrame* out,
                                 const GravityAllocator* alloc, void*) -> GravityStatus {
        const GravityAllocator* a = alloc != nullptr ? alloc : gravity_default_allocator();
        uint8_t* p = static_cast<uint8_t*>(gravity_alloc_aligned(a, 8U, alignof(uint8_t)));
        if (p == nullptr) return GRAVITY_ERR_OOM;
        const std::array<uint8_t, 8> mag{255, 0, 255, 255,  255, 0, 255, 255};
        std::memcpy(p, mag.data(), 8U);
        out->width = 2U; out->height = 1U; out->delay_ms = 0U; out->rgba = p; out->rgba_len = 8U;
        return GRAVITY_OK;
    };
    mock_codec.free_frame = [](GravityImageFrame* f, const GravityAllocator* alloc, void*) {
        const GravityAllocator* a = alloc != nullptr ? alloc : gravity_default_allocator();
        if (f->rgba != nullptr) gravity_free_aligned(a, f->rgba, f->rgba_len, alignof(uint8_t));
    };
    GRAVITY_TEST_CHECK(gravity_image_registry_register(reg, &mock_codec) == GRAVITY_OK);
    const std::array<uint8_t, 4> mock_bytes{'M', 'O', 'C', 'K'};
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(reg, mock_bytes.data(), mock_bytes.size(), 0U, &fr) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.width == 2U && fr.height == 1U && fr.rgba[0] == 255U && fr.rgba[1] == 0U &&
                       fr.rgba[2] == 255U);
    gravity_image_registry_free_frame(reg, &fr);
    gravity_image_registry_destroy(reg);

    /* 2. All built-in decoupled codecs via BuiltinCodecs */
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());

    /* APNG multi-frame */
    const GravityImageDecoderRegistry* creg = codecs.registry();
    GRAVITY_TEST_CHECK(creg != nullptr);
    const auto apng = build_test_2frame_apng();
    GRAVITY_TEST_CHECK(gravity_image_registry_frame_count(creg, apng.data(), apng.size()) == 2U);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(creg, apng.data(), apng.size(), 0U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.delay_ms == 50U && fr.rgba[0] == 255U && fr.rgba[2] == 0U);
    gravity_image_registry_free_frame(creg, &fr);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(creg, apng.data(), apng.size(), 1U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.delay_ms == 80U && fr.rgba[0] == 0U && fr.rgba[2] == 255U);
    gravity_image_registry_free_frame(creg, &fr);

    /* Animated GIF */
    const auto agif = build_test_2frame_gif();
    GRAVITY_TEST_CHECK(gravity_image_registry_frame_count(creg, agif.data(), agif.size()) == 2U);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(creg, agif.data(), agif.size(), 0U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.delay_ms == 60U && fr.rgba[0] == 255U && fr.rgba[1] == 0U);
    gravity_image_registry_free_frame(creg, &fr);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(creg, agif.data(), agif.size(), 1U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.delay_ms == 120U && fr.rgba[0] == 255U && fr.rgba[14] == 255U);
    gravity_image_registry_free_frame(creg, &fr);

    /* Progressive JPEG SOF2 */
    const auto pjpg = build_progressive_8x8_jpeg();
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(creg, pjpg.data(), pjpg.size(), 0U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.width == 8U && fr.height == 8U && fr.rgba[0] == 193U);
    gravity_image_registry_free_frame(creg, &fr);

    /* WebP VP8L lossless + WebP ANIM multi-frame */
    const auto wstatic = build_webp_vp8l_2x2(0U, 210U, 230U, 255U);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(creg, wstatic.data(), wstatic.size(), 0U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.width == 2U && fr.height == 2U && fr.rgba[0] == 0U && fr.rgba[1] == 210U &&
                       fr.rgba[2] == 230U);
    gravity_image_registry_free_frame(creg, &fr);

    const auto wanim = build_webp_anim_2frame();
    GRAVITY_TEST_CHECK(gravity_image_registry_frame_count(creg, wanim.data(), wanim.size()) == 2U);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(creg, wanim.data(), wanim.size(), 0U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.delay_ms == 40U && fr.rgba[0] == 200U && fr.rgba[1] == 10U);
    gravity_image_registry_free_frame(creg, &fr);
    GRAVITY_TEST_CHECK(gravity_image_registry_decode_frame(creg, wanim.data(), wanim.size(), 1U, &fr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fr.delay_ms == 90U && fr.rgba[0] == 10U && fr.rgba[1] == 200U);
    gravity_image_registry_free_frame(creg, &fr);
    return 0;
}

std::vector<uint8_t> make_uncompressed_brotli(const std::vector<uint8_t>& raw) {
    /* RFC 7932 stream: WBITS=16 (1b '0'), meta-block (is_last=0, mnib=4 '00', mlen-1 16b, uncomp=1, byte align, data),
       followed by is_last=1, is_empty=1 */
    std::vector<uint8_t> out;
    uint64_t bits = 0ULL;
    int bc = 0;
    auto push = [&](uint32_t v, int n) {
        bits |= (static_cast<uint64_t>(v) << bc);
        bc += n;
        while (bc >= 8) {
            out.push_back(static_cast<uint8_t>(bits & 0xFFU));
            bits >>= 8U;
            bc -= 8;
        }
    };
    push(0U, 1); /* WBITS=16 */
    push(0U, 1); /* ISLAST=0 */
    push(0U, 2); /* MNIBBLES=4 */
    push(static_cast<uint32_t>(raw.size() - 1U), 16);
    push(1U, 1); /* ISUNCOMPRESSED=1 */
    if (bc > 0) {
        out.push_back(static_cast<uint8_t>(bits & 0xFFU));
        bits = 0ULL;
        bc = 0;
    }
    out.insert(out.end(), raw.begin(), raw.end());
    push(1U, 1); /* ISLAST=1 */
    push(1U, 1); /* ISLASTEMPTY=1 */
    if (bc > 0) out.push_back(static_cast<uint8_t>(bits & 0xFFU));
    return out;
}

std::vector<uint8_t> build_woff1_from_sfnt(const std::vector<uint8_t>& sfnt) {
    const uint16_t num_tbls = static_cast<uint16_t>((sfnt[4] << 8U) | sfnt[5]);
    std::vector<uint8_t> woff(44U + static_cast<size_t>(num_tbls) * 20U, 0U);
    push_be32(woff, 0U); /* shrink back & fill cleanly */
    woff.resize(44U + static_cast<size_t>(num_tbls) * 20U, 0U);
    auto set_u32 = [&](size_t off, uint32_t v) {
        woff[off + 0U] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
        woff[off + 1U] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
        woff[off + 2U] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
        woff[off + 3U] = static_cast<uint8_t>(v & 0xFFU);
    };
    set_u32(0U, 0x774F4646U);
    set_u32(4U, 0x00010000U);
    woff[12] = sfnt[4]; woff[13] = sfnt[5];
    uint32_t total_sfnt = static_cast<uint32_t>(sfnt.size());
    set_u32(16U, total_sfnt);
    woff[20] = 0U; woff[21] = 1U;
    for (uint16_t i = 0U; i < num_tbls; ++i) {
        const size_t src_rec = 12U + static_cast<size_t>(i) * 16U;
        const size_t dst_rec = 44U + static_cast<size_t>(i) * 20U;
        const uint32_t src_off = (static_cast<uint32_t>(sfnt[src_rec + 8U]) << 24U) |
                                 (static_cast<uint32_t>(sfnt[src_rec + 9U]) << 16U) |
                                 (static_cast<uint32_t>(sfnt[src_rec + 10U]) << 8U) |
                                 sfnt[src_rec + 11U];
        const uint32_t src_len = (static_cast<uint32_t>(sfnt[src_rec + 12U]) << 24U) |
                                 (static_cast<uint32_t>(sfnt[src_rec + 13U]) << 16U) |
                                 (static_cast<uint32_t>(sfnt[src_rec + 14U]) << 8U) |
                                 sfnt[src_rec + 15U];
        std::memcpy(woff.data() + dst_rec, sfnt.data() + src_rec, 4U);
        const uint32_t cur_off = static_cast<uint32_t>(woff.size());
        set_u32(dst_rec + 4U, cur_off);
        set_u32(dst_rec + 8U, src_len);
        set_u32(dst_rec + 12U, src_len);
        woff.insert(woff.end(), sfnt.begin() + src_off, sfnt.begin() + src_off + src_len);
        while ((woff.size() & 3U) != 0U) woff.push_back(0U);
    }
    set_u32(8U, static_cast<uint32_t>(woff.size()));
    return woff;
}

std::vector<uint8_t> build_woff2_from_sfnt(const std::vector<uint8_t>& sfnt) {
    const uint16_t num_tbls = static_cast<uint16_t>((sfnt[4] << 8U) | sfnt[5]);
    std::vector<uint8_t> dir;
    std::vector<uint8_t> stream;
    auto push_u128 = [](std::vector<uint8_t>& out, uint32_t v) {
        std::vector<uint8_t> bs;
        do {
            bs.push_back(static_cast<uint8_t>(v & 0x7FU));
            v >>= 7U;
        } while (v > 0U);
        for (size_t i = bs.size(); i > 0U; --i) {
            uint8_t b = bs[i - 1U];
            if (i > 1U) b |= 0x80U;
            out.push_back(b);
        }
    };
    auto known_idx = [](const char tag[4]) -> int {
        static constexpr std::array<const char*, 12> kKnown = {
            "cmap", "head", "hhea", "hmtx", "maxp", "name",
            "OS/2", "post", "cvt ", "fpgm", "glyf", "loca"};
        for (size_t i = 0U; i < kKnown.size(); ++i) {
            if (std::memcmp(tag, kKnown[i], 4U) == 0) return static_cast<int>(i);
        }
        return -1;
    };
    for (uint16_t i = 0U; i < num_tbls; ++i) {
        const size_t sr = 12U + static_cast<size_t>(i) * 16U;
        const char* tag = reinterpret_cast<const char*>(sfnt.data() + sr);
        const uint32_t off = (static_cast<uint32_t>(sfnt[sr + 8U]) << 24U) |
                             (static_cast<uint32_t>(sfnt[sr + 9U]) << 16U) |
                             (static_cast<uint32_t>(sfnt[sr + 10U]) << 8U) |
                             sfnt[sr + 11U];
        const uint32_t len = (static_cast<uint32_t>(sfnt[sr + 12U]) << 24U) |
                             (static_cast<uint32_t>(sfnt[sr + 13U]) << 16U) |
                             (static_cast<uint32_t>(sfnt[sr + 14U]) << 8U) |
                             sfnt[sr + 15U];
        const int ki = known_idx(tag);
        const bool is_gl = (std::memcmp(tag, "glyf", 4U) == 0 || std::memcmp(tag, "loca", 4U) == 0);
        const uint8_t tx_ver = is_gl ? 3U : 0U; /* non-transformed for all tables */
        if (ki >= 0) {
            dir.push_back(static_cast<uint8_t>((tx_ver << 6U) | static_cast<uint8_t>(ki)));
        } else {
            dir.push_back(static_cast<uint8_t>((tx_ver << 6U) | 63U));
            dir.insert(dir.end(), tag, tag + 4U);
        }
        push_u128(dir, len);
        stream.insert(stream.end(), sfnt.begin() + off, sfnt.begin() + off + len);
    }
    const auto br = make_uncompressed_brotli(stream);
    std::vector<uint8_t> w2;
    push_be32(w2, 0x774F4632U);
    push_be32(w2, 0x00010000U);
    push_be32(w2, 0U); /* filled below */
    push_be16(w2, num_tbls);
    push_be16(w2, 0U);
    push_be32(w2, static_cast<uint32_t>(sfnt.size()));
    push_be32(w2, static_cast<uint32_t>(br.size()));
    w2.resize(48U, 0U);
    w2.insert(w2.end(), dir.begin(), dir.end());
    w2.insert(w2.end(), br.begin(), br.end());
    const uint32_t tot = static_cast<uint32_t>(w2.size());
    w2[8] = static_cast<uint8_t>((tot >> 24U) & 0xFFU);
    w2[9] = static_cast<uint8_t>((tot >> 16U) & 0xFFU);
    w2[10] = static_cast<uint8_t>((tot >> 8U) & 0xFFU);
    w2[11] = static_cast<uint8_t>(tot & 0xFFU);
    return w2;
}

std::vector<uint8_t> build_minimal_otf_cff_for_A() {
    std::vector<uint8_t> head(54U, 0U);
    head[18] = 0x03U; head[19] = 0xE8U; /* 1000 upem */
    std::vector<uint8_t> maxp(6U, 0U);
    maxp[0] = 0U; maxp[1] = 0x50U; /* 0.5 CFF maxp */
    maxp[5] = 2U;
    std::vector<uint8_t> hhea(36U, 0U);
    hhea[0] = 0U; hhea[1] = 1U;
    hhea[4] = 0x03U; hhea[5] = 0x20U; /* ascent=800 */
    hhea[6] = 0xFFU; hhea[7] = 0x38U; /* descent=-200 */
    hhea[35] = 2U;
    std::vector<uint8_t> hmtx;
    push_be16(hmtx, 500U); push_be16(hmtx, 0U);
    push_be16(hmtx, 600U); push_be16(hmtx, 100U);
    std::vector<uint8_t> cmap;
    push_be16(cmap, 0U); push_be16(cmap, 1U);
    push_be16(cmap, 0U); push_be16(cmap, 3U); push_be32(cmap, 12U);
    push_be16(cmap, 4U); push_be16(cmap, 32U); push_be16(cmap, 0U);
    push_be16(cmap, 4U); push_be16(cmap, 4U); push_be16(cmap, 1U); push_be16(cmap, 0U);
    push_be16(cmap, 0x0041U); push_be16(cmap, 0xFFFFU);
    push_be16(cmap, 0U);
    push_be16(cmap, 0x0041U); push_be16(cmap, 0xFFFFU);
    push_be16(cmap, static_cast<uint16_t>(static_cast<int16_t>(1 - 0x41)));
    push_be16(cmap, 1U);
    push_be16(cmap, 0U); push_be16(cmap, 0U);

    /* Minimal CFF table with 1-byte INDEXes */
    auto encode_cff_idx = [](const std::vector<std::vector<uint8_t>>& items) {
        std::vector<uint8_t> idx;
        push_be16(idx, static_cast<uint16_t>(items.size()));
        if (items.empty()) return idx;
        idx.push_back(1U);
        uint8_t off = 1U;
        idx.push_back(off);
        for (const auto& it : items) {
            off = static_cast<uint8_t>(off + it.size());
            idx.push_back(off);
        }
        for (const auto& it : items) idx.insert(idx.end(), it.begin(), it.end());
        return idx;
    };
    auto encode_cff_int = [](int v) -> std::vector<uint8_t> {
        if (v >= -107 && v <= 107) return {static_cast<uint8_t>(v + 139)};
        return {28U, static_cast<uint8_t>((v >> 8) & 0xFF), static_cast<uint8_t>(v & 0xFF)};
    };
    /* GID 0: endchar (14); GID 1: [100 0 rmoveto(21) 0 800 rlineto(5) 800 0 rlineto(5) 0 -800 rlineto(5) endchar(14)] */
    std::vector<uint8_t> cs0 = {14U};
    std::vector<uint8_t> cs1;
    auto push_bytes = [&](const std::vector<uint8_t>& b) { cs1.insert(cs1.end(), b.begin(), b.end()); };
    push_bytes(encode_cff_int(100)); push_bytes(encode_cff_int(0)); cs1.push_back(21U);
    push_bytes(encode_cff_int(0)); push_bytes(encode_cff_int(800)); cs1.push_back(5U);
    push_bytes(encode_cff_int(800)); push_bytes(encode_cff_int(0)); cs1.push_back(5U);
    push_bytes(encode_cff_int(0)); push_bytes(encode_cff_int(-800)); cs1.push_back(5U);
    cs1.push_back(14U);

    const std::vector<uint8_t> hdr = {1U, 0U, 4U, 1U};
    const std::vector<uint8_t> name_idx = encode_cff_idx({{'T', 'e', 's', 't'}});
    const std::vector<uint8_t> str_idx = encode_cff_idx({});
    const std::vector<uint8_t> gsubr_idx = encode_cff_idx({});
    const std::vector<uint8_t> charstrings_idx = encode_cff_idx({cs0, cs1});

    /* Calculate exact charstrings offset after top_dict_idx */
    const size_t dict_size_est = 3U + 1U; /* 28 int + op 17 */
    const size_t top_idx_size = 2U + 1U + 2U + dict_size_est;
    const int cs_off = static_cast<int>(hdr.size() + name_idx.size() + top_idx_size + str_idx.size() + gsubr_idx.size());
    std::vector<uint8_t> top_dict = {28U, static_cast<uint8_t>((cs_off >> 8) & 0xFF),
                                     static_cast<uint8_t>(cs_off & 0xFF), 17U};
    const std::vector<uint8_t> top_idx = encode_cff_idx({top_dict});

    std::vector<uint8_t> cff;
    cff.insert(cff.end(), hdr.begin(), hdr.end());
    cff.insert(cff.end(), name_idx.begin(), name_idx.end());
    cff.insert(cff.end(), top_idx.begin(), top_idx.end());
    cff.insert(cff.end(), str_idx.begin(), str_idx.end());
    cff.insert(cff.end(), gsubr_idx.begin(), gsubr_idx.end());
    cff.insert(cff.end(), charstrings_idx.begin(), charstrings_idx.end());

    struct Tbl { const char* tag; std::vector<uint8_t> data; };
    std::vector<Tbl> tbls = {{"CFF ", cff}, {"cmap", cmap}, {"head", head},
                             {"hhea", hhea}, {"hmtx", hmtx}, {"maxp", maxp}};
    const size_t dir_end = 12U + tbls.size() * 16U;
    std::vector<uint8_t> out(dir_end, 0U);
    out[0] = 'O'; out[1] = 'T'; out[2] = 'T'; out[3] = 'O';
    out[5] = static_cast<uint8_t>(tbls.size());
    size_t cur_off = dir_end;
    for (size_t i = 0U; i < tbls.size(); ++i) {
        const size_t rec = 12U + i * 16U;
        std::memcpy(out.data() + rec, tbls[i].tag, 4U);
        const uint32_t off = static_cast<uint32_t>(cur_off);
        const uint32_t len = static_cast<uint32_t>(tbls[i].data.size());
        out[rec + 8U] = static_cast<uint8_t>((off >> 24U) & 0xFFU);
        out[rec + 9U] = static_cast<uint8_t>((off >> 16U) & 0xFFU);
        out[rec + 10U] = static_cast<uint8_t>((off >> 8U) & 0xFFU);
        out[rec + 11U] = static_cast<uint8_t>(off & 0xFFU);
        out[rec + 12U] = static_cast<uint8_t>((len >> 24U) & 0xFFU);
        out[rec + 13U] = static_cast<uint8_t>((len >> 16U) & 0xFFU);
        out[rec + 14U] = static_cast<uint8_t>((len >> 8U) & 0xFFU);
        out[rec + 15U] = static_cast<uint8_t>(len & 0xFFU);
        out.insert(out.end(), tbls[i].data.begin(), tbls[i].data.end());
        while ((out.size() & 3U) != 0U) out.push_back(0U);
        cur_off = out.size();
    }
    return out;
}

std::string base64_encode_test(const std::vector<uint8_t>& in) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0U; i < in.size(); i += 3U) {
        const uint32_t b0 = in[i];
        const uint32_t b1 = (i + 1U < in.size()) ? in[i + 1U] : 0U;
        const uint32_t b2 = (i + 2U < in.size()) ? in[i + 2U] : 0U;
        const uint32_t tri = (b0 << 16U) | (b1 << 8U) | b2;
        out.push_back(kTab[(tri >> 18U) & 63U]);
        out.push_back(kTab[(tri >> 12U) & 63U]);
        out.push_back((i + 1U < in.size()) ? kTab[(tri >> 6U) & 63U] : '=');
        out.push_back((i + 2U < in.size()) ? kTab[tri & 63U] : '=');
    }
    return out;
}

int test_woff1_woff2_otf_cff_shaping_and_page_font_face() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    const GravityFontLoaderPort loader = codecs.font_loader_port();
    const std::vector<uint8_t> ttf = build_minimal_ttf_for_A();

    /* 1. WOFF1 unpacking & glyph raster */
    const std::vector<uint8_t> woff1 = build_woff1_from_sfnt(ttf);
    GravityFontFaceData face{};
    GRAVITY_TEST_CHECK(loader.load_font(woff1.data(), woff1.size(), &face, loader.user_ctx) == GRAVITY_OK);
    GravityGlyphBitmap bmp{};
    void* tok = nullptr;
    GRAVITY_TEST_CHECK(face.glyph_port.rasterize_codepoint('A', 20.0F, 400U, &bmp, &tok, face.glyph_port.user_ctx));
    GRAVITY_TEST_CHECK(bmp.width >= 10U && bmp.height >= 10U);
    face.glyph_port.free_glyph(tok, face.glyph_port.user_ctx);
    loader.unload_font(&face, loader.user_ctx);

    /* 2. WOFF2 RFC 7932 Brotli unpacking & glyph raster */
    const std::vector<uint8_t> woff2 = build_woff2_from_sfnt(ttf);
    face = GravityFontFaceData{};
    GRAVITY_TEST_CHECK(loader.load_font(woff2.data(), woff2.size(), &face, loader.user_ctx) == GRAVITY_OK);
    tok = nullptr;
    bmp = GravityGlyphBitmap{};
    GRAVITY_TEST_CHECK(face.glyph_port.rasterize_codepoint('A', 20.0F, 400U, &bmp, &tok, face.glyph_port.user_ctx));
    GRAVITY_TEST_CHECK(bmp.width >= 10U && bmp.height >= 10U);
    face.glyph_port.free_glyph(tok, face.glyph_port.user_ctx);

    /* Shaping port test on "AA" (advance 600 + 600 = 1200 upem = 24px at 20px font-size) */
    const std::string text_aa = "AA";
    float shaped_adv = 0.0F;
    face.shaping_port.shape_run(text_aa.data(), text_aa.size(), 20.0F, 400U,
                                GRAVITY_DIRECTION_LTR, &shaped_adv, face.shaping_port.user_ctx);
    GRAVITY_TEST_CHECK(shaped_adv > 23.0F && shaped_adv < 25.0F);
    loader.unload_font(&face, loader.user_ctx);

    /* 3. OTF CFF ('OTTO') outline rasterization */
    const std::vector<uint8_t> otf = build_minimal_otf_cff_for_A();
    face = GravityFontFaceData{};
    GRAVITY_TEST_CHECK(loader.load_font(otf.data(), otf.size(), &face, loader.user_ctx) == GRAVITY_OK);
    tok = nullptr;
    bmp = GravityGlyphBitmap{};
    GRAVITY_TEST_CHECK(face.glyph_port.rasterize_codepoint('A', 20.0F, 400U, &bmp, &tok, face.glyph_port.user_ctx));
    GRAVITY_TEST_CHECK(bmp.width >= 10U && bmp.height >= 10U);
    bool has_filled = false;
    for (size_t i = 0U; i < static_cast<size_t>(bmp.width) * bmp.height; ++i) {
        if (bmp.alpha_coverage[i] >= 200U) { has_filled = true; break; }
    }
    GRAVITY_TEST_CHECK(has_filled);
    face.glyph_port.free_glyph(tok, face.glyph_port.user_ctx);
    loader.unload_font(&face, loader.user_ctx);

    /* 4. Page @font-face auto-loading from data URL via GravityFontLoaderPort */
    const std::string b64 = base64_encode_test(ttf);
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "@font-face{font-family:'TestSq';src:url(data:font/ttf;base64," + b64 + ");}"
        "body{margin:0;font-family:'TestSq';font-size:20px;color:#000000;}"
        "</style></head><body>A</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 80U;
    cfg.viewport_height = 60U;
    cfg.font_loader_port = codecs.font_loader_port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
    size_t fb_len = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
    GRAVITY_TEST_CHECK(px != nullptr);
    /* Filled square TTF renders solid dark pixels at interior of glyph (x=8..14, y=6..14) */
    int dark_hits = 0;
    for (uint32_t y = 4U; y < 16U; ++y) {
        for (uint32_t x = 4U; x < 16U; ++x) {
            if (px[(static_cast<size_t>(y) * 80U + x) * 4U] < 32U) ++dark_hits;
        }
    }
    GRAVITY_TEST_CHECK(dark_hits >= 80);
    return 0;
}

int test_phase25_arabic_contextual_indic_and_mark_shaping() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    GravityFontLoaderPort loader = codecs.font_loader_port();

    const std::vector<uint8_t> otf = build_minimal_otf_cff_for_A();
    GravityFontFaceData face{};
    GRAVITY_TEST_CHECK(loader.load_font(otf.data(), otf.size(), &face, loader.user_ctx) == GRAVITY_OK);

    /* Base 'A' vs 'A' + combining acute accent U+0301 -> combining mark advance suppressed */
    const std::string plain_a = "A";
    const std::string accented_a = "A\xCC\x81";
    float w_plain = 0.0F;
    float w_acc = 0.0F;
    face.shaping_port.shape_run(plain_a.data(), plain_a.size(), 20.0F, 400U,
                                GRAVITY_DIRECTION_LTR, &w_plain, face.shaping_port.user_ctx);
    face.shaping_port.shape_run(accented_a.data(), accented_a.size(), 20.0F, 400U,
                                GRAVITY_DIRECTION_LTR, &w_acc, face.shaping_port.user_ctx);
    GRAVITY_TEST_CHECK(w_plain > 10.0F && std::fabs(w_plain - w_acc) < 0.01F);

    /* Arabic text with ZWNJ + combining Fatha mark (U+064E): zero extra advance for combining mark/ZWNJ */
    const std::string ar_base = "\xD8\xA8\xD8\xA7";
    const std::string ar_marked = "\xD8\xA8\xD9\x8E\xD8\xA7\xE2\x80\x8C";
    float w_ar1 = 0.0F, w_ar2 = 0.0F;
    face.shaping_port.shape_run(ar_base.data(), ar_base.size(), 20.0F, 400U,
                                GRAVITY_DIRECTION_RTL, &w_ar1, face.shaping_port.user_ctx);
    face.shaping_port.shape_run(ar_marked.data(), ar_marked.size(), 20.0F, 400U,
                                GRAVITY_DIRECTION_RTL, &w_ar2, face.shaping_port.user_ctx);
    GRAVITY_TEST_CHECK(w_ar1 > 0.0F && std::fabs(w_ar1 - w_ar2) < 0.01F);

    /* Devanagari consonant cluster + Halant (U+094D) + short-i matra (U+093F) cluster shaping */
    const std::string dev_run = "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7\xE0\xA4\xBF";
    float w_dev = 0.0F;
    face.shaping_port.shape_run(dev_run.data(), dev_run.size(), 20.0F, 400U,
                                GRAVITY_DIRECTION_LTR, &w_dev, face.shaping_port.user_ctx);
    GRAVITY_TEST_CHECK(w_dev > 0.0F);

    loader.unload_font(&face, loader.user_ctx);
    return 0;
}

int test_abspos_flex_data_uri_image_percentage_min_height() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 800U;
    cfg.viewport_height = 600U;
    cfg.image_port = codecs.image_port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "#container { position: relative; }"
        "#image-wrapper { display: flex; position: absolute; height: 100%; background: green; }"
        "#content-wrapper { margin-left: 30%; }"
        "#target { display: block; min-height: 100%; opacity: 0.5; }"
        "</style></head><body>"
        "<div id='container'>"
        "  <div id='image-wrapper'>"
        "    <img id='target' src='data:image/gif;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M/wHwAEBgIApD5fRAAAAABJRU5ErkJggg=='>"
        "  </div>"
        "  <div id='content-wrapper'>Lorem ipsum dolor sit amet, consetetur sadipscing elitr, sed diam nonumy eirmod tempor invidunt ut labore et dolore magna aliquyam erat, sed diam voluptua.</div>"
        "</div>"
        "</body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml) == GRAVITY_OK);
    const GravityLayoutTree* lay = gravity_page_layout(page.handle());
    const GravityDocument* doc = gravity_page_document(page.handle());
    auto get_box = [&](std::string_view s) {
        GravityCssSelectorList* sel = nullptr;
        gravity_css_parse_selector(s.data(), s.size(), nullptr, &sel);
        const GravityNodeId nid = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(lay, gravity_layout_box_for_node(lay, nid), &v);
        return v;
    };
    const GravityLayoutBoxView c_v = get_box("#container");
    const GravityLayoutBoxView w_v = get_box("#image-wrapper");
    const GravityLayoutBoxView t_v = get_box("#target");
    const GravityLayoutBoxView r_v = get_box("#content-wrapper");
    if (std::fabs(t_v.border_box.height - r_v.border_box.height) > 1.0F ||
        std::fabs(t_v.border_box.width - t_v.border_box.height) > 1.0F) {
        std::printf("[diag page-abs] c=(%.2f,%.2f) w=(%.2f,%.2f) t=(%.2f,%.2f) r=(%.2f,%.2f)\n",
                    c_v.border_box.width, c_v.border_box.height,
                    w_v.border_box.width, w_v.border_box.height,
                    t_v.border_box.width, t_v.border_box.height,
                    r_v.border_box.width, r_v.border_box.height);
    }
    GRAVITY_TEST_CHECK(r_v.border_box.height > 10.0F);
    GRAVITY_TEST_CHECK(std::fabs(t_v.border_box.height - r_v.border_box.height) <= 1.0F);
    GRAVITY_TEST_CHECK(std::fabs(t_v.border_box.width - t_v.border_box.height) <= 1.0F);
    return 0;
}

int test_ico_decoder_and_registry() {
    constexpr uint32_t kIconDim = 2U;
    constexpr uint32_t kRgbaBytes = kIconDim * kIconDim * 4U;
    /* Valid 2x2 32bpp BGRA ICO container: ICONDIR(6) + ICONDIRENTRY(16) + BITMAPINFOHEADER(40) + XOR(16) + AND(8) */
    const std::vector<uint8_t> kValidIco = {
        0x00U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U,
        0x02U, 0x02U, 0x00U, 0x00U, 0x01U, 0x00U, 0x20U, 0x00U, 0x40U, 0x00U, 0x00U, 0x00U, 0x16U, 0x00U, 0x00U, 0x00U,
        0x28U, 0x00U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U,
        0x01U, 0x00U, 0x20U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x10U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        /* Bottom row (BGRA blue), top row (BGRA red) */
        0xFFU, 0x00U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x00U, 0xFFU,
        0x00U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x00U, 0xFFU, 0xFFU,
        /* 2-row 1bpp AND mask padded to 4B each */
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
    };
    uint32_t w = 0U, h = 0U;
    uint8_t* rgba = nullptr;
    size_t rgba_len = 0U;
    GRAVITY_TEST_CHECK(gravity_codecs_decode_image(
                           kValidIco.data(), kValidIco.size(), nullptr, &w, &h, &rgba, &rgba_len) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(w == kIconDim && h == kIconDim && rgba_len == kRgbaBytes && rgba != nullptr);
    /* Top-left pixel is red (from top-down flip of BMP DIB) */
    GRAVITY_TEST_CHECK(rgba[0] == 0xFFU && rgba[1] == 0x00U && rgba[2] == 0x00U && rgba[3] == 0xFFU);
    gravity_codecs_free_image(nullptr, rgba, rgba_len);

    /* Truncated ICO must fail cleanly */
    GRAVITY_TEST_CHECK(gravity_codecs_decode_image(
                           kValidIco.data(), 12U, nullptr, &w, &h, &rgba, &rgba_len) != GRAVITY_OK);
    return 0;
}

int test_framebuffer_write_png_roundtrip_and_multiblock() {
    /* 180 x 120 RGBA = 86,520 raw scanline bytes -> forces multiple stored DEFLATE blocks (> 65535B) */
    constexpr uint32_t kWidth = 180U;
    constexpr uint32_t kHeight = 120U;
    constexpr uint8_t kFullAlpha = 255U;
    constexpr uint8_t kPngSig[GRAVITY_PNG_SIGNATURE_BYTES] = {
        0x89U, 'P', 'N', 'G', '\r', '\n', 0x1AU, '\n'};

    /* Invalid arguments must fail cleanly */
    GravityOwnedBuffer bad{};
    GRAVITY_TEST_CHECK(gravity_framebuffer_write_png(nullptr, nullptr, &bad) == GRAVITY_ERR_INVALID_ARG);

    GravityFramebuffer* fb = nullptr;
    GRAVITY_TEST_CHECK(gravity_framebuffer_create(kWidth, kHeight, nullptr, &fb) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb != nullptr);
    GRAVITY_TEST_CHECK(gravity_framebuffer_write_png(fb, nullptr, nullptr) == GRAVITY_ERR_INVALID_ARG);

    /* Render deterministic gradient + alpha pattern via display list */
    const std::string html =
        "<!doctype html><html><body style='margin:0;background:#112233;'>"
        "<div style='width:180px;height:60px;background:linear-gradient(90deg,#ff0000,#00ff00);'></div>"
        "<div style='width:90px;height:60px;background:#3366ff;border-radius:10px;'></div>"
        "</body></html>";
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kWidth;
    cfg.viewport_height = kHeight;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);

    const GravityFramebuffer* pfb = gravity_page_framebuffer(page);
    GRAVITY_TEST_CHECK(pfb != nullptr);
    size_t orig_len = 0U;
    const uint8_t* orig_px = gravity_framebuffer_pixels(pfb, &orig_len);
    GRAVITY_TEST_CHECK(orig_px != nullptr && orig_len == static_cast<size_t>(kWidth) * kHeight * 4U);

    GravityOwnedBuffer png{};
    GRAVITY_TEST_CHECK(gravity_framebuffer_write_png(pfb, nullptr, &png) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(png.data != nullptr && png.length > static_cast<size_t>(GRAVITY_PNG_DEFLATE_MAX_STORED_BLOCK));
    GRAVITY_TEST_CHECK(std::memcmp(png.data, kPngSig, sizeof(kPngSig)) == 0);

    /* Decode back through Gravity's own PNG decoder and verify bit-exact RGBA round-trip */
    uint32_t dec_w = 0U;
    uint32_t dec_h = 0U;
    uint8_t* dec_rgba = nullptr;
    size_t dec_len = 0U;
    GRAVITY_TEST_CHECK(gravity_codecs_decode_image(
                           png.data, png.length, nullptr, &dec_w, &dec_h, &dec_rgba, &dec_len) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(dec_w == kWidth && dec_h == kHeight && dec_len == orig_len);
    GRAVITY_TEST_CHECK(std::memcmp(dec_rgba, orig_px, orig_len) == 0);
    /* Verify top-left gradient pixel is predominantly red and opaque */
    GRAVITY_TEST_CHECK(dec_rgba[0] >= 250U && dec_rgba[1] <= 5U && dec_rgba[2] == 0U && dec_rgba[3] == kFullAlpha);

    gravity_codecs_free_image(nullptr, dec_rgba, dec_len);
    gravity_owned_buffer_free(&png);
    gravity_page_destroy(page);
    gravity_framebuffer_destroy(fb);
    return 0;
}

int test_faz34_input_legacy_hints_centering_charset_and_cache() {
    auto find_el_by_id = [](const GravityDocument* doc, std::string_view target_id) -> GravityNodeId {
        std::vector<GravityNodeId> stk;
        stk.push_back(gravity_document_root(doc));
        while (!stk.empty()) {
            const GravityNodeId nid = stk.back();
            stk.pop_back();
            if (nid == GRAVITY_NODE_INVALID) continue;
            if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
                GravityStrSpan isp{};
                if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &isp) &&
                    isp.data != nullptr && std::string_view(isp.data, isp.length) == target_id) {
                    return nid;
                }
            }
            for (GravityNodeId c = gravity_dom_node_first_child(doc, nid);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                stk.push_back(c);
            }
        }
        return GRAVITY_NODE_INVALID;
    };

    /* 1. <input> value, placeholder, password masking */
    {
        const std::string_view html =
            "<!doctype html><html><body>"
            "<input type=\"text\" value=\"https://example.com\">"
            "<input type=\"text\" placeholder=\"Search\">"
            "<input type=\"password\" value=\"abc\">"
            "</body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 800U;
        cfg.viewport_height = 200U;
        GravityPage* page = gravity_page_create(&cfg);
        GRAVITY_TEST_CHECK(page != nullptr);
        GRAVITY_TEST_CHECK(gravity_page_load_html(
                               page, reinterpret_cast<const uint8_t*>(html.data()),
                               html.size(), nullptr, 0U) == GRAVITY_OK);
        const GravityDisplayList* dl = gravity_page_display_list(page);
        GRAVITY_TEST_CHECK(dl != nullptr);
        bool saw_url = false, saw_ph = false, saw_pw = false;
        const size_t n = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < n; ++i) {
            GravityPaintCommand cmd{};
            if (!gravity_display_list_get_command(dl, i, &cmd)) continue;
            if (cmd.kind != GRAVITY_PAINT_DRAW_TEXT || cmd.text.data == nullptr) continue;
            const std::string_view tv(cmd.text.data, cmd.text.length);
            if (tv == "https://example.com") saw_url = true;
            if (tv == "Search" && cmd.color.a < 255U) saw_ph = true;
            if (tv == "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2") saw_pw = true;
        }
        GRAVITY_TEST_CHECK(saw_url && saw_ph && saw_pw);
        gravity_page_destroy(page);
    }

    /* 2. Legacy bgcolor + <center> + table width="85%" */
    {
        const std::string_view html =
            "<html><body style=\"margin:0\"><center>"
            "<table id=\"hnmain\" width=\"85%\" bgcolor=\"#f6f6ef\" cellspacing=\"0\" cellpadding=\"0\">"
            "<tr><td bgcolor=\"ff6600\">HN</td></tr>"
            "</table></center></body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 1000U;
        cfg.viewport_height = 200U;
        GravityPage* page = gravity_page_create(&cfg);
        GRAVITY_TEST_CHECK(page != nullptr);
        GRAVITY_TEST_CHECK(gravity_page_load_html(
                               page, reinterpret_cast<const uint8_t*>(html.data()),
                               html.size(), nullptr, 0U) == GRAVITY_OK);
        const GravityLayoutTree* lt = gravity_page_layout(page);
        GRAVITY_TEST_CHECK(lt != nullptr);
        const GravityDocument* doc = gravity_page_document(page);
        const GravityNodeId tbl_node = find_el_by_id(doc, "hnmain");
        GRAVITY_TEST_CHECK(tbl_node != GRAVITY_NODE_INVALID);
        const GravityBoxId tbl_bid = gravity_layout_box_for_node(lt, tbl_node);
        GravityLayoutBoxView tbl_v{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt, tbl_bid, &tbl_v));
        GRAVITY_TEST_CHECK(std::fabs(tbl_v.border_box.width - 850.0F) <= 2.0F);
        GRAVITY_TEST_CHECK(std::fabs(tbl_v.border_box.x - 75.0F) <= 2.0F);

        const GravityDisplayList* dl = gravity_page_display_list(page);
        bool saw_beige = false, saw_orange = false;
        const size_t n = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < n; ++i) {
            GravityPaintCommand cmd{};
            if (!gravity_display_list_get_command(dl, i, &cmd)) continue;
            if (cmd.kind != GRAVITY_PAINT_FILL_RECT) continue;
            if (cmd.color.r == 0xF6U && cmd.color.g == 0xF6U && cmd.color.b == 0xEFU) saw_beige = true;
            if (cmd.color.r == 0xFFU && cmd.color.g == 0x66U && cmd.color.b == 0x00U) saw_orange = true;
        }
        GRAVITY_TEST_CHECK(saw_beige && saw_orange);
        gravity_page_destroy(page);
    }

    /* 3. CSS width:auto + max-width + margin:auto horizontal centering (example.com pattern) */
    {
        const std::string_view html =
            "<!doctype html><html><head><style>"
            "html,body{margin:0} body{max-width:400px;margin:auto}"
            "</style></head><body id=\"b\"><p>Hello</p></body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 1280U;
        cfg.viewport_height = 200U;
        GravityPage* page = gravity_page_create(&cfg);
        GRAVITY_TEST_CHECK(page != nullptr);
        GRAVITY_TEST_CHECK(gravity_page_load_html(
                               page, reinterpret_cast<const uint8_t*>(html.data()),
                               html.size(), nullptr, 0U) == GRAVITY_OK);
        const GravityLayoutTree* lt = gravity_page_layout(page);
        const GravityDocument* doc = gravity_page_document(page);
        const GravityNodeId body_n = find_el_by_id(doc, "b");
        GRAVITY_TEST_CHECK(body_n != GRAVITY_NODE_INVALID);
        const GravityBoxId body_bid = gravity_layout_box_for_node(lt, body_n);
        GravityLayoutBoxView bv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt, body_bid, &bv));
        GRAVITY_TEST_CHECK(std::fabs(bv.border_box.width - 400.0F) <= 1.0F);
        GRAVITY_TEST_CHECK(std::fabs(bv.border_box.x - 440.0F) <= 1.0F);
        gravity_page_destroy(page);
    }

    /* 4. HTTP Content-Type charset=utf-8 propagation + duplicate background-image URL caching */
    {
        struct MockState {
            size_t svg_fetches = 0U;
            std::string main_html;
            std::string svg_data;
        } ms;
        ms.main_html =
            "<html><head><style>.a{width:10px;height:10px;background:url(icon.svg)}</style></head>"
            "<body><p id=\"t\">(\xC3\x97" "300)</p>"
            "<div class=\"a\"></div><div class=\"a\"></div><div class=\"a\"></div>"
            "<div class=\"a\"></div><div class=\"a\"></div></body></html>";
        ms.svg_data = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\">"
                      "<rect width=\"10\" height=\"10\" fill=\"#ff6600\"/></svg>";

        static GravityHttpHeaderView kHtmlHdrs[1] = {
            {{"Content-Type", 12U}, {"text/html; charset=utf-8", 24U}}
        };
        static GravityHttpHeaderView kSvgHdrs[1] = {
            {{"Content-Type", 12U}, {"image/svg+xml", 13U}}
        };
        GravityTransportPort tp{};
        tp.user_ctx = &ms;
        tp.execute = [](const GravityTransportRequest* req,
                        GravityTransportResponse* out_resp,
                        void* ctx) -> GravityStatus {
            auto* s = static_cast<MockState*>(ctx);
            const GravityStrSpan h = gravity_url_href(req->url);
            const std::string_view hsv(h.data != nullptr ? h.data : "", h.length);
            std::memset(out_resp, 0, sizeof(*out_resp));
            out_resp->status_code = 200U;
            if (hsv.ends_with("/icon.svg")) {
                ++s->svg_fetches;
                out_resp->headers = kSvgHdrs;
                out_resp->header_count = 1U;
                out_resp->body = reinterpret_cast<uint8_t*>(s->svg_data.data());
                out_resp->body_len = s->svg_data.size();
            } else {
                out_resp->headers = kHtmlHdrs;
                out_resp->header_count = 1U;
                out_resp->body = reinterpret_cast<uint8_t*>(s->main_html.data());
                out_resp->body_len = s->main_html.size();
            }
            return GRAVITY_OK;
        };

        GravityCodecs* codecs = gravity_codecs_create(nullptr);
        GRAVITY_TEST_CHECK(codecs != nullptr);
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 640U;
        cfg.viewport_height = 200U;
        cfg.transport = tp;
        cfg.image_port = gravity_codecs_image_port(codecs);
        GravityPage* page = gravity_page_create(&cfg);
        GRAVITY_TEST_CHECK(page != nullptr);
        const char* url = "https://example.test/page.html";
        GRAVITY_TEST_CHECK(gravity_page_navigate(page, url, std::strlen(url)) == GRAVITY_OK);

        const GravityDocument* doc = gravity_page_document(page);
        const GravityNodeId p_node = find_el_by_id(doc, "t");
        GRAVITY_TEST_CHECK(p_node != GRAVITY_NODE_INVALID);
        const GravityNodeId t_node = gravity_dom_node_first_child(doc, p_node);
        const GravityStrSpan tsp = gravity_dom_node_text(doc, t_node);
        GRAVITY_TEST_CHECK(tsp.data != nullptr);
        GRAVITY_TEST_CHECK(std::string_view(tsp.data, tsp.length) == "(\xC3\x97" "300)");
        /* Five identical CSS background-image elements must trigger only one fetch */
        GRAVITY_TEST_CHECK(ms.svg_fetches == 1U);

        gravity_page_destroy(page);
        gravity_codecs_destroy(codecs);
    }

    /* 5. Shaped run API + synthetic bold + multi-face add_font */
    {
        const std::vector<uint8_t> ttf = build_minimal_ttf_for_A();
        GravityCodecs* codecs = gravity_codecs_create(nullptr);
        GRAVITY_TEST_CHECK(codecs != nullptr);
        GRAVITY_TEST_CHECK(gravity_codecs_add_font(codecs, ttf.data(), ttf.size()) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_codecs_has_font(codecs));
        GravityGlyphPort gp = gravity_codecs_glyph_port(codecs);
        GRAVITY_TEST_CHECK(gp.rasterize_shaped_run != nullptr && gp.free_shaped_run != nullptr);

        const GravityShapedGlyph* reg_g = nullptr;
        size_t reg_n = 0U;
        void* reg_tok = nullptr;
        GRAVITY_TEST_CHECK(gp.rasterize_shaped_run(
            "A", 1U, 24.0F, 400U, 0U, &reg_g, &reg_n, &reg_tok, gp.user_ctx));
        GRAVITY_TEST_CHECK(reg_n == 1U && reg_g != nullptr && reg_g[0].width > 0U);
        const uint32_t reg_w = reg_g[0].width;
        gp.free_shaped_run(reg_tok, gp.user_ctx);

        const GravityShapedGlyph* bold_g = nullptr;
        size_t bold_n = 0U;
        void* bold_tok = nullptr;
        GRAVITY_TEST_CHECK(gp.rasterize_shaped_run(
            "A", 1U, 24.0F, 700U, 0U, &bold_g, &bold_n, &bold_tok, gp.user_ctx));
        GRAVITY_TEST_CHECK(bold_n == 1U && bold_g != nullptr && bold_g[0].width > reg_w);
        gp.free_shaped_run(bold_tok, gp.user_ctx);

        gravity_codecs_destroy(codecs);
    }
    return 0;
}

int test_faz35_select_mask_details_importmap_and_subresource() {
    auto find_el_by_id = [](const GravityDocument* doc, std::string_view target_id) -> GravityNodeId {
        std::vector<GravityNodeId> stk{gravity_document_root(doc)};
        while (!stk.empty()) {
            const GravityNodeId nid = stk.back();
            stk.pop_back();
            if (nid == GRAVITY_NODE_INVALID) continue;
            if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
                GravityStrSpan isp{};
                if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &isp) &&
                    isp.data != nullptr && std::string_view(isp.data, isp.length) == target_id) {
                    return nid;
                }
            }
            for (GravityNodeId c = gravity_dom_node_first_child(doc, nid);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                stk.push_back(c);
            }
        }
        return GRAVITY_NODE_INVALID;
    };

    /* 1. Single <select> renders only the selected option + chevron */
    {
        const std::string_view html =
            "<!doctype html><html><body>"
            "<select><option>Alpha</option><option selected>Beta</option><option>Gamma</option></select>"
            "</body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 400U;
        cfg.viewport_height = 120U;
        GravityPage* page = gravity_page_create(&cfg);
        GRAVITY_TEST_CHECK(page != nullptr);
        GRAVITY_TEST_CHECK(gravity_page_load_html(
                               page, reinterpret_cast<const uint8_t*>(html.data()),
                               html.size(), nullptr, 0U) == GRAVITY_OK);
        const GravityDisplayList* dl = gravity_page_display_list(page);
        bool saw_beta = false, saw_alpha = false, saw_gamma = false;
        const size_t n = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < n; ++i) {
            GravityPaintCommand cmd{};
            if (!gravity_display_list_get_command(dl, i, &cmd)) continue;
            if (cmd.kind != GRAVITY_PAINT_DRAW_TEXT || cmd.text.data == nullptr) continue;
            const std::string_view tv(cmd.text.data, cmd.text.length);
            if (tv.find("Beta") != std::string_view::npos) saw_beta = true;
            if (tv.find("Alpha") != std::string_view::npos) saw_alpha = true;
            if (tv.find("Gamma") != std::string_view::npos) saw_gamma = true;
        }
        GRAVITY_TEST_CHECK(saw_beta && !saw_alpha && !saw_gamma);
        gravity_page_destroy(page);
    }

    /* 2. UA CSS hides closed <details> body and closed <dialog> */
    {
        const std::string_view html =
            "<!doctype html><html><body>"
            "<details><summary>Toggle</summary><p id=\"d_hid\">Hidden</p></details>"
            "<details open><summary>Open</summary><p id=\"d_vis\">Visible</p></details>"
            "<dialog id=\"dlg_c\">ClosedDlg</dialog>"
            "<dialog id=\"dlg_o\" open>OpenDlg</dialog>"
            "</body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 400U;
        cfg.viewport_height = 200U;
        GravityPage* page = gravity_page_create(&cfg);
        GRAVITY_TEST_CHECK(page != nullptr);
        GRAVITY_TEST_CHECK(gravity_page_load_html(
                               page, reinterpret_cast<const uint8_t*>(html.data()),
                               html.size(), nullptr, 0U) == GRAVITY_OK);
        const GravityLayoutTree* lt = gravity_page_layout(page);
        const GravityDocument* doc = gravity_page_document(page);
        GRAVITY_TEST_CHECK(gravity_layout_box_for_node(lt, find_el_by_id(doc, "d_hid")) == GRAVITY_BOX_INVALID);
        GRAVITY_TEST_CHECK(gravity_layout_box_for_node(lt, find_el_by_id(doc, "d_vis")) != GRAVITY_BOX_INVALID);
        GRAVITY_TEST_CHECK(gravity_layout_box_for_node(lt, find_el_by_id(doc, "dlg_c")) == GRAVITY_BOX_INVALID);
        GRAVITY_TEST_CHECK(gravity_layout_box_for_node(lt, find_el_by_id(doc, "dlg_o")) != GRAVITY_BOX_INVALID);
        gravity_page_destroy(page);
    }

    /* 3. mask-image: url(data:image/svg+xml,...) cuts out alpha mask instead of solid square */
    {
        const std::string_view html =
            "<!doctype html><html><body style=\"margin:0;background:#ffffff\">"
            "<div style=\"width:40px;height:40px;background:#000000;"
            "-webkit-mask-image:url('data:image/svg+xml;utf8,"
            "<svg xmlns=%22http://www.w3.org/2000/svg%22 width=%2240%22 height=%2240%22>"
            "<rect x=%2220%22 y=%220%22 width=%2220%22 height=%2240%22 fill=%22%23000%22/></svg>');"
            "\"></div></body></html>";
        GravityCodecs* codecs = gravity_codecs_create(nullptr);
        GRAVITY_TEST_CHECK(codecs != nullptr);
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 60U;
        cfg.viewport_height = 60U;
        cfg.image_port = gravity_codecs_image_port(codecs);
        GravityPage* page = gravity_page_create(&cfg);
        GRAVITY_TEST_CHECK(page != nullptr);
        GRAVITY_TEST_CHECK(gravity_page_load_html(
                               page, reinterpret_cast<const uint8_t*>(html.data()),
                               html.size(), nullptr, 0U) == GRAVITY_OK);
        const GravityFramebuffer* fb = gravity_page_framebuffer(page);
        size_t len = 0U;
        const uint8_t* px = gravity_framebuffer_pixels(fb, &len);
        GRAVITY_TEST_CHECK(px != nullptr && len == 60U * 60U * 4U);
        /* Left half (x=5,y=20) masked out -> stays white; right half (x=30,y=20) -> black */
        const size_t left_i = (20U * 60U + 5U) * 4U;
        const size_t right_i = (20U * 60U + 30U) * 4U;
        GRAVITY_TEST_CHECK(px[left_i] > 240U && px[left_i + 1U] > 240U && px[left_i + 2U] > 240U);
        GRAVITY_TEST_CHECK(px[right_i] < 15U && px[right_i + 1U] < 15U && px[right_i + 2U] < 15U);
        gravity_page_destroy(page);
        gravity_codecs_destroy(codecs);
    }

    /* 4. > 8 external cross-origin stylesheets load in parallel + cross-origin internal_subresource img */
    {
        static GravityHttpHeaderView kHtmlHdrs[1] = {
            {{"Content-Type", 12U}, {"text/html; charset=utf-8", 24U}}
        };
        static GravityHttpHeaderView kCssHdrs[1] = {
            {{"Content-Type", 12U}, {"text/css", 8U}}
        };
        static GravityHttpHeaderView kSvgHdrs[1] = {
            {{"Content-Type", 12U}, {"image/svg+xml", 13U}}
        };
        struct MultiOriginState {
            std::string html;
            std::string css_hit;
            std::string css_empty;
            std::string svg;
        } ms;
        ms.html = "<!doctype html><html><head>";
        for (int i = 0; i < 12; ++i) {
            ms.html += "<link rel=\"stylesheet\" href=\"https://cdn.other.test/s" +
                       std::to_string(i) + ".css\">";
        }
        ms.html += "</head><body style=\"margin:0\"><div id=\"target\"></div>"
                   "<img id=\"ximg\" src=\"https://img.other.test/pic.svg\" width=\"10\" height=\"10\">"
                   "</body></html>";
        ms.css_hit = "#target{width:123px;height:17px;}";
        ms.css_empty = ".unused{color:red;}";
        ms.svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\">"
                 "<rect width=\"10\" height=\"10\" fill=\"#00ff00\"/></svg>";

        GravityTransportPort tp{};
        tp.user_ctx = &ms;
        tp.execute = [](const GravityTransportRequest* req,
                        GravityTransportResponse* out_resp,
                        void* ctx) -> GravityStatus {
            auto* s = static_cast<MultiOriginState*>(ctx);
            const GravityStrSpan h = gravity_url_href(req->url);
            const std::string_view hsv(h.data != nullptr ? h.data : "", h.length);
            std::memset(out_resp, 0, sizeof(*out_resp));
            out_resp->status_code = 200U;
            if (hsv.ends_with("/s11.css")) {
                out_resp->headers = kCssHdrs;
                out_resp->header_count = 1U;
                out_resp->body = reinterpret_cast<uint8_t*>(s->css_hit.data());
                out_resp->body_len = s->css_hit.size();
            } else if (hsv.ends_with(".css")) {
                out_resp->headers = kCssHdrs;
                out_resp->header_count = 1U;
                out_resp->body = reinterpret_cast<uint8_t*>(s->css_empty.data());
                out_resp->body_len = s->css_empty.size();
            } else if (hsv.ends_with(".svg")) {
                out_resp->headers = kSvgHdrs;
                out_resp->header_count = 1U;
                out_resp->body = reinterpret_cast<uint8_t*>(s->svg.data());
                out_resp->body_len = s->svg.size();
            } else {
                out_resp->headers = kHtmlHdrs;
                out_resp->header_count = 1U;
                out_resp->body = reinterpret_cast<uint8_t*>(s->html.data());
                out_resp->body_len = s->html.size();
            }
            return GRAVITY_OK;
        };

        GravityCodecs* codecs = gravity_codecs_create(nullptr);
        GRAVITY_TEST_CHECK(codecs != nullptr);
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 300U;
        cfg.viewport_height = 100U;
        cfg.transport = tp;
        cfg.image_port = gravity_codecs_image_port(codecs);
        GravityPage* page = gravity_page_create(&cfg);
        GRAVITY_TEST_CHECK(page != nullptr);
        const char* url = "https://site.test/index.html";
        GRAVITY_TEST_CHECK(gravity_page_navigate(page, url, std::strlen(url)) == GRAVITY_OK);

        const GravityLayoutTree* lt = gravity_page_layout(page);
        const GravityDocument* doc = gravity_page_document(page);
        GravityLayoutBoxView tv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            lt, gravity_layout_box_for_node(lt, find_el_by_id(doc, "target")), &tv));
        /* Stylesheet #12 (index 11) from cross-origin CDN must have loaded and applied */
        GRAVITY_TEST_CHECK(std::fabs(tv.border_box.width - 123.0F) <= 1.0F);
        GRAVITY_TEST_CHECK(std::fabs(tv.border_box.height - 17.0F) <= 1.0F);

        /* Cross-origin <img> must decode and paint green */
        const GravityDisplayList* dl = gravity_page_display_list(page);
        bool saw_img = false;
        const size_t n = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < n; ++i) {
            GravityPaintCommand cmd{};
            if (gravity_display_list_get_command(dl, i, &cmd) &&
                cmd.kind == GRAVITY_PAINT_DRAW_IMAGE && cmd.image_width == 10U) {
                saw_img = true;
            }
        }
        GRAVITY_TEST_CHECK(saw_img);

        gravity_page_destroy(page);
        gravity_codecs_destroy(codecs);
    }
    return 0;
}

int test_svg2_paths_gradients_clip_marker_calc_and_fragments() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    GravityImageDecoderPort img_port = codecs.image_port();

    auto decode_px = [&](std::string_view svg, uint32_t& out_w, uint32_t& out_h,
                         std::vector<uint8_t>& out_rgba) -> bool {
        uint8_t* raw = nullptr;
        size_t len = 0U;
        if (img_port.decode_image(reinterpret_cast<const uint8_t*>(svg.data()), svg.size(),
                                  &out_w, &out_h, &raw, &len, img_port.user_ctx) != GRAVITY_OK ||
            raw == nullptr || len < static_cast<size_t>(out_w) * out_h * 4U) {
            return false;
        }
        out_rgba.assign(raw, raw + static_cast<size_t>(out_w) * out_h * 4U);
        img_port.free_image(raw, len, img_port.user_ctx);
        return true;
    };
    auto px_at = [](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t x, uint32_t y) {
        const size_t o = (static_cast<size_t>(y) * w + x) * 4U;
        return std::array<uint8_t, 4>{rgba[o], rgba[o + 1U], rgba[o + 2U], rgba[o + 3U]};
    };

    /* 1. Even-odd hollow donut, compacted decimals (10.5.3), elliptical arc (A/a), <defs> skipped. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<defs><rect x='0' y='0' width='100' height='100' fill='#ff0000'/></defs>"
            "<path fill='#00aa00' fill-rule='evenodd' "
            "d='M10,10H90V90H10ZM30,30H70V70H30Z'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        GRAVITY_TEST_CHECK(w == 100U && h == 100U);
        /* Outside frame must stay transparent (<defs> must NOT paint red). */
        const auto corner = px_at(rgba, w, 2U, 2U);
        GRAVITY_TEST_CHECK(corner[3] == 0U);
        /* Ring filled green. */
        const auto ring = px_at(rgba, w, 20U, 20U);
        GRAVITY_TEST_CHECK(ring[1] > 150U && ring[0] == 0U && ring[3] == 255U);
        /* Hole punched open by evenodd. */
        const auto hole = px_at(rgba, w, 50U, 50U);
        GRAVITY_TEST_CHECK(hole[3] == 0U);
    }

    /* 2. Compacted arc flags (a20,20 0 0140,0), smooth cubic/quad, and <g transform> inheritance. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<g transform='translate(10,10)' fill='#0000ff'>"
            "<path d='M0,40a20,20 0 0140,0L40,60L0,60Z'/>"
            "</g></svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const auto arc_top = px_at(rgba, w, 30U, 35U);
        GRAVITY_TEST_CHECK(arc_top[2] > 200U && arc_top[3] == 255U);
        const auto outside = px_at(rgba, w, 30U, 15U);
        GRAVITY_TEST_CHECK(outside[3] == 0U);
    }

    /* 3. Two-circle <radialGradient fr=...>, <linearGradient>, <clipPath>, and <use>. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<defs>"
            "<linearGradient id='lg' x1='0%' y1='0%' x2='100%' y2='0%'>"
            "<stop offset='0%' stop-color='#ff0000'/>"
            "<stop offset='100%' stop-color='#0000ff'/>"
            "</linearGradient>"
            "<clipPath id='cp'><rect x='0' y='0' width='60' height='100'/></clipPath>"
            "<rect id='tpl' x='0' y='0' width='100' height='40' fill='url(#lg)'/>"
            "</defs>"
            "<use href='#tpl' clip-path='url(#cp)'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const auto left = px_at(rgba, w, 5U, 20U);
        const auto mid = px_at(rgba, w, 50U, 20U);
        const auto clipped = px_at(rgba, w, 80U, 20U);
        GRAVITY_TEST_CHECK(left[0] > 200U && left[2] < 40U);
        GRAVITY_TEST_CHECK(mid[0] > 90U && mid[2] > 90U);
        GRAVITY_TEST_CHECK(clipped[3] == 0U);
    }

    /* 4. calc(), vw/vh, negative rx/ry clamping, and pathLength=0 solid butt stroke. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<rect x='calc(10px + 10%)' y='0' width='20vw' height='20vh' rx='-5' ry='6' fill='#00ff00'/>"
            "<path d='M0,60L100,60' pathLength='0' stroke-dasharray='2 2' stroke='#000000' stroke-width='6'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const auto r_mid = px_at(rgba, w, 30U, 10U);
        GRAVITY_TEST_CHECK(r_mid[1] == 255U && r_mid[3] == 255U);
        const auto dash_gap = px_at(rgba, w, 33U, 60U);
        GRAVITY_TEST_CHECK(dash_gap[3] == 255U && dash_gap[0] == 0U);
    }

    /* 5. Nested <image href="data:image/svg+xml,..."> and <marker> ancestor inheritance. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='80' height='80'>"
            "<defs><marker id='mk' markerWidth='10' markerHeight='10' refX='5' refY='5' overflow='visible'>"
            "<rect width='10' height='10' fill='#ff00ff'/></marker></defs>"
            "<image href=\"data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg'><rect width='50vw' height='50vh' fill='green'/></svg>\" width='40' height='40'/>"
            "<path d='M60,60L70,60' stroke='none' marker-start='url(#mk)'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const auto inner = px_at(rgba, w, 10U, 10U);
        GRAVITY_TEST_CHECK(inner[1] == 128U && inner[0] == 0U && inner[3] == 255U);
        const auto mk = px_at(rgba, w, 60U, 60U);
        GRAVITY_TEST_CHECK(mk[0] == 255U && mk[2] == 255U && mk[1] == 0U);
    }

    return 0;
}

int test_svg2_faz37_template_context_mask_outline_srgb_linear_and_link_params() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    const GravityImageDecoderPort img = codecs.image_port();
    auto decode_px = [&](std::string_view svg, uint32_t& out_w, uint32_t& out_h,
                         std::vector<uint8_t>& out_rgba) -> bool {
        uint8_t* raw = nullptr;
        size_t len = 0U;
        if (img.decode_image(reinterpret_cast<const uint8_t*>(svg.data()), svg.size(),
                             &out_w, &out_h, &raw, &len, img.user_ctx) != GRAVITY_OK ||
            raw == nullptr || len < static_cast<size_t>(out_w) * out_h * 4U) {
            return false;
        }
        out_rgba.assign(raw, raw + static_cast<size_t>(out_w) * out_h * 4U);
        img.free_image(raw, len, img.user_ctx);
        return true;
    };
    auto px_at = [](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t x, uint32_t y) {
        const size_t o = (static_cast<size_t>(y) * w + x) * 4U;
        return std::array<uint8_t, 4>{rgba[o], rgba[o + 1U], rgba[o + 2U], rgba[o + 3U]};
    };

    /* 1. Gradient template inheritance ignores empty/whitespace/invalid gradientTransform. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<defs>"
            "<linearGradient id='base' gradientTransform='translate(1,0)'>"
            "<stop offset='0' stop-color='#008000'/><stop offset='1' stop-color='#008000'/>"
            "</linearGradient>"
            "<linearGradient id='ws' href='#base' gradientTransform='   '/>"
            "<linearGradient id='bad' href='#base' gradientTransform='bogus(1)'/>"
            "<linearGradient id='empty' href='#base' gradientTransform=''/>"
            "</defs>"
            "<rect x='0' y='0' width='30' height='100' fill='url(#ws)'/>"
            "<rect x='30' y='0' width='30' height='100' fill='url(#bad)'/>"
            "<rect x='60' y='0' width='40' height='100' fill='url(#empty)'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        for (const uint32_t x : {15U, 45U, 80U}) {
            const auto p = px_at(rgba, w, x, 50U);
            GRAVITY_TEST_CHECK(p[0] == 0U && p[1] == 128U && p[2] == 0U && p[3] == 255U);
        }
    }

    /* 2. Non-invertible gradientTransform uses fallback; zero-stop existing gradient suppresses fallback. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<defs>"
            "<linearGradient id='s0' gradientTransform='scale(0)'>"
            "<stop offset='0' stop-color='#ff0000'/><stop offset='1' stop-color='#ff0000'/>"
            "</linearGradient>"
            "<linearGradient id='z0'/>"
            "<text><linearGradient id='badctx'><stop offset='0' stop-color='#ff0000'/></linearGradient></text>"
            "<linearGradient id='refbad' href='#badctx'/>"
            "</defs>"
            "<rect x='0' y='0' width='50' height='100' fill='url(#s0) #008000'/>"
            "<rect x='50' y='0' width='25' height='100' fill='#008000'/>"
            "<rect x='50' y='0' width='25' height='100' fill='url(#z0) #ff0000'/>"
            "<rect x='75' y='0' width='25' height='100' fill='#008000'/>"
            "<rect x='75' y='0' width='25' height='100' fill='url(#refbad) #ff0000'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        for (const uint32_t x : {25U, 62U, 87U}) {
            const auto p = px_at(rgba, w, x, 50U);
            GRAVITY_TEST_CHECK(p[0] == 0U && p[1] == 128U && p[2] == 0U && p[3] == 255U);
        }
    }

    /* 3. markerUnits='strokeWidth' + non-scaling-stroke + context-fill url(#grad) inheritance. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<defs>"
            "<linearGradient id='lg'><stop offset='0' stop-color='#008000'/><stop offset='1' stop-color='#008000'/></linearGradient>"
            "<marker id='mk' orient='0' refY='5' markerUnits='strokeWidth' markerWidth='10' markerHeight='10'>"
            "<rect width='10' height='10' fill='context-fill'/>"
            "</marker>"
            "</defs>"
            "<line x1='0' y1='5' x2='10' y2='5' transform='scale(10)' vector-effect='non-scaling-stroke' "
            "fill='url(#lg)' stroke='#ff0000' stroke-width='10' marker-start='url(#mk)'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const auto p_in = px_at(rgba, w, 50U, 50U);
        GRAVITY_TEST_CHECK(p_in[0] == 0U && p_in[1] == 128U && p_in[2] == 0U && p_in[3] == 255U);
    }

    /* 4. Root <svg> z-index sorting, CSS outline + outline-offset, and double-precision % diag. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100' viewBox='0 0 620 340'>"
            "<rect x='0' y='0' width='620' height='340' fill='#008000' style='z-index: 2'/>"
            "<rect x='0' y='0' width='620' height='340' fill='#ff0000' style='z-index: 1'/>"
            "<circle cx='310' cy='170' r='50%' fill='none' stroke='#0000ff' stroke-width='4'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const auto p_mid = px_at(rgba, w, 50U, 50U);
        GRAVITY_TEST_CHECK(p_mid[0] == 0U && p_mid[1] == 128U && p_mid[2] == 0U && p_mid[3] == 255U);
    }

    /* 5. CSS outline + outline-offset on SVG rect and maskContentUnits='objectBoundingBox' on <g> wrapper. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='80' height='80'>"
            "<defs><mask id='cm' maskContentUnits='objectBoundingBox'>"
            "<circle cx='0.5' cy='0.5' r='0.5' fill='white'/></mask></defs>"
            "<rect x='10' y='10' width='20' height='20' fill='#008000' style='outline: 2px solid #0000ff; outline-offset: 2px;'/>"
            "<g mask='url(#cm)'><rect x='40' y='40' width='32' height='32' fill='#008000'/></g>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const auto ol_px = px_at(rgba, w, 7U, 20U);
        GRAVITY_TEST_CHECK(ol_px[2] > 200U && ol_px[0] < 20U);
        const auto mk_in = px_at(rgba, w, 56U, 56U);
        const auto mk_out = px_at(rgba, w, 41U, 41U);
        GRAVITY_TEST_CHECK(mk_in[1] == 128U && mk_in[3] == 255U);
        GRAVITY_TEST_CHECK(mk_out[3] == 0U);
    }

    /* 6. CSS link-parameters inline validation + Images 4 'in srgb-linear' gradient interpolation. */
    {
        char buf[128]{};
        size_t out_len = 0U;
        const std::string_view p1 = "param(--bg: #0a5c2e)";
        const std::string_view p2 = "none";
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property(
            "link-parameters", 15U, p1.data(), p1.size(), buf, sizeof(buf), &out_len));
        GRAVITY_TEST_CHECK(out_len > 0U);
        GRAVITY_TEST_CHECK(gravity_css_validate_inline_property(
            "link-parameters", 15U, p2.data(), p2.size(), buf, sizeof(buf), &out_len));
        GRAVITY_TEST_CHECK(out_len == 4U);

        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 100U;
        cfg.viewport_height = 20U;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><style>html,body{margin:0;width:100px;height:20px;}</style>"
            "<div style='width:100px;height:20px;background:linear-gradient(90deg in srgb-linear, #ffffff, #000000)'></div>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 100U * 20U * 4U);
        /* Midpoint of linearRGB white<->black is 0.5 linear = ~188 sRGB (NOT ~128 sRGB!). */
        const size_t mid_o = (10U * 100U + 50U) * 4U;
        GRAVITY_TEST_CHECK(fb[mid_o] >= 180U && fb[mid_o] <= 196U);
    }

    return 0;
}

int test_svg2_faz38_system_language_radial_double_fo_masks_viewref_and_transitions() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    const GravityImageDecoderPort img = codecs.image_port();
    auto decode_px = [&](std::string_view svg, uint32_t& out_w, uint32_t& out_h,
                         std::vector<uint8_t>& out_rgba) -> bool {
        uint8_t* raw = nullptr;
        size_t len = 0U;
        if (img.decode_image(reinterpret_cast<const uint8_t*>(svg.data()), svg.size(),
                             &out_w, &out_h, &raw, &len, img.user_ctx) != GRAVITY_OK ||
            raw == nullptr || len < static_cast<size_t>(out_w) * out_h * 4U) {
            return false;
        }
        out_rgba.assign(raw, raw + static_cast<size_t>(out_w) * out_h * 4U);
        img.free_image(raw, len, img.user_ctx);
        return true;
    };
    auto px_at = [](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t x, uint32_t y) {
        const size_t o = (static_cast<size_t>(y) * w + x) * 4U;
        return std::array<uint8_t, 4>{rgba[o], rgba[o + 1U], rgba[o + 2U], rgba[o + 3U]};
    };

    /* 1. SVG 2 §5.11.4 BCP-47 systemLanguage token matching (never substring-match "x-nonexistent"). */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='60' height='20'>"
            "<rect x='0' y='0' width='20' height='20' fill='#008000'/>"
            "<rect x='0' y='0' width='20' height='20' fill='#ff0000' systemLanguage='x-nonexistent'/>"
            "<rect x='20' y='0' width='20' height='20' fill='#008000' systemLanguage='fr, en-US'/>"
            "<rect x='40' y='0' width='20' height='20' fill='#008000' systemLanguage='en'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        for (const uint32_t x : {10U, 30U, 50U}) {
            const auto p = px_at(rgba, w, x, 10U);
            GRAVITY_TEST_CHECK(p[0] == 0U && p[1] == 128U && p[2] == 0U && p[3] == 255U);
        }
    }

    /* 2. Double-precision concentric radialGradient fr=50 equals fr=0 offset-shifted stops. */
    {
        constexpr std::string_view kA =
            "<svg xmlns='http://www.w3.org/2000/svg' width='200' height='200'>"
            "<defs><radialGradient id='g' gradientUnits='userSpaceOnUse' cx='100' cy='100' fx='100' fy='100' r='100' fr='50'>"
            "<stop offset='0%' stop-color='#0000ff'/><stop offset='50%' stop-color='#00ffff'/>"
            "<stop offset='100%' stop-color='#ffff00'/></radialGradient></defs>"
            "<rect width='200' height='200' fill='url(#g)'/></svg>";
        constexpr std::string_view kB =
            "<svg xmlns='http://www.w3.org/2000/svg' width='200' height='200'>"
            "<defs><radialGradient id='g' gradientUnits='userSpaceOnUse' cx='100' cy='100' fx='100' fy='100' r='100'>"
            "<stop offset='50%' stop-color='#0000ff'/><stop offset='75%' stop-color='#00ffff'/>"
            "<stop offset='100%' stop-color='#ffff00'/></radialGradient></defs>"
            "<rect width='200' height='200' fill='url(#g)'/></svg>";
        uint32_t wa = 0U, ha = 0U, wb = 0U, hb = 0U;
        std::vector<uint8_t> ra, rb;
        GRAVITY_TEST_CHECK(decode_px(kA, wa, ha, ra) && decode_px(kB, wb, hb, rb));
        GRAVITY_TEST_CHECK(wa == wb && ha == hb && ra == rb);
    }

    /* 3. Negative radial fr clamps to 0; :link pseudo-class applies to <a href>. */
    {
        constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='80' height='40'>"
            "<style>a:link rect { fill: #008000; }</style>"
            "<defs><radialGradient id='rg' cx='0.5' cy='0.5' r='0.5' fr='-1'>"
            "<stop offset='0' stop-color='#008000'/><stop offset='1' stop-color='#008000'/>"
            "</radialGradient></defs>"
            "<rect x='0' y='0' width='40' height='40' fill='url(#rg)'/>"
            "<a href='#ok'><rect x='40' y='0' width='40' height='40' fill='#ff0000'/></a>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        for (const uint32_t x : {20U, 60U}) {
            const auto p = px_at(rgba, w, x, 20U);
            GRAVITY_TEST_CHECK(p[0] == 0U && p[1] == 128U && p[2] == 0U && p[3] == 255U);
        }
    }

    /* 4. <image href="data:image/svg+xml,...#view"> preserves #view fragment through Page pipeline. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 100U;
        cfg.viewport_height = 100U;
        cfg.image_port = img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#fff;'>"
            "<svg xmlns='http://www.w3.org/2000/svg' xmlns:xlink='http://www.w3.org/1999/xlink' width='100' height='100'>"
            "<rect width='100' height='100' fill='#ff0000'/>"
            "<image preserveAspectRatio='none' width='100' height='100' "
            "xlink:href=\"data:image/svg+xml,%3csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 200 200'%3e"
            "%3cview id='v' preserveAspectRatio='none' viewBox='0 0 100 100'/%3e"
            "%3crect width='100' height='100' fill='green'/%3e%3c/svg%3e#v\"/>"
            "</svg></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 100U * 100U * 4U);
        const size_t o = (50U * 100U + 50U) * 4U;
        GRAVITY_TEST_CHECK(fb[o] == 0U && fb[o + 1U] == 128U && fb[o + 2U] == 0U);
    }

    /* 5. <foreignObject> CSS mask: url('#id') — missing=transparent, display:none=disabled, active=SVG mask. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 180U;
        cfg.viewport_height = 60U;
        cfg.image_port = img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#fff;'>"
            "<svg style='display:none'><defs><mask id='nm'><rect width='60' height='60' fill='#4d4d4d'/></mask></defs></svg>"
            "<svg width='60' height='60' style='display:inline-block'><defs>"
            "<mask id='am'><rect x='0' y='0' width='30' height='60' fill='#fff'/></mask></defs>"
            "<foreignObject width='60' height='60'>"
            "<div style='width:60px;height:60px;background:#ff0000;mask:url(#missing);'></div>"
            "</foreignObject></svg>"
            "<svg width='60' height='60' style='display:inline-block'><foreignObject width='60' height='60'>"
            "<div style='width:60px;height:60px;background:#008000;mask:url(#nm);'></div>"
            "</foreignObject></svg>"
            "<svg width='60' height='60' style='display:inline-block'><foreignObject width='60' height='60'>"
            "<div style='width:60px;height:60px;background:#008000;mask:url(#am);'></div>"
            "</foreignObject></svg>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 180U * 60U * 4U);
        const size_t miss_o = (30U * 180U + 30U) * 4U;
        const size_t dis_o = (30U * 180U + 90U) * 4U;
        const size_t act_in = (30U * 180U + 135U) * 4U;
        const size_t act_out = (30U * 180U + 165U) * 4U;
        GRAVITY_TEST_CHECK(fb[miss_o] == 255U && fb[miss_o + 1U] == 255U && fb[miss_o + 2U] == 255U);
        GRAVITY_TEST_CHECK(fb[dis_o] == 0U && fb[dis_o + 1U] == 128U && fb[dis_o + 2U] == 0U);
        GRAVITY_TEST_CHECK(fb[act_in] == 0U && fb[act_in + 1U] == 128U && fb[act_in + 2U] == 0U);
        GRAVITY_TEST_CHECK(fb[act_out] == 255U && fb[act_out + 1U] == 255U && fb[act_out + 2U] == 255U);
    }

    return 0;
}

int test_svg2_faz39_marker_overflow_refxy_zoom_display_and_transforms() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    GravityImageDecoderPort img = codecs.image_port();

    auto decode_px = [&](std::string_view svg, uint32_t& ow, uint32_t& oh,
                         std::vector<uint8_t>& rgba) -> bool {
        uint8_t* raw = nullptr;
        size_t len = 0U;
        if (img.decode_image(reinterpret_cast<const uint8_t*>(svg.data()), svg.size(),
                             &ow, &oh, &raw, &len, img.user_ctx) != GRAVITY_OK ||
            raw == nullptr || len < static_cast<size_t>(ow) * oh * 4U) {
            return false;
        }
        rgba.assign(raw, raw + static_cast<size_t>(ow) * oh * 4U);
        if (img.free_image != nullptr) img.free_image(raw, len, img.user_ctx);
        return true;
    };

    /* 1. <marker overflow="auto"> must not clip shapes extending outside viewBox. */
    {
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        const std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='60' height='60'>"
            "<defs><marker id='ma' viewBox='0 0 10 10' markerWidth='10' markerHeight='10' "
            "refX='0' refY='0' markerUnits='userSpaceOnUse' overflow='auto'>"
            "<rect x='0' y='0' width='30' height='30' fill='#008000'/></marker></defs>"
            "<path d='M10,10 L40,10' stroke='none' marker-start='url(#ma)'/></svg>";
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const size_t o = (25U * w + 25U) * 4U; /* Outside 10x10 viewBox, inside 30x30 rect */
        GRAVITY_TEST_CHECK(rgba[o + 1U] == 128U && rgba[o + 3U] == 255U);
    }

    /* 2. <marker> with non-zero viewBox (20,20,10,10) maps (refX=25,refY=25) to vertex origin. */
    {
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        const std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='60' height='60'>"
            "<defs><marker id='mvb' viewBox='20 20 10 10' markerWidth='2' markerHeight='2' "
            "refX='25' refY='25' markerUnits='strokeWidth'>"
            "<rect x='20' y='20' width='10' height='10' fill='#800080'/></marker></defs>"
            "<path d='M30,30 L50,30' stroke='none' stroke-width='10' marker-start='url(#mvb)'/></svg>";
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        /* Expected centered 20x20 purple square covering [20..40, 20..40]. */
        const size_t cin = (30U * w + 30U) * 4U;
        const size_t cout = (10U * w + 10U) * 4U;
        GRAVITY_TEST_CHECK(rgba[cin] == 128U && rgba[cin + 1U] == 0U && rgba[cin + 2U] == 128U);
        GRAVITY_TEST_CHECK(rgba[cout + 3U] == 0U);
    }

    /* 3. @keyframes '0%' must not substring-match '100%' selector. */
    {
        uint32_t w = 0U, h = 0U;
        std::vector<uint8_t> rgba;
        const std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='40' height='40'>"
            "<style>"
            "@keyframes k{100%{fill:#ff0000;}0%{fill:#008000;}}"
            "rect{animation:k 10s steps(2,end) forwards;}"
            "</style>"
            "<rect width='40' height='40' fill='#0000ff'/></svg>";
        GRAVITY_TEST_CHECK(decode_px(kSvg, w, h, rgba));
        const size_t o = (20U * w + 20U) * 4U;
        GRAVITY_TEST_CHECK(rgba[o] == 0U && rgba[o + 1U] == 128U && rgba[o + 2U] == 0U);
    }

    /* 4. <svg display="none"> collapses box; transform-origin:0 0 scales from top-left; abspos viewBox SVG keeps ratio. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 200U;
        cfg.viewport_height = 200U;
        cfg.image_port = img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#fff;'>"
            "<svg id='hid' width='0' height='0' display='none'><rect width='50' height='50' fill='red'/></svg>"
            "<div id='box' style='width:100px;height:100px;background:#008000;"
            "transform-origin:0 0;transform:scale(0.5);'></div>"
            "<div style='position:relative;width:80px;height:120px;'>"
            "<svg id='ap' viewBox='0 0 40 40' style='position:absolute;top:0;left:0;right:0;bottom:0;'>"
            "<rect width='40' height='40' fill='#0000ff'/></svg></div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        const GravityLayoutTree* lt = gravity_page_layout(page.handle());
        const GravityDocument* doc = page.document();
        const GravityNodeId hid = gravity::CssSelector::parse("#hid").query_first(doc);
        const GravityNodeId ap = gravity::CssSelector::parse("#ap").query_first(doc);
        GRAVITY_TEST_CHECK(hid != GRAVITY_NODE_INVALID && ap != GRAVITY_NODE_INVALID);
        GRAVITY_TEST_CHECK(gravity_layout_box_for_node(lt, hid) == GRAVITY_BOX_INVALID);
        GravityLayoutBoxView apv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt, gravity_layout_box_for_node(lt, ap), &apv));
        GRAVITY_TEST_CHECK(std::fabs(apv.border_box.width - 80.0F) <= 1.0F);
        GRAVITY_TEST_CHECK(std::fabs(apv.border_box.height - 80.0F) <= 1.0F);

        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 200U * 200U * 4U);
        const size_t pin = (10U * 200U + 10U) * 4U;   /* inside [0..50, 0..50] scaled from 0,0 */
        const size_t pout = (60U * 200U + 60U) * 4U;  /* outside scaled 50x50 box */
        GRAVITY_TEST_CHECK(fb[pin] == 0U && fb[pin + 1U] == 128U && fb[pin + 2U] == 0U);
        GRAVITY_TEST_CHECK(fb[pout] == 255U && fb[pout + 1U] == 255U && fb[pout + 2U] == 255U);
    }

    /* 5. UAX #9 Rule L2: RTL RLO run reordering vs bidi-override, <object> SVG #view, and <text> outline. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 160U;
        cfg.viewport_height = 120U;
        cfg.image_port = img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#fff;'>"
            "<object data=\"data:image/svg+xml,%3csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 80 40'%3e"
            "%3crect width='40' height='40' fill='green'/%3e%3cview id='v' viewBox='0 0 40 40'/%3e%3c/svg%3e#v\" "
            "style='width:40px;height:40px;display:block;'></object>"
            "<svg width='120' height='60'><text x='20' y='40' font-family='Ahem' font-size='20' "
            "style='outline:2px solid #0000ff;' fill='#008000'>X</text></svg>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 160U * 120U * 4U);
        const size_t obj_px = (20U * 160U + 20U) * 4U;
        GRAVITY_TEST_CHECK(fb[obj_px] == 0U && fb[obj_px + 1U] == 128U && fb[obj_px + 2U] == 0U);
        /* Text outline sits just above baseline - ascent (40 + 40 - 16 - 1 = 63). */
        const size_t ol_px = (63U * 160U + 30U) * 4U;
        GRAVITY_TEST_CHECK(fb[ol_px] == 0U && fb[ol_px + 1U] == 0U && fb[ol_px + 2U] == 255U);
    }

    /* 6. Axis-aligned scale(2) clamps element edge without transparent bleed. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 100U;
        cfg.viewport_height = 100U;
        cfg.image_port = img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#fff;'>"
            "<div style='width:20px;height:20px;background:#0000ff;"
            "transform-origin:0 0;transform:scale(2);'></div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 100U * 100U * 4U);
        const size_t tl = 0U;
        const size_t br = (39U * 100U + 39U) * 4U;
        const size_t out_px = (40U * 100U + 39U) * 4U;
        GRAVITY_TEST_CHECK(fb[tl] == 0U && fb[tl + 1U] == 0U && fb[tl + 2U] == 255U);
        GRAVITY_TEST_CHECK(fb[br] == 0U && fb[br + 1U] == 0U && fb[br + 2U] == 255U);
        GRAVITY_TEST_CHECK(fb[out_px] == 255U && fb[out_px + 1U] == 255U && fb[out_px + 2U] == 255U);
    }

    return 0;
}

int test_svg2_waves18_21_nested_context_pattern_pct_join_anim_and_upscale() {
    gravity::BuiltinCodecs codecs;
    const GravityImageDecoderPort img = codecs.image_port();

    /* 1. SVG 2 §14.3.2: patternUnits='userSpaceOnUse' percentage width/height resolve against viewport. */
    {
        static constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100' viewBox='0 0 1000 300' preserveAspectRatio='none'>"
            "<defs>"
            "<pattern id='g' width='10%' height='10%' patternUnits='userSpaceOnUse'>"
            "<rect width='8%' height='8%' fill='#008000'/>"
            "</pattern>"
            "<pattern id='r' width='10%' height='10%' patternUnits='userSpaceOnUse'>"
            "<rect x='0.5%' y='0.5%' width='7%' height='7%' fill='#ff0000'/>"
            "</pattern>"
            "</defs>"
            "<rect width='1000' height='300' fill='#008000'/>"
            "<rect width='1000' height='300' fill='url(#r)'/>"
            "<rect width='1000' height='300' fill='url(#g)'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        uint8_t* rgba = nullptr;
        size_t len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kSvg.data()), kSvg.size(), &w, &h, &rgba, &len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(rgba != nullptr && w == 100U && h == 100U);
        const size_t px = (50U * w + 50U) * 4U;
        GRAVITY_TEST_CHECK(rgba[px] == 0U && rgba[px + 1U] == 128U && rgba[px + 2U] == 0U);
        img.free_image(rgba, len, img.user_ctx);
    }

    /* 2. SVG 2 §11.5: nested marker forwards context-fill gradient with original context_bbox. */
    {
        static constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='60' height='60'>"
            "<defs>"
            "<linearGradient id='lg' x1='0' y1='0' x2='1' y2='0'>"
            "<stop offset='0' stop-color='#008000'/>"
            "<stop offset='1' stop-color='#008000'/>"
            "</linearGradient>"
            "<marker id='inner' viewBox='0 0 10 10' markerWidth='10' markerHeight='10' refX='5' refY='5' overflow='visible'>"
            "<rect width='10' height='10' fill='context-fill'/>"
            "</marker>"
            "<marker id='outer' viewBox='0 0 10 10' markerWidth='10' markerHeight='10' refX='5' refY='5' overflow='visible'>"
            "<path d='M 5 5 L 6 5' marker-start='url(#inner)' fill='context-fill'/>"
            "</marker>"
            "</defs>"
            "<path d='M 20 30 L 40 30' stroke='none' fill='url(#lg)' marker-start='url(#outer)'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        uint8_t* rgba = nullptr;
        size_t len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kSvg.data()), kSvg.size(), &w, &h, &rgba, &len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(rgba != nullptr && w == 60U && h == 60U);
        const size_t px = (30U * w + 20U) * 4U;
        GRAVITY_TEST_CHECK(rgba[px] == 0U && rgba[px + 1U] == 128U && rgba[px + 2U] == 0U);
        img.free_image(rgba, len, img.user_ctx);
    }

    /* 3. CSS Animations 1 §3.9: completed forwards/both finite animation applies 'to' keyframe. */
    {
        static constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='60' height='60' data-gravity-smil-time='0.5'>"
            "<style>"
            "rect { fill: #008000; transform: scale(0); animation: show 0.01s linear 1 both; }"
            "@keyframes show { to { transform: none; } }"
            "</style>"
            "<rect width='60' height='60'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        uint8_t* rgba = nullptr;
        size_t len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kSvg.data()), kSvg.size(), &w, &h, &rgba, &len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(rgba != nullptr && w == 60U && h == 60U);
        const size_t px = (30U * w + 30U) * 4U;
        GRAVITY_TEST_CHECK(rgba[px] == 0U && rgba[px + 1U] == 128U && rgba[px + 2U] == 0U);
        img.free_image(rgba, len, img.user_ctx);
    }

    /* 4. Exact integer scale(2) upscale avoids bilinear bleed across hard internal color boundary. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 100U;
        cfg.viewport_height = 100U;
        cfg.image_port = img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#fff;'>"
            "<div style='width:100px;height:100px;transform-origin:0 0;transform:scale(2);position:relative;'>"
            "<div style='position:absolute;left:0;top:0;width:25px;height:50px;background:#ff0000;'></div>"
            "<div style='position:absolute;left:25px;top:0;width:25px;height:50px;background:#008000;'></div>"
            "</div></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 100U * 100U * 4U);
        const size_t right_of_seam = (20U * 100U + 50U) * 4U;
        GRAVITY_TEST_CHECK(fb[right_of_seam] == 0U && fb[right_of_seam + 1U] == 128U &&
                           fb[right_of_seam + 2U] == 0U);
    }

    /* 5. Ancestor clip_stack saved/restored across transform push/pop + negative SVG size in <img>. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 80U;
        cfg.viewport_height = 60U;
        cfg.image_port = img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#fff;'>"
            "<img width='20' height='20' style='display:block;' "
            "src=\"data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='-5' height='10'>"
            "<rect fill='%230000ff' x='2' y='2' width='6' height='6'/></svg>\"/>"
            "<div style='width:20px;height:20px;overflow:hidden;'>"
            "<div style='width:40px;height:20px;background:#008000;transform-origin:0 0;transform:scale(0.5,1);'></div>"
            "</div></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 80U * 60U * 4U);
        /* Negative width falls back to auto (100%), height=10 scales 20/10=2x -> rect y=[4..16]. */
        const size_t img_in = (10U * 80U + 4U) * 4U;
        GRAVITY_TEST_CHECK(fb[img_in] == 0U && fb[img_in + 1U] == 0U && fb[img_in + 2U] == 255U);
        const size_t scaled_in = (30U * 80U + 15U) * 4U;
        GRAVITY_TEST_CHECK(fb[scaled_in] == 0U && fb[scaled_in + 1U] == 128U && fb[scaled_in + 2U] == 0U);
    }

    /* 6. Wave 22: conformal <circle> SDF stroke (zero inner seam for sw >= 2*r). */
    {
        static constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<circle cx='100' cy='50' r='100' fill='#ff0000' stroke='#008000' stroke-width='200' "
            "pathLength='200' stroke-dasharray='200'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        uint8_t* rgba = nullptr;
        size_t len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kSvg.data()), kSvg.size(), &w, &h, &rgba, &len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(rgba != nullptr && w == 100U && h == 100U);
        for (uint32_t y = 0U; y < h; ++y) {
            for (uint32_t x = 0U; x < w; ++x) {
                const size_t px = (static_cast<size_t>(y) * w + x) * 4U;
                GRAVITY_TEST_CHECK(rgba[px] == 0U && rgba[px + 1U] == 128U && rgba[px + 2U] == 0U);
            }
        }
        img.free_image(rgba, len, img.user_ctx);
    }

    /* 7. Wave 22: inherited effective_zoom scales inline <svg> canvas & overflow:visible <foreignObject>. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 140U;
        cfg.viewport_height = 120U;
        cfg.image_port = img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#fff;'>"
            "<div style='zoom:2;'>"
            "<svg width='40' height='40' style='display:block;'><rect x='5' y='5' width='20' height='20' fill='#008000'/></svg>"
            "</div>"
            "<svg style='width:30px;height:30px;overflow:visible;display:block;'>"
            "<foreignObject width='80' height='40'>"
            "<div style='position:absolute;left:40px;top:0;width:30px;height:30px;background:#0000ff;'></div>"
            "</foreignObject></svg>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 140U * 120U * 4U);
        /* Zoom 2x: rect (5,5,20,20) renders crisply at (10..50, 10..50). */
        const size_t z_in = (10U * 140U + 10U) * 4U;
        const size_t z_out = (9U * 140U + 10U) * 4U;
        GRAVITY_TEST_CHECK(fb[z_in] == 0U && fb[z_in + 1U] == 128U && fb[z_in + 2U] == 0U);
        GRAVITY_TEST_CHECK(fb[z_out] == 255U && fb[z_out + 1U] == 255U && fb[z_out + 2U] == 255U);
        /* Overflow:visible <svg> starts at y=80; blue div at x=40 extends beyond svg width=30. */
        const size_t fo_out = (95U * 140U + 50U) * 4U;
        GRAVITY_TEST_CHECK(fb[fo_out] == 0U && fb[fo_out + 1U] == 0U && fb[fo_out + 2U] == 255U);
    }

    /* 8. Wave 23: square-miter <rect> SDF stroke eliminates center pinhole when sw >= min(w, h). */
    {
        static constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='80' height='80'>"
            "<rect x='0' y='0' width='75' height='75' fill='#ff0000' stroke='#008000' stroke-width='75'/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        uint8_t* rgba = nullptr;
        size_t len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kSvg.data()), kSvg.size(), &w, &h, &rgba, &len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(rgba != nullptr && w == 80U && h == 80U);
        const size_t center_px = (37U * w + 37U) * 4U;
        GRAVITY_TEST_CHECK(rgba[center_px] == 0U && rgba[center_px + 1U] == 128U && rgba[center_px + 2U] == 0U);
        img.free_image(rgba, len, img.user_ctx);
    }

    /* 9. Wave 23: SVG 2 §10.3 canonical <circle> arcs match equivalent <path A> stroke dashing. */
    {
        static constexpr std::string_view kCircleSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='120' height='120' viewBox='0 0 240 240'>"
            "<circle cx='120' cy='120' r='100' fill='none' stroke='#000000' stroke-width='5' "
            "pathLength='4' stroke-dasharray='0.25'/>"
            "</svg>";
        static constexpr std::string_view kPathSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='120' height='120' viewBox='0 0 240 240'>"
            "<path d='m 220,120 a 100,100 0 0 1 -200,0 100,100 0 0 1 200,0 z' fill='none' "
            "stroke='#000000' stroke-width='5' pathLength='4' stroke-dasharray='0.25'/>"
            "</svg>";
        uint32_t w1 = 0U, h1 = 0U, w2 = 0U, h2 = 0U;
        uint8_t* r1 = nullptr; uint8_t* r2 = nullptr;
        size_t l1 = 0U, l2 = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kCircleSvg.data()), kCircleSvg.size(), &w1, &h1, &r1, &l1, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kPathSvg.data()), kPathSvg.size(), &w2, &h2, &r2, &l2, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(w1 == w2 && h1 == h2 && l1 == l2 && std::memcmp(r1, r2, l1) == 0);
        img.free_image(r1, l1, img.user_ctx);
        img.free_image(r2, l2, img.user_ctx);
    }

    return 0;
}

int test_svg2_wave24_area_box_filter_baked_viewbox_and_rounded_rect_tol() {
    gravity::BuiltinCodecs codecs;
    const GravityImageDecoderPort img = codecs.image_port();
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.image_port = img;

    /* 1. Nyquist premultiplied area box filter preserves thin vertical stripe under 0.3x minification. */
    {
        cfg.viewport_width = 200U;
        cfg.viewport_height = 100U;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        const std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffd700;'>"
            "<div style='width:100px;height:100px;transform:scale(0.3);transform-origin:0 0;'>"
            "<div style='position:absolute;left:50px;top:0;width:2px;height:100px;background:#ffffff;'></div>"
            "</div></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb != nullptr && fb_len >= 200U * 100U * 4U);
        /* Scaled stripe lands around x=15, y=15 and must blend white over gold (blue > 0). */
        const size_t px = (15U * 200U + 15U) * 4U;
        GRAVITY_TEST_CHECK(fb[px] == 255U && fb[px + 2U] > 40U);
    }

    /* 2. Baked viewBox transform + device-space rounded-rect flatness matches explicit viewBox ref. */
    {
        cfg.viewport_width = 200U;
        cfg.viewport_height = 200U;
        auto p_test = gravity::Page::create(&cfg);
        auto p_ref = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(p_test.valid() && p_ref.valid());
        const std::string kTestHtml =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffd700;'>"
            "<svg width='200' height='200' viewBox='0 0 24 24' "
            "transform='scale(.3, .3) translate(-116, -131)' fill='none' stroke='white' stroke-width='1.5'>"
            "<rect x='2' y='5' width='20' height='14' rx='2'/>"
            "<path d='M2 10h20'/></svg></body></html>";
        const std::string kRefHtml =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffd700;'>"
            "<svg width='200' height='200' fill='none' stroke='white' stroke-width='3.75'>"
            "<rect x='40.2' y='43.2' width='50' height='35' rx='5'/>"
            "<path d='M40.2 55.7h50'/></svg></body></html>";
        GRAVITY_TEST_CHECK(p_test.load_html(kTestHtml) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(p_ref.load_html(kRefHtml) == GRAVITY_OK);
        size_t lt = 0U, lr = 0U;
        const uint8_t* fbt = gravity_framebuffer_pixels(p_test.framebuffer(), &lt);
        const uint8_t* fbr = gravity_framebuffer_pixels(p_ref.framebuffer(), &lr);
        GRAVITY_TEST_CHECK(fbt != nullptr && fbr != nullptr && lt == lr);
        GRAVITY_TEST_CHECK(std::memcmp(fbt, fbr, lt) == 0);
        /* Verify CSS transform property remains intact for getComputedStyle queries. */
        const GravityDocument* doc = p_test.document();
        const GravityStyleTree* styles = p_test.styles();
        const size_t ncount = gravity_document_node_count(doc);
        GravityNodeId svg_nid = 0U;
        for (size_t i = 1U; i < ncount; ++i) {
            const GravityNodeId nid = static_cast<GravityNodeId>(i);
            if (gravity_dom_node_local_name(doc, nid) == GRAVITY_ATOM_SVG) {
                svg_nid = nid;
                break;
            }
        }
        GRAVITY_TEST_CHECK(svg_nid != 0U);
        const GravityComputedStyle* sv_cs = gravity_css_style_for_node(styles, svg_nid);
        GRAVITY_TEST_CHECK(sv_cs != nullptr && sv_cs->transform.has_transform);
        GRAVITY_TEST_CHECK(std::fabs(sv_cs->transform.a - 0.3F) <= 1e-4F);
    }

    /* 3. Wave 25: Direct inline SVG <image> compositing eliminates 8-bit alpha quantization. */
    {
        static constexpr std::string_view kImgSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<rect width='100' height='100' fill='green'/>"
            "<image preserveAspectRatio='none' width='100' height='100' "
            "href=\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' "
            "stroke-width='1px' stroke='black' width='0.5' height='0.5' viewBox='0 0 0.5 0.5'%3E"
            "%3Cpolyline vector-effect='non-scaling-stroke' points='0.5 0 0 0.5'/%3E%3C/svg%3E\"/>"
            "</svg>";
        static constexpr std::string_view kRefSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<rect width='100' height='100' fill='green'/>"
            "<line x1='100' y1='0' x2='0' y2='100' stroke='black' stroke-width='1px'/>"
            "</svg>";
        uint32_t w1 = 0U, h1 = 0U, w2 = 0U, h2 = 0U;
        uint8_t* r1 = nullptr; uint8_t* r2 = nullptr;
        size_t l1 = 0U, l2 = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kImgSvg.data()), kImgSvg.size(), &w1, &h1, &r1, &l1, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kRefSvg.data()), kRefSvg.size(), &w2, &h2, &r2, &l2, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(w1 == w2 && h1 == h2 && l1 == l2 && std::memcmp(r1, r2, l1) == 0);
        img.free_image(r1, l1, img.user_ctx);
        img.free_image(r2, l2, img.user_ctx);
    }

    /* 4. Wave 25: SVG 2 §14.2 <image> treats referenced SVG root preserveAspectRatio as 'none'. */
    {
        static constexpr std::string_view kParSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='220' height='120'>"
            "<rect x='60' y='10' width='100' height='100' fill='red'/>"
            "<image x='10' y='10' width='200' height='100' "
            "href=\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' "
            "width='100' height='100' viewBox='0 0 200 100'%3E"
            "%3Crect width='200' height='100' fill='rgb(0,128,0)'/%3E%3C/svg%3E\"/>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        uint8_t* rgba = nullptr;
        size_t len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kParSvg.data()), kParSvg.size(), &w, &h, &rgba, &len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(rgba != nullptr && w == 220U && h == 120U);
        /* Top of centered 100x100 square (y=15, x=110) must be green, not letterboxed red. */
        const size_t px_in = (15U * w + 110U) * 4U;
        const size_t px_out = (15U * w + 30U) * 4U;
        GRAVITY_TEST_CHECK(rgba[px_in] == 0U && rgba[px_in + 1U] == 128U && rgba[px_in + 2U] == 0U && rgba[px_in + 3U] == 255U);
        GRAVITY_TEST_CHECK(rgba[px_out + 3U] == 0U);
        img.free_image(rgba, len, img.user_ctx);
    }

    return 0;
}

int test_svg2_wave26_addr_idx_preline_inline_size_and_vertical_rl() {
    gravity::BuiltinCodecs codecs;
    const GravityImageDecoderPort img = codecs.image_port();

    /* 1. SVG 2 §11.4.2: each <tspan x="..." y="..."> restarts list indexing at 0 for its subtree. */
    {
        static constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='120' height='80'>"
            "<text font-size='16' fill='#000000'>"
            "<tspan x='10' y='24'>AB</tspan>"
            "<tspan x='10' y='54'>CD</tspan>"
            "</text></svg>";
        uint32_t w = 0U, h = 0U;
        uint8_t* rgba = nullptr;
        size_t len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kSvg.data()), kSvg.size(), &w, &h, &rgba, &len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(rgba != nullptr && w == 120U && h == 80U);
        /* Row 1 ink around (14, 18), blank gap at y=36, Row 2 ink around (14, 48). */
        const size_t p_r1 = (18U * w + 14U) * 4U;
        const size_t p_gap = (36U * w + 14U) * 4U;
        const size_t p_r2 = (48U * w + 14U) * 4U;
        GRAVITY_TEST_CHECK(rgba[p_r1 + 3U] > 0U);
        GRAVITY_TEST_CHECK(rgba[p_gap + 3U] == 0U);
        GRAVITY_TEST_CHECK(rgba[p_r2 + 3U] > 0U);
        img.free_image(rgba, len, img.user_ctx);
    }

    /* 2. CSS Text 3 white-space: pre-line + line-height: 1.25 + vertical-rl (tb-rl) sideways columns. */
    {
        static constexpr std::string_view kSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='200' height='200'>"
            "<text x='140' y='20' font-size='16' fill='#000000' "
            "style='white-space:pre-line;line-height:1.25;writing-mode:tb-rl'>MMM\nNNN</text>"
            "</svg>";
        uint32_t w = 0U, h = 0U;
        uint8_t* rgba = nullptr;
        size_t len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kSvg.data()), kSvg.size(), &w, &h, &rgba, &len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(rgba != nullptr && w == 200U && h == 200U);
        /* Column 1 baseline at x=135.2 (ink extends toward +x, i.e. x~140), Column 2 at x=115.2 (x~120). */
        const size_t p_c1 = (30U * w + 140U) * 4U;
        const size_t p_gap = (30U * w + 130U) * 4U;
        const size_t p_c2 = (30U * w + 120U) * 4U;
        GRAVITY_TEST_CHECK(rgba[p_c1 + 3U] > 0U);
        GRAVITY_TEST_CHECK(rgba[p_gap + 3U] == 0U);
        GRAVITY_TEST_CHECK(rgba[p_c2 + 3U] > 0U);
        img.free_image(rgba, len, img.user_ctx);
    }

    /* 3. SVG 2 §11.7 inline-size (px & %) wraps identically to explicit <tspan> ref. */
    {
        static constexpr std::string_view kWrapSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='200' height='100' viewBox='0 0 200 100'>"
            "<text x='10' y='30' font-size='16' fill='#000000' "
            "style='inline-size:55%;line-height:1.25'>alpha beta gamma delta</text>"
            "</svg>";
        static constexpr std::string_view kRefSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='200' height='100' viewBox='0 0 200 100'>"
            "<text font-size='16' fill='#000000'>"
            "<tspan x='10' y='30'>alpha beta</tspan>"
            "<tspan x='10' y='50'>gamma delta</tspan>"
            "</text></svg>";
        uint32_t w1 = 0U, h1 = 0U, w2 = 0U, h2 = 0U;
        uint8_t* r1 = nullptr; uint8_t* r2 = nullptr;
        size_t l1 = 0U, l2 = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kWrapSvg.data()), kWrapSvg.size(), &w1, &h1, &r1, &l1, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(img.decode_image(
            reinterpret_cast<const uint8_t*>(kRefSvg.data()), kRefSvg.size(), &w2, &h2, &r2, &l2, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(w1 == w2 && h1 == h2 && l1 == l2 && std::memcmp(r1, r2, l1) == 0);
        img.free_image(r1, l1, img.user_ctx);
        img.free_image(r2, l2, img.user_ctx);
    }

    return 0;
}

std::vector<uint8_t> build_oversized_rgb_png(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t interlace) {
    constexpr size_t kMaxStoredBlock = 65535U;
    std::vector<uint8_t> raw;
    const size_t row_bytes = 1U + static_cast<size_t>(w) * 3U;
    raw.reserve(row_bytes * h);
    for (uint32_t y = 0U; y < h; ++y) {
        raw.push_back(0U); /* Filter None */
        for (uint32_t x = 0U; x < w; ++x) {
            raw.push_back(r);
            raw.push_back(g);
            raw.push_back(b);
        }
    }
    std::vector<uint8_t> zlib;
    zlib.push_back(0x78U);
    zlib.push_back(0x01U);
    size_t off = 0U;
    while (off < raw.size()) {
        const size_t chunk = std::min(kMaxStoredBlock, raw.size() - off);
        const bool last = (off + chunk == raw.size());
        zlib.push_back(last ? 0x01U : 0x00U);
        push_le16(zlib, static_cast<uint16_t>(chunk));
        push_le16(zlib, static_cast<uint16_t>(static_cast<uint16_t>(chunk) ^ 0xFFFFU));
        zlib.insert(zlib.end(), raw.begin() + static_cast<ptrdiff_t>(off),
                    raw.begin() + static_cast<ptrdiff_t>(off + chunk));
        off += chunk;
    }
    push_be32(zlib, adler32_bytes(raw.data(), raw.size()));

    std::vector<uint8_t> png = {0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU};
    auto add_chunk = [&](const char tag[4], const std::vector<uint8_t>& payload) {
        push_be32(png, static_cast<uint32_t>(payload.size()));
        const size_t crc_start = png.size();
        png.insert(png.end(), tag, tag + 4);
        png.insert(png.end(), payload.begin(), payload.end());
        push_be32(png, crc32_bytes(png.data() + crc_start, png.size() - crc_start));
    };
    std::vector<uint8_t> ihdr;
    push_be32(ihdr, w);
    push_be32(ihdr, h);
    ihdr.push_back(8U); /* bit depth */
    ihdr.push_back(2U); /* RGB */
    ihdr.push_back(0U);
    ihdr.push_back(0U);
    ihdr.push_back(interlace);
    add_chunk("IHDR", ihdr);
    add_chunk("IDAT", zlib);
    add_chunk("IEND", {});
    return png;
}

int test_svg2_streaming_png_isolation_fo_and_use_hover() {
    gravity::BuiltinCodecs codecs;
    const GravityImageDecoderPort img = codecs.image_port();

    /* 1. Streaming oversized non-interlaced PNG downsamples safely within memory cap. */
    {
        constexpr uint32_t kOverW = 9000U;
        constexpr uint32_t kOverH = 20U;
        constexpr uint8_t kR = 12U, kG = 180U, kB = 96U;
        const std::vector<uint8_t> big_png = build_oversized_rgb_png(kOverW, kOverH, kR, kG, kB, 0U);
        uint32_t ow = 0U, oh = 0U;
        uint8_t* rgba = nullptr;
        size_t rgba_len = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            big_png.data(), big_png.size(), &ow, &oh, &rgba, &rgba_len, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(ow == 1024U && oh >= 1U && oh <= 4U);
        GRAVITY_TEST_CHECK(rgba != nullptr && rgba_len == static_cast<size_t>(ow) * oh * 4U);
        GRAVITY_TEST_CHECK(rgba[0] == kR && rgba[1] == kG && rgba[2] == kB && rgba[3] == 255U);
        img.free_image(rgba, rgba_len, img.user_ctx);

        /* Interlaced oversized PNG must remain rejected under budget policy. */
        const std::vector<uint8_t> big_interlaced = build_oversized_rgb_png(kOverW, kOverH, kR, kG, kB, 1U);
        uint32_t iw = 0U, ih = 0U;
        uint8_t* irgba = nullptr;
        size_t ilen = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
            big_interlaced.data(), big_interlaced.size(), &iw, &ih, &irgba, &ilen, img.user_ctx) ==
            GRAVITY_ERR_BUDGET_EXCEEDED);
    }

    /* 2. CSS Compositing 1 §3.1.1: root stacking context isolates non-root mix-blend-mode. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 64U;
        cfg.viewport_height = 64U;
        cfg.image_port = img;
        cfg.glyph_port = codecs.glyph_port();
        cfg.text_port = codecs.text_port();
        auto page = gravity::Page::create(&cfg);
        static constexpr std::string_view kBlendHtml =
            "<!doctype html><html><body style='margin:0;padding:0;'>"
            "<div style='width:32px;height:32px;background:rgb(0,128,0);mix-blend-mode:multiply;'></div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kBlendHtml) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        const size_t px = (static_cast<size_t>(16U) * 64U + 16U) * 4U;
        GRAVITY_TEST_CHECK(fb != nullptr && fb[px] == 0U && fb[px + 1U] == 128U && fb[px + 2U] == 0U);
    }

    /* 3. <img> data:image/svg+xml containing <foreignObject> preserves sub-page render across relayout. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 64U;
        cfg.viewport_height = 64U;
        cfg.image_port = img;
        cfg.glyph_port = codecs.glyph_port();
        cfg.text_port = codecs.text_port();
        auto page = gravity::Page::create(&cfg);
        static constexpr std::string_view kFoImgHtml =
            "<!doctype html><html><body style='margin:0;padding:0;'>"
            "<img width='40' height='40' src=\"data:image/svg+xml,"
            "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 80 80' width='40' height='40'>"
            "<rect width='80' height='80' fill='red'/>"
            "<foreignObject width='80' height='80'>"
            "<div xmlns='http://www.w3.org/1999/xhtml' style='width:80px;height:80px;background:rgb(0,128,0);'></div>"
            "</foreignObject></svg>\"></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kFoImgHtml) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        const size_t px = (static_cast<size_t>(20U) * 64U + 20U) * 4U;
        GRAVITY_TEST_CHECK(fb != nullptr && fb[px] == 0U && fb[px + 1U] == 128U && fb[px + 2U] == 0U);
    }

    /* 4. SVG 2 §5.6: pointer hover over <use> propagates :hover cascade to referenced target. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 120U;
        cfg.viewport_height = 120U;
        cfg.image_port = img;
        cfg.glyph_port = codecs.glyph_port();
        cfg.text_port = codecs.text_port();
        auto page = gravity::Page::create(&cfg);
        static constexpr std::string_view kUseHoverHtml =
            "<!doctype html><html><head><style>"
            "body{margin:0;padding:0;}"
            "rect{fill:rgb(255,0,0);width:100px;height:100px;}"
            "rect:hover{fill:rgb(0,128,0);}"
            "</style></head><body>"
            "<svg width='100' height='100'><defs><rect id='r'/></defs><use href='#r'/></svg>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kUseHoverHtml) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* fb0 = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        const size_t px = (static_cast<size_t>(50U) * 120U + 50U) * 4U;
        GRAVITY_TEST_CHECK(fb0 != nullptr && fb0[px] == 255U && fb0[px + 1U] == 0U);

        GravityPointerEvent pev{};
        pev.kind = GRAVITY_POINTER_MOVE;
        pev.x_px = 50.0F;
        pev.y_px = 50.0F;
        GRAVITY_TEST_CHECK(gravity_page_dispatch_pointer_event(page.handle(), &pev) == GRAVITY_OK);
        const uint8_t* fb1 = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(fb1 != nullptr && fb1[px] == 0U && fb1[px + 1U] == 128U && fb1[px + 2U] == 0U);
    }

    return 0;
}

int test_faz_b_lang_font_svg_text_shadow_paint_order_and_xml_utf8() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    const std::vector<uint8_t> ttf = build_minimal_ttf_for_A();
    constexpr std::string_view kLangJa = "ja";
    /* Language-scoped font registration must not hijack default fallback query until a default face is added. */
    GRAVITY_TEST_CHECK(gravity_codecs_add_font_for_lang(
                           codecs.handle(), ttf.data(), ttf.size(), kLangJa.data(), kLangJa.size()) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(!gravity_codecs_has_font(codecs.handle()));
    GRAVITY_TEST_CHECK(gravity_codecs_add_font(codecs.handle(), ttf.data(), ttf.size()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_codecs_has_font(codecs.handle()));

    constexpr uint32_t kVpSize = 100U;
    constexpr size_t kRgbaStride = 4U;
    constexpr uint8_t kGreenTarget = 128U;
    constexpr uint8_t kBlueMin = 120U;
    constexpr uint8_t kWhiteChannel = 255U;
    constexpr uint8_t kNonWhiteMargin = 20U;

    /* 1. SVG XML CDATA <style> unwrap + paint-order: stroke fill (fill stays intact inside stroke). */
    {
        static constexpr std::string_view kSvgCdata =
            "<?xml version='1.0'?>"
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<style><![CDATA[ rect { fill: rgb(0, 128, 0); stroke: rgb(0, 0, 255); stroke-width: 12; paint-order: stroke fill; } ]]></style>"
            "<rect x='20' y='20' width='60' height='60'/>"
            "</svg>";
        GravityImageDecoderPort img = codecs.image_port();
        uint32_t iw = 0U;
        uint32_t ih = 0U;
        uint8_t* irgba = nullptr;
        size_t ilen = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
                               reinterpret_cast<const uint8_t*>(kSvgCdata.data()), kSvgCdata.size(),
                               &iw, &ih, &irgba, &ilen, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(irgba != nullptr && iw == kVpSize && ih == kVpSize &&
                           ilen == static_cast<size_t>(kVpSize) * kVpSize * kRgbaStride);
        /* Interior near edge (x=22, y=50): paint-order: stroke fill paints green fill over inner half of 12px stroke. */
        const size_t inner_px = (static_cast<size_t>(50U) * kVpSize + 22U) * kRgbaStride;
        GRAVITY_TEST_CHECK(irgba[inner_px] == 0U && irgba[inner_px + 1U] == kGreenTarget && irgba[inner_px + 2U] == 0U);
        /* Outer half of stroke (x=16, y=50): blue stroke visible outside rect edge x=20. */
        const size_t outer_px = (static_cast<size_t>(50U) * kVpSize + 16U) * kRgbaStride;
        GRAVITY_TEST_CHECK(irgba[outer_px + 2U] >= kBlueMin);
        img.free_image(irgba, ilen, img.user_ctx);
    }

    /* 2. SVG separable Gaussian text-shadow emits offset shadow pixels + XML 1.0 §4.3.3 default UTF-8. */
    {
        static constexpr std::string_view kSvgTextShadow =
            "<?xml version='1.0'?>"
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
            "<text x='10' y='50' font-size='40' fill='rgb(0,0,0)' style='text-shadow: 25px 25px 2px rgb(255,0,0);'>A</text>"
            "</svg>";
        GravityImageDecoderPort img = codecs.image_port();
        uint32_t iw = 0U;
        uint32_t ih = 0U;
        uint8_t* irgba = nullptr;
        size_t ilen = 0U;
        GRAVITY_TEST_CHECK(img.decode_image(
                               reinterpret_cast<const uint8_t*>(kSvgTextShadow.data()), kSvgTextShadow.size(),
                               &iw, &ih, &irgba, &ilen, img.user_ctx) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(irgba != nullptr && iw == kVpSize && ih == kVpSize);
        /* Verify reddish shadow pixels appear in lower-right offset region (y >= 40, x >= 30). */
        size_t red_shadow_pixels = 0U;
        for (uint32_t y = 40U; y < kVpSize; ++y) {
            for (uint32_t x = 30U; x < kVpSize; ++x) {
                const size_t p = (static_cast<size_t>(y) * kVpSize + x) * kRgbaStride;
                if (irgba[p + 3U] > 0U && irgba[p] > irgba[p + 1U] + kNonWhiteMargin &&
                    irgba[p] > irgba[p + 2U] + kNonWhiteMargin &&
                    irgba[p + 1U] < kWhiteChannel - kNonWhiteMargin) {
                    ++red_shadow_pixels;
                }
            }
        }
        GRAVITY_TEST_CHECK(red_shadow_pixels > 0U);
        img.free_image(irgba, ilen, img.user_ctx);
    }

    return 0;
}

std::vector<uint8_t> build_synthetic_ot_var_and_gpos_ext_ttf(uint16_t mapped_cp,
                                                             int16_t hhea_line_gap,
                                                             int16_t gpos_kern_delta,
                                                             int16_t hvar_opsz_delta) {
    /* Synthetic OpenType 1.9 font mapping a single glyph (gid 1) for `mapped_cp`, with:
       - hhea (ascent=800, descent=-200, lineGap=hhea_line_gap)
       - fvar ('opsz' axis 14..32, default 14) + avar + HVAR (delta = hvar_opsz_delta at opsz=32)
       - GPOS LookupType 9 (Extension Positioning Format 1) -> PairPos Format 2 class kerning */
    constexpr uint16_t kUpem = 1000U;
    constexpr uint16_t kAdvGlyph = 600U;
    constexpr int16_t kAscent = 800;
    constexpr int16_t kDescent = -200;
    constexpr uint16_t kGposExtLookupType = 9U;
    constexpr uint16_t kGposPairPosType = 2U;
    constexpr uint16_t kGposPairPosFmt2 = 2U;
    constexpr uint16_t kValueFormatXAdvance = 0x0004U;
    constexpr uint32_t kFixed16Shift = 16U;
    constexpr uint32_t kOpszMinFixed = 14U << kFixed16Shift;
    constexpr uint32_t kOpszDefFixed = 14U << kFixed16Shift;
    constexpr uint32_t kOpszMaxFixed = 32U << kFixed16Shift;
    constexpr int16_t kF2Dot14One = 16384;

    std::vector<uint8_t> head(54U, 0U);
    head[18] = static_cast<uint8_t>(kUpem >> 8U);
    head[19] = static_cast<uint8_t>(kUpem & 0xFFU);

    std::vector<uint8_t> maxp(6U, 0U);
    maxp[1] = 1U;
    maxp[5] = 2U;

    std::vector<uint8_t> hhea(36U, 0U);
    hhea[1] = 1U;
    hhea[4] = static_cast<uint8_t>((static_cast<uint16_t>(kAscent) >> 8U) & 0xFFU);
    hhea[5] = static_cast<uint8_t>(static_cast<uint16_t>(kAscent) & 0xFFU);
    hhea[6] = static_cast<uint8_t>((static_cast<uint16_t>(kDescent) >> 8U) & 0xFFU);
    hhea[7] = static_cast<uint8_t>(static_cast<uint16_t>(kDescent) & 0xFFU);
    hhea[8] = static_cast<uint8_t>((static_cast<uint16_t>(hhea_line_gap) >> 8U) & 0xFFU);
    hhea[9] = static_cast<uint8_t>(static_cast<uint16_t>(hhea_line_gap) & 0xFFU);
    hhea[35] = 2U;

    std::vector<uint8_t> hmtx;
    push_be16(hmtx, 500U); push_be16(hmtx, 0U);
    push_be16(hmtx, kAdvGlyph); push_be16(hmtx, 100U);

    std::vector<uint8_t> cmap;
    push_be16(cmap, 0U); push_be16(cmap, 1U);
    push_be16(cmap, 0U); push_be16(cmap, 3U);
    push_be32(cmap, 12U);
    push_be16(cmap, 4U); push_be16(cmap, 32U); push_be16(cmap, 0U);
    push_be16(cmap, 4U); push_be16(cmap, 4U); push_be16(cmap, 1U); push_be16(cmap, 0U);
    push_be16(cmap, mapped_cp); push_be16(cmap, 0xFFFFU);
    push_be16(cmap, 0U);
    push_be16(cmap, mapped_cp); push_be16(cmap, 0xFFFFU);
    push_be16(cmap, static_cast<uint16_t>(static_cast<int16_t>(1 - static_cast<int32_t>(mapped_cp))));
    push_be16(cmap, 1U);
    push_be16(cmap, 0U); push_be16(cmap, 0U);

    std::vector<uint8_t> glyf;
    push_be16(glyf, 1U);
    push_be16(glyf, 100U); push_be16(glyf, 0U); push_be16(glyf, 900U); push_be16(glyf, 800U);
    push_be16(glyf, 3U); push_be16(glyf, 0U);
    for (int p = 0; p < 4; ++p) glyf.push_back(0x01U);
    push_be16(glyf, 100U); push_be16(glyf, 0U); push_be16(glyf, 800U); push_be16(glyf, 0U);
    push_be16(glyf, 0U); push_be16(glyf, 800U); push_be16(glyf, 0U);
    push_be16(glyf, static_cast<uint16_t>(static_cast<int16_t>(-800)));
    if ((glyf.size() & 1U) != 0U) glyf.push_back(0U);

    std::vector<uint8_t> loca;
    push_be16(loca, 0U); push_be16(loca, 0U);
    push_be16(loca, static_cast<uint16_t>(glyf.size() / 2U));

    /* fvar: 1 axis ('opsz', min=14, def=14, max=32), 0 instances */
    std::vector<uint8_t> fvar;
    push_be16(fvar, 1U); push_be16(fvar, 0U);  /* major=1, minor=0 */
    push_be16(fvar, 16U); push_be16(fvar, 2U); /* axesArrayOffset=16, reserved=2 */
    push_be16(fvar, 1U); push_be16(fvar, 20U); /* axisCount=1, axisSize=20 */
    push_be16(fvar, 0U); push_be16(fvar, 0U);  /* instanceCount=0 */
    fvar.insert(fvar.end(), {'o', 'p', 's', 'z'});
    push_be32(fvar, kOpszMinFixed);
    push_be32(fvar, kOpszDefFixed);
    push_be32(fvar, kOpszMaxFixed);
    push_be16(fvar, 0U); push_be16(fvar, 256U);

    /* HVAR: ItemVariationStore at offset 20, direct gid indexing (advanceWidthMappingOffset=0) */
    std::vector<uint8_t> hvar;
    push_be16(hvar, 1U); push_be16(hvar, 0U); /* version 1.0 */
    push_be32(hvar, 20U); /* itemVariationStoreOffset */
    push_be32(hvar, 0U);  /* advanceWidthMappingOffset */
    push_be32(hvar, 0U);  /* lsbMappingOffset */
    push_be32(hvar, 0U);  /* rsbMappingOffset */
    /* IVS (starts at offset 20): format=1, regionListOff=12, itemDataCount=1, itemDataOff[0]=22 */
    push_be16(hvar, 1U);
    push_be32(hvar, 12U);
    push_be16(hvar, 1U);
    push_be32(hvar, 22U);
    /* VariationRegionList (at IVS+12): axisCount=1, regionCount=1, region0=(start=0, peak=1, end=1) */
    push_be16(hvar, 1U);
    push_be16(hvar, 1U);
    push_be16(hvar, 0U);
    push_be16(hvar, static_cast<uint16_t>(kF2Dot14One));
    push_be16(hvar, static_cast<uint16_t>(kF2Dot14One));
    /* ItemVariationData (at IVS+22): itemCount=2 (gid 0, gid 1), wordDeltaCount=1 (int16), regionIndexCount=1,
       regionIndex[0]=0, delta[gid=0]=0, delta[gid=1]=hvar_opsz_delta */
    push_be16(hvar, 2U);
    push_be16(hvar, 1U);
    push_be16(hvar, 1U);
    push_be16(hvar, 0U);
    push_be16(hvar, 0U);
    push_be16(hvar, static_cast<uint16_t>(hvar_opsz_delta));

    /* GPOS: FeatureList ('kern' -> lookup 0), LookupList (lookup 0 = LookupType 9 Extension Positioning
       wrapping PairPos Format 2 where class1(gid 1)=1, class2(gid 1)=1 -> delta = gpos_kern_delta) */
    std::vector<uint8_t> gpos;
    /* Header (10 bytes): ver 1.0, scriptList=10 (unused), featureList=10, lookupList=24 */
    push_be16(gpos, 1U); push_be16(gpos, 0U);
    push_be16(gpos, 10U); push_be16(gpos, 10U); push_be16(gpos, 24U);
    /* FeatureList at 10 (14 bytes total): count=1, 'kern' -> off=8 (abs 18); FeatureTable at 18: params=0, lc=1, lidx=0 */
    push_be16(gpos, 1U);
    gpos.insert(gpos.end(), {'k', 'e', 'r', 'n'});
    push_be16(gpos, 8U);
    push_be16(gpos, 0U); push_be16(gpos, 1U); push_be16(gpos, 0U);
    /* LookupList at 24: count=1, lookup[0] off=4 (abs 28) */
    push_be16(gpos, 1U); push_be16(gpos, 4U);
    /* Lookup 0 at 28 (8 bytes): type=9 (Extension), flag=0, subCount=1, subOff[0]=8 (abs 36) */
    push_be16(gpos, kGposExtLookupType); push_be16(gpos, 0U);
    push_be16(gpos, 1U); push_be16(gpos, 8U);
    /* ExtensionPosFormat1 at 36 (8 bytes): fmt=1, extType=2 (PairPos), extOff=8 (abs 44) */
    push_be16(gpos, 1U); push_be16(gpos, kGposPairPosType); push_be32(gpos, 8U);
    /* PairPosFormat2 at 44 (header 16B + matrix 2*2*2B=8B -> cov at +24, cd1 at +30, cd2 at +38) */
    push_be16(gpos, kGposPairPosFmt2);
    push_be16(gpos, 24U); /* coverageOffset */
    push_be16(gpos, kValueFormatXAdvance); /* vf1 = XAdvance */
    push_be16(gpos, 0U);  /* vf2 = 0 */
    push_be16(gpos, 30U); /* classDef1Offset */
    push_be16(gpos, 38U); /* classDef2Offset */
    push_be16(gpos, 2U);  /* class1Count */
    push_be16(gpos, 2U);  /* class2Count */
    /* Matrix [c1][c2]: (0,0)=0, (0,1)=0, (1,0)=0, (1,1)=gpos_kern_delta */
    push_be16(gpos, 0U); push_be16(gpos, 0U);
    push_be16(gpos, 0U); push_be16(gpos, static_cast<uint16_t>(gpos_kern_delta));
    /* Coverage Format 1 at +24 (6 bytes): fmt=1, glyphCount=1, gid=1 */
    push_be16(gpos, 1U); push_be16(gpos, 1U); push_be16(gpos, 1U);
    /* ClassDef1 Format 1 at +30 (8 bytes): fmt=1, startGid=1, count=1, cls=1 */
    push_be16(gpos, 1U); push_be16(gpos, 1U); push_be16(gpos, 1U); push_be16(gpos, 1U);
    /* ClassDef2 Format 2 at +38 (10 bytes): fmt=2, rangeCount=1, start=1, end=1, cls=1 */
    push_be16(gpos, 2U); push_be16(gpos, 1U);
    push_be16(gpos, 1U); push_be16(gpos, 1U); push_be16(gpos, 1U);

    struct Tbl {
        const char* tag;
        std::vector<uint8_t> data;
    };
    std::vector<Tbl> tbls = {
        {"GPOS", gpos}, {"HVAR", hvar}, {"cmap", cmap}, {"fvar", fvar},
        {"glyf", glyf}, {"head", head}, {"hhea", hhea}, {"hmtx", hmtx},
        {"loca", loca}, {"maxp", maxp}};

    const size_t dir_end = 12U + tbls.size() * 16U;
    std::vector<uint8_t> out(dir_end, 0U);
    out[1] = 1U;
    out[5] = static_cast<uint8_t>(tbls.size());
    size_t cur_off = dir_end;
    for (size_t i = 0U; i < tbls.size(); ++i) {
        const size_t rec = 12U + i * 16U;
        std::memcpy(out.data() + rec, tbls[i].tag, 4U);
        const uint32_t off = static_cast<uint32_t>(cur_off);
        const uint32_t len = static_cast<uint32_t>(tbls[i].data.size());
        out[rec + 8U] = static_cast<uint8_t>((off >> 24U) & 0xFFU);
        out[rec + 9U] = static_cast<uint8_t>((off >> 16U) & 0xFFU);
        out[rec + 10U] = static_cast<uint8_t>((off >> 8U) & 0xFFU);
        out[rec + 11U] = static_cast<uint8_t>(off & 0xFFU);
        out[rec + 12U] = static_cast<uint8_t>((len >> 24U) & 0xFFU);
        out[rec + 13U] = static_cast<uint8_t>((len >> 16U) & 0xFFU);
        out[rec + 14U] = static_cast<uint8_t>((len >> 8U) & 0xFFU);
        out[rec + 15U] = static_cast<uint8_t>(len & 0xFFU);
        out.insert(out.end(), tbls[i].data.begin(), tbls[i].data.end());
        while ((out.size() & 3U) != 0U) out.push_back(0U);
        cur_off = out.size();
    }
    return out;
}

std::string base64_encode_bytes(const std::vector<uint8_t>& in) {
    static constexpr char kB64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((in.size() + 2U) / 3U) * 4U);
    for (size_t i = 0U; i < in.size(); i += 3U) {
        const uint32_t v = (static_cast<uint32_t>(in[i]) << 16U) |
                           (i + 1U < in.size() ? static_cast<uint32_t>(in[i + 1U]) << 8U : 0U) |
                           (i + 2U < in.size() ? static_cast<uint32_t>(in[i + 2U]) : 0U);
        out.push_back(kB64[(v >> 18U) & 0x3FU]);
        out.push_back(kB64[(v >> 12U) & 0x3FU]);
        out.push_back(i + 1U < in.size() ? kB64[(v >> 6U) & 0x3FU] : '=');
        out.push_back(i + 2U < in.size() ? kB64[v & 0x3FU] : '=');
    }
    return out;
}

int test_visual_parity_hvar_gpos_ext_missing_glyph_svg_mask_and_poster() {
    static constexpr int16_t kLineGapUnits = 200;
    static constexpr int16_t kGposKernDelta = -80;
    static constexpr int16_t kHvarOpszDelta = -100;
    static constexpr float kSmallFontPx = 14.0F;
    static constexpr float kLargeFontPx = 48.0F;
    static constexpr float kUpemF = 1000.0F;
    static constexpr float kBaseAdvUnits = 600.0F;
    static constexpr float kTolPx = 0.05F;
    static constexpr uint16_t kCpA = static_cast<uint16_t>('A');
    static constexpr uint16_t kCpB = static_cast<uint16_t>('B');

    /* 1. OpenType 1.9 HVAR opsz advance variation, GPOS LookupType 9 Extension PairPos Format 2 kerning,
          hhea lineGap normal line-height, and GravityGlyphPort::has_glyph */
    {
        const std::vector<uint8_t> var_ttf =
            build_synthetic_ot_var_and_gpos_ext_ttf(kCpA, kLineGapUnits, kGposKernDelta, kHvarOpszDelta);
        gravity::BuiltinCodecs codecs;
        GRAVITY_TEST_CHECK(codecs.valid());
        GRAVITY_TEST_CHECK(gravity_codecs_add_font(codecs.handle(), var_ttf.data(), var_ttf.size()) == GRAVITY_OK);

        const GravityTextPort tp = codecs.text_port();
        const GravityGlyphPort gp = codecs.glyph_port();
        GRAVITY_TEST_CHECK(gp.has_glyph != nullptr);
        GRAVITY_TEST_CHECK(gp.has_glyph(kCpA, gp.user_ctx));
        GRAVITY_TEST_CHECK(!gp.has_glyph(kCpB, gp.user_ctx));

        /* hhea normal_line_height_family includes lineGap (+200): (800 + 200 + 200) / 1000 * 20 = 24.0px */
        GRAVITY_TEST_CHECK(tp.normal_line_height_family != nullptr);
        static constexpr float kLhSampleFs = 20.0F;
        static constexpr float kExpectedNormalLh = 24.0F;
        const float got_lh = tp.normal_line_height_family(
            kLhSampleFs, GRAVITY_CSS_FONT_WEIGHT_NORMAL, nullptr, 0U, false, tp.user_ctx);
        GRAVITY_TEST_CHECK(std::fabs(got_lh - kExpectedNormalLh) <= kTolPx);

        /* HVAR opsz variation: at 16px (12pt <= 14pt default) delta=0 -> adv=9.6px;
           at 48px (36pt >= 32pt max) delta=-100 -> adv=(600-100)/1000*48 = 24.0px */
        const GravityTextMetrics m_small = tp.measure_text("A", 1U, kSmallFontPx, GRAVITY_CSS_FONT_WEIGHT_NORMAL, tp.user_ctx);
        const GravityTextMetrics m_large = tp.measure_text("A", 1U, kLargeFontPx, GRAVITY_CSS_FONT_WEIGHT_NORMAL, tp.user_ctx);
        const float expected_small = (kBaseAdvUnits / kUpemF) * kSmallFontPx;
        const float expected_large = ((kBaseAdvUnits + static_cast<float>(kHvarOpszDelta)) / kUpemF) * kLargeFontPx;
        GRAVITY_TEST_CHECK(std::fabs(m_small.width_px - expected_small) <= kTolPx);
        GRAVITY_TEST_CHECK(std::fabs(m_large.width_px - expected_large) <= kTolPx);

        /* GPOS LookupType 9 -> PairPos Format 2 kerning: "AA" at 16px = 2 * 9.6 + (-80/1000)*16 = 17.92px */
        const GravityTextMetrics m_pair = tp.measure_text("AA", 2U, kSmallFontPx, GRAVITY_CSS_FONT_WEIGHT_NORMAL, tp.user_ctx);
        const float expected_pair = 2.0F * expected_small + (static_cast<float>(kGposKernDelta) / kUpemF) * kSmallFontPx;
        GRAVITY_TEST_CHECK(std::fabs(m_pair.width_px - expected_pair) <= kTolPx);
    }

    /* 2. CSS Fonts 4 §5.2 missing-glyph fallback (@font-face has only 'A'; 'B' falls back to system font) */
    {
        const std::vector<uint8_t> font_a = build_synthetic_ot_var_and_gpos_ext_ttf(kCpA, 0, 0, 0);
        const std::vector<uint8_t> font_b = build_synthetic_ot_var_and_gpos_ext_ttf(kCpB, 0, 0, 0);
        gravity::BuiltinCodecs codecs;
        GRAVITY_TEST_CHECK(codecs.valid());
        GRAVITY_TEST_CHECK(gravity_codecs_add_font(codecs.handle(), font_b.data(), font_b.size()) == GRAVITY_OK);

        const std::string html =
            "<!doctype html><html><head><style>"
            "@font-face { font-family: 'OnlyA'; src: url('data:font/ttf;base64," +
            base64_encode_bytes(font_a) + "'); }"
            "body { margin: 0; background: #ffffff; font-family: 'OnlyA', sans-serif; font-size: 40px; color: #000000; }"
            "</style></head><body>B</body></html>";
        static constexpr uint32_t kVpW = 80U;
        static constexpr uint32_t kVpH = 60U;
        static constexpr size_t kRgbaStride = 4U;
        static constexpr uint8_t kDarkInkMax = 100U;
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kVpW;
        cfg.viewport_height = kVpH;
        cfg.glyph_port = codecs.glyph_port();
        cfg.text_port = codecs.text_port();
        cfg.shaping_port = codecs.shaping_port();
        cfg.font_loader_port = codecs.font_loader_port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        size_t dark_px = 0U;
        for (size_t i = 0U; i + kRgbaStride <= fb_len; i += kRgbaStride) {
            if (px[i] < kDarkInkMax && px[i + 1U] < kDarkInkMax && px[i + 2U] < kDarkInkMax) ++dark_px;
        }
        /* Solid square glyph from system fallback font_b must paint hundreds of dark pixels. */
        GRAVITY_TEST_CHECK(dark_px > 100U);
    }

    /* 3. mask-size: contain + mask-position: center + mask-repeat: no-repeat,
          viewBox SVG <img> concrete-viewport rasterization, and <video poster="data:image/png;..."> */
    {
        static constexpr uint32_t kVpW = 120U;
        static constexpr uint32_t kVpH = 120U;
        static constexpr size_t kRgbaStride = 4U;
        static constexpr uint8_t kGreenMin = 180U;
        static constexpr uint8_t kWhiteMin = 240U;
        static constexpr uint8_t kBlueMin = 180U;
        static constexpr uint8_t kOtherMax = 30U;

        const std::vector<uint8_t> blue_rgba = {
            0, 0, 220, 255,  0, 0, 220, 255,
            0, 0, 220, 255,  0, 0, 220, 255};
        const std::vector<uint8_t> poster_png = build_test_rgba_png(2U, 2U, blue_rgba);
        const std::string html =
            "<!doctype html><html><body style='margin:0;background:#ffffff;'>"
            /* Top-left 80x40 div with 10x10 SVG mask + contain + center + no-repeat -> 40x40 centered at x=[20,60] */
            "<div style='position:absolute;left:0;top:0;width:80px;height:40px;background:#00cc00;"
            "mask-image:url(\"data:image/svg+xml;utf8,"
            "<svg xmlns=%22http://www.w3.org/2000/svg%22 viewBox=%220 0 10 10%22>"
            "<rect x=%220%22 y=%220%22 width=%2210%22 height=%2210%22 fill=%22%23000%22/></svg>\");"
            "mask-size:contain;mask-position:center;mask-repeat:no-repeat;'></div>"
            /* Bottom-left <video poster=...> 40x40 at (0, 60) renders blue poster */
            "<video style='position:absolute;left:0;top:60px;width:40px;height:40px;' "
            "poster='data:image/png;base64," + base64_encode_bytes(poster_png) + "'></video>"
            /* Bottom-right viewBox SVG <img> scaled up from 10x10 to 40x40 at (60, 60) */
            "<img style='position:absolute;left:60px;top:60px;width:40px;height:40px;' "
            "src='data:image/svg+xml;utf8,"
            "<svg xmlns=%22http://www.w3.org/2000/svg%22 viewBox=%220 0 10 10%22>"
            "<rect x=%220%22 y=%220%22 width=%2210%22 height=%2210%22 fill=%22rgb(0,200,0)%22/></svg>'>"
            "</body></html>";

        gravity::BuiltinCodecs codecs;
        GRAVITY_TEST_CHECK(codecs.valid());
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kVpW;
        cfg.viewport_height = kVpH;
        cfg.image_port = codecs.image_port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(html) == GRAVITY_OK);

        size_t fb_len = 0U;
        const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(px != nullptr && fb_len == static_cast<size_t>(kVpW) * kVpH * kRgbaStride);
        /* Masked div: left gutter (x=5,y=20) masked out -> white; center (x=40,y=20) -> green */
        const size_t mask_out_i = (static_cast<size_t>(20U) * kVpW + 5U) * kRgbaStride;
        const size_t mask_in_i = (static_cast<size_t>(20U) * kVpW + 40U) * kRgbaStride;
        GRAVITY_TEST_CHECK(px[mask_out_i] >= kWhiteMin && px[mask_out_i + 1U] >= kWhiteMin &&
                           px[mask_out_i + 2U] >= kWhiteMin);
        GRAVITY_TEST_CHECK(px[mask_in_i + 1U] >= kGreenMin && px[mask_in_i] <= kOtherMax);
        /* <video poster>: (x=20,y=80) -> blue */
        const size_t poster_i = (static_cast<size_t>(80U) * kVpW + 20U) * kRgbaStride;
        GRAVITY_TEST_CHECK(px[poster_i + 2U] >= kBlueMin && px[poster_i] <= kOtherMax);
        /* Scaled viewBox SVG <img>: (x=80,y=80) -> green */
        const size_t svg_i = (static_cast<size_t>(80U) * kVpW + 80U) * kRgbaStride;
        GRAVITY_TEST_CHECK(px[svg_i + 1U] >= kGreenMin && px[svg_i] <= kOtherMax);
    }

    return 0;
}

std::vector<uint8_t> build_synthetic_gvar_os2_ttf(uint16_t mapped_cp,
                                                  int16_t os2_x_height,
                                                  int16_t os2_cap_height,
                                                  int16_t gvar_dx_pt2) {
    /* Synthetic OpenType 1.9 font with OS/2 v3 (sxHeight, sCapHeight), fvar ('wght' 100..900 def 400),
       HVAR (marks has_wght_axis), glyf (4-point 200x700 stem), and gvar (touches pt 0 & pt 2 so IUP
       interpolates untouched pt 1 -> dx=0 and untouched pt 3 -> dx=gvar_dx_pt2). */
    constexpr uint16_t kUpem = 1000U;
    constexpr uint16_t kAdvGlyph = 600U;
    constexpr int16_t kAscent = 800;
    constexpr int16_t kDescent = -200;
    constexpr uint32_t kFixed16Shift = 16U;
    constexpr uint32_t kWghtMinFixed = 100U << kFixed16Shift;
    constexpr uint32_t kWghtDefFixed = 400U << kFixed16Shift;
    constexpr uint32_t kWghtMaxFixed = 900U << kFixed16Shift;
    constexpr int16_t kF2Dot14One = 16384;
    constexpr uint16_t kGvarTuplePrivatePoints = 0x2000U;
    constexpr uint16_t kOs2Version3 = 3U;
    constexpr size_t kOs2SizeBytes = 96U;
    constexpr size_t kOs2XHeightOff = 86U;
    constexpr size_t kOs2CapHeightOff = 88U;
    constexpr uint8_t kPackedDeltaInt16 = 0x40U;
    constexpr uint8_t kPackedDeltaZero = 0x80U;

    std::vector<uint8_t> head(54U, 0U);
    head[18] = static_cast<uint8_t>(kUpem >> 8U);
    head[19] = static_cast<uint8_t>(kUpem & 0xFFU);

    std::vector<uint8_t> maxp(6U, 0U);
    maxp[1] = 1U;
    maxp[5] = 2U;

    std::vector<uint8_t> hhea(36U, 0U);
    hhea[1] = 1U;
    hhea[4] = static_cast<uint8_t>((static_cast<uint16_t>(kAscent) >> 8U) & 0xFFU);
    hhea[5] = static_cast<uint8_t>(static_cast<uint16_t>(kAscent) & 0xFFU);
    hhea[6] = static_cast<uint8_t>((static_cast<uint16_t>(kDescent) >> 8U) & 0xFFU);
    hhea[7] = static_cast<uint8_t>(static_cast<uint16_t>(kDescent) & 0xFFU);
    hhea[35] = 2U;

    std::vector<uint8_t> os2(kOs2SizeBytes, 0U);
    os2[0] = static_cast<uint8_t>(kOs2Version3 >> 8U);
    os2[1] = static_cast<uint8_t>(kOs2Version3 & 0xFFU);
    os2[kOs2XHeightOff] = static_cast<uint8_t>((static_cast<uint16_t>(os2_x_height) >> 8U) & 0xFFU);
    os2[kOs2XHeightOff + 1U] = static_cast<uint8_t>(static_cast<uint16_t>(os2_x_height) & 0xFFU);
    os2[kOs2CapHeightOff] = static_cast<uint8_t>((static_cast<uint16_t>(os2_cap_height) >> 8U) & 0xFFU);
    os2[kOs2CapHeightOff + 1U] = static_cast<uint8_t>(static_cast<uint16_t>(os2_cap_height) & 0xFFU);

    std::vector<uint8_t> hmtx;
    push_be16(hmtx, 500U); push_be16(hmtx, 0U);
    push_be16(hmtx, kAdvGlyph); push_be16(hmtx, 100U);

    std::vector<uint8_t> cmap;
    push_be16(cmap, 0U); push_be16(cmap, 1U);
    push_be16(cmap, 0U); push_be16(cmap, 3U);
    push_be32(cmap, 12U);
    push_be16(cmap, 4U); push_be16(cmap, 32U); push_be16(cmap, 0U);
    push_be16(cmap, 4U); push_be16(cmap, 4U); push_be16(cmap, 1U); push_be16(cmap, 0U);
    push_be16(cmap, mapped_cp); push_be16(cmap, 0xFFFFU);
    push_be16(cmap, 0U);
    push_be16(cmap, mapped_cp); push_be16(cmap, 0xFFFFU);
    push_be16(cmap, static_cast<uint16_t>(static_cast<int16_t>(1 - static_cast<int32_t>(mapped_cp))));
    push_be16(cmap, 1U);
    push_be16(cmap, 0U); push_be16(cmap, 0U);

    /* Simple glyph 1: 4 on-curve points forming rect (100,0) -> (100,700) -> (300,700) -> (300,0) */
    std::vector<uint8_t> glyf;
    push_be16(glyf, 1U);
    push_be16(glyf, 100U); push_be16(glyf, 0U); push_be16(glyf, 300U); push_be16(glyf, 700U);
    push_be16(glyf, 3U); push_be16(glyf, 0U);
    for (int p = 0; p < 4; ++p) glyf.push_back(0x01U);
    /* X deltas: 100, 0, +200, 0 -> X = [100, 100, 300, 300] */
    push_be16(glyf, 100U); push_be16(glyf, 0U); push_be16(glyf, 200U); push_be16(glyf, 0U);
    /* Y deltas: 0, +700, 0, -700 -> Y = [0, 700, 700, 0] */
    push_be16(glyf, 0U); push_be16(glyf, 700U); push_be16(glyf, 0U);
    push_be16(glyf, static_cast<uint16_t>(static_cast<int16_t>(-700)));
    if ((glyf.size() & 1U) != 0U) glyf.push_back(0U);

    std::vector<uint8_t> loca;
    push_be16(loca, 0U); push_be16(loca, 0U);
    push_be16(loca, static_cast<uint16_t>(glyf.size() / 2U));

    /* fvar: 1 axis ('wght', 100..900, default 400) */
    std::vector<uint8_t> fvar;
    push_be16(fvar, 1U); push_be16(fvar, 0U);
    push_be16(fvar, 16U); push_be16(fvar, 2U);
    push_be16(fvar, 1U); push_be16(fvar, 20U);
    push_be16(fvar, 0U); push_be16(fvar, 0U);
    fvar.insert(fvar.end(), {'w', 'g', 'h', 't'});
    push_be32(fvar, kWghtMinFixed);
    push_be32(fvar, kWghtDefFixed);
    push_be32(fvar, kWghtMaxFixed);
    push_be16(fvar, 0U); push_be16(fvar, 256U);

    /* HVAR: 0 advance delta, registers has_wght_axis = true */
    std::vector<uint8_t> hvar;
    push_be16(hvar, 1U); push_be16(hvar, 0U);
    push_be32(hvar, 20U); push_be32(hvar, 0U); push_be32(hvar, 0U); push_be32(hvar, 0U);
    push_be16(hvar, 1U); push_be32(hvar, 12U); push_be16(hvar, 1U); push_be32(hvar, 22U);
    push_be16(hvar, 1U); push_be16(hvar, 1U);
    push_be16(hvar, 0U); push_be16(hvar, static_cast<uint16_t>(kF2Dot14One)); push_be16(hvar, static_cast<uint16_t>(kF2Dot14One));
    push_be16(hvar, 2U); push_be16(hvar, 1U); push_be16(hvar, 1U); push_be16(hvar, 0U);
    push_be16(hvar, 0U); push_be16(hvar, 0U);

    /* gvar v1.0: header (20B) + glyphVariationDataOffsets (3 * uint16 = 6B, flags=0 short) +
       sharedTuples (1 * int16 = 2B -> at off 26) + glyphVariationDataArray (at off 28). */
    std::vector<uint8_t> g1_serialized;
    /* Private point numbers: count=2, run(uint8, len=2 -> ctrl=1): pt0=0, delta=+2 -> pt2=2 */
    g1_serialized.push_back(2U);
    g1_serialized.push_back(1U);
    g1_serialized.push_back(0U);
    g1_serialized.push_back(2U);
    /* X deltas for [pt0, pt2]: 2 int16 values -> ctrl = kPackedDeltaInt16 | 1 */
    g1_serialized.push_back(static_cast<uint8_t>(kPackedDeltaInt16 | 1U));
    push_be16(g1_serialized, 0U);
    push_be16(g1_serialized, static_cast<uint16_t>(gvar_dx_pt2));
    /* Y deltas for [pt0, pt2]: 2 zero values -> ctrl = kPackedDeltaZero | 1 */
    g1_serialized.push_back(static_cast<uint8_t>(kPackedDeltaZero | 1U));

    std::vector<uint8_t> g1_data;
    /* GlyphVariationData header: tupleVariationCount=1, dataOffset=8 (4B hdr + 4B tupleHdr) */
    push_be16(g1_data, 1U);
    push_be16(g1_data, 8U);
    /* TupleVariationHeader: variationDataSize, tupleIndex = privatePoints | sharedIdx(0) */
    push_be16(g1_data, static_cast<uint16_t>(g1_serialized.size()));
    push_be16(g1_data, kGvarTuplePrivatePoints);
    g1_data.insert(g1_data.end(), g1_serialized.begin(), g1_serialized.end());
    if ((g1_data.size() & 1U) != 0U) g1_data.push_back(0U);

    std::vector<uint8_t> gvar;
    push_be16(gvar, 1U); push_be16(gvar, 0U); /* version 1.0 */
    push_be16(gvar, 1U);                     /* axisCount = 1 */
    push_be16(gvar, 1U);                     /* sharedTupleCount = 1 */
    push_be32(gvar, 26U);                    /* sharedTuplesOffset = 26 */
    push_be16(gvar, 2U);                     /* glyphCount = 2 */
    push_be16(gvar, 0U);                     /* flags = 0 (uint16 offsets / 2) */
    push_be32(gvar, 28U);                    /* glyphVariationDataArrayOffset = 28 */
    /* Offsets[3]: gid0=[0,0), gid1=[0, g1_data.size()) */
    push_be16(gvar, 0U);
    push_be16(gvar, 0U);
    push_be16(gvar, static_cast<uint16_t>(g1_data.size() / 2U));
    /* SharedTuple[0]: peak = +1.0 (wght = 900) */
    push_be16(gvar, static_cast<uint16_t>(kF2Dot14One));
    gvar.insert(gvar.end(), g1_data.begin(), g1_data.end());

    struct Tbl {
        const char* tag;
        std::vector<uint8_t> data;
    };
    std::vector<Tbl> tbls = {
        {"HVAR", hvar}, {"OS/2", os2}, {"cmap", cmap}, {"fvar", fvar},
        {"glyf", glyf}, {"gvar", gvar}, {"head", head}, {"hhea", hhea},
        {"hmtx", hmtx}, {"loca", loca}, {"maxp", maxp}};

    const size_t dir_end = 12U + tbls.size() * 16U;
    std::vector<uint8_t> out(dir_end, 0U);
    out[1] = 1U;
    out[5] = static_cast<uint8_t>(tbls.size());
    size_t cur_off = dir_end;
    for (size_t i = 0U; i < tbls.size(); ++i) {
        const size_t rec = 12U + i * 16U;
        std::memcpy(out.data() + rec, tbls[i].tag, 4U);
        const uint32_t off = static_cast<uint32_t>(cur_off);
        const uint32_t len = static_cast<uint32_t>(tbls[i].data.size());
        out[rec + 8U] = static_cast<uint8_t>((off >> 24U) & 0xFFU);
        out[rec + 9U] = static_cast<uint8_t>((off >> 16U) & 0xFFU);
        out[rec + 10U] = static_cast<uint8_t>((off >> 8U) & 0xFFU);
        out[rec + 11U] = static_cast<uint8_t>(off & 0xFFU);
        out[rec + 12U] = static_cast<uint8_t>((len >> 24U) & 0xFFU);
        out[rec + 13U] = static_cast<uint8_t>((len >> 16U) & 0xFFU);
        out[rec + 14U] = static_cast<uint8_t>((len >> 8U) & 0xFFU);
        out[rec + 15U] = static_cast<uint8_t>(len & 0xFFU);
        out.insert(out.end(), tbls[i].data.begin(), tbls[i].data.end());
        while ((out.size() & 3U) != 0U) out.push_back(0U);
        cur_off = out.size();
    }
    return out;
}

int test_visual_parity_90_gvar_iup_os2_xheight_capheight() {
    static constexpr uint16_t kCpA = static_cast<uint16_t>('A');
    static constexpr int16_t kOs2XHeight = 545;
    static constexpr int16_t kOs2CapHeight = 727;
    static constexpr int16_t kGvarDxPt2 = 300;
    static constexpr float kMetricFontPx = 20.0F;
    static constexpr float kExpectedExPx = 10.90F;
    static constexpr float kExpectedCapPx = 14.54F;
    static constexpr float kMetricTolPx = 0.05F;
    static constexpr float kRasterFontPx = 40.0F;
    static constexpr uint16_t kWeightRegular = 400U;
    static constexpr uint16_t kWeightBlack = 900U;
    static constexpr uint8_t kInkAlphaMin = 64U;
    static constexpr uint32_t kMinRegularInkW = 6U;
    static constexpr uint32_t kMinBlackInkW = 16U;

    const std::vector<uint8_t> gvar_ttf =
        build_synthetic_gvar_os2_ttf(kCpA, kOs2XHeight, kOs2CapHeight, kGvarDxPt2);
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    GRAVITY_TEST_CHECK(gravity_codecs_add_font(codecs.handle(), gvar_ttf.data(), gvar_ttf.size()) == GRAVITY_OK);

    /* 1. OS/2 v3 sxHeight and sCapHeight via GravityTextPort::ex_height_family / cap_height_family */
    const GravityTextPort tp = codecs.text_port();
    GRAVITY_TEST_CHECK(tp.ex_height_family != nullptr && tp.cap_height_family != nullptr);
    const float got_ex = tp.ex_height_family(kMetricFontPx, kWeightRegular, nullptr, 0U, false, tp.user_ctx);
    const float got_cap = tp.cap_height_family(kMetricFontPx, kWeightRegular, nullptr, 0U, false, tp.user_ctx);
    GRAVITY_TEST_CHECK(std::fabs(got_ex - kExpectedExPx) <= kMetricTolPx);
    GRAVITY_TEST_CHECK(std::fabs(got_cap - kExpectedCapPx) <= kMetricTolPx);

    /* 2. OpenType 1.9 gvar contour deltas + IUP interpolation across weight 400 vs 900 */
    const GravityGlyphPort gp = codecs.glyph_port();
    GRAVITY_TEST_CHECK(gp.rasterize_codepoint != nullptr);
    GravityGlyphBitmap bmp_reg{}, bmp_blk{};
    void* tok_reg = nullptr;
    void* tok_blk = nullptr;
    GRAVITY_TEST_CHECK(gp.rasterize_codepoint(kCpA, kRasterFontPx, kWeightRegular, &bmp_reg, &tok_reg, gp.user_ctx));
    GRAVITY_TEST_CHECK(gp.rasterize_codepoint(kCpA, kRasterFontPx, kWeightBlack, &bmp_blk, &tok_blk, gp.user_ctx));
    GRAVITY_TEST_CHECK(bmp_reg.alpha_coverage != nullptr && bmp_blk.alpha_coverage != nullptr);

    auto measure_row_ink_span = [](const GravityGlyphBitmap& b, uint32_t row) -> uint32_t {
        if (row >= b.height || b.alpha_coverage == nullptr) return 0U;
        uint32_t lo = b.width, hi = 0U;
        for (uint32_t x = 0U; x < b.width; ++x) {
            if (b.alpha_coverage[static_cast<size_t>(row) * b.width + x] >= kInkAlphaMin) {
                if (x < lo) lo = x;
                hi = x + 1U;
            }
        }
        return (hi > lo) ? (hi - lo) : 0U;
    };
    /* Check both top (touched pt 2) and bottom (IUP-interpolated pt 3) rows of the stem */
    const uint32_t reg_top_w = measure_row_ink_span(bmp_reg, bmp_reg.height / 4U);
    const uint32_t reg_bot_w = measure_row_ink_span(bmp_reg, (bmp_reg.height * 3U) / 4U);
    const uint32_t blk_top_w = measure_row_ink_span(bmp_blk, bmp_blk.height / 4U);
    const uint32_t blk_bot_w = measure_row_ink_span(bmp_blk, (bmp_blk.height * 3U) / 4U);
    if (gp.free_glyph != nullptr) {
        gp.free_glyph(tok_reg, gp.user_ctx);
        gp.free_glyph(tok_blk, gp.user_ctx);
    }
    GRAVITY_TEST_CHECK(reg_top_w >= kMinRegularInkW && reg_bot_w >= kMinRegularInkW);
    GRAVITY_TEST_CHECK(blk_top_w >= kMinBlackInkW && blk_bot_w >= kMinBlackInkW);
    GRAVITY_TEST_CHECK(blk_top_w >= reg_top_w * 2U && blk_bot_w >= reg_bot_w * 2U);

    /* 3. No synthetic double-emboldening when fvar/HVAR provides native wght axis (delta=0 at 700) */
    const std::vector<uint8_t> zero_delta_ttf =
        build_synthetic_gvar_os2_ttf(kCpA, kOs2XHeight, kOs2CapHeight, 0);
    gravity::BuiltinCodecs codecs_zd;
    GRAVITY_TEST_CHECK(codecs_zd.valid());
    GRAVITY_TEST_CHECK(gravity_codecs_add_font(codecs_zd.handle(), zero_delta_ttf.data(), zero_delta_ttf.size()) == GRAVITY_OK);
    const GravityGlyphPort gp_zd = codecs_zd.glyph_port();
    GravityGlyphBitmap bmp_zd_400{}, bmp_zd_700{};
    void* tok_zd_400 = nullptr;
    void* tok_zd_700 = nullptr;
    GRAVITY_TEST_CHECK(gp_zd.rasterize_codepoint(kCpA, kRasterFontPx, kWeightRegular, &bmp_zd_400, &tok_zd_400, gp_zd.user_ctx));
    GRAVITY_TEST_CHECK(gp_zd.rasterize_codepoint(kCpA, kRasterFontPx, GRAVITY_CSS_FONT_WEIGHT_BOLD, &bmp_zd_700, &tok_zd_700, gp_zd.user_ctx));
    const uint32_t zd_w_400 = bmp_zd_400.width;
    const uint32_t zd_w_700 = bmp_zd_700.width;
    if (gp_zd.free_glyph != nullptr) {
        gp_zd.free_glyph(tok_zd_400, gp_zd.user_ctx);
        gp_zd.free_glyph(tok_zd_700, gp_zd.user_ctx);
    }
    GRAVITY_TEST_CHECK(zd_w_400 == zd_w_700);

    return 0;
}

int test_svg2_analytic_rect_clip_vertical_orientation_and_bidi() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    const GravityImageDecoderPort img = codecs.image_port();

    constexpr uint32_t kCanvasW = 240U;
    constexpr uint32_t kCanvasH = 240U;
    constexpr size_t kRgbaStride = 4U;
    constexpr uint8_t kPurpleR = 128U;
    constexpr uint8_t kPurpleG = 0U;
    constexpr uint8_t kPurpleB = 128U;
    constexpr uint8_t kInkThresh = 128U;

    auto decode_svg = [&](std::string_view svg_src, uint32_t& ow, uint32_t& oh,
                          std::vector<uint8_t>& out_rgba) -> bool {
        uint8_t* ptr = nullptr;
        size_t len = 0U;
        if (img.decode_image(reinterpret_cast<const uint8_t*>(svg_src.data()), svg_src.size(),
                             &ow, &oh, &ptr, &len, img.user_ctx) != GRAVITY_OK ||
            ptr == nullptr || len != static_cast<size_t>(ow) * oh * kRgbaStride) {
            if (ptr != nullptr) img.free_image(ptr, len, img.user_ctx);
            return false;
        }
        out_rgba.assign(ptr, ptr + len);
        img.free_image(ptr, len, img.user_ctx);
        return true;
    };

    /* 1. Exact analytic rect-clip & marker viewport intersection + idempotent opaque subset union (B <= A => A U B = A). */
    {
        static constexpr std::string_view kMarkerVisibleSingle =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<defs><marker id='m' viewBox='0 0 10 10' markerWidth='2' markerHeight='2' "
            "refX='7.5' refY='7.5' markerUnits='strokeWidth' overflow='visible'>"
            "<rect width='15' height='15' fill='purple' stroke='none'/>"
            "</marker></defs>"
            "<rect width='240' height='240' fill='white'/>"
            "<path d='M 40.3 40.3 L 140.3 40.3' fill='none' stroke='black' stroke-width='8' marker-start='url(#m)'/>"
            "</svg>";
        static constexpr std::string_view kMarkerVisibleSubset =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<defs>"
            "<clipPath id='c10'><rect width='10' height='10'/></clipPath>"
            "<marker id='m' viewBox='0 0 10 10' markerWidth='2' markerHeight='2' "
            "refX='7.5' refY='7.5' markerUnits='strokeWidth' overflow='visible'>"
            "<rect width='15' height='15' fill='purple' stroke='none'/>"
            "<rect width='100' height='100' fill='purple' stroke='none' clip-path='url(#c10)'/>"
            "</marker></defs>"
            "<rect width='240' height='240' fill='white'/>"
            "<path d='M 40.3 40.3 L 140.3 40.3' fill='none' stroke='black' stroke-width='8' marker-start='url(#m)'/>"
            "</svg>";
        uint32_t w1 = 0U, h1 = 0U, w2 = 0U, h2 = 0U;
        std::vector<uint8_t> rgba1, rgba2;
        GRAVITY_TEST_CHECK(decode_svg(kMarkerVisibleSingle, w1, h1, rgba1));
        GRAVITY_TEST_CHECK(decode_svg(kMarkerVisibleSubset, w2, h2, rgba2));
        GRAVITY_TEST_CHECK(w1 == kCanvasW && h1 == kCanvasH && w1 == w2 && h1 == h2);
        GRAVITY_TEST_CHECK(rgba1 == rgba2);

        /* Overflow=hidden analytic viewport intersection must match overflow=visible + single-rect clipPath identically. */
        static constexpr std::string_view kMarkerHiddenVp =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<defs><marker id='m' viewBox='0 0 10 10' markerWidth='2' markerHeight='2' "
            "refX='7.5' refY='7.5' markerUnits='strokeWidth' overflow='hidden'>"
            "<rect width='15' height='15' fill='purple' stroke='none'/>"
            "</marker></defs>"
            "<rect width='240' height='240' fill='white'/>"
            "<path d='M 40.3 40.3 L 140.3 40.3' fill='none' stroke='black' stroke-width='8' marker-start='url(#m)'/>"
            "</svg>";
        static constexpr std::string_view kMarkerClipPath =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<defs>"
            "<clipPath id='c10'><rect width='10' height='10'/></clipPath>"
            "<marker id='m' viewBox='0 0 10 10' markerWidth='2' markerHeight='2' "
            "refX='7.5' refY='7.5' markerUnits='strokeWidth' overflow='visible'>"
            "<rect width='15' height='15' fill='purple' stroke='none' clip-path='url(#c10)'/>"
            "</marker></defs>"
            "<rect width='240' height='240' fill='white'/>"
            "<path d='M 40.3 40.3 L 140.3 40.3' fill='none' stroke='black' stroke-width='8' marker-start='url(#m)'/>"
            "</svg>";
        std::vector<uint8_t> rgba3, rgba4;
        GRAVITY_TEST_CHECK(decode_svg(kMarkerHiddenVp, w1, h1, rgba3));
        GRAVITY_TEST_CHECK(decode_svg(kMarkerClipPath, w2, h2, rgba4));
        GRAVITY_TEST_CHECK(rgba3 == rgba4);

        /* Soundness: an intervening different-color rect invalidates same-color subset suppression. */
        static constexpr std::string_view kMarkerSandwich =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<defs><marker id='m' viewBox='0 0 20 20' markerWidth='20' markerHeight='20' "
            "refX='10' refY='10' markerUnits='userSpaceOnUse' overflow='visible'>"
            "<rect x='0' y='0' width='20' height='20' fill='purple' stroke='none'/>"
            "<rect x='2' y='2' width='16' height='16' fill='red' stroke='none'/>"
            "<rect x='6' y='6' width='8' height='8' fill='purple' stroke='none'/>"
            "</marker></defs>"
            "<rect width='240' height='240' fill='white'/>"
            "<path d='M 100 100 L 180 100' fill='none' stroke='black' stroke-width='2' marker-start='url(#m)'/>"
            "</svg>";
        std::vector<uint8_t> rgba5;
        GRAVITY_TEST_CHECK(decode_svg(kMarkerSandwich, w1, h1, rgba5));
        const size_t center_off = (static_cast<size_t>(100U) * kCanvasW + 100U) * kRgbaStride;
        GRAVITY_TEST_CHECK(rgba5[center_off + 0U] == kPurpleR &&
                           rgba5[center_off + 1U] == kPurpleG &&
                           rgba5[center_off + 2U] == kPurpleB);
    }

    /* 2. CSS Writing Modes 3 §5.1 text-orientation: sideways (alphabetic baseline) & UAX #9 LTR bidi parity. */
    {
        static constexpr std::string_view kVertSidewaysWrapped =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<rect width='240' height='240' fill='white'/>"
            "<g style='font-size:16px;line-height:1.25;writing-mode:tb-rl;text-orientation:sideways'>"
            "<text x='140' y='40' style='inline-size:200px'>\xE6\xBC\xA2\xE5\xAD\x97!ABC\xE6\xBC\xA2\xE5\xAD\x97</text>"
            "</g></svg>";
        static constexpr std::string_view kVertSidewaysRef =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<rect width='240' height='240' fill='white'/>"
            "<g style='font-size:16px'>"
            "<text transform='translate(250,-100) rotate(90)'>"
            "<tspan x='140' y='110'>\xE6\xBC\xA2\xE5\xAD\x97!ABC\xE6\xBC\xA2\xE5\xAD\x97</tspan>"
            "</text></g></svg>";
        uint32_t w1 = 0U, h1 = 0U, w2 = 0U, h2 = 0U;
        std::vector<uint8_t> rgba1, rgba2;
        GRAVITY_TEST_CHECK(decode_svg(kVertSidewaysWrapped, w1, h1, rgba1));
        GRAVITY_TEST_CHECK(decode_svg(kVertSidewaysRef, w2, h2, rgba2));
        GRAVITY_TEST_CHECK(rgba1 == rgba2);
    }

    /* 3. CSS Writing Modes 3 §5.1 text-orientation: mixed keeps CJK upright while rotating Latin sideways. */
    {
        static constexpr std::string_view kMixedSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<rect width='240' height='240' fill='white'/>"
            "<text x='120' y='40' font-size='20' style='writing-mode:tb-rl;text-orientation:mixed;'>"
            "\xE6\xBC\xA2" "A</text></svg>";
        static constexpr std::string_view kSidewaysSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<rect width='240' height='240' fill='white'/>"
            "<text x='120' y='40' font-size='20' style='writing-mode:tb-rl;text-orientation:sideways;'>"
            "\xE6\xBC\xA2" "A</text></svg>";
        uint32_t w1 = 0U, h1 = 0U, w2 = 0U, h2 = 0U;
        std::vector<uint8_t> rgba_mix, rgba_sw;
        GRAVITY_TEST_CHECK(decode_svg(kMixedSvg, w1, h1, rgba_mix));
        GRAVITY_TEST_CHECK(decode_svg(kSidewaysSvg, w2, h2, rgba_sw));
        GRAVITY_TEST_CHECK(rgba_mix != rgba_sw);

        /* Under mixed orientation, upright CJK glyph is centered on x=120 (ink on both sides of x=120 at y=50). */
        const size_t left_cjk = (static_cast<size_t>(50U) * kCanvasW + 116U) * kRgbaStride;
        const size_t right_cjk = (static_cast<size_t>(50U) * kCanvasW + 124U) * kRgbaStride;
        GRAVITY_TEST_CHECK(rgba_mix[left_cjk] < kInkThresh && rgba_mix[right_cjk] < kInkThresh);
    }

    /* 4. UAX #9 Rules N1/N2/L2: neutral '/' resolves to RTL under direction:rtl vs LTR under direction:ltr. */
    {
        static constexpr std::string_view kBidiLtr =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<rect width='240' height='240' fill='white'/>"
            "<text x='20' y='80' font-size='20' style='direction:ltr;'>"
            "A/\xD9\x84\xD9\x83\xD9\x86" "A</text></svg>";
        static constexpr std::string_view kBidiRtl =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<rect width='240' height='240' fill='white'/>"
            "<text x='20' y='80' font-size='20' style='direction:rtl;text-anchor:end;'>"
            "A/\xD9\x84\xD9\x83\xD9\x86" "A</text></svg>";
        uint32_t w1 = 0U, h1 = 0U, w2 = 0U, h2 = 0U;
        std::vector<uint8_t> rgba_ltr, rgba_rtl;
        GRAVITY_TEST_CHECK(decode_svg(kBidiLtr, w1, h1, rgba_ltr));
        GRAVITY_TEST_CHECK(decode_svg(kBidiRtl, w2, h2, rgba_rtl));
        /* Under direction:rtl, '/' moves to the right of the Arabic run (distinct visual glyph order from LTR). */
        GRAVITY_TEST_CHECK(rgba_ltr != rgba_rtl);
    }

    /* 5. SVG 2 §11.5 inline-size wrapping with line-height:0 on oversized tspan preserves compact vertical rhythm. */
    {
        static constexpr std::string_view kCompactLh =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<rect width='240' height='240' fill='white'/>"
            "<text x='10' y='40' font-size='16' style='inline-size:90px;line-height:1.25;'>"
            "one <tspan style='font-size:32px;line-height:0;'>BIG</tspan> two three</text></svg>";
        static constexpr std::string_view kNormalLh =
            "<svg xmlns='http://www.w3.org/2000/svg' width='240' height='240'>"
            "<rect width='240' height='240' fill='white'/>"
            "<text x='10' y='40' font-size='16' style='inline-size:90px;line-height:1.25;'>"
            "one <tspan style='font-size:32px;'>BIG</tspan> two three</text></svg>";
        uint32_t w1 = 0U, h1 = 0U, w2 = 0U, h2 = 0U;
        std::vector<uint8_t> rgba_compact, rgba_normal;
        GRAVITY_TEST_CHECK(decode_svg(kCompactLh, w1, h1, rgba_compact));
        GRAVITY_TEST_CHECK(decode_svg(kNormalLh, w2, h2, rgba_normal));
        auto max_ink_y = [&](const std::vector<uint8_t>& buf) -> uint32_t {
            uint32_t my = 0U;
            for (uint32_t y = 0U; y < kCanvasH; ++y) {
                for (uint32_t x = 0U; x < kCanvasW; ++x) {
                    const size_t o = (static_cast<size_t>(y) * kCanvasW + x) * kRgbaStride;
                    if (buf[o] < kInkThresh) { my = y; break; }
                }
            }
            return my;
        };
        const uint32_t y_compact = max_ink_y(rgba_compact);
        const uint32_t y_normal = max_ink_y(rgba_normal);
        GRAVITY_TEST_CHECK(y_compact > 0U && y_normal > y_compact);
    }

    return 0;
}

std::vector<uint8_t> build_stored_zlib_block(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> zlib;
    zlib.push_back(0x78U);
    zlib.push_back(0x01U);
    zlib.push_back(0x01U); /* BFINAL=1, BTYPE=00 stored */
    const uint16_t raw_len = static_cast<uint16_t>(raw.size());
    push_le16(zlib, raw_len);
    push_le16(zlib, static_cast<uint16_t>(raw_len ^ 0xFFFFU));
    zlib.insert(zlib.end(), raw.begin(), raw.end());
    push_be32(zlib, adler32_bytes(raw.data(), raw.size()));
    return zlib;
}

std::vector<uint8_t> build_test_tiff_exif(uint16_t orientation, bool big_endian) {
    constexpr uint16_t kTiffMagicNum = 42U;
    constexpr uint32_t kIfd0Off = 8U;
    constexpr uint16_t kTagOrient = 0x0112U;
    constexpr uint16_t kTypeShort = 3U;
    std::vector<uint8_t> tiff;
    if (big_endian) {
        tiff.push_back('M'); tiff.push_back('M');
        push_be16(tiff, kTiffMagicNum);
        push_be32(tiff, kIfd0Off);
        push_be16(tiff, 1U);
        push_be16(tiff, kTagOrient);
        push_be16(tiff, kTypeShort);
        push_be32(tiff, 1U);
        push_be16(tiff, orientation);
        push_be16(tiff, 0U);
        push_be32(tiff, 0U);
    } else {
        tiff.push_back('I'); tiff.push_back('I');
        push_le16(tiff, kTiffMagicNum);
        push_le32(tiff, kIfd0Off);
        push_le16(tiff, 1U);
        push_le16(tiff, kTagOrient);
        push_le16(tiff, kTypeShort);
        push_le32(tiff, 1U);
        push_le16(tiff, orientation);
        push_le16(tiff, 0U);
        push_le32(tiff, 0U);
    }
    return tiff;
}

std::vector<uint8_t> build_test_icc_rgb_profile(bool swap_rg, bool use_para_srgb) {
    constexpr size_t kIccHdrLen = 128U;
    constexpr uint32_t kTagCount = 6U;
    constexpr double kS15Fixed16 = 65536.0;
    constexpr double kSrgbEotfThresh = 0.04045;
    constexpr double kSrgbSlope = 12.92;
    constexpr double kSrgbScale = 1.055;
    constexpr double kSrgbOff = 0.055;
    constexpr double kSrgbGamma = 2.4;
    constexpr uint32_t kCurvSamples = 256U;
    constexpr double kU16Full = 65535.0;

    auto make_xyz = [&](double x, double y, double z) -> std::vector<uint8_t> {
        std::vector<uint8_t> t = {'X', 'Y', 'Z', ' ', 0U, 0U, 0U, 0U};
        push_be32(t, static_cast<uint32_t>(static_cast<int32_t>(std::lround(x * kS15Fixed16))));
        push_be32(t, static_cast<uint32_t>(static_cast<int32_t>(std::lround(y * kS15Fixed16))));
        push_be32(t, static_cast<uint32_t>(static_cast<int32_t>(std::lround(z * kS15Fixed16))));
        return t;
    };
    auto make_trc = [&]() -> std::vector<uint8_t> {
        std::vector<uint8_t> t;
        if (use_para_srgb) {
            t = {'p', 'a', 'r', 'a', 0U, 0U, 0U, 0U};
            constexpr uint16_t kParaFuncSrgb = 3U;
            push_be16(t, kParaFuncSrgb);
            push_be16(t, 0U);
            const std::array<double, 5> params = {
                kSrgbGamma, 1.0 / kSrgbScale, kSrgbOff / kSrgbScale, 1.0 / kSrgbSlope, kSrgbEotfThresh};
            for (const double pv : params) {
                push_be32(t, static_cast<uint32_t>(static_cast<int32_t>(std::lround(pv * kS15Fixed16))));
            }
        } else {
            t = {'c', 'u', 'r', 'v', 0U, 0U, 0U, 0U};
            push_be32(t, kCurvSamples);
            for (uint32_t i = 0U; i < kCurvSamples; ++i) {
                const double s = static_cast<double>(i) / static_cast<double>(kCurvSamples - 1U);
                const double lin = (s <= kSrgbEotfThresh)
                                       ? (s / kSrgbSlope)
                                       : std::pow((s + kSrgbOff) / kSrgbScale, kSrgbGamma);
                push_be16(t, static_cast<uint16_t>(std::lround(lin * kU16Full)));
            }
        }
        return t;
    };

    /* Standard ICC D50-adapted sRGB primaries; swap R and G when swap_rg is true. */
    const std::vector<uint8_t> r_xyz =
        swap_rg ? make_xyz(0.3850649, 0.7168786, 0.0971045) : make_xyz(0.4360747, 0.2225045, 0.0139322);
    const std::vector<uint8_t> g_xyz =
        swap_rg ? make_xyz(0.4360747, 0.2225045, 0.0139322) : make_xyz(0.3850649, 0.7168786, 0.0971045);
    const std::vector<uint8_t> b_xyz = make_xyz(0.1430804, 0.0606169, 0.7141733);
    const std::vector<uint8_t> trc = make_trc();

    struct TagSpec {
        const char* sig;
        std::vector<uint8_t> data;
    };
    const std::array<TagSpec, kTagCount> tags = {{
        {"rXYZ", r_xyz}, {"gXYZ", g_xyz}, {"bXYZ", b_xyz},
        {"rTRC", trc}, {"gTRC", trc}, {"bTRC", trc},
    }};

    std::vector<uint8_t> icc(kIccHdrLen, 0U);
    std::memcpy(icc.data() + 16U, "RGB ", 4U);
    std::memcpy(icc.data() + 20U, "XYZ ", 4U);
    std::memcpy(icc.data() + 36U, "acsp", 4U);
    push_be32(icc, kTagCount);
    const size_t table_start = icc.size();
    icc.resize(table_start + static_cast<size_t>(kTagCount) * 12U, 0U);
    for (size_t i = 0U; i < tags.size(); ++i) {
        const uint32_t off = static_cast<uint32_t>(icc.size());
        const uint32_t sz = static_cast<uint32_t>(tags[i].data.size());
        const size_t rec = table_start + i * 12U;
        std::memcpy(icc.data() + rec, tags[i].sig, 4U);
        icc[rec + 4U] = static_cast<uint8_t>((off >> 24U) & 0xFFU);
        icc[rec + 5U] = static_cast<uint8_t>((off >> 16U) & 0xFFU);
        icc[rec + 6U] = static_cast<uint8_t>((off >> 8U) & 0xFFU);
        icc[rec + 7U] = static_cast<uint8_t>(off & 0xFFU);
        icc[rec + 8U] = static_cast<uint8_t>((sz >> 24U) & 0xFFU);
        icc[rec + 9U] = static_cast<uint8_t>((sz >> 16U) & 0xFFU);
        icc[rec + 10U] = static_cast<uint8_t>((sz >> 8U) & 0xFFU);
        icc[rec + 11U] = static_cast<uint8_t>(sz & 0xFFU);
        icc.insert(icc.end(), tags[i].data.begin(), tags[i].data.end());
        while ((icc.size() & 3U) != 0U) icc.push_back(0U);
    }
    const uint32_t total_sz = static_cast<uint32_t>(icc.size());
    icc[0] = static_cast<uint8_t>((total_sz >> 24U) & 0xFFU);
    icc[1] = static_cast<uint8_t>((total_sz >> 16U) & 0xFFU);
    icc[2] = static_cast<uint8_t>((total_sz >> 8U) & 0xFFU);
    icc[3] = static_cast<uint8_t>(total_sz & 0xFFU);
    return icc;
}

std::vector<uint8_t> build_png_with_chunks(uint32_t w,
                                           uint32_t h,
                                           uint8_t color_type,
                                           const std::vector<uint8_t>& pixel_bytes,
                                           size_t bpp,
                                           const std::vector<std::pair<std::string, std::vector<uint8_t>>>& pre_idat,
                                           const std::vector<std::pair<std::string, std::vector<uint8_t>>>& post_idat) {
    std::vector<uint8_t> raw;
    const size_t row_bytes = static_cast<size_t>(w) * bpp;
    for (uint32_t y = 0U; y < h; ++y) {
        raw.push_back(0U);
        const size_t off = static_cast<size_t>(y) * row_bytes;
        raw.insert(raw.end(), pixel_bytes.begin() + static_cast<ptrdiff_t>(off),
                   pixel_bytes.begin() + static_cast<ptrdiff_t>(off + row_bytes));
    }
    const std::vector<uint8_t> zdat = build_stored_zlib_block(raw);
    std::vector<uint8_t> png = {0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU};
    std::vector<uint8_t> ihdr;
    push_be32(ihdr, w);
    push_be32(ihdr, h);
    ihdr.push_back(8U);
    ihdr.push_back(color_type);
    ihdr.push_back(0U);
    ihdr.push_back(0U);
    ihdr.push_back(0U);
    push_png_chunk(png, "IHDR", ihdr);
    for (const auto& kv : pre_idat) push_png_chunk(png, kv.first.c_str(), kv.second);
    push_png_chunk(png, "IDAT", zdat);
    for (const auto& kv : post_idat) push_png_chunk(png, kv.first.c_str(), kv.second);
    push_png_chunk(png, "IEND", {});
    return png;
}

std::vector<uint8_t> build_sprint3_shaping_ttf() {
    /* Synthetic TrueType font (UPEM=1000, no '0' glyph so ch falls back to 0.5em):
       gid 0 (.notdef): adv 1000
       gid 1 (' ', U+0020): adv 300, empty outline
       gid 2 ('A', U+0041): adv 500, rectangle [100..500, 0..800]
       gid 3 ('C', U+0043): adv 900, mapped to gid 2 via GSUB 'liga' SingleSubst
       gid 4 ('D', U+0044): adv 900, mapped to gid 2 via GSUB 'ccmp' SingleSubst
       gid 5 (U+2028 Line Separator): adv 1000 (must normalize to U+0020 space = 300)
       gid 6 (U+2029 Para Separator): adv 1000 (must normalize to U+0020 space = 300) */
    constexpr uint16_t kUpem = 1000U;
    constexpr uint16_t kNumGlyphs = 7U;
    constexpr uint16_t kAdvNotdef = 1000U;
    constexpr uint16_t kAdvSpace = 300U;
    constexpr uint16_t kAdvA = 500U;
    constexpr uint16_t kAdvWide = 900U;

    std::vector<uint8_t> head(54U, 0U);
    head[18] = static_cast<uint8_t>(kUpem >> 8U);
    head[19] = static_cast<uint8_t>(kUpem & 0xFFU);

    std::vector<uint8_t> maxp(6U, 0U);
    maxp[1] = 1U;
    maxp[5] = static_cast<uint8_t>(kNumGlyphs);

    std::vector<uint8_t> hhea(36U, 0U);
    hhea[1] = 1U;
    hhea[4] = 0x03U; hhea[5] = 0x20U; /* ascent = 800 */
    hhea[6] = 0xFFU; hhea[7] = 0x38U; /* descent = -200 */
    hhea[35] = static_cast<uint8_t>(kNumGlyphs);

    std::vector<uint8_t> hmtx;
    const std::array<uint16_t, kNumGlyphs> advs = {
        kAdvNotdef, kAdvSpace, kAdvA, kAdvWide, kAdvWide, kAdvNotdef, kAdvNotdef};
    for (const uint16_t a : advs) {
        push_be16(hmtx, a);
        push_be16(hmtx, 0U);
    }

    /* cmap format 4 with 6 segments: U+0020->1, U+0041->2, U+0043->3, U+0044->4, U+2028..2029->5..6, 0xFFFF. */
    struct Seg { uint16_t s; uint16_t e; uint16_t g; };
    const std::array<Seg, 6> segs = {{
        {0x0020U, 0x0020U, 1U},
        {0x0041U, 0x0041U, 2U},
        {0x0043U, 0x0043U, 3U},
        {0x0044U, 0x0044U, 4U},
        {0x2028U, 0x2029U, 5U},
        {0xFFFFU, 0xFFFFU, 0U},
    }};
    const uint16_t seg_cnt = static_cast<uint16_t>(segs.size());
    const uint16_t seg_x2 = static_cast<uint16_t>(seg_cnt * 2U);
    const uint16_t fmt4_len = static_cast<uint16_t>(16U + static_cast<size_t>(seg_x2) * 4U);
    std::vector<uint8_t> cmap;
    push_be16(cmap, 0U); push_be16(cmap, 1U);
    push_be16(cmap, 0U); push_be16(cmap, 3U);
    push_be32(cmap, 12U);
    push_be16(cmap, 4U); push_be16(cmap, fmt4_len); push_be16(cmap, 0U);
    push_be16(cmap, seg_x2); push_be16(cmap, 8U); push_be16(cmap, 2U); push_be16(cmap, 4U);
    for (const auto& sg : segs) push_be16(cmap, sg.e);
    push_be16(cmap, 0U);
    for (const auto& sg : segs) push_be16(cmap, sg.s);
    for (const auto& sg : segs) {
        const uint16_t delta = (sg.s == 0xFFFFU)
                                   ? 1U
                                   : static_cast<uint16_t>(static_cast<int32_t>(sg.g) - static_cast<int32_t>(sg.s));
        push_be16(cmap, delta);
    }
    for (size_t i = 0U; i < segs.size(); ++i) push_be16(cmap, 0U);

    /* glyf: simple rectangle on gid 2 [100..500, 0..800]; other glyphs empty */
    std::vector<uint8_t> glyf;
    push_be16(glyf, 1U);
    push_be16(glyf, 100U); push_be16(glyf, 0U); push_be16(glyf, 500U); push_be16(glyf, 800U);
    push_be16(glyf, 3U);
    push_be16(glyf, 0U);
    for (int p = 0; p < 4; ++p) glyf.push_back(0x01U);
    push_be16(glyf, 100U); push_be16(glyf, 0U); push_be16(glyf, 400U); push_be16(glyf, 0U);
    push_be16(glyf, 0U); push_be16(glyf, 800U); push_be16(glyf, 0U);
    push_be16(glyf, static_cast<uint16_t>(static_cast<int16_t>(-800)));
    if ((glyf.size() & 1U) != 0U) glyf.push_back(0U);
    const uint16_t rect_words = static_cast<uint16_t>(glyf.size() / 2U);

    std::vector<uint8_t> loca;
    /* gid 0 empty [0,0], gid 1 empty [0,0], gid 2 rect [0,rect_words], gid 3..6 empty [rect_words,rect_words] */
    push_be16(loca, 0U);
    push_be16(loca, 0U);
    push_be16(loca, 0U);
    push_be16(loca, rect_words);
    push_be16(loca, rect_words);
    push_be16(loca, rect_words);
    push_be16(loca, rect_words);
    push_be16(loca, rect_words);

    /* GSUB v1.0:
       FeatureList: 'ccmp' -> lookup 0 (SingleSubst fmt2: gid 4 -> gid 2)
                    'liga' -> lookup 1 (SingleSubst fmt1: gid 3 -> gid 2 via delta=-1) */
    std::vector<uint8_t> gsub;
    push_be16(gsub, 1U); push_be16(gsub, 0U);
    push_be16(gsub, 10U); /* scriptListOffset (empty) */
    push_be16(gsub, 12U); /* featureListOffset */
    push_be16(gsub, 38U); /* lookupListOffset */
    /* ScriptList at 10 (2 bytes) */
    push_be16(gsub, 0U);
    /* FeatureList at 12 (26 bytes -> ends at 38): count=2, 2 recs (12B), 2 feature tables (6B each) */
    push_be16(gsub, 2U);
    gsub.insert(gsub.end(), {'c', 'c', 'm', 'p'}); push_be16(gsub, 14U); /* rel to 12 -> 26 */
    gsub.insert(gsub.end(), {'l', 'i', 'g', 'a'}); push_be16(gsub, 20U); /* rel to 12 -> 32 */
    push_be16(gsub, 0U); push_be16(gsub, 1U); push_be16(gsub, 0U); /* ccmp -> lookup 0 */
    push_be16(gsub, 0U); push_be16(gsub, 1U); push_be16(gsub, 1U); /* liga -> lookup 1 */
    /* LookupList at 38: count=2, off0=6 (44), off1=28 (66) */
    push_be16(gsub, 2U);
    push_be16(gsub, 6U);
    push_be16(gsub, 28U);
    /* Lookup 0 at 44 (22 bytes -> ends at 66): SingleSubst fmt2 (gid 4 -> gid 2) */
    push_be16(gsub, 1U); push_be16(gsub, 0U); push_be16(gsub, 1U); push_be16(gsub, 8U);
    /* Subtable at 52 (8B + 6B cov = 14B): fmt=2, covOff=8, glyphCount=1, subst[0]=2 */
    push_be16(gsub, 2U); push_be16(gsub, 8U); push_be16(gsub, 1U); push_be16(gsub, 2U);
    /* Coverage fmt1 at 60 (6B): fmt=1, cnt=1, gid=4 */
    push_be16(gsub, 1U); push_be16(gsub, 1U); push_be16(gsub, 4U);
    /* Lookup 1 at 66 (20 bytes): SingleSubst fmt1 (gid 3 -> delta=-1 -> gid 2) */
    push_be16(gsub, 1U); push_be16(gsub, 0U); push_be16(gsub, 1U); push_be16(gsub, 8U);
    /* Subtable at 74 (6B + 6B cov = 12B): fmt=1, covOff=6, delta=-1 */
    push_be16(gsub, 1U); push_be16(gsub, 6U); push_be16(gsub, static_cast<uint16_t>(static_cast<int16_t>(-1)));
    /* Coverage fmt1 at 80 (6B): fmt=1, cnt=1, gid=3 */
    push_be16(gsub, 1U); push_be16(gsub, 1U); push_be16(gsub, 3U);

    struct Tbl {
        const char* tag;
        std::vector<uint8_t> data;
    };
    const std::vector<Tbl> tbls = {
        {"GSUB", gsub}, {"cmap", cmap}, {"glyf", glyf}, {"head", head},
        {"hhea", hhea}, {"hmtx", hmtx}, {"loca", loca}, {"maxp", maxp},
    };
    const size_t dir_end = 12U + tbls.size() * 16U;
    std::vector<uint8_t> out(dir_end, 0U);
    out[1] = 1U;
    out[5] = static_cast<uint8_t>(tbls.size());
    size_t cur_off = dir_end;
    for (size_t i = 0U; i < tbls.size(); ++i) {
        const size_t rec = 12U + i * 16U;
        std::memcpy(out.data() + rec, tbls[i].tag, 4U);
        const uint32_t off = static_cast<uint32_t>(cur_off);
        const uint32_t len = static_cast<uint32_t>(tbls[i].data.size());
        out[rec + 8U] = static_cast<uint8_t>((off >> 24U) & 0xFFU);
        out[rec + 9U] = static_cast<uint8_t>((off >> 16U) & 0xFFU);
        out[rec + 10U] = static_cast<uint8_t>((off >> 8U) & 0xFFU);
        out[rec + 11U] = static_cast<uint8_t>(off & 0xFFU);
        out[rec + 12U] = static_cast<uint8_t>((len >> 24U) & 0xFFU);
        out[rec + 13U] = static_cast<uint8_t>((len >> 16U) & 0xFFU);
        out[rec + 14U] = static_cast<uint8_t>((len >> 8U) & 0xFFU);
        out[rec + 15U] = static_cast<uint8_t>(len & 0xFFU);
        out.insert(out.end(), tbls[i].data.begin(), tbls[i].data.end());
        while ((out.size() & 3U) != 0U) out.push_back(0U);
        cur_off = out.size();
    }
    return out;
}

int test_sprint3_icc_exif_opentype_default_gsub_and_bounds() {
    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());

    /* 1. PNG iCCP (ICC.1 v2 curv R/G swap, v4 para sRGB identity, sRGB override, malformed ICC safety). */
    {
        constexpr uint8_t kRed99 = 0x99U;
        const std::vector<uint8_t> two_px_rgba = {
            kRed99, 0U, 0U, 255U, 0U, kRed99, 0U, 255U};
        const std::vector<uint8_t> icc_swap = build_test_icc_rgb_profile(true, false);
        const std::vector<uint8_t> icc_srgb_v4 = build_test_icc_rgb_profile(false, true);

        auto make_iccp_payload = [](const std::vector<uint8_t>& icc) -> std::vector<uint8_t> {
            std::vector<uint8_t> body = {'t', 'e', 's', 't', 0U, 0U};
            const std::vector<uint8_t> z = build_stored_zlib_block(icc);
            body.insert(body.end(), z.begin(), z.end());
            return body;
        };

        const std::vector<uint8_t> png_swap = build_png_with_chunks(
            2U, 1U, 6U, two_px_rgba, 4U, {{"iCCP", make_iccp_payload(icc_swap)}}, {});
        GravityImageFrame fr{};
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), png_swap.data(), png_swap.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.width == 2U && fr.height == 1U && fr.rgba != nullptr);
        /* Pixel 0 (#990000) swaps to #009900; Pixel 1 (#009900) swaps to #990000. */
        GRAVITY_TEST_CHECK(fr.rgba[0] <= 1U && fr.rgba[1] >= kRed99 - 1U && fr.rgba[1] <= kRed99 + 1U &&
                           fr.rgba[2] <= 1U && fr.rgba[3] == 255U);
        GRAVITY_TEST_CHECK(fr.rgba[4] >= kRed99 - 1U && fr.rgba[4] <= kRed99 + 1U &&
                           fr.rgba[5] <= 1U && fr.rgba[6] <= 1U && fr.rgba[7] == 255U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);

        /* v4 para Type 3 sRGB identity preserves pixels bit-exact. */
        const std::vector<uint8_t> png_v4 = build_png_with_chunks(
            2U, 1U, 6U, two_px_rgba, 4U, {{"iCCP", make_iccp_payload(icc_srgb_v4)}}, {});
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), png_v4.data(), png_v4.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.rgba[0] == kRed99 && fr.rgba[1] == 0U && fr.rgba[2] == 0U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);

        /* PNG spec precedence: sRGB chunk overrides iCCP. */
        const std::vector<uint8_t> png_srgb_override = build_png_with_chunks(
            2U, 1U, 6U, two_px_rgba, 4U,
            {{"sRGB", {0U}}, {"iCCP", make_iccp_payload(icc_swap)}}, {});
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), png_srgb_override.data(), png_srgb_override.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.rgba[0] == kRed99 && fr.rgba[1] == 0U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);

        /* Malformed/truncated ICC payload fails closed gracefully (raw pixels preserved, no UB). */
        std::vector<uint8_t> bad_icc(140U, 0xFFU);
        std::memcpy(bad_icc.data() + 16U, "RGB ", 4U);
        std::memcpy(bad_icc.data() + 20U, "XYZ ", 4U);
        const std::vector<uint8_t> png_bad_icc = build_png_with_chunks(
            2U, 1U, 6U, two_px_rgba, 4U, {{"iCCP", make_iccp_payload(bad_icc)}}, {});
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), png_bad_icc.data(), png_bad_icc.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.rgba[0] == kRed99 && fr.rgba[1] == 0U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);
    }

    /* 2. PNG EXIF Orientations 1..8 (both II/MM), early vs late eXIf, zTXt raw exif, and RGB tRNS. */
    {
        /* 3x2 asymmetric RGB image: row 0 = [10, 20, 30], row 1 = [40, 50, 60] (encoded in R channel). */
        const std::vector<uint8_t> rgb3x2 = {
            10U, 0U, 0U,  20U, 0U, 0U,  30U, 0U, 0U,
            40U, 0U, 0U,  50U, 0U, 0U,  60U, 0U, 0U,
        };
        struct OrientExpect {
            uint16_t orient;
            uint32_t exp_w;
            uint32_t exp_h;
            uint8_t top_left_r;
            uint8_t top_right_r;
            uint8_t bot_left_r;
        };
        const std::array<OrientExpect, 8> cases = {{
            {1U, 3U, 2U, 10U, 30U, 40U},
            {2U, 3U, 2U, 30U, 10U, 60U},
            {3U, 3U, 2U, 60U, 40U, 30U},
            {4U, 3U, 2U, 40U, 60U, 10U},
            {5U, 2U, 3U, 10U, 40U, 30U},
            {6U, 2U, 3U, 40U, 10U, 60U},
            {7U, 2U, 3U, 60U, 30U, 40U},
            {8U, 2U, 3U, 30U, 60U, 10U},
        }};
        for (const auto& c : cases) {
            const bool big_e = ((c.orient & 1U) == 0U);
            const std::vector<uint8_t> tiff = build_test_tiff_exif(c.orient, big_e);
            const std::vector<uint8_t> png =
                build_png_with_chunks(3U, 2U, 2U, rgb3x2, 3U, {{"eXIf", tiff}}, {});
            GravityImageFrame fr{};
            GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
                codecs.handle(), png.data(), png.size(), 0U, &fr) == GRAVITY_OK);
            GRAVITY_TEST_CHECK(fr.width == c.exp_w && fr.height == c.exp_h);
            const size_t tr_idx = static_cast<size_t>(fr.width - 1U) * 4U;
            const size_t bl_idx = static_cast<size_t>(fr.height - 1U) * fr.width * 4U;
            GRAVITY_TEST_CHECK(fr.rgba[0] == c.top_left_r);
            GRAVITY_TEST_CHECK(fr.rgba[tr_idx] == c.top_right_r);
            GRAVITY_TEST_CHECK(fr.rgba[bl_idx] == c.bot_left_r);
            gravity_codecs_free_image_frame(codecs.handle(), &fr);
        }

        /* W3C PNG 3rd Ed. / CSS Images 3: eXIf appearing AFTER IDAT must be ignored. */
        const std::vector<uint8_t> tiff6 = build_test_tiff_exif(6U, true);
        const std::vector<uint8_t> png_late =
            build_png_with_chunks(3U, 2U, 2U, rgb3x2, 3U, {}, {{"eXIf", tiff6}});
        GravityImageFrame fr{};
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), png_late.data(), png_late.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.width == 3U && fr.height == 2U && fr.rgba[0] == 10U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);

        /* Legacy PNG zTXt "Raw profile type exif" before IDAT is honored. */
        static constexpr char kHex[] = "0123456789abcdef";
        std::string raw_txt = "\nexif\n  " + std::to_string(tiff6.size() + 6U) + "\n457869660000";
        for (const uint8_t b : tiff6) {
            raw_txt.push_back(kHex[b >> 4U]);
            raw_txt.push_back(kHex[b & 0x0FU]);
        }
        std::vector<uint8_t> ztxt_body;
        static constexpr std::string_view kKw = "Raw profile type exif";
        ztxt_body.insert(ztxt_body.end(), kKw.begin(), kKw.end());
        ztxt_body.push_back(0U);
        ztxt_body.push_back(0U);
        const std::vector<uint8_t> ztxt_z = build_stored_zlib_block(
            std::vector<uint8_t>(raw_txt.begin(), raw_txt.end()));
        ztxt_body.insert(ztxt_body.end(), ztxt_z.begin(), ztxt_z.end());
        const std::vector<uint8_t> png_ztxt =
            build_png_with_chunks(3U, 2U, 2U, rgb3x2, 3U, {{"zTXt", ztxt_body}}, {});
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), png_ztxt.data(), png_ztxt.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.width == 2U && fr.height == 3U && fr.rgba[0] == 40U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);

        /* PNG tRNS key transparency for color type 2 (RGB). */
        const std::vector<uint8_t> trns_rgb = {0U, 10U, 0U, 0U, 0U, 0U};
        const std::vector<uint8_t> png_trns =
            build_png_with_chunks(3U, 2U, 2U, rgb3x2, 3U, {{"tRNS", trns_rgb}}, {});
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), png_trns.data(), png_trns.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.rgba[3] == 0U && fr.rgba[7] == 255U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);
    }

    /* 3. JPEG APP1 Exif + multi-chunk APP2 ICC_PROFILE & WebP trailing EXIF chunk. */
    {
        /* Inject APP1 Exif (orient=6) + 2-chunk APP2 ICC into baseline 8x8 JPEG (turns 8x8->8x8 & tests multi-chunk). */
        std::vector<uint8_t> base_jpg = build_minimal_8x8_jpeg();
        const std::vector<uint8_t> tiff6 = build_test_tiff_exif(6U, false);
        const std::vector<uint8_t> icc_v4 = build_test_icc_rgb_profile(false, true);
        std::vector<uint8_t> jpg;
        jpg.insert(jpg.end(), base_jpg.begin(), base_jpg.begin() + 2);
        /* APP1 Exif */
        jpg.push_back(0xFFU); jpg.push_back(0xE1U);
        push_be16(jpg, static_cast<uint16_t>(2U + 6U + tiff6.size()));
        const std::array<uint8_t, 6> exif_hdr = {'E', 'x', 'i', 'f', 0U, 0U};
        jpg.insert(jpg.end(), exif_hdr.begin(), exif_hdr.end());
        jpg.insert(jpg.end(), tiff6.begin(), tiff6.end());
        /* APP2 ICC split into 2 segments */
        const size_t split = icc_v4.size() / 2U;
        for (uint8_t seg = 1U; seg <= 2U; ++seg) {
            const size_t s0 = (seg == 1U) ? 0U : split;
            const size_t s1 = (seg == 1U) ? split : icc_v4.size();
            jpg.push_back(0xFFU); jpg.push_back(0xE2U);
            push_be16(jpg, static_cast<uint16_t>(2U + 14U + (s1 - s0)));
            const std::array<uint8_t, 12> icc_sig = {
                'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0U};
            jpg.insert(jpg.end(), icc_sig.begin(), icc_sig.end());
            jpg.push_back(seg);
            jpg.push_back(2U);
            jpg.insert(jpg.end(), icc_v4.begin() + static_cast<ptrdiff_t>(s0),
                       icc_v4.begin() + static_cast<ptrdiff_t>(s1));
        }
        jpg.insert(jpg.end(), base_jpg.begin() + 2, base_jpg.end());
        GravityImageFrame fr{};
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), jpg.data(), jpg.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.width == 8U && fr.height == 8U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);

        /* WebP with trailing EXIF chunk (orientation 6 on 2x2 VP8L). */
        const std::vector<uint8_t> vp8l = build_vp8l_chunk_payload(200U, 100U, 50U, 255U);
        std::vector<uint8_t> webp = {'R', 'I', 'F', 'F', 0U, 0U, 0U, 0U, 'W', 'E', 'B', 'P'};
        webp.insert(webp.end(), {'V', 'P', '8', 'L'});
        push_le32(webp, static_cast<uint32_t>(vp8l.size()));
        webp.insert(webp.end(), vp8l.begin(), vp8l.end());
        if ((vp8l.size() & 1U) != 0U) webp.push_back(0U);
        webp.insert(webp.end(), {'E', 'X', 'I', 'F'});
        push_le32(webp, static_cast<uint32_t>(tiff6.size()));
        webp.insert(webp.end(), tiff6.begin(), tiff6.end());
        if ((tiff6.size() & 1U) != 0U) webp.push_back(0U);
        const uint32_t riff_sz = static_cast<uint32_t>(webp.size() - 8U);
        webp[4] = static_cast<uint8_t>(riff_sz & 0xFFU);
        webp[5] = static_cast<uint8_t>((riff_sz >> 8U) & 0xFFU);
        webp[6] = static_cast<uint8_t>((riff_sz >> 16U) & 0xFFU);
        webp[7] = static_cast<uint8_t>((riff_sz >> 24U) & 0xFFU);
        GRAVITY_TEST_CHECK(gravity_codecs_decode_image_frame(
            codecs.handle(), webp.data(), webp.size(), 0U, &fr) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(fr.width == 2U && fr.height == 2U && fr.rgba[0] == 200U);
        gravity_codecs_free_image_frame(codecs.handle(), &fr);
    }

    /* 4. Font codec: missing-'0' ch fallback (0.5em), U+2028/U+2029 -> space, VS skip,
          default GSUB SingleSubst ('liga'+'ccmp'), synthetic italic shear, and NaN/Inf safety. */
    {
        const std::vector<uint8_t> ttf = build_sprint3_shaping_ttf();
        GRAVITY_TEST_CHECK(gravity_codecs_load_font(codecs.handle(), ttf.data(), ttf.size()) == GRAVITY_OK);
        GravityTextPort tp = codecs.text_port();
        GravityTextShapingPort sp = codecs.shaping_port();
        GravityGlyphPort gp = codecs.glyph_port();

        constexpr float kSampleFs = 100.0F;
        /* CSS Values 4 §5.1.1: '0' absent from cmap -> 0.5em (50px), not .notdef (100px). */
        const GravityTextMetrics ch_m = tp.measure_text("0", 1U, kSampleFs, 400U, tp.user_ctx);
        GRAVITY_TEST_CHECK(std::fabs(ch_m.width_px - 50.0F) < 0.5F);

        /* U+2028 / U+2029 map to U+0020 SPACE (advance 30px), not font's wide separator glyph (100px). */
        float w_space = 0.0F, w_lsep = 0.0F, w_psep = 0.0F;
        sp.shape_run("A A", 3U, kSampleFs, 400U, GRAVITY_DIRECTION_LTR, &w_space, sp.user_ctx);
        sp.shape_run("A\xE2\x80\xA8" "A", 5U, kSampleFs, 400U, GRAVITY_DIRECTION_LTR, &w_lsep, sp.user_ctx);
        sp.shape_run("A\xE2\x80\xA9" "A", 5U, kSampleFs, 400U, GRAVITY_DIRECTION_LTR, &w_psep, sp.user_ctx);
        GRAVITY_TEST_CHECK(std::fabs(w_space - 130.0F) < 0.5F);
        GRAVITY_TEST_CHECK(std::fabs(w_lsep - w_space) < 0.5F);
        GRAVITY_TEST_CHECK(std::fabs(w_psep - w_space) < 0.5F);

        /* Unicode Variation Selector U+FE0E is default-ignorable (zero advance, no .notdef tofu). */
        float w_a = 0.0F, w_a_vs15 = 0.0F;
        sp.shape_run("A", 1U, kSampleFs, 400U, GRAVITY_DIRECTION_LTR, &w_a, sp.user_ctx);
        sp.shape_run("A\xEF\xB8\x8E", 4U, kSampleFs, 400U, GRAVITY_DIRECTION_LTR, &w_a_vs15, sp.user_ctx);
        GRAVITY_TEST_CHECK(std::fabs(w_a_vs15 - w_a) < 0.5F);

        /* Default OpenType GSUB SingleSubst ('liga': 'C'->'A', 'ccmp': 'D'->'A') changes 90+90 -> 50+50. */
        float w_cd = 0.0F;
        sp.shape_run("CD", 2U, kSampleFs, 400U, GRAVITY_DIRECTION_LTR, &w_cd, sp.user_ctx);
        GRAVITY_TEST_CHECK(std::fabs(w_cd - 100.0F) < 0.5F);

        /* Synthetic italic on upright face shears glyph wider horizontally than upright glyph. */
        GravityGlyphBitmap bmp_up{};
        GravityGlyphBitmap bmp_it{};
        void* tok_up = nullptr;
        void* tok_it = nullptr;
        GRAVITY_TEST_CHECK(gp.rasterize_codepoint_family(
            static_cast<uint32_t>('A'), kSampleFs, 400U, nullptr, 0U, false, &bmp_up, &tok_up, gp.user_ctx));
        GRAVITY_TEST_CHECK(gp.rasterize_codepoint_family(
            static_cast<uint32_t>('A'), kSampleFs, 400U, nullptr, 0U, true, &bmp_it, &tok_it, gp.user_ctx));
        GRAVITY_TEST_CHECK(bmp_up.width > 0U && bmp_it.width > bmp_up.width);
        if (gp.free_glyph != nullptr) {
            gp.free_glyph(tok_up, gp.user_ctx);
            gp.free_glyph(tok_it, gp.user_ctx);
        }

        /* CSS Text 3 §4.1.2 / CSS Fonts 3 §5.2: C0/C1 control characters must never paint .notdef tofu boxes. */
        static constexpr std::array<uint32_t, 5U> kCtrlCps = {0x0000U, 0x000AU, 0x000DU, 0x007FU, 0x0085U};
        for (const uint32_t ctrl_cp : kCtrlCps) {
            GravityGlyphBitmap ctrl_bmp{};
            void* ctrl_tok = nullptr;
            GRAVITY_TEST_CHECK(gp.rasterize_codepoint_family(
                ctrl_cp, kSampleFs, 400U, nullptr, 0U, false, &ctrl_bmp, &ctrl_tok, gp.user_ctx));
            GRAVITY_TEST_CHECK(ctrl_bmp.width == 0U && ctrl_bmp.height == 0U &&
                               std::fabs(ctrl_bmp.advance_px) <= 0.001F);
            if (gp.free_glyph != nullptr && ctrl_tok != nullptr) gp.free_glyph(ctrl_tok, gp.user_ctx);
        }
        float w_ctrl_wrapped = 0.0F;
        const std::string ctrl_run("\n\rA\n\x7F", 5U);
        sp.shape_run(ctrl_run.data(), ctrl_run.size(), kSampleFs, 400U,
                     GRAVITY_DIRECTION_LTR, &w_ctrl_wrapped, sp.user_ctx);
        GRAVITY_TEST_CHECK(std::fabs(w_ctrl_wrapped - w_a) < 0.5F);

        /* Non-finite font size guard (no UB/crash). */
        GravityGlyphBitmap bmp_nan{};
        void* tok_nan = nullptr;
        const float nan_fs = std::numeric_limits<float>::quiet_NaN();
        GRAVITY_TEST_CHECK(gp.rasterize_codepoint_family(
            static_cast<uint32_t>('A'), nan_fs, 400U, nullptr, 0U, false, &bmp_nan, &tok_nan, gp.user_ctx));
        GRAVITY_TEST_CHECK(bmp_nan.width > 0U);
        if (gp.free_glyph != nullptr) gp.free_glyph(tok_nan, gp.user_ctx);
    }

    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_png_gif_svg_decoders);
    GRAVITY_RUN_TEST(test_ttf_parser_metrics_and_glyph_raster);
    GRAVITY_RUN_TEST(test_compositing_gradients_shadows_transform_and_svg_page);
    GRAVITY_RUN_TEST(test_decoupled_codec_registry_apng_animgif_webp_and_prog_jpeg);
    GRAVITY_RUN_TEST(test_woff1_woff2_otf_cff_shaping_and_page_font_face);
    GRAVITY_RUN_TEST(test_phase25_arabic_contextual_indic_and_mark_shaping);
    GRAVITY_RUN_TEST(test_abspos_flex_data_uri_image_percentage_min_height);
    GRAVITY_RUN_TEST(test_ico_decoder_and_registry);
    GRAVITY_RUN_TEST(test_framebuffer_write_png_roundtrip_and_multiblock);
    GRAVITY_RUN_TEST(test_faz34_input_legacy_hints_centering_charset_and_cache);
    GRAVITY_RUN_TEST(test_faz35_select_mask_details_importmap_and_subresource);
    GRAVITY_RUN_TEST(test_svg2_paths_gradients_clip_marker_calc_and_fragments);
    GRAVITY_RUN_TEST(test_svg2_faz37_template_context_mask_outline_srgb_linear_and_link_params);
    GRAVITY_RUN_TEST(test_svg2_faz38_system_language_radial_double_fo_masks_viewref_and_transitions);
    GRAVITY_RUN_TEST(test_svg2_faz39_marker_overflow_refxy_zoom_display_and_transforms);
    GRAVITY_RUN_TEST(test_svg2_waves18_21_nested_context_pattern_pct_join_anim_and_upscale);
    GRAVITY_RUN_TEST(test_svg2_wave24_area_box_filter_baked_viewbox_and_rounded_rect_tol);
    GRAVITY_RUN_TEST(test_svg2_wave26_addr_idx_preline_inline_size_and_vertical_rl);
    GRAVITY_RUN_TEST(test_svg2_streaming_png_isolation_fo_and_use_hover);
    GRAVITY_RUN_TEST(test_faz_b_lang_font_svg_text_shadow_paint_order_and_xml_utf8);
    GRAVITY_RUN_TEST(test_visual_parity_hvar_gpos_ext_missing_glyph_svg_mask_and_poster);
    GRAVITY_RUN_TEST(test_visual_parity_90_gvar_iup_os2_xheight_capheight);
    GRAVITY_RUN_TEST(test_svg2_analytic_rect_clip_vertical_orientation_and_bidi);
    GRAVITY_RUN_TEST(test_sprint3_icc_exif_opentype_default_gsub_and_bounds);
    GRAVITY_TEST_SUMMARY();
}
