#ifndef GRAVITY_NET_NET_H
#define GRAVITY_NET_NET_H

#include "gravity/core/allocator.h"
#include "gravity/core/clock.h"
#include "gravity/core/span.h"
#include "gravity/core/spec_constants.h"
#include "gravity/core/status.h"
#include "gravity/url/url.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GravityHttpMethod {
    GRAVITY_HTTP_GET = 0,
    GRAVITY_HTTP_HEAD,
    GRAVITY_HTTP_POST,
    GRAVITY_HTTP_PUT,
    GRAVITY_HTTP_DELETE,
    GRAVITY_HTTP_OPTIONS,
    GRAVITY_HTTP_PATCH
} GravityHttpMethod;

typedef enum GravityFetchMode {
    GRAVITY_FETCH_MODE_SAME_ORIGIN = 0,
    GRAVITY_FETCH_MODE_NO_CORS,
    GRAVITY_FETCH_MODE_CORS,
    GRAVITY_FETCH_MODE_NAVIGATE
} GravityFetchMode;

typedef enum GravityCredentialsMode {
    GRAVITY_CREDENTIALS_OMIT = 0,
    GRAVITY_CREDENTIALS_SAME_ORIGIN,
    GRAVITY_CREDENTIALS_INCLUDE
} GravityCredentialsMode;

typedef enum GravityRedirectMode {
    GRAVITY_REDIRECT_FOLLOW = 0,
    GRAVITY_REDIRECT_ERROR,
    GRAVITY_REDIRECT_MANUAL
} GravityRedirectMode;

typedef enum GravityResponseType {
    GRAVITY_RESPONSE_BASIC = 0,
    GRAVITY_RESPONSE_CORS,
    GRAVITY_RESPONSE_OPAQUE,
    GRAVITY_RESPONSE_OPAQUEREDIRECT,
    GRAVITY_RESPONSE_ERROR
} GravityResponseType;

typedef enum GravitySameSitePolicy {
    GRAVITY_SAMESITE_LAX_DEFAULT = 0,
    GRAVITY_SAMESITE_NONE,
    GRAVITY_SAMESITE_LAX,
    GRAVITY_SAMESITE_STRICT
} GravitySameSitePolicy;

typedef enum GravityCspDirectiveKind {
    GRAVITY_CSP_DEFAULT_SRC = 0,
    GRAVITY_CSP_SCRIPT_SRC,
    GRAVITY_CSP_STYLE_SRC,
    GRAVITY_CSP_IMG_SRC,
    GRAVITY_CSP_CONNECT_SRC,
    GRAVITY_CSP_FONT_SRC,
    GRAVITY_CSP_OBJECT_SRC,
    GRAVITY_CSP_FRAME_ANCESTORS,
    GRAVITY_CSP_BASE_URI,
    GRAVITY_CSP_UPGRADE_INSECURE_REQUESTS
} GravityCspDirectiveKind;

typedef struct GravityHttpHeaderView {
    GravityStrSpan name;
    GravityStrSpan value;
} GravityHttpHeaderView;

typedef struct GravityTransportRequest {
    GravityHttpMethod method;
    const GravityUrl* url;
    const GravityHttpHeaderView* headers;
    size_t header_count;
    const uint8_t* body;
    size_t body_len;
} GravityTransportRequest;

typedef struct GravityTransportResponse {
    uint16_t status_code;
    GravityHttpHeaderView* headers;
    size_t header_count;
    uint8_t* body;
    size_t body_len;
    void (*release)(struct GravityTransportResponse* resp, void* user_ctx);
    void* release_ctx;
} GravityTransportResponse;

typedef void (*GravityHttpStreamHeadFn)(uint16_t status_code,
                                        const GravityHttpHeaderView* headers,
                                        size_t header_count,
                                        void* user_ctx);
typedef GravityStatus (*GravityHttpStreamChunkFn)(const uint8_t* bytes,
                                                  size_t len,
                                                  void* user_ctx);

typedef struct GravityHttpStreamCallbacks {
    GravityHttpStreamHeadFn on_headers;
    GravityHttpStreamChunkFn on_chunk;
    void* user_ctx;
} GravityHttpStreamCallbacks;

typedef struct GravityTransportPort {
    GravityStatus (*execute)(const GravityTransportRequest* req,
                             GravityTransportResponse* out_resp,
                             void* user_ctx);
    void* user_ctx;
    GravityStatus (*execute_stream)(const GravityTransportRequest* req,
                                    const GravityHttpStreamCallbacks* callbacks,
                                    void* user_ctx);
} GravityTransportPort;

