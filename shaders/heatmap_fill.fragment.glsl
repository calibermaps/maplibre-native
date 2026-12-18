layout (std140) uniform HeatmapEvaluatedPropsUBO {
    highp float u_weight;
    highp float u_radius;
    highp float u_intensity;
    lowp float props_pad1;
};

#pragma mapbox: define highp float weight

void main() {
    #pragma mapbox: initialize highp float weight

    // Polygon coverage, which the blur passes then spread by the kernel.
    fragColor = vec4(weight * u_intensity, 1.0, 1.0, 1.0);

#ifdef OVERDRAW_INSPECTOR
    fragColor = vec4(1.0);
#endif
}
