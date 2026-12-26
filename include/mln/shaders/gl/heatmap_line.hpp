// Generated code, do not modify this file!
#pragma once
#include <mln/shaders/shader_source.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::HeatmapLineShader, gfx::Backend::Type::OpenGL> {
    static constexpr const char* name = "HeatmapLineShader";
    static constexpr const char* vertex = R"(layout (location = 0) in vec4 a_segment;
layout (location = 1) in vec2 a_corner;
out highp vec2 v_coord;
out highp float v_length;

layout (std140) uniform HeatmapDrawableUBO {
    highp mat4 u_matrix;
    highp float u_extrude_scale;
    // Interpolations
    lowp float u_weight_t;
    lowp float u_radius_t;
    lowp float u_depth_enabled;
    // 3D terrain elevation
    highp vec4 u_dem_coords;
    highp vec4 u_dem_unpack;
    highp float u_dem_dim;
    highp float u_dem_exaggeration;
    lowp float u_dem_enabled;
    highp float u_units_to_pixels_y;
};

uniform sampler2D u_dem;

layout (std140) uniform HeatmapEvaluatedPropsUBO {
    highp float u_weight;
    highp float u_radius;
    highp float u_intensity;
    lowp float props_pad1;
};

#ifndef HAS_UNIFORM_u_weight
layout (location = 2) in highp vec2 a_weight;
out highp float weight;
#endif
#ifndef HAS_UNIFORM_u_radius
layout (location = 3) in mediump vec2 a_radius;
#endif

// Effective "0" in the kernel density texture, as in heatmap.vertex.glsl: the quad reaches as far
// from the segment as the kernel stays above it.
const highp float ZERO = 1.0 / 255.0 / 16.0;

void main(void) {
    #ifndef HAS_UNIFORM_u_weight
weight = unpack_mix_vec2(a_weight, u_weight_t);
#else
highp float weight = u_weight;
#endif
    #ifndef HAS_UNIFORM_u_radius
mediump float radius = unpack_mix_vec2(a_radius, u_radius_t);
#else
mediump float radius = u_radius;
#endif

    // Every corner of the quad carries both ends of its segment. a_corner.x is 0 at the start
    // and 1 at the end, a_corner.y is -1 on one side of the segment and 1 on the other.
    highp vec2 start = a_segment.xy;
    highp vec2 end = a_segment.zw;

    // The kernel is a Gaussian with sigma = radius / 3, in tile units, as for a point, which takes a
    // negative radius as its size too.
    highp float sigma = abs(radius) / 3.0 * u_extrude_scale;
    highp float reach = sqrt(max(-2.0 * log(ZERO / max(weight * u_intensity, ZERO)), 0.0));
    highp float len = length(end - start);
    highp vec2 dir = (end - start) / len;
    highp vec2 normal = vec2(-dir.y, dir.x);

    highp float along = a_corner.x * len + (a_corner.x * 2.0 - 1.0) * reach * sigma;
    highp float across = a_corner.y * reach * sigma;
    highp vec2 pos = start + dir * along + normal * across;

    // With 3D terrain on, each end of the segment sits at its own elevation, and the quad follows the
    // slope between them on past the ends, so that the segments of a line meet, as in GL JS.
    highp float start_elevation = get_elevation(start, u_dem, u_dem_coords, u_dem_unpack, u_dem_dim, u_dem_exaggeration, u_dem_enabled);
    highp float end_elevation = get_elevation(end, u_dem, u_dem_coords, u_dem_unpack, u_dem_dim, u_dem_exaggeration, u_dem_enabled);
    highp float elevation = start_elevation + (end_elevation - start_elevation) * along / len;

    // Distances from the segment's start, in units of sigma.
    v_coord = vec2(along, across) / sigma;
    v_length = len / sigma;

    gl_Position = u_matrix * vec4(pos, elevation, 1);
}
)";
    static constexpr const char* fragment = R"(in highp vec2 v_coord;
in highp float v_length;

layout (std140) uniform HeatmapEvaluatedPropsUBO {
    highp float u_weight;
    highp float u_radius;
    highp float u_intensity;
    lowp float props_pad1;
};

#ifndef HAS_UNIFORM_u_weight
in highp float weight;
#endif

#define INV_SQRT2 0.7071067811865476

// Abramowitz and Stegun 7.1.26, accurate to 1.5e-7.
highp float erf_approx(highp float x) {
    highp float a = abs(x);
    highp float t = 1.0 / (1.0 + 0.3275911 * a);
    highp float p = ((((1.061405429 * t - 1.453152027) * t + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t;
    highp float y = 1.0 - p * exp(-a * a);
    return sign(x) * y;
}

void main() {
    #ifdef HAS_UNIFORM_u_weight
highp float weight = u_weight;
#endif

    // The point kernel integrated along the segment, with distances in units of sigma: a Gaussian
    // across the line, times the share of the kernel that falls between the segment's two ends.
    // A long line reaches weight * intensity.
    highp float across = exp(-0.5 * v_coord.y * v_coord.y);
    highp float along = 0.5 * (erf_approx((v_length - v_coord.x) * INV_SQRT2) + erf_approx(v_coord.x * INV_SQRT2));

    fragColor = vec4(weight * u_intensity * across * along, 0.0, 0.0, 1.0);

#ifdef OVERDRAW_INSPECTOR
    fragColor = vec4(1.0);
#endif
}
)";
};

} // namespace shaders
} // namespace mln
