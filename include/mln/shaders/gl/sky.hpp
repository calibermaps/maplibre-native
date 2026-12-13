// Generated code, do not modify this file!
#pragma once
#include <mln/shaders/shader_source.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::SkyShader, gfx::Backend::Type::OpenGL> {
    static constexpr const char* name = "SkyShader";
    static constexpr const char* vertex = R"(layout (location = 0) in vec2 a_pos;
out highp vec2 v_pos;

void main() {
    v_pos = a_pos;
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
)";
    static constexpr const char* fragment = R"(in highp vec2 v_pos;

layout (std140) uniform SkyPropsUBO {
    highp vec4 u_sky_color;
    highp vec4 u_horizon_color;
    highp vec4 u_horizon_line;
    highp float u_sky_horizon_blend;
    lowp float props_pad1;
    lowp float props_pad2;
    lowp float props_pad3;
};

void main() {
    // How far above the horizon this point is, in device pixels (maplibre-gl-js sky.fragment.glsl)
    highp float blend = dot(u_horizon_line.xyz, vec3(v_pos, 1.0));
    if (blend <= 0.0) {
        discard;
    }
    fragColor = u_sky_color;
    if (blend < u_sky_horizon_blend) {
        fragColor = mix(u_sky_color, u_horizon_color, pow(1.0 - blend / u_sky_horizon_blend, 2.0));
    }

#ifdef OVERDRAW_INSPECTOR
    fragColor = vec4(1.0);
#endif
}
)";
};

} // namespace shaders
} // namespace mln
