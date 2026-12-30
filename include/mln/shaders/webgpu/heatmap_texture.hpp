#pragma once

#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/webgpu/shader_program.hpp>
#include <mln/shaders/heatmap_texture_layer_ubo.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::HeatmapTextureShader, gfx::Backend::Type::WebGPU> {
    static constexpr const char* name = "HeatmapTextureShader";
    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 2> textures;

    static constexpr auto vertex = R"(
struct VertexInput {
    @location(5) position: vec2<i32>,
};

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) tex_coord: vec2<f32>,
};

struct HeatmapTextureUBO {
    matrix: mat4x4<f32>,
    opacity: f32,
    pad1: f32,
    pad2: f32,
    pad3: f32,
};

struct GlobalPaintParamsUBO {
    pattern_atlas_texsize: vec2<f32>,
    units_to_pixels: vec2<f32>,
    world_size: vec2<f32>,
    // remaining fields unused
};

@group(0) @binding(0) var<uniform> paintParams: GlobalPaintParamsUBO;
@group(0) @binding(5) var<uniform> ubo: HeatmapTextureUBO;

@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;

    let quad_pos = vec2<f32>(f32(in.position.x), f32(in.position.y));
    let scaled = quad_pos * paintParams.world_size;

    out.position = ubo.matrix * vec4<f32>(scaled, 0.0, 1.0);
    out.tex_coord = quad_pos;

    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @location(0) tex_coord: vec2<f32>,
};

struct HeatmapTextureUBO {
    matrix: mat4x4<f32>,
    opacity: f32,
    pad1: f32,
    pad2: f32,
    pad3: f32,
};

@group(0) @binding(5) var<uniform> ubo: HeatmapTextureUBO;
@group(1) @binding(0) var texture_sampler: sampler;
@group(1) @binding(1) var heatmap_texture: texture_2d<f32>;
@group(1) @binding(2) var color_ramp_texture: texture_2d<f32>;

@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
    let t = textureSample(heatmap_texture, texture_sampler, in.tex_coord).r;
    let color = textureSample(color_ramp_texture, texture_sampler, vec2<f32>(t, 0.5));
    return color * ubo.opacity;
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::WebGPU> {
    static constexpr const char* name = "HeatmapBlurShader";
    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto vertex = R"(
struct VertexInput {
    @location(5) position: vec2<i32>,
};

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) tex_coord: vec2<f32>,
    @location(1) ndc: vec2<f32>,
};

@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;

    // A quad over the whole target, sampling the source at the same place. Texture rows run
    // from the top, so the texture coordinate's y is the reverse of the position's.
    let pos = vec2<f32>(f32(in.position.x), f32(in.position.y));
    out.position = vec4<f32>(pos * 2.0 - 1.0, 0.0, 1.0);
    out.tex_coord = vec2<f32>(pos.x, 1.0 - pos.y);
    out.ndc = pos * 2.0 - 1.0;

    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @builtin(position) position: vec4<f32>,
    @location(0) tex_coord: vec2<f32>,
    @location(1) ndc: vec2<f32>,
};

struct HeatmapBlurPropsUBO {
    step: vec2<f32>,
    sigma: f32,
    pad1: f32,
    axis: vec2<f32>,
    ratio: vec2<f32>,
    ground_to_clip: vec4<f32>,
    ground_to_clip_w: vec2<f32>,
    half_size: vec2<f32>,
    clip_to_ground_w: vec4<f32>,
    image_share: vec2<f32>,
    screen_share: vec2<f32>,
    globe_eye: vec4<f32>, // w is globe_eye_height
    globe_ray: vec4<f32>, // w is globe_transition
    globe_ray_x: vec4<f32>, // w is globe_pixel
    globe_ray_y: vec4<f32>,
};

@group(0) @binding(5) var<uniform> props: HeatmapBlurPropsUBO;
@group(1) @binding(0) var texture_sampler: sampler;
@group(1) @binding(1) var image_texture: texture_2d<f32>;

// The mean of the image over the footprint of this texel, props.ratio texels of the image on each
// side, with each texel of the image weighted by how much of it the footprint covers. Each texel is
// read at its center, where the linear filter returns it unmixed: the backend binds a texture that
// is read with textureLoad as one that cannot be filtered, which the blur needs.
fn area(frag_coord: vec2<f32>) -> f32 {
    let lo = (frag_coord - 0.5) * props.ratio;
    let hi = lo + props.ratio;
    let first = vec2<i32>(floor(lo));
    let last = vec2<i32>(ceil(hi)) - 1;
    let size = vec2<i32>(textureDimensions(image_texture, 0));

    var sum = 0.0;
    for (var y = first.y; y <= last.y; y++) {
        let wy = min(hi.y, f32(y + 1)) - max(lo.y, f32(y));
        for (var x = first.x; x <= last.x; x++) {
            let wx = min(hi.x, f32(x + 1)) - max(lo.x, f32(x));
            let texel = vec2<f32>(clamp(vec2<i32>(x, y), vec2<i32>(0), size - 1)) + 0.5;
            sum += wx * wy * textureSampleLevel(image_texture, texture_sampler, texel / vec2<f32>(size), 0.0).r;
        }
    }
    return sum / (props.ratio.x * props.ratio.y);
}

