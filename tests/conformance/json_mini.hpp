#ifndef GRAVITY_TEST_JSON_MINI_HPP
#define GRAVITY_TEST_JSON_MINI_HPP

#include <cctype>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace gravity_test {

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

struct JsonValue {
    std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> data;

    bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(data); }
    bool is_bool() const noexcept { return std::holds_alternative<bool>(data); }
    bool is_number() const noexcept { return std::holds_alternative<double>(data); }
    bool is_string() const noexcept { return std::holds_alternative<std::string>(data); }
    bool is_array() const noexcept { return std::holds_alternative<JsonArray>(data); }
    bool is_object() const noexcept { return std::holds_alternative<JsonObject>(data); }

    bool as_bool(bool def = false) const noexcept {
        return is_bool() ? std::get<bool>(data) : def;
    }
    double as_number(double def = 0.0) const noexcept {
        return is_number() ? std::get<double>(data) : def;
    }
    const std::string& as_string() const { return std::get<std::string>(data); }
    const JsonArray& as_array() const { return std::get<JsonArray>(data); }
    const JsonObject& as_object() const { return std::get<JsonObject>(data); }

    const JsonValue* find(const std::string& key) const {
        if (!is_object()) {
            return nullptr;
        }
        const auto& obj = as_object();
        const auto it = obj.find(key);
        return it != obj.end() ? &it->second : nullptr;
    }
};

class JsonParser {
public:
    static std::vector<uint32_t> decode_utf8_or_double_escaped(const std::string& raw, bool double_escaped) {
        std::vector<uint32_t> out;
        size_t i = 0U;
        while (i < raw.size()) {
            if (double_escaped && i + 5U < raw.size() && raw[i] == '\\' && raw[i + 1U] == 'u') {
                uint32_t cp = 0U;
                bool ok = true;
                for (size_t k = 0U; k < 4U; ++k) {
                    const char ch = raw[i + 2U + k];
                    cp <<= 4U;
                    if (ch >= '0' && ch <= '9') cp |= static_cast<uint32_t>(ch - '0');
                    else if (ch >= 'a' && ch <= 'f') cp |= static_cast<uint32_t>(10 + ch - 'a');
                    else if (ch >= 'A' && ch <= 'F') cp |= static_cast<uint32_t>(10 + ch - 'A');
                    else { ok = false; break; }
                }
                if (ok) {
                    out.push_back(cp);
                    i += 6U;
                    continue;
                }
            }
            const uint8_t b = static_cast<uint8_t>(raw[i]);
            if (b < 0x80U) {
                out.push_back(b);
                i += 1U;
            } else if ((b & 0xE0U) == 0xC0U && i + 1U < raw.size()) {
                out.push_back(((b & 0x1FU) << 6U) | (static_cast<uint8_t>(raw[i + 1U]) & 0x3FU));
                i += 2U;
            } else if ((b & 0xF0U) == 0xE0U && i + 2U < raw.size()) {
                out.push_back(((b & 0x0FU) << 12U) |
                              ((static_cast<uint8_t>(raw[i + 1U]) & 0x3FU) << 6U) |
                              (static_cast<uint8_t>(raw[i + 2U]) & 0x3FU));
                i += 3U;
            } else if ((b & 0xF8U) == 0xF0U && i + 3U < raw.size()) {
                out.push_back(((b & 0x07U) << 18U) |
                              ((static_cast<uint8_t>(raw[i + 1U]) & 0x3FU) << 12U) |
                              ((static_cast<uint8_t>(raw[i + 2U]) & 0x3FU) << 6U) |
                              (static_cast<uint8_t>(raw[i + 3U]) & 0x3FU));
                i += 4U;
            } else {
                out.push_back(0xFFFDU);
                i += 1U;
            }
        }
        return out;
    }

    static std::string encode_wtf8(const std::vector<uint32_t>& cps) {
        std::string s;
        for (uint32_t cp : cps) {
            if (cp <= 0x7FU) {
                s.push_back(static_cast<char>(cp));
            } else if (cp <= 0x7FFU) {
                s.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
                s.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
            } else if (cp <= 0xFFFFU) {
                s.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
                s.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
                s.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
            } else {
                s.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
                s.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
                s.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
                s.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
            }
        }
        return s;
    }

