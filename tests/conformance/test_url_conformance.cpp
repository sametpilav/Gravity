#include "gravity/gravity.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace {

struct JsonVal;
using JsonArray = std::vector<JsonVal>;
using JsonObject = std::unordered_map<std::string, JsonVal>;
struct JsonVal {
    std::variant<std::nullptr_t, bool, std::string, JsonArray, JsonObject> v{nullptr};
};

class MiniJsonParser {
public:
    explicit MiniJsonParser(std::string_view src) noexcept : s_(src) {}

    bool parse(JsonVal& out) {
        skip_ws();
        return parse_val(out);
    }

private:
    std::string_view s_;
    size_t pos_ = 0U;

    void skip_ws() noexcept {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) {
            ++pos_;
        }
    }

    static void append_utf8(std::string& dst, uint32_t cp) {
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

    bool parse_hex4(uint32_t& out) noexcept {
        if (pos_ + 4U > s_.size()) return false;
        out = 0U;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            out <<= 4U;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(10 + (c - 'A'));
            else return false;
        }
        return true;
    }

    bool parse_str(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                const char e = s_[pos_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t u1 = 0U;
                        if (!parse_hex4(u1)) return false;
                        if (u1 >= 0xD800U && u1 <= 0xDBFFU && pos_ + 6U <= s_.size() &&
                            s_[pos_] == '\\' && s_[pos_ + 1U] == 'u') {
                            pos_ += 2U;
                            uint32_t u2 = 0U;
                            if (!parse_hex4(u2)) return false;
                            const uint32_t full = 0x10000U + (((u1 - 0xD800U) << 10U) | (u2 - 0xDC00U));
                            append_utf8(out, full);
                        } else if (u1 >= 0xD800U && u1 <= 0xDFFFU) {
                            /* Lone surrogate escaped in JSON */
                            append_utf8(out, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
                        } else {
                            append_utf8(out, u1);
                        }
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_val(JsonVal& out) {
        skip_ws();
        if (pos_ >= s_.size()) return false;
        const char ch = s_[pos_];
        if (ch == '"') {
            std::string str;
            if (!parse_str(str)) return false;
            out.v = std::move(str);
            return true;
        }
        if (ch == '[') {
            ++pos_;
            JsonArray arr;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; out.v = std::move(arr); return true; }
            while (pos_ < s_.size()) {
                JsonVal elem;
                if (!parse_val(elem)) return false;
                arr.push_back(std::move(elem));
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; out.v = std::move(arr); return true; }
                return false;
            }
            return false;
        }
        if (ch == '{') {
            ++pos_;
            JsonObject obj;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; out.v = std::move(obj); return true; }
            while (pos_ < s_.size()) {
                skip_ws();
                std::string k;
                if (!parse_str(k)) return false;
                skip_ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') return false;
                ++pos_;
                JsonVal val;
                if (!parse_val(val)) return false;
                obj[std::move(k)] = std::move(val);
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; out.v = std::move(obj); return true; }
                return false;
            }
            return false;
        }
        if (s_.substr(pos_).starts_with("true")) { pos_ += 4U; out.v = true; return true; }
        if (s_.substr(pos_).starts_with("false")) { pos_ += 5U; out.v = false; return true; }
        if (s_.substr(pos_).starts_with("null")) { pos_ += 4U; out.v = nullptr; return true; }
        return false;
    }
};

std::string span_str(GravityStrSpan sp) {
    return sp.data != nullptr ? std::string(sp.data, sp.length) : std::string{};
}

} /* namespace */

