#include "gravity/html/html.h"
#include "json_mini.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace gravity_test;

struct CapturedToken {
    std::string kind;
    std::string s0;
    std::string s1;
    std::string s2;
    bool b0 = false;
    bool has_s0 = false;
    bool has_s1 = false;
    bool has_s2 = false;
    std::map<std::string, std::string> attrs;
};

struct CapturedError {
    std::string code;
    size_t line = 0U;
    size_t col = 0U;
};

struct CaptureSink {
    std::vector<CapturedToken> tokens;
    std::vector<CapturedError> errors;
};

void on_tok(const GravityHtmlToken* tok, void* ctx) {
    auto* sink = static_cast<CaptureSink*>(ctx);
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        return;
    }
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        const std::string text(tok->data.data, tok->data.length);
        if (!sink->tokens.empty() && sink->tokens.back().kind == "Character") {
            sink->tokens.back().s0 += text;
            return;
        }
        CapturedToken ct{};
        ct.kind = "Character";
        ct.s0 = text;
        ct.has_s0 = true;
        sink->tokens.push_back(std::move(ct));
        return;
    }
    CapturedToken ct{};
    switch (tok->kind) {
        case GRAVITY_HTML_TOK_DOCTYPE:
            ct.kind = "DOCTYPE";
            ct.has_s0 = tok->has_doctype_name;
            if (tok->has_doctype_name) ct.s0.assign(tok->doctype_name.data, tok->doctype_name.length);
            ct.has_s1 = tok->has_public_id;
            if (tok->has_public_id) ct.s1.assign(tok->public_id.data, tok->public_id.length);
            ct.has_s2 = tok->has_system_id;
            if (tok->has_system_id) ct.s2.assign(tok->system_id.data, tok->system_id.length);
            ct.b0 = !tok->force_quirks; /* correctness flag in html5lib-tests is !force_quirks */
            break;
        case GRAVITY_HTML_TOK_START_TAG:
            ct.kind = "StartTag";
            ct.s0.assign(tok->tag_name.data, tok->tag_name.length);
            ct.b0 = tok->self_closing;
            for (size_t i = 0U; i < tok->attr_count; ++i) {
                ct.attrs.emplace(
                    std::string(tok->attrs[i].name.data, tok->attrs[i].name.length),
                    std::string(tok->attrs[i].value.data, tok->attrs[i].value.length));
            }
            break;
        case GRAVITY_HTML_TOK_END_TAG:
            ct.kind = "EndTag";
            ct.s0.assign(tok->tag_name.data, tok->tag_name.length);
            break;
        case GRAVITY_HTML_TOK_COMMENT:
            ct.kind = "Comment";
            ct.s0.assign(tok->data.data, tok->data.length);
            break;
        case GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION:
            ct.kind = "ProcessingInstruction";
            ct.s0.assign(tok->pi_target.data, tok->pi_target.length);
            ct.s1.assign(tok->data.data, tok->data.length);
            break;
        default:
            break;
    }
    sink->tokens.push_back(std::move(ct));
}

void on_err(GravityHtmlParseErrorCode code, size_t line, size_t col, void* ctx) {
    auto* sink = static_cast<CaptureSink*>(ctx);
    sink->errors.push_back(CapturedError{gravity_html_parse_error_name(code), line, col});
}

GravityHtmlTokenizerState state_from_name(const std::string& name) {
    if (name == "Data state") return GRAVITY_TOK_DATA;
    if (name == "PLAINTEXT state") return GRAVITY_TOK_PLAINTEXT;
    if (name == "RCDATA state") return GRAVITY_TOK_RCDATA;
    if (name == "RAWTEXT state") return GRAVITY_TOK_RAWTEXT;
    if (name == "Script data state") return GRAVITY_TOK_SCRIPT_DATA;
    if (name == "CDATA section state") return GRAVITY_TOK_CDATA_SECTION;
    return GRAVITY_TOK_DATA;
}

