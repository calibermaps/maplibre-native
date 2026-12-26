in highp vec2 v_pos;
uniform sampler2D u_image;
uniform sampler2D u_color_ramp;

layout (std140) uniform HeatmapTexturePropsUBO {
    highp mat4 u_matrix;
    highp float u_opacity;
    lowp float props_pad1;
    lowp float props_pad2;
    lowp float props_pad3;
};

void main() {
    // The sums the heatmap's fill shader describes. Blurred, each covers half at the edge of its shapes.
    // A divided score of 0 reads the ramp just above 0, whose color is for ground with nothing to show.
    highp vec3 sums = texture(u_image, v_pos).rgb;
    bool divided = sums.g > 0.0;
    highp float t = divided ? max(sums.r / sums.g, 1.5 / 256.0) : sums.r;
    float shown = (divided ? smoothstep(0.45, 0.55, sums.g) : 1.0) * (1.0 - smoothstep(0.45, 0.55, sums.b));
    vec4 color = texture(u_color_ramp, vec2(t, 0.5));
    fragColor = color * u_opacity * shown;

#ifdef OVERDRAW_INSPECTOR
    fragColor = vec4(0.0);
#endif
}
