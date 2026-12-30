#ifndef GRAVITY_CSS_INTERNAL_HPP
#define GRAVITY_CSS_INTERNAL_HPP

#include "gravity/css/css.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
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
    bool attr_tainted = false;
    bool animation_tainted = false;
    std::string url_base;

    Token() = default;
    Token(TokenKind k,
          std::string t = {},
          std::string u = {},
          double nv = 0.0,
          bool ni = false,
          bool hp = false,
          char d = '\0',
          bool at = false,
          bool anim_t = false,
          std::string ub = {}) noexcept
        : kind(k),
          text(std::move(t)),
          unit(std::move(u)),
          number_value(nv),
          number_is_int(ni),
          hash_is_id(hp),
          delim(d),
          attr_tainted(at),
          animation_tainted(anim_t),
          url_base(std::move(ub)) {}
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

enum class AttrCaseMode { Default = 0, AsciiInsensitive, CaseSensitive };

struct AttrMatcher {
    std::string name_raw;
    std::string name_lower;
    std::string value;
    AttrOp op = AttrOp::Exists;
    AttrCaseMode case_mode = AttrCaseMode::Default;
    bool allow_any_ns = false;
    bool has_ns_filter = false;
    std::string required_ns;
};

struct CssNamespaceTable {
    bool has_default = false;
    std::string default_uri;
    std::unordered_map<std::string, std::string> prefixes;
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
    NthOfType,
    NthLastOfType,
    Hover,
    Focus,
    Active,
    FocusVisible,
    Checked,
    Not,
    Is,
    Where,
    Has,
    Link,
    Visited,
    AnyLink,
    Enabled,
    Disabled,
    ReadOnly,
    ReadWrite,
    Required,
    Optional,
    Valid,
    Invalid,
    UserValid,
    UserInvalid,
    PlaceholderShown,
    Defined,
    FocusWithin,
    Target,
    Lang,
    Dir,
    Open,
    Modal,
    Fullscreen,
    PopoverOpen,
    Scope,
    Nesting,
    Host,
    HostFn,
    HostContext,
    SlottedArg,
    HasSlotted,
    Heading,
    InRange,
    OutOfRange,
    Indeterminate,
    Default,
    CustomState,
    MediaPlaying,
    MediaPaused,
    MediaSeeking,
    MediaBuffering,
    MediaStalled,
    MediaMuted,
    MediaVolumeLocked
};

enum class PseudoElementKind {
    None = 0,
    Before,
    After,
    FirstLine,
    FirstLetter,
    Placeholder,
    Marker,
    BeforeMarker,
    AfterMarker,
    Selection,
    Backdrop,
    Slotted,
    Part,
    FileSelectorButton,
    DetailsContent,
    ScrollButton,
    WebkitUnknown
};

struct ComplexSelector;

struct PseudoMatcher {
    PseudoKind kind = PseudoKind::Root;
    int32_t nth_a = 0;
    int32_t nth_b = 0;
    uint16_t heading_levels_mask = 0U;
    std::vector<int32_t> heading_levels;
    std::vector<ComplexSelector> sub_selectors;
    std::vector<ComplexSelector> of_selectors;
    std::string arg_text;
    std::string raw_forgiving_arg;
};

struct CompoundSelector {
    bool has_universal = false;
    PseudoElementKind pseudo_element = PseudoElementKind::None;
    PseudoElementKind part_sub_pseudo = PseudoElementKind::None;
    std::string type_lower;
    bool require_no_ns = false;
    bool has_type_ns_filter = false;
    std::string required_type_ns;
    std::vector<std::string> ids;
    std::vector<std::string> classes;
    std::vector<std::string> class_prefixes;
    std::vector<std::string> part_names;
    std::string webkit_pseudo_raw;
    size_t part_pseudo_split = 0U;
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
    Combinator leading_combinator = Combinator::Descendant;
    bool has_leading_combinator = false;
    bool has_shadow_scoping_pseudo = false;
    bool has_invalid_forgiving = false;
};

struct KeyframeStop {
    float offset = 0.0F;
    std::vector<Declaration> declarations;
};

struct KeyframeRule {
    std::string name;
    std::vector<KeyframeStop> stops;
    std::string layer_name;
    uint32_t source_order = 0U;
};