typedef struct GravityHttpRequest GravityHttpRequest;
typedef struct GravityHttpResponse GravityHttpResponse;
typedef struct GravityMemoryTransport GravityMemoryTransport;
typedef struct GravityHstsStore GravityHstsStore;
typedef struct GravityPreflightCache GravityPreflightCache;
typedef struct GravitySseParser GravitySseParser;
typedef struct GravityMemoryIndexedDb GravityMemoryIndexedDb;
typedef struct GravityCspPolicy GravityCspPolicy;
typedef struct GravityCookieJar GravityCookieJar;
typedef struct GravityHttpCache GravityHttpCache;
typedef struct GravityStorage GravityStorage;

typedef enum GravityReferrerPolicy {
    GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN = 0,
    GRAVITY_REFERRER_NO_REFERRER,
    GRAVITY_REFERRER_ORIGIN,
    GRAVITY_REFERRER_UNSAFE_URL,
    GRAVITY_REFERRER_NO_REFERRER_WHEN_DOWNGRADE,
    GRAVITY_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN,
    GRAVITY_REFERRER_SAME_ORIGIN,
    GRAVITY_REFERRER_STRICT_ORIGIN
} GravityReferrerPolicy;

typedef struct GravityStoragePort {
    GravityStatus (*get_item)(const GravityOrigin* origin, const char* key, size_t key_len,
                              const GravityAllocator* alloc, GravityOwnedBuffer* out_val,
                              bool* out_found, void* user_ctx);
    GravityStatus (*set_item)(const GravityOrigin* origin, const char* key, size_t key_len,
                              const char* val, size_t val_len, void* user_ctx);
    void (*remove_item)(const GravityOrigin* origin, const char* key, size_t key_len, void* user_ctx);
    void* user_ctx;
    GravityStatus (*clear)(const GravityOrigin* origin, void* user_ctx);
    size_t (*length)(const GravityOrigin* origin, void* user_ctx);
    GravityStatus (*key)(const GravityOrigin* origin, size_t index,
                         const GravityAllocator* alloc, GravityOwnedBuffer* out_key,
                         bool* out_found, void* user_ctx);
} GravityStoragePort;

typedef void (*GravityStorageChangeCallback)(const GravityOrigin* origin,
                                             const char* key, size_t key_len,
                                             const char* old_val, size_t old_len,
                                             const char* new_val, size_t new_len,
                                             void* user_ctx);

typedef struct GravityStorageConfig {
    const GravityAllocator* allocator;
    size_t quota_bytes;
    GravityStorageChangeCallback on_change;
    void* on_change_ctx;
} GravityStorageConfig;

typedef struct GravitySseEvent {
    GravityStrSpan event_type;
    GravityStrSpan data;
    GravityStrSpan last_event_id;
    int64_t retry_ms; /* -1 if unset */
} GravitySseEvent;

typedef void (*GravitySseEventCallback)(const GravitySseEvent* event, void* user_ctx);

typedef enum GravityWebSocketState {
    GRAVITY_WS_CONNECTING = 0,
    GRAVITY_WS_OPEN,
    GRAVITY_WS_CLOSING,
    GRAVITY_WS_CLOSED
} GravityWebSocketState;

typedef struct GravityWebSocketCallbacks {
    void (*on_open)(void* user_ctx);
    void (*on_message)(const uint8_t* data, size_t len, bool is_binary, void* user_ctx);
    void (*on_close)(uint16_t code, const char* reason, size_t reason_len, bool clean, void* user_ctx);
    void (*on_error)(const char* message, size_t msg_len, void* user_ctx);
    void* user_ctx;
} GravityWebSocketCallbacks;

typedef struct GravityWebSocketPort {
    GravityStatus (*connect)(const char* url, size_t url_len,
                             const GravityStrSpan* subprotocols, size_t subprotocol_count,
                             const GravityWebSocketCallbacks* callbacks,
                             void** out_handle, void* port_ctx);
    GravityStatus (*send_text)(void* handle, const char* utf8, size_t len, void* port_ctx);
    GravityStatus (*send_binary)(void* handle, const uint8_t* bytes, size_t len, void* port_ctx);
    GravityStatus (*close)(void* handle, uint16_t code, const char* reason, size_t len, void* port_ctx);
    GravityStatus (*poll)(void* handle, void* port_ctx);
    GravityWebSocketState (*state)(const void* handle, void* port_ctx);
    void* port_ctx;
} GravityWebSocketPort;

