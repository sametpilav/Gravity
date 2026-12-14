#ifndef GRAVITY_HTML_HTML_H
#define GRAVITY_HTML_HTML_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"
#include "gravity/dom/dom.h"
#include "gravity/encoding/encoding.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GravityHtmlParseErrorCode {
    GRAVITY_HTML_ERR_NONE = 0,
    GRAVITY_HTML_ERR_ABRUPT_CLOSING_OF_EMPTY_COMMENT,
    GRAVITY_HTML_ERR_ABRUPT_DOCTYPE_PUBLIC_IDENTIFIER,
    GRAVITY_HTML_ERR_ABRUPT_DOCTYPE_SYSTEM_IDENTIFIER,
    GRAVITY_HTML_ERR_ABSENCE_OF_DIGITS_IN_NUMERIC_CHAR_REF,
    GRAVITY_HTML_ERR_CDATA_IN_HTML_CONTENT,
    GRAVITY_HTML_ERR_CHAR_REF_OUTSIDE_UNICODE_RANGE,
    GRAVITY_HTML_ERR_CONTROL_CHAR_IN_INPUT_STREAM,
    GRAVITY_HTML_ERR_CONTROL_CHAR_REFERENCE,
    GRAVITY_HTML_ERR_DUPLICATE_ATTRIBUTE,
    GRAVITY_HTML_ERR_END_TAG_WITH_ATTRIBUTES,
    GRAVITY_HTML_ERR_END_TAG_WITH_TRAILING_SOLIDUS,
    GRAVITY_HTML_ERR_EOF_BEFORE_TAG_NAME,
    GRAVITY_HTML_ERR_EOF_IN_CDATA,
    GRAVITY_HTML_ERR_EOF_IN_COMMENT,
    GRAVITY_HTML_ERR_EOF_IN_DOCTYPE,
    GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION,
    GRAVITY_HTML_ERR_EOF_IN_SCRIPT_HTML_COMMENT_LIKE_TEXT,
    GRAVITY_HTML_ERR_EOF_IN_TAG,
    GRAVITY_HTML_ERR_INCORRECTLY_CLOSED_COMMENT,
    GRAVITY_HTML_ERR_INCORRECTLY_OPENED_COMMENT,
    GRAVITY_HTML_ERR_INVALID_CHAR_SEQUENCE_AFTER_DOCTYPE_NAME,
    GRAVITY_HTML_ERR_INVALID_FIRST_CHAR_OF_PI_TARGET,
    GRAVITY_HTML_ERR_INVALID_FIRST_CHAR_OF_TAG_NAME,
    GRAVITY_HTML_ERR_MISSING_ATTRIBUTE_VALUE,
    GRAVITY_HTML_ERR_MISSING_DOCTYPE_NAME,
    GRAVITY_HTML_ERR_MISSING_DOCTYPE_PUBLIC_IDENTIFIER,
    GRAVITY_HTML_ERR_MISSING_DOCTYPE_SYSTEM_IDENTIFIER,
    GRAVITY_HTML_ERR_MISSING_END_TAG_NAME,
    GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_PUBLIC_IDENTIFIER,
    GRAVITY_HTML_ERR_MISSING_QUOTE_BEFORE_DOCTYPE_SYSTEM_IDENTIFIER,
    GRAVITY_HTML_ERR_MISSING_SEMICOLON_AFTER_CHAR_REF,
    GRAVITY_HTML_ERR_MISSING_WHITESPACE_AFTER_DOCTYPE_PUBLIC_KEYWORD,
    GRAVITY_HTML_ERR_MISSING_WHITESPACE_AFTER_DOCTYPE_SYSTEM_KEYWORD,
    GRAVITY_HTML_ERR_MISSING_WHITESPACE_BEFORE_DOCTYPE_NAME,
    GRAVITY_HTML_ERR_MISSING_WHITESPACE_BETWEEN_ATTRIBUTES,
    GRAVITY_HTML_ERR_MISSING_WHITESPACE_BETWEEN_DOCTYPE_PUBLIC_AND_SYSTEM_IDENTIFIERS,
    GRAVITY_HTML_ERR_NESTED_COMMENT,
    GRAVITY_HTML_ERR_NONCHARACTER_CHAR_REF,
    GRAVITY_HTML_ERR_NONCHARACTER_IN_INPUT_STREAM,
    GRAVITY_HTML_ERR_NULL_CHAR_REF,
    GRAVITY_HTML_ERR_SURROGATE_CHAR_REF,
    GRAVITY_HTML_ERR_SURROGATE_IN_INPUT_STREAM,
    GRAVITY_HTML_ERR_UNEXPECTED_CHAR_AFTER_DOCTYPE_SYSTEM_IDENTIFIER,
    GRAVITY_HTML_ERR_UNEXPECTED_CHAR_IN_ATTRIBUTE_NAME,
    GRAVITY_HTML_ERR_UNEXPECTED_CHAR_IN_UNQUOTED_ATTRIBUTE_VALUE,
    GRAVITY_HTML_ERR_UNEXPECTED_EQUALS_SIGN_BEFORE_ATTRIBUTE_NAME,
    GRAVITY_HTML_ERR_UNEXPECTED_NULL_CHARACTER,
    GRAVITY_HTML_ERR_UNEXPECTED_SOLIDUS_IN_TAG,
    GRAVITY_HTML_ERR_UNKNOWN_NAMED_CHAR_REF,
    GRAVITY_HTML_ERR_UNEXPECTED_QUESTION_MARK_INSTEAD_OF_TAG_NAME,
    GRAVITY_HTML_ERR_TREE_CONSTRUCTION
} GravityHtmlParseErrorCode;

