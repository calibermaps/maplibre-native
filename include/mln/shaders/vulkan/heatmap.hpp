#pragma once

#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/vulkan/shader_program.hpp>

namespace mln {
namespace shaders {

constexpr auto heatmapShaderPrelude = R"(

#define idHeatmapDrawableUBO        idDrawableReservedVertexOnlyUBO
#define idHeatmapEvaluatedPropsUBO  layerUBOStartId
#define idHeatmapFillPropsUBO       (layerUBOStartId + 1)

)";

template <>
struct ShaderSource<BuiltIn::HeatmapShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapShader";

    static const std::array<AttributeInfo, 3> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 2> textures;

    static constexpr auto prelude = heatmapShaderPrelude;
    static constexpr auto vertex = R"(

// Effective "0" in the kernel density texture to adjust the kernel size to;
// this empirically chosen number minimizes artifacts on overlapping kernels
// for typical heatmap cases (assuming clustered source)
const float ZERO = 1.0 / 255.0 / 16.0;

// Gaussian kernel coefficient: 1 / sqrt(2 * PI)
#define GAUSS_COEF 0.3989422804014327

layout(location = 0) in ivec2 in_position;

#if !defined(HAS_UNIFORM_u_weight)
layout(location = 1) in vec2 in_weight;
#endif

#if !defined(HAS_UNIFORM_u_radius)
layout(location = 2) in vec2 in_radius;
#endif

layout(push_constant) uniform Constants {
    int ubo_index;
} constant;

struct HeatmapDrawableUBO {
    mat4 matrix;
    float extrude_scale;
    // Interpolations
    float weight_t;
    float radius_t;
    float depth_enabled;
    // 3D terrain elevation
    vec4 dem_coords;
    vec4 dem_unpack;
    float dem_dim;
    float dem_exaggeration;
    float dem_enabled;
    float units_to_pixels_y;
};

layout(std140, set = LAYER_SET_INDEX, binding = idHeatmapDrawableUBO) readonly buffer HeatmapDrawableUBOVector {
    HeatmapDrawableUBO drawable_ubo[];
} drawableVector;

// The Vulkan drawable binds textures by their texture-id enum value, so the
// bindings must equal idHeatmapDEMTexture (= 2) and idHeatmapDepthTexture (= 3)
layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 2) uniform sampler2D dem_sampler;
layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 3) uniform sampler2D depth_sampler;

layout(set = LAYER_SET_INDEX, binding = idHeatmapEvaluatedPropsUBO) uniform HeatmapEvaluatedPropsUBO {
    float weight;
    float radius;
    float intensity;
    float pad1;
} props;

layout(location = 0) out float frag_weight;
layout(location = 1) out lowp vec2 frag_extrude;
layout(location = 2) out lowp float frag_visibility;

void main() {
    const HeatmapDrawableUBO drawable = drawableVector.drawable_ubo[constant.ubo_index];

#if defined(HAS_UNIFORM_u_weight)
    const float weight = props.weight;
#else
    const float weight = unpack_mix_float(in_weight, drawable.weight_t);
#endif

#if defined(HAS_UNIFORM_u_radius)
    const float radius = props.radius;
#else
    const float radius = unpack_mix_float(in_radius, drawable.radius_t);
#endif

    // unencode the extrusion vector that we snuck into the a_pos vector
    const vec2 unscaled_extrude = mod(in_position, 2.0) * 2.0 - 1.0;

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
    const vec2 extrude = S * unscaled_extrude;

    // Scale by radius and the zoom-based scale factor to produce actual
    // mesh position
    const vec2 scaled_extrude = extrude * radius * drawable.extrude_scale;

    // multiply a_pos by 0.5, since we had it * 2 in order to sneak
    // in extrusion data
    const vec2 center = floor(in_position * 0.5);

    // With 3D terrain on, lift the kernel to the terrain height at its centre
    const float ele = get_elevation(center, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);

    gl_Position = drawable.matrix * vec4(center + scaled_extrude, ele, 1);
    gl_Position.y *= -1.0;

    // A kernel whose centre is behind terrain adds nothing to the density texture. The depth pass
    // rendered to the screen through the surface transform, so look it up in that clip space.
    frag_visibility = calculate_visibility(surface_transformed(drawable.matrix * vec4(center, ele, 1)), depth_sampler, drawable.depth_enabled, drawable.units_to_pixels_y);

    frag_weight = weight;
    frag_extrude = extrude;
}
)";

    static constexpr auto fragment = R"(

// Gaussian kernel coefficient: 1 / sqrt(2 * PI)
#define GAUSS_COEF 0.3989422804014327

