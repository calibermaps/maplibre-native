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
/// A pass over heatmap polygon coverage. With `ratio` above 0, each texel takes the mean of the source
/// over its footprint, `ratio` source texels across and down. Otherwise one direction of the blur:
/// `step` is one source texel along it, and `sigma` the spread in texels, scaled at each pixel by how
/// many screen pixels a pixel of ground spans along `axis`; 0 copies the source. The ground terms map
/// the map's plane, in pixels at the camera's zoom, to clip space and back; `half_size` is half the
/// screen in logical pixels.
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
    /* 80 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 5 * 16);

} // namespace shaders
} // namespace mln
