#include "tree_state.hpp"

#include <cstring>

namespace gravity::html_internal {

namespace {

bool ascii_ci_eq(std::string_view a, std::string_view b_lower) noexcept {
    if (a.size() != b_lower.size()) {
        return false;
    }
    for (size_t i = 0U; i < a.size(); ++i) {
        char ch = a[i];
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch + ('a' - 'A'));
        }
        if (ch != b_lower[i]) {
            return false;
        }
    }
    return true;
}

bool ascii_ci_starts_with(std::string_view a, std::string_view prefix_lower) noexcept {
    if (a.size() < prefix_lower.size()) {
        return false;
    }
    return ascii_ci_eq(a.substr(0U, prefix_lower.size()), prefix_lower);
}

} /* namespace */

GravityQuirksMode compute_doctype_quirks(GravityStrSpan name,
                                         bool has_public_id,
                                         GravityStrSpan public_id,
                                         bool has_system_id,
                                         GravityStrSpan system_id,
                                         bool force_quirks) noexcept {
    if (force_quirks) {
        return GRAVITY_QUIRKS_YES;
    }
    const std::string_view nm =
        name.data != nullptr ? std::string_view(name.data, name.length) : std::string_view{};
    if (!ascii_ci_eq(nm, "html")) {
        return GRAVITY_QUIRKS_YES;
    }

    const std::string_view pub =
        (has_public_id && public_id.data != nullptr)
            ? std::string_view(public_id.data, public_id.length)
            : std::string_view{};
    const std::string_view sys =
        (has_system_id && system_id.data != nullptr)
            ? std::string_view(system_id.data, system_id.length)
            : std::string_view{};

    if (has_system_id &&
        ascii_ci_eq(sys, "http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd")) {
        return GRAVITY_QUIRKS_YES;
    }

    if (has_public_id) {
        if (ascii_ci_eq(pub, "-//w3o//dtd w3 html strict 3.0//en//") ||
            ascii_ci_eq(pub, "-/w3c/dtd html 4.0 transitional/en") ||
            ascii_ci_eq(pub, "html")) {
            return GRAVITY_QUIRKS_YES;
        }
        if (ascii_ci_starts_with(pub, "+//silmaril//dtd html pro v0r11 19970101//") ||
            ascii_ci_starts_with(pub, "-//advasoft ltd//dtd html 3.0 aswedit + extensions//") ||
            ascii_ci_starts_with(pub, "-//as//dtd html 3.0 aswedit + extensions//") ||
            ascii_ci_starts_with(pub, "-//ietf//dtd html") ||
            ascii_ci_starts_with(pub, "-//metrius//dtd metrius presentational//") ||
            ascii_ci_starts_with(pub, "-//microsoft//dtd internet explorer") ||
            ascii_ci_starts_with(pub, "-//netscape comm. corp.//dtd") ||
            ascii_ci_starts_with(pub, "-//novell//dtd novell html") ||
            ascii_ci_starts_with(pub, "-//o'reilly and associates//dtd html") ||
            ascii_ci_starts_with(pub, "-//softquad") ||
            ascii_ci_starts_with(pub, "-//spyglass//dtd html 2.0 extended//") ||
            ascii_ci_starts_with(pub, "-//sq//dtd html 2.0 hotmetal") ||
            ascii_ci_starts_with(pub, "-//sun microsystems corp.//dtd hotjava") ||
            ascii_ci_starts_with(pub, "-//w3c//dtd html 3") ||
            ascii_ci_starts_with(pub, "-//w3c//dtd html 4.0 frameset//") ||
            ascii_ci_starts_with(pub, "-//w3c//dtd html 4.0 transitional//") ||
            ascii_ci_starts_with(pub, "-//w3c//dtd html experimental") ||
            ascii_ci_starts_with(pub, "-//w3c//dtd w3 html//") ||
            ascii_ci_starts_with(pub, "-//webtechs//dtd mozilla html") ||
            ascii_ci_starts_with(pub, "-//w3c//dtd w3c html//")) {
            return GRAVITY_QUIRKS_YES;
        }
        if (ascii_ci_starts_with(pub, "-//w3c//dtd html 4.01 frameset//") ||
            ascii_ci_starts_with(pub, "-//w3c//dtd html 4.01 transitional//")) {
            return has_system_id ? GRAVITY_QUIRKS_LIMITED : GRAVITY_QUIRKS_YES;
        }
        if (ascii_ci_starts_with(pub, "-//w3c//dtd xhtml 1.0 frameset//") ||
            ascii_ci_starts_with(pub, "-//w3c//dtd xhtml 1.0 transitional//")) {
            return has_system_id ? GRAVITY_QUIRKS_LIMITED : GRAVITY_QUIRKS_NO;
        }
    }
    return GRAVITY_QUIRKS_NO;
}

} /* namespace gravity::html_internal */
