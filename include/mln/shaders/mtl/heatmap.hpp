#pragma once

#include <mln/shaders/heatmap_layer_ubo.hpp>
#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/mtl/shader_program.hpp>

namespace mln {
namespace shaders {

constexpr auto heatmapShaderPrelude = R"(

enum {
    idHeatmapDrawableUBO = idDrawableReservedVertexOnlyUBO,
    idHeatmapEvaluatedPropsUBO = drawableReservedUBOCount,
    idHeatmapFillPropsUBO,
    heatmapUBOCount
};

struct alignas(16) HeatmapDrawableUBO {
    /*  0 */ float4x4 matrix;
    /* 64 */ float extrude_scale;

    // Interpolations
    /* 68 */ float weight_t;
    /* 72 */ float radius_t;
    /* 76 */ float depth_enabled;

    // 3D terrain elevation
    /*  80 */ float4 dem_coords;
    /*  96 */ float4 dem_unpack;
    /* 112 */ float dem_dim;
    /* 116 */ float dem_exaggeration;
    /* 120 */ float dem_enabled;
    /* 124 */ float units_to_pixels_y;
    /* 128 */
};
static_assert(sizeof(HeatmapDrawableUBO) == 8 * 16, "wrong size");

/// Evaluated properties that do not depend on the tile
struct alignas(16) HeatmapEvaluatedPropsUBO {
    /*  0 */ float weight;
    /*  4 */ float radius;
    /*  8 */ float intensity;
    /* 12 */ float padding;
    /* 16 */
};
static_assert(sizeof(HeatmapEvaluatedPropsUBO) == 16, "wrong size");

/// The blur that a pass draws heatmap polygons into.
struct alignas(16) HeatmapFillPropsUBO {
    /*  0 */ float level;
    /*  4 */ float levels_per_doubling;
    /*  8 */ float2 radius_range;
    /* 16 */ float2 screen_share;
    /* 24 */ float pad1;
    /* 28 */ float pad2;
    /* 32 */
};
static_assert(sizeof(HeatmapFillPropsUBO) == 2 * 16, "wrong size");

)";

template <>
struct ShaderSource<BuiltIn::HeatmapShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "HeatmapShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 3> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 2> textures;

    static constexpr auto prelude = heatmapShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    short2 pos [[attribute(0)]];

#if !defined(HAS_UNIFORM_u_weight)
    float2 weight [[attribute(1)]];
#endif
#if !defined(HAS_UNIFORM_u_radius)
    float2 radius [[attribute(2)]];
#endif
};

struct FragmentStage {
    float4 position [[position, invariant]];
    float weight;
    float2 extrude;
    float visibility;
};

// Effective "0" in the kernel density texture to adjust the kernel size to;
// this empirically chosen number minimizes artifacts on overlapping kernels
// for typical heatmap cases (assuming clustered source)
constant const float ZERO = 1.0 / 255.0 / 16.0;