typedef struct GravityIndexedDbPort {
    GravityStatus (*open)(const GravityOrigin* origin, const char* db_name, size_t db_name_len,
                          uint32_t version, void** out_db, void* port_ctx);
    void (*close)(void* db, void* port_ctx);
    GravityStatus (*put)(void* db, const char* store_name, size_t store_len,
                         const char* key, size_t key_len,
                         const uint8_t* value, size_t value_len, void* port_ctx);
    GravityStatus (*get)(void* db, const char* store_name, size_t store_len,
                         const char* key, size_t key_len,
                         const GravityAllocator* alloc, GravityOwnedBuffer* out_val,
                         bool* out_found, void* port_ctx);
    GravityStatus (*del)(void* db, const char* store_name, size_t store_len,
                         const char* key, size_t key_len, void* port_ctx);
    GravityStatus (*clear)(void* db, const char* store_name, size_t store_len, void* port_ctx);
    size_t (*count)(void* db, const char* store_name, size_t store_len, void* port_ctx);
    void* port_ctx;
} GravityIndexedDbPort;

bool gravity_net_is_forbidden_header_name(const char* name, size_t len);
bool gravity_net_is_forbidden_method(const char* method, size_t len);

GravityStatus gravity_net_request_create(GravityHttpMethod method,
                                         const char* url,
                                         size_t url_len,
                                         const GravityAllocator* allocator,
                                         GravityHttpRequest** out_req);
void gravity_net_request_destroy(GravityHttpRequest* req);
GravityStatus gravity_net_request_set_header(GravityHttpRequest* req,
                                             const char* name,
                                             size_t name_len,
                                             const char* value,
                                             size_t value_len);
void gravity_net_request_set_mode(GravityHttpRequest* req,
                                  GravityFetchMode mode,
                                  GravityCredentialsMode credentials);
void gravity_net_request_set_internal_subresource(GravityHttpRequest* req,
                                                  bool internal_subresource);
void gravity_net_request_set_origin(GravityHttpRequest* req, const GravityUrl* request_origin_url);
void gravity_net_request_set_session(GravityHttpRequest* req,
                                     GravityCookieJar* cookies,
                                     GravityHttpCache* cache,
                                     GravityReferrerPolicy ref_policy,
                                     size_t max_redirects);
const GravityUrl* gravity_net_request_url(const GravityHttpRequest* req);
bool gravity_net_request_requires_cors_preflight(const GravityHttpRequest* req);

GravityCookieJar* gravity_net_cookie_jar_create(const GravityAllocator* allocator);
void gravity_net_cookie_jar_destroy(GravityCookieJar* jar);
GravityStatus gravity_net_cookie_jar_set_from_header(GravityCookieJar* jar,
                                                     const GravityUrl* url,
                                                     const char* set_cookie_hdr,
                                                     size_t len,
                                                     bool is_http_api);
GravityStatus gravity_net_cookie_jar_format_header(const GravityCookieJar* jar,
                                                   const GravityUrl* url,
                                                   const GravityAllocator* allocator,
                                                   GravityOwnedBuffer* out_header);

GravityHttpCache* gravity_net_http_cache_create(const GravityAllocator* allocator);
void gravity_net_http_cache_destroy(GravityHttpCache* cache);
size_t gravity_net_http_cache_count(const GravityHttpCache* cache);

GravityStorage* gravity_storage_create_memory(const GravityAllocator* allocator);
void gravity_storage_destroy(GravityStorage* storage);
GravityStoragePort gravity_storage_port(GravityStorage* storage);

GravityStatus gravity_net_fetch(const GravityHttpRequest* req,
                                const GravityTransportPort* transport,
                                const GravityAllocator* allocator,
                                GravityHttpResponse** out_resp);
void gravity_net_response_destroy(GravityHttpResponse* resp);
uint16_t gravity_net_response_status(const GravityHttpResponse* resp);
bool gravity_net_response_get_header(const GravityHttpResponse* resp,
                                     const char* name,
                                     size_t name_len,
                                     GravityStrSpan* out_value);
const uint8_t* gravity_net_response_body(const GravityHttpResponse* resp, size_t* out_len);
GravityStrSpan gravity_net_response_sniffed_mime(const GravityHttpResponse* resp);

GravityStrSpan gravity_net_sniff_mime(const char* content_type_header,
                                      size_t header_len,
                                      bool nosniff,
                                      const uint8_t* body,
                                      size_t body_len);

GravityStatus gravity_net_validate_cors(const GravityOrigin* request_origin,
                                        const GravityUrl* target_url,
                                        GravityCredentialsMode credentials,
                                        const char* acao_value,
                                        size_t acao_len,
                                        const char* acac_value,
                                        size_t acac_len);

