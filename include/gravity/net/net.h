#ifndef GRAVITY_NET_NET_H
#define GRAVITY_NET_NET_H

#include "gravity/core/allocator.h"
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

typedef enum GravityCspDirectiveKind {
    GRAVITY_CSP_DEFAULT_SRC = 0,
    GRAVITY_CSP_SCRIPT_SRC,
    GRAVITY_CSP_STYLE_SRC,
    GRAVITY_CSP_IMG_SRC,
    GRAVITY_CSP_CONNECT_SRC,
    GRAVITY_CSP_FONT_SRC,
    GRAVITY_CSP_OBJECT_SRC,
    GRAVITY_CSP_FRAME_ANCESTORS,
    GRAVITY_CSP_BASE_URI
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

typedef struct GravityTransportPort {
    GravityStatus (*execute)(const GravityTransportRequest* req,
                             GravityTransportResponse* out_resp,
                             void* user_ctx);
    void* user_ctx;
} GravityTransportPort;

typedef struct GravityHttpRequest GravityHttpRequest;
typedef struct GravityHttpResponse GravityHttpResponse;
typedef struct GravityMemoryTransport GravityMemoryTransport;
typedef struct GravityCspPolicy GravityCspPolicy;
typedef struct GravityCookieJar GravityCookieJar;
typedef struct GravityHttpCache GravityHttpCache;
typedef struct GravityStorage GravityStorage;

typedef enum GravityReferrerPolicy {
    GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN = 0,
    GRAVITY_REFERRER_NO_REFERRER,
    GRAVITY_REFERRER_ORIGIN,
    GRAVITY_REFERRER_UNSAFE_URL
} GravityReferrerPolicy;

typedef struct GravityStoragePort {
    GravityStatus (*get_item)(const GravityOrigin* origin, const char* key, size_t key_len,
                              const GravityAllocator* alloc, GravityOwnedBuffer* out_val,
                              bool* out_found, void* user_ctx);
    GravityStatus (*set_item)(const GravityOrigin* origin, const char* key, size_t key_len,
                              const char* val, size_t val_len, void* user_ctx);
    void (*remove_item)(const GravityOrigin* origin, const char* key, size_t key_len, void* user_ctx);
    void* user_ctx;
} GravityStoragePort;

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

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_NET_NET_H */