layout(location = 0) in float frag_weight;
layout(location = 1) in lowp vec2 frag_extrude;
layout(location = 2) in lowp float frag_visibility;

layout(location = 0) out vec4 out_color;

layout(set = LAYER_SET_INDEX, binding = idHeatmapEvaluatedPropsUBO) uniform HeatmapEvaluatedPropsUBO {
    float weight;
    float radius;
    float intensity;
    float pad1;
} props;

void main() {

#if defined(OVERDRAW_INSPECTOR)
    out_color = vec4(1.0);
    return;
#endif

    // Kernel density estimation with a Gaussian kernel of size 5x5
    const float d = -0.5 * 3.0 * 3.0 * dot(frag_extrude, frag_extrude);
    const float val = frag_weight * props.intensity * GAUSS_COEF * exp(d) * frag_visibility;

    out_color = vec4(val, 0.0, 0.0, 1.0);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapLineShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapLineShader";

    static const std::array<AttributeInfo, 4> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto prelude = heatmapShaderPrelude;
    static constexpr auto vertex = R"(

// Effective "0" in the kernel density texture, as in the point shader: the quad reaches as far
// from the segment as the kernel stays above it.
const float ZERO = 1.0 / 255.0 / 16.0;

layout(location = 0) in ivec4 in_segment;
layout(location = 1) in ivec2 in_corner;

#if !defined(HAS_UNIFORM_u_weight)
layout(location = 2) in vec2 in_weight;
#endif

#if !defined(HAS_UNIFORM_u_radius)
layout(location = 3) in vec2 in_radius;
#endif

layout(push_constant) uniform Constants {
    int ubo_index;
} constant;

struct HeatmapDrawableUBO {
    mat4 matrix;
    float extrude_scale;
    // Interpolations
    float weight_t;
    float radius_t;
    float depth_enabled;
    // 3D terrain elevation
    vec4 dem_coords;
    vec4 dem_unpack;
    float dem_dim;
    float dem_exaggeration;
    float dem_enabled;
    float units_to_pixels_y;
};

layout(std140, set = LAYER_SET_INDEX, binding = idHeatmapDrawableUBO) readonly buffer HeatmapDrawableUBOVector {
    HeatmapDrawableUBO drawable_ubo[];
} drawableVector;

// The Vulkan drawable binds textures by their texture-id enum value, so the binding must equal
// idHeatmapDEMTexture (= 2)
layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 2) uniform sampler2D dem_sampler;

layout(set = LAYER_SET_INDEX, binding = idHeatmapEvaluatedPropsUBO) uniform HeatmapEvaluatedPropsUBO {
    float weight;
    float radius;
    float intensity;
    float pad1;
} props;

layout(location = 0) out float frag_weight;
layout(location = 1) out vec2 frag_coord;
layout(location = 2) out float frag_length;

