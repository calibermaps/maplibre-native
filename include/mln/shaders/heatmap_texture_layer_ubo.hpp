#pragma once

#include <mln/shaders/layer_ubo.hpp>

namespace mln {
namespace shaders {

/// With `on_ground` 1, the heatmap was drawn into a flat view of the terrain (HeatmapFlatView), and
/// `ground_matrix` takes (x, y, 1, 1 - z) of a screen position, in clip space over w, to that view's clip space.
struct alignas(16) HeatmapTexturePropsUBO {
    /*  0 */ std::array<float, 4 * 4> matrix;
    /* 64 */ float opacity;
    /* 68 */ float on_ground;
    /* 72 */ float pad1;
    /* 76 */ float pad2;
    /* 80 */ std::array<float, 4 * 4> ground_matrix;
    /* 144 */
};
static_assert(sizeof(HeatmapTexturePropsUBO) == 9 * 16);

/// A pass over heatmap polygon coverage, with heatmap-geometry-mode polygon. With `ratio` above 0, each texel takes the
/// mean of the source over its footprint, `ratio` source texels across and down. Otherwise one direction of the blur:
/// `step` is one source texel along it, and `sigma` the spread in texels, scaled at each pixel by the
/// ground scale texture's value along `axis`, how many of its texels a pixel of ground spans there; 0
/// copies the source. What a pass draws covers the middle `image_share` of the source's width
/// and height, and the middle `screen_share` of the screen's, which is more than 1 where it takes in
/// the margin around the screen.
struct alignas(16) HeatmapBlurPropsUBO {
    /*  0 */ std::array<float, 2> step;
    /*  8 */ float sigma;
    /* 12 */ float pad1;
    /* 16 */ std::array<float, 2> axis;
    /* 24 */ std::array<float, 2> ratio;
    /* 32 */ std::array<float, 2> image_share;
    /* 40 */ std::array<float, 2> screen_share;
    /* 48 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 3 * 16);

/// A pass over heatmap polygon coverage, with heatmap-geometry-mode polygon. With `ratio` above 0, each texel takes the
/// mean of the source over its footprint, `ratio` source texels across and down. Otherwise one direction of the blur:
/// `step` is one source texel along it, and `sigma` the spread in texels, scaled at each pixel by how
/// many screen pixels a pixel of ground spans along `axis`; 0 copies the source. The ground terms map
/// the map's plane, in pixels at the camera's zoom, to clip space and back; `half_size` is half the
/// screen in logical pixels. What a pass draws covers the middle `image_share` of the source's width
/// and height, and the middle `screen_share` of the screen's, which is more than 1 where it takes in
/// the margin around the screen.
struct alignas(16) HeatmapBlurPropsUBO {
    /*  0 */ std::array<float, 2> step;
    /*  8 */ float sigma;
    /* 12 */ float pad1;
    /* 16 */ std::array<float, 2> axis;
    /* 24 */ std::array<float, 2> ratio;
    /* 32 */ std::array<float, 4> ground_to_clip;
    /* 48 */ std::array<float, 2> ground_to_clip_w;
    /* 56 */ std::array<float, 2> half_size;
    /* 64 */ std::array<float, 4> clip_to_ground_w;
    /* 80 */ std::array<float, 2> image_share;
    /* 88 */ std::array<float, 2> screen_share;
    /* 96 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 6 * 16);

} // namespace shaders
} // namespace mln
