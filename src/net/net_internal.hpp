#ifndef GRAVITY_NET_INTERNAL_HPP
#define GRAVITY_NET_INTERNAL_HPP

#include "gravity/net/net.h"

#include <string>
#include <vector>

namespace gravity::net_internal {

struct StoredHeader {
    std::string name;
    std::string value;
};

struct CachedHttpEntry {
    uint16_t status_code = GRAVITY_HTTP_STATUS_OK;
    std::vector<StoredHeader> headers;
    std::vector<uint8_t> body;
    std::string etag;
    bool requires_revalidation = false;
};

bool cache_lookup(const GravityHttpCache* cache,
                  const GravityUrl* url,
                  const CachedHttpEntry** out_entry) noexcept;

void cache_store_response(GravityHttpCache* cache,
                          const GravityUrl* url,
                          uint16_t status_code,
                          const std::vector<StoredHeader>& headers,
                          const std::vector<uint8_t>& body);

} /* namespace gravity::net_internal */

#endif /* GRAVITY_NET_INTERNAL_HPP */
