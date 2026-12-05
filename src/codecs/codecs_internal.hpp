#ifndef GRAVITY_CODECS_INTERNAL_HPP
#define GRAVITY_CODECS_INTERNAL_HPP

#include "gravity/codecs/codecs.h"

#include <cstdint>
#include <vector>

namespace gravity::codecs_internal {

bool looks_like_png(const uint8_t* bytes, size_t len) noexcept;
bool looks_like_gif(const uint8_t* bytes, size_t len) noexcept;
bool looks_like_jpeg(const uint8_t* bytes, size_t len) noexcept;
bool looks_like_svg(const uint8_t* bytes, size_t len) noexcept;

GravityStatus decode_png(const uint8_t* bytes,
                         size_t len,
                         uint32_t& out_w,
                         uint32_t& out_h,
                         std::vector<uint8_t>& out_rgba);

GravityStatus decode_gif(const uint8_t* bytes,
                         size_t len,
                         uint32_t& out_w,
                         uint32_t& out_h,
                         std::vector<uint8_t>& out_rgba);

GravityStatus decode_jpeg_baseline(const uint8_t* bytes,
                                   size_t len,
                                   uint32_t& out_w,
                                   uint32_t& out_h,
                                   std::vector<uint8_t>& out_rgba);

GravityStatus decode_svg_vector(const uint8_t* bytes,
                                size_t len,
                                uint32_t& out_w,
                                uint32_t& out_h,
                                std::vector<uint8_t>& out_rgba);

} /* namespace gravity::codecs_internal */

#endif /* GRAVITY_CODECS_INTERNAL_HPP */
