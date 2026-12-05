#include "gravity/paint/paint.h"

#include <cstring>
#include <new>
#include <vector>

struct GravityImageDecoderRegistry {
    const GravityAllocator* allocator = nullptr;
    std::vector<GravityImageCodecPort> codecs;
};

namespace {

const GravityImageCodecPort* find_matching_codec(const GravityImageDecoderRegistry* registry,
                                                 const uint8_t* bytes,
                                                 size_t len) noexcept {
    if (registry == nullptr || bytes == nullptr || len == 0U) return nullptr;
    for (const GravityImageCodecPort& c : registry->codecs) {
        if (c.probe != nullptr && c.probe(bytes, len, c.user_ctx)) {
            return &c;
        }
    }
    return nullptr;
}

} /* namespace */

extern "C" {

GravityImageDecoderRegistry* gravity_image_registry_create(const GravityAllocator* allocator) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(
        alloc, sizeof(GravityImageDecoderRegistry), alignof(GravityImageDecoderRegistry));
    if (mem == nullptr) return nullptr;
    auto* reg = new (mem) GravityImageDecoderRegistry();
    reg->allocator = alloc;
    return reg;
}

void gravity_image_registry_destroy(GravityImageDecoderRegistry* registry) {
    if (registry == nullptr) return;
    const GravityAllocator* alloc = registry->allocator;
    registry->~GravityImageDecoderRegistry();
    gravity_free_aligned(alloc, registry, sizeof(GravityImageDecoderRegistry),
                         alignof(GravityImageDecoderRegistry));
}

GravityStatus gravity_image_registry_register(GravityImageDecoderRegistry* registry,
                                            const GravityImageCodecPort* codec) {
    if (registry == nullptr || codec == nullptr || codec->probe == nullptr ||
        codec->decode_frame == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (registry->codecs.size() >= static_cast<size_t>(GRAVITY_CODEC_MAX_REGISTERED)) {
        return GRAVITY_ERR_BUDGET_EXCEEDED;
    }
    if (codec->name != nullptr) {
        for (GravityImageCodecPort& existing : registry->codecs) {
            if (existing.name != nullptr && std::strcmp(existing.name, codec->name) == 0) {
                existing = *codec;
                return GRAVITY_OK;
            }
        }
    }
    registry->codecs.push_back(*codec);
    return GRAVITY_OK;
}

size_t gravity_image_registry_codec_count(const GravityImageDecoderRegistry* registry) {
    return registry != nullptr ? registry->codecs.size() : 0U;
}

const GravityImageCodecPort* gravity_image_registry_codec_at(
    const GravityImageDecoderRegistry* registry,
    size_t index) {
    if (registry == nullptr || index >= registry->codecs.size()) return nullptr;
    return &registry->codecs[index];
}

uint32_t gravity_image_registry_frame_count(const GravityImageDecoderRegistry* registry,
                                            const uint8_t* bytes,
                                            size_t len) {
    const GravityImageCodecPort* codec = find_matching_codec(registry, bytes, len);
    if (codec == nullptr) return 0U;
    if (codec->frame_count != nullptr) {
        return codec->frame_count(bytes, len, codec->user_ctx);
    }
    return 1U;
}

GravityStatus gravity_image_registry_decode_frame(const GravityImageDecoderRegistry* registry,
                                                const uint8_t* bytes,
                                                size_t len,
                                                uint32_t frame_index,
                                                GravityImageFrame* out_frame) {
    if (registry == nullptr || bytes == nullptr || len == 0U || out_frame == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(out_frame, 0, sizeof(*out_frame));
    const GravityImageCodecPort* codec = find_matching_codec(registry, bytes, len);
    if (codec == nullptr) return GRAVITY_ERR_UNSUPPORTED_ENCODING;

    const GravityStatus st = codec->decode_frame(
        bytes, len, frame_index, out_frame, registry->allocator, codec->user_ctx);
    if (st == GRAVITY_OK && out_frame->codec_priv == nullptr) {
        out_frame->codec_priv = const_cast<GravityImageCodecPort*>(codec);
    }
    return st;
}

void gravity_image_registry_free_frame(const GravityImageDecoderRegistry* registry,
                                       GravityImageFrame* frame) {
    if (frame == nullptr) return;
    const GravityAllocator* alloc =
        (registry != nullptr && registry->allocator != nullptr) ? registry->allocator
                                                                : gravity_default_allocator();
    const auto* codec = static_cast<const GravityImageCodecPort*>(frame->codec_priv);
    if (codec != nullptr && codec->free_frame != nullptr) {
        codec->free_frame(frame, alloc, codec->user_ctx);
    } else if (frame->rgba != nullptr) {
        gravity_free_aligned(alloc, frame->rgba, frame->rgba_len, alignof(uint8_t));
    }
    std::memset(frame, 0, sizeof(*frame));
}

GravityImageDecoderPort gravity_image_registry_as_image_port(
    const GravityImageDecoderRegistry* registry) {
    GravityImageDecoderPort port{};
    port.user_ctx = const_cast<GravityImageDecoderRegistry*>(registry);
    port.decode_image = [](const uint8_t* bytes, size_t len, uint32_t* ow, uint32_t* oh,
                           uint8_t** orgba, size_t* olen, void* ctx) -> GravityStatus {
        const auto* reg = static_cast<const GravityImageDecoderRegistry*>(ctx);
        if (reg == nullptr || ow == nullptr || oh == nullptr || orgba == nullptr || olen == nullptr) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        *ow = 0U;
        *oh = 0U;
        *orgba = nullptr;
        *olen = 0U;
        GravityImageFrame frame{};
        const GravityStatus st = gravity_image_registry_decode_frame(reg, bytes, len, 0U, &frame);
        if (st != GRAVITY_OK) return st;
        *ow = frame.width;
        *oh = frame.height;
        *orgba = frame.rgba;
        *olen = frame.rgba_len;
        return GRAVITY_OK;
    };
    port.free_image = [](uint8_t* rgba, size_t rgba_len, void* ctx) {
        if (rgba == nullptr) return;
        const auto* reg = static_cast<const GravityImageDecoderRegistry*>(ctx);
        const GravityAllocator* alloc =
            (reg != nullptr && reg->allocator != nullptr) ? reg->allocator
                                                          : gravity_default_allocator();
        gravity_free_aligned(alloc, rgba, rgba_len, alignof(uint8_t));
    };
    return port;
}

} /* extern "C" */
