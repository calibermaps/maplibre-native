layout (std140) uniform HeatmapEvaluatedPropsUBO {
    highp float u_weight;
    highp float u_radius;
    highp float u_intensity;
    lowp float props_pad1;
};

in highp float v_share;

#pragma mapbox: define highp float weight

void main() {
    #pragma mapbox: initialize highp float weight

    // Polygon coverage, which the blur passes then spread by the kernel.
    // Red adds up the score. For an app that draws a score divided by the weights that have data (app patch,
    // not in GL JS), a negative heatmap-weight, down to -1, adds to that divisor in green instead, and one
    // below -1 marks ground to leave clear, in blue.
    highp float divisor = weight >= -1.0 ? max(-weight, 0.0) : 0.0;
    highp float clear = weight < -1.0 ? 1.0 : 0.0;
    fragColor = vec4(vec3(max(weight, 0.0) * u_intensity, divisor, clear) * v_share, 1.0);

#ifdef OVERDRAW_INSPECTOR
    fragColor = vec4(1.0);
#endif
}
