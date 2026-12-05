#ifndef GRAVITY_HTML_TREE_STATE_HPP
#define GRAVITY_HTML_TREE_STATE_HPP

#include "gravity/core/spec_constants.h"
#include "gravity/html/html.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gravity::html_internal {

enum class InsertionMode : uint8_t {
    Initial = 0,
    BeforeHtml,
    BeforeHead,
    InHead,
    InHeadNoscript,
    AfterHead,
    InBody,
    Text,
    InTable,
    InTableText,
    InCaption,
    InColumnGroup,
    InTableBody,
    InRow,
    InCell,
    InSelect,
    InSelectInTable,
    InTemplate,
    AfterBody,
    InFrameset,
    AfterFrameset,
    AfterAfterBody,
    AfterAfterFrameset
};

enum class ScopeKind : uint8_t {
    Default = 0,
    ListItem,
    Button,
    Table,
    Select
};

struct ActiveFormattingEntry {
    bool is_marker = false;
    GravityNodeId node = GRAVITY_NODE_INVALID;
    GravityNamespace ns = GRAVITY_NS_HTML;
    GravityAtom atom = GRAVITY_ATOM_INVALID;
    std::string tag_name;
    std::vector<std::pair<std::string, std::string>> attrs;
};

struct PendingCharToken {
    std::string text;
};

struct TreeBuilder {
    GravityDocument* doc = nullptr;
    GravityAtomTable* atoms = nullptr;
    GravityHtmlTokenizer* tokenizer = nullptr;
    GravityHtmlParseOptions opts{};

    InsertionMode mode = InsertionMode::Initial;
    InsertionMode original_mode = InsertionMode::Initial;
    std::vector<InsertionMode> template_modes;
    std::vector<bool> template_saved_frameset_ok;

    std::vector<GravityNodeId> open_elements;
    std::vector<ActiveFormattingEntry> active_formatting;

    GravityNodeId head_pointer = GRAVITY_NODE_INVALID;
    GravityNodeId form_pointer = GRAVITY_NODE_INVALID;
    GravityNodeId context_element = GRAVITY_NODE_INVALID;

    bool scripting_enabled = false;
    bool frameset_ok = true;
    bool foster_parenting = false;
    bool is_fragment = false;
    bool ignore_next_lf = false;
    bool stop_parsing = false;
    bool paused_for_script = false;
    GravityNodeId pending_script_node = GRAVITY_NODE_INVALID;

    std::string pending_table_text;

    /* Encoding change hook (WHATWG 13.2.3.4) */
    bool encoding_switch_requested = false;
    GravityEncodingId requested_encoding = GRAVITY_ENC_UNKNOWN;
    GravityEncodingConfidence encoding_confidence = GRAVITY_CONFIDENCE_TENTATIVE;
    GravityEncodingId active_encoding = GRAVITY_ENC_UTF8;

    size_t error_count = 0U;
    bool hit_depth_limit = false;
    std::vector<GravityNodeId> declarative_shadow_templates;

    GravityNodeId current_node() const noexcept {
        return open_elements.empty() ? GRAVITY_NODE_INVALID : open_elements.back();
    }

    GravityNodeId adjusted_current_node() const noexcept {
        if (is_fragment && open_elements.size() == 1U && context_element != GRAVITY_NODE_INVALID) {
            return context_element;
        }
        return current_node();
    }
};

/* Helpers in tree_tables.cpp */
bool is_special_element(GravityNamespace ns, GravityAtom atom) noexcept;
bool is_formatting_element(GravityNamespace ns, GravityAtom atom) noexcept;
bool is_html_void_tag(GravityAtom atom) noexcept;
bool is_mathml_text_integration_point(GravityNamespace ns, GravityAtom atom) noexcept;
bool is_html_integration_point(const GravityDocument* doc, GravityNodeId node) noexcept;
GravityQuirksMode compute_doctype_quirks(GravityStrSpan name,
                                         bool has_public_id,
                                         GravityStrSpan public_id,
                                         bool has_system_id,
                                         GravityStrSpan system_id,
                                         bool force_quirks) noexcept;
