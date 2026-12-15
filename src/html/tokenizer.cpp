#include "gravity/html/html.h"
#include "gravity/core/simd.h"
#include "gravity/core/spec_constants.h"

#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace {

#include "generated_entities.inc"

constexpr uint32_t kMaxCodePointSentinel = 0x110000U;

/* WHATWG HTML 13.2.5.84 Numeric character reference end state C1 replacement table (0x80..0x9F) */
constexpr uint32_t kNumericRefC1Replacements[32] = {
    0x20ACU, /* 0x80 -> EURO SIGN */
    0x0081U, /* 0x81 -> unchanged (parse error only) */
    0x201AU, /* 0x82 -> SINGLE LOW-9 QUOTATION MARK */
    0x0192U, /* 0x83 -> LATIN SMALL LETTER F WITH HOOK */
    0x201EU, /* 0x84 -> DOUBLE LOW-9 QUOTATION MARK */
    0x2026U, /* 0x85 -> HORIZONTAL ELLIPSIS */
    0x2020U, /* 0x86 -> DAGGER */
    0x2021U, /* 0x87 -> DOUBLE DAGGER */
    0x02C6U, /* 0x88 -> MODIFIER LETTER CIRCUMFLEX ACCENT */
    0x2030U, /* 0x89 -> PER MILLE SIGN */
    0x0160U, /* 0x8A -> LATIN CAPITAL LETTER S WITH CARON */
    0x2039U, /* 0x8B -> SINGLE LEFT-POINTING ANGLE QUOTATION MARK */
    0x0152U, /* 0x8C -> LATIN CAPITAL LIGATURE OE */
    0x008DU, /* 0x8D -> unchanged */
    0x017DU, /* 0x8E -> LATIN CAPITAL LETTER Z WITH CARON */
    0x008FU, /* 0x8F -> unchanged */
    0x0090U, /* 0x90 -> unchanged */
    0x2018U, /* 0x91 -> LEFT SINGLE QUOTATION MARK */
    0x2019U, /* 0x92 -> RIGHT SINGLE QUOTATION MARK */
    0x201CU, /* 0x93 -> LEFT DOUBLE QUOTATION MARK */
    0x201DU, /* 0x94 -> RIGHT DOUBLE QUOTATION MARK */
    0x2022U, /* 0x95 -> BULLET */
    0x2013U, /* 0x96 -> EN DASH */
    0x2014U, /* 0x97 -> EM DASH */
    0x02DCU, /* 0x98 -> SMALL TILDE */
    0x2122U, /* 0x99 -> TRADE MARK SIGN */
    0x0161U, /* 0x9A -> LATIN SMALL LETTER S WITH CARON */
    0x203AU, /* 0x9B -> SINGLE RIGHT-POINTING ANGLE QUOTATION MARK */
    0x0153U, /* 0x9C -> LATIN SMALL LIGATURE OE */
    0x009DU, /* 0x9D -> unchanged */
    0x017EU, /* 0x9E -> LATIN SMALL LETTER Z WITH CARON */
    0x0178U  /* 0x9F -> LATIN CAPITAL LETTER Y WITH DIAERESIS */
};

constexpr uint32_t kEofCodePoint = 0xFFFFFFFFU;
constexpr size_t kEntityEdgeBinaryThreshold = 8U;

bool is_ascii_alpha(uint32_t cp) noexcept {
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
}

bool is_ascii_upper(uint32_t cp) noexcept {
    return cp >= 'A' && cp <= 'Z';
}

bool is_ascii_digit(uint32_t cp) noexcept {
    return cp >= '0' && cp <= '9';
}

bool is_ascii_alnum(uint32_t cp) noexcept {
    return is_ascii_alpha(cp) || is_ascii_digit(cp);
}

bool is_ascii_hex_digit(uint32_t cp) noexcept {
    return is_ascii_digit(cp) || (cp >= 'A' && cp <= 'F') || (cp >= 'a' && cp <= 'f');
}

uint32_t hex_value(uint32_t cp) noexcept {
    if (cp >= '0' && cp <= '9') {
        return cp - '0';
    }
    if (cp >= 'A' && cp <= 'F') {
        return 10U + (cp - 'A');
    }
    return 10U + (cp - 'a');
}

uint32_t ascii_lower_cp(uint32_t cp) noexcept {
    if (is_ascii_upper(cp)) {
        return cp + ('a' - 'A');
    }
    return cp;
}

bool is_ascii_whitespace_cp(uint32_t cp) noexcept {
    return cp == static_cast<uint32_t>(GRAVITY_UNICODE_TAB) ||
           cp == static_cast<uint32_t>(GRAVITY_UNICODE_LF) ||
           cp == static_cast<uint32_t>(GRAVITY_UNICODE_FF) ||
           cp == static_cast<uint32_t>(GRAVITY_UNICODE_SPACE);
}

bool is_surrogate(uint32_t cp) noexcept {
    return cp >= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MIN) &&
           cp <= static_cast<uint32_t>(GRAVITY_UNICODE_SURROGATE_MAX);
}

bool is_noncharacter(uint32_t cp) noexcept {
    if (cp >= 0xFDD0U && cp <= 0xFDEFU) {
        return true;
    }
    if (cp <= static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT) && (cp & 0xFFFEU) == 0xFFFEU) {
        return true;
    }
    return false;
}

bool is_control_cp(uint32_t cp) noexcept {
    if (cp <= 0x001FU) {
        return true;
    }
    return cp >= static_cast<uint32_t>(GRAVITY_UNICODE_MAX_ASCII) &&
           cp <= static_cast<uint32_t>(GRAVITY_UNICODE_C1_END);
}

void append_cp_utf8(std::string& dst, uint32_t cp) {
    if (cp <= static_cast<uint32_t>(GRAVITY_UNICODE_MAX_ASCII)) {
        dst.push_back(static_cast<char>(cp));
    } else if (cp < static_cast<uint32_t>(GRAVITY_UTF8_THREE_BYTE_MIN)) {
        dst.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        dst.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp < static_cast<uint32_t>(GRAVITY_UTF8_FOUR_BYTE_MIN)) {
        dst.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        dst.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        dst.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT)) {
        dst.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        dst.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        dst.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        dst.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        append_cp_utf8(dst, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
    }
}

void append_cp_wtf8(std::string& dst, uint32_t cp) {
    /* Supports encoding surrogates as 3-byte WTF-8 only when raw codepoint input supplied one */
    if (is_surrogate(cp)) {
        dst.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        dst.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        dst.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        return;
    }
    append_cp_utf8(dst, cp);
}

uint32_t trie_step(uint32_t node_idx, uint8_t ch) noexcept {
    const EntityTrieNode& n = kEntityTrieNodes[node_idx];
    const uint32_t start = n.first_edge;
    const uint32_t count = n.edge_count;
    if (count <= kEntityEdgeBinaryThreshold) {
        for (uint32_t i = 0U; i < count; ++i) {
            if (kEntityTrieEdges[start + i].ch == ch) {
                return kEntityTrieEdges[start + i].next_node;
            }
        }
        return UINT32_MAX;
    }
    uint32_t lo = 0U;
    uint32_t hi = count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2U;
        const uint8_t edge_ch = kEntityTrieEdges[start + mid].ch;
        if (edge_ch == ch) {
            return kEntityTrieEdges[start + mid].next_node;
        }
        if (edge_ch < ch) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }
    return UINT32_MAX;
}

struct InputItem {
    uint32_t cp;
    size_t line;
    size_t col;
    bool stream_checked;
    size_t insert_depth;
};

struct InternalAttr {
    std::string name;
    std::string value;
    bool duplicate = false;
};

} /* namespace */

struct GravityHtmlTokenizer {
    const GravityAllocator* allocator = nullptr;
    GravityHtmlLimits limits{};
    GravityHtmlTokenCallback on_token = nullptr;
    void* token_ctx = nullptr;
    GravityHtmlErrorCallback on_error = nullptr;
    void* error_ctx = nullptr;
    bool discard_bom = false;
    bool xml_infoset_coercion = false;
    bool bogus_comment_on_question_mark = false;
    bool allow_cdata = false;

    GravityHtmlTokenizerState state = GRAVITY_TOK_DATA;
    GravityHtmlTokenizerState return_state = GRAVITY_TOK_DATA;
    std::string last_start_tag;

    /* Preprocessed code point stream + rewind buffer */
    std::vector<InputItem> queue;
    size_t queue_head = 0U;
    bool pending_cr = false;
    bool saw_first_cp = false;
    size_t cursor_line = 1U;
    size_t cursor_col = 1U;
    size_t err_line = 1U;
    size_t err_col = 1U;
    size_t error_count = 0U;
    size_t active_insert_depth = 0U;
    size_t current_item_depth = 0U;

    /* UTF-8 incremental state */
    uint32_t utf8_cp = 0U;
    uint8_t utf8_seen = 0U;
    uint8_t utf8_needed = 0U;
    uint8_t utf8_lo = 0x80U;
    uint8_t utf8_hi = 0xBFU;

    /* Token accumulators */
    GravityHtmlTokenKind current_kind = GRAVITY_HTML_TOK_CHARACTER;
    bool tag_is_end = false;
    bool tag_self_closing = false;
    std::string tag_name;
    std::vector<InternalAttr> attrs;
    std::vector<GravityHtmlTokenAttr> attr_views;
    std::string text_buf;
    std::string char_accum;
    char pi_quote = '\0';

    bool has_doctype_name = false;
    std::string doctype_name;
    bool has_public_id = false;
    std::string public_id;
    bool has_system_id = false;
    std::string system_id;
    bool force_quirks = false;

    std::string pi_target;
    size_t pi_eof_line = 1U;
    size_t pi_eof_col = 1U;
    std::string temp_buf;
    uint32_t char_ref_code = 0U;

    /* Input state during one feed call */
    bool is_eof_feed = false;
    bool pause_requested = false;
};

namespace {

void emit_error(GravityHtmlTokenizer* tok, GravityHtmlParseErrorCode code, size_t line, size_t col) {
    if (tok->limits.max_parse_errors > 0U && tok->error_count >= tok->limits.max_parse_errors) {
        return;
    }
    tok->error_count += 1U;
    if (tok->on_error != nullptr) {
        tok->on_error(code, line, col, tok->error_ctx);
    }
}

void flush_chars(GravityHtmlTokenizer* tok) {
    if (tok->char_accum.empty()) {
        return;
    }
    if (tok->on_token != nullptr) {
        GravityHtmlToken ev{};
        ev.kind = GRAVITY_HTML_TOK_CHARACTER;
        ev.data = GravityStrSpan{tok->char_accum.data(), tok->char_accum.size()};
        tok->on_token(&ev, tok->token_ctx);
    }
    tok->char_accum.clear();
}

void emit_char(GravityHtmlTokenizer* tok, uint32_t cp) {
    if (tok->xml_infoset_coercion) {
        if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_FF)) {
            cp = static_cast<uint32_t>(GRAVITY_UNICODE_SPACE);
        } else if (is_noncharacter(cp) || is_surrogate(cp)) {
            cp = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
        }
    }
    append_cp_wtf8(tok->char_accum, cp);
}

