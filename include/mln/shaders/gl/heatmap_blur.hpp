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
};

void main() {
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
