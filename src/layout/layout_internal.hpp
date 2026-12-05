#ifndef GRAVITY_LAYOUT_INTERNAL_HPP
#define GRAVITY_LAYOUT_INTERNAL_HPP

#include "gravity/layout/layout.h"

#include <string>
#include <string_view>
#include <vector>

namespace gravity::layout_internal {

struct BoxRecord {
    GravityBoxKind kind = GRAVITY_BOX_NONE;
    GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    GravityBoxId parent = GRAVITY_BOX_INVALID;
    GravityBoxId first_child = GRAVITY_BOX_INVALID;
    GravityBoxId last_child = GRAVITY_BOX_INVALID;
    GravityBoxId next_sibling = GRAVITY_BOX_INVALID;
    GravityRect border_box{};
    GravityRect content_box{};
    GravityEdgeSizes margin{};
    GravityEdgeSizes padding{};
    GravityEdgeSizes border{};
    GravityComputedStyle style{};
    std::string text;
};

struct FloatRect {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    GravityCssFloat side = GRAVITY_FLOAT_NONE;
};

struct IntrinsicSizes {
    float min_content_width = 0.0F;
    float max_content_width = 0.0F;
};

float resolve_length_px(GravityCssLength len, float basis_px, float fallback_px) noexcept;
float clamp_dimension(float val, GravityCssLength min_l, GravityCssLength max_l, float basis_px) noexcept;
GravityEdgeSizes resolve_edges_px(const GravityCssEdges& edges, float basis_px) noexcept;
void update_border_box_from_content(BoxRecord& b) noexcept;
void shift_box_subtree(GravityLayoutTree* tree, GravityBoxId box, float dx, float dy) noexcept;

GravityTextMetrics measure_text(const GravityLayoutOptions& opts,
                                std::string_view text,
                                float font_size_px,
                                uint16_t font_weight) noexcept;

IntrinsicSizes compute_intrinsic_sizes(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       const GravityLayoutOptions& opts);

void layout_box_node(GravityLayoutTree* tree,
                     const GravityStyleTree* styles,
                     GravityBoxId box,
                     float container_content_width,
                     float container_content_height,
                     bool has_definite_width,
                     const GravityLayoutOptions& opts,
                     size_t depth);

void layout_block_children(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_x,
                           float content_y,
                           float content_width,
                           float content_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           float& out_used_height);

void layout_flex_container(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           float& out_used_height);

void layout_grid_container(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           float& out_used_height);

void layout_table_container(GravityLayoutTree* tree,
                            const GravityStyleTree* styles,
                            GravityBoxId container,
                            float content_width,
                            float content_height,
                            bool has_definite_width,
                            const GravityLayoutOptions& opts,
                            size_t depth,
                            float& out_used_height);

IntrinsicSizes compute_table_intrinsic_sizes(const GravityLayoutTree* tree,
                                             GravityBoxId table_box,
                                             const GravityLayoutOptions& opts);

} /* namespace gravity::layout_internal */

struct GravityLayoutTree {
    const GravityAllocator* allocator = nullptr;
    GravityLayoutOptions options{};
    std::vector<gravity::layout_internal::BoxRecord> boxes;
    std::vector<GravityBoxId> node_to_box;
    GravityBoxId root_box = GRAVITY_BOX_INVALID;
    const GravityDocument* document = nullptr;
};

#endif /* GRAVITY_LAYOUT_INTERNAL_HPP */