    explicit JsonParser(const std::string& src) : src_(src) {}

    JsonValue parse() {
        skip_ws();
        return parse_value();
    }

private:
    const std::string& src_;
    size_t pos_ = 0U;

    void skip_ws() noexcept {
        while (pos_ < src_.size() &&
               (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n')) {
            ++pos_;
        }
    }

    char peek() const {
        if (pos_ >= src_.size()) {
            throw std::runtime_error("Unexpected EOF in JSON");
        }
        return src_[pos_];
    }

    char next() {
        const char ch = peek();
        ++pos_;
        return ch;
    }

    uint32_t parse_hex4() {
        uint32_t val = 0U;
        for (int i = 0; i < 4; ++i) {
            const char c = next();
            val <<= 4U;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(10 + c - 'A');
            else throw std::runtime_error("Invalid hex in JSON \\u escape");
        }
        return val;
    }

    void append_wtf8_cp(std::string& dst, uint32_t cp) {
        if (cp <= 0x7FU) {
            dst.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFU) {
            dst.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
            dst.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp <= 0xFFFFU) {
            dst.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
            dst.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            dst.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            dst.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
            dst.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
            dst.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            dst.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }

    std::string parse_string() {
        if (next() != '"') throw std::runtime_error("Expected '\"'");
        std::string out;
        while (true) {
            const char c = next();
            if (c == '"') break;
            if (c == '\\') {
                const char esc = next();
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t u1 = parse_hex4();
                        if (u1 >= 0xD800U && u1 <= 0xDBFFU && pos_ + 2U <= src_.size() &&
                            src_[pos_] == '\\' && src_[pos_ + 1U] == 'u') {
                            const size_t saved = pos_;
                            pos_ += 2U;
                            const uint32_t u2 = parse_hex4();
                            if (u2 >= 0xDC00U && u2 <= 0xDFFFU) {
                                const uint32_t cp = 0x10000U + (((u1 - 0xD800U) << 10U) | (u2 - 0xDC00U));
                                append_wtf8_cp(out, cp);
                                break;
                            }
                            pos_ = saved;
                        }
                        append_wtf8_cp(out, u1);
                        break;
                    }
                    default: throw std::runtime_error("Invalid JSON escape");
                }
            } else {
                out.push_back(c);
            }
        }
        return out;
    }

    JsonValue parse_value() {
        skip_ws();
        const char c = peek();
        if (c == '"') return JsonValue{parse_string()};
        if (c == '{') {
            next();
            JsonObject obj;
            skip_ws();
            if (peek() == '}') { next(); return JsonValue{std::move(obj)}; }
            while (true) {
                skip_ws();
                std::string key = parse_string();
                skip_ws();
                if (next() != ':') throw std::runtime_error("Expected ':'");
                obj.emplace(std::move(key), parse_value());
                skip_ws();
                const char sep = next();
                if (sep == '}') break;
                if (sep != ',') throw std::runtime_error("Expected ',' or '}'");
            }
            return JsonValue{std::move(obj)};
        }
        if (c == '[') {
            next();
            JsonArray arr;
            skip_ws();
            if (peek() == ']') { next(); return JsonValue{std::move(arr)}; }
            while (true) {
                arr.push_back(parse_value());
                skip_ws();
                const char sep = next();
                if (sep == ']') break;
                if (sep != ',') throw std::runtime_error("Expected ',' or ']'");
            }
            return JsonValue{std::move(arr)};
        }
        if (c == 't') { pos_ += 4U; return JsonValue{true}; }
        if (c == 'f') { pos_ += 5U; return JsonValue{false}; }
        if (c == 'n') { pos_ += 4U; return JsonValue{nullptr}; }
        size_t start = pos_;
        if (c == '-') ++pos_;
        while (pos_ < src_.size() &&
               (std::isdigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '.' ||
                src_[pos_] == 'e' || src_[pos_] == 'E' || src_[pos_] == '+' || src_[pos_] == '-')) {
            ++pos_;
        }
        return JsonValue{std::stod(src_.substr(start, pos_ - start))};
    }
};

} /* namespace gravity_test */

#endif /* GRAVITY_TEST_JSON_MINI_HPP */