void emit_current_token(GravityHtmlTokenizer* tok) {
    flush_chars(tok);
    if (tok->on_token == nullptr) {
        return;
    }
    GravityHtmlToken ev{};
    ev.kind = tok->current_kind;
    switch (tok->current_kind) {
        case GRAVITY_HTML_TOK_DOCTYPE:
            ev.has_doctype_name = tok->has_doctype_name;
            ev.doctype_name = GravityStrSpan{tok->doctype_name.data(), tok->doctype_name.size()};
            ev.has_public_id = tok->has_public_id;
            ev.public_id = GravityStrSpan{tok->public_id.data(), tok->public_id.size()};
            ev.has_system_id = tok->has_system_id;
            ev.system_id = GravityStrSpan{tok->system_id.data(), tok->system_id.size()};
            ev.force_quirks = tok->force_quirks;
            break;
        case GRAVITY_HTML_TOK_START_TAG:
        case GRAVITY_HTML_TOK_END_TAG:
            ev.tag_name = GravityStrSpan{tok->tag_name.data(), tok->tag_name.size()};
            ev.self_closing = tok->tag_self_closing;
            if (tok->tag_is_end) {
                if (!tok->attrs.empty()) {
                    emit_error(tok, GRAVITY_HTML_ERR_END_TAG_WITH_ATTRIBUTES, tok->err_line, tok->err_col);
                }
                if (tok->tag_self_closing) {
                    emit_error(tok, GRAVITY_HTML_ERR_END_TAG_WITH_TRAILING_SOLIDUS, tok->err_line, tok->err_col);
                }
            }
            tok->attr_views.clear();
            for (const InternalAttr& a : tok->attrs) {
                if (!a.duplicate) {
                    tok->attr_views.push_back(GravityHtmlTokenAttr{
                        GravityStrSpan{a.name.data(), a.name.size()},
                        GravityStrSpan{a.value.data(), a.value.size()},
                        false,
                    });
                }
            }
            ev.attrs = tok->attr_views.data();
            ev.attr_count = tok->attr_views.size();
            break;
        case GRAVITY_HTML_TOK_COMMENT:
            if (tok->xml_infoset_coercion) {
                std::string coerced;
                coerced.reserve(tok->text_buf.size());
                for (size_t i = 0U; i < tok->text_buf.size(); ++i) {
                    const char ch = tok->text_buf[i];
                    if (ch == static_cast<char>(GRAVITY_UNICODE_FF)) {
                        coerced.push_back(' ');
                    } else if (ch == '-' && !coerced.empty() && coerced.back() == '-') {
                        coerced.push_back(' ');
                        coerced.push_back('-');
                    } else {
                        coerced.push_back(ch);
                    }
                }
                tok->text_buf.swap(coerced);
            }
            ev.data = GravityStrSpan{tok->text_buf.data(), tok->text_buf.size()};
            break;
        case GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION:
            ev.pi_target = GravityStrSpan{tok->pi_target.data(), tok->pi_target.size()};
            ev.data = GravityStrSpan{tok->text_buf.data(), tok->text_buf.size()};
            break;
        case GRAVITY_HTML_TOK_CHARACTER:
        case GRAVITY_HTML_TOK_EOF:
            break;
    }
    tok->on_token(&ev, tok->token_ctx);
}

void emit_eof(GravityHtmlTokenizer* tok) {
    flush_chars(tok);
    if (tok->on_token != nullptr) {
        GravityHtmlToken ev{};
        ev.kind = GRAVITY_HTML_TOK_EOF;
        tok->on_token(&ev, tok->token_ctx);
    }
}

void start_tag_token(GravityHtmlTokenizer* tok, bool is_end) {
    tok->current_kind = is_end ? GRAVITY_HTML_TOK_END_TAG : GRAVITY_HTML_TOK_START_TAG;
    tok->tag_is_end = is_end;
    tok->tag_self_closing = false;
    tok->tag_name.clear();
    tok->attrs.clear();
}

void start_new_attr(GravityHtmlTokenizer* tok) {
    if (tok->limits.max_attributes_per_token > 0U &&
        tok->attrs.size() >= tok->limits.max_attributes_per_token) {
        tok->attrs.push_back(InternalAttr{{}, {}, true});
        return;
    }
    tok->attrs.push_back(InternalAttr{});
}

void finish_current_attr_name_check(GravityHtmlTokenizer* tok, size_t err_line, size_t err_col) {
    if (tok->attrs.empty()) {
        return;
    }
    InternalAttr& cur = tok->attrs.back();
    if (cur.duplicate) {
        return;
    }
    for (size_t i = 0U; i + 1U < tok->attrs.size(); ++i) {
        if (!tok->attrs[i].duplicate && tok->attrs[i].name == cur.name) {
            cur.duplicate = true;
            emit_error(tok, GRAVITY_HTML_ERR_DUPLICATE_ATTRIBUTE, err_line, err_col);
            break;
        }
    }
}

void append_attr_name_cp(GravityHtmlTokenizer* tok, uint32_t cp) {
    if (!tok->attrs.empty()) {
        append_cp_wtf8(tok->attrs.back().name, cp);
    }
}

void append_attr_value_cp(GravityHtmlTokenizer* tok, uint32_t cp) {
    if (!tok->attrs.empty() && !tok->attrs.back().duplicate) {
        append_cp_wtf8(tok->attrs.back().value, cp);
    }
}

bool char_ref_in_attr(const GravityHtmlTokenizer* tok) noexcept {
    return tok->return_state == GRAVITY_TOK_ATTR_VALUE_DOUBLE_QUOTED ||
           tok->return_state == GRAVITY_TOK_ATTR_VALUE_SINGLE_QUOTED ||
           tok->return_state == GRAVITY_TOK_ATTR_VALUE_UNQUOTED;
}

void flush_code_point_to_return_state(GravityHtmlTokenizer* tok, uint32_t cp) {
    if (char_ref_in_attr(tok)) {
        append_attr_value_cp(tok, cp);
    } else {
        emit_char(tok, cp);
    }
}

void flush_temp_buf(GravityHtmlTokenizer* tok) {
    for (unsigned char b : tok->temp_buf) {
        flush_code_point_to_return_state(tok, b);
    }
}

bool is_appropriate_end_tag(const GravityHtmlTokenizer* tok) noexcept {
    return !tok->last_start_tag.empty() && tok->tag_name == tok->last_start_tag;
}

void push_preprocessed_cp(GravityHtmlTokenizer* tok, uint32_t cp) {
    if (!tok->saw_first_cp) {
        tok->saw_first_cp = true;
        if (tok->discard_bom && cp == 0xFEFFU) {
            return;
        }
    }
    if (tok->pending_cr) {
        tok->pending_cr = false;
        if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_LF)) {
            return;
        }
    }
    if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_CR)) {
        tok->pending_cr = true;
        cp = static_cast<uint32_t>(GRAVITY_UNICODE_LF);
    }

    const size_t line = tok->cursor_line;
    const size_t col = tok->cursor_col;

    tok->queue.push_back(InputItem{cp, line, col, false, tok->active_insert_depth});
    if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_LF)) {
        tok->cursor_line += 1U;
        tok->cursor_col = 1U;
    } else {
        tok->cursor_col +=
            (cp >= static_cast<uint32_t>(GRAVITY_UTF8_FOUR_BYTE_MIN)) ? 2U : 1U;
    }
}

void validate_stream_item(GravityHtmlTokenizer* tok, InputItem& item) {
    if (item.stream_checked) {
        return;
    }
    item.stream_checked = true;
    const uint32_t cp = item.cp;
    if (is_surrogate(cp)) {
        emit_error(tok, GRAVITY_HTML_ERR_SURROGATE_IN_INPUT_STREAM, item.line, item.col);
    } else if (is_noncharacter(cp)) {
        emit_error(tok, GRAVITY_HTML_ERR_NONCHARACTER_IN_INPUT_STREAM, item.line, item.col);
    } else if (is_control_cp(cp) && !is_ascii_whitespace_cp(cp) &&
               cp != static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
        emit_error(tok, GRAVITY_HTML_ERR_CONTROL_CHAR_IN_INPUT_STREAM, item.line, item.col);
    }
}

bool has_more_input(const GravityHtmlTokenizer* tok, size_t offset = 0U) noexcept {
    return tok->queue_head + offset < tok->queue.size();
}

uint32_t peek_raw_cp(const GravityHtmlTokenizer* tok, size_t offset = 0U) noexcept {
    if (tok->queue_head + offset < tok->queue.size()) {
        return tok->queue[tok->queue_head + offset].cp;
    }
    return kEofCodePoint;
}

uint32_t peek_cp(GravityHtmlTokenizer* tok, size_t offset = 0U) {
    if (tok->queue_head + offset < tok->queue.size()) {
        InputItem& item = tok->queue[tok->queue_head + offset];
        if (offset == 0U) {
            validate_stream_item(tok, item);
        }
        return item.cp;
    }
    return kEofCodePoint;
}

void current_pos(const GravityHtmlTokenizer* tok, size_t* line, size_t* col) noexcept {
    if (tok->queue_head < tok->queue.size()) {
        *line = tok->queue[tok->queue_head].line;
        *col = tok->queue[tok->queue_head].col;
    } else {
        *line = tok->cursor_line;
        *col = tok->cursor_col;
    }
}

uint32_t consume_cp(GravityHtmlTokenizer* tok) {
    if (tok->queue_head < tok->queue.size()) {
        InputItem& item = tok->queue[tok->queue_head++];
        validate_stream_item(tok, item);
        tok->err_line = item.line;
        tok->err_col = item.col;
        tok->current_item_depth = item.insert_depth;
        return item.cp;
    }
    tok->err_line = tok->cursor_line;
    tok->err_col = tok->cursor_col;
    tok->current_item_depth = 0U;
    return kEofCodePoint;
}

bool match_ascii_ci_ahead(const GravityHtmlTokenizer* tok, const char* literal_upper, size_t len) noexcept {
    if (!has_more_input(tok, len - 1U)) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        const uint32_t cp = peek_raw_cp(tok, i);
        const uint32_t upper = (cp >= 'a' && cp <= 'z') ? (cp - ('a' - 'A')) : cp;
        if (upper != static_cast<uint32_t>(literal_upper[i])) {
            return false;
        }
    }
    return true;
}

bool match_ascii_exact_ahead(const GravityHtmlTokenizer* tok, const char* literal, size_t len) noexcept {
    if (!has_more_input(tok, len - 1U)) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        if (peek_raw_cp(tok, i) != static_cast<uint32_t>(literal[i])) {
            return false;
        }
    }
    return true;
}

void advance_n(GravityHtmlTokenizer* tok, size_t n) noexcept {
    for (size_t i = 0U; i < n; ++i) {
        consume_cp(tok);
    }
}

size_t required_lookahead(const GravityHtmlTokenizer* tok) noexcept {
    switch (tok->state) {
        case GRAVITY_TOK_MARKUP_DECL_OPEN:
            return 7U;
        case GRAVITY_TOK_AFTER_DOCTYPE_NAME:
            return 6U;
        case GRAVITY_TOK_RCDATA_END_TAG_OPEN:
        case GRAVITY_TOK_RAWTEXT_END_TAG_OPEN:
        case GRAVITY_TOK_SCRIPT_DATA_END_TAG_OPEN:
        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED_END_TAG_OPEN:
            return std::max<size_t>(1U, tok->last_start_tag.size() + 1U);
        case GRAVITY_TOK_SCRIPT_DATA_ESCAPE_START:
        case GRAVITY_TOK_SCRIPT_DATA_ESCAPE_START_DASH:
        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH:
        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH_DASH:
        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPE_START:
        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED:
        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_DASH:
        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_DASH_DASH:
        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPE_END:
        case GRAVITY_TOK_COMMENT_LT:
        case GRAVITY_TOK_COMMENT_LT_BANG:
        case GRAVITY_TOK_COMMENT_LT_BANG_DASH:
        case GRAVITY_TOK_COMMENT_LT_BANG_DASH_DASH:
            return 2U;
        default:
            return 1U;
    }
}