const char* gravity_html_parse_error_name(GravityHtmlParseErrorCode code);

typedef enum GravityHtmlTokenizerState {
    GRAVITY_TOK_DATA = 0,
    GRAVITY_TOK_RCDATA,
    GRAVITY_TOK_RAWTEXT,
    GRAVITY_TOK_SCRIPT_DATA,
    GRAVITY_TOK_PLAINTEXT,
    GRAVITY_TOK_TAG_OPEN,
    GRAVITY_TOK_END_TAG_OPEN,
    GRAVITY_TOK_TAG_NAME,
    GRAVITY_TOK_RCDATA_LT,
    GRAVITY_TOK_RCDATA_END_TAG_OPEN,
    GRAVITY_TOK_RCDATA_END_TAG_NAME,
    GRAVITY_TOK_RAWTEXT_LT,
    GRAVITY_TOK_RAWTEXT_END_TAG_OPEN,
    GRAVITY_TOK_RAWTEXT_END_TAG_NAME,
    GRAVITY_TOK_SCRIPT_DATA_LT,
    GRAVITY_TOK_SCRIPT_DATA_END_TAG_OPEN,
    GRAVITY_TOK_SCRIPT_DATA_END_TAG_NAME,
    GRAVITY_TOK_SCRIPT_DATA_ESCAPE_START,
    GRAVITY_TOK_SCRIPT_DATA_ESCAPE_START_DASH,
    GRAVITY_TOK_SCRIPT_DATA_ESCAPED,
    GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH,
    GRAVITY_TOK_SCRIPT_DATA_ESCAPED_DASH_DASH,
    GRAVITY_TOK_SCRIPT_DATA_ESCAPED_LT,
    GRAVITY_TOK_SCRIPT_DATA_ESCAPED_END_TAG_OPEN,
    GRAVITY_TOK_SCRIPT_DATA_ESCAPED_END_TAG_NAME,
    GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPE_START,
    GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED,
    GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_DASH,
    GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_DASH_DASH,
    GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPED_LT,
    GRAVITY_TOK_SCRIPT_DATA_DOUBLE_ESCAPE_END,
    GRAVITY_TOK_BEFORE_ATTR_NAME,
    GRAVITY_TOK_ATTR_NAME,
    GRAVITY_TOK_AFTER_ATTR_NAME,
    GRAVITY_TOK_BEFORE_ATTR_VALUE,
    GRAVITY_TOK_ATTR_VALUE_DOUBLE_QUOTED,
    GRAVITY_TOK_ATTR_VALUE_SINGLE_QUOTED,
    GRAVITY_TOK_ATTR_VALUE_UNQUOTED,
    GRAVITY_TOK_AFTER_ATTR_VALUE_QUOTED,
    GRAVITY_TOK_SELF_CLOSING_START_TAG,
    GRAVITY_TOK_BOGUS_COMMENT,
    GRAVITY_TOK_MARKUP_DECL_OPEN,
    GRAVITY_TOK_COMMENT_START,
    GRAVITY_TOK_COMMENT_START_DASH,
    GRAVITY_TOK_COMMENT,
    GRAVITY_TOK_COMMENT_LT,
    GRAVITY_TOK_COMMENT_LT_BANG,
    GRAVITY_TOK_COMMENT_LT_BANG_DASH,
    GRAVITY_TOK_COMMENT_LT_BANG_DASH_DASH,
    GRAVITY_TOK_COMMENT_END_DASH,
    GRAVITY_TOK_COMMENT_END,
    GRAVITY_TOK_COMMENT_END_BANG,
    GRAVITY_TOK_DOCTYPE,
    GRAVITY_TOK_BEFORE_DOCTYPE_NAME,
    GRAVITY_TOK_DOCTYPE_NAME,
    GRAVITY_TOK_AFTER_DOCTYPE_NAME,
    GRAVITY_TOK_AFTER_DOCTYPE_PUBLIC_KEYWORD,
    GRAVITY_TOK_BEFORE_DOCTYPE_PUBLIC_ID,
    GRAVITY_TOK_DOCTYPE_PUBLIC_ID_DOUBLE_QUOTED,
    GRAVITY_TOK_DOCTYPE_PUBLIC_ID_SINGLE_QUOTED,
    GRAVITY_TOK_AFTER_DOCTYPE_PUBLIC_ID,
    GRAVITY_TOK_BETWEEN_DOCTYPE_PUBLIC_AND_SYSTEM_IDS,
    GRAVITY_TOK_AFTER_DOCTYPE_SYSTEM_KEYWORD,
    GRAVITY_TOK_BEFORE_DOCTYPE_SYSTEM_ID,
    GRAVITY_TOK_DOCTYPE_SYSTEM_ID_DOUBLE_QUOTED,
    GRAVITY_TOK_DOCTYPE_SYSTEM_ID_SINGLE_QUOTED,
    GRAVITY_TOK_AFTER_DOCTYPE_SYSTEM_ID,
    GRAVITY_TOK_BOGUS_DOCTYPE,
    GRAVITY_TOK_CDATA_SECTION,
    GRAVITY_TOK_CDATA_SECTION_BRACKET,
    GRAVITY_TOK_CDATA_SECTION_END,
    GRAVITY_TOK_PI_OPEN,
    GRAVITY_TOK_PI_TARGET,
    GRAVITY_TOK_AFTER_PI_TARGET,
    GRAVITY_TOK_PI_DATA,
    GRAVITY_TOK_PI_QUESTIONABLE,
    GRAVITY_TOK_CHAR_REF,
    GRAVITY_TOK_NAMED_CHAR_REF,
    GRAVITY_TOK_AMBIGUOUS_AMPERSAND,
    GRAVITY_TOK_NUMERIC_CHAR_REF,
    GRAVITY_TOK_HEX_CHAR_REF_START,
    GRAVITY_TOK_HEX_CHAR_REF,
    GRAVITY_TOK_DECIMAL_CHAR_REF,
    GRAVITY_TOK_NUMERIC_CHAR_REF_END
} GravityHtmlTokenizerState;

