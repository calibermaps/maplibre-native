#pragma once

#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/webgpu/shader_program.hpp>
#include <mln/shaders/heatmap_layer_ubo.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::HeatmapShader, gfx::Backend::Type::WebGPU> {
    static constexpr const char* name = "HeatmapShader";
    static const std::array<AttributeInfo, 3> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 2> textures;

    static constexpr auto vertex = R"(
struct VertexInput {
    @location(0) position: vec2<i32>,
#ifndef HAS_UNIFORM_u_weight
    @location(1) weight: vec2<f32>,
#endif
#ifndef HAS_UNIFORM_u_radius
    @location(2) radius: vec2<f32>,
#endif
};

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) weight: f32,
    @location(1) extrude: vec2<f32>,
    @location(2) visibility: f32,
};

struct HeatmapDrawableUBO {
    matrix: mat4x4<f32>,
    extrude_scale: f32,
    weight_t: f32,
    radius_t: f32,
    depth_enabled: f32,
    dem_coords: vec4<f32>,
    dem_unpack: vec4<f32>,
    dem_dim: f32,
    dem_exaggeration: f32,
    dem_enabled: f32,
    units_to_pixels_y: f32,
};

struct HeatmapEvaluatedPropsUBO {
    weight: f32,
    radius: f32,
    intensity: f32,
    padding: f32,
};

struct GlobalIndexUBO {
    value: u32,
    pad: vec3<u32>,
};

@group(0) @binding(1) var<uniform> globalIndex: GlobalIndexUBO;
@group(0) @binding(2) var<storage, read> drawableVector: array<HeatmapDrawableUBO>;
@group(0) @binding(4) var<uniform> props: HeatmapEvaluatedPropsUBO;
@group(1) @binding(0) var dem_sampler: sampler;
@group(1) @binding(1) var dem_texture: texture_2d<f32>;
@group(1) @binding(2) var depth_sampler: sampler;
@group(1) @binding(3) var depth_texture: texture_2d<f32>;

const ZERO: f32 = 1.0 / 255.0 / 16.0;
const GAUSS_COEF: f32 = 0.3989422804014327;

@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;

    let drawable = drawableVector[globalIndex.value];

#ifdef HAS_UNIFORM_u_weight
    let weight = props.weight;
#else
    let weight = unpack_mix_float(in.weight, drawable.weight_t);
#endif

#ifdef HAS_UNIFORM_u_radius
    let radius = props.radius;
#else
    let radius = unpack_mix_float(in.radius, drawable.radius_t);
#endif

    let pos = vec2<f32>(f32(in.position.x), f32(in.position.y));
    let unscaled_extrude = fma(vec2<f32>(f32(in.position.x & 1), f32(in.position.y & 1)), vec2<f32>(2.0, 2.0),
                               vec2<f32>(-1.0, -1.0));

    let S = sqrt(-2.0 * log(ZERO / (max(weight, ZERO) * max(props.intensity, ZERO) * GAUSS_COEF))) / 3.0;
    let extrude = S * unscaled_extrude;
    let scaled_extrude = extrude * radius * drawable.extrude_scale;

    let base = floor(pos * 0.5);

    // With 3D terrain on, lift the kernel to the terrain height at its centre
    let ele = get_elevation(base, dem_texture, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);

    out.position = drawable.matrix * vec4<f32>(base + scaled_extrude, ele, 1.0);
    out.weight = weight;
    out.extrude = extrude;
    // A kernel whose centre is behind terrain adds nothing to the density texture
    out.visibility = calculate_visibility(drawable.matrix * vec4<f32>(base, ele, 1.0), depth_texture, depth_sampler, drawable.depth_enabled, drawable.units_to_pixels_y);

    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @location(0) weight: f32,
    @location(1) extrude: vec2<f32>,
    @location(2) visibility: f32,
};

struct HeatmapEvaluatedPropsUBO {
    weight: f32,
    radius: f32,
    intensity: f32,
    padding: f32,
};

const GAUSS_COEF: f32 = 0.3989422804014327;

@group(0) @binding(4) var<uniform> props: HeatmapEvaluatedPropsUBO;