bool can_process_next(const GravityHtmlTokenizer* tok) noexcept {
    if (tok->is_eof_feed) {
        return true;
    }
    const size_t remaining = tok->queue.size() - tok->queue_head;
    if (remaining == 0U) {
        return false;
    }
    if (tok->state == GRAVITY_TOK_NAMED_CHAR_REF) {
        for (size_t k = 0U; k < remaining && k < kEntityMaxNameLength; ++k) {
            const uint32_t cp = tok->queue[tok->queue_head + k].cp;
            if (!((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') ||
                  (cp >= '0' && cp <= '9'))) {
                return true;
            }
        }
        return remaining >= kEntityMaxNameLength + 1U;
    }
    return remaining >= required_lookahead(tok);
}

void compact_queue(GravityHtmlTokenizer* tok) {
    if (tok->queue_head > 4096U) {
        tok->queue.erase(tok->queue.begin(),
                         tok->queue.begin() + static_cast<std::ptrdiff_t>(tok->queue_head));
        tok->queue_head = 0U;
    }
}

void run_named_char_ref(GravityHtmlTokenizer* tok) {
    uint32_t node = 0U;
    uint32_t last_match_node = 0U;
    size_t last_match_len = 0U;
    size_t cur_len = 0U;

    while (cur_len < kEntityMaxNameLength) {
        if (!has_more_input(tok, cur_len) && !tok->is_eof_feed) {
            return;
        }
        const uint32_t cp = peek_cp(tok, cur_len);
        if (cp == kEofCodePoint || cp > static_cast<uint32_t>(GRAVITY_UNICODE_MAX_ASCII)) {
            break;
        }
        const uint32_t next_node = trie_step(node, static_cast<uint8_t>(cp));
        if (next_node == UINT32_MAX) {
            break;
        }
        node = next_node;
        cur_len += 1U;
        if (kEntityTrieNodes[node].has_value != 0U) {
            last_match_node = node;
            last_match_len = cur_len;
        }
        if (kEntityTrieNodes[node].ends_semicolon != 0U) {
            break;
        }
    }

    if (last_match_node != 0U) {
        for (size_t i = 0U; i < last_match_len; ++i) {
            const uint32_t c = consume_cp(tok);
            tok->temp_buf.push_back(static_cast<char>(c));
        }
        const EntityTrieNode& match = kEntityTrieNodes[last_match_node];
        const uint32_t next_cp = peek_cp(tok, 0U);
        if (char_ref_in_attr(tok) && match.ends_semicolon == 0U &&
            (next_cp == '=' || is_ascii_alnum(next_cp))) {
            flush_temp_buf(tok);
            tok->state = tok->return_state;
            return;
        }
        if (match.ends_semicolon == 0U) {
            size_t el = 1U;
            size_t ec = 1U;
            current_pos(tok, &el, &ec);
            emit_error(tok, GRAVITY_HTML_ERR_MISSING_SEMICOLON_AFTER_CHAR_REF, el, ec);
        }
        tok->temp_buf.clear();
        flush_code_point_to_return_state(tok, match.cp0);
        if (match.cp1 != 0U) {
            flush_code_point_to_return_state(tok, match.cp1);
        }
        tok->state = tok->return_state;
        return;
    }

    flush_temp_buf(tok);
    tok->state = GRAVITY_TOK_AMBIGUOUS_AMPERSAND;
}

bool step_state_machine(GravityHtmlTokenizer* tok) {
    size_t cl = 1U;
    size_t cc = 1U;

    switch (tok->state) {
        case GRAVITY_TOK_DATA: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '&') {
                tok->return_state = GRAVITY_TOK_DATA;
                tok->state = GRAVITY_TOK_CHAR_REF;
            } else if (cp == '<') {
                tok->state = GRAVITY_TOK_TAG_OPEN;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                emit_char(tok, cp);
            } else if (cp == kEofCodePoint) {
                emit_eof(tok);
                return false;
            } else {
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_RCDATA: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '&') {
                tok->return_state = GRAVITY_TOK_RCDATA;
                tok->state = GRAVITY_TOK_CHAR_REF;
            } else if (cp == '<') {
                tok->state = GRAVITY_TOK_RCDATA_LT;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_eof(tok);
                return false;
            } else {
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_RAWTEXT: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '<') {
                tok->state = GRAVITY_TOK_RAWTEXT_LT;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_eof(tok);
                return false;
            } else {
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '<') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_LT;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_eof(tok);
                return false;
            } else {
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_PLAINTEXT: {
            const uint32_t cp = consume_cp(tok);
            if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_eof(tok);
                return false;
            } else {
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_TAG_OPEN: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == '!') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_MARKUP_DECL_OPEN;
            } else if (cp == '/') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_END_TAG_OPEN;
            } else if (is_ascii_alpha(cp)) {
                start_tag_token(tok, false);
                tok->state = GRAVITY_TOK_TAG_NAME;
            } else if (cp == '?') {
                if (tok->bogus_comment_on_question_mark) {
                    current_pos(tok, &cl, &cc);
                    emit_error(tok,
                               GRAVITY_HTML_ERR_UNEXPECTED_QUESTION_MARK_INSTEAD_OF_TAG_NAME,
                               cl,
                               cc);
                    tok->current_kind = GRAVITY_HTML_TOK_COMMENT;
                    tok->text_buf.clear();
                    tok->state = GRAVITY_TOK_BOGUS_COMMENT;
                } else {
                    consume_cp(tok);
                    tok->state = GRAVITY_TOK_PI_OPEN;
                }
            } else if (cp == kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_EOF_BEFORE_TAG_NAME, cl, cc);
                emit_char(tok, '<');
                emit_eof(tok);
                return false;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_INVALID_FIRST_CHAR_OF_TAG_NAME, cl, cc);
                emit_char(tok, '<');
                tok->state = GRAVITY_TOK_DATA;
            }
            break;
        }

        case GRAVITY_TOK_END_TAG_OPEN: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_alpha(cp)) {
                start_tag_token(tok, true);
                tok->state = GRAVITY_TOK_TAG_NAME;
            } else if (cp == '>') {
                consume_cp(tok);
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_END_TAG_NAME, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_DATA;
            } else if (cp == kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_EOF_BEFORE_TAG_NAME, cl, cc);
                emit_char(tok, '<');
                emit_char(tok, '/');
                emit_eof(tok);
                return false;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_INVALID_FIRST_CHAR_OF_TAG_NAME, cl, cc);
                tok->current_kind = GRAVITY_HTML_TOK_COMMENT;
                tok->text_buf.clear();
                tok->state = GRAVITY_TOK_BOGUS_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_TAG_NAME: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            } else if (cp == '/') {
                tok->state = GRAVITY_TOK_SELF_CLOSING_START_TAG;
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (is_ascii_upper(cp)) {
                append_cp_wtf8(tok->tag_name, ascii_lower_cp(cp));
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->tag_name, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_TAG, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                append_cp_wtf8(tok->tag_name, cp);
            }
            break;
        }

        case GRAVITY_TOK_RCDATA_LT: {
            if (peek_cp(tok, 0U) == '/') {
                consume_cp(tok);
                tok->temp_buf.clear();
                tok->state = GRAVITY_TOK_RCDATA_END_TAG_OPEN;
            } else {
                emit_char(tok, '<');
                tok->state = GRAVITY_TOK_RCDATA;
            }
            break;
        }

        case GRAVITY_TOK_RCDATA_END_TAG_OPEN: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_alpha(cp)) {
                start_tag_token(tok, true);
                tok->state = GRAVITY_TOK_RCDATA_END_TAG_NAME;
            } else {
                emit_char(tok, '<');
                emit_char(tok, '/');
                tok->state = GRAVITY_TOK_RCDATA;
            }
            break;
        }

        case GRAVITY_TOK_RCDATA_END_TAG_NAME: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp) && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            } else if (cp == '/' && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_SELF_CLOSING_START_TAG;
            } else if (cp == '>' && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (is_ascii_upper(cp)) {
                consume_cp(tok);
                append_cp_wtf8(tok->tag_name, ascii_lower_cp(cp));
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else if (is_ascii_alpha(cp)) {
                consume_cp(tok);
                append_cp_wtf8(tok->tag_name, cp);
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else {
                emit_char(tok, '<');
                emit_char(tok, '/');
                for (unsigned char b : tok->temp_buf) {
                    emit_char(tok, b);
                }
                tok->state = GRAVITY_TOK_RCDATA;
            }
            break;
        }

        case GRAVITY_TOK_RAWTEXT_LT: {
            if (peek_cp(tok, 0U) == '/') {
                consume_cp(tok);
                tok->temp_buf.clear();
                tok->state = GRAVITY_TOK_RAWTEXT_END_TAG_OPEN;
            } else {
                emit_char(tok, '<');
                tok->state = GRAVITY_TOK_RAWTEXT;
            }
            break;
        }

        case GRAVITY_TOK_RAWTEXT_END_TAG_OPEN: {
            if (is_ascii_alpha(peek_cp(tok, 0U))) {
                start_tag_token(tok, true);
                tok->state = GRAVITY_TOK_RAWTEXT_END_TAG_NAME;
            } else {
                emit_char(tok, '<');
                emit_char(tok, '/');
                tok->state = GRAVITY_TOK_RAWTEXT;
            }
            break;
        }

        case GRAVITY_TOK_RAWTEXT_END_TAG_NAME: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp) && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            } else if (cp == '/' && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_SELF_CLOSING_START_TAG;
            } else if (cp == '>' && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (is_ascii_upper(cp)) {
                consume_cp(tok);
                append_cp_wtf8(tok->tag_name, ascii_lower_cp(cp));
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else if (is_ascii_alpha(cp)) {
                consume_cp(tok);
                append_cp_wtf8(tok->tag_name, cp);
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else {
                emit_char(tok, '<');
                emit_char(tok, '/');
                for (unsigned char b : tok->temp_buf) {
                    emit_char(tok, b);
                }
                tok->state = GRAVITY_TOK_RAWTEXT;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_LT: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == '/') {
                consume_cp(tok);
                tok->temp_buf.clear();
                tok->state = GRAVITY_TOK_SCRIPT_DATA_END_TAG_OPEN;
            } else if (cp == '!') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPE_START;
                emit_char(tok, '<');
                emit_char(tok, '!');
            } else {
                emit_char(tok, '<');
                tok->state = GRAVITY_TOK_SCRIPT_DATA;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_END_TAG_OPEN: {
            if (is_ascii_alpha(peek_cp(tok, 0U))) {
                start_tag_token(tok, true);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_END_TAG_NAME;
            } else {
                emit_char(tok, '<');
                emit_char(tok, '/');
                tok->state = GRAVITY_TOK_SCRIPT_DATA;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_END_TAG_NAME: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp) && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            } else if (cp == '/' && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_SELF_CLOSING_START_TAG;
            } else if (cp == '>' && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (is_ascii_upper(cp)) {
                consume_cp(tok);
                append_cp_wtf8(tok->tag_name, ascii_lower_cp(cp));
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else if (is_ascii_alpha(cp)) {
                consume_cp(tok);
                append_cp_wtf8(tok->tag_name, cp);
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else {
                emit_char(tok, '<');
                emit_char(tok, '/');
                for (unsigned char b : tok->temp_buf) {
                    emit_char(tok, b);
                }
                tok->state = GRAVITY_TOK_SCRIPT_DATA;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_ESCAPE_START: {
            if (peek_cp(tok, 0U) == '-') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPE_START_DASH;
                emit_char(tok, '-');
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_ESCAPE_START_DASH: {
            if (peek_cp(tok, 0U) == '-') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH_DASH;
                emit_char(tok, '-');
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH;
                emit_char(tok, '-');
            } else if (cp == '<') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED_LT;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH_DASH;
                emit_char(tok, '-');
            } else if (cp == '<') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED_LT;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH_DASH: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                emit_char(tok, '-');
            } else if (cp == '<') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED_LT;
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA;
                emit_char(tok, '>');
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED_LT: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == '/') {
                consume_cp(tok);
                tok->temp_buf.clear();
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED_END_TAG_OPEN;
            } else if (is_ascii_alpha(cp)) {
                tok->temp_buf.clear();
                emit_char(tok, '<');
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPE_START;
            } else {
                emit_char(tok, '<');
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED_END_TAG_OPEN: {
            if (is_ascii_alpha(peek_cp(tok, 0U))) {
                start_tag_token(tok, true);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED_END_TAG_NAME;
            } else {
                emit_char(tok, '<');
                emit_char(tok, '/');
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_ESCAPED_END_TAG_NAME: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp) && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            } else if (cp == '/' && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_SELF_CLOSING_START_TAG;
            } else if (cp == '>' && is_appropriate_end_tag(tok)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (is_ascii_upper(cp)) {
                consume_cp(tok);
                append_cp_wtf8(tok->tag_name, ascii_lower_cp(cp));
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else if (is_ascii_alpha(cp)) {
                consume_cp(tok);
                append_cp_wtf8(tok->tag_name, cp);
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else {
                emit_char(tok, '<');
                emit_char(tok, '/');
                for (unsigned char b : tok->temp_buf) {
                    emit_char(tok, b);
                }
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPE_START: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp) || cp == '/' || cp == '>') {
                tok->state = (tok->temp_buf == "script")
                                 ? GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED
                                 : GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
                emit_char(tok, cp);
            } else if (is_ascii_upper(cp)) {
                tok->temp_buf.push_back(static_cast<char>(ascii_lower_cp(cp)));
                emit_char(tok, cp);
            } else if (is_ascii_alpha(cp)) {
                tok->temp_buf.push_back(static_cast<char>(cp));
                emit_char(tok, cp);
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_ESCAPED;
                /* Reconsume non-EOF; if EOF next step emits EOF */
                if (cp == kEofCodePoint) {
                    emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT, tok->err_line, tok->err_col);
                    emit_eof(tok);
                    return false;
                }
                /* Step back one item since we consumed */
                tok->queue_head -= 1U;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_DASH;
                emit_char(tok, '-');
            } else if (cp == '<') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_LT;
                emit_char(tok, '<');
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_DASH: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_DASH_DASH;
                emit_char(tok, '-');
            } else if (cp == '<') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_LT;
                emit_char(tok, '<');
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED;
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED;
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_DASH_DASH: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                emit_char(tok, '-');
            } else if (cp == '<') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_LT;
                emit_char(tok, '<');
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_SCRIPT_DATA;
                emit_char(tok, '>');
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED;
                emit_char(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED;
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_LT: {
            if (peek_cp(tok, 0U) == '/') {
                consume_cp(tok);
                tok->temp_buf.clear();
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPE_END;
                emit_char(tok, '/');
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED;
            }
            break;
        }

        case GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPE_END: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp) || cp == '/' || cp == '>') {
                consume_cp(tok);
                tok->state = (tok->temp_buf == "script")
                                 ? GRAVITY_TOK_SCRIPT_DATA_ESCAPED
                                 : GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED;
                emit_char(tok, cp);
            } else if (is_ascii_upper(cp)) {
                consume_cp(tok);
                tok->temp_buf.push_back(static_cast<char>(ascii_lower_cp(cp)));
                emit_char(tok, cp);
            } else if (is_ascii_alpha(cp)) {
                consume_cp(tok);
                tok->temp_buf.push_back(static_cast<char>(cp));
                emit_char(tok, cp);
            } else {
                tok->state = GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED;
            }
            break;
        }

        case GRAVITY_TOK_BEFORE_ATTR_NAME: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp)) {
                consume_cp(tok);
            } else if (cp == '/' || cp == '>' || cp == kEofCodePoint) {
                tok->state = GRAVITY_TOK_AFTER_ATTR_NAME;
            } else if (cp == '=') {
                consume_cp(tok);
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_EQUALS_SIGN_BEFORE_ATTRIBUTE_NAME, tok->err_line, tok->err_col);
                start_new_attr(tok);
                append_attr_name_cp(tok, '=');
                tok->state = GRAVITY_TOK_ATTR_NAME;
            } else {
                start_new_attr(tok);
                tok->state = GRAVITY_TOK_ATTR_NAME;
            }
            break;
        }

        case GRAVITY_TOK_ATTR_NAME: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp) || cp == '/' || cp == '>' || cp == kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                finish_current_attr_name_check(tok, cl, cc);
                tok->state = GRAVITY_TOK_AFTER_ATTR_NAME;
            } else if (cp == '=') {
                consume_cp(tok);
                finish_current_attr_name_check(tok, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_BEFORE_ATTR_VALUE;
            } else if (is_ascii_upper(cp)) {
                consume_cp(tok);
                append_attr_name_cp(tok, ascii_lower_cp(cp));
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                consume_cp(tok);
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_attr_name_cp(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == '"' || cp == '\'' || cp == '<') {
                consume_cp(tok);
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_CHAR_IN_ATTRIBUTE_NAME, tok->err_line, tok->err_col);
                append_attr_name_cp(tok, cp);
            } else {
                consume_cp(tok);
                append_attr_name_cp(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_AFTER_ATTR_NAME: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                /* ignore */
            } else if (cp == '/') {
                tok->state = GRAVITY_TOK_SELF_CLOSING_START_TAG;
            } else if (cp == '=') {
                tok->state = GRAVITY_TOK_BEFORE_ATTR_VALUE;
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_TAG, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                start_new_attr(tok);
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_ATTR_NAME;
            }
            break;
        }

        case GRAVITY_TOK_BEFORE_ATTR_VALUE: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp)) {
                consume_cp(tok);
            } else if (cp == '"') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_ATTR_VALUE_DOUBLE_QUOTED;
            } else if (cp == '\'') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_ATTR_VALUE_SINGLE_QUOTED;
            } else if (cp == '>') {
                consume_cp(tok);
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_ATTRIBUTE_VALUE, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else {
                tok->state = GRAVITY_TOK_ATTR_VALUE_UNQUOTED;
            }
            break;
        }

        case GRAVITY_TOK_ATTR_VALUE_DOUBLE_QUOTED: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '"') {
                tok->state = GRAVITY_TOK_AFTER_ATTR_VALUE_QUOTED;
            } else if (cp == '&') {
                tok->return_state = GRAVITY_TOK_ATTR_VALUE_DOUBLE_QUOTED;
                tok->state = GRAVITY_TOK_CHAR_REF;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_attr_value_cp(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_TAG, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                append_attr_value_cp(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_ATTR_VALUE_SINGLE_QUOTED: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '\'') {
                tok->state = GRAVITY_TOK_AFTER_ATTR_VALUE_QUOTED;
            } else if (cp == '&') {
                tok->return_state = GRAVITY_TOK_ATTR_VALUE_SINGLE_QUOTED;
                tok->state = GRAVITY_TOK_CHAR_REF;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_attr_value_cp(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_TAG, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                append_attr_value_cp(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_ATTR_VALUE_UNQUOTED: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            } else if (cp == '&') {
                tok->return_state = GRAVITY_TOK_ATTR_VALUE_UNQUOTED;
                tok->state = GRAVITY_TOK_CHAR_REF;
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_attr_value_cp(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == '"' || cp == '\'' || cp == '<' || cp == '=' || cp == '`') {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_CHAR_IN_UNQUOTED_ATTRIBUTE_VALUE, tok->err_line, tok->err_col);
                append_attr_value_cp(tok, cp);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_TAG, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                append_attr_value_cp(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_AFTER_ATTR_VALUE_QUOTED: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            } else if (cp == '/') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_SELF_CLOSING_START_TAG;
            } else if (cp == '>') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_TAG, cl, cc);
                emit_eof(tok);
                return false;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_WHITESPACE_BETWEEN_ATTRIBUTES, cl, cc);
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            }
            break;
        }

        case GRAVITY_TOK_SELF_CLOSING_START_TAG: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == '>') {
                consume_cp(tok);
                tok->tag_self_closing = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_TAG, cl, cc);
                emit_eof(tok);
                return false;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_SOLIDUS_IN_TAG, cl, cc);
                tok->state = GRAVITY_TOK_BEFORE_ATTR_NAME;
            }
            break;
        }

        case GRAVITY_TOK_BOGUS_COMMENT: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->text_buf, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else {
                append_cp_wtf8(tok->text_buf, cp);
            }
            break;
        }

        case GRAVITY_TOK_MARKUP_DECL_OPEN: {
            (void)peek_cp(tok, 0U); /* Peek next code point from preprocessed stream */
            if (match_ascii_exact_ahead(tok, "--", 2U)) {
                advance_n(tok, 2U);
                tok->current_kind = GRAVITY_HTML_TOK_COMMENT;
                tok->text_buf.clear();
                tok->state = GRAVITY_TOK_COMMENT_START;
            } else if (match_ascii_ci_ahead(tok, "DOCTYPE", 7U)) {
                advance_n(tok, 7U);
                tok->state = GRAVITY_TOK_DOCTYPE;
            } else if (match_ascii_exact_ahead(tok, "[CDATA[", 7U)) {
                advance_n(tok, 7U);
                if (tok->allow_cdata) {
                    tok->state = GRAVITY_TOK_CDATA_SECTION;
                } else {
                    emit_error(tok, GRAVITY_HTML_ERR_CDATA_IN_HTML_CONTENT, tok->err_line, tok->err_col);
                    tok->current_kind = GRAVITY_HTML_TOK_COMMENT;
                    tok->text_buf = "[CDATA[";
                    tok->state = GRAVITY_TOK_BOGUS_COMMENT;
                }
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_INCORRECTLY_OPENED_COMMENT, cl, cc);
                tok->current_kind = GRAVITY_HTML_TOK_COMMENT;
                tok->text_buf.clear();
                tok->state = GRAVITY_TOK_BOGUS_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_COMMENT_START: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == '-') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_COMMENT_START_DASH;
            } else if (cp == '>') {
                consume_cp(tok);
                emit_error(tok, GRAVITY_HTML_ERR_ABRUPT_CLOSING_OF_EMPTY_COMMENT, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else {
                tok->state = GRAVITY_TOK_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_COMMENT_START_DASH: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                tok->state = GRAVITY_TOK_COMMENT_END;
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_ABRUPT_CLOSING_OF_EMPTY_COMMENT, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_COMMENT, tok->err_line, tok->err_col);
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                tok->text_buf.push_back('-');
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_COMMENT: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '<') {
                tok->text_buf.push_back('<');
                tok->state = GRAVITY_TOK_COMMENT_LT;
            } else if (cp == '-') {
                tok->state = GRAVITY_TOK_COMMENT_END_DASH;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->text_buf, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_COMMENT, tok->err_line, tok->err_col);
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                append_cp_wtf8(tok->text_buf, cp);
            }
            break;
        }

        case GRAVITY_TOK_COMMENT_LT: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == '!') {
                consume_cp(tok);
                tok->text_buf.push_back('!');
                tok->state = GRAVITY_TOK_COMMENT_LT_BANG;
            } else if (cp == '<') {
                consume_cp(tok);
                tok->text_buf.push_back('<');
            } else {
                tok->state = GRAVITY_TOK_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_COMMENT_LT_BANG: {
            if (peek_cp(tok, 0U) == '-') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_COMMENT_LT_BANG_DASH;
            } else {
                tok->state = GRAVITY_TOK_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_COMMENT_LT_BANG_DASH: {
            if (peek_cp(tok, 0U) == '-') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_COMMENT_LT_BANG_DASH_DASH;
            } else {
                tok->state = GRAVITY_TOK_COMMENT_END_DASH;
            }
            break;
        }

        case GRAVITY_TOK_COMMENT_LT_BANG_DASH_DASH: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp != '>' && cp != kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_NESTED_COMMENT, cl, cc);
            }
            tok->state = GRAVITY_TOK_COMMENT_END;
            break;
        }

        case GRAVITY_TOK_COMMENT_END_DASH: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                tok->state = GRAVITY_TOK_COMMENT_END;
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_COMMENT, tok->err_line, tok->err_col);
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                tok->text_buf.push_back('-');
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_COMMENT_END: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == '!') {
                tok->state = GRAVITY_TOK_COMMENT_END_BANG;
            } else if (cp == '-') {
                tok->text_buf.push_back('-');
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_COMMENT, tok->err_line, tok->err_col);
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                tok->text_buf.append("--");
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_COMMENT_END_BANG: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '-') {
                tok->text_buf.append("--!");
                tok->state = GRAVITY_TOK_COMMENT_END_DASH;
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_INCORRECTLY_CLOSED_COMMENT, tok->err_line, tok->err_col);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_COMMENT, tok->err_line, tok->err_col);
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                tok->text_buf.append("--!");
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_DOCTYPE: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp)) {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_BEFORE_DOCTYPE_NAME;
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_BEFORE_DOCTYPE_NAME;
            } else if (cp == kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, cl, cc);
                tok->current_kind = GRAVITY_HTML_TOK_DOCTYPE;
                tok->has_doctype_name = false;
                tok->doctype_name.clear();
                tok->has_public_id = false;
                tok->public_id.clear();
                tok->has_system_id = false;
                tok->system_id.clear();
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_WHITESPACE_BEFORE_DOCTYPE_NAME, cl, cc);
                tok->state = GRAVITY_TOK_BEFORE_DOCTYPE_NAME;
            }
            break;
        }

        case GRAVITY_TOK_BEFORE_DOCTYPE_NAME: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                /* ignore */
            } else if (is_ascii_upper(cp)) {
                tok->current_kind = GRAVITY_HTML_TOK_DOCTYPE;
                tok->has_doctype_name = true;
                tok->doctype_name.clear();
                tok->has_public_id = false;
                tok->public_id.clear();
                tok->has_system_id = false;
                tok->system_id.clear();
                tok->force_quirks = false;
                append_cp_wtf8(tok->doctype_name, ascii_lower_cp(cp));
                tok->state = GRAVITY_TOK_DOCTYPE_NAME;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                tok->current_kind = GRAVITY_HTML_TOK_DOCTYPE;
                tok->has_doctype_name = true;
                tok->doctype_name.clear();
                tok->has_public_id = false;
                tok->public_id.clear();
                tok->has_system_id = false;
                tok->system_id.clear();
                tok->force_quirks = false;
                append_cp_wtf8(tok->doctype_name, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
                tok->state = GRAVITY_TOK_DOCTYPE_NAME;
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_DOCTYPE_NAME, tok->err_line, tok->err_col);
                tok->current_kind = GRAVITY_HTML_TOK_DOCTYPE;
                tok->has_doctype_name = false;
                tok->doctype_name.clear();
                tok->has_public_id = false;
                tok->public_id.clear();
                tok->has_system_id = false;
                tok->system_id.clear();
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->current_kind = GRAVITY_HTML_TOK_DOCTYPE;
                tok->has_doctype_name = false;
                tok->doctype_name.clear();
                tok->has_public_id = false;
                tok->public_id.clear();
                tok->has_system_id = false;
                tok->system_id.clear();
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                tok->current_kind = GRAVITY_HTML_TOK_DOCTYPE;
                tok->has_doctype_name = true;
                tok->doctype_name.clear();
                tok->has_public_id = false;
                tok->public_id.clear();
                tok->has_system_id = false;
                tok->system_id.clear();
                tok->force_quirks = false;
                append_cp_wtf8(tok->doctype_name, cp);
                tok->state = GRAVITY_TOK_DOCTYPE_NAME;
            }
            break;
        }

        case GRAVITY_TOK_DOCTYPE_NAME: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                tok->state = GRAVITY_TOK_AFTER_DOCTYPE_NAME;
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (is_ascii_upper(cp)) {
                append_cp_wtf8(tok->doctype_name, ascii_lower_cp(cp));
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->doctype_name, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                append_cp_wtf8(tok->doctype_name, cp);
            }
            break;
        }

        case GRAVITY_TOK_AFTER_DOCTYPE_NAME: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp)) {
                consume_cp(tok);
            } else if (cp == '>') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, cl, cc);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else if (match_ascii_ci_ahead(tok, "PUBLIC", 6U)) {
                advance_n(tok, 6U);
                tok->state = GRAVITY_TOK_AFTER_DOCTYPE_PUBLIC_KEYWORD;
            } else if (match_ascii_ci_ahead(tok, "SYSTEM", 6U)) {
                advance_n(tok, 6U);
                tok->state = GRAVITY_TOK_AFTER_DOCTYPE_SYSTEM_KEYWORD;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_INVALID_CHAR_SEQUENCE_AFTER_DOCTYPE_NAME, cl, cc);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_BOGUS_DOCTYPE;
            }
            break;
        }

        case GRAVITY_TOK_AFTER_DOCTYPE_PUBLIC_KEYWORD: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                tok->state = GRAVITY_TOK_BEFORE_DOCTYPE_PUBLIC_ID;
            } else if (cp == '"') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_WHITESPACE_AFTER_DOCTYPE_PUBLIC_KEYWORD, tok->err_line, tok->err_col);
                tok->has_public_id = true;
                tok->public_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_PUBLIC_ID_DOUBLE_QUOTED;
            } else if (cp == '\'') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_WHITESPACE_AFTER_DOCTYPE_PUBLIC_KEYWORD, tok->err_line, tok->err_col);
                tok->has_public_id = true;
                tok->public_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_PUBLIC_ID_SINGLE_QUOTED;
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_DOCTYPE_PUBLIC_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_PUBLIC_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_BOGUS_DOCTYPE;
            }
            break;
        }

        case GRAVITY_TOK_BEFORE_DOCTYPE_PUBLIC_ID: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                /* ignore */
            } else if (cp == '"') {
                tok->has_public_id = true;
                tok->public_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_PUBLIC_ID_DOUBLE_QUOTED;
            } else if (cp == '\'') {
                tok->has_public_id = true;
                tok->public_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_PUBLIC_ID_SINGLE_QUOTED;
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_DOCTYPE_PUBLIC_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_PUBLIC_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_BOGUS_DOCTYPE;
            }
            break;
        }

        case GRAVITY_TOK_DOCTYPE_PUBLIC_ID_DOUBLE_QUOTED: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '"') {
                tok->state = GRAVITY_TOK_AFTER_DOCTYPE_PUBLIC_ID;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->public_id, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_ABRUPT_DOCTYPE_PUBLIC_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                append_cp_wtf8(tok->public_id, cp);
            }
            break;
        }

        case GRAVITY_TOK_DOCTYPE_PUBLIC_ID_SINGLE_QUOTED: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '\'') {
                tok->state = GRAVITY_TOK_AFTER_DOCTYPE_PUBLIC_ID;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->public_id, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_ABRUPT_DOCTYPE_PUBLIC_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                append_cp_wtf8(tok->public_id, cp);
            }
            break;
        }

        case GRAVITY_TOK_AFTER_DOCTYPE_PUBLIC_ID: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                tok->state = GRAVITY_TOK_BETWEEN_DOCTYPE_PUBLIC_AND_SYSTEM_IDS;
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == '"') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_WHITESPACE_BETWEEN_DOCTYPE_PUBLIC_AND_SYSTEM_IDENTIFIERS, tok->err_line, tok->err_col);
                tok->has_system_id = true;
                tok->system_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_SYSTEM_ID_DOUBLE_QUOTED;
            } else if (cp == '\'') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_WHITESPACE_BETWEEN_DOCTYPE_PUBLIC_AND_SYSTEM_IDENTIFIERS, tok->err_line, tok->err_col);
                tok->has_system_id = true;
                tok->system_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_SYSTEM_ID_SINGLE_QUOTED;
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_BOGUS_DOCTYPE;
            }
            break;
        }

        case GRAVITY_TOK_BETWEEN_DOCTYPE_PUBLIC_AND_SYSTEM_IDS: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                /* ignore */
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == '"') {
                tok->has_system_id = true;
                tok->system_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_SYSTEM_ID_DOUBLE_QUOTED;
            } else if (cp == '\'') {
                tok->has_system_id = true;
                tok->system_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_SYSTEM_ID_SINGLE_QUOTED;
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_BOGUS_DOCTYPE;
            }
            break;
        }

        case GRAVITY_TOK_AFTER_DOCTYPE_SYSTEM_KEYWORD: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                tok->state = GRAVITY_TOK_BEFORE_DOCTYPE_SYSTEM_ID;
            } else if (cp == '"') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_WHITESPACE_AFTER_DOCTYPE_SYSTEM_KEYWORD, tok->err_line, tok->err_col);
                tok->has_system_id = true;
                tok->system_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_SYSTEM_ID_DOUBLE_QUOTED;
            } else if (cp == '\'') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_WHITESPACE_AFTER_DOCTYPE_SYSTEM_KEYWORD, tok->err_line, tok->err_col);
                tok->has_system_id = true;
                tok->system_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_SYSTEM_ID_SINGLE_QUOTED;
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_BOGUS_DOCTYPE;
            }
            break;
        }

        case GRAVITY_TOK_BEFORE_DOCTYPE_SYSTEM_ID: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                /* ignore */
            } else if (cp == '"') {
                tok->has_system_id = true;
                tok->system_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_SYSTEM_ID_DOUBLE_QUOTED;
            } else if (cp == '\'') {
                tok->has_system_id = true;
                tok->system_id.clear();
                tok->state = GRAVITY_TOK_DOCTYPE_SYSTEM_ID_SINGLE_QUOTED;
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_BOGUS_DOCTYPE;
            }
            break;
        }

        case GRAVITY_TOK_DOCTYPE_SYSTEM_ID_DOUBLE_QUOTED: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '"') {
                tok->state = GRAVITY_TOK_AFTER_DOCTYPE_SYSTEM_ID;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->system_id, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_ABRUPT_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                append_cp_wtf8(tok->system_id, cp);
            }
            break;
        }

        case GRAVITY_TOK_DOCTYPE_SYSTEM_ID_SINGLE_QUOTED: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '\'') {
                tok->state = GRAVITY_TOK_AFTER_DOCTYPE_SYSTEM_ID;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->system_id, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == '>') {
                emit_error(tok, GRAVITY_HTML_ERR_ABRUPT_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                append_cp_wtf8(tok->system_id, cp);
            }
            break;
        }

        case GRAVITY_TOK_AFTER_DOCTYPE_SYSTEM_ID: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_whitespace_cp(cp)) {
                /* ignore */
            } else if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_DOCTYPE, tok->err_line, tok->err_col);
                tok->force_quirks = true;
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            } else {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_CHAR_AFTER_DOCTYPE_SYSTEM_IDENTIFIER, tok->err_line, tok->err_col);
                tok->queue_head -= 1U;
                tok->state = GRAVITY_TOK_BOGUS_DOCTYPE;
            }
            break;
        }

        case GRAVITY_TOK_BOGUS_DOCTYPE: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '>') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
            } else if (cp == kEofCodePoint) {
                emit_current_token(tok);
                emit_eof(tok);
                return false;
            }
            break;
        }

        case GRAVITY_TOK_CDATA_SECTION: {
            const uint32_t cp = consume_cp(tok);
            if (cp == ']') {
                tok->state = GRAVITY_TOK_CDATA_SECTION_BRACKET;
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_CDATA, tok->err_line, tok->err_col);
                emit_eof(tok);
                return false;
            } else {
                emit_char(tok, cp);
            }
            break;
        }

        case GRAVITY_TOK_CDATA_SECTION_BRACKET: {
            if (peek_cp(tok, 0U) == ']') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_CDATA_SECTION_END;
            } else {
                emit_char(tok, ']');
                tok->state = GRAVITY_TOK_CDATA_SECTION;
            }
            break;
        }

        case GRAVITY_TOK_CDATA_SECTION_END: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == ']') {
                consume_cp(tok);
                emit_char(tok, ']');
            } else if (cp == '>') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
            } else {
                emit_char(tok, ']');
                emit_char(tok, ']');
                tok->state = GRAVITY_TOK_CDATA_SECTION;
            }
            break;
        }

        /* WHATWG HTML 13.2.5.72 - 13.2.5.76 Processing Instruction States */
        case GRAVITY_TOK_PI_OPEN: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_alpha(cp) || cp == '_') {
                tok->current_kind = GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION;
                tok->pi_target.clear();
                tok->pi_eof_line = 1U;
                tok->pi_eof_col = 1U;
                tok->pi_quote = '\0';
                tok->text_buf.clear();
                tok->temp_buf = "?";
                tok->state = GRAVITY_TOK_PI_TARGET;
            } else if (cp == kEofCodePoint) {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION, cl, cc);
                emit_eof(tok);
                return false;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_INVALID_FIRST_CHAR_OF_PI_TARGET, cl, cc);
                tok->current_kind = GRAVITY_HTML_TOK_COMMENT;
                tok->text_buf = "?";
                tok->state = GRAVITY_TOK_BOGUS_COMMENT;
            }
            break;
        }

        case GRAVITY_TOK_PI_TARGET: {
            const uint32_t cp = consume_cp(tok);
            if (is_ascii_alnum(cp) || cp == '-' || cp == '_') {
                tok->pi_target.push_back(static_cast<char>(cp));
                tok->temp_buf.push_back(static_cast<char>(cp));
            } else {
                const bool is_xml_target =
                    tok->pi_target.size() >= 3U &&
                    ascii_lower_cp(static_cast<unsigned char>(tok->pi_target[0])) == 'x' &&
                    ascii_lower_cp(static_cast<unsigned char>(tok->pi_target[1])) == 'm' &&
                    ascii_lower_cp(static_cast<unsigned char>(tok->pi_target[2])) == 'l';
                if (is_xml_target &&
                    (is_ascii_whitespace_cp(cp) || cp == '>' || cp == '?' || cp == kEofCodePoint)) {
                    tok->current_kind = GRAVITY_HTML_TOK_COMMENT;
                    tok->text_buf = tok->temp_buf;
                    if (cp != kEofCodePoint) {
                        tok->queue_head -= 1U;
                    }
                    tok->state = GRAVITY_TOK_BOGUS_COMMENT;
                    break;
                }
                if (is_ascii_whitespace_cp(cp)) {
                    tok->pi_eof_line = tok->err_line;
                    tok->pi_eof_col = tok->err_col;
                    tok->state = GRAVITY_TOK_AFTER_PI_TARGET;
                } else if (cp == '>') {
                    tok->state = GRAVITY_TOK_DATA;
                    emit_current_token(tok);
                } else if (cp == '?') {
                    tok->pi_eof_line = tok->err_line;
                    tok->pi_eof_col = tok->err_col;
                    tok->state = GRAVITY_TOK_PI_QUESTIONABLE;
                } else if (cp == kEofCodePoint) {
                    emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION, tok->err_line, tok->err_col);
                    emit_eof(tok);
                    return false;
                } else {
                    tok->current_kind = GRAVITY_HTML_TOK_COMMENT;
                    tok->text_buf = tok->temp_buf;
                    tok->queue_head -= 1U;
                    tok->state = GRAVITY_TOK_BOGUS_COMMENT;
                }
            }
            break;
        }

        case GRAVITY_TOK_AFTER_PI_TARGET: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_whitespace_cp(cp)) {
                consume_cp(tok);
            } else if (cp == '>') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == '?') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_PI_QUESTIONABLE;
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION,
                           tok->pi_eof_line, tok->pi_eof_col);
                emit_eof(tok);
                return false;
            } else {
                tok->state = GRAVITY_TOK_PI_DATA;
            }
            break;
        }

        case GRAVITY_TOK_PI_DATA: {
            const uint32_t cp = consume_cp(tok);
            if (cp == '>' && tok->pi_quote == '\0') {
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == '?') {
                tok->state = GRAVITY_TOK_PI_QUESTIONABLE;
            } else if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_NULL)) {
                emit_error(tok, GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER, tok->err_line, tok->err_col);
                append_cp_wtf8(tok->text_buf, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION,
                           tok->pi_eof_line, tok->pi_eof_col);
                emit_eof(tok);
                return false;
            } else {
                if (tok->pi_quote == '\0' && (cp == '\'' || cp == '"')) {
                    tok->pi_quote = static_cast<char>(cp);
                } else if (tok->pi_quote != '\0' &&
                           cp == static_cast<uint32_t>(static_cast<unsigned char>(tok->pi_quote))) {
                    tok->pi_quote = '\0';
                }
                append_cp_wtf8(tok->text_buf, cp);
            }
            break;
        }

        case GRAVITY_TOK_PI_QUESTIONABLE: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == '>') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_DATA;
                emit_current_token(tok);
            } else if (cp == '?') {
                consume_cp(tok);
                tok->text_buf.push_back('?');
            } else if (cp == kEofCodePoint) {
                emit_error(tok, GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION,
                           tok->pi_eof_line, tok->pi_eof_col);
                emit_eof(tok);
                return false;
            } else {
                tok->text_buf.push_back('?');
                tok->state = GRAVITY_TOK_PI_DATA;
            }
            break;
        }

        /* WHATWG HTML 13.2.5.77 - 13.2.5.84 Character Reference States */
        case GRAVITY_TOK_CHAR_REF: {
            tok->temp_buf = "&";
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_alnum(cp)) {
                tok->state = GRAVITY_TOK_NAMED_CHAR_REF;
            } else if (cp == '#') {
                consume_cp(tok);
                tok->temp_buf.push_back('#');
                tok->state = GRAVITY_TOK_NUMERIC_CHAR_REF;
            } else {
                flush_temp_buf(tok);
                tok->state = tok->return_state;
            }
            break;
        }

        case GRAVITY_TOK_NAMED_CHAR_REF: {
            run_named_char_ref(tok);
            break;
        }

        case GRAVITY_TOK_AMBIGUOUS_AMPERSAND: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_alnum(cp)) {
                consume_cp(tok);
                flush_code_point_to_return_state(tok, cp);
            } else {
                if (cp == ';') {
                    current_pos(tok, &cl, &cc);
                    emit_error(tok, GRAVITY_HTML_ERR_UNKNOWN_NAMED_CHAR_REF, cl, cc);
                }
                tok->state = tok->return_state;
            }
            break;
        }

        case GRAVITY_TOK_NUMERIC_CHAR_REF: {
            tok->char_ref_code = 0U;
            const uint32_t cp = peek_cp(tok, 0U);
            if (cp == 'x' || cp == 'X') {
                consume_cp(tok);
                tok->temp_buf.push_back(static_cast<char>(cp));
                tok->state = GRAVITY_TOK_HEX_CHAR_REF_START;
            } else if (is_ascii_digit(cp)) {
                tok->state = GRAVITY_TOK_DECIMAL_CHAR_REF;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_ABSENCE_OF_DIGITS_IN_NUMERIC_CHAR_REF, cl, cc);
                flush_temp_buf(tok);
                tok->state = tok->return_state;
            }
            break;
        }

        case GRAVITY_TOK_HEX_CHAR_REF_START: {
            if (is_ascii_hex_digit(peek_cp(tok, 0U))) {
                tok->state = GRAVITY_TOK_HEX_CHAR_REF;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_ABSENCE_OF_DIGITS_IN_NUMERIC_CHAR_REF, cl, cc);
                flush_temp_buf(tok);
                tok->state = tok->return_state;
            }
            break;
        }

        case GRAVITY_TOK_DECIMAL_CHAR_REF: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_digit(cp)) {
                consume_cp(tok);
                const uint32_t digit = cp - '0';
                if (tok->char_ref_code < kMaxCodePointSentinel) {
                    const uint64_t next_val =
                        static_cast<uint64_t>(tok->char_ref_code) * GRAVITY_RADIX_DECIMAL + digit;
                    tok->char_ref_code = next_val > static_cast<uint64_t>(GRAVITY_UNICODE_MAX_CODE_POINT)
                                             ? kMaxCodePointSentinel
                                             : static_cast<uint32_t>(next_val);
                }
            } else if (cp == ';') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_NUMERIC_CHAR_REF_END;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_SEMICOLON_AFTER_CHAR_REF, cl, cc);
                tok->state = GRAVITY_TOK_NUMERIC_CHAR_REF_END;
            }
            break;
        }

        case GRAVITY_TOK_HEX_CHAR_REF: {
            const uint32_t cp = peek_cp(tok, 0U);
            if (is_ascii_hex_digit(cp)) {
                consume_cp(tok);
                const uint32_t digit = hex_value(cp);
                if (tok->char_ref_code < kMaxCodePointSentinel) {
                    const uint64_t next_val =
                        static_cast<uint64_t>(tok->char_ref_code) * GRAVITY_RADIX_HEXADECIMAL + digit;
                    tok->char_ref_code = next_val > static_cast<uint64_t>(GRAVITY_UNICODE_MAX_CODE_POINT)
                                             ? kMaxCodePointSentinel
                                             : static_cast<uint32_t>(next_val);
                }
            } else if (cp == ';') {
                consume_cp(tok);
                tok->state = GRAVITY_TOK_NUMERIC_CHAR_REF_END;
            } else {
                current_pos(tok, &cl, &cc);
                emit_error(tok, GRAVITY_HTML_ERR_MISSING_SEMICOLON_AFTER_CHAR_REF, cl, cc);
                tok->state = GRAVITY_TOK_NUMERIC_CHAR_REF_END;
            }
            break;
        }

        case GRAVITY_TOK_NUMERIC_CHAR_REF_END: {
            current_pos(tok, &cl, &cc);
            uint32_t num = tok->char_ref_code;
            if (num == 0U) {
                emit_error(tok, GRAVITY_HTML_ERR_NULL_CHAR_REF, cl, cc);
                num = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
            } else if (num > static_cast<uint32_t>(GRAVITY_UNICODE_MAX_CODE_POINT)) {
                emit_error(tok, GRAVITY_HTML_ERR_CHAR_REF_OUTSIDE_UNICODE_RANGE, cl, cc);
                num = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
            } else if (is_surrogate(num)) {
                emit_error(tok, GRAVITY_HTML_ERR_SURROGATE_CHAR_REF, cl, cc);
                num = static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
            } else if (is_noncharacter(num)) {
                emit_error(tok, GRAVITY_HTML_ERR_NONCHARACTER_CHAR_REF, cl, cc);
            } else if (num == static_cast<uint32_t>(GRAVITY_UNICODE_CR) ||
                       (is_control_cp(num) && !is_ascii_whitespace_cp(num))) {
                emit_error(tok, GRAVITY_HTML_ERR_CONTROL_CHAR_REFERENCE, cl, cc);
                if (num >= static_cast<uint32_t>(GRAVITY_UNICODE_C1_START) &&
                    num <= static_cast<uint32_t>(GRAVITY_UNICODE_C1_END)) {
                    num = kNumericRefC1Replacements[num - static_cast<uint32_t>(GRAVITY_UNICODE_C1_START)];
                }
            }
            tok->temp_buf.clear();
            flush_code_point_to_return_state(tok, num);
            tok->state = tok->return_state;
            break;
        }
    }
    return true;
}

