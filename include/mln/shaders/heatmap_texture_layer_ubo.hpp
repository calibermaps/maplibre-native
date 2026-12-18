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

/// One direction of the blur of polygon coverage, with heatmap-geometry-mode polygon: `step` is one
/// texel of the source in the blur's direction, in texture coordinates, and `sigma` the kernel's
/// spread in those texels. A sigma of 0 copies the source.
struct alignas(16) HeatmapBlurPropsUBO {
    /*  0 */ std::array<float, 2> step;
    /*  8 */ float sigma;
    /* 12 */ float pad1;
    /* 16 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 16);

} // namespace shaders
} // namespace mln
