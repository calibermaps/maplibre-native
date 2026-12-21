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
/// direction, in texture coordinates, and `sigma` the kernel's spread in those texels where a pixel
/// of ground spans a pixel of screen. At each pixel the spread is scaled by how many screen pixels a
/// pixel of ground spans there along `axis`, so that under pitch a polygon's edge narrows with
/// distance as a line's does. A sigma of 0 copies the source.
///
/// With `ratio` above 0, each texel of the target takes the mean of the source over its footprint,
/// `ratio` texels of the source across and down.
///
/// The ground is the map's plane, in pixels at the camera's zoom from its center:
/// `ground_to_clip` holds the change of clip x and y along a pixel of ground across and down,
/// `ground_to_clip_w` that of clip w, and `clip_to_ground_w` turns a point of the screen, in
/// normalized device coordinates, into the reciprocal of its clip w. `half_size` is half the
/// screen's size in logical pixels.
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
