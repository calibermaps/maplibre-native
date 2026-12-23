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
    static const std::array<TextureInfo, 0> textures;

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
    float globe_extrude_scale;
};

layout(std140, set = LAYER_SET_INDEX, binding = idHeatmapDrawableUBO) readonly buffer HeatmapDrawableUBOVector {
    HeatmapDrawableUBO drawable_ubo[];
} drawableVector;

layout(std140, set = LAYER_SET_INDEX, binding = idProjectionUBO) readonly buffer ProjectionUBOVector {
    ProjectionUBO projection_ubo[];
} projectionVector;

layout(set = LAYER_SET_INDEX, binding = idHeatmapEvaluatedPropsUBO) uniform HeatmapEvaluatedPropsUBO {
    float weight;
    float radius;
    float intensity;
    float pad1;
} props;

layout(location = 0) out float frag_weight;
layout(location = 1) out lowp vec2 frag_extrude;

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
#ifdef PROJECTION_GLOBE
    const vec2 circle_center = floor(in_position * 0.5);
    const vec3 center_vector = projectToSphere(circle_center, vec2(0.0, 0.0), projectionVector.projection_ubo[constant.ubo_index]);
    const vec3 corner_vector = globeRotateVector(center_vector, extrude * radius * drawable.globe_extrude_scale);
    gl_Position = interpolateProjection(circle_center + scaled_extrude, corner_vector, 0.0, projectionVector.projection_ubo[constant.ubo_index]);
#else
    gl_Position = drawable.matrix * vec4(floor(in_position * 0.5) + scaled_extrude, 0, 1);
#endif
    gl_Position.y *= -1.0;

    frag_weight = weight;
    frag_extrude = extrude;
}
)";

    static constexpr auto fragment = R"(

// Gaussian kernel coefficient: 1 / sqrt(2 * PI)
#define GAUSS_COEF 0.3989422804014327

layout(location = 0) in float frag_weight;
layout(location = 1) in lowp vec2 frag_extrude;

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
    const float val = frag_weight * props.intensity * GAUSS_COEF * exp(d);

    out_color = vec4(val, 1.0, 1.0, 1.0);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapLineShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapLineShader";

    static const std::array<AttributeInfo, 4> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 0> textures;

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
    float pad1;
};

layout(std140, set = LAYER_SET_INDEX, binding = idHeatmapDrawableUBO) readonly buffer HeatmapDrawableUBOVector {
    HeatmapDrawableUBO drawable_ubo[];
} drawableVector;

layout(std140, set = LAYER_SET_INDEX, binding = idProjectionUBO) readonly buffer ProjectionUBOVector {
    ProjectionUBO projection_ubo[];
} projectionVector;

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
    // On the globe a tile unit spans less ground towards the poles, so sigma follows the segment's latitude, as in GL JS.
    const float sigma = abs(radius) / 3.0 * drawable.extrude_scale * projectLineThickness((start.y + end.y) * 0.5, projectionVector.projection_ubo[constant.ubo_index]);
    const float reach = sqrt(max(-2.0 * log(ZERO / max(weight * props.intensity, ZERO)), 0.0));
    const float len = length(end - start);
    const vec2 dir = (end - start) / len;
    const vec2 normal = vec2(-dir.y, dir.x);

    const float along = corner.x * len + (corner.x * 2.0 - 1.0) * reach * sigma;
    const float across = corner.y * reach * sigma;
    const vec2 pos = start + dir * along + normal * across;

#ifdef PROJECTION_GLOBE
    // On the globe the quad is projected onto the sphere, as in GL JS.
    gl_Position = projectTileWithElevation(pos, 0.0, projectionVector.projection_ubo[constant.ubo_index]);
#else
    gl_Position = drawable.matrix * vec4(pos, 0, 1);
#endif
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

    out_color = vec4(val, 1.0, 1.0, 1.0);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapFillShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapFillShader";

    static const std::array<AttributeInfo, 3> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 0> textures;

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
    float pad1;
};

layout(std140, set = LAYER_SET_INDEX, binding = idHeatmapDrawableUBO) readonly buffer HeatmapDrawableUBOVector {
    HeatmapDrawableUBO drawable_ubo[];
} drawableVector;

layout(std140, set = LAYER_SET_INDEX, binding = idProjectionUBO) readonly buffer ProjectionUBOVector {
    ProjectionUBO projection_ubo[];
} projectionVector;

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

#ifdef PROJECTION_GLOBE
    // On the globe each vertex is projected onto the sphere, as in GL JS.
    gl_Position = projectTile(in_position, in_position, projectionVector.projection_ubo[constant.ubo_index]);
#else
    gl_Position = drawable.matrix * vec4(in_position, 0, 1);
    // Pole vertices, which the globe places at the poles, are dropped on a flat map, as GL JS drops them.
    if (in_position.y < -32767.5 || in_position.y > 32766.5) {
        gl_Position.z = -10000000.0;
    }