struct CounterStyleRule {
    std::string name;
    std::string system;
    std::string extends_name;
    std::vector<std::string> symbols;
    std::string layer_name;
    uint32_t source_order = 0U;
};

struct LayerOp {
    enum class Kind { DeclareName, EnterBlock, ExitBlock };
    Kind kind = Kind::DeclareName;
    std::string raw_name;
};

struct PropertyRule {
    std::string name;
    std::string syntax;
    bool inherits = true;
    std::vector<Token> initial_value;
    std::string layer;
};

struct CustomFunctionParam {
    std::string name;
    bool is_typed = false;
    std::string syntax;
    std::vector<Token> default_tokens;
};

struct CustomFunctionRule {
    std::string name;
    std::vector<CustomFunctionParam> params;
    bool has_return_type = false;
    std::string return_syntax;
    std::vector<std::pair<std::string, std::vector<Token>>> locals;
    std::vector<Token> result_tokens;
    std::string layer;
    uint32_t source_order = 0U;
};

struct FontFaceEntry {
    std::string font_family;
    std::string src_url;
    std::string integrity;
    std::string layer;
    std::string unicode_range;
    uint16_t font_weight = 400U;
    uint16_t font_weight_min = 400U;
    uint16_t font_weight_max = 400U;
    uint8_t credentials_mode = 1U;
    bool italic = false;
    bool has_src = false;
};

struct CssFontMetricHint {
    float ch_em_ratio = static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
                        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
    float ex_em_ratio = static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_NUM) /
                        static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_DEN);
    float ic_em_ratio = 1.0F;
    float cap_em_ratio = static_cast<float>(GRAVITY_CSS_CAP_HEIGHT_RATIO_NUM) /
                         static_cast<float>(GRAVITY_CSS_CAP_HEIGHT_RATIO_DEN);
    float line_height_px = 0.0F;
    float root_line_height_px = 0.0F;
};

struct DeferredCalcEntry {
    std::vector<Token> tokens;
    GravityCssCalcContext ctx{};
    CssFontMetricHint metric_hint{};
    bool allow_auto = false;
};

struct PageRule {
    float width_px = 0.0F;
    float height_px = 0.0F;
    float margin_top_px = static_cast<float>(GRAVITY_CSS_PAGE_DEFAULT_MARGIN_PX);
    float margin_right_px = static_cast<float>(GRAVITY_CSS_PAGE_DEFAULT_MARGIN_PX);
    float margin_bottom_px = static_cast<float>(GRAVITY_CSS_PAGE_DEFAULT_MARGIN_PX);
    float margin_left_px = static_cast<float>(GRAVITY_CSS_PAGE_DEFAULT_MARGIN_PX);
    bool has_size = false;
    bool has_margins = false;
};

struct ContainerConditionClause {
    std::string name_lower;
    std::string query_text;
};

struct ScopeRuleBound {
    std::vector<ComplexSelector> start_selectors;
    std::vector<ComplexSelector> limit_selectors;
    bool implicit_parent = false;
    /* CSS Cascade 6 §2.5.1: for a prelude-less `@scope`, the scoping root is the parent element of
     * the stylesheet's owner node. GRAVITY_NODE_INVALID falls back to the document element. */
    GravityNodeId implicit_root = GRAVITY_NODE_INVALID;
};

struct StyleRule {
    std::vector<ComplexSelector> selectors;
    std::vector<Declaration> declarations;
    std::string media_query;
    std::string layer_name;
    std::vector<ContainerConditionClause> container_queries;
    std::vector<ScopeRuleBound> scopes;
    uint32_t layer_rank = 0U;
    uint32_t source_order = 0U;
    GravityCssOrigin origin = GRAVITY_CSS_ORIGIN_AUTHOR;
    bool is_anon_layer = false;
    bool is_starting_style = false;
};

void tokenize_css(std::string_view input, std::vector<Token>& out_tokens);
std::string trim_ascii_ws(std::string_view s);
std::string ascii_lower(std::string_view s);

bool parse_selector_list_from_tokens(const std::vector<Token>& tokens,
                                     size_t max_depth,
                                     std::vector<ComplexSelector>& out_selectors,
                                     bool allow_relative = false,
                                     bool allow_forgiving = true,
                                     const CssNamespaceTable* namespaces = nullptr);
