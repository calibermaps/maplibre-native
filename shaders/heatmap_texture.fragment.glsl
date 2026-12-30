in highp vec2 v_pos;
uniform sampler2D u_image;
uniform sampler2D u_color_ramp;
uniform highp sampler2D u_depth;

layout (std140) uniform HeatmapTexturePropsUBO {
    highp mat4 u_matrix;
    highp float u_opacity;
    lowp float u_on_ground;
    lowp float props_pad1;
    lowp float props_pad2;
    highp mat4 u_ground_matrix;
};

// Where the ground seen at a place on the screen lies in the heatmap's flat view, or below 0 where there is none.
highp vec2 flat_position(highp vec2 pos) {
    // The digits of unpack_depth, from the far plane back, which keeps their precision far away.
    highp vec4 digits = floor(texture(u_depth, pos) * 255.0 + 0.5);
    const highp vec4 weights = vec4(1.0 / 256.0, 1.0 / 65536.0, 1.0 / 16777216.0, 1.0 / 4294967296.0);
    highp float from_far = 2.0 * dot(vec4(256.0, 0.0, 0.0, 0.0) - digits, weights);
    highp vec4 seen = u_ground_matrix * vec4(pos * 2.0 - 1.0, 1.0, from_far);
    if (digits.xyz == vec3(255.0) || seen.w <= 0.0) {
        return vec2(-1.0);
    }
    return max(seen.xy / seen.w * 0.5 + 0.5, vec2(0.0));
}

void main() {
    highp vec2 pos = u_on_ground == 0.0 ? v_pos : flat_position(v_pos);
    float t = pos.x < 0.0 ? 0.0 : textureLod(u_image, pos, 0.0).r;
    vec4 color = texture(u_color_ramp, vec2(t, 0.5));
    fragColor = color * u_opacity;

#ifdef OVERDRAW_INSPECTOR
    fragColor = vec4(0.0);
#endif
}