typedef enum GravityHtmlTokenKind {
    GRAVITY_HTML_TOK_DOCTYPE = 0,
    GRAVITY_HTML_TOK_START_TAG,
    GRAVITY_HTML_TOK_END_TAG,
    GRAVITY_HTML_TOK_COMMENT,
    GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION,
    GRAVITY_HTML_TOK_CHARACTER,
    GRAVITY_HTML_TOK_EOF
} GravityHtmlTokenKind;

typedef struct GravityHtmlTokenAttr {
    GravityStrSpan name;
    GravityStrSpan value;
    bool duplicate;
} GravityHtmlTokenAttr;

typedef struct GravityHtmlToken {
    GravityHtmlTokenKind kind;
    /* DOCTYPE */
    bool has_doctype_name;
    GravityStrSpan doctype_name;
    bool has_public_id;
    GravityStrSpan public_id;
    bool has_system_id;
    GravityStrSpan system_id;
    bool force_quirks;
    /* Tag */
    GravityStrSpan tag_name;
    bool self_closing;
    const GravityHtmlTokenAttr* attrs;
    size_t attr_count;
    /* Comment / Character / PI */
    GravityStrSpan data;
    GravityStrSpan pi_target;
} GravityHtmlToken;

typedef struct GravityHtmlLimits {
    size_t max_open_elements_depth;
    size_t max_arena_bytes;
    size_t max_attributes_per_token;
    size_t max_reparse_switches;
    size_t max_parse_errors;
    size_t max_document_write_depth;
} GravityHtmlLimits;