bool selector_matches_element(const ComplexSelector& sel,
                              const GravityDocument* doc,
                              GravityNodeId element,
                              uint64_t ancestor_bloom);
struct HasEvalCacheKey {
    const PseudoMatcher* pm = nullptr;
    GravityNodeId anchor = GRAVITY_NODE_INVALID;
    GravityNodeId scope_root = GRAVITY_NODE_INVALID;
    GravityNodeId shadow_root = GRAVITY_NODE_INVALID;
    bool operator==(const HasEvalCacheKey& o) const noexcept = default;
};

struct HasEvalCacheHash {
    static constexpr size_t kMixA = static_cast<size_t>(0x9E3779B97F4A7C15ULL);
    static constexpr size_t kMixB = static_cast<size_t>(0xBF58476D1CE4E5B9ULL);
    static constexpr size_t kMixC = static_cast<size_t>(0x94D049BB133111EBULL);
    size_t operator()(const HasEvalCacheKey& k) const noexcept {
        size_t h = reinterpret_cast<uintptr_t>(k.pm);
        h ^= (static_cast<size_t>(k.anchor) * kMixA) + (h << 6U) + (h >> 2U);
        h ^= (static_cast<size_t>(k.scope_root) * kMixB);
        h ^= (static_cast<size_t>(k.shadow_root) * kMixC);
        return h;
    }
};

using HasEvalCache = std::unordered_map<HasEvalCacheKey, bool, HasEvalCacheHash>;

bool selector_matches_element_with_state(const ComplexSelector& sel,
                                         const GravityDocument* doc,
                                         GravityNodeId element,
                                         uint64_t ancestor_bloom,
                                         PseudoElementKind target_pseudo,
                                         const GravityNodeInteractionState* states,
                                         size_t state_count,
                                         std::string_view target_fragment = {},
                                         GravityNodeId scope_root = GRAVITY_NODE_INVALID,
                                         GravityNodeId stylesheet_shadow_root = GRAVITY_NODE_INVALID,
                                         HasEvalCache* has_cache = nullptr,
                                         GravityNodeId* out_part_host = nullptr);
bool selector_targets_shadow_host(const ComplexSelector& sel) noexcept;
bool complex_selector_matches_raw(const ComplexSelector& sel,
                                  const GravityDocument* doc,
                                  GravityNodeId element);
bool selector_contains_visited(const ComplexSelector& sel) noexcept;

uint64_t bloom_hash_string(std::string_view s) noexcept;
void bloom_add_string(uint64_t& mask, std::string_view s) noexcept;
uint64_t compute_ancestor_bloom(const GravityDocument* doc, GravityNodeId element) noexcept;

void parse_declaration_tokens(const std::vector<Token>& tokens,
                              std::vector<Declaration>& out_decls);
bool eval_media_query(std::string_view media, const GravityCssResolveOptions& opts) noexcept;
bool eval_container_query(std::string_view query,
                          float width_px,
                          float height_px,
                          bool vertical_writing_mode,
                          const GravityCssResolveOptions& opts,
                          uint32_t container_sib_index = 1U,
                          uint32_t container_sib_count = 1U) noexcept;
bool eval_supports_tokens(const std::vector<Token>& tokens, size_t depth, bool is_quirks = false);
bool eval_media_tokens(const std::vector<Token>& tokens, const GravityCssResolveOptions& opts) noexcept;

std::vector<std::vector<Token>> split_tokens_by_space(const std::vector<Token>& tokens);
std::vector<std::vector<Token>> split_tokens_by_comma(const std::vector<Token>& tokens);
std::string serialize_token_slice(const std::vector<Token>& tokens, size_t start, size_t end);
std::string serialize_token_slice_verbatim(const std::vector<Token>& tokens, size_t start, size_t end);
bool parse_length_from_tokens(const std::vector<Token>& tokens,
                              const GravityCssCalcContext& ctx,
                              bool allow_auto,
                              GravityCssLength& out_len,
                              const CssFontMetricHint* metric_hint = nullptr);
bool parse_length_or_deferred_calc(const std::vector<Token>& tokens,
                                   const GravityCssCalcContext& ctx,
                                   bool allow_auto,
                                   GravityCssLength& out_len,
                                   bool& out_is_deferred_calc,
                                   const CssFontMetricHint* metric_hint = nullptr);
