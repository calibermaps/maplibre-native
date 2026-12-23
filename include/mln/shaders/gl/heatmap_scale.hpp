// Generated code, do not modify this file!
#pragma once
#include <mln/shaders/shader_source.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::HeatmapScaleShader, gfx::Backend::Type::OpenGL> {
    static constexpr const char* name = "HeatmapScaleShader";
    static constexpr const char* vertex = R"(layout (location = 0) in vec2 a_pos;

layout (std140) uniform HeatmapDrawableUBO {
    highp mat4 u_matrix;
    highp float u_extrude_scale;
    // Interpolations
    lowp float u_weight_t;
    lowp float u_radius_t;
    lowp float drawable_pad1;
};

out highp vec2 v_pos;
out highp float v_tile_units_per_pixel;
#ifdef PROJECTION_GLOBE
out highp vec2 v_pole_scale;
out highp float v_pole;
out highp vec4 v_clip;

// Where `pos` lands on the screen, from -1 to 1 across and down.
vec2 projectToScreen(vec2 pos) {
    vec4 clip = projectTile(pos, pos);
    return clip.xy / clip.w;
}
#endif

// Projects the tile's ground as heatmap_fill.vertex.glsl projects polygons, and carries its tile
// coordinates and how many tile units a pixel of ground is there, as the line kernel measures it,
// as GL JS does. The globe's pole caps join the edge of the tile to the pole vertices, whose tile
// coordinates say nothing of where they are, so the caps carry a scale worked out at each vertex,
// from where points a little across and down from it land on the screen, at the nearest corner of the
// tile for a pole vertex.
void main() {
    bool pole = a_pos.y < -32767.5 || a_pos.y > 32766.5;
    vec2 pos = pole ? clamp(a_pos, 0.0, 8192.0) : a_pos;
    v_pos = pos;
    v_tile_units_per_pixel = u_extrude_scale * projectLineThickness(pos.y);

#ifdef PROJECTION_GLOBE
    vec2 here = projectToScreen(pos);
    vec2 across = (projectToScreen(pos + vec2(16.0, 0.0)) - here) / 16.0;
    vec2 down = (projectToScreen(pos + vec2(0.0, 16.0)) - here) / 16.0;
    v_pole_scale = v_tile_units_per_pixel * vec2(length(vec2(across.x, down.x)), length(vec2(across.y, down.y)));
    v_pole = pole ? 1.0 : 0.0;
    gl_Position = projectTile(a_pos, a_pos);
    v_clip = gl_Position;
#else
    gl_Position = u_matrix * vec4(a_pos, 0, 1);
#endif
}
)";
    static constexpr const char* fragment = R"(in highp vec2 v_pos;
in highp float v_tile_units_per_pixel;
#ifdef PROJECTION_GLOBE
in highp vec2 v_pole_scale;
in highp float v_pole;
in highp vec4 v_clip;
#endif

// How many texels of this texture a pixel of ground spans here, across the screen in r and down it
// in g: the spread, along each screen axis, of a circle on the ground one pixel across.
void main() {
    highp vec2 across = dFdx(v_pos);
    highp vec2 down = dFdy(v_pos);
#ifdef PROJECTION_GLOBE
    // The pole caps' scale is in screen units of -1 to 1, which the screen position's step from one
    // texel to the next turns into texels.
    highp vec2 screen = v_clip.xy / v_clip.w;
    highp vec2 texel = vec2(abs(dFdx(screen.x)), abs(dFdy(screen.y)));
    if (v_pole > 0.0) {
        fragColor = vec4(v_pole_scale / max(texel, vec2(1e-20)), 0.0, 1.0);
        return;
    }
#endif
    highp float area = abs(across.x * down.y - across.y * down.x);
    highp float scale = v_tile_units_per_pixel / max(area, 1e-20);
    fragColor = vec4(scale * length(down), scale * length(across), 0.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
