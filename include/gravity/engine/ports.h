#ifndef GRAVITY_ENGINE_PORTS_H
#define GRAVITY_ENGINE_PORTS_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"
#include "gravity/css/css.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Dependency-Inversion port interfaces for optional Web Platform subsystems
 * (<canvas> 2D, <video>/<audio> Media, WebAssembly, WebSocket).
 * Zero external or platform libraries are required by gravity_engine.
 */

typedef struct GravityCanvas2DPort {
    void* (*create_context)(uint32_t width, uint32_t height, void* port_ctx);
    void (*destroy_context)(void* ctx, void* port_ctx);
    void (*resize_context)(void* ctx, uint32_t width, uint32_t height, void* port_ctx);
    void (*clear_rect)(void* ctx, float x, float y, float w, float h, void* port_ctx);
    void (*fill_rect)(void* ctx, float x, float y, float w, float h, GravityCssColor color, void* port_ctx);
    void (*stroke_rect)(void* ctx, float x, float y, float w, float h, GravityCssColor color, float line_width, void* port_ctx);
    void (*begin_path)(void* ctx, void* port_ctx);
    void (*move_to)(void* ctx, float x, float y, void* port_ctx);
    void (*line_to)(void* ctx, float x, float y, void* port_ctx);
    void (*arc)(void* ctx, float cx, float cy, float r, float start_ang, float end_ang, bool ccw, void* port_ctx);
    void (*close_path)(void* ctx, void* port_ctx);
    void (*fill_path)(void* ctx, GravityCssColor color, void* port_ctx);
    void (*stroke_path)(void* ctx, GravityCssColor color, float line_width, void* port_ctx);
    void (*fill_text)(void* ctx, const char* utf8, size_t len, float x, float y, float font_px, GravityCssColor color, void* port_ctx);
    void (*save)(void* ctx, void* port_ctx);
    void (*restore)(void* ctx, void* port_ctx);
    void (*translate)(void* ctx, float tx, float ty, void* port_ctx);
    void (*rotate)(void* ctx, float rad, void* port_ctx);
    void (*scale)(void* ctx, float sx, float sy, void* port_ctx);
    const uint8_t* (*read_rgba)(void* ctx, uint32_t* out_w, uint32_t* out_h, size_t* out_len, void* port_ctx);
    void* port_ctx;
} GravityCanvas2DPort;

typedef struct GravityMediaPort {
    void* (*create_player)(const char* url_utf8, size_t url_len, bool is_video, void* port_ctx);
    void (*destroy_player)(void* player, void* port_ctx);
    void (*play)(void* player, void* port_ctx);
    void (*pause)(void* player, void* port_ctx);
    void (*seek)(void* player, double seconds, void* port_ctx);
    bool (*step_and_get_frame)(void* player,
                               uint64_t advance_ms,
                               uint32_t* out_w,
                               uint32_t* out_h,
                               const uint8_t** out_rgba,
                               size_t* out_rgba_len,
                               double* out_current_time_sec,
                               double* out_duration_sec,
                               void* port_ctx);
    void* port_ctx;
} GravityMediaPort;

typedef enum GravityWasmValKind {
    GRAVITY_WASM_VAL_I32 = 0,
    GRAVITY_WASM_VAL_I64 = 1,
    GRAVITY_WASM_VAL_F32 = 2,
    GRAVITY_WASM_VAL_F64 = 3
} GravityWasmValKind;

typedef struct GravityWasmValue {
    uint8_t kind; /* GravityWasmValKind */
    union {
        int32_t i32;
        int64_t i64;
        float f32;
        double f64;
    } v;
} GravityWasmValue;

typedef struct GravityWasmPort {
    void* (*instantiate)(const uint8_t* wasm_bytes, size_t wasm_len, void* port_ctx);
    void (*destroy_instance)(void* inst, void* port_ctx);
    size_t (*export_count)(void* inst, void* port_ctx);
    bool (*export_name_at)(void* inst, size_t idx, char* out_name, size_t cap, void* port_ctx);
    GravityStatus (*call_export)(void* inst,
                                 const char* func_name,
                                 size_t func_len,
                                 const GravityWasmValue* args,
                                 size_t arg_count,
                                 GravityWasmValue* out_result,
                                 void* port_ctx);
    void* port_ctx;
} GravityWasmPort;

