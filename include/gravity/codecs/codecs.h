#ifndef GRAVITY_CODECS_CODECS_H
#define GRAVITY_CODECS_CODECS_H

#include "gravity/core/allocator.h"
#include "gravity/core/spec_constants.h"
#include "gravity/core/status.h"
#include "gravity/layout/layout.h"
#include "gravity/paint/paint.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Decoupled pluggable image (PNG/APNG, GIF/animated GIF, Baseline+Progressive JPEG,
 * SVG, WebP VP8/VP8L) and font (TTF, OTF CFF, WOFF1, WOFF2 Brotli + kern/GPOS/GSUB)
 * codec ports. Consumed strictly behind GravityImageDecoderRegistry,
 * GravityImageCodecPort, GravityFontLoaderPort, GravityGlyphPort, GravityTextPort,
 * and GravityTextShapingPort without coupling core targets to any codec parser.
 */
typedef struct GravityCodecs GravityCodecs;

GravityCodecs* gravity_codecs_create(const GravityAllocator* allocator);
void gravity_codecs_destroy(GravityCodecs* codecs);

GravityImageCodecPort gravity_codec_port_png(void);
GravityImageCodecPort gravity_codec_port_gif(void);
GravityImageCodecPort gravity_codec_port_jpeg(void);
GravityImageCodecPort gravity_codec_port_svg(void);
GravityImageCodecPort gravity_codec_port_webp(void);
GravityImageCodecPort gravity_codec_port_ico(void);

GravityStatus gravity_codecs_register_all(GravityImageDecoderRegistry* registry);
const GravityImageDecoderRegistry* gravity_codecs_registry(const GravityCodecs* codecs);

GravityStatus gravity_codecs_decode_image(const uint8_t* bytes,
                                          size_t len,
                                          const GravityAllocator* allocator,
                                          uint32_t* out_width,
                                          uint32_t* out_height,
                                          uint8_t** out_rgba,
                                          size_t* out_rgba_len);
GravityStatus gravity_codecs_decode_image_frame(const GravityCodecs* codecs,
                                                const uint8_t* bytes,
                                                size_t len,
                                                uint32_t frame_index,
                                                GravityImageFrame* out_frame);
uint32_t gravity_codecs_image_frame_count(const GravityCodecs* codecs,
                                          const uint8_t* bytes,
                                          size_t len);
void gravity_codecs_free_image_frame(const GravityCodecs* codecs, GravityImageFrame* frame);
void gravity_codecs_free_image(const GravityAllocator* allocator,
                               uint8_t* rgba,
                               size_t rgba_len);

GravityImageDecoderPort gravity_codecs_image_port(GravityCodecs* codecs);

GravityStatus gravity_codecs_load_ttf(GravityCodecs* codecs,
                                      const uint8_t* ttf_bytes,
                                      size_t ttf_len);
GravityStatus gravity_codecs_load_font(GravityCodecs* codecs,
                                       const uint8_t* font_bytes,
                                       size_t font_len);
GravityStatus gravity_codecs_add_font(GravityCodecs* codecs,
                                      const uint8_t* font_bytes,
                                      size_t font_len);
GravityStatus gravity_codecs_add_font_for_lang(GravityCodecs* codecs,
                                               const uint8_t* font_bytes,
                                               size_t font_len,
                                               const char* lang_tag_utf8,
                                               size_t lang_tag_len);
GravityStatus gravity_codecs_add_font_for_family(GravityCodecs* codecs,
                                                 const uint8_t* font_bytes,
                                                 size_t font_len,
                                                 const char* family_utf8,
                                                 size_t family_len,
                                                 uint16_t weight_override,
                                                 bool italic_override);
bool gravity_codecs_has_font(const GravityCodecs* codecs);

GravityGlyphPort gravity_codecs_glyph_port(GravityCodecs* codecs);
GravityTextPort gravity_codecs_text_port(GravityCodecs* codecs);
GravityTextShapingPort gravity_codecs_shaping_port(GravityCodecs* codecs);
GravityFontLoaderPort gravity_codecs_font_loader_port(const GravityAllocator* allocator);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CODECS_CODECS_H */
