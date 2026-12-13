#pragma once

#include <mln/shaders/layer_ubo.hpp>

namespace mln {
namespace shaders {

/// The sky above the horizon, drawn over the whole view (RenderSky).
struct alignas(16) SkyPropsUBO {
    /*  0 */ std::array<float, 4> sky_color;     // premultiplied
    /* 16 */ std::array<float, 4> horizon_color; // premultiplied
    /* 32 */ std::array<float, 4> horizon_line;  // device pixels above the horizon at a point (x, y) of the view,
                                                 // from -1 to 1 with y up: x * [0] + y * [1] + [2]
    /* 48 */ float sky_horizon_blend;            // device pixels over which the sky turns to the horizon color
    /* 52 */ float pad1;
    /* 56 */ float pad2;
    /* 60 */ float pad3;
    /* 64 */
};
static_assert(sizeof(SkyPropsUBO) == 4 * 16);

} // namespace shaders
} // namespace mln
