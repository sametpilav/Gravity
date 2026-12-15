#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <cmath>
#include <cstdlib>

namespace gravity::css_internal {
namespace {

constexpr uint32_t kUtf8OneByteLimit = 0x80U;
constexpr uint32_t kUtf8TwoByteLimit = 0x800U;
constexpr uint32_t kUtf8ThreeByteLimit = 0x10000U;
constexpr uint32_t kUtf8Lead2 = 0xC0U;
constexpr uint32_t kUtf8Lead3 = 0xE0U;
constexpr uint32_t kUtf8Lead4 = 0xF0U;
constexpr uint32_t kUtf8ContMask = 0x3FU;
constexpr uint32_t kUtf8ContPrefix = 0x80U;
constexpr size_t kShift18 = 18U;
constexpr size_t kShift12 = 12U;
constexpr size_t kShift6 = 6U;
constexpr uint32_t kHexBitShift = 4U;
constexpr double kExponentBase = 10.0;
constexpr std::string_view kCdataOpen = "<![CDATA[";
constexpr std::string_view kCdataClose = "]]>";

bool is_ws(uint8_t c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

bool is_digit(uint8_t c) noexcept {
    return c >= '0' && c <= '9';
}

bool is_hex(uint8_t c) noexcept {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool is_letter(uint8_t c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_non_ascii(uint8_t c) noexcept {
    return c >= kUtf8OneByteLimit;
}

bool is_ident_start_byte(uint8_t c) noexcept {
    return is_letter(c) || is_non_ascii(c) || c == '_';
}

bool is_ident_byte(uint8_t c) noexcept {
    return is_ident_start_byte(c) || is_digit(c) || c == '-';
}

void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp == 0U || (cp >= GRAVITY_UNICODE_SURROGATE_MIN && cp <= GRAVITY_UNICODE_SURROGATE_MAX) ||
        cp > GRAVITY_UNICODE_MAX_CODE_POINT) {
        cp = GRAVITY_UNICODE_REPLACEMENT;
    }
    if (cp < kUtf8OneByteLimit) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < kUtf8TwoByteLimit) {
        out.push_back(static_cast<char>(kUtf8Lead2 | (cp >> kShift6)));
        out.push_back(static_cast<char>(kUtf8ContPrefix | (cp & kUtf8ContMask)));
    } else if (cp < kUtf8ThreeByteLimit) {
        out.push_back(static_cast<char>(kUtf8Lead3 | (cp >> kShift12)));
        out.push_back(static_cast<char>(kUtf8ContPrefix | ((cp >> kShift6) & kUtf8ContMask)));
        out.push_back(static_cast<char>(kUtf8ContPrefix | (cp & kUtf8ContMask)));
    } else {
        out.push_back(static_cast<char>(kUtf8Lead4 | (cp >> kShift18)));
        out.push_back(static_cast<char>(kUtf8ContPrefix | ((cp >> kShift12) & kUtf8ContMask)));
        out.push_back(static_cast<char>(kUtf8ContPrefix | ((cp >> kShift6) & kUtf8ContMask)));
        out.push_back(static_cast<char>(kUtf8ContPrefix | (cp & kUtf8ContMask)));
    }
}

uint8_t peek_at(std::string_view input, size_t idx) noexcept {
    if (idx >= input.size()) {
        return '\0';
    }
    const char ch = input[idx];
    return ch == '\0' ? '\0' : static_cast<uint8_t>(ch);
}

bool is_valid_escape_at(std::string_view input, size_t pos) noexcept {
    if (peek_at(input, pos) != '\\') {
        return false;
    }
    const uint8_t next = peek_at(input, pos + 1U);
    return next != '\n' && next != '\r' && next != '\f';
}

bool starts_ident_sequence(std::string_view input, size_t pos) noexcept {
    const uint8_t c0 = peek_at(input, pos);
    if (c0 == '-') {
        const uint8_t c1 = peek_at(input, pos + 1U);
        return is_ident_start_byte(c1) || c1 == '-' || is_valid_escape_at(input, pos + 1U);
    }
    if (is_ident_start_byte(c0)) {
        return true;
    }
    if (c0 == '\\') {
        return is_valid_escape_at(input, pos);
    }
    return false;
}

bool starts_number_at(std::string_view input, size_t pos) noexcept {
    const uint8_t c0 = peek_at(input, pos);
    if (c0 == '+' || c0 == '-') {
        const uint8_t c1 = peek_at(input, pos + 1U);
        if (is_digit(c1)) {
            return true;
        }
        return c1 == '.' && is_digit(peek_at(input, pos + 2U));
    }
    if (c0 == '.') {
        return is_digit(peek_at(input, pos + 1U));
    }
    return is_digit(c0);
}

std::string consume_escaped_codepoint(std::string_view input, size_t& pos) {
    /* Assumes caller already verified input[pos] == '\\' */
    ++pos;
    if (pos >= input.size()) {
        return "\xEF\xBF\xBD";
    }
    std::string result;
    const uint8_t c = peek_at(input, pos);
    if (is_hex(c)) {
        uint32_t cp = 0U;
        size_t hex_count = 0U;
        while (pos < input.size() && hex_count < GRAVITY_CSS_ESCAPE_MAX_HEX_DIGITS &&
               is_hex(peek_at(input, pos))) {
            const uint8_t h = peek_at(input, pos);
            const uint32_t d = is_digit(h) ? static_cast<uint32_t>(h - '0')
                                           : (h >= 'a' ? static_cast<uint32_t>(h - 'a' + GRAVITY_RADIX_DECIMAL)
                                                       : static_cast<uint32_t>(h - 'A' + GRAVITY_RADIX_DECIMAL));
            cp = (cp << kHexBitShift) | d;
            ++pos;
            ++hex_count;
        }
        if (pos < input.size() && is_ws(peek_at(input, pos))) {
            if (peek_at(input, pos) == '\r' && peek_at(input, pos + 1U) == '\n') {
                pos += 2U;
            } else {
                ++pos;
            }
        }
        append_utf8_cp(result, cp);
        return result;
    }
    if (c == '\0') {
        ++pos;
        append_utf8_cp(result, GRAVITY_UNICODE_REPLACEMENT);
        return result;
    }
    result.push_back(static_cast<char>(c));
    ++pos;
    return result;
}

std::string consume_ident_sequence(std::string_view input, size_t& pos) {
    std::string out;
    while (pos < input.size()) {
        const uint8_t c = peek_at(input, pos);
        if (is_ident_byte(c)) {
            out.push_back(static_cast<char>(c));
            ++pos;
        } else if (is_valid_escape_at(input, pos)) {
            out.append(consume_escaped_codepoint(input, pos));
        } else {
            break;
        }
    }
    return out;
}

double consume_number(std::string_view input, size_t& pos, std::string& raw, bool& is_int) {
    is_int = true;
    raw.clear();
    if (peek_at(input, pos) == '+' || peek_at(input, pos) == '-') {
        raw.push_back(input[pos++]);
    }
    while (pos < input.size() && is_digit(peek_at(input, pos))) {
        raw.push_back(input[pos++]);
    }
    if (peek_at(input, pos) == '.' && is_digit(peek_at(input, pos + 1U))) {
        is_int = false;
        raw.push_back(input[pos++]);
        while (pos < input.size() && is_digit(peek_at(input, pos))) {
            raw.push_back(input[pos++]);
        }
    }
    if ((peek_at(input, pos) == 'e' || peek_at(input, pos) == 'E')) {
        const uint8_t after = peek_at(input, pos + 1U);
        const bool has_exp =
            is_digit(after) ||
            ((after == '+' || after == '-') && is_digit(peek_at(input, pos + 2U)));
        if (has_exp) {
            is_int = false;
            raw.push_back(input[pos++]);
            if (peek_at(input, pos) == '+' || peek_at(input, pos) == '-') {
                raw.push_back(input[pos++]);
            }
            while (pos < input.size() && is_digit(peek_at(input, pos))) {
                raw.push_back(input[pos++]);
            }
        }
    }
    char* endptr = nullptr;
    const double val = std::strtod(raw.c_str(), &endptr);
    (void)kExponentBase;
    return val;
}

Token consume_string_token(std::string_view input, size_t& pos, uint8_t quote) {
    Token tok;
    tok.kind = TokenKind::String;
    tok.delim = static_cast<char>(quote);
    ++pos;
    while (pos < input.size()) {
        const uint8_t c = peek_at(input, pos);
        if (c == quote) {
            ++pos;
            return tok;
        }
        if (c == '\n' || c == '\r' || c == '\f') {
            tok.kind = TokenKind::BadString;
            tok.text.clear();
            return tok;
        }
        if (c == '\\') {
            const uint8_t next = peek_at(input, pos + 1U);
            if (next == '\0') {
                ++pos;
            } else if (next == '\n' || next == '\r' || next == '\f') {
                pos += 2U;
                if (next == '\r' && peek_at(input, pos) == '\n') {
                    ++pos;
                }
            } else {
                tok.text.append(consume_escaped_codepoint(input, pos));
            }
        } else {
            tok.text.push_back(static_cast<char>(c));
            ++pos;
        }
    }
    return tok;
}

void skip_comments(std::string_view input, size_t& pos) {
    while (pos + 1U < input.size() && input[pos] == '/' && input[pos + 1U] == '*') {
        pos += 2U;
        while (pos < input.size()) {
            if (pos + 1U < input.size() && input[pos] == '*' && input[pos + 1U] == '/') {
                pos += 2U;
                break;
            }
            ++pos;
        }
    }
}

Token consume_ident_like(std::string_view input, size_t& pos) {
    std::string ident = consume_ident_sequence(input, pos);
    if (peek_at(input, pos) == '(') {
        ++pos;
        Token tok;
        tok.kind = TokenKind::Function;
        tok.text = std::move(ident);
        if (ascii_lower(tok.text) == "url") {
            size_t look = pos;
            while (look < input.size() && is_ws(peek_at(input, look))) {
                ++look;
            }
            const uint8_t next = peek_at(input, look);
            if (next != '"' && next != '\'' && next != '\0') {
                pos = look;
                tok.kind = TokenKind::Url;
                tok.text.clear();
                while (pos < input.size()) {
                    const uint8_t u = peek_at(input, pos);
                    if (u == ')') {
                        ++pos;
                        return tok;
                    }
                    if (is_ws(u)) {
                        while (pos < input.size() && is_ws(peek_at(input, pos))) {
                            ++pos;
                        }
                        if (peek_at(input, pos) == ')') {
                            ++pos;
                            return tok;
                        }
                        tok.kind = TokenKind::BadUrl;
                        return tok;
                    }
                    if (u == '\\' && is_valid_escape_at(input, pos)) {
                        tok.text.append(consume_escaped_codepoint(input, pos));
                    } else {
                        tok.text.push_back(static_cast<char>(u));
                        ++pos;
                    }
                }
                return tok;
            }
        }
        return tok;
    }
    Token tok;
    tok.kind = TokenKind::Ident;
    tok.text = std::move(ident);
    return tok;
}

} /* namespace */

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch + ('a' - 'A'));
        }
    }
    return out;
}