GravityStatus gravity_net_memory_transport_create(const GravityAllocator* allocator,
                                                  GravityMemoryTransport** out_mt);
void gravity_net_memory_transport_destroy(GravityMemoryTransport* mt);
GravityStatus gravity_net_memory_transport_register(GravityMemoryTransport* mt,
                                                    const char* url,
                                                    size_t url_len,
                                                    uint16_t status_code,
                                                    const GravityHttpHeaderView* headers,
                                                    size_t header_count,
                                                    const uint8_t* body,
                                                    size_t body_len);
GravityTransportPort gravity_net_memory_transport_port(GravityMemoryTransport* mt);

GravityStatus gravity_net_request_append_header(GravityHttpRequest* req,
                                                const char* name,
                                                size_t name_len,
                                                const char* value,
                                                size_t value_len);
GravityStatus gravity_net_request_set_body(GravityHttpRequest* req,
                                           const uint8_t* data,
                                           size_t len);
void gravity_net_request_set_redirect_mode(GravityHttpRequest* req, GravityRedirectMode mode);
void gravity_net_request_set_referrer_url(GravityHttpRequest* req, const GravityUrl* referrer_url);
void gravity_net_request_set_referrer_policy(GravityHttpRequest* req, GravityReferrerPolicy policy);
void gravity_net_request_set_clock(GravityHttpRequest* req, const GravityClockPort* clock);
void gravity_net_request_set_security_policies(GravityHttpRequest* req,
                                               const GravityHstsStore* hsts,
                                               bool block_mixed_content,
                                               const char* integrity_attr,
                                               size_t integrity_len);
void gravity_net_request_set_preflight_cache(GravityHttpRequest* req,
                                             GravityPreflightCache* cache);

GravityStatus gravity_net_fetch_stream(const GravityHttpRequest* req,
                                       const GravityTransportPort* transport,
                                       const GravityHttpStreamCallbacks* callbacks,
                                       const GravityAllocator* allocator,
                                       GravityHttpResponse** out_resp);

GravityResponseType gravity_net_response_type(const GravityHttpResponse* resp);
const GravityUrl* gravity_net_response_url(const GravityHttpResponse* resp);
bool gravity_net_response_redirected(const GravityHttpResponse* resp);
const char* gravity_net_response_status_text(const GravityHttpResponse* resp);
size_t gravity_net_response_header_count(const GravityHttpResponse* resp);
bool gravity_net_response_header_at(const GravityHttpResponse* resp,
                                    size_t index,
                                    GravityHttpHeaderView* out_header);

void gravity_net_cookie_jar_set_clock(GravityCookieJar* jar, const GravityClockPort* clock);
GravityStatus gravity_net_cookie_jar_format_header_for_context(
    const GravityCookieJar* jar,
    const GravityUrl* url,
    const GravityOrigin* site_for_cookies,
    bool is_top_level_navigation,
    const GravityAllocator* allocator,
    GravityOwnedBuffer* out_header);
bool gravity_net_is_public_suffix(const char* domain, size_t len);

void gravity_net_http_cache_set_clock(GravityHttpCache* cache, const GravityClockPort* clock);

GravityPreflightCache* gravity_net_preflight_cache_create(const GravityAllocator* allocator);
void gravity_net_preflight_cache_destroy(GravityPreflightCache* cache);
size_t gravity_net_preflight_cache_count(const GravityPreflightCache* cache);

GravityHstsStore* gravity_net_hsts_create(const GravityAllocator* allocator);
void gravity_net_hsts_destroy(GravityHstsStore* store);
void gravity_net_hsts_set_clock(GravityHstsStore* store, const GravityClockPort* clock);
GravityStatus gravity_net_hsts_process_header(GravityHstsStore* store,
                                              const GravityUrl* url,
                                              const char* header_value,
                                              size_t len);
bool gravity_net_hsts_should_upgrade(const GravityHstsStore* store, const GravityUrl* url);

bool gravity_net_is_mixed_content(const GravityUrl* parent_url, const GravityUrl* subresource_url);
bool gravity_net_verify_integrity(const char* integrity_attr,
                                  size_t attr_len,
                                  const uint8_t* data,
                                  size_t data_len);

GravityReferrerPolicy gravity_net_referrer_policy_from_header(const char* value, size_t len);
GravityStatus gravity_net_format_referrer(GravityReferrerPolicy policy,
                                          const GravityUrl* referrer_url,
                                          const GravityUrl* target_url,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_referer);