// Gaussian kernel coefficient: 1 / sqrt(2 * PI)
#define GAUSS_COEF 0.3989422804014327

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]],
                                device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                                device const HeatmapDrawableUBO* drawableVector [[buffer(idHeatmapDrawableUBO)]],
                                device const HeatmapEvaluatedPropsUBO& props [[buffer(idHeatmapEvaluatedPropsUBO)]],
                                texture2d<float, access::sample> demTexture [[texture(0)]],
                                sampler demSampler [[sampler(0)]],
                                texture2d<float, access::sample> depthTexture [[texture(1)]],
                                sampler depthSampler [[sampler(1)]]) {

    device const HeatmapDrawableUBO& drawable = drawableVector[uboIndex];

#if defined(HAS_UNIFORM_u_weight)
    const auto weight = props.weight;
#else
    const auto weight = unpack_mix_float(vertx.weight, drawable.weight_t);
#endif
#if defined(HAS_UNIFORM_u_radius)
    const auto radius = props.radius;
#else
    const auto radius = unpack_mix_float(vertx.radius, drawable.radius_t);
#endif

    // unencode the extrusion vector that we snuck into the a_pos vector
    const float2 unscaled_extrude = float2(glMod(float2(vertx.pos), 2.0) * 2.0 - 1.0);

    // This 'extrude' comes in ranging from [-1, -1], to [1, 1].  We'll use
    // it to produce the vertices of a square mesh framing the point feature
    // we're adding to the kernel density texture.  We'll also pass it as
    // a varying, so that the fragment shader can determine the distance of
    // each fragment from the point feature.
    // Before we do so, we need to scale it up sufficiently so that the
    // kernel falls effectively to zero at the edge of the mesh.
    // That is, we want to know S such that
    // weight * u_intensity * GAUSS_COEF * exp(-0.5 * 3.0^2 * S^2) == ZERO
    // Which solves to:
    // S = sqrt(-2.0 * log(ZERO / (weight * u_intensity * GAUSS_COEF))) / 3.0
    const float S = sqrt(-2.0 * log(ZERO / (max(weight, ZERO) * max(props.intensity, ZERO) * GAUSS_COEF))) / 3.0;

    // Pass the varying in units of radius
    const float2 extrude = S * unscaled_extrude;

    // Scale by radius and the zoom-based scale factor to produce actual
    // mesh position
    const float2 scaled_extrude = extrude * radius * drawable.extrude_scale;

    // multiply a_pos by 0.5, since we had it * 2 in order to sneak
    // in extrusion data
    const float2 center = floor(float2(vertx.pos) * 0.5);

    // With 3D terrain on, lift the kernel to the terrain height at its centre
    const float ele = get_elevation(center,
                                    demTexture,
                                    demSampler,
                                    drawable.dem_coords,
                                    drawable.dem_unpack,
                                    drawable.dem_dim,
                                    drawable.dem_exaggeration,
                                    drawable.dem_enabled);

    const float4 pos = float4(center + scaled_extrude, ele, 1);

    // A kernel whose centre is behind terrain adds nothing to the density texture
    const float visibility = calculate_visibility(drawable.matrix * float4(center, ele, 1),
                                                  depthTexture,
                                                  depthSampler,
                                                  drawable.depth_enabled,
                                                  drawable.units_to_pixels_y);

    return {
        .position    = drawable.matrix * pos,
        .weight      = weight,
        .extrude     = extrude,
        .visibility  = visibility,
    };
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const HeatmapEvaluatedPropsUBO& props [[buffer(idHeatmapEvaluatedPropsUBO)]]) {
#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

    // Kernel density estimation with a Gaussian kernel of size 5x5
    const float d = -0.5 * 3.0 * 3.0 * dot(in.extrude, in.extrude);
    const float val = in.weight * props.intensity * GAUSS_COEF * exp(d) * in.visibility;

    return half4(val, 0.0, 0.0, 1.0);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapLineShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "HeatmapLineShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 4> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto prelude = heatmapShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    short4 segment [[attribute(0)]];
    short2 corner [[attribute(1)]];

#if !defined(HAS_UNIFORM_u_weight)
    float2 weight [[attribute(2)]];
#endif
#if !defined(HAS_UNIFORM_u_radius)
    float2 radius [[attribute(3)]];
#endif
};

struct FragmentStage {
    float4 position [[position, invariant]];
    float weight;
    float2 coord;
    float length;
};

