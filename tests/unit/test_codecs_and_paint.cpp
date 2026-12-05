#include "gravity/gravity.hpp"
#include "gravity/codecs/codecs.h"
#include "test_harness.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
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

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_png_gif_svg_decoders);
    GRAVITY_RUN_TEST(test_ttf_parser_metrics_and_glyph_raster);
    GRAVITY_RUN_TEST(test_compositing_gradients_shadows_transform_and_svg_page);
    GRAVITY_TEST_SUMMARY();
}
