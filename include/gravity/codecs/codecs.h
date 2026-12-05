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
 * Decoupled built-in image (PNG/GIF/Baseline JPEG/SVG) and TrueType (TTF) codecs.
 * Consumed by Gravity purely through GravityImageDecoderPort, GravityGlyphPort,
 * and GravityTextPort without coupling core layout/paint targets to codec parsers.
 */
typedef struct GravityCodecs GravityCodecs;

GravityCodecs* gravity_codecs_create(const GravityAllocator* allocator);
void gravity_codecs_destroy(GravityCodecs* codecs);

GravityStatus gravity_codecs_decode_image(const uint8_t* bytes,
                                          size_t len,
                                          const GravityAllocator* allocator,
                                          uint32_t* out_width,
                                          uint32_t* out_height,
                                          uint8_t** out_rgba,
                                          size_t* out_rgba_len);
void gravity_codecs_free_image(const GravityAllocator* allocator,
                               uint8_t* rgba,
                               size_t rgba_len);

GravityImageDecoderPort gravity_codecs_image_port(GravityCodecs* codecs);

GravityStatus gravity_codecs_load_ttf(GravityCodecs* codecs,
                                      const uint8_t* ttf_bytes,
                                      size_t ttf_len);
bool gravity_codecs_has_font(const GravityCodecs* codecs);

GravityGlyphPort gravity_codecs_glyph_port(GravityCodecs* codecs);
GravityTextPort gravity_codecs_text_port(GravityCodecs* codecs);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CODECS_CODECS_H */