bool evaluate_calc_token_range(const std::vector<Token>& tokens,
                               size_t start,
                               size_t end_inclusive,
                               const GravityCssCalcContext& ctx,
                               GravityCssLength& out_len,
                               const CssFontMetricHint* metric_hint = nullptr);
bool parse_color_from_tokens(const std::vector<Token>& tokens,
                             GravityCssColor current_color,
                             GravityCssColor& out_color);
bool resolve_css_system_color(std::string_view lower_name,
                              bool prefers_dark,
                              GravityCssColor& out_color) noexcept;
bool parse_color_with_scheme(const std::vector<Token>& tokens,
                             GravityCssColor current_color,
                             bool prefers_dark,
                             GravityCssColor& out_color,
                             const GravityCssCalcContext* calc_ctx = nullptr);
bool parse_and_serialize_url_call(const std::vector<Token>& tokens,
                                  std::string& out_canonical,
                                  std::string* out_raw_url = nullptr,
                                  bool* out_has_modifiers = nullptr);
std::string resolve_css_relative_url(std::string_view base_url, std::string_view rel_url);
bool parse_aspect_ratio_tokens(const std::vector<Token>& tokens, float& out_ratio);
struct CssPositionAxis {
    std::string keyword;
    std::string offset;
    bool has_offset = false;
    bool offset_is_pct = false;
    double offset_pct = 0.0;
    bool offset_is_zero = false;
    bool offset_is_neg = false;
};
struct CssPositionValue {
    CssPositionAxis x{"center", {}, false, false, 0.0, false, false};
    CssPositionAxis y{"center", {}, false, false, 0.0, false, false};
};
bool parse_css_position_tokens(const std::vector<Token>& toks,
                               CssPositionValue& out_pos,
                               std::string* out_canonical_specified);
bool canonicalize_css_white_space_tokens(const std::vector<Token>& toks,
                                         std::string& out_canonical);
bool canonicalize_palette_mix_tokens(const std::vector<Token>& toks,
                                     const GravityCssCalcContext* calc_ctx,
                                     std::string& out_canonical);
std::string format_css_position_computed(const CssPositionValue& pos,
                                         GravityCssWritingMode writing_mode,
                                         GravityCssDirection direction);
bool parse_font_family_tokens(const std::vector<Token>& tokens, std::string& out_family);
bool parse_linear_gradient_from_tokens(const std::vector<Token>& tokens,
                                       GravityCssColor current_color,
                                       GravityCssGradient& out_grad);
bool parse_gradient_ex_from_tokens(const std::vector<Token>& tokens,
                                   GravityCssColor current_color,
                                   GravityCssGradient& out_grad,
                                   GravityCssGradientKind& out_kind,
                                   bool& out_repeating,
                                   float& out_cx_pct,
                                   float& out_cy_pct,
                                   const GravityCssCalcContext* calc_ctx = nullptr);
bool parse_transform_from_tokens(const std::vector<Token>& tokens,
                                 float font_px,
                                 GravityCssTransform2D& out_xf,
                                 const GravityCssCalcContext* calc_ctx = nullptr);
bool parse_transform_ex_from_tokens(const std::vector<Token>& tokens,
                                    float font_px,
                                    GravityCssTransform2D& out_xf2d,
                                    GravityCssTransform3D& out_xf3d,
                                    const GravityCssCalcContext* calc_ctx = nullptr);
bool parse_box_shadow_from_tokens(const std::vector<Token>& tokens,
                                  GravityCssColor current_color,
                                  const GravityCssCalcContext& ctx,
                                  GravityCssBoxShadow& out_shadow);
bool parse_box_shadow_list_from_tokens(const std::vector<Token>& tokens,
                                       GravityCssColor current_color,
                                       const GravityCssCalcContext& ctx,
                                       GravityCssBoxShadow& out_first,
                                       bool& out_first_inset,
                                       uint8_t& out_extra_count,
                                       GravityCssBoxShadow* out_extra,
                                       bool* out_extra_inset);
bool parse_text_shadow_from_tokens(const std::vector<Token>& tokens,
                                   GravityCssColor current_color,
                                   const GravityCssCalcContext& ctx,
                                   GravityCssTextShadow& out_shadow);
