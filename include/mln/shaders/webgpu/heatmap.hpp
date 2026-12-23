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
    static const std::array<TextureInfo, 0> textures;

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
};

struct HeatmapDrawableUBO {
    matrix: mat4x4<f32>,
    extrude_scale: f32,
    weight_t: f32,
    radius_t: f32,
    globe_extrude_scale: f32,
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
@group(0) @binding(4) var<storage, read> projectionVector: array<ProjectionUBO>;
@group(0) @binding(5) var<uniform> props: HeatmapEvaluatedPropsUBO;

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
#ifdef PROJECTION_GLOBE
    let center_vector = projectToSphere(base, vec2<f32>(0.0, 0.0), projectionVector[globalIndex.value]);
    let corner_vector = globeRotateVector(center_vector, extrude * radius * drawable.globe_extrude_scale);
    out.position = interpolateProjection(base + scaled_extrude, corner_vector, 0.0, projectionVector[globalIndex.value]);
#else
    out.position = drawable.matrix * vec4<f32>(base + scaled_extrude, 0.0, 1.0);
#endif
    out.weight = weight;
    out.extrude = extrude;

    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @location(0) weight: f32,
    @location(1) extrude: vec2<f32>,
};

struct HeatmapEvaluatedPropsUBO {
    weight: f32,
    radius: f32,
    intensity: f32,
    padding: f32,
};

const GAUSS_COEF: f32 = 0.3989422804014327;

@group(0) @binding(5) var<uniform> props: HeatmapEvaluatedPropsUBO;

@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
#ifdef OVERDRAW_INSPECTOR
    return vec4<f32>(1.0, 1.0, 1.0, 1.0);
#else
    let d = -0.5 * 3.0 * 3.0 * dot(in.extrude, in.extrude);
    let val = in.weight * props.intensity * GAUSS_COEF * exp(d);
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
    static const std::array<TextureInfo, 0> textures;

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
    pad1: f32,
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
@group(0) @binding(4) var<storage, read> projectionVector: array<ProjectionUBO>;
@group(0) @binding(5) var<uniform> props: HeatmapEvaluatedPropsUBO;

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
    // On the globe a tile unit spans less ground towards the poles, so sigma follows the segment's latitude, as in GL JS.
    let sigma = abs(radius) / 3.0 * drawable.extrude_scale * projectLineThickness((start.y + end.y) * 0.5, projectionVector[globalIndex.value]);
    let reach = sqrt(max(-2.0 * log(ZERO / max(weight * props.intensity, ZERO)), 0.0));
    let len = length(end - start);
    let dir = (end - start) / len;
    let normal = vec2<f32>(-dir.y, dir.x);

    let along = corner.x * len + (corner.x * 2.0 - 1.0) * reach * sigma;
    let across = corner.y * reach * sigma;
    let pos = start + dir * along + normal * across;

#ifdef PROJECTION_GLOBE
    // On the globe the quad is projected onto the sphere, as in GL JS.
    out.position = projectTileWithElevation(pos, 0.0, projectionVector[globalIndex.value]);
#else
    out.position = drawable.matrix * vec4<f32>(pos, 0.0, 1.0);
#endif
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

@group(0) @binding(5) var<uniform> props: HeatmapEvaluatedPropsUBO;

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
    static const std::array<TextureInfo, 0> textures;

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
    pad1: f32,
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
@group(0) @binding(4) var<storage, read> projectionVector: array<ProjectionUBO>;
@group(0) @binding(5) var<uniform> props: HeatmapEvaluatedPropsUBO;
@group(0) @binding(6) var<uniform> fill: HeatmapFillPropsUBO;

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
#ifdef PROJECTION_GLOBE
    // On the globe each vertex is projected onto the sphere, as in GL JS.
    out.position = projectTileWithPoles(pos, pos, projectionVector[globalIndex.value]);
#else
    out.position = drawable.matrix * vec4<f32>(pos, 0.0, 1.0);
    // Pole vertices, which the globe places at the poles, are dropped on a flat map, as GL JS drops them.
    if (pos.y < -32767.5 || pos.y > 32766.5) {
        out.position.z = -10000000.0;
    }
#endif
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

@group(0) @binding(5) var<uniform> props: HeatmapEvaluatedPropsUBO;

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
    static const std::array<TextureInfo, 0> textures;

    static constexpr auto vertex = R"(