// Effective "0" in the kernel density texture, as in the point shader: the quad reaches as far
// from the segment as the kernel stays above it.
constant const float ZERO = 1.0 / 255.0 / 16.0;

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]],
                                device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                                device const HeatmapDrawableUBO* drawableVector [[buffer(idHeatmapDrawableUBO)]],
                                device const HeatmapEvaluatedPropsUBO& props [[buffer(idHeatmapEvaluatedPropsUBO)]],
                                texture2d<float, access::sample> demTexture [[texture(0)]],
                                sampler demSampler [[sampler(0)]]) {

    device const HeatmapDrawableUBO& drawable = drawableVector[uboIndex];

#if defined(HAS_UNIFORM_u_weight)
    const auto weight = props.weight;
#else
    const auto weight = unpack_mix_float(vertx.weight, drawable.weight_t);
#endif
#if defined(HAS_UNIFORM_u_radius)
    const auto radius = props.radius;
#else
    const auto radius = unpack_mix_float(vertx.radius, drawable.radius_t);
#endif

    // Every corner of the quad carries both ends of its segment. corner.x is 0 at the start
    // and 1 at the end, corner.y is -1 on one side of the segment and 1 on the other.
    const float2 start = float2(vertx.segment.xy);
    const float2 end = float2(vertx.segment.zw);
    const float2 corner = float2(vertx.corner);

    // The kernel is a Gaussian with sigma = radius / 3, in tile units, as for a point, which takes a
    // negative radius as its size too.
    const float sigma = abs(radius) / 3.0 * drawable.extrude_scale;
    const float reach = sqrt(max(-2.0 * log(ZERO / max(weight * props.intensity, ZERO)), 0.0));
    const float len = length(end - start);
    const float2 dir = (end - start) / len;
    const float2 normal = float2(-dir.y, dir.x);

    const float along = corner.x * len + (corner.x * 2.0 - 1.0) * reach * sigma;
    const float across = corner.y * reach * sigma;
    const float2 pos = start + dir * along + normal * across;

    // With 3D terrain on, each end of the segment sits at its own elevation, and the quad follows the
    // slope between them on past the ends, so that the segments of a line meet, as in GL JS.
    const float start_elevation = get_elevation(start, demTexture, demSampler, drawable.dem_coords, drawable.dem_unpack,
                                                drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    const float end_elevation = get_elevation(end, demTexture, demSampler, drawable.dem_coords, drawable.dem_unpack,
                                              drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    const float elevation = start_elevation + (end_elevation - start_elevation) * along / len;

    return {
        .position    = drawable.matrix * float4(pos, elevation, 1),
        .weight      = weight,
        // Distances from the segment's start, in units of sigma.
        .coord       = float2(along, across) / sigma,
        .length      = len / sigma,
    };
}

#define INV_SQRT2 0.7071067811865476

// Abramowitz and Stegun 7.1.26, accurate to 1.5e-7.
float erf_approx(float x) {
    const float a = abs(x);
    const float t = 1.0 / (1.0 + 0.3275911 * a);
    const float p = ((((1.061405429 * t - 1.453152027) * t + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t;
    const float y = 1.0 - p * exp(-a * a);
    return sign(x) * y;
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const HeatmapEvaluatedPropsUBO& props [[buffer(idHeatmapEvaluatedPropsUBO)]]) {
#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

    // The point kernel integrated along the segment, with distances in units of sigma: a Gaussian
    // across the line, times the share of the kernel that falls between the segment's two ends.
    // A long line reaches weight * intensity.
    const float across = exp(-0.5 * in.coord.y * in.coord.y);
    const float along = 0.5 * (erf_approx((in.length - in.coord.x) * INV_SQRT2) + erf_approx(in.coord.x * INV_SQRT2));
    const float val = in.weight * props.intensity * across * along;

    return half4(val, 0.0, 0.0, 1.0);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapFillShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "HeatmapFillShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 3> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto prelude = heatmapShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    short2 pos [[attribute(0)]];

#if !defined(HAS_UNIFORM_u_weight)
    float2 weight [[attribute(1)]];
#endif
#if !defined(HAS_UNIFORM_u_radius)
    float2 radius [[attribute(2)]];
#endif
};

struct FragmentStage {
    float4 position [[position, invariant]];
    float weight;
    // The share of this polygon's weight that the blur at fill.level carries: all of it at the
    // polygon's own level, falling linearly to none one level away, so that the shares of the two
    // levels around its radius add up to the whole.
    float share;
};

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]],
                                device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                                device const HeatmapDrawableUBO* drawableVector [[buffer(idHeatmapDrawableUBO)]],
                                device const HeatmapEvaluatedPropsUBO& props [[buffer(idHeatmapEvaluatedPropsUBO)]],
                                device const HeatmapFillPropsUBO& fill [[buffer(idHeatmapFillPropsUBO)]],
                                texture2d<float, access::sample> demTexture [[texture(0)]],
                                sampler demSampler [[sampler(0)]]) {

    device const HeatmapDrawableUBO& drawable = drawableVector[uboIndex];

#if defined(HAS_UNIFORM_u_weight)
    const auto weight = props.weight;
#else
    const auto weight = unpack_mix_float(vertx.weight, drawable.weight_t);
#endif
#if defined(HAS_UNIFORM_u_radius)
    const auto radius = props.radius;
#else
    const auto radius = unpack_mix_float(vertx.radius, drawable.radius_t);
#endif

    const float level = fill.levels_per_doubling * log2(clamp(radius, fill.radius_range.x, fill.radius_range.y));
    const float share = max(1.0 - abs(level - fill.level), 0.0);
    if (share == 0.0) {
        // Outside the clip volume, which drops the triangles before any fragment is shaded.
        return {
            .position    = float4(2.0, 2.0, 2.0, 1.0),
            .weight      = 0.0,
            .share       = 0.0,
        };
    }

    // Shrinks the screen to the middle of the texture, which leaves the margin around it to what
    // lies just past the screen's edges.
    // With 3D terrain on, each vertex sits at the terrain's elevation, as in GL JS.
    const float elevation = get_elevation(float2(vertx.pos), demTexture, demSampler, drawable.dem_coords,
                                          drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration,
                                          drawable.dem_enabled);
    float4 position = drawable.matrix * float4(float2(vertx.pos), elevation, 1);
    position.xy *= fill.screen_share;
    return {
        .position    = position,
        .weight      = weight,
        .share       = share,
    };
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const HeatmapEvaluatedPropsUBO& props [[buffer(idHeatmapEvaluatedPropsUBO)]]) {
#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

    // Polygon coverage, which the blur passes then spread by the kernel.
    // Red adds up the score. For an app that draws a score divided by the weights that have data (app patch,
    // not in GL JS), a negative heatmap-weight, down to -1, adds to that divisor in green instead, and one
    // below -1 marks ground to leave clear, in blue.
    const float divisor = in.weight >= -1.0 ? max(-in.weight, 0.0) : 0.0;
    const float clear = in.weight < -1.0 ? 1.0 : 0.0;
    return half4(float4(float3(max(in.weight, 0.0) * props.intensity, divisor, clear) * in.share, 1.0));
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapScaleShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "HeatmapScaleShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto prelude = heatmapShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    short2 pos [[attribute(0)]];
};

struct FragmentStage {
    float4 position [[position, invariant]];
    float2 pos;
    float tile_units_per_pixel;
};

// Projects the tile's ground as the fill shader projects polygons, onto 3D terrain where it is on, and
// carries its tile coordinates and how many tile units a pixel of ground is, as GL JS does. The quads
// past the north and south edges of the world have no terrain.
FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]],
                                device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                                device const HeatmapDrawableUBO* drawableVector [[buffer(idHeatmapDrawableUBO)]],
                                texture2d<float, access::sample> demTexture [[texture(0)]],
                                sampler demSampler [[sampler(0)]]) {
    device const HeatmapDrawableUBO& drawable = drawableVector[uboIndex];
    const float2 pos = float2(vertx.pos);
    const float elevation = (pos.y < 0.0 || pos.y > 8192.0)
                                ? 0.0
                                : get_elevation(pos, demTexture, demSampler, drawable.dem_coords, drawable.dem_unpack,
                                                drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    return {
        .position             = drawable.matrix * float4(pos, elevation, 1),
        .pos                  = pos,
        .tile_units_per_pixel = drawable.extrude_scale,
    };
}

// How many texels of this texture a pixel of ground spans here, across the screen in r and down it in
// g: the spread, along each screen axis, of a circle on the ground one pixel across.
half4 fragment fragmentMain(FragmentStage in [[stage_in]]) {
    const float2 across = dfdx(in.pos);
    const float2 down = dfdy(in.pos);
    const float area = abs(across.x * down.y - across.y * down.x);
    const float scale = in.tile_units_per_pixel / max(area, 1e-20);
    return half4(scale * length(down), scale * length(across), 0.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