bool parse_clip_path_from_tokens(const std::vector<Token>& tokens,
                                 const GravityCssCalcContext& ctx,
                                 GravityCssClipPath& out_clip);
bool parse_filter_from_tokens(const std::vector<Token>& tokens,
                              GravityCssColor current_color,
                              const GravityCssCalcContext& ctx,
                              GravityCssFilter& out_filter);
GravityCssBorderStyle parse_border_style_kw(std::string_view kw) noexcept;
struct GridParsedNamedLine {
    std::string name;
    int32_t line_index = 0;
    bool is_in_repeat = false;
    bool is_after_repeat = false;
};

struct GridParsedLineNames {
    std::vector<GridParsedNamedLine> lines;
    size_t repeat_pattern_len = 0U;
    size_t explicit_before_repeat = 0U;
    size_t subgrid_bracket_count = 0U;
    size_t explicit_after_repeat = 0U;
};

void parse_grid_track_list(const std::vector<Token>& tokens,
                           const GravityCssCalcContext& ctx,
                           std::vector<GravityCssGridTrack>& out_tracks);
void parse_grid_track_list_ex(const std::vector<Token>& tokens,
                              const GravityCssCalcContext& ctx,
                              std::vector<GravityCssGridTrack>& out_tracks,
                              GravityCssAutoRepeat& out_auto_repeat,
                              bool& out_is_subgrid,
                              bool* out_is_masonry = nullptr,
                              GridParsedLineNames* out_line_names = nullptr);
bool parse_anchor_function_tokens(const std::vector<Token>& tokens,
                                  const GravityCssCalcContext& ctx,
                                  bool is_size_fn,
                                  GravityCssAnchorSpec& out_spec,
                                  GravityCssLength& out_fallback,
                                  bool& out_has_fallback);
enum class CalcValueDomain : uint8_t {
    Any = 0,
    Number,
    Integer,
    Length,
    LengthPercentage,
    Percentage,
    Angle,
    Time,
    Resolution,
    Flex
};

bool is_css_math_function_name(std::string_view fn_lower) noexcept;
bool evaluate_scalar_or_pct_calc_ex(const std::vector<Token>& tokens,
                                    size_t start,
                                    size_t end,
                                    const GravityCssCalcContext& ctx,
                                    bool allow_nonfinite,
                                    bool allow_pct,
                                    bool& out_is_pct,
                                    double& out_val,
                                    const CssFontMetricHint* metric_hint = nullptr);
bool format_gradient_specified_string(const std::vector<Token>& tokens,
                                      GravityCssColor current_color,
                                      std::string& out_str);
bool format_gradient_computed_string(const std::vector<Token>& tokens,
                                     GravityCssColor current_color,
                                     bool prefers_dark,
                                     const GravityCssCalcContext* calc_ctx,
                                     std::string& out_str);
bool resolve_relative_css_color(const std::vector<Token>& tokens,
                                GravityCssColor current_color,
                                bool prefers_dark,
                                std::array<double, 4>& out_srgb01,
                                GravityCssColor& out_color);
bool evaluate_resolution_calc_dppx(const std::vector<Token>& tokens,
                                   size_t start,
                                   size_t end,
                                   const GravityCssCalcContext& ctx,
                                   double& out_dppx);
bool canonicalize_css_math_value(const std::vector<Token>& tokens,
                                 CalcValueDomain domain,
                                 bool allow_pct,
                                 bool allow_neg,
                                 std::string& out_canonical,
                                 bool* out_is_constant = nullptr,
                                 double* out_constant_val = nullptr);
bool canonicalize_calc_size_value(const std::vector<Token>& tokens,
                                  bool allow_pct,
                                  bool allow_content,
                                  bool allow_auto,
                                  std::string& out_canonical);
bool format_deferred_calc_computed(const std::vector<Token>& tokens,
                                   const GravityCssCalcContext& ctx,
                                   const CssFontMetricHint* metric_hint,
                                   std::string& out_computed);
bool evaluate_angle_calc_deg(const std::vector<Token>& tokens,
                             size_t start,
                             size_t end,
                             const GravityCssCalcContext& ctx,
                             double& out_deg);
bool evaluate_time_calc_sec(const std::vector<Token>& tokens,
                            size_t start,
                            size_t end,
                            const GravityCssCalcContext& ctx,
                            double& out_sec);
