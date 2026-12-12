#pragma once

#include <mln/shaders/sky_layer_ubo.hpp>
#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/mtl/shader_program.hpp>

namespace mln {
namespace shaders {

constexpr auto skyShaderPrelude = R"(

enum {
    idSkyPropsUBO = drawableReservedUBOCount,
    skyUBOCount
};

struct alignas(16) SkyPropsUBO {
    /*  0 */ float4 sky_color;
    /* 16 */ float4 horizon_color;
    /* 32 */ float4 horizon_line;
    /* 48 */ float sky_horizon_blend;
    /* 52 */ float pad1;
    /* 56 */ float pad2;
    /* 60 */ float pad3;
    /* 64 */
};
static_assert(sizeof(SkyPropsUBO) == 4 * 16, "wrong size");

)";

template <>
struct ShaderSource<BuiltIn::SkyShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "SkyShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 0> textures;

    static constexpr auto prelude = skyShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    short2 pos [[attribute(0)]];
};

struct FragmentStage {
    float4 position [[position, invariant]];
    float2 pos;
};

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]]) {
    const float2 pos = float2(vertx.pos);
    return {
        .position = float4(pos, 0.0, 1.0),
        .pos      = pos,
    };
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const SkyPropsUBO& props [[buffer(idSkyPropsUBO)]]) {
#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

    // How far above the horizon this point is, in device pixels (maplibre-gl-js sky.fragment.glsl)
    const float blend = dot(props.horizon_line.xyz, float3(in.pos, 1.0));
    if (blend <= 0.0) {
        discard_fragment();
    }
    float4 color = props.sky_color;
    if (blend < props.sky_horizon_blend) {
        color = mix(props.sky_color, props.horizon_color, pow(1.0 - blend / props.sky_horizon_blend, 2.0));
    }
    return half4(color);
}
)";
};

} // namespace shaders
} // namespace mln