typedef void (*GravityWorkerMessageCallback)(uint32_t worker_id,
                                             const char* msg_json_utf8,
                                             size_t msg_len,
                                             void* user_ctx);

typedef struct GravityWorkerPort {
    void* (*spawn)(const char* script_utf8,
                   size_t script_len,
                   const char* name_utf8,
                   size_t name_len,
                   uint32_t worker_id,
                   GravityWorkerMessageCallback on_message,
                   void* user_ctx,
                   void* port_ctx);
    void (*post_message)(void* worker_handle,
                         const char* msg_json_utf8,
                         size_t msg_len,
                         void* port_ctx);
    void (*terminate)(void* worker_handle, void* port_ctx);
    void* port_ctx;
} GravityWorkerPort;

/* Phase 25: Decoupled Hardware GPU / WebGL / MediaCodec / Clipboard / IME / TLS Pinning DIP Ports */
typedef struct GravityGpuCompositorPort {
    void* (*create_surface)(uint32_t width, uint32_t height, void* port_ctx);
    void (*destroy_surface)(void* surface, void* port_ctx);
    GravityStatus (*upload_rgba)(void* surface,
                                 const uint8_t* rgba,
                                 uint32_t width,
                                 uint32_t height,
                                 void* port_ctx);
    GravityStatus (*present)(void* surface, void* port_ctx);
    void* port_ctx;
} GravityGpuCompositorPort;

typedef struct GravityWebGlPort {
    void* (*create_context)(uint32_t width, uint32_t height, void* port_ctx);
    void (*destroy_context)(void* gl_ctx, void* port_ctx);
    void (*clear_color)(void* gl_ctx, float r, float g, float b, float a, void* port_ctx);
    void (*draw_arrays)(void* gl_ctx, uint32_t mode, uint32_t first, uint32_t count, void* port_ctx);
    const uint8_t* (*read_pixels_rgba)(void* gl_ctx,
                                       uint32_t* out_w,
                                       uint32_t* out_h,
                                       size_t* out_len,
                                       void* port_ctx);
    void* port_ctx;
} GravityWebGlPort;

typedef struct GravityMediaDecoderPort {
    void* (*open_decoder)(const uint8_t* init_bytes, size_t init_len, bool is_video, void* port_ctx);
    void (*close_decoder)(void* dec, void* port_ctx);
    GravityStatus (*decode_packet)(void* dec,
                                   const uint8_t* packet,
                                   size_t packet_len,
                                   uint32_t* out_w_or_rate,
                                   uint32_t* out_h_or_ch,
                                   const GravityAllocator* alloc,
                                   GravityOwnedBuffer* out_samples_or_rgba,
                                   void* port_ctx);
    void* port_ctx;
} GravityMediaDecoderPort;

typedef struct GravityClipboardPort {
    GravityStatus (*read_text_utf8)(const GravityAllocator* alloc,
                                    GravityOwnedBuffer* out_utf8,
                                    void* port_ctx);
    GravityStatus (*write_text_utf8)(const char* utf8, size_t len, void* port_ctx);
    void* port_ctx;
} GravityClipboardPort;

typedef struct GravityImePort {
    void (*set_cursor_rect)(float x_px, float y_px, float w_px, float h_px, void* port_ctx);
    void (*set_composition_text)(const char* utf8, size_t len, uint32_t cursor_utf8_off, void* port_ctx);
    void (*commit_text)(const char* utf8, size_t len, void* port_ctx);
    void* port_ctx;
} GravityImePort;

typedef struct GravityTlsPinningPort {
    bool (*verify_spki_sha256)(const char* host_utf8,
                               size_t host_len,
                               const uint8_t spki_sha256[32],
                               void* port_ctx);
    void* port_ctx;
} GravityTlsPinningPort;

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_ENGINE_PORTS_H */