std::string adjust_svg_tag_name(std::string_view lower_name);
std::string adjust_svg_attr_name(std::string_view lower_name);
std::string adjust_mathml_attr_name(std::string_view lower_name);
void adjust_foreign_attr(std::string_view name,
                         GravityNamespace* out_ns,
                         std::string* out_prefix,
                         std::string* out_local);
bool is_foreign_breakout_tag(GravityAtom atom, const GravityHtmlToken* tok) noexcept;

/* Core tree builder primitives in tree_common.cpp */
void record_tree_error(TreeBuilder* tb);
bool is_in_scope(const TreeBuilder* tb, GravityAtom atom, ScopeKind kind) noexcept;
bool is_node_in_open_elements(const TreeBuilder* tb, GravityNodeId node) noexcept;
void pop_until(TreeBuilder* tb, GravityNamespace ns, GravityAtom atom) noexcept;
void pop_until_any(TreeBuilder* tb, const GravityAtom* atoms_list, size_t count) noexcept;
void generate_implied_end_tags(TreeBuilder* tb, GravityAtom except_atom = GRAVITY_ATOM_INVALID) noexcept;
void generate_implied_end_tags_thoroughly(TreeBuilder* tb) noexcept;
void reset_insertion_mode_appropriately(TreeBuilder* tb) noexcept;

GravityNodeId insert_html_element(TreeBuilder* tb, const GravityHtmlToken* tok);
GravityNodeId insert_foreign_element(TreeBuilder* tb,
                                     const GravityHtmlToken* tok,
                                     GravityNamespace ns,
                                     bool only_add_to_element_stack = false);
void insert_character_span(TreeBuilder* tb, const char* data, size_t len);
void insert_comment_node(TreeBuilder* tb, const GravityHtmlToken* tok, GravityNodeId override_parent = GRAVITY_NODE_INVALID);
void insert_pi_node(TreeBuilder* tb, const GravityHtmlToken* tok, GravityNodeId override_parent = GRAVITY_NODE_INVALID);

void push_active_formatting(TreeBuilder* tb, GravityNodeId node, const GravityHtmlToken* tok);
void push_active_formatting_marker(TreeBuilder* tb);
void clear_active_formatting_to_marker(TreeBuilder* tb);
void reconstruct_active_formatting(TreeBuilder* tb);
void run_adoption_agency(TreeBuilder* tb, GravityAtom subject, const GravityHtmlToken* tok);
void close_p_element(TreeBuilder* tb);
void parse_generic_rcdata_or_rawtext(TreeBuilder* tb, const GravityHtmlToken* tok, bool is_rawtext);

/* Insertion mode handlers */
bool process_token(TreeBuilder* tb, const GravityHtmlToken* tok);
bool process_in_html(TreeBuilder* tb, const GravityHtmlToken* tok);
bool process_doc_modes(TreeBuilder* tb, const GravityHtmlToken* tok);
bool handle_in_head_rules(TreeBuilder* tb, const GravityHtmlToken* tok);
bool process_in_body(TreeBuilder* tb, const GravityHtmlToken* tok);
bool process_table_modes(TreeBuilder* tb, const GravityHtmlToken* tok);
bool process_select_and_template_modes(TreeBuilder* tb, const GravityHtmlToken* tok);
bool handle_in_template_rules(TreeBuilder* tb, const GravityHtmlToken* tok);
bool process_foreign_content(TreeBuilder* tb, const GravityHtmlToken* tok);
bool should_use_foreign_content(const TreeBuilder* tb, const GravityHtmlToken* tok) noexcept;

} /* namespace gravity::html_internal */

#endif /* GRAVITY_HTML_TREE_STATE_HPP */
