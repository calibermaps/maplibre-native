#pragma once

#include <mln/shaders/layer_ubo.hpp>

namespace mln {
namespace shaders {

struct alignas(16) HeatmapDrawableUBO {
    /*  0 */ std::array<float, 4 * 4> matrix;
    /* 64 */ float extrude_scale;

    // Interpolations
    /* 68 */ float weight_t;
    /* 72 */ float radius_t;
    /* 76 */ float depth_enabled; // 1 when the terrain depth texture is bound (occlusion behind terrain)

    // 3D terrain elevation; see RenderTerrain::getTerrainData
    /*  80 */ std::array<float, 4> dem_coords; // scale, x offset, y offset into the DEM tile, unused
    /*  96 */ std::array<float, 4> dem_unpack; // DEM unpack vector for the source's encoding
    /* 112 */ float dem_dim;
    /* 116 */ float dem_exaggeration;
    /* 120 */ float dem_enabled;
    /* 124 */ float units_to_pixels_y; // GlobalPaintParamsUBO.units_to_pixels.y, scales the depth ramp
    /* 128 */
};
static_assert(sizeof(HeatmapDrawableUBO) == 8 * 16);

/// Evaluated properties that do not depend on the tile
struct alignas(16) HeatmapEvaluatedPropsUBO {
    /*  0 */ float weight;
    /*  4 */ float radius;
    /*  8 */ float intensity;
    /* 12 */ float padding;
    /* 16 */
};
static_assert(sizeof(HeatmapEvaluatedPropsUBO) == 16);

/// The blur that a pass draws heatmap polygons into, with heatmap-geometry-mode polygon. `level` is that
/// blur's level. Each polygon adds its whole weight to the blur at its own level, less to blurs further
/// away, and none one level away. A radius is a level at `levels_per_doubling` levels to each doubling
/// from 1 px, clamped to `radius_range`. The screen takes up the middle `screen_share` of the texture's
/// width and height, and what lies just past its edges the margin around it.
struct alignas(16) HeatmapFillPropsUBO {
    /*  0 */ float level;
    /*  4 */ float levels_per_doubling;
    /*  8 */ std::array<float, 2> radius_range;
    /* 16 */ std::array<float, 2> screen_share;
    /* 24 */ float pad1;
    /* 28 */ float pad2;
    /* 32 */
};
static_assert(sizeof(HeatmapFillPropsUBO) == 2 * 16);

} // namespace shaders
} // namespace mln
