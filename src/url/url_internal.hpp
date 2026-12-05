#ifndef GRAVITY_URL_INTERNAL_HPP
#define GRAVITY_URL_INTERNAL_HPP

#include <string>
#include <string_view>

namespace gravity::url_internal {

bool domain_to_ascii_string(std::string_view utf8_domain, std::string& out_ascii);
bool domain_to_unicode_string(std::string_view ascii_domain, std::string& out_utf8);
bool is_windows_drive_letter_segment(std::string_view seg) noexcept;

} /* namespace gravity::url_internal */

#endif /* GRAVITY_URL_INTERNAL_HPP */