@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
#ifdef OVERDRAW_INSPECTOR
    return vec4<f32>(1.0, 1.0, 1.0, 1.0);
#else
    let d = -0.5 * 3.0 * 3.0 * dot(in.extrude, in.extrude);
    let val = in.weight * props.intensity * GAUSS_COEF * exp(d) * in.visibility;
    return vec4<f32>(val, 1.0, 1.0, 1.0);
#endif
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapLineShader, gfx::Backend::Type::WebGPU> {
    static constexpr const char* name = "HeatmapLineShader";
    static const std::array<AttributeInfo, 4> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto vertex = R"(
struct VertexInput {
    @location(0) segment: vec4<i32>,
    @location(1) corner: vec2<i32>,
#ifndef HAS_UNIFORM_u_weight
    @location(2) weight: vec2<f32>,
#endif
#ifndef HAS_UNIFORM_u_radius
    @location(3) radius: vec2<f32>,
#endif
};

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) weight: f32,
    @location(1) coord: vec2<f32>,
    @location(2) length: f32,
};

struct HeatmapDrawableUBO {
    matrix: mat4x4<f32>,
    extrude_scale: f32,
    weight_t: f32,
    radius_t: f32,
    depth_enabled: f32,
    dem_coords: vec4<f32>,
    dem_unpack: vec4<f32>,
    dem_dim: f32,
    dem_exaggeration: f32,
    dem_enabled: f32,
    units_to_pixels_y: f32,
};

struct HeatmapEvaluatedPropsUBO {
    weight: f32,
    radius: f32,
    intensity: f32,
    padding: f32,
};

struct GlobalIndexUBO {
    value: u32,
    pad: vec3<u32>,
};

@group(0) @binding(1) var<uniform> globalIndex: GlobalIndexUBO;
@group(0) @binding(2) var<storage, read> drawableVector: array<HeatmapDrawableUBO>;
@group(0) @binding(4) var<uniform> props: HeatmapEvaluatedPropsUBO;
@group(1) @binding(0) var dem_sampler: sampler;
@group(1) @binding(1) var dem_texture: texture_2d<f32>;

// Effective "0" in the kernel density texture, as in the point shader: the quad reaches as far
// from the segment as the kernel stays above it.
const ZERO: f32 = 1.0 / 255.0 / 16.0;

@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;

    let drawable = drawableVector[globalIndex.value];

#ifdef HAS_UNIFORM_u_weight
    let weight = props.weight;
#else
    let weight = unpack_mix_float(in.weight, drawable.weight_t);
#endif

#ifdef HAS_UNIFORM_u_radius
    let radius = props.radius;
#else
    let radius = unpack_mix_float(in.radius, drawable.radius_t);
