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
/// `step` is one source texel along it, and `sigma` the spread in texels, scaled at each pixel by how
/// many screen pixels a pixel of ground spans along `axis`; 0 copies the source. The ground terms map
/// the map's plane, in pixels at the camera's zoom, to clip space and back; `half_size` is half the
/// screen in logical pixels. What a pass draws covers the middle `image_share` of the source's width
/// and height, and the middle `screen_share` of the screen's, which is more than 1 where it takes in
/// the margin around the screen.
/// The globe terms are in radii from the center of the globe: the camera is at `globe_eye`, the square of whose
/// length less 1 is `globe_eye_height`, and the line of sight through a point (x, y) of the screen, in clip space,
/// runs along `globe_ray` + x `globe_ray_x` + y `globe_ray_y`. `globe_pixel` is a pixel of ground, and
/// `globe_transition` is 1 on the globe, 0 on a flat map, and between them in between.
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
    /* 96 */ std::array<float, 3> globe_eye;
    /* 108 */ float globe_eye_height;
    /* 112 */ std::array<float, 3> globe_ray;
    /* 124 */ float globe_transition;
    /* 128 */ std::array<float, 3> globe_ray_x;
    /* 140 */ float globe_pixel;
    /* 144 */ std::array<float, 3> globe_ray_y;
    /* 156 */ float pad2;
    /* 160 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 10 * 16);

} // namespace shaders
} // namespace mln
