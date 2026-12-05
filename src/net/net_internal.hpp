#ifndef GRAVITY_NET_INTERNAL_HPP
#define GRAVITY_NET_INTERNAL_HPP

#include "gravity/core/clock.h"
#include "gravity/net/net.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gravity::net_internal {

struct StoredHeader {
    std::string name;
    std::string value;
};

struct CachedHttpEntry {
    uint16_t status_code = 0U;
    std::vector<StoredHeader> headers;
    std::vector<uint8_t> body;
    int64_t stored_epoch_sec = 0;
    int64_t date_epoch_sec = 0;
    int64_t initial_age_sec = 0;
    int64_t max_age_sec = 0;
    int64_t expires_epoch_sec = 0;
    bool has_date = false;
    bool has_max_age = false;
    bool has_expires = false;
    bool no_cache = false;
    bool must_revalidate = false;
    bool nosniff = false;
    std::string etag;
    std::string last_modified;
    std::vector<std::pair<std::string, std::string>> vary_headers;
};

/* Shared string & header helpers (security_policy.cpp) */
std::string ascii_lower(std::string_view s);
std::string trim_ws(std::string_view s);
bool find_header_ci(const std::vector<StoredHeader>& headers,
                    std::string_view name_lower,
                    std::string* out_val);
bool contains_token_ci(std::string_view header_val, std::string_view token_lower);
bool parse_http_date_sec(std::string_view s, int64_t* out_epoch_sec) noexcept;
int64_t effective_now_epoch_sec(const GravityClockPort* clock) noexcept;

/* Crypto & CORS helpers (security_policy.cpp) */
bool is_cors_safelisted_response_header(std::string_view name_lower) noexcept;
bool cors_allows_preflight_response(const GravityOrigin* request_origin,
                                    const GravityUrl* target_url,
                                    GravityCredentialsMode credentials,
                                    GravityHttpMethod method,
                                    const std::vector<std::string>& req_unsafe_headers,
                                    uint16_t status_code,
                                    const std::vector<StoredHeader>& resp_headers,
                                    int64_t* out_max_age_sec);

/* Cache helpers (cookie_cache.cpp) */
bool cache_lookup_match(const GravityHttpCache* cache,
                        const GravityUrl* url,
                        const std::vector<StoredHeader>& req_headers,
                        const GravityClockPort* clock,
                        const CachedHttpEntry** out_entry,
                        bool* out_needs_revalidation) noexcept;

void cache_store_response(GravityHttpCache* cache,
                          const GravityUrl* url,
                          uint16_t status_code,
                          const std::vector<StoredHeader>& req_headers,
                          const std::vector<StoredHeader>& resp_headers,
                          const std::vector<uint8_t>& body,
                          const GravityClockPort* clock);

bool cache_merge_not_modified(GravityHttpCache* cache,
                              const GravityUrl* url,
                              const std::vector<StoredHeader>& not_modified_headers,
                              const GravityClockPort* clock,
                              CachedHttpEntry* out_merged);

/* Preflight cache helpers (cookie_cache.cpp) */
bool preflight_cache_lookup(const GravityPreflightCache* pcache,
                            const GravityOrigin* origin,
                            const GravityUrl* url,
                            GravityCredentialsMode credentials,
                            GravityHttpMethod method,
                            const std::vector<std::string>& unsafe_headers,
                            int64_t now_epoch_sec) noexcept;

void preflight_cache_store(GravityPreflightCache* pcache,
                           const GravityOrigin* origin,
                           const GravityUrl* url,
                           GravityCredentialsMode credentials,
                           const std::vector<StoredHeader>& resp_headers,
                           int64_t ttl_sec,
                           int64_t now_epoch_sec);

} /* namespace gravity::net_internal */

#endif /* GRAVITY_NET_INTERNAL_HPP */
