#ifndef GRAVITY_ADAPTERS_NET_CURL_H
#define GRAVITY_ADAPTERS_NET_CURL_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"
#include "gravity/engine/ports.h"
#include "gravity/net/net.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum GravityNetCurlDefaults {
    GRAVITY_NET_CURL_DEFAULT_CONNECT_TIMEOUT_MS = 10000U,
    GRAVITY_NET_CURL_DEFAULT_TRANSFER_TIMEOUT_MS = 30000U,
    GRAVITY_NET_CURL_DEFAULT_MAX_RESPONSE_BYTES = 16U * 1024U * 1024U
};

typedef struct GravityNetCurlConfig {
    const GravityAllocator* allocator;
    uint32_t connect_timeout_ms;
    uint32_t transfer_timeout_ms;
    size_t max_response_bytes;
    bool verify_tls_peer;
    bool enable_http2;
    const char* user_agent;
    GravityTlsPinningPort tls_pinning_port;
} GravityNetCurlConfig;

typedef struct GravityNetCurlTransport GravityNetCurlTransport;

GravityNetCurlConfig gravity_net_curl_default_config(void);

GravityStatus gravity_net_curl_transport_create(const GravityNetCurlConfig* config,
                                                GravityNetCurlTransport** out_transport);
void gravity_net_curl_transport_destroy(GravityNetCurlTransport* transport);

GravityTransportPort gravity_net_curl_transport_port(GravityNetCurlTransport* transport);
const char* gravity_net_curl_backend_name(void);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_ADAPTERS_NET_CURL_H */