bool match_expected_tokens(const JsonArray& expected_arr,
                           const std::vector<CapturedToken>& got,
                           bool double_escaped,
                           std::string* mismatch_reason) {
    std::vector<CapturedToken> exp;
    for (const JsonValue& item : expected_arr) {
        const JsonArray& a = item.as_array();
        const std::string& kind = a[0].as_string();
        auto norm = [&](const std::string& s) {
            return double_escaped ? JsonParser::encode_wtf8(JsonParser::decode_utf8_or_double_escaped(s, true)) : s;
        };
        if (kind == "Character") {
            const std::string text = norm(a[1].as_string());
            if (!exp.empty() && exp.back().kind == "Character") {
                exp.back().s0 += text;
            } else {
                CapturedToken t{};
                t.kind = "Character";
                t.s0 = text;
                exp.push_back(std::move(t));
            }
        } else if (kind == "Comment") {
            CapturedToken t{};
            t.kind = "Comment";
            t.s0 = norm(a[1].as_string());
            exp.push_back(std::move(t));
        } else if (kind == "EndTag") {
            CapturedToken t{};
            t.kind = "EndTag";
            t.s0 = norm(a[1].as_string());
            exp.push_back(std::move(t));
        } else if (kind == "StartTag") {
            CapturedToken t{};
            t.kind = "StartTag";
            t.s0 = norm(a[1].as_string());
            for (const auto& [k, v] : a[2].as_object()) {
                t.attrs.emplace(norm(k), norm(v.as_string()));
            }
            if (a.size() >= 4U) {
                t.b0 = a[3].as_bool();
            }
            exp.push_back(std::move(t));
        } else if (kind == "DOCTYPE") {
            CapturedToken t{};
            t.kind = "DOCTYPE";
            if (!a[1].is_null()) { t.has_s0 = true; t.s0 = norm(a[1].as_string()); }
            if (!a[2].is_null()) { t.has_s1 = true; t.s1 = norm(a[2].as_string()); }
            if (!a[3].is_null()) { t.has_s2 = true; t.s2 = norm(a[3].as_string()); }
            t.b0 = a[4].as_bool();
            exp.push_back(std::move(t));
        } else if (kind == "ProcessingInstruction") {
            CapturedToken t{};
            t.kind = "ProcessingInstruction";
            t.s0 = norm(a[1].as_string());
            t.s1 = norm(a[2].as_string());
            exp.push_back(std::move(t));
        }
    }

    if (exp.size() != got.size()) {
        *mismatch_reason = "token count expected " + std::to_string(exp.size()) + " got " + std::to_string(got.size());
        return false;
    }
    for (size_t i = 0U; i < exp.size(); ++i) {
        const auto& e = exp[i];
        const auto& g = got[i];
        if (e.kind != g.kind) {
            *mismatch_reason = "token[" + std::to_string(i) + "] kind expected " + e.kind + " got " + g.kind;
            return false;
        }
        if (e.kind == "Character" || e.kind == "Comment" || e.kind == "EndTag") {
            if (e.s0 != g.s0) {
                *mismatch_reason = e.kind + " payload mismatch";
                return false;
            }
        } else if (e.kind == "StartTag") {
            if (e.s0 != g.s0 || e.b0 != g.b0 || e.attrs != g.attrs) {
                *mismatch_reason = "StartTag mismatch on <" + e.s0 + ">";
                return false;
            }
        } else if (e.kind == "DOCTYPE") {
            if (e.has_s0 != g.has_s0 || e.s0 != g.s0 ||
                e.has_s1 != g.has_s1 || e.s1 != g.s1 ||
                e.has_s2 != g.has_s2 || e.s2 != g.s2 ||
                e.b0 != g.b0) {
                *mismatch_reason = "DOCTYPE mismatch";
                return false;
            }
        } else if (e.kind == "ProcessingInstruction") {
            if (e.s0 != g.s0 || e.s1 != g.s1) {
                *mismatch_reason = "ProcessingInstruction mismatch";
                return false;
            }
        }
    }
    return true;
}

} /* namespace */

