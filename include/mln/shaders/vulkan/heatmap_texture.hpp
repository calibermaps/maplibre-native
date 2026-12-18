#pragma once

#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/vulkan/shader_program.hpp>

namespace mln {
namespace shaders {

constexpr auto heatmapTextureShaderPrelude = R"(#define idHeatmapTexturePropsUBO    layerUBOStartId)";
constexpr auto heatmapBlurShaderPrelude = R"(#define idHeatmapBlurPropsUBO    layerUBOStartId)";

template <>
struct ShaderSource<BuiltIn::HeatmapTextureShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapTextureShader";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 2> textures;

    static constexpr auto prelude = heatmapTextureShaderPrelude;
    static constexpr auto vertex = R"(

layout(location = 0) in ivec2 in_position;

layout(set = LAYER_SET_INDEX, binding = idHeatmapTexturePropsUBO) uniform HeatmapTexturePropsUBO {
    mat4 matrix;
    float opacity;
    float pad1;
    float pad2;
    float pad3;
} props;

layout(location = 0) out vec2 frag_position;

void main() {

    gl_Position = props.matrix * vec4(in_position * paintParams.world_size, 0, 1);
    applySurfaceTransform();

    frag_position = in_position;
}
)";

    static constexpr auto fragment = R"(

layout(location = 0) in vec2 frag_position;
layout(location = 0) out vec4 out_color;

layout(set = LAYER_SET_INDEX, binding = idHeatmapTexturePropsUBO) uniform HeatmapTexturePropsUBO {
    mat4 matrix;
    float opacity;
    float pad1;
    float pad2;
    float pad3;
} props;

layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 0) uniform sampler2D image_sampler;
layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 1) uniform sampler2D color_ramp_sampler;

void main() {

#if defined(OVERDRAW_INSPECTOR)
    out_color = vec4(1.0);
    return;
#endif

    const float t = texture(image_sampler, frag_position).r;
    const vec4 color = texture(color_ramp_sampler, vec2(t, 0.5));
    out_color = color * props.opacity;
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapBlurShader";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto prelude = heatmapBlurShaderPrelude;
    static constexpr auto vertex = R"(

layout(location = 0) in ivec2 in_position;

layout(location = 0) out vec2 frag_position;

void main() {
    // A quad over the whole target, sampling the source at the same place. The position is
    // flipped as in the other shaders, and texture rows run from the top, so the texture
    // coordinate's y is the reverse of the position's.
    const vec2 pos = vec2(in_position);
    gl_Position = vec4(pos * 2.0 - 1.0, 0, 1);
    gl_Position.y *= -1.0;

    frag_position = vec2(pos.x, 1.0 - pos.y);
}
)";

    static constexpr auto fragment = R"(

layout(location = 0) in vec2 frag_position;
layout(location = 0) out vec4 out_color;

layout(set = LAYER_SET_INDEX, binding = idHeatmapBlurPropsUBO) uniform HeatmapBlurPropsUBO {
    vec2 step;
    float sigma;
    float pad1;
} props;

layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 0) uniform sampler2D image_sampler;

void main() {
    if (props.sigma < 0.01) {
        out_color = vec4(texture(image_sampler, frag_position).r, 1.0, 1.0, 1.0);
        return;
    }

    // One direction of a separable Gaussian, normalized so that a flat area keeps its value.
    const int reach = min(int(ceil(3.0 * props.sigma)), 32);
    float sum = 0.0;
    float total = 0.0;
    for (int i = -reach; i <= reach; i++) {
        const float offset = float(i);
        const float w = exp(-0.5 * offset * offset / (props.sigma * props.sigma));
        sum += w * texture(image_sampler, frag_position + offset * props.step).r;
        total += w;
    }

    out_color = vec4(sum / total, 1.0, 1.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