typedef void (*GravityHtmlTokenCallback)(const GravityHtmlToken* token, void* user_ctx);
typedef void (*GravityHtmlErrorCallback)(GravityHtmlParseErrorCode code,
                                         size_t line,
                                         size_t column,
                                         void* user_ctx);

typedef struct GravityHtmlTokenizer GravityHtmlTokenizer;

typedef struct GravityHtmlTokenizerConfig {
    const GravityAllocator* allocator;
    GravityHtmlLimits limits;
    GravityHtmlTokenCallback on_token;
    void* token_ctx;
    GravityHtmlErrorCallback on_error;
    void* error_ctx;
    bool discard_bom;
    bool xml_infoset_coercion;
    bool bogus_comment_on_question_mark;
} GravityHtmlTokenizerConfig;

GravityHtmlLimits gravity_html_default_limits(void);

GravityHtmlTokenizer* gravity_html_tokenizer_create(const GravityHtmlTokenizerConfig* config);
void gravity_html_tokenizer_destroy(GravityHtmlTokenizer* tok);
void gravity_html_tokenizer_set_state(GravityHtmlTokenizer* tok, GravityHtmlTokenizerState state);
void gravity_html_tokenizer_set_last_start_tag(GravityHtmlTokenizer* tok, const char* name, size_t len);
void gravity_html_tokenizer_set_allow_cdata(GravityHtmlTokenizer* tok, bool allow_cdata);
void gravity_html_tokenizer_reset(GravityHtmlTokenizer* tok);

/**
 * Feeds normalized/unnormalized UTF-8 bytes or raw Unicode code points (for test suites
 * containing literal lone surrogates). Emits tokens via on_token callback.
 */
GravityStatus gravity_html_tokenizer_feed_utf8(GravityHtmlTokenizer* tok,
                                             const uint8_t* utf8,
                                             size_t len,
                                             bool is_eof);
GravityStatus gravity_html_tokenizer_feed_codepoints(GravityHtmlTokenizer* tok,
                                                   const uint32_t* cps,
                                                   size_t count,
                                                   bool is_eof);
GravityStatus gravity_html_tokenizer_feed_utf8_step(GravityHtmlTokenizer* tok,
                                                  const uint8_t* utf8,
                                                  size_t len,
                                                  bool is_eof,
                                                  size_t* out_consumed,
                                                  bool* out_paused);
void gravity_html_tokenizer_request_pause(GravityHtmlTokenizer* tok);
void gravity_html_tokenizer_resume(GravityHtmlTokenizer* tok);
GravityStatus gravity_html_tokenizer_insert_utf8(GravityHtmlTokenizer* tok,
                                                 const uint8_t* utf8,
                                                 size_t len);
size_t gravity_html_tokenizer_insert_depth(const GravityHtmlTokenizer* tok);