int main() {
    namespace fs = std::filesystem;
    const fs::path tok_dir = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "html5lib-tests" / "tokenizer";
    if (!fs::exists(tok_dir)) {
        std::fprintf(stderr, "Missing html5lib-tests/tokenizer directory.\n");
        return 1;
    }

    size_t total_runs = 0U;
    size_t passed_tokens = 0U;
    size_t passed_error_codes = 0U;
    size_t total_with_errors = 0U;
    size_t mismatch_printed = 0U;

    for (const auto& entry : fs::directory_iterator(tok_dir)) {
        if (entry.path().extension() != ".test") {
            continue;
        }
        const std::string fname = entry.path().filename().string();
        if (fname == "xmlViolation.test") {
            continue; /* XML infoset coercion tested separately */
        }
        std::ifstream ifs(entry.path(), std::ios::binary);
        const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        const JsonValue root = JsonParser(raw).parse();
        const JsonValue* tests_val = root.find("tests");
        if (tests_val == nullptr) {
            continue;
        }

        for (const JsonValue& t : tests_val->as_array()) {
            const std::string desc = t.find("description") ? t.find("description")->as_string() : "";
            const bool double_esc = t.find("doubleEscaped") && t.find("doubleEscaped")->as_bool();
            const std::string& input_raw = t.find("input")->as_string();
            const std::vector<uint32_t> cps =
                JsonParser::decode_utf8_or_double_escaped(input_raw, double_esc);
            const JsonArray& expected_out = t.find("output")->as_array();

            std::vector<std::string> init_states{"Data state"};
            if (const JsonValue* is_val = t.find("initialStates")) {
                init_states.clear();
                for (const JsonValue& s : is_val->as_array()) {
                    init_states.push_back(s.as_string());
                }
            }
            const std::string last_tag = t.find("lastStartTag") ? t.find("lastStartTag")->as_string() : "";

            for (const std::string& st_name : init_states) {
                ++total_runs;
                CaptureSink sink{};
                GravityHtmlTokenizerConfig cfg{};
                cfg.limits = gravity_html_default_limits();
                cfg.on_token = &on_tok;
                cfg.token_ctx = &sink;
                cfg.on_error = &on_err;
                cfg.error_ctx = &sink;

                GravityHtmlTokenizer* tok = gravity_html_tokenizer_create(&cfg);
                gravity_html_tokenizer_set_state(tok, state_from_name(st_name));
                if (!last_tag.empty()) {
                    gravity_html_tokenizer_set_last_start_tag(tok, last_tag.data(), last_tag.size());
                }
                if (st_name == "CDATA section state") {
                    gravity_html_tokenizer_set_allow_cdata(tok, true);
                }
                gravity_html_tokenizer_feed_codepoints(tok, cps.data(), cps.size(), true);
                gravity_html_tokenizer_destroy(tok);

                std::string reason;
                if (match_expected_tokens(expected_out, sink.tokens, double_esc, &reason)) {
                    ++passed_tokens;
                } else if (mismatch_printed < 25U) {
                    ++mismatch_printed;
                    std::cerr << "[FAIL TOK] " << fname << " (" << st_name << ") '" << desc
                              << "': " << reason << "\n";
                }

                /* Also verify error code sequences when provided */
                if (const JsonValue* errs_val = t.find("errors")) {
                    ++total_with_errors;
                    const JsonArray& exp_errs = errs_val->as_array();
                    bool err_ok = (exp_errs.size() == sink.errors.size());
                    if (err_ok) {
                        for (size_t ei = 0U; ei < exp_errs.size(); ++ei) {
                            const std::string& ecode = exp_errs[ei].find("code")->as_string();
                            if (ecode != sink.errors[ei].code) {
                                err_ok = false;
                                break;
                            }
                        }
                    }
                    if (err_ok) {
                        ++passed_error_codes;
                    } else if (mismatch_printed < 25U) {
                        ++mismatch_printed;
                        std::cerr << "[FAIL ERR] " << fname << " '" << desc << "': exp=" << exp_errs.size()
                                  << " got=" << sink.errors.size() << "\n";
                    }
                } else {
                    ++total_with_errors;
                    if (sink.errors.empty()) {
                        ++passed_error_codes;
                    } else if (mismatch_printed < 25U) {
                        ++mismatch_printed;
                        std::cerr << "[UNEXPECTED ERR] " << fname << " '" << desc << "': got="
                                  << sink.errors[0].code << "\n";
                    }
                }
            }
        }
    }

    std::printf("[tokenizer-conformance] tokens: %zu / %zu passed; error-codes: %zu / %zu passed\n",
                passed_tokens, total_runs, passed_error_codes, total_with_errors);
    return (passed_tokens == total_runs && passed_error_codes == total_with_errors) ? 0 : 1;
}
