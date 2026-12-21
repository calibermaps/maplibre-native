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

/// One pass over polygon coverage, with heatmap-geometry-mode polygon.
///
/// With `ratio` 0, one direction of the blur: `step` is one texel of the source in the blur's
/// direction, in texture coordinates, and `sigma` the kernel's spread in those texels. A sigma of 0
/// copies the source.
///
/// With `ratio` above 0, each texel of the target takes the mean of the source over its footprint,
/// `ratio` texels of the source across and down.
struct alignas(16) HeatmapBlurPropsUBO {
    /*  0 */ std::array<float, 2> step;
    /*  8 */ float sigma;
    /* 12 */ float pad1;
    /* 16 */ std::array<float, 2> pad2;
    /* 24 */ std::array<float, 2> ratio;
    /* 32 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 2 * 16);

} // namespace shaders
} // namespace mln