typedef GravityStatus (*GravityHtmlScriptFn)(GravityDocument* doc,
                                           GravityNodeId script_elem,
                                           const char* text,
                                           size_t text_len,
                                           GravityOwnedBuffer* out_document_write,
                                           void* user_ctx);

typedef void (*GravityHtmlElementHook)(GravityDocument* doc,
                                       GravityNodeId elem,
                                       const char* tag_utf8,
                                       size_t tag_len,
                                       void* user_ctx);

typedef struct GravityHtmlParseOptions {
    const GravityAllocator* allocator;
    GravityStrSpan transport_encoding_label;
    GravityEncodingId fallback_encoding;
    bool scripting_enabled;
    bool iframe_srcdoc;
    bool track_parse_errors;
    GravityDiagnosticSink diagnostic_sink;
    GravityHtmlLimits limits;
    GravityHtmlScriptFn on_script_end;
    GravityHtmlElementHook on_element_created;
    void* script_ctx;
} GravityHtmlParseOptions;

typedef struct GravityHtmlParser GravityHtmlParser;

GravityHtmlParseOptions gravity_html_default_options(void);

GravityStatus gravity_html_parse_bytes(const uint8_t* bytes,
                                       size_t len,
                                       const GravityHtmlParseOptions* opts,
                                       GravityDocument** out_doc);

GravityStatus gravity_html_parse_utf8(const char* utf8,
                                      size_t len,
                                      const GravityHtmlParseOptions* opts,
                                      GravityDocument** out_doc);

/**
 * Lightweight strict XML 1.0/Namespaces document parser for application/xml,
 * text/xml, application/xhtml+xml, and image/svg+xml resources.
 */
GravityStatus gravity_xml_parse_utf8(const char* utf8,
                                     size_t len,
                                     const char* mime_utf8,
                                     size_t mime_len,
                                     const GravityAllocator* alloc,
                                     void (*on_cdata)(GravityNodeId node, void* ctx),
                                     void* cdata_ctx,
                                     GravityDocument** out_doc);

GravityStatus gravity_html_parse_fragment_utf8(GravityDocument* doc,
                                               GravityNodeId context_elem,
                                               const char* utf8,
                                               size_t len,
                                               const GravityHtmlParseOptions* opts,
                                               GravityNodeId* out_fragment);

GravityHtmlParser* gravity_html_parser_create(const GravityHtmlParseOptions* opts);
GravityHtmlParser* gravity_html_parser_create_for_document(GravityDocument* doc,
                                                           const GravityHtmlParseOptions* opts);
GravityStatus gravity_html_parser_feed(GravityHtmlParser* parser, const uint8_t* bytes, size_t len);
GravityStatus gravity_html_parser_finish(GravityHtmlParser* parser, GravityDocument** out_doc);
GravityStatus gravity_html_parser_finish_attached(GravityHtmlParser* parser);
void gravity_html_parser_destroy(GravityHtmlParser* parser);
GravityEncodingId gravity_html_parser_encoding(const GravityHtmlParser* parser);

/**
 * WHATWG 13.3 Serializing HTML fragments & html5lib/WPT tree-dump format.
 */
GravityStatus gravity_html_serialize(const GravityDocument* doc,
                                     GravityNodeId node,
                                     const GravityAllocator* allocator,
                                     GravityOwnedBuffer* out_utf8);

GravityStatus gravity_html_dump_tree(const GravityDocument* doc,
                                     GravityNodeId root_or_fragment,
                                     const GravityAllocator* allocator,
                                     GravityOwnedBuffer* out_utf8);

GravityStatus gravity_html_get_inner_html(const GravityDocument* doc,
                                          GravityNodeId elem,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_utf8);
GravityStatus gravity_html_set_inner_html(GravityDocument* doc,
                                          GravityNodeId elem,
                                          const char* html_utf8,
                                          size_t len,
                                          const GravityHtmlParseOptions* opts);
GravityStatus gravity_html_get_outer_html(const GravityDocument* doc,
                                          GravityNodeId elem,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_utf8);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_HTML_HTML_H */
