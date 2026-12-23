#pragma once

#include <mln/shaders/layer_ubo.hpp>

namespace mln {
namespace shaders {

struct alignas(16) HeatmapTexturePropsUBO {
    /*  0 */ std::array<float, 4 * 4> matrix;
    /* 64 */ float opacity;
    /* 68 */ float pad1;
    /* 72 */ float pad2;
    /* 76 */ float pad3;
    /* 80 */
};
static_assert(sizeof(HeatmapTexturePropsUBO) == 5 * 16);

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

} // namespace shaders
} // namespace mln