struct CalcSizeStep {
    bool is_any = false;
    bool is_content = false;
    GravityCssLength basis{};
    std::vector<Token> expr_tokens;
};

bool validate_calc_size_tokens(const std::vector<Token>& tokens,
                               bool allow_percentage = true,
                               bool allow_content = false,
                               bool allow_auto = true);
bool extract_calc_size_parts(const std::vector<Token>& tokens,
                             const GravityCssCalcContext& ctx,
                             bool& out_is_any,
                             GravityCssLength& out_basis,
                             std::vector<Token>& out_expr_tokens,
                             bool allow_content = false,
                             bool allow_auto = true,
                             std::vector<CalcSizeStep>* out_steps = nullptr);
bool evaluate_calc_size_expr(const std::vector<Token>& expr_tokens,
                             const GravityCssCalcContext& ctx,
                             bool has_size,
                             double size_px,
                             double& out_px,
                             bool* out_has_deferred_pct = nullptr);
bool evaluate_calc_specified_canonical(const std::vector<Token>& tokens,
                                       double& out_num,
                                       bool& out_is_scalar,
                                       bool& out_is_angle);
bool parse_scalar_number_ex(const std::vector<Token>& tokens,
                            const GravityCssCalcContext& ctx,
                            bool allow_nonfinite,
                            double& out_val);
bool parse_scalar_number_from_tokens(const std::vector<Token>& tokens,
                                     const GravityCssCalcContext& ctx,
                                     double& out_val);
std::string_view resolve_css_property_alias(std::string_view prop_lower) noexcept;
bool token_slice_is_calc(const std::vector<Token>& toks) noexcept;

struct PositionTryRule {
    std::string name;
    std::vector<Declaration> declarations;
    std::string layer;
    uint32_t order = 0U;
};

struct ImportEntry {
    std::string url;
    std::string media_query;
    bool supports_ok = true;
    bool has_scope = false;
    ScopeRuleBound scope_bound;
};

inline constexpr size_t kCssRuleIndexMinRules = 16U;

struct RuleHashIndex {
    std::unordered_map<std::string, std::vector<uint32_t>> by_id;
    std::unordered_map<std::string, std::vector<uint32_t>> by_class;
    std::unordered_map<std::string, std::vector<uint32_t>> by_tag;
    std::vector<uint32_t> universal;
    bool built = false;
};

void build_stylesheet_rule_index(GravityCssStylesheet& sheet);
void collect_stylesheet_candidate_rules(const GravityCssStylesheet& sheet,
                                        const GravityDocument* doc,
                                        GravityNodeId node,
                                        std::vector<uint32_t>& out_indices);

} /* namespace gravity::css_internal */

struct GravityCssStylesheet {
    const GravityAllocator* allocator = nullptr;
    GravityCssOrigin origin = GRAVITY_CSS_ORIGIN_AUTHOR;
    std::vector<gravity::css_internal::StyleRule> rules;
    std::vector<gravity::css_internal::KeyframeRule> keyframes;
    std::vector<gravity::css_internal::CounterStyleRule> counter_styles;
    std::vector<std::string> imports;
    std::vector<gravity::css_internal::ImportEntry> import_metas;
    std::vector<std::string> layer_order;
    std::vector<gravity::css_internal::LayerOp> layer_ops;
    std::vector<gravity::css_internal::PropertyRule> property_rules;
    std::vector<gravity::css_internal::CustomFunctionRule> custom_functions;
    std::vector<gravity::css_internal::PositionTryRule> position_try_rules;
    std::vector<gravity::css_internal::FontFaceEntry> font_faces;
    std::vector<gravity::css_internal::PageRule> page_rules;
    std::string base_url;
    gravity::css_internal::RuleHashIndex rule_index;
    mutable std::unordered_map<std::string, std::vector<size_t>> keyframe_index;
    mutable size_t keyframe_index_count = 0U;
};

struct GravityCssSelectorList {
    const GravityAllocator* allocator = nullptr;
    std::vector<gravity::css_internal::ComplexSelector> selectors;
    GravityCssSpecificity max_specificity{};
};