struct VertexInput {
    @location(0) position: vec2<i32>,
};

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) pos: vec2<f32>,
    @location(1) tile_units_per_pixel: f32,
    @location(2) pole_scale: vec2<f32>,
    @location(3) pole: f32,
    @location(4) clip: vec4<f32>,
};

struct HeatmapDrawableUBO {
    matrix: mat4x4<f32>,
    extrude_scale: f32,
    weight_t: f32,
    radius_t: f32,
    globe_extrude_scale: f32,
};

struct GlobalIndexUBO {
    value: u32,
    pad: vec3<u32>,
};

@group(0) @binding(1) var<uniform> globalIndex: GlobalIndexUBO;
@group(0) @binding(2) var<storage, read> drawableVector: array<HeatmapDrawableUBO>;
@group(0) @binding(4) var<storage, read> projectionVector: array<ProjectionUBO>;

// Where `pos` lands on the screen, from -1 to 1 across and down.
fn projectToScreen(pos: vec2<f32>, projection: ProjectionUBO) -> vec2<f32> {
    let clip = projectTileWithPoles(pos, pos, projection);
    return clip.xy / clip.w;
}

// Projects the tile's ground as the fill shader projects polygons, and carries its tile coordinates and how
// many tile units a pixel of ground is there, as the line kernel measures it, as GL JS does. The globe's pole
// caps join the edge of the tile to the pole vertices, whose tile coordinates say nothing of where they are,
// so the caps carry a scale worked out at each vertex, from where points a little across and down from it
// land, at the nearest corner of the tile for a pole vertex. The texture has one texel to four physical
// pixels across and down.
@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;
    let drawable = drawableVector[globalIndex.value];
    let projection = projectionVector[globalIndex.value];
    let raw = vec2<f32>(f32(in.position.x), f32(in.position.y));
    let pole = raw.y < -32767.5 || raw.y > 32766.5;
    let pos = select(raw, clamp(raw, vec2<f32>(0.0), vec2<f32>(8192.0)), pole);
    out.pos = pos;
    out.tile_units_per_pixel = drawable.extrude_scale * projectLineThickness(pos.y, projection);
#ifdef PROJECTION_GLOBE
    let here = projectToScreen(pos, projection);
    let across = (projectToScreen(pos + vec2<f32>(16.0, 0.0), projection) - here) / 16.0;
    let down = (projectToScreen(pos + vec2<f32>(0.0, 16.0), projection) - here) / 16.0;
    out.pole_scale = out.tile_units_per_pixel * vec2<f32>(length(vec2<f32>(across.x, down.x)), length(vec2<f32>(across.y, down.y)));
    out.pole = select(0.0, 1.0, pole);
    out.position = projectTileWithPoles(raw, raw, projection);
    out.clip = out.position;
#else
    out.clip = vec4<f32>(0.0, 0.0, 0.0, 1.0);
    out.pole_scale = vec2<f32>(0.0);
    out.pole = 0.0;
    out.position = drawable.matrix * vec4<f32>(raw, 0.0, 1.0);
#endif
    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @location(0) pos: vec2<f32>,
    @location(1) tile_units_per_pixel: f32,
    @location(2) pole_scale: vec2<f32>,
    @location(3) pole: f32,
    @location(4) clip: vec4<f32>,
};

// How many texels of this texture a pixel of ground spans here, across the screen in r and down it in g:
// the spread, along each screen axis, of a circle on the ground one pixel across.
@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
    let across = dpdx(in.pos);
    let down = dpdy(in.pos);
    // The pole caps' scale is in screen units of -1 to 1, which the screen position's step from one
    // texel to the next turns into texels.
    let screen = in.clip.xy / in.clip.w;
    let texel = vec2<f32>(abs(dpdx(screen.x)), abs(dpdy(screen.y)));
    if (in.pole > 0.0) {
        return vec4<f32>(in.pole_scale / max(texel, vec2<f32>(1e-20)), 0.0, 1.0);
    }
    let area = abs(across.x * down.y - across.y * down.x);
    let scale = in.tile_units_per_pixel / max(area, 1e-20);
    return vec4<f32>(scale * length(down), scale * length(across), 0.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
