#pragma once

#include <mln/shaders/heatmap_texture_layer_ubo.hpp>
#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/mtl/shader_program.hpp>

namespace mln {
namespace shaders {

constexpr auto heatmapTextureShaderPrelude = R"(

enum {
    idHeatmapTexturePropsUBO = drawableReservedUBOCount,
    heatmapTextureUBOCount
};

struct alignas(16) HeatmapTexturePropsUBO {
    /*  0 */ float4x4 matrix;
    /* 64 */ float opacity;
    /* 68 */ float pad1;
    /* 72 */ float pad2;
    /* 76 */ float pad3;
    /* 80 */
};
static_assert(sizeof(HeatmapTexturePropsUBO) == 5 * 16, "wrong size");

)";

constexpr auto heatmapBlurShaderPrelude = R"(

enum {
    idHeatmapBlurPropsUBO = drawableReservedUBOCount,
    heatmapBlurUBOCount
};

struct alignas(16) HeatmapBlurPropsUBO {
    /*  0 */ float2 step;
    /*  8 */ float sigma;
    /* 12 */ float pad1;
    /* 16 */ float2 pad2;
    /* 24 */ float2 ratio;
    /* 32 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 2 * 16, "wrong size");

)";

template <>
struct ShaderSource<BuiltIn::HeatmapTextureShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "HeatmapTextureShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 2> textures;

    static constexpr auto prelude = heatmapTextureShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    short2 pos [[attribute(0)]];
};

struct FragmentStage {
    float4 position [[position, invariant]];
    float2 pos;
};

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]],
                                device const GlobalPaintParamsUBO& paintParams [[buffer(idGlobalPaintParamsUBO)]],
                                device const HeatmapTexturePropsUBO& props [[buffer(idHeatmapTexturePropsUBO)]]) {

    const float2 pos = float2(vertx.pos);
    const float4 position = props.matrix * float4(pos * paintParams.world_size, 0, 1);

    return {
        .position    = position,
        .pos         = pos,
    };
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const HeatmapTexturePropsUBO& props [[buffer(idHeatmapTexturePropsUBO)]],
                            texture2d<float, access::sample> image [[texture(0)]],
                            texture2d<float, access::sample> color_ramp [[texture(1)]],
                            sampler image_sampler [[sampler(0)]],
                            sampler color_ramp_sampler [[sampler(1)]]) {

#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

    float t = image.sample(image_sampler, in.pos).r;
    float4 color = color_ramp.sample(color_ramp_sampler, float2(t, 0.5));
    return half4(color * props.opacity);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "HeatmapBlurShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto prelude = heatmapBlurShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    short2 pos [[attribute(0)]];
};

struct FragmentStage {
    float4 position [[position, invariant]];
    float2 pos;
};

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]]) {
    // A quad over the whole target, sampling the source at the same place. Texture rows run
    // from the top, so the texture coordinate's y is the reverse of the position's.
    const float2 pos = float2(vertx.pos);
    return {
        .position    = float4(pos * 2.0 - 1.0, 0, 1),
        .pos         = float2(pos.x, 1.0 - pos.y),
    };
}

// The mean of the image over the footprint of this texel, props.ratio texels of the image on each
// side, with each texel of the image weighted by how much of it the footprint covers.
float area(const float2 fragCoord, device const HeatmapBlurPropsUBO& props, texture2d<float, access::sample> image) {
    const float2 lo = (fragCoord - 0.5) * props.ratio;
    const float2 hi = lo + props.ratio;
    const int2 first = int2(floor(lo));
    const int2 last = int2(ceil(hi)) - 1;
    const int2 size = int2(image.get_width(), image.get_height());

    float sum = 0.0;
    for (int y = first.y; y <= last.y; y++) {
        const float wy = min(hi.y, float(y + 1)) - max(lo.y, float(y));
        for (int x = first.x; x <= last.x; x++) {
            const float wx = min(hi.x, float(x + 1)) - max(lo.x, float(x));
            sum += wx * wy * image.read(uint2(clamp(int2(x, y), int2(0), size - 1))).r;
        }
    }
    return sum / (props.ratio.x * props.ratio.y);
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const HeatmapBlurPropsUBO& props [[buffer(idHeatmapBlurPropsUBO)]],
                            texture2d<float, access::sample> image [[texture(0)]],
                            sampler image_sampler [[sampler(0)]]) {
    if (props.ratio.x > 0.0) {
        return half4(area(in.position.xy, props, image), 1.0, 1.0, 1.0);
    }

    if (props.sigma < 0.01) {
        return half4(image.sample(image_sampler, in.pos).r, 1.0, 1.0, 1.0);
    }

    // One direction of a separable Gaussian, normalized so that a flat area keeps its value.
    const int reach = min(int(ceil(3.0 * props.sigma)), 32);
    float sum = 0.0;
    float total = 0.0;
    for (int i = -reach; i <= reach; i++) {
        const float offset = float(i);
        const float w = exp(-0.5 * offset * offset / (props.sigma * props.sigma));
        sum += w * image.sample(image_sampler, in.pos + offset * props.step).r;
        total += w;
    }

    return half4(sum / total, 1.0, 1.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