std::string trim_ascii_ws(std::string_view s) {
    size_t start = 0U;
    size_t end = s.size();
    while (start < end && is_ws(static_cast<uint8_t>(s[start]))) {
        ++start;
    }
    while (end > start && is_ws(static_cast<uint8_t>(s[end - 1U]))) {
        --end;
    }
    return std::string(s.substr(start, end - start));
}

void tokenize_css(std::string_view raw_input, std::vector<Token>& out_tokens) {
    out_tokens.clear();
    std::string nul_sanitized;
    std::string_view input = raw_input;
    if (raw_input.find('\0') != std::string_view::npos) {
        nul_sanitized.reserve(raw_input.size() + 8U);
        for (const char ch : raw_input) {
            if (ch == '\0') {
                nul_sanitized.append("\xEF\xBF\xBD");
            } else {
                nul_sanitized.push_back(ch);
            }
        }
        input = nul_sanitized;
    }
    size_t pos = 0U;
    while (pos < input.size()) {
        skip_comments(input, pos);
        if (pos >= input.size()) {
            break;
        }
        const uint8_t c = peek_at(input, pos);
        if (is_ws(c)) {
            while (pos < input.size() && is_ws(peek_at(input, pos))) {
                ++pos;
            }
            Token tok;
            tok.kind = TokenKind::Whitespace;
            tok.text = " ";
            out_tokens.push_back(std::move(tok));
            continue;
        }
        if (c == '"' || c == '\'') {
            out_tokens.push_back(consume_string_token(input, pos, c));
            continue;
        }
        if (c == '#') {
            ++pos;
            if (is_ident_byte(peek_at(input, pos)) || is_valid_escape_at(input, pos)) {
                Token tok;
                tok.kind = TokenKind::Hash;
                tok.hash_is_id = starts_ident_sequence(input, pos);
                tok.text = consume_ident_sequence(input, pos);
                out_tokens.push_back(std::move(tok));
            } else {
                Token tok;
                tok.kind = TokenKind::Delim;
                tok.delim = '#';
                tok.text = "#";
                out_tokens.push_back(std::move(tok));
            }
            continue;
        }
        if (c == '(') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::LeftParen, "(", {}, 0.0, false, false, '('});
            continue;
        }
        if (c == ')') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, ')'});
            continue;
        }
        if (c == ',') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::Comma, ",", {}, 0.0, false, false, ','});
            continue;
        }
        if (c == ':') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::Colon, ":", {}, 0.0, false, false, ':'});
            continue;
        }
        if (c == ';') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::Semicolon, ";", {}, 0.0, false, false, ';'});
            continue;
        }
        if (c == '[') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::LeftSquare, "[", {}, 0.0, false, false, '['});
            continue;
        }
        if (c == ']') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::RightSquare, "]", {}, 0.0, false, false, ']'});
            continue;
        }
        if (c == '{') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::LeftCurly, "{", {}, 0.0, false, false, '{'});
            continue;
        }
        if (c == '}') {
            ++pos;
            out_tokens.push_back(Token{TokenKind::RightCurly, "}", {}, 0.0, false, false, '}'});
            continue;
        }
        if (starts_number_at(input, pos)) {
            Token tok;
            tok.number_value = consume_number(input, pos, tok.text, tok.number_is_int);
            if (starts_ident_sequence(input, pos)) {
                tok.kind = TokenKind::Dimension;
                tok.unit = consume_ident_sequence(input, pos);
            } else if (peek_at(input, pos) == '%') {
                ++pos;
                tok.kind = TokenKind::Percentage;
                tok.unit = "%";
            } else {
                tok.kind = TokenKind::Number;
            }
            out_tokens.push_back(std::move(tok));
            continue;
        }
        if (c == '@' && starts_ident_sequence(input, pos + 1U)) {
            ++pos;
            Token tok;
            tok.kind = TokenKind::AtKeyword;
            tok.text = consume_ident_sequence(input, pos);
            out_tokens.push_back(std::move(tok));
            continue;
        }
        if (c == '<' && input.substr(pos).starts_with(kCdataOpen)) {
            pos += kCdataOpen.size();
            continue;
        }
        if (c == ']' && input.substr(pos).starts_with(kCdataClose)) {
            pos += kCdataClose.size();
            continue;
        }
        if (c == '<' && input.substr(pos).starts_with("<!--")) {
            pos += 4U;
            out_tokens.push_back(Token{TokenKind::Cdo, "<!--", {}, 0.0, false, false, '<'});
            continue;
        }
        if (c == '-' && input.substr(pos).starts_with("-->")) {
            pos += 3U;
            out_tokens.push_back(Token{TokenKind::Cdc, "-->", {}, 0.0, false, false, '-'});
            continue;
        }
        if (starts_ident_sequence(input, pos)) {
            out_tokens.push_back(consume_ident_like(input, pos));
            continue;
        }
        if (c == '\\' && is_valid_escape_at(input, pos)) {
            Token tok;
            tok.kind = TokenKind::Ident;
            tok.text = consume_ident_sequence(input, pos);
            out_tokens.push_back(std::move(tok));
            continue;
        }
        Token tok;
        tok.kind = TokenKind::Delim;
        tok.delim = static_cast<char>(c);
        tok.text.push_back(tok.delim);
        ++pos;
        out_tokens.push_back(std::move(tok));
    }
    out_tokens.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
}

} /* namespace gravity::css_internal */
