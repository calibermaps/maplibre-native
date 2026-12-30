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
    /* 68 */ float on_ground;
    /* 72 */ float pad1;
    /* 76 */ float pad2;
    /* 80 */ float4x4 ground_matrix;
    /* 144 */
};
static_assert(sizeof(HeatmapTexturePropsUBO) == 9 * 16, "wrong size");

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
    /* 16 */ float2 axis;
    /* 24 */ float2 ratio;
    /* 32 */ float2 image_share;
    /* 40 */ float2 screen_share;
    /* 48 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 3 * 16, "wrong size");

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
    /* 16 */ float2 axis;
    /* 24 */ float2 ratio;
    /* 32 */ float4 ground_to_clip;
    /* 48 */ float2 ground_to_clip_w;
    /* 56 */ float2 half_size;
    /* 64 */ float4 clip_to_ground_w;
    /* 80 */ float2 image_share;
    /* 88 */ float2 screen_share;
    /* 96 */
};
static_assert(sizeof(HeatmapBlurPropsUBO) == 6 * 16, "wrong size");

)";

template <>
struct ShaderSource<BuiltIn::HeatmapTextureShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "HeatmapTextureShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 3> textures;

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

// Where the ground seen at a place on the screen lies in the heatmap's flat view, or below 0 where there is none.
float2 flat_position(float2 pos,
                     device const HeatmapTexturePropsUBO& props,
                     texture2d<float, access::sample> depth_texture,
                     sampler depth_sampler) {
    // The digits of unpack_depth, from the far plane back, which keeps their precision far away.
    const float4 digits = round(depth_texture.sample(depth_sampler, pos) * 255.0);
    const float4 weights = float4(1.0 / 256.0, 1.0 / 65536.0, 1.0 / 16777216.0, 1.0 / 4294967296.0);
    const float from_far = 2.0 * dot(float4(256.0, 0.0, 0.0, 0.0) - digits, weights);
    const float4 seen = props.ground_matrix * float4(pos.x * 2.0 - 1.0, 1.0 - pos.y * 2.0, 1.0, from_far);
    if ((digits.x == 255.0 && digits.y == 255.0 && digits.z == 255.0) || seen.w <= 0.0) {
        return float2(-1.0);
    }
    return max(float2(seen.x, -seen.y) / seen.w * 0.5 + 0.5, 0.0);
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const HeatmapTexturePropsUBO& props [[buffer(idHeatmapTexturePropsUBO)]],
                            texture2d<float, access::sample> image [[texture(0)]],
                            texture2d<float, access::sample> color_ramp [[texture(1)]],
                            texture2d<float, access::sample> depth_texture [[texture(2)]],
                            sampler image_sampler [[sampler(0)]],
                            sampler color_ramp_sampler [[sampler(1)]],
                            sampler depth_sampler [[sampler(2)]]) {

#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

    const float2 pos = props.on_ground == 0.0 ? in.pos : flat_position(in.pos, props, depth_texture, depth_sampler);
    const float t = pos.x < 0.0 ? 0.0 : image.sample(image_sampler, pos).r;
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
    float2 ndc;
};

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]]) {
    // A quad over the whole target, sampling the source at the same place. Texture rows run
    // from the top, so the texture coordinate's y is the reverse of the position's.
    const float2 pos = float2(vertx.pos);
    return {
        .position    = float4(pos * 2.0 - 1.0, 0, 1),
        .pos         = float2(pos.x, 1.0 - pos.y),
        .ndc         = pos * 2.0 - 1.0,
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

// How many screen pixels a pixel of ground spans here, across the screen in x and down it in y: the
// spread, along each screen axis, of a circle on the ground one pixel across. Off the ground, past
// the horizon, it is 0.
float2 groundScale(const float2 ndc, device const HeatmapBlurPropsUBO& props) {
    const float inverse_w = dot(props.clip_to_ground_w.xyz, float3(ndc, 1.0));
    if (inverse_w <= 0.0) {
        return float2(0.0);
    }
    const float2 across = (props.ground_to_clip.xy - ndc.x * props.ground_to_clip_w) * inverse_w * props.half_size.x;
    const float2 down = (props.ground_to_clip.zw - ndc.y * props.ground_to_clip_w) * inverse_w * props.half_size.y;
    return float2(length(across), length(down));
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const HeatmapBlurPropsUBO& props [[buffer(idHeatmapBlurPropsUBO)]],
                            texture2d<float, access::sample> image [[texture(0)]],
                            sampler image_sampler [[sampler(0)]]) {
    if (props.ratio.x > 0.0) {
        return half4(area(in.position.xy, props, image), 1.0, 1.0, 1.0);
    }

    // Where the pixel is in the texture that is read, and on the screen. The textures have a margin
    // around the screen, so past its edges the screen position runs on past -1 and 1; there the
    // ground scale is taken to be the one at the nearest edge of the screen.
    const float2 pos = (in.pos - 0.5) * props.image_share + 0.5;
    const float2 ndc = clamp(in.ndc * props.screen_share, -1.0, 1.0);

    // A copy, as for the quads that add each blur into the density texture.
    if (props.sigma <= 0.0) {
        return half4(image.sample(image_sampler, pos).r, 1.0, 1.0, 1.0);
    }

    // The spread follows the ground: it is wider where a pixel of ground spans more of the screen.
    // Below 0.15 texels a neighbor's weight is under 1e-9, so a copy is exact, and the first tap's
    // weight can no longer round to 0 and make a pair's offset 0 / 0.
    const float sigma = props.sigma * dot(groundScale(ndc, props), props.axis);
    if (!(sigma >= 0.15)) { // also a spread that is not a number
        return half4(image.sample(image_sampler, pos).r, 1.0, 1.0, 1.0);
    }

    // One direction of a separable Gaussian, normalized so that a flat area keeps its value. Each
    // pair of neighboring taps on a side is read as one linearly filtered sample between them.
    const int reach = min(int(ceil(3.0 * sigma)), 32);
    const float k = -0.5 / (sigma * sigma);
    float sum = image.sample(image_sampler, pos).r;
    float total = 1.0;
    for (int i = 1; i <= reach; i += 2) {
        const float a = float(i);
        const float wa = exp(k * a * a);
        const float wb = i + 1 <= reach ? exp(k * (a + 1.0) * (a + 1.0)) : 0.0;
        const float w = wa + wb;
        const float offset = a + wb / w;
        sum += w * (image.sample(image_sampler, pos + offset * props.step).r +
                    image.sample(image_sampler, pos - offset * props.step).r);
        total += 2.0 * w;
    }

    return half4(sum / total, 1.0, 1.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
