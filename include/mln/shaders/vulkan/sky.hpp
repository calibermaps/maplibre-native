#pragma once

#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/vulkan/shader_program.hpp>

namespace mln {
namespace shaders {

constexpr auto skyShaderPrelude = R"(#define idSkyPropsUBO    layerUBOStartId)";

template <>
struct ShaderSource<BuiltIn::SkyShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "SkyShader";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 0> textures;

    static constexpr auto prelude = skyShaderPrelude;
    static constexpr auto vertex = R"(

layout(location = 0) in ivec2 in_position;

layout(location = 0) out vec2 frag_position;

void main() {
    frag_position = vec2(in_position);
    gl_Position = vec4(vec2(in_position), 0.0, 1.0);
    applySurfaceTransform();
}
)";

    static constexpr auto fragment = R"(

layout(location = 0) in vec2 frag_position;
layout(location = 0) out vec4 out_color;

layout(set = LAYER_SET_INDEX, binding = idSkyPropsUBO) uniform SkyPropsUBO {
    vec4 sky_color;
    vec4 horizon_color;
    vec4 horizon_line;
    float sky_horizon_blend;
    float pad1;
    float pad2;
    float pad3;
} props;

void main() {

#if defined(OVERDRAW_INSPECTOR)
    out_color = vec4(1.0);
    return;
#endif

    // How far above the horizon this point is, in device pixels (maplibre-gl-js sky.fragment.glsl)
    const float blend = dot(props.horizon_line.xyz, vec3(frag_position, 1.0));
    if (blend <= 0.0) {
        discard;
    }
    out_color = props.sky_color;
    if (blend < props.sky_horizon_blend) {
        out_color = mix(props.sky_color, props.horizon_color, pow(1.0 - blend / props.sky_horizon_blend, 2.0));
    }
}
)";
};

} // namespace shaders
} // namespace mln
