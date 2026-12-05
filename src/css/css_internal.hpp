#ifndef GRAVITY_CSS_INTERNAL_HPP
#define GRAVITY_CSS_INTERNAL_HPP

#include "gravity/css/css.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::css_internal {

enum class TokenKind {
    Ident,
    Function,
    AtKeyword,
    Hash,
    String,
    BadString,
    Url,
    BadUrl,
    Delim,
    Number,
    Percentage,
    Dimension,
    Whitespace,
    Cdo,
    Cdc,
    Colon,
    Semicolon,
    Comma,
    LeftSquare,
    RightSquare,
    LeftParen,
    RightParen,
    LeftCurly,
    RightCurly,
    Eof
};

struct Token {
    TokenKind kind = TokenKind::Eof;
    std::string text;
    std::string unit;
    double number_value = 0.0;
    bool number_is_int = false;
    bool hash_is_id = false;
    char delim = '\0';
};

struct Declaration {
    std::string name_lower;
    std::vector<Token> value_tokens;
    std::string raw_value;
    bool important = false;
};

enum class Combinator {
    None = 0,
    Descendant,
    Child,
    NextSibling,
    SubsequentSibling
};

enum class AttrOp {
    Exists = 0,
    Equals,
    Includes,
    DashMatch,
    Prefix,
    Suffix,
    Substring
};

struct AttrMatcher {
    std::string name_lower;
    std::string value;
    AttrOp op = AttrOp::Exists;
    bool case_insensitive = false;
};

enum class PseudoKind {
    Root = 0,
    Empty,
    FirstChild,
    LastChild,
    OnlyChild,
    FirstOfType,
    LastOfType,
    OnlyOfType,
    NthChild,
    NthLastChild,
    Hover,
    Focus,
    Active,
    FocusVisible,
    Checked,
    Not,
    Is,
    Where,
    Has
};

enum class PseudoElementKind {
    None = 0,
    Before,
    After
};

struct ComplexSelector;

struct PseudoMatcher {
    PseudoKind kind = PseudoKind::Root;
    int32_t nth_a = 0;
    int32_t nth_b = 0;
    std::vector<ComplexSelector> sub_selectors;
};

struct CompoundSelector {
    bool has_universal = false;
    PseudoElementKind pseudo_element = PseudoElementKind::None;
    std::string type_lower;
    std::vector<std::string> ids;
    std::vector<std::string> classes;
    std::vector<AttrMatcher> attrs;
    std::vector<PseudoMatcher> pseudos;
};

struct ComplexPart {
    Combinator combinator = Combinator::None;
    CompoundSelector compound;
};

struct ComplexSelector {
    /* Stored right-to-left: parts[0] matches the subject element. */
    std::vector<ComplexPart> parts;
    GravityCssSpecificity specificity{};
    uint64_t required_ancestor_bloom_mask = 0ULL;
    PseudoElementKind pseudo_element = PseudoElementKind::None;
};

struct KeyframeStop {
    float offset = 0.0F;
    std::vector<Declaration> declarations;
};

struct KeyframeRule {
    std::string name;
    std::vector<KeyframeStop> stops;
};

struct StyleRule {
    std::vector<ComplexSelector> selectors;
    std::vector<Declaration> declarations;
    std::string media_query;
    std::string layer_name;
    uint32_t layer_rank = 0U;
    uint32_t source_order = 0U;
    GravityCssOrigin origin = GRAVITY_CSS_ORIGIN_AUTHOR;
};

void tokenize_css(std::string_view input, std::vector<Token>& out_tokens);
std::string trim_ascii_ws(std::string_view s);
std::string ascii_lower(std::string_view s);

bool parse_selector_list_from_tokens(const std::vector<Token>& tokens,
                                     size_t max_depth,
                                     std::vector<ComplexSelector>& out_selectors);
bool selector_matches_element(const ComplexSelector& sel,
                              const GravityDocument* doc,
                              GravityNodeId element,
                              uint64_t ancestor_bloom);
bool selector_matches_element_with_state(const ComplexSelector& sel,
                                         const GravityDocument* doc,
                                         GravityNodeId element,
                                         uint64_t ancestor_bloom,
                                         PseudoElementKind target_pseudo,
                                         const GravityNodeInteractionState* states,
                                         size_t state_count);
bool complex_selector_matches_raw(const ComplexSelector& sel,
                                  const GravityDocument* doc,
                                  GravityNodeId element);

uint64_t bloom_hash_string(std::string_view s) noexcept;
void bloom_add_string(uint64_t& mask, std::string_view s) noexcept;
uint64_t compute_ancestor_bloom(const GravityDocument* doc, GravityNodeId element) noexcept;

void parse_declaration_tokens(const std::vector<Token>& tokens,
                              std::vector<Declaration>& out_decls);
bool eval_media_query(std::string_view media, const GravityCssResolveOptions& opts) noexcept;

std::vector<std::vector<Token>> split_tokens_by_space(const std::vector<Token>& tokens);
std::vector<std::vector<Token>> split_tokens_by_comma(const std::vector<Token>& tokens);
std::string serialize_token_slice(const std::vector<Token>& tokens, size_t start, size_t end);
bool parse_length_from_tokens(const std::vector<Token>& tokens,
                              const GravityCssCalcContext& ctx,
                              bool allow_auto,
                              GravityCssLength& out_len);
bool parse_color_from_tokens(const std::vector<Token>& tokens,
                             GravityCssColor current_color,
                             GravityCssColor& out_color);
bool parse_linear_gradient_from_tokens(const std::vector<Token>& tokens,
                                       GravityCssColor current_color,
                                       GravityCssGradient& out_grad);
bool parse_transform_from_tokens(const std::vector<Token>& tokens,
                                 float font_px,
                                 GravityCssTransform2D& out_xf);
bool parse_box_shadow_from_tokens(const std::vector<Token>& tokens,
                                  GravityCssColor current_color,
                                  const GravityCssCalcContext& ctx,
                                  GravityCssBoxShadow& out_shadow);
GravityCssBorderStyle parse_border_style_kw(std::string_view kw) noexcept;
void parse_grid_track_list(const std::vector<Token>& tokens,
                           const GravityCssCalcContext& ctx,
                           std::vector<GravityCssGridTrack>& out_tracks);

} /* namespace gravity::css_internal */

struct GravityCssStylesheet {
    const GravityAllocator* allocator = nullptr;
    GravityCssOrigin origin = GRAVITY_CSS_ORIGIN_AUTHOR;
    std::vector<gravity::css_internal::StyleRule> rules;
    std::vector<gravity::css_internal::KeyframeRule> keyframes;
    std::vector<std::string> imports;
    std::vector<std::string> layer_order;
};

struct GravityCssSelectorList {
    const GravityAllocator* allocator = nullptr;
    std::vector<gravity::css_internal::ComplexSelector> selectors;
    GravityCssSpecificity max_specificity{};
};

struct GravityStyleTree {
    const GravityAllocator* allocator = nullptr;
    std::vector<GravityComputedStyle> styles;
    std::vector<GravityCssGridTrack> grid_tracks;
    std::vector<GravityComputedStyle> before_styles;
    std::vector<GravityComputedStyle> after_styles;
    std::vector<bool> has_before;
    std::vector<bool> has_after;
    std::vector<std::string> before_texts;
    std::vector<std::string> after_texts;
    GravityComputedStyle fallback_style{};
};

#endif /* GRAVITY_CSS_INTERNAL_HPP */