void main() {
    const HeatmapDrawableUBO drawable = drawableVector.drawable_ubo[constant.ubo_index];

#if defined(HAS_UNIFORM_u_weight)
    const float weight = props.weight;
#else
    const float weight = unpack_mix_float(in_weight, drawable.weight_t);
#endif

#if defined(HAS_UNIFORM_u_radius)
    const float radius = props.radius;
#else
    const float radius = unpack_mix_float(in_radius, drawable.radius_t);
#endif

    // Every corner of the quad carries both ends of its segment. in_corner.x is 0 at the start
    // and 1 at the end, in_corner.y is -1 on one side of the segment and 1 on the other.
    const vec2 start = vec2(in_segment.xy);
    const vec2 end = vec2(in_segment.zw);
    const vec2 corner = vec2(in_corner);

    // The kernel is a Gaussian with sigma = radius / 3, in tile units, as for a point, which takes a
    // negative radius as its size too.
    const float sigma = abs(radius) / 3.0 * drawable.extrude_scale;
    const float reach = sqrt(max(-2.0 * log(ZERO / max(weight * props.intensity, ZERO)), 0.0));
    const float len = length(end - start);
    const vec2 dir = (end - start) / len;
    const vec2 normal = vec2(-dir.y, dir.x);

    const float along = corner.x * len + (corner.x * 2.0 - 1.0) * reach * sigma;
    const float across = corner.y * reach * sigma;
    const vec2 pos = start + dir * along + normal * across;

    // With 3D terrain on, each end of the segment sits at its own elevation, and the quad follows the
    // slope between them on past the ends, so that the segments of a line meet, as in GL JS.
    const float start_elevation = get_elevation(start, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    const float end_elevation = get_elevation(end, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    const float elevation = start_elevation + (end_elevation - start_elevation) * along / len;

    gl_Position = drawable.matrix * vec4(pos, elevation, 1);
    gl_Position.y *= -1.0;

    frag_weight = weight;
    // Distances from the segment's start, in units of sigma.
    frag_coord = vec2(along, across) / sigma;
    frag_length = len / sigma;
}
)";

    static constexpr auto fragment = R"(

#define INV_SQRT2 0.7071067811865476

layout(location = 0) in float frag_weight;
layout(location = 1) in vec2 frag_coord;
layout(location = 2) in float frag_length;

layout(location = 0) out vec4 out_color;

layout(set = LAYER_SET_INDEX, binding = idHeatmapEvaluatedPropsUBO) uniform HeatmapEvaluatedPropsUBO {
    float weight;
    float radius;
    float intensity;
    float pad1;
} props;

// Abramowitz and Stegun 7.1.26, accurate to 1.5e-7.
float erf_approx(float x) {
    const float a = abs(x);
    const float t = 1.0 / (1.0 + 0.3275911 * a);
    const float p = ((((1.061405429 * t - 1.453152027) * t + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t;
    const float y = 1.0 - p * exp(-a * a);
    return sign(x) * y;
}

void main() {

#if defined(OVERDRAW_INSPECTOR)
    out_color = vec4(1.0);
    return;
#endif

    // The point kernel integrated along the segment, with distances in units of sigma: a Gaussian
    // across the line, times the share of the kernel that falls between the segment's two ends.
    // A long line reaches weight * intensity.
    const float across = exp(-0.5 * frag_coord.y * frag_coord.y);
    const float along = 0.5 * (erf_approx((frag_length - frag_coord.x) * INV_SQRT2) +
                               erf_approx(frag_coord.x * INV_SQRT2));
    const float val = frag_weight * props.intensity * across * along;

    out_color = vec4(val, 0.0, 0.0, 1.0);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapFillShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapFillShader";

    static const std::array<AttributeInfo, 3> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto prelude = heatmapShaderPrelude;
    static constexpr auto vertex = R"(

layout(location = 0) in ivec2 in_position;

#if !defined(HAS_UNIFORM_u_weight)
layout(location = 1) in vec2 in_weight;
#endif

#if !defined(HAS_UNIFORM_u_radius)
layout(location = 2) in vec2 in_radius;
#endif

layout(push_constant) uniform Constants {
    int ubo_index;
} constant;

struct HeatmapDrawableUBO {
    mat4 matrix;
    float extrude_scale;
    // Interpolations
    float weight_t;
    float radius_t;
    float depth_enabled;
    // 3D terrain elevation
    vec4 dem_coords;
    vec4 dem_unpack;
    float dem_dim;
    float dem_exaggeration;
    float dem_enabled;
    float units_to_pixels_y;
};

layout(std140, set = LAYER_SET_INDEX, binding = idHeatmapDrawableUBO) readonly buffer HeatmapDrawableUBOVector {
    HeatmapDrawableUBO drawable_ubo[];
} drawableVector;

// The Vulkan drawable binds textures by their texture-id enum value, so the binding must equal
// idHeatmapDEMTexture (= 2)
layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 2) uniform sampler2D dem_sampler;

layout(set = LAYER_SET_INDEX, binding = idHeatmapEvaluatedPropsUBO) uniform HeatmapEvaluatedPropsUBO {
    float weight;
    float radius;
    float intensity;
    float pad1;
} props;

layout(set = LAYER_SET_INDEX, binding = idHeatmapFillPropsUBO) uniform HeatmapFillPropsUBO {
    float level;
    float levels_per_doubling;
    vec2 radius_range;
    vec2 screen_share;
    float pad1;
    float pad2;
} fill;

layout(location = 0) out float frag_weight;
// The share of this polygon's weight that the blur at fill.level carries: all of it at the polygon's
// own level, falling linearly to none one level away, so that the shares of the two levels around
// its radius add up to the whole.
layout(location = 1) out float frag_share;

void main() {
    const HeatmapDrawableUBO drawable = drawableVector.drawable_ubo[constant.ubo_index];

#if defined(HAS_UNIFORM_u_weight)
    const float weight = props.weight;
#else
    const float weight = unpack_mix_float(in_weight, drawable.weight_t);
#endif

#if defined(HAS_UNIFORM_u_radius)
    const float radius = props.radius;
#else
    const float radius = unpack_mix_float(in_radius, drawable.radius_t);
#endif

    const float level = fill.levels_per_doubling * log2(clamp(radius, fill.radius_range.x, fill.radius_range.y));
    frag_share = max(1.0 - abs(level - fill.level), 0.0);
    frag_weight = weight;
    if (frag_share == 0.0) {
        // Outside the clip volume, which drops the triangles before any fragment is shaded.
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // With 3D terrain on, each vertex sits at the terrain's elevation, as in GL JS.
    const float elevation = get_elevation(in_position, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    gl_Position = drawable.matrix * vec4(in_position, elevation, 1);
    // Shrinks the screen to the middle of the texture, which leaves the margin around it to what
    // lies just past the screen's edges.
    gl_Position.xy *= fill.screen_share;
    gl_Position.y *= -1.0;
}
)";

    static constexpr auto fragment = R"(

layout(location = 0) in float frag_weight;
layout(location = 1) in float frag_share;

layout(location = 0) out vec4 out_color;

layout(set = LAYER_SET_INDEX, binding = idHeatmapEvaluatedPropsUBO) uniform HeatmapEvaluatedPropsUBO {
    float weight;
    float radius;
    float intensity;
    float pad1;
} props;

void main() {

#if defined(OVERDRAW_INSPECTOR)
    out_color = vec4(1.0);
    return;
#endif

    // Polygon coverage, which the blur passes then spread by the kernel.
    // Red adds up the score. For an app that draws a score divided by the weights that have data (app patch,
    // not in GL JS), a negative heatmap-weight, down to -1, adds to that divisor in green instead, and one
    // below -1 marks ground to leave clear, in blue.
    const float divisor = frag_weight >= -1.0 ? max(-frag_weight, 0.0) : 0.0;
    const float clear = frag_weight < -1.0 ? 1.0 : 0.0;
    out_color = vec4(vec3(max(frag_weight, 0.0) * props.intensity, divisor, clear) * frag_share, 1.0);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapScaleShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapScaleShader";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 1> textures;

    static constexpr auto prelude = heatmapShaderPrelude;
    static constexpr auto vertex = R"(

layout(location = 0) in ivec2 in_position;

layout(push_constant) uniform Constants {
    int ubo_index;
} constant;

struct HeatmapDrawableUBO {
    mat4 matrix;
    float extrude_scale;
    // Interpolations
    float weight_t;
    float radius_t;
    float depth_enabled;
    // 3D terrain elevation
    vec4 dem_coords;
    vec4 dem_unpack;
    float dem_dim;
    float dem_exaggeration;
    float dem_enabled;
    float units_to_pixels_y;
};

layout(std140, set = LAYER_SET_INDEX, binding = idHeatmapDrawableUBO) readonly buffer HeatmapDrawableUBOVector {
    HeatmapDrawableUBO drawable_ubo[];
} drawableVector;

// The Vulkan drawable binds textures by their texture-id enum value, so the binding must equal
// idHeatmapDEMTexture (= 2)
layout(set = DRAWABLE_IMAGE_SET_INDEX, binding = 2) uniform sampler2D dem_sampler;

layout(location = 0) out vec2 frag_pos;
layout(location = 1) out float frag_tile_units_per_pixel;

// Projects the tile's ground as the fill shader projects polygons, onto 3D terrain where it is on, and
// carries its tile coordinates and how many tile units a pixel of ground is, as GL JS does. The quads
// past the north and south edges of the world have no terrain.
void main() {
    const HeatmapDrawableUBO drawable = drawableVector.drawable_ubo[constant.ubo_index];
    const vec2 pos = vec2(in_position);
    const float elevation = pos.y < 0.0 || pos.y > 8192.0 ? 0.0 : get_elevation(in_position, dem_sampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled);
    gl_Position = drawable.matrix * vec4(pos, elevation, 1);
    gl_Position.y *= -1.0;
    frag_pos = pos;
    frag_tile_units_per_pixel = drawable.extrude_scale;
}
)";

    static constexpr auto fragment = R"(

layout(location = 0) in vec2 frag_pos;
layout(location = 1) in float frag_tile_units_per_pixel;

layout(location = 0) out vec4 out_color;

// How many texels of this texture a pixel of ground spans here, across the screen in r and down it in
// g: the spread, along each screen axis, of a circle on the ground one pixel across.
void main() {
    const vec2 across = dFdx(frag_pos);
    const vec2 down = dFdy(frag_pos);
    const float area = abs(across.x * down.y - across.y * down.x);
    const float scale = frag_tile_units_per_pixel / max(area, 1e-20);
    out_color = vec4(scale * length(down), scale * length(across), 0.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