void pump_tokenizer(GravityHtmlTokenizer* tok) {
    while (!tok->pause_requested && can_process_next(tok)) {
        if (!step_state_machine(tok)) {
            break;
        }
        compact_queue(tok);
    }
}

bool fast_path_try_ascii_data(GravityHtmlTokenizer* tok, const uint8_t* utf8, size_t len, size_t* consumed) {
    if (tok->state != GRAVITY_TOK_DATA || tok->queue_head < tok->queue.size() ||
        tok->pending_cr || tok->utf8_needed != 0U || !tok->saw_first_cp) {
        return false;
    }
    const size_t run = gravity_simd_scan_ascii_html_text(utf8, len);
    if (run == 0U) {
        return false;
    }
    /* Update line/col over the plain ASCII span observationally equivalent to push_preprocessed_cp */
    for (size_t i = 0U; i < run; ++i) {
        if (utf8[i] == static_cast<uint8_t>(GRAVITY_UNICODE_LF)) {
            tok->cursor_line += 1U;
            tok->cursor_col = 1U;
        } else {
            tok->cursor_col += 1U;
        }
    }
    tok->char_accum.append(reinterpret_cast<const char*>(utf8), run);
    *consumed = run;
    return true;
}

} /* namespace */

extern "C" {

const char* gravity_html_parse_error_name(GravityHtmlParseErrorCode code) {
    switch (code) {
        case GRAVITY_HTML_ERR_NONE: return "none";
        case GRAVITY_HTML_ERR_ABRUPT_CLOSING_OF_EMPTY_COMMENT: return "abrupt-closing-of-empty-comment";
        case GRAVITY_HTML_ERR_ABRUPT_DOCTYPE_PUBLIC_IDENTIFIER: return "abrupt-doctype-public-identifier";
        case GRAVITY_HTML_ERR_ABRUPT_DOCTYPE_SYSTEM_IDENTIFIER: return "abrupt-doctype-system-identifier";
        case GRAVITY_HTML_ERR_ABSENCE_OF_DIGITS_IN_NUMERIC_CHAR_REF: return "absence-of-digits-in-numeric-character-reference";
        case GRAVITY_HTML_ERR_CDATA_IN_HTML_CONTENT: return "cdata-in-html-content";
        case GRAVITY_HTML_ERR_CHAR_REF_OUTSIDE_UNICODE_RANGE: return "character-reference-outside-unicode-range";
        case GRAVITY_HTML_ERR_CONTROL_CHAR_IN_INPUT_STREAM: return "control-character-in-input-stream";
        case GRAVITY_HTML_ERR_CONTROL_CHAR_REFERENCE: return "control-character-reference";
        case GRAVITY_HTML_ERR_DUPLICATE_ATTRIBUTE: return "duplicate-attribute";
        case GRAVITY_HTML_ERR_END_TAG_WITH_ATTRIBUTES: return "end-tag-with-attributes";
        case GRAVITY_HTML_ERR_END_TAG_WITH_TRAILING_SOLIDUS: return "end-tag-with-trailing-solidus";
        case GRAVITY_HTML_ERR_EOF_BEFORE_TAG_NAME: return "eof-before-tag-name";
        case GRAVITY_HTML_ERR_EOF_IN_CDATA: return "eof-in-cdata";
        case GRAVITY_HTML_ERR_EOF_IN_COMMENT: return "eof-in-comment";
        case GRAVITY_HTML_ERR_EOF_IN_DOCTYPE: return "eof-in-doctype";
        case GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION: return "eof-in-processing-instruction";
        case GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT: return "eof-in-script-html-comment-like-text";
        case GRAVITY_HTML_ERR_EOF_IN_TAG: return "eof-in-tag";
        case GRAVITY_HTML_ERR_INCORRECTLY_CLOSED_COMMENT: return "incorrectly-closed-comment";
        case GRAVITY_HTML_ERR_INCORRECTLY_OPENED_COMMENT: return "incorrectly-opened-comment";
        case GRAVITY_HTML_ERR_INVALID_CHAR_SEQUENCE_AFTER_DOCTYPE_NAME: return "invalid-character-sequence-after-doctype-name";
        case GRAVITY_HTML_ERR_INVALID_FIRST_CHAR_OF_PI_TARGET: return "invalid-first-character-of-processing-instruction-target";
        case GRAVITY_HTML_ERR_INVALID_FIRST_CHAR_OF_TAG_NAME: return "invalid-first-character-of-tag-name";
        case GRAVITY_HTML_ERR_MISSING_ATTRIBUTE_VALUE: return "missing-attribute-value";
        case GRAVITY_HTML_ERR_MISSING_DOCTYPE_NAME: return "missing-doctype-name";
        case GRAVITY_HTML_ERR_MISSING_DOCTYPE_PUBLIC_IDENTIFIER: return "missing-doctype-public-identifier";
        case GRAVITY_HTML_ERR_MISSING_DOCTYPE_SYSTEM_IDENTIFIER: return "missing-doctype-system-identifier";
        case GRAVITY_HTML_ERR_MISSING_END_TAG_NAME: return "missing-end-tag-name";
        case GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_PUBLIC_IDENTIFIER: return "missing-quote-before-doctype-public-identifier";
        case GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_SYSTEM_IDENTIFIER: return "missing-quote-before-doctype-system-identifier";
        case GRAVITY_HTML_ERR_MISSING_SEMICOLON_AFTER_CHAR_REF: return "missing-semicolon-after-character-reference";
        case GRAVITY_HTML_ERR_MISSING_WHITESPACE_AFTER_DOCTYPE_PUBLIC_KEYWORD: return "missing-whitespace-after-doctype-public-keyword";
        case GRAVITY_HTML_ERR_MISSING_WHITESPACE_AFTER_DOCTYPE_SYSTEM_KEYWORD: return "missing-whitespace-after-doctype-system-keyword";
        case GRAVITY_HTML_ERR_MISSING_WHITESPACE_BEFORE_DOCTYPE_NAME: return "missing-whitespace-before-doctype-name";
        case GRAVITY_HTML_ERR_MISSING_WHITESPACE_BETWEEN_ATTRIBUTES: return "missing-whitespace-between-attributes";
        case GRAVITY_HTML_ERR_MISSING_WHITESPACE_BETWEEN_DOCTYPE_PUBLIC_AND_SYSTEM_IDENTIFIERS: return "missing-whitespace-between-doctype-public-and-system-identifiers";
        case GRAVITY_HTML_ERR_NESTED_COMMENT: return "nested-comment";
        case GRAVITY_HTML_ERR_NONCHARACTER_CHAR_REF: return "noncharacter-character-reference";
        case GRAVITY_HTML_ERR_NONCHARACTER_IN_INPUT_STREAM: return "noncharacter-in-input-stream";
        case GRAVITY_HTML_ERR_NULL_CHAR_REF: return "null-character-reference";
        case GRAVITY_HTML_ERR_SURROGATE_CHAR_REF: return "surrogate-character-reference";
        case GRAVITY_HTML_ERR_SURROGATE_IN_INPUT_STREAM: return "surrogate-in-input-stream";
        case GRAVITY_HTML_ERR_UNEXPECTED_CHAR_AFTER_DOCTYPE_SYSTEM_IDENTIFIER: return "unexpected-character-after-doctype-system-identifier";
        case GRAVITY_HTML_ERR_UNEXPECTED_CHAR_IN_ATTRIBUTE_NAME: return "unexpected-character-in-attribute-name";
        case GRAVITY_HTML_ERR_UNEXPECTED_CHAR_IN_UNQUOTED_ATTRIBUTE_VALUE: return "unexpected-character-in-unquoted-attribute-value";
        case GRAVITY_HTML_ERR_UNEXPECTED_EQUALS_SIGN_BEFORE_ATTRIBUTE_NAME: return "unexpected-equals-sign-before-attribute-name";
        case GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER: return "unexpected-null-character";
        case GRAVITY_HTML_ERR_UNEXPECTED_SOLIDUS_IN_TAG: return "unexpected-solidus-in-tag";
        case GRAVITY_HTML_ERR_UNKNOWN_NAMED_CHAR_REF: return "unknown-named-character-reference";
        case GRAVITY_HTML_ERR_UNEXPECTED_QUESTION_MARK_INSTEAD_OF_TAG_NAME: return "unexpected-question-mark-instead-of-tag-name";
        case GRAVITY_HTML_ERR_TREE_CONSTRUCTION: return "tree-construction-error";
    }
    return "unknown";
}

GravityHtmlLimits gravity_html_default_limits(void) {
    GravityHtmlLimits lim{};
    lim.max_open_elements_depth = static_cast<size_t>(GRAVITY_DEFAULT_MAX_OPEN_ELEMENTS_DEPTH);
    lim.max_arena_bytes = static_cast<size_t>(GRAVITY_DEFAULT_MAX_ARENA_BYTES);
    lim.max_attributes_per_token = static_cast<size_t>(GRAVITY_DEFAULT_MAX_ATTRIBUTES_PER_TOKEN);
    lim.max_reparse_switches = static_cast<size_t>(GRAVITY_DEFAULT_MAX_REPARSE_SWITCHES);
    lim.max_parse_errors = 0U;
    lim.max_document_write_depth = static_cast<size_t>(GRAVITY_HTML_MAX_DOC_WRITE_DEPTH);
    return lim;
}

GravityHtmlTokenizer* gravity_html_tokenizer_create(const GravityHtmlTokenizerConfig* config) {
    const GravityAllocator* alloc =
        (config != nullptr && config->allocator != nullptr)
            ? config->allocator
            : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityHtmlTokenizer), alignof(GravityHtmlTokenizer));
    if (mem == nullptr) {
        return nullptr;
    }
    auto* tok = new (mem) GravityHtmlTokenizer{};
    tok->allocator = alloc;
    if (config != nullptr) {
        tok->limits = config->limits;
        tok->on_token = config->on_token;
        tok->token_ctx = config->token_ctx;
        tok->on_error = config->on_error;
        tok->error_ctx = config->error_ctx;
        tok->discard_bom = config->discard_bom;
        tok->xml_infoset_coercion = config->xml_infoset_coercion;
        tok->bogus_comment_on_question_mark = config->bogus_comment_on_question_mark;
    } else {
        tok->limits = gravity_html_default_limits();
    }
    return tok;
}

