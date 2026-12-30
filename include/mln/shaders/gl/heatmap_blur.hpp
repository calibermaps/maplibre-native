// Generated code, do not modify this file!
#pragma once
#include <mln/shaders/shader_source.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::OpenGL> {
    static constexpr const char* name = "HeatmapBlurShader";
    static constexpr const char* vertex = R"(layout (location = 0) in vec2 a_pos;
out highp vec2 v_pos;
out highp vec2 v_ndc;

void main() {
    // A quad over the whole target, sampling the source at the same place.
    gl_Position = vec4(a_pos * 2.0 - 1.0, 0, 1);
    v_pos = a_pos;
    v_ndc = a_pos * 2.0 - 1.0;
}
)";
    static constexpr const char* fragment = R"(in highp vec2 v_pos;
in highp vec2 v_ndc;
uniform highp sampler2D u_image;

layout (std140) uniform HeatmapBlurPropsUBO {
    highp vec2 u_step;
    highp float u_sigma;
    lowp float props_pad1;
    highp vec2 u_axis;
    highp vec2 u_ratio;
    highp vec4 u_ground_to_clip;
    highp vec2 u_ground_to_clip_w;
    highp vec2 u_half_size;
    highp vec4 u_clip_to_ground_w;
    highp vec2 u_image_share;
    highp vec2 u_screen_share;
    highp vec4 u_globe_eye; // w is globe_eye_height
    highp vec4 u_globe_ray; // w is globe_transition
    highp vec4 u_globe_ray_x; // w is globe_pixel
    highp vec4 u_globe_ray_y;
};

// The mean of u_image over the footprint of this texel, u_ratio texels of u_image on each side,
// with each texel of u_image weighted by how much of it the footprint covers.
highp float area() {
    highp vec2 lo = (gl_FragCoord.xy - 0.5) * u_ratio;
    highp vec2 hi = lo + u_ratio;
    highp ivec2 first = ivec2(floor(lo));
    highp ivec2 last = ivec2(ceil(hi)) - 1;
    highp ivec2 size = textureSize(u_image, 0);

    highp float sum = 0.0;
    for (highp int y = first.y; y <= last.y; y++) {
        highp float wy = min(hi.y, float(y + 1)) - max(lo.y, float(y));
        for (highp int x = first.x; x <= last.x; x++) {
            highp float wx = min(hi.x, float(x + 1)) - max(lo.x, float(x));
            sum += wx * wy * texelFetch(u_image, clamp(ivec2(x, y), ivec2(0), size - 1), 0).r;
        }
    }
    return sum / (u_ratio.x * u_ratio.y);
}

// How many screen pixels a pixel of ground spans here, across the screen in x and down it in y: the
// spread, along each screen axis, of a circle on the ground one pixel across. Off the ground, past
// the horizon, it is 0.
highp vec2 groundScale(highp vec2 ndc) {
    highp float inverse_w = dot(u_clip_to_ground_w.xyz, vec3(ndc, 1.0));
    if (inverse_w <= 0.0) {
        return vec2(0.0);
    }
    highp vec2 across = (u_ground_to_clip.xy - ndc.x * u_ground_to_clip_w) * inverse_w * u_half_size.x;
    highp vec2 down = (u_ground_to_clip.zw - ndc.y * u_ground_to_clip_w) * inverse_w * u_half_size.y;
    return vec2(length(across), length(down));
}

// The same on the globe, from the steps that the ground takes, where the line of sight meets it, from one pixel
// of the screen to the next, across and down.
highp vec2 globeScale(highp vec2 ndc) {
    highp vec3 eye = u_globe_eye.xyz;
    highp vec3 ray = u_globe_ray.xyz + ndc.x * u_globe_ray_x.xyz + ndc.y * u_globe_ray_y.xyz;
    highp float b = dot(ray, eye);
    highp float d = b * b - dot(ray, ray) * u_globe_eye.w;
    if (b >= 0.0 || d <= 0.0) {
        return vec2(0.0);
    }
    highp float slant = sqrt(d);
    highp float t = u_globe_eye.w / (slant - b);
    highp vec3 up = eye + t * ray;
    highp vec3 across = (u_globe_ray_x.xyz + ray * (dot(u_globe_ray_x.xyz, up) / slant)) * t / u_half_size.x;
    highp vec3 down = (u_globe_ray_y.xyz + ray * (dot(u_globe_ray_y.xyz, up) / slant)) * t / u_half_size.y;
    return u_globe_ray_x.w * vec2(length(down), length(across)) / length(cross(across, down));
}

// Between the two projections the ground is drawn between them too, and so is its scale.
highp vec2 drawnGroundScale(highp vec2 ndc) {
    highp float transition = u_globe_ray.w;
    highp vec2 flat_scale = transition < 1.0 ? groundScale(ndc) : vec2(0.0);
    return transition > 0.0 ? mix(flat_scale, globeScale(ndc), transition) : flat_scale;
}

void main() {
    if (u_ratio.x > 0.0) {
        fragColor = vec4(area(), 1.0, 1.0, 1.0);
        return;
    }

    // Where the pixel is in the texture that is read, and on the screen. The textures have a margin
    // around the screen, so past its edges the screen position runs on past -1 and 1; there the
    // ground scale is taken to be the one at the nearest edge of the screen.
    highp vec2 pos = (v_pos - 0.5) * u_image_share + 0.5;
    highp vec2 ndc = clamp(v_ndc * u_screen_share, -1.0, 1.0);

    // A copy, as for the quads that add each blur into the density texture.
    if (u_sigma <= 0.0) {
        fragColor = vec4(texture(u_image, pos).r, 1.0, 1.0, 1.0);
        return;
    }

    // The spread follows the ground: it is wider where a pixel of ground spans more of the screen.
    // Below 0.15 texels a neighbor's weight is under 1e-9, so a copy is exact, and the first tap's
    // weight can no longer round to 0 and make a pair's offset 0 / 0.
    highp float sigma = u_sigma * dot(drawnGroundScale(ndc), u_axis);
    if (!(sigma >= 0.15)) { // also a spread that is not a number
        fragColor = vec4(texture(u_image, pos).r, 1.0, 1.0, 1.0);
        return;
    }

    // One direction of a separable Gaussian, normalized so that a flat area keeps its value. Each
    // pair of neighboring taps on a side is read as one linearly filtered sample between them.
    int reach = min(int(ceil(3.0 * sigma)), 32);
    highp float k = -0.5 / (sigma * sigma);
    highp float sum = texture(u_image, pos).r;
    highp float total = 1.0;
    for (int i = 1; i <= reach; i += 2) {
        highp float a = float(i);
        highp float wa = exp(k * a * a);
        highp float wb = i + 1 <= reach ? exp(k * (a + 1.0) * (a + 1.0)) : 0.0;
        highp float w = wa + wb;
        highp float offset = a + wb / w;
        sum += w * (texture(u_image, pos + offset * u_step).r + texture(u_image, pos - offset * u_step).r);
        total += 2.0 * w;
    }

    fragColor = vec4(sum / total, 1.0, 1.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