struct GravityStyleTree {
    const GravityAllocator* allocator = nullptr;
    std::vector<GravityComputedStyle> styles;
    std::vector<GravityComputedStyleExt> ext_styles;
    std::vector<GravityCssGridTrack> grid_tracks;
    std::vector<GravityCssGridTrack> grid_auto_tracks;
    std::vector<GravityComputedStyle> before_styles;
    std::vector<GravityComputedStyle> after_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyleExt> before_ext_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyleExt> after_ext_styles;
    std::vector<bool> has_before;
    std::vector<bool> has_after;
    std::vector<std::string> before_texts;
    std::vector<std::string> after_texts;
    std::vector<std::string> before_content_urls;
    std::vector<std::string> after_content_urls;
    std::unordered_map<GravityNodeId, std::unordered_map<std::string, std::string>> custom_vars;
    std::unordered_map<std::string, gravity::css_internal::CustomFunctionRule> custom_functions;
    std::unordered_map<std::string, gravity::css_internal::PositionTryRule> position_try_rules;
    std::vector<GravityCssFontFaceRule> font_faces;
    std::vector<std::string> font_face_src_urls;
    std::vector<std::pair<uint16_t, uint16_t>> font_face_weight_ranges;
    std::unordered_map<GravityNodeId, GravityComputedStyle> marker_styles;
    std::unordered_map<GravityNodeId, std::string> marker_texts;
    std::unordered_map<GravityNodeId, GravityComputedStyle> before_marker_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyle> after_marker_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyle> placeholder_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyle> first_line_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyle> first_letter_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyle> file_selector_button_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyle> details_content_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyle> backdrop_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyleExt> backdrop_ext_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyleExt> marker_ext_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyleExt> first_line_ext_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyleExt> first_letter_ext_styles;
    std::unordered_map<GravityNodeId, std::unordered_map<std::string, std::string>> backdrop_vars;
    std::unordered_map<GravityNodeId, GravityComputedStyle> pre_anim_styles;
    std::unordered_map<GravityNodeId, std::string> content_values;
    std::unordered_map<GravityNodeId,
                       std::unordered_map<std::string, gravity::css_internal::DeferredCalcEntry>>
        deferred_calcs;
    GravityComputedStyle fallback_style{};
    GravityComputedStyleExt fallback_ext{};
    GravityCssPageRuleInfo page_info{};
    GravityStyleTree* cssom_unvisited_tree = nullptr;
    uint32_t active_pseudo_mask = 0U;
    bool has_container_queries = false;
    std::unordered_map<GravityNodeId, GravityComputedStyle> starting_styles;
    std::unordered_map<GravityNodeId, GravityComputedStyleExt> starting_ext_styles;
    struct ExtraCssValues {
        bool has_tab_size = false;
        bool tab_size_is_len = false;
        float tab_size_val = 8.0F;
        bool has_letter_spacing = false;
        GravityCssLength letter_spacing_len{};
        bool has_word_spacing = false;
        int32_t orphans = 2;
        int32_t widows = 2;
        bool has_image_resolution = false;
        float image_resolution_dppx = 1.0F;
        bool has_translate = false;
        GravityCssLength translate_x{};
        GravityCssLength translate_y{};
        float translate_z_px = 0.0F;
        bool has_bg_image = false;
        std::string bg_image_str;
        bool has_color_srgb = false;
        std::array<double, 4> color_srgb01{};
        std::unordered_map<std::string, std::string> extra_ser_props;
        std::unordered_map<std::string, std::string> extra_inh_props;
    };
    std::unordered_map<GravityNodeId, ExtraCssValues> extra_css_values;
    std::unordered_map<GravityNodeId, ExtraCssValues> marker_extra_values;
    std::unordered_map<GravityNodeId, ExtraCssValues> first_line_extra_values;
    std::unordered_map<GravityNodeId, ExtraCssValues> first_letter_extra_values;

