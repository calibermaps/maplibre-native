// Generated code, do not modify this file!
#pragma once
#include <mln/shaders/shader_source.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::HeatmapBlurShader, gfx::Backend::Type::OpenGL> {
    static constexpr const char* name = "HeatmapBlurShader";
    static constexpr const char* vertex = R"(layout (location = 0) in vec2 a_pos;
out vec2 v_pos;

void main() {
    // A quad over the whole target, sampling the source at the same place.
    gl_Position = vec4(a_pos * 2.0 - 1.0, 0, 1);
    v_pos = a_pos;
}
)";
    static constexpr const char* fragment = R"(in vec2 v_pos;
uniform sampler2D u_image;

layout (std140) uniform HeatmapBlurPropsUBO {
    highp vec2 u_step;
    highp float u_sigma;
    lowp float props_pad1;
    lowp vec2 props_pad2;
    highp vec2 u_ratio;
};

// The mean of u_image over the footprint of this texel, u_ratio texels of u_image on each side,
// with each texel of u_image weighted by how much of it the footprint covers.
highp float area() {
    highp vec2 lo = (gl_FragCoord.xy - 0.5) * u_ratio;
    highp vec2 hi = lo + u_ratio;
    ivec2 first = ivec2(floor(lo));
    ivec2 last = ivec2(ceil(hi)) - 1;
    ivec2 size = textureSize(u_image, 0);

    highp float sum = 0.0;
    for (int y = first.y; y <= last.y; y++) {
        highp float wy = min(hi.y, float(y + 1)) - max(lo.y, float(y));
        for (int x = first.x; x <= last.x; x++) {
            highp float wx = min(hi.x, float(x + 1)) - max(lo.x, float(x));
            sum += wx * wy * texelFetch(u_image, clamp(ivec2(x, y), ivec2(0), size - 1), 0).r;
        }
    }
    return sum / (u_ratio.x * u_ratio.y);
}

void main() {
    if (u_ratio.x > 0.0) {
        fragColor = vec4(area(), 1.0, 1.0, 1.0);
        return;
    }

    if (u_sigma < 0.01) {
        fragColor = vec4(texture(u_image, v_pos).r, 1.0, 1.0, 1.0);
        return;
    }

    // One direction of a separable Gaussian, normalized so that a flat area keeps its value.
    int reach = min(int(ceil(3.0 * u_sigma)), 32);
    highp float sum = 0.0;
    highp float total = 0.0;
    for (int i = -reach; i <= reach; i++) {
        highp float offset = float(i);
        highp float w = exp(-0.5 * offset * offset / (u_sigma * u_sigma));
        sum += w * texture(u_image, v_pos + offset * u_step).r;
        total += w;
    }

    fragColor = vec4(sum / total, 1.0, 1.0, 1.0);
}
)";
};

} // namespace shaders
} // namespace mln