#endif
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
    out_color = vec4(frag_weight * props.intensity * frag_share, 1.0, 1.0, 1.0);
}
)";
};

template <>
struct ShaderSource<BuiltIn::HeatmapScaleShader, gfx::Backend::Type::Vulkan> {
    static constexpr const char* name = "HeatmapScaleShader";

    static const std::array<AttributeInfo, 1> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 0> textures;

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
    float globe_extrude_scale;
};

layout(std140, set = LAYER_SET_INDEX, binding = idHeatmapDrawableUBO) readonly buffer HeatmapDrawableUBOVector {
    HeatmapDrawableUBO drawable_ubo[];
} drawableVector;

layout(std140, set = LAYER_SET_INDEX, binding = idProjectionUBO) readonly buffer ProjectionUBOVector {
    ProjectionUBO projection_ubo[];
} projectionVector;

layout(location = 0) out vec2 frag_pos;
layout(location = 1) out float frag_tile_units_per_pixel;
layout(location = 2) out vec2 frag_pole_scale;
layout(location = 3) out float frag_pole;
layout(location = 4) out vec4 frag_clip;

#ifdef PROJECTION_GLOBE
// Where `pos` lands on the screen, from -1 to 1 across and down.
vec2 projectToScreen(vec2 pos, ProjectionUBO projection) {
    const vec4 clip = projectTile(pos, pos, projection);
    return clip.xy / clip.w;
}
#endif

// Projects the tile's ground as the fill shader projects polygons, and carries its tile coordinates and how
// many tile units a pixel of ground is there, as the line kernel measures it, as GL JS does. The globe's pole
// caps join the edge of the tile to the pole vertices, whose tile coordinates say nothing of where they are,
// so the caps carry a scale worked out at each vertex, from where points a little across and down from it
// land, at the nearest corner of the tile for a pole vertex. The texture has one texel to four physical
// pixels across and down.
void main() {
    const HeatmapDrawableUBO drawable = drawableVector.drawable_ubo[constant.ubo_index];
    const ProjectionUBO projection = projectionVector.projection_ubo[constant.ubo_index];
    const vec2 raw = vec2(in_position);
    const bool pole = raw.y < -32767.5 || raw.y > 32766.5;
    const vec2 pos = pole ? clamp(raw, 0.0, 8192.0) : raw;
    frag_pos = pos;
    frag_tile_units_per_pixel = drawable.extrude_scale * projectLineThickness(pos.y, projection);

#ifdef PROJECTION_GLOBE
    const vec2 here = projectToScreen(pos, projection);
    const vec2 across = (projectToScreen(pos + vec2(16.0, 0.0), projection) - here) / 16.0;
    const vec2 down = (projectToScreen(pos + vec2(0.0, 16.0), projection) - here) / 16.0;
    frag_pole_scale = frag_tile_units_per_pixel * vec2(length(vec2(across.x, down.x)), length(vec2(across.y, down.y)));
    frag_pole = pole ? 1.0 : 0.0;
    gl_Position = projectTile(raw, raw, projection);
    frag_clip = gl_Position;
#else
    frag_clip = vec4(0.0, 0.0, 0.0, 1.0);
    frag_pole_scale = vec2(0.0);
    frag_pole = 0.0;
    gl_Position = drawable.matrix * vec4(raw, 0, 1);
#endif
    gl_Position.y *= -1.0;
}
)";

    static constexpr auto fragment = R"(

layout(location = 0) in vec2 frag_pos;
layout(location = 1) in float frag_tile_units_per_pixel;
layout(location = 2) in vec2 frag_pole_scale;
layout(location = 3) in float frag_pole;
layout(location = 4) in vec4 frag_clip;

layout(location = 0) out vec4 out_color;

// How many texels of this texture a pixel of ground spans here, across the screen in r and down it in g:
// the spread, along each screen axis, of a circle on the ground one pixel across.
void main() {
    const vec2 across = dFdx(frag_pos);
    const vec2 down = dFdy(frag_pos);
    // The pole caps' scale is in screen units of -1 to 1, which the screen position's step from one
    // texel to the next turns into texels.
    const vec2 screen = frag_clip.xy / frag_clip.w;
    const vec2 texel = vec2(abs(dFdx(screen.x)), abs(dFdy(screen.y)));
    if (frag_pole > 0.0) {
        out_color = vec4(frag_pole_scale / max(texel, vec2(1e-20)), 0.0, 1.0);
        return;
    }
    const float area = abs(across.x * down.y - across.y * down.x);
    const float scale = frag_tile_units_per_pixel / max(area, 1e-20);
    out_color = vec4(scale * length(down), scale * length(across), 0.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
