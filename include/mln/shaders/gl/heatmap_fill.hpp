// Generated code, do not modify this file!
#pragma once
#include <mln/shaders/shader_source.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::HeatmapFillShader, gfx::Backend::Type::OpenGL> {
    static constexpr const char* name = "HeatmapFillShader";
    static constexpr const char* vertex = R"(layout (location = 0) in vec2 a_pos;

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

layout (std140) uniform HeatmapFillPropsUBO {
    highp float u_level;
    highp float u_levels_per_doubling;
    highp vec2 u_radius_range;
    highp vec2 u_screen_share;
    lowp float fill_pad1;
    lowp float fill_pad2;
};

// The share of this polygon's weight that the blur at u_level carries: all of it at the polygon's
// own level, falling linearly to none one level away, so that the shares of the two levels around
// its radius add up to the whole.
out highp float v_share;

#ifndef HAS_UNIFORM_u_weight
layout (location = 1) in highp vec2 a_weight;
out highp float weight;
#endif
#ifndef HAS_UNIFORM_u_radius
layout (location = 2) in highp vec2 a_radius;
#endif

void main() {
    #ifndef HAS_UNIFORM_u_weight
weight = unpack_mix_vec2(a_weight, u_weight_t);
#else
highp float weight = u_weight;
#endif
    #ifndef HAS_UNIFORM_u_radius
highp float radius = unpack_mix_vec2(a_radius, u_radius_t);
#else
highp float radius = u_radius;
#endif

    highp float level = u_levels_per_doubling * log2(clamp(radius, u_radius_range.x, u_radius_range.y));
    v_share = max(1.0 - abs(level - u_level), 0.0);
    if (v_share == 0.0) {
        // Outside the clip volume, which drops the triangles before any fragment is shaded.
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // With 3D terrain on, each vertex sits at the terrain's elevation, as in GL JS.
    highp float elevation = get_elevation(a_pos, u_dem, u_dem_coords, u_dem_unpack, u_dem_dim, u_dem_exaggeration, u_dem_enabled);
    gl_Position = u_matrix * vec4(a_pos, elevation, 1);
    // Shrinks the screen to the middle of the texture, which leaves the margin around it to what
    // lies just past the screen's edges.
    gl_Position.xy *= u_screen_share;
}
)";
    static constexpr const char* fragment = R"(layout (std140) uniform HeatmapEvaluatedPropsUBO {
    highp float u_weight;
    highp float u_radius;
    highp float u_intensity;
    lowp float props_pad1;
};

in highp float v_share;

#ifndef HAS_UNIFORM_u_weight
in highp float weight;
#endif

void main() {
    #ifdef HAS_UNIFORM_u_weight
highp float weight = u_weight;
#endif

    // Polygon coverage, which the blur passes then spread by the kernel.
    // Red adds up the score. For an app that draws a score divided by the weights that have data (app patch,
    // not in GL JS), a negative heatmap-weight, down to -1, adds to that divisor in green instead, and one
    // below -1 marks ground to leave clear, in blue.
    highp float divisor = weight >= -1.0 ? max(-weight, 0.0) : 0.0;
    highp float clear = weight < -1.0 ? 1.0 : 0.0;
    fragColor = vec4(vec3(max(weight, 0.0) * u_intensity, divisor, clear) * v_share, 1.0);

#ifdef OVERDRAW_INSPECTOR
    fragColor = vec4(1.0);
#endif
}
)";
};

} // namespace shaders
} // namespace mln