#endif

    // Every corner of the quad carries both ends of its segment. corner.x is 0 at the start
    // and 1 at the end, corner.y is -1 on one side of the segment and 1 on the other.
    let start = vec2<f32>(f32(in.segment.x), f32(in.segment.y));
    let end = vec2<f32>(f32(in.segment.z), f32(in.segment.w));
    let corner = vec2<f32>(f32(in.corner.x), f32(in.corner.y));

    // The kernel is a Gaussian with sigma = radius / 3, in tile units, as for a point, which takes a
    // negative radius as its size too.
    let sigma = abs(radius) / 3.0 * drawable.extrude_scale;
    let reach = sqrt(max(-2.0 * log(ZERO / max(weight * props.intensity, ZERO)), 0.0));
    let len = length(end - start);
    let dir = (end - start) / len;
    let normal = vec2<f32>(-dir.y, dir.x);

    let along = corner.x * len + (corner.x * 2.0 - 1.0) * reach * sigma;
    let across = corner.y * reach * sigma;
    let pos = start + dir * along + normal * across;

    // With 3D terrain on, each end of the segment sits at its own elevation, and the quad follows the
    // slope between them on past the ends, so that the segments of a line meet, as in GL JS.
    let start_elevation = get_elevation(start, dem_texture, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    let end_elevation = get_elevation(end, dem_texture, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    let elevation = start_elevation + (end_elevation - start_elevation) * along / len;

    out.position = drawable.matrix * vec4<f32>(pos, elevation, 1.0);
    out.weight = weight;
    // Distances from the segment's start, in units of sigma.
    out.coord = vec2<f32>(along, across) / sigma;
    out.length = len / sigma;

    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @location(0) weight: f32,
    @location(1) coord: vec2<f32>,
    @location(2) length: f32,
};

struct HeatmapEvaluatedPropsUBO {
    weight: f32,
    radius: f32,
    intensity: f32,
    padding: f32,
};

const INV_SQRT2: f32 = 0.7071067811865476;

@group(0) @binding(4) var<uniform> props: HeatmapEvaluatedPropsUBO;

// Abramowitz and Stegun 7.1.26, accurate to 1.5e-7.
fn erf_approx(x: f32) -> f32 {
    let a = abs(x);
    let t = 1.0 / (1.0 + 0.3275911 * a);
    let p = ((((1.061405429 * t - 1.453152027) * t + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t;
    let y = 1.0 - p * exp(-a * a);
    return sign(x) * y;
}

@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
#ifdef OVERDRAW_INSPECTOR
    return vec4<f32>(1.0, 1.0, 1.0, 1.0);
#else
    // The point kernel integrated along the segment, with distances in units of sigma: a Gaussian
    // across the line, times the share of the kernel that falls between the segment's two ends.
    // A long line reaches weight * intensity.
    let across = exp(-0.5 * in.coord.y * in.coord.y);
    let along = 0.5 * (erf_approx((in.length - in.coord.x) * INV_SQRT2) + erf_approx(in.coord.x * INV_SQRT2));
    return vec4<f32>(in.weight * props.intensity * across * along, 1.0, 1.0, 1.0);
#endif
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapFillShader, gfx::Backend::Type::WebGPU> {
    static constexpr const char* name = "HeatmapFillShader";
    static const std::array<AttributeInfo, 3> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto vertex = R"(
struct VertexInput {
    @location(0) position: vec2<i32>,
#ifndef HAS_UNIFORM_u_weight
    @location(1) weight: vec2<f32>,
#endif
#ifndef HAS_UNIFORM_u_radius
    @location(2) radius: vec2<f32>,
#endif
};

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) weight: f32,
    // The share of this polygon's weight that the blur at fill.level carries: all of it at the
    // polygon's own level, falling linearly to none one level away, so that the shares of the two
    // levels around its radius add up to the whole.
    @location(1) share: f32,
};

struct HeatmapDrawableUBO {
    matrix: mat4x4<f32>,
    extrude_scale: f32,
    weight_t: f32,
    radius_t: f32,
    depth_enabled: f32,
    dem_coords: vec4<f32>,
    dem_unpack: vec4<f32>,
    dem_dim: f32,
    dem_exaggeration: f32,
    dem_enabled: f32,
    units_to_pixels_y: f32,
};

struct HeatmapEvaluatedPropsUBO {
    weight: f32,
    radius: f32,
    intensity: f32,
    padding: f32,
};

struct HeatmapFillPropsUBO {
    level: f32,
    levels_per_doubling: f32,
    radius_range: vec2<f32>,
    screen_share: vec2<f32>,
    pad1: f32,
    pad2: f32,
};

struct GlobalIndexUBO {
    value: u32,
    pad: vec3<u32>,
};

@group(0) @binding(1) var<uniform> globalIndex: GlobalIndexUBO;
@group(0) @binding(2) var<storage, read> drawableVector: array<HeatmapDrawableUBO>;
@group(0) @binding(4) var<uniform> props: HeatmapEvaluatedPropsUBO;
@group(0) @binding(5) var<uniform> fill: HeatmapFillPropsUBO;
@group(1) @binding(0) var dem_sampler: sampler;
@group(1) @binding(1) var dem_texture: texture_2d<f32>;

@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;

    let drawable = drawableVector[globalIndex.value];

#ifdef HAS_UNIFORM_u_weight
    let weight = props.weight;
#else
    let weight = unpack_mix_float(in.weight, drawable.weight_t);
#endif

#ifdef HAS_UNIFORM_u_radius
    let radius = props.radius;
#else
    let radius = unpack_mix_float(in.radius, drawable.radius_t);
#endif

    let level = fill.levels_per_doubling * log2(clamp(radius, fill.radius_range.x, fill.radius_range.y));
    out.share = max(1.0 - abs(level - fill.level), 0.0);
    out.weight = weight;
    if (out.share == 0.0) {
        // Outside the clip volume, which drops the triangles before any fragment is shaded.
        out.position = vec4<f32>(2.0, 2.0, 2.0, 1.0);
        return out;
    }

    let pos = vec2<f32>(f32(in.position.x), f32(in.position.y));
    // With 3D terrain on, each vertex sits at the terrain's elevation, as in GL JS.
    let elevation = get_elevation(pos, dem_texture, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    out.position = drawable.matrix * vec4<f32>(pos, elevation, 1.0);
    // Shrinks the screen to the middle of the texture, which leaves the margin around it to what
    // lies just past the screen's edges.
    out.position = vec4<f32>(out.position.xy * fill.screen_share, out.position.zw);

    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @location(0) weight: f32,
    @location(1) share: f32,
};

struct HeatmapEvaluatedPropsUBO {
    weight: f32,
    radius: f32,
    intensity: f32,
    padding: f32,
};

@group(0) @binding(4) var<uniform> props: HeatmapEvaluatedPropsUBO;

@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
#ifdef OVERDRAW_INSPECTOR
    return vec4<f32>(1.0, 1.0, 1.0, 1.0);
#else
    // Polygon coverage, which the blur passes then spread by the kernel.
    return vec4<f32>(in.weight * props.intensity * in.share, 1.0, 1.0, 1.0);
#endif
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapScaleShader, gfx::Backend::Type::WebGPU> {
    static constexpr const char* name = "HeatmapScaleShader";
    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto vertex = R"(
struct VertexInput {
    @location(0) position: vec2<i32>,
};

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) pos: vec2<f32>,
    @location(1) tile_units_per_pixel: f32,
};

struct HeatmapDrawableUBO {
    matrix: mat4x4<f32>,
    extrude_scale: f32,
    weight_t: f32,
    radius_t: f32,
    depth_enabled: f32,
    dem_coords: vec4<f32>,
    dem_unpack: vec4<f32>,
    dem_dim: f32,
    dem_exaggeration: f32,
    dem_enabled: f32,
    units_to_pixels_y: f32,
};

struct GlobalIndexUBO {
    value: u32,
    pad: vec3<u32>,
};

@group(0) @binding(1) var<uniform> globalIndex: GlobalIndexUBO;
@group(0) @binding(2) var<storage, read> drawableVector: array<HeatmapDrawableUBO>;
@group(1) @binding(0) var dem_sampler: sampler;
@group(1) @binding(1) var dem_texture: texture_2d<f32>;

// Projects the tile's ground as the fill shader projects polygons, onto 3D terrain where it is on, and
// carries its tile coordinates and how many tile units a pixel of ground is, as GL JS does. The quads
// past the north and south edges of the world have no terrain.
@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;
    let drawable = drawableVector[globalIndex.value];
    let pos = vec2<f32>(f32(in.position.x), f32(in.position.y));
    var elevation = 0.0;
    if (pos.y >= 0.0 && pos.y <= 8192.0) {
        elevation = get_elevation(pos, dem_texture, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    }
    out.position = drawable.matrix * vec4<f32>(pos, elevation, 1.0);
    out.pos = pos;
    out.tile_units_per_pixel = drawable.extrude_scale;
    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @location(0) pos: vec2<f32>,
    @location(1) tile_units_per_pixel: f32,
};

// How many texels of this texture a pixel of ground spans here, across the screen in r and down it in
// g: the spread, along each screen axis, of a circle on the ground one pixel across.
@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
    let across = dpdx(in.pos);
    let down = dpdy(in.pos);
    let area = abs(across.x * down.y - across.y * down.x);
    let scale = in.tile_units_per_pixel / max(area, 1e-20);
    return vec4<f32>(scale * length(down), scale * length(across), 0.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
