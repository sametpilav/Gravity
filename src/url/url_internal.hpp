#ifndef GRAVITY_URL_INTERNAL_HPP
#define GRAVITY_URL_INTERNAL_HPP

#include <string>
#include <string_view>

struct GravityUrl;
struct GravityUrlSearchParams;
struct GravityAllocator;

namespace gravity::url_internal {

bool domain_to_ascii_string(std::string_view utf8_domain, std::string& out_ascii);
bool domain_to_unicode_string(std::string_view ascii_domain, std::string& out_utf8);
bool is_windows_drive_letter_segment(std::string_view seg) noexcept;
std::string url_get_query_string(const GravityUrl* url);
void url_apply_search_params_string(GravityUrl* url, std::string_view serialized_query);
void url_params_sync_from_query(GravityUrlSearchParams* params, std::string_view raw_query);
GravityUrlSearchParams* url_params_create_linked(GravityUrl* owner, const GravityAllocator* alloc);
void url_params_destroy_owned(GravityUrlSearchParams* params);

} /* namespace gravity::url_internal */

#endif /* GRAVITY_URL_INTERNAL_HPP */