    struct NodeGridAxisNamedLines {
        std::vector<std::string> owned_names;
        std::vector<GravityCssGridNamedLine> abi_lines;
        size_t repeat_pattern_len = 0U;
        size_t explicit_before_repeat = 0U;
        size_t explicit_after_repeat = 0U;
        size_t area_lines_begin = 0U;
    };
    struct NodeGridPlacementSide {
        int32_t num = 0;
        bool is_span = false;
        bool is_auto = true;
        bool has_explicit_num = false;
        std::string ident;
    };
    struct NodeGridExtras {
        static constexpr uint8_t kGridLanesPackNormal = 0U;
        static constexpr uint8_t kGridLanesPackDense = 1U;
        static constexpr uint8_t kGridLanesDirNormal = 0U;
        static constexpr uint8_t kGridLanesDirRow = 1U;
        static constexpr uint8_t kGridLanesDirColumn = 2U;
        static constexpr uint8_t kGridLanesDirAxisMask = 3U;
        static constexpr uint8_t kGridLanesDirFillReverse = 4U;
        static constexpr uint8_t kGridLanesDirTrackReverse = 8U;

        NodeGridAxisNamedLines col_lines;
        NodeGridAxisNamedLines row_lines;
        NodeGridPlacementSide col_start;
        NodeGridPlacementSide col_end;
        NodeGridPlacementSide row_start;
        NodeGridPlacementSide row_end;
        size_t area_cols = 0U;
        size_t area_rows = 0U;
        std::string col_subgrid_spec;
        std::string row_subgrid_spec;
        std::string col_nogrid_spec;
        std::string row_nogrid_spec;
        std::string area_css_str;
        uint8_t grid_lanes_pack = kGridLanesPackNormal;
        uint8_t grid_lanes_dir = kGridLanesDirNormal;
        std::string grid_lanes_dir_raw;
        std::string grid_lanes_tracks_raw;
        std::string grid_lanes_areas_raw;
        bool has_grid_lanes_shorthand = false;
        bool force_col_none = false;
        bool force_row_none = false;
        bool expand_bare_subgrid_col = false;
        bool expand_bare_subgrid_row = false;
    };
    std::unordered_map<GravityNodeId, NodeGridExtras> node_grid_extras;
    std::unordered_map<GravityNodeId, std::string> node_object_position_canon;

    struct CalcSizeSlotData {
        bool active = false;
        bool is_any = false;
        bool is_content = false;
        bool is_fit_content = false;
        GravityCssLength basis{};
        std::vector<gravity::css_internal::Token> expr_tokens;
        std::vector<gravity::css_internal::CalcSizeStep> steps;
        GravityCssCalcContext calc_ctx{};
    };
    struct NodeCalcSizeExtras {
        CalcSizeSlotData slots[GRAVITY_CALCSIZE_SLOT_COUNT];
    };
    std::unordered_map<GravityNodeId, NodeCalcSizeExtras> calc_size_extras;
    std::unordered_map<GravityNodeId, std::string> counter_increment_texts;
    struct BorderRadiusPair {
        GravityCssLength horiz{GRAVITY_LEN_PX, 0.0F, 0.0F};
        GravityCssLength vert{GRAVITY_LEN_PX, 0.0F, 0.0F};
    };
    std::unordered_map<GravityNodeId, std::array<BorderRadiusPair, 4>> border_radius_pairs;

    /* Incremental leaf-append / leaf-attr style cache metadata. */
    std::vector<GravityNodeId> visited_nodes;
    const GravityDocument* cached_doc = nullptr;
    uint64_t cached_doc_style_epoch = 0U;
    uint64_t cached_sheet_cache_epoch = 0U;
    std::vector<const GravityCssStylesheet*> cached_sheets;
    std::vector<GravityNodeId> cached_scopes;
    bool cached_valid = false;
    bool cached_apply_ua = false;
    bool cached_can_incremental_leaf = false;
    bool cached_has_index_pseudo = false;
    bool cached_has_any_custom_props = false;
    bool cached_has_measure_ch = false;
    bool cached_prefers_dark = false;
    float cached_viewport_w = 0.0F;
    float cached_viewport_h = 0.0F;
    float cached_root_font_px = 0.0F;
    float cached_animation_time_sec = 0.0F;
    std::string cached_base_url;
    std::string cached_doc_base_url;
    size_t cached_total_kf_count = 0U;
    uint64_t cached_loaded_fonts_hash = 0ULL;
    std::shared_ptr<const void> cached_layer_reg;
    std::shared_ptr<const void> cached_combined_idx;
    bool has_custom_scrollbar = false;
    float custom_scrollbar_w_px = 0.0F;
    float custom_scrollbar_h_px = 0.0F;
};

#endif /* GRAVITY_CSS_INTERNAL_HPP */
