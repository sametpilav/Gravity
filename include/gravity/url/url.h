#ifndef GRAVITY_URL_URL_H
#define GRAVITY_URL_URL_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum GravityUrlConstants {
    GRAVITY_URL_DEFAULT_PORT_NONE = 0,
    GRAVITY_URL_HTTP_PORT = 80,
    GRAVITY_URL_HTTPS_PORT = 443,
    GRAVITY_URL_FTP_PORT = 21,
    GRAVITY_URL_MAX_PORT = 65535
};

typedef struct GravityUrl GravityUrl;
typedef struct GravityUrlSearchParams GravityUrlSearchParams;

typedef struct GravityOrigin {
    GravityStrSpan scheme;
    GravityStrSpan host;
    uint16_t port;
    bool is_opaque;
} GravityOrigin;

GravityStatus gravity_url_parse(const char* input,
                                size_t len,
                                const GravityUrl* base,
                                const GravityAllocator* allocator,
                                GravityUrl** out_url);
void gravity_url_destroy(GravityUrl* url);

GravityStatus gravity_url_set_pathname(GravityUrl* url, const char* path, size_t len);
GravityStatus gravity_url_set_search(GravityUrl* url, const char* search, size_t len);
GravityStatus gravity_url_set_hash(GravityUrl* url, const char* hash, size_t len);

GravityStatus gravity_url_domain_to_ascii(const char* utf8_domain,
                                          size_t len,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_ascii);
GravityStatus gravity_url_domain_to_unicode(const char* ascii_domain,
                                            size_t len,
                                            const GravityAllocator* allocator,
                                            GravityOwnedBuffer* out_utf8);

GravityUrlSearchParams* gravity_url_search_params_create(const char* query,
                                                         size_t len,
                                                         const GravityAllocator* allocator);
void gravity_url_search_params_destroy(GravityUrlSearchParams* params);
size_t gravity_url_search_params_count(const GravityUrlSearchParams* params);
GravityStrSpan gravity_url_search_params_name_at(const GravityUrlSearchParams* params, size_t idx);
GravityStrSpan gravity_url_search_params_value_at(const GravityUrlSearchParams* params, size_t idx);
bool gravity_url_search_params_get(const GravityUrlSearchParams* params,
                                   const char* name,
                                   size_t name_len,
                                   GravityStrSpan* out_value);
GravityStatus gravity_url_search_params_set(GravityUrlSearchParams* params,
                                            const char* name,
                                            size_t name_len,
                                            const char* value,
                                            size_t value_len);
GravityStatus gravity_url_search_params_append(GravityUrlSearchParams* params,
                                               const char* name,
                                               size_t name_len,
                                               const char* value,
                                               size_t value_len);
void gravity_url_search_params_delete(GravityUrlSearchParams* params,
                                      const char* name,
                                      size_t name_len);
GravityStatus gravity_url_search_params_to_string(const GravityUrlSearchParams* params,
                                                  const GravityAllocator* allocator,
                                                  GravityOwnedBuffer* out_str);

GravityStrSpan gravity_url_href(const GravityUrl* url);
GravityStrSpan gravity_url_scheme(const GravityUrl* url);
GravityStrSpan gravity_url_username(const GravityUrl* url);
GravityStrSpan gravity_url_password(const GravityUrl* url);
GravityStrSpan gravity_url_host(const GravityUrl* url);
GravityStrSpan gravity_url_hostname(const GravityUrl* url);
uint16_t gravity_url_port(const GravityUrl* url);
GravityStrSpan gravity_url_pathname(const GravityUrl* url);
GravityStrSpan gravity_url_search(const GravityUrl* url);
GravityStrSpan gravity_url_hash(const GravityUrl* url);
bool gravity_url_is_special(const GravityUrl* url);

GravityOrigin gravity_url_origin(const GravityUrl* url);
bool gravity_origin_same(const GravityOrigin* a, const GravityOrigin* b);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_URL_URL_H */