GravityStorage* gravity_storage_create_persistent(const char* file_path,
                                                  size_t path_len,
                                                  const GravityStorageConfig* config,
                                                  GravityStatus* out_status);

GravitySseParser* gravity_sse_parser_create(GravitySseEventCallback callback,
                                            void* user_ctx,
                                            const GravityAllocator* allocator);
void gravity_sse_parser_destroy(GravitySseParser* parser);
GravityStatus gravity_sse_parser_feed(GravitySseParser* parser, const uint8_t* bytes, size_t len);
GravityStatus gravity_sse_parser_finish(GravitySseParser* parser);
GravityStrSpan gravity_sse_parser_last_event_id(const GravitySseParser* parser);

GravityMemoryIndexedDb* gravity_indexeddb_create_memory(const GravityAllocator* allocator);
void gravity_indexeddb_destroy(GravityMemoryIndexedDb* idb);
GravityIndexedDbPort gravity_indexeddb_memory_port(GravityMemoryIndexedDb* idb);

GravityStatus gravity_csp_parse(const char* header_value,
                                size_t len,
                                const GravityUrl* self_url,
                                const GravityAllocator* allocator,
                                GravityCspPolicy** out_policy);
void gravity_csp_destroy(GravityCspPolicy* policy);
bool gravity_csp_allows_url(const GravityCspPolicy* policy,
                            GravityCspDirectiveKind directive,
                            const GravityUrl* target_url);
bool gravity_csp_allows_inline(const GravityCspPolicy* policy,
                               GravityCspDirectiveKind directive,
                               const char* nonce,
                               size_t nonce_len);
bool gravity_csp_allows_inline_ex(const GravityCspPolicy* policy,
                                  GravityCspDirectiveKind directive,
                                  const char* nonce,
                                  size_t nonce_len,
                                  const char* inline_content,
                                  size_t content_len);
bool gravity_csp_allows_eval(const GravityCspPolicy* policy);
bool gravity_csp_has_upgrade_insecure_requests(const GravityCspPolicy* policy);

/* Phase 25: RFC 9113 HTTP/2 Binary Framing & RFC 7541 HPACK Static-Table Codec */
typedef enum GravityHttp2FrameType {
    GRAVITY_H2_FRAME_DATA = 0x00,
    GRAVITY_H2_FRAME_HEADERS = 0x01,
    GRAVITY_H2_FRAME_PRIORITY = 0x02,
    GRAVITY_H2_FRAME_RST_STREAM = 0x03,
    GRAVITY_H2_FRAME_SETTINGS = 0x04,
    GRAVITY_H2_FRAME_PUSH_PROMISE = 0x05,
    GRAVITY_H2_FRAME_PING = 0x06,
    GRAVITY_H2_FRAME_GOAWAY = 0x07,
    GRAVITY_H2_FRAME_WINDOW_UPDATE = 0x08,
    GRAVITY_H2_FRAME_CONTINUATION = 0x09
} GravityHttp2FrameType;

enum GravityHttp2FrameFlags {
    GRAVITY_H2_FLAG_NONE = 0x00,
    GRAVITY_H2_FLAG_ACK = 0x01,
    GRAVITY_H2_FLAG_END_STREAM = 0x01,
    GRAVITY_H2_FLAG_END_HEADERS = 0x04,
    GRAVITY_H2_FLAG_PADDED = 0x08,
    GRAVITY_H2_FLAG_PRIORITY = 0x20
};

typedef struct GravityHttp2Frame {
    uint32_t length;
    uint8_t type;
    uint8_t flags;
    uint32_t stream_id;
    const uint8_t* payload;
} GravityHttp2Frame;

GravityStatus gravity_net_h2_encode_frame(const GravityHttp2Frame* frame,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_bytes);
GravityStatus gravity_net_h2_decode_frame(const uint8_t* bytes,
                                          size_t len,
                                          GravityHttp2Frame* out_frame,
                                          size_t* out_consumed);
GravityStatus gravity_net_h2_encode_headers(const GravityHttpHeaderView* headers,
                                            size_t header_count,
                                            const GravityAllocator* allocator,
                                            GravityOwnedBuffer* out_hpack);
GravityStatus gravity_net_h2_decode_headers(const uint8_t* hpack_bytes,
                                            size_t len,
                                            const GravityAllocator* allocator,
                                            GravityHttpHeaderView** out_headers,
                                            size_t* out_count,
                                            GravityOwnedBuffer* out_backing_arena);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_NET_NET_H */