int main() {
    namespace fs = std::filesystem;
    const fs::path wpt_url_path = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" /
                                  "url" / "resources" / "urltestdata.json";
    if (!fs::exists(wpt_url_path)) {
        std::fprintf(stderr, "Missing WPT urltestdata.json\n");
        return 1;
    }

    std::ifstream ifs(wpt_url_path, std::ios::binary);
    const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    JsonVal root;
    if (!MiniJsonParser(raw).parse(root) || !std::holds_alternative<JsonArray>(root.v)) {
        std::fprintf(stderr, "Failed to parse urltestdata.json\n");
        return 1;
    }

    size_t total = 0U;
    size_t passed = 0U;
    size_t printed = 0U;
    for (const JsonVal& item : std::get<JsonArray>(root.v)) {
        if (!std::holds_alternative<JsonObject>(item.v)) continue;
        const JsonObject& obj = std::get<JsonObject>(item.v);

        auto input_it = obj.find("input");
        if (input_it == obj.end() || !std::holds_alternative<std::string>(input_it->second.v)) continue;
        const std::string& input = std::get<std::string>(input_it->second.v);

        GravityUrl* base_url = nullptr;
        auto base_it = obj.find("base");
        if (base_it != obj.end() && std::holds_alternative<std::string>(base_it->second.v)) {
            const std::string& base_s = std::get<std::string>(base_it->second.v);
            gravity_url_parse(base_s.data(), base_s.size(), nullptr, nullptr, &base_url);
        }

        const bool expect_fail =
            obj.contains("failure") && std::holds_alternative<bool>(obj.at("failure").v) &&
            std::get<bool>(obj.at("failure").v);

        GravityUrl* parsed = nullptr;
        const GravityStatus st =
            gravity_url_parse(input.data(), input.size(), base_url, nullptr, &parsed);
        ++total;

        bool ok = false;
        if (expect_fail) {
            ok = (st != GRAVITY_OK);
        } else if (st == GRAVITY_OK && parsed != nullptr) {
            ok = true;
            auto chk = [&](const char* key, const std::string& got) {
                auto it = obj.find(key);
                if (it != obj.end() && std::holds_alternative<std::string>(it->second.v)) {
                    if (got != std::get<std::string>(it->second.v)) ok = false;
                }
            };
            chk("href", span_str(gravity_url_href(parsed)));
            chk("protocol", span_str(gravity_url_scheme(parsed)) + ":");
            chk("username", span_str(gravity_url_username(parsed)));
            chk("password", span_str(gravity_url_password(parsed)));
            chk("host", span_str(gravity_url_host(parsed)));
            chk("hostname", span_str(gravity_url_hostname(parsed)));
            {
                const bool has_p = gravity_url_has_port(parsed);
                const uint16_t pnum = gravity_url_port(parsed);
                chk("port", has_p ? std::to_string(pnum) : std::string{});
                const GravityOrigin orig = gravity_url_origin(parsed);
                std::string orig_str = "null";
                if (!orig.is_opaque) {
                    const std::string sch = span_str(orig.scheme);
                    orig_str = sch + "://" + span_str(orig.host);
                    uint16_t def_p = static_cast<uint16_t>(GRAVITY_URL_DEFAULT_PORT_NONE);
                    if (sch == "http" || sch == "ws") def_p = GRAVITY_URL_HTTP_PORT;
                    else if (sch == "https" || sch == "wss") def_p = GRAVITY_URL_HTTPS_PORT;
                    else if (sch == "ftp") def_p = GRAVITY_URL_FTP_PORT;
                    if (orig.port != def_p) {
                        orig_str += ":" + std::to_string(orig.port);
                    }
                }
                auto oit = obj.find("origin");
                if (oit != obj.end() && std::holds_alternative<std::string>(oit->second.v)) {
                    const std::string& exp_orig = std::get<std::string>(oit->second.v);
                    if (orig_str != exp_orig) {
                        ok = false;
                    }
                }
            }
            chk("pathname", span_str(gravity_url_pathname(parsed)));
            chk("search", span_str(gravity_url_search(parsed)));
            chk("hash", span_str(gravity_url_hash(parsed)));
        }

        if (!ok && printed < 20U) {
            ++printed;
            std::fprintf(stderr, "[WPT URL FAIL] input='%s' st=%d expect_fail=%d got_href='%s'\n",
                         input.c_str(), static_cast<int>(st), expect_fail ? 1 : 0,
                         parsed != nullptr ? span_str(gravity_url_href(parsed)).c_str() : "<null>");
        }
        if (ok) ++passed;

        gravity_url_destroy(parsed);
        gravity_url_destroy(base_url);
    }

    std::printf("[wpt-url-conformance] %zu / %zu passed (%.1f%%)\n", passed, total,
                total > 0U ? (100.0 * static_cast<double>(passed) / static_cast<double>(total)) : 0.0);

    /* Also verify WPT toascii.json against gravity_url_domain_to_ascii */
    size_t idna_total = 0U;
    size_t idna_passed = 0U;
    const fs::path toascii_path = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" /
                                  "url" / "resources" / "toascii.json";
    if (fs::exists(toascii_path)) {
        std::ifstream tfs(toascii_path, std::ios::binary);
        const std::string traw((std::istreambuf_iterator<char>(tfs)), std::istreambuf_iterator<char>());
        JsonVal troot;
        if (MiniJsonParser(traw).parse(troot) && std::holds_alternative<JsonArray>(troot.v)) {
            for (const JsonVal& item : std::get<JsonArray>(troot.v)) {
                if (!std::holds_alternative<JsonObject>(item.v)) continue;
                const JsonObject& obj = std::get<JsonObject>(item.v);
                auto in_it = obj.find("input");
                auto out_it = obj.find("output");
                if (in_it == obj.end() || out_it == obj.end() ||
                    !std::holds_alternative<std::string>(in_it->second.v)) {
                    continue;
                }
                const std::string& in_s = std::get<std::string>(in_it->second.v);
                const bool expect_null = std::holds_alternative<std::nullptr_t>(out_it->second.v);
                GravityOwnedBuffer out_buf{};
                const GravityStatus st =
                    gravity_url_domain_to_ascii(in_s.data(), in_s.size(), nullptr, &out_buf);
                ++idna_total;
                bool iok = false;
                if (expect_null) {
                    iok = (st != GRAVITY_OK);
                } else if (st == GRAVITY_OK &&
                           std::holds_alternative<std::string>(out_it->second.v)) {
                    const std::string got(reinterpret_cast<const char*>(out_buf.data), out_buf.length);
                    iok = (got == std::get<std::string>(out_it->second.v));
                }
                if (iok) {
                    ++idna_passed;
                } else {
                    std::fprintf(stderr, "[WPT IDNA FAIL] in='%s' st=%d got='%s'\n", in_s.c_str(),
                                 static_cast<int>(st),
                                 (st == GRAVITY_OK && out_buf.data != nullptr)
                                     ? std::string(reinterpret_cast<const char*>(out_buf.data),
                                                   out_buf.length).c_str()
                                     : "<null>");
                }
                gravity_owned_buffer_free(&out_buf);
            }
        }
    }
    std::printf("[wpt-idna-toascii] %zu / %zu passed (%.1f%%)\n", idna_passed, idna_total,
                idna_total > 0U ? (100.0 * static_cast<double>(idna_passed) / static_cast<double>(idna_total))
                                : 0.0);

    /* Measure against full WPT IdnaTestV2.json suite (~6000+ vectors) */
    size_t v2_total = 0U;
    size_t v2_passed = 0U;
    const fs::path idna_v2_path = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" /
                                  "url" / "resources" / "IdnaTestV2.json";
    if (fs::exists(idna_v2_path)) {
        std::ifstream v2fs(idna_v2_path, std::ios::binary);
        const std::string v2raw((std::istreambuf_iterator<char>(v2fs)), std::istreambuf_iterator<char>());
        JsonVal v2root;
        if (MiniJsonParser(v2raw).parse(v2root) && std::holds_alternative<JsonArray>(v2root.v)) {
            for (const JsonVal& item : std::get<JsonArray>(v2root.v)) {
                if (!std::holds_alternative<JsonObject>(item.v)) continue;
                const JsonObject& obj = std::get<JsonObject>(item.v);
                auto in_it = obj.find("input");
                auto out_it = obj.find("output");
                if (in_it == obj.end() || out_it == obj.end() ||
                    !std::holds_alternative<std::string>(in_it->second.v)) {
                    continue;
                }
                const std::string& in_s = std::get<std::string>(in_it->second.v);
                const bool expect_null = std::holds_alternative<std::nullptr_t>(out_it->second.v);
                GravityOwnedBuffer out_buf{};
                const GravityStatus st =
                    gravity_url_domain_to_ascii(in_s.data(), in_s.size(), nullptr, &out_buf);
                ++v2_total;
                bool v2ok = false;
                if (expect_null) {
                    v2ok = (st != GRAVITY_OK);
                } else if (st == GRAVITY_OK && std::holds_alternative<std::string>(out_it->second.v)) {
                    const std::string got(reinterpret_cast<const char*>(out_buf.data), out_buf.length);
                    v2ok = (got == std::get<std::string>(out_it->second.v));
                }
                if (v2ok) {
                    ++v2_passed;
                } else {
                    std::fprintf(stderr, "[WPT IDNAv2 FAIL] in='%s' expect_null=%d st=%d got='%s' exp='%s'\n",
                                 in_s.c_str(), expect_null ? 1 : 0, static_cast<int>(st),
                                 (st == GRAVITY_OK && out_buf.data != nullptr)
                                     ? std::string(reinterpret_cast<const char*>(out_buf.data),
                                                   out_buf.length).c_str()
                                     : "<null>",
                                 (!expect_null && std::holds_alternative<std::string>(out_it->second.v))
                                     ? std::get<std::string>(out_it->second.v).c_str()
                                     : "<null>");
                }
                gravity_owned_buffer_free(&out_buf);
            }
        }
        std::printf("[wpt-idna-v2] %zu / %zu passed (%.1f%%)\n", v2_passed, v2_total,
                    v2_total > 0U ? (100.0 * static_cast<double>(v2_passed) / static_cast<double>(v2_total))
                                  : 0.0);
    }

    /* Verify WPT setters_tests.json */
    size_t set_total = 0U;
    size_t set_passed = 0U;
    size_t set_printed = 0U;
    const fs::path setters_path = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" /
                                  "url" / "resources" / "setters_tests.json";
    if (fs::exists(setters_path)) {
        std::ifstream sfs(setters_path, std::ios::binary);
        const std::string sraw((std::istreambuf_iterator<char>(sfs)), std::istreambuf_iterator<char>());
        JsonVal sroot;
        if (MiniJsonParser(sraw).parse(sroot) && std::holds_alternative<JsonObject>(sroot.v)) {
            const JsonObject& sroot_obj = std::get<JsonObject>(sroot.v);
            const char* attrs[] = {"protocol", "username", "password", "host", "hostname",
                                   "port", "pathname", "search", "hash", "href"};
            for (const char* attr : attrs) {
                auto ait = sroot_obj.find(attr);
                if (ait == sroot_obj.end() || !std::holds_alternative<JsonArray>(ait->second.v)) continue;
                for (const JsonVal& tc : std::get<JsonArray>(ait->second.v)) {
                    if (!std::holds_alternative<JsonObject>(tc.v)) continue;
                    const JsonObject& obj = std::get<JsonObject>(tc.v);
                    auto href_it = obj.find("href");
                    auto nv_it = obj.find("new_value");
                    auto exp_it = obj.find("expected");
                    if (href_it == obj.end() || nv_it == obj.end() || exp_it == obj.end() ||
                        !std::holds_alternative<std::string>(href_it->second.v) ||
                        !std::holds_alternative<std::string>(nv_it->second.v) ||
                        !std::holds_alternative<JsonObject>(exp_it->second.v)) {
                        continue;
                    }
                    const std::string& init_href = std::get<std::string>(href_it->second.v);
                    const std::string& new_val = std::get<std::string>(nv_it->second.v);
                    const JsonObject& exp_obj = std::get<JsonObject>(exp_it->second.v);

                    GravityUrl* u = nullptr;
                    if (gravity_url_parse(init_href.data(), init_href.size(), nullptr, nullptr, &u) != GRAVITY_OK ||
                        u == nullptr) {
                        ++set_total;
                        continue;
                    }
                    if (std::string_view(attr) == "protocol") (void)gravity_url_set_protocol(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "username") (void)gravity_url_set_username(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "password") (void)gravity_url_set_password(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "host") (void)gravity_url_set_host(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "hostname") (void)gravity_url_set_hostname(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "port") (void)gravity_url_set_port(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "pathname") (void)gravity_url_set_pathname(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "search") (void)gravity_url_set_search(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "hash") (void)gravity_url_set_hash(u, new_val.data(), new_val.size());
                    else if (std::string_view(attr) == "href") (void)gravity_url_set_href(u, new_val.data(), new_val.size());

                    ++set_total;
                    bool sok = true;
                    auto chk = [&](const char* k, const std::string& got) {
                        auto it = exp_obj.find(k);
                        if (it != exp_obj.end() && std::holds_alternative<std::string>(it->second.v)) {
                            if (got != std::get<std::string>(it->second.v)) sok = false;
                        }
                    };
                    chk("href", span_str(gravity_url_href(u)));
                    chk("protocol", span_str(gravity_url_scheme(u)) + ":");
                    chk("username", span_str(gravity_url_username(u)));
                    chk("password", span_str(gravity_url_password(u)));
                    chk("host", span_str(gravity_url_host(u)));
                    chk("hostname", span_str(gravity_url_hostname(u)));
                    chk("port", gravity_url_has_port(u) ? std::to_string(gravity_url_port(u)) : std::string{});
                    chk("pathname", span_str(gravity_url_pathname(u)));
                    chk("search", span_str(gravity_url_search(u)));
                    chk("hash", span_str(gravity_url_hash(u)));

                    if (sok) {
                        ++set_passed;
                    } else if (set_printed < 20U) {
                        ++set_printed;
                        std::fprintf(stderr, "[WPT SETTER FAIL] attr=%s init='%s' val='%s' got_href='%s'\n",
                                     attr, init_href.c_str(), new_val.c_str(),
                                     span_str(gravity_url_href(u)).c_str());
                    }
                    gravity_url_destroy(u);
                }
            }
        }
    }
    std::printf("[wpt-url-setters] %zu / %zu passed (%.1f%%)\n", set_passed, set_total,
                set_total > 0U ? (100.0 * static_cast<double>(set_passed) / static_cast<double>(set_total)) : 0.0);

    /* Verify WPT percent-encoding.json */
    size_t pct_total = 0U;
    size_t pct_passed = 0U;
    const fs::path pct_path = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" /
                              "url" / "resources" / "percent-encoding.json";
    if (fs::exists(pct_path)) {
        std::ifstream pfs(pct_path, std::ios::binary);
        const std::string praw((std::istreambuf_iterator<char>(pfs)), std::istreambuf_iterator<char>());
        JsonVal proot;
        if (MiniJsonParser(praw).parse(proot) && std::holds_alternative<JsonArray>(proot.v)) {
            for (const JsonVal& item : std::get<JsonArray>(proot.v)) {
                if (!std::holds_alternative<JsonObject>(item.v)) continue;
                const JsonObject& obj = std::get<JsonObject>(item.v);
                auto in_it = obj.find("input");
                auto out_it = obj.find("output");
                if (in_it == obj.end() || out_it == obj.end() ||
                    !std::holds_alternative<std::string>(in_it->second.v) ||
                    !std::holds_alternative<JsonObject>(out_it->second.v)) {
                    continue;
                }
                const std::string url_in = "https://example.org/?" + std::get<std::string>(in_it->second.v);
                for (const auto& [enc_name, exp_val] : std::get<JsonObject>(out_it->second.v)) {
                    if (!std::holds_alternative<std::string>(exp_val.v)) continue;
                    const GravityEncodingId enc_id =
                        gravity_encoding_from_label(enc_name.data(), enc_name.size());
                    ++pct_total;
                    GravityUrl* u = nullptr;
                    if (gravity_url_parse_with_encoding(url_in.data(), url_in.size(), nullptr, enc_id,
                                                        nullptr, &u) == GRAVITY_OK &&
                        u != nullptr) {
                        std::string got = span_str(gravity_url_search(u));
                        if (!got.empty() && got.front() == '?') got.erase(got.begin());
                        if (got == std::get<std::string>(exp_val.v)) {
                            ++pct_passed;
                        } else {
                            std::fprintf(stderr, "[WPT PCT FAIL] enc=%s got='%s' exp='%s'\n",
                                         enc_name.c_str(), got.c_str(),
                                         std::get<std::string>(exp_val.v).c_str());
                        }
                        gravity_url_destroy(u);
                    }
                }
            }
        }
    }
    std::printf("[wpt-percent-encoding] %zu / %zu passed (%.1f%%)\n", pct_passed, pct_total,
                pct_total > 0U ? (100.0 * static_cast<double>(pct_passed) / static_cast<double>(pct_total)) : 0.0);

#ifdef GRAVITY_HAVE_FULL_IDNA_TABLE
    const bool url_ok = (total > 0U && passed == total) &&
                        (set_total > 0U && set_passed == set_total) &&
                        (pct_total > 0U && pct_passed == pct_total);
    const bool idna_ok = (idna_total > 0U && idna_passed == idna_total) &&
                         (v2_total > 0U && v2_passed == v2_total);
#else
    const bool url_ok = (total > 0U && passed * 100U >= total * 95U) &&
                        (set_total > 0U && set_passed == set_total);
    const bool idna_ok = (idna_total > 0U && idna_passed * 100U >= idna_total * 50U);
#endif
    return (url_ok && idna_ok) ? 0 : 1;
}
