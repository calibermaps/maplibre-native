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
    static const std::array<TextureInfo, 3> textures;

    static constexpr auto prelude = heatmapTextureShaderPrelude;
    static constexpr auto vertex = R"(

layout(location = 0) in ivec2 in_position;

layout(set = LAYER_SET_INDEX, binding = idHeatmapTexturePropsUBO) uniform HeatmapTexturePropsUBO {
    mat4 matrix;
    float opacity;
    float on_ground;
    float pad1;
    float pad2;
    mat4 ground_matrix;
} props;

layout(location = 0) out vec2 frag_position;
layout(location = 1) out vec2 frag_depth_position;

void main() {

    gl_Position = props.matrix * vec4(in_position * paintParams.world_size, 0, 1);
    applySurfaceTransform();

    frag_position = in_position;
    // The terrain's depth is drawn as the screen is, turned with the surface
    frag_depth_position = surface_transformed(vec4(frag_position.x * 2.0 - 1.0, 1.0 - frag_position.y * 2.0, 0.0, 1.0)).xy * 0.5 + 0.5;
}
)";

    static constexpr auto fragment = R"(

layout(location = 0) in vec2 frag_position;
layout(location = 1) in vec2 frag_depth_position;
layout(location = 0) out vec4 out_color;

layout(set = LAYER_SET_INDEX, binding = idHeatmapTexturePropsUBO) uniform HeatmapTexturePropsUBO {
    mat4 matrix;
    float opacity;
    float on_ground;
    float pad1;
    float pad2;
    mat4 ground_matrix;
} props;

layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 0) uniform sampler2D image_sampler;
layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 1) uniform sampler2D color_ramp_sampler;
// The binding must equal idHeatmapDepthTexture (= 3)
layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 3) uniform sampler2D depth_sampler;

// Where the ground seen at a place on the screen lies in the heatmap's flat view, or below 0 where there is none.
vec2 flat_position() {
    // The digits of unpack_depth, from the far plane back, which keeps their precision far away.
    const vec4 digits = floor(texture(depth_sampler, frag_depth_position) * 255.0 + 0.5);
    const vec4 weights = vec4(1.0 / 256.0, 1.0 / 65536.0, 1.0 / 16777216.0, 1.0 / 4294967296.0);
    const float from_far = 2.0 * dot(vec4(256.0, 0.0, 0.0, 0.0) - digits, weights);
    const vec4 seen = props.ground_matrix * vec4(frag_position.x * 2.0 - 1.0, 1.0 - frag_position.y * 2.0, 1.0, from_far);
    if (digits.xyz == vec3(255.0) || seen.w <= 0.0) {
        return vec2(-1.0);
    }
    return max(vec2(seen.x, -seen.y) / seen.w * 0.5 + 0.5, vec2(0.0));
}

void main() {

#if defined(OVERDRAW_INSPECTOR)
    out_color = vec4(1.0);
    return;
#endif

    const vec2 pos = props.on_ground == 0.0 ? frag_position : flat_position();
    const float t = pos.x < 0.0 ? 0.0 : textureLod(image_sampler, pos, 0.0).r;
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
layout(location = 1) out vec2 frag_ndc;

void main() {
    // A quad over the whole target, sampling the source at the same place. The position is
    // flipped as in the other shaders, and texture rows run from the top, so the texture
    // coordinate's y is the reverse of the position's.
    const vec2 pos = vec2(in_position);
    gl_Position = vec4(pos * 2.0 - 1.0, 0, 1);
    gl_Position.y *= -1.0;

    frag_position = vec2(pos.x, 1.0 - pos.y);
    // Where the point is before the flip, as the map's matrix places it.
    frag_ndc = pos * 2.0 - 1.0;
}
)";

    static constexpr auto fragment = R"(

layout(location = 0) in vec2 frag_position;
layout(location = 1) in vec2 frag_ndc;
layout(location = 0) out vec4 out_color;

layout(set = LAYER_SET_INDEX, binding = idHeatmapBlurPropsUBO) uniform HeatmapBlurPropsUBO {
    vec2 step;
    float sigma;
    float pad1;
    vec2 axis;
    vec2 ratio;
    vec4 ground_to_clip;
    vec2 ground_to_clip_w;
    vec2 half_size;
    vec4 clip_to_ground_w;
    vec2 image_share;
    vec2 screen_share;
} props;

layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 0) uniform sampler2D image_sampler;

// The mean of the image over the footprint of this texel, props.ratio texels of the image on each
// side, with each texel of the image weighted by how much of it the footprint covers.
float area() {
    const vec2 lo = (gl_FragCoord.xy - 0.5) * props.ratio;
    const vec2 hi = lo + props.ratio;
    const ivec2 first = ivec2(floor(lo));
    const ivec2 last = ivec2(ceil(hi)) - 1;
    const ivec2 size = textureSize(image_sampler, 0);

    float sum = 0.0;
    for (int y = first.y; y <= last.y; y++) {
        const float wy = min(hi.y, float(y + 1)) - max(lo.y, float(y));
        for (int x = first.x; x <= last.x; x++) {
            const float wx = min(hi.x, float(x + 1)) - max(lo.x, float(x));
            sum += wx * wy * texelFetch(image_sampler, clamp(ivec2(x, y), ivec2(0), size - 1), 0).r;
        }
    }
    return sum / (props.ratio.x * props.ratio.y);
}

// How many screen pixels a pixel of ground spans here, across the screen in x and down it in y: the
// spread, along each screen axis, of a circle on the ground one pixel across. Off the ground, past
// the horizon, it is 0.
vec2 groundScale(const vec2 ndc) {
    const float inverse_w = dot(props.clip_to_ground_w.xyz, vec3(ndc, 1.0));
    if (inverse_w <= 0.0) {
        return vec2(0.0);
    }
    const vec2 across = (props.ground_to_clip.xy - ndc.x * props.ground_to_clip_w) * inverse_w * props.half_size.x;
    const vec2 down = (props.ground_to_clip.zw - ndc.y * props.ground_to_clip_w) * inverse_w * props.half_size.y;
    return vec2(length(across), length(down));
}

void main() {
    if (props.ratio.x > 0.0) {
        out_color = vec4(area(), 1.0, 1.0, 1.0);
        return;
    }

    // Where the pixel is in the texture that is read, and on the screen. The textures have a margin
    // around the screen, so past its edges the screen position runs on past -1 and 1; there the
    // ground scale is taken to be the one at the nearest edge of the screen.
    const vec2 pos = (frag_position - 0.5) * props.image_share + 0.5;
    const vec2 ndc = clamp(frag_ndc * props.screen_share, -1.0, 1.0);

    // A copy, as for the quads that add each blur into the density texture.
    if (props.sigma <= 0.0) {
        out_color = vec4(texture(image_sampler, pos).r, 1.0, 1.0, 1.0);
        return;
    }

    // The spread follows the ground: it is wider where a pixel of ground spans more of the screen.
    // Below 0.15 texels a neighbor's weight is under 1e-9, so a copy is exact, and the first tap's
    // weight can no longer round to 0 and make a pair's offset 0 / 0.
    const float sigma = props.sigma * dot(groundScale(ndc), props.axis);
    if (!(sigma >= 0.15)) { // also a spread that is not a number
        out_color = vec4(texture(image_sampler, pos).r, 1.0, 1.0, 1.0);
        return;
    }

    // One direction of a separable Gaussian, normalized so that a flat area keeps its value. Each
    // pair of neighboring taps on a side is read as one linearly filtered sample between them.
    const int reach = min(int(ceil(3.0 * sigma)), 32);
    const float k = -0.5 / (sigma * sigma);
    float sum = texture(image_sampler, pos).r;
    float total = 1.0;
    for (int i = 1; i <= reach; i += 2) {
        const float a = float(i);
        const float wa = exp(k * a * a);
        const float wb = i + 1 <= reach ? exp(k * (a + 1.0) * (a + 1.0)) : 0.0;
        const float w = wa + wb;
        const float offset = a + wb / w;
        sum += w * (texture(image_sampler, pos + offset * props.step).r +
                    texture(image_sampler, pos - offset * props.step).r);
        total += 2.0 * w;
    }

    out_color = vec4(sum / total, 1.0, 1.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