// How many screen pixels a pixel of ground spans here, across the screen in x and down it in y: the
// spread, along each screen axis, of a circle on the ground one pixel across. Off the ground, past
// the horizon, it is 0.
fn groundScale(ndc: vec2<f32>) -> vec2<f32> {
    let inverse_w = dot(props.clip_to_ground_w.xyz, vec3<f32>(ndc, 1.0));
    if (inverse_w <= 0.0) {
        return vec2<f32>(0.0, 0.0);
    }
    let across = (props.ground_to_clip.xy - ndc.x * props.ground_to_clip_w) * inverse_w * props.half_size.x;
    let down = (props.ground_to_clip.zw - ndc.y * props.ground_to_clip_w) * inverse_w * props.half_size.y;
    return vec2<f32>(length(across), length(down));
}

// The same on the globe, from the steps that the ground takes, where the line of sight meets it, from one pixel
// of the screen to the next, across and down.
fn globeScale(ndc: vec2<f32>) -> vec2<f32> {
    let eye = props.globe_eye.xyz;
    let ray = props.globe_ray.xyz + ndc.x * props.globe_ray_x.xyz + ndc.y * props.globe_ray_y.xyz;
    let b = dot(ray, eye);
    let d = b * b - dot(ray, ray) * props.globe_eye.w;
    if (b >= 0.0 || d <= 0.0) {
        return vec2<f32>(0.0, 0.0);
    }
    let slant = sqrt(d);
    let t = props.globe_eye.w / (slant - b);
    let up = eye + t * ray;
    let across = (props.globe_ray_x.xyz + ray * (dot(props.globe_ray_x.xyz, up) / slant)) * t / props.half_size.x;
    let down = (props.globe_ray_y.xyz + ray * (dot(props.globe_ray_y.xyz, up) / slant)) * t / props.half_size.y;
    return props.globe_ray_x.w * vec2<f32>(length(down), length(across)) / length(cross(across, down));
}

// Between the two projections the ground is drawn between them too, and so is its scale.
fn drawnGroundScale(ndc: vec2<f32>) -> vec2<f32> {
    let transition = props.globe_ray.w;
    var scale = vec2<f32>(0.0, 0.0);
    if (transition < 1.0) {
        scale = groundScale(ndc);
    }
    if (transition > 0.0) {
        scale = mix(scale, globeScale(ndc), transition);
    }
    return scale;
}

@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
    if (props.ratio.x > 0.0) {
        return vec4<f32>(area(in.position.xy), 1.0, 1.0, 1.0);
    }

    // Where the pixel is in the texture that is read, and on the screen. The textures have a margin
    // around the screen, so past its edges the screen position runs on past -1 and 1; there the
    // ground scale is taken to be the one at the nearest edge of the screen.
    let pos = (in.tex_coord - 0.5) * props.image_share + 0.5;
    let ndc = clamp(in.ndc * props.screen_share, vec2<f32>(-1.0), vec2<f32>(1.0));

    // A copy, as for the quads that add each blur into the density texture.
    if (props.sigma <= 0.0) {
        return vec4<f32>(textureSampleLevel(image_texture, texture_sampler, pos, 0.0).r, 1.0, 1.0, 1.0);
    }

    // The spread follows the ground: it is wider where a pixel of ground spans more of the screen.
    // Below 0.15 texels a neighbor's weight is under 1e-9, so a copy is exact, and the first tap's
    // weight can no longer round to 0 and make a pair's offset 0 / 0.
    let sigma = props.sigma * dot(drawnGroundScale(ndc), props.axis);
    if (!(sigma >= 0.15)) { // also a spread that is not a number
        return vec4<f32>(textureSampleLevel(image_texture, texture_sampler, pos, 0.0).r, 1.0, 1.0, 1.0);
    }

    // One direction of a separable Gaussian, normalized so that a flat area keeps its value. Each
    // pair of neighboring taps on a side is read as one linearly filtered sample between them.
    let reach = min(i32(ceil(3.0 * sigma)), 32);
    let k = -0.5 / (sigma * sigma);
    var sum = textureSampleLevel(image_texture, texture_sampler, pos, 0.0).r;
    var total = 1.0;
    for (var i = 1; i <= reach; i += 2) {
        let a = f32(i);
        let wa = exp(k * a * a);
        let wb = select(0.0, exp(k * (a + 1.0) * (a + 1.0)), i + 1 <= reach);
        let w = wa + wb;
        let offset = a + wb / w;
        sum += w * (textureSampleLevel(image_texture, texture_sampler, pos + offset * props.step, 0.0).r +
                    textureSampleLevel(image_texture, texture_sampler, pos - offset * props.step, 0.0).r);
        total += 2.0 * w;
    }

    return vec4<f32>(sum / total, 1.0, 1.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