void gravity_html_tokenizer_destroy(GravityHtmlTokenizer* tok) {
    if (tok == nullptr) {
        return;
    }
    const GravityAllocator* alloc = tok->allocator;
    tok->~GravityHtmlTokenizer();
    gravity_free_aligned(alloc, tok, sizeof(GravityHtmlTokenizer), alignof(GravityHtmlTokenizer));
}

void gravity_html_tokenizer_set_state(GravityHtmlTokenizer* tok, GravityHtmlTokenizerState state) {
    if (tok != nullptr) {
        tok->state = state;
    }
}

void gravity_html_tokenizer_set_last_start_tag(GravityHtmlTokenizer* tok, const char* name, size_t len) {
    if (tok != nullptr) {
        tok->last_start_tag.assign(name != nullptr ? name : "", len);
    }
}

void gravity_html_tokenizer_set_allow_cdata(GravityHtmlTokenizer* tok, bool allow_cdata) {
    if (tok != nullptr) {
        tok->allow_cdata = allow_cdata;
    }
}

void gravity_html_tokenizer_reset(GravityHtmlTokenizer* tok) {
    if (tok == nullptr) {
        return;
    }
    tok->state = GRAVITY_TOK_DATA;
    tok->return_state = GRAVITY_TOK_DATA;
    tok->last_start_tag.clear();
    tok->queue.clear();
    tok->queue_head = 0U;
    tok->pending_cr = false;
    tok->saw_first_cp = false;
    tok->cursor_line = 1U;
    tok->cursor_col = 1U;
    tok->err_line = 1U;
    tok->err_col = 1U;
    tok->error_count = 0U;
    tok->active_insert_depth = 0U;
    tok->current_item_depth = 0U;
    tok->utf8_cp = 0U;
    tok->utf8_seen = 0U;
    tok->utf8_needed = 0U;
    tok->utf8_lo = 0x80U;
    tok->utf8_hi = 0xBFU;
    tok->tag_name.clear();
    tok->attrs.clear();
    tok->text_buf.clear();
    tok->char_accum.clear();
    tok->doctype_name.clear();
    tok->public_id.clear();
    tok->system_id.clear();
    tok->pi_target.clear();
    tok->pi_eof_line = 1U;
    tok->pi_eof_col = 1U;
    tok->temp_buf.clear();
    tok->char_ref_code = 0U;
    tok->is_eof_feed = false;
    tok->pause_requested = false;
}

GravityStatus gravity_html_tokenizer_feed_codepoints(GravityHtmlTokenizer* tok,
                                                   const uint32_t* cps,
                                                   size_t count,
                                                   bool is_eof) {
    if (tok == nullptr || (cps == nullptr && count > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    for (size_t i = 0U; i < count; ++i) {
        push_preprocessed_cp(tok, cps[i]);
    }
    tok->is_eof_feed = is_eof;
    pump_tokenizer(tok);
    return GRAVITY_OK;
}

void decode_utf8_byte_step(GravityHtmlTokenizer* tok, const uint8_t* utf8, size_t& i) {
    const uint8_t b = utf8[i++];
    if (tok->utf8_needed == 0U) {
        if (b <= static_cast<uint8_t>(GRAVITY_UNICODE_MAX_ASCII)) {
            push_preprocessed_cp(tok, b);
        } else if (b >= 0xC2U && b <= 0xDFU) {
            tok->utf8_needed = 1U;
            tok->utf8_cp = static_cast<uint32_t>(b & 0x1FU);
        } else if (b >= 0xE0U && b <= 0xEFU) {
            if (b == 0xE0U) {
                tok->utf8_lo = 0xA0U;
            } else if (b == 0xEDU) {
                tok->utf8_hi = 0x9FU;
            }
            tok->utf8_needed = 2U;
            tok->utf8_cp = static_cast<uint32_t>(b & 0x0FU);
        } else if (b >= 0xF0U && b <= 0xF4U) {
            if (b == 0xF0U) {
                tok->utf8_lo = 0x90U;
            } else if (b == 0xF4U) {
                tok->utf8_hi = 0x8FU;
            }
            tok->utf8_needed = 3U;
            tok->utf8_cp = static_cast<uint32_t>(b & 0x07U);
        } else {
            push_preprocessed_cp(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
        }
    } else {
        if (b < tok->utf8_lo || b > tok->utf8_hi) {
            tok->utf8_cp = 0U;
            tok->utf8_seen = 0U;
            tok->utf8_needed = 0U;
            tok->utf8_lo = 0x80U;
            tok->utf8_hi = 0xBFU;
            push_preprocessed_cp(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
            --i;
            return;
        }
        tok->utf8_lo = 0x80U;
        tok->utf8_hi = 0xBFU;
        tok->utf8_cp = (tok->utf8_cp << 6U) | static_cast<uint32_t>(b & 0x3FU);
        tok->utf8_seen += 1U;
        if (tok->utf8_seen == tok->utf8_needed) {
            const uint32_t cp = tok->utf8_cp;
            tok->utf8_cp = 0U;
            tok->utf8_seen = 0U;
            tok->utf8_needed = 0U;
            push_preprocessed_cp(tok, cp);
        }
    }
}

void gravity_html_tokenizer_request_pause(GravityHtmlTokenizer* tok) {
    if (tok != nullptr) tok->pause_requested = true;
}

void gravity_html_tokenizer_resume(GravityHtmlTokenizer* tok) {
    if (tok != nullptr) tok->pause_requested = false;
}

GravityStatus gravity_html_tokenizer_insert_utf8(GravityHtmlTokenizer* tok,
                                                 const uint8_t* utf8,
                                                 size_t len) {
    if (tok == nullptr || (utf8 == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (len == 0U) return GRAVITY_OK;

    std::vector<InputItem> saved_tail(
        tok->queue.begin() + static_cast<std::ptrdiff_t>(tok->queue_head),
        tok->queue.end());
    tok->queue.resize(tok->queue_head);

    const bool saved_pending_cr = tok->pending_cr;
    const uint32_t saved_cp = tok->utf8_cp;
    const uint8_t saved_seen = tok->utf8_seen;
    const uint8_t saved_needed = tok->utf8_needed;
    const uint8_t saved_lo = tok->utf8_lo;
    const uint8_t saved_hi = tok->utf8_hi;
    const size_t saved_insert_depth = tok->active_insert_depth;

    tok->pending_cr = false;
    tok->utf8_cp = 0U;
    tok->utf8_seen = 0U;
    tok->utf8_needed = 0U;
    tok->utf8_lo = 0x80U;
    tok->utf8_hi = 0xBFU;
    tok->active_insert_depth = tok->current_item_depth + 1U;

    size_t i = 0U;
    while (i < len) {
        decode_utf8_byte_step(tok, utf8, i);
    }
    if (tok->utf8_needed != 0U) {
        tok->utf8_cp = 0U;
        tok->utf8_seen = 0U;
        tok->utf8_needed = 0U;
        tok->utf8_lo = 0x80U;
        tok->utf8_hi = 0xBFU;
        push_preprocessed_cp(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
    }
    if (tok->pending_cr) {
        tok->pending_cr = false;
        if (!saved_tail.empty() &&
            saved_tail.front().cp == static_cast<uint32_t>(GRAVITY_UNICODE_LF)) {
            saved_tail.erase(saved_tail.begin());
        }
    }

    tok->queue.insert(tok->queue.end(), saved_tail.begin(), saved_tail.end());
    tok->pending_cr = saved_pending_cr;
    tok->utf8_cp = saved_cp;
    tok->utf8_seen = saved_seen;
    tok->utf8_needed = saved_needed;
    tok->utf8_lo = saved_lo;
    tok->utf8_hi = saved_hi;
    tok->active_insert_depth = saved_insert_depth;
    return GRAVITY_OK;
}

size_t gravity_html_tokenizer_insert_depth(const GravityHtmlTokenizer* tok) {
    return tok != nullptr ? tok->current_item_depth : 0U;
}

GravityStatus gravity_html_tokenizer_feed_utf8_step(GravityHtmlTokenizer* tok,
                                                  const uint8_t* utf8,
                                                  size_t len,
                                                  bool is_eof,
                                                  size_t* out_consumed,
                                                  bool* out_paused) {
    if (tok == nullptr || (utf8 == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }

    if (!tok->pause_requested && can_process_next(tok)) {
        tok->is_eof_feed = false;
        pump_tokenizer(tok);
    }

    size_t i = 0U;
    while (i < len && !tok->pause_requested) {
        size_t fast_consumed = 0U;
        if (fast_path_try_ascii_data(tok, utf8 + i, len - i, &fast_consumed)) {
            i += fast_consumed;
            continue;
        }

        decode_utf8_byte_step(tok, utf8, i);

        if (!tok->pause_requested && can_process_next(tok)) {
            tok->is_eof_feed = false;
            pump_tokenizer(tok);
        }
    }

    if (!tok->pause_requested && is_eof && tok->utf8_needed != 0U) {
        tok->utf8_needed = 0U;
        tok->utf8_seen = 0U;
        tok->utf8_cp = 0U;
        tok->utf8_lo = 0x80U;
        tok->utf8_hi = 0xBFU;
        push_preprocessed_cp(tok, static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT));
    }

    if (!tok->pause_requested) {
        tok->is_eof_feed = is_eof && (i == len);
        pump_tokenizer(tok);
        if (!tok->pause_requested && !tok->is_eof_feed && !tok->char_accum.empty()) {
            flush_chars(tok);
        }
    }

    if (out_consumed != nullptr) *out_consumed = i;
    if (out_paused != nullptr) *out_paused = tok->pause_requested;
    return GRAVITY_OK;
}

GravityStatus gravity_html_tokenizer_feed_utf8(GravityHtmlTokenizer* tok,
                                             const uint8_t* utf8,
                                             size_t len,
                                             bool is_eof) {
    return gravity_html_tokenizer_feed_utf8_step(tok, utf8, len, is_eof, nullptr, nullptr);
}

} /* extern "C" */
