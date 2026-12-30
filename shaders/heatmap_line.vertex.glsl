layout (location = 0) in vec4 a_segment;
layout (location = 1) in vec2 a_corner;
out highp vec2 v_coord;
out highp float v_length;

layout (std140) uniform HeatmapDrawableUBO {
    highp mat4 u_matrix;
    highp float u_extrude_scale;
    // Interpolations
    lowp float u_weight_t;
    lowp float u_radius_t;
    lowp float drawable_pad1;
};

layout (std140) uniform HeatmapEvaluatedPropsUBO {
    highp float u_weight;
    highp float u_radius;
    highp float u_intensity;
    lowp float props_pad1;
};

#pragma mapbox: define highp float weight
#pragma mapbox: define mediump float radius

// Effective "0" in the kernel density texture, as in heatmap.vertex.glsl: the quad reaches as far
// from the segment as the kernel stays above it.
const highp float ZERO = 1.0 / 255.0 / 16.0;

void main(void) {
    #pragma mapbox: initialize highp float weight
    #pragma mapbox: initialize mediump float radius

    // Every corner of the quad carries both ends of its segment. a_corner.x is 0 at the start
    // and 1 at the end, a_corner.y is -1 on one side of the segment and 1 on the other.
    highp vec2 start = a_segment.xy;
    highp vec2 end = a_segment.zw;

    // The kernel is a Gaussian with sigma = radius / 3, in tile units, as for a point, which takes a
    // negative radius as its size too.
    // On the globe a tile unit spans less ground towards the poles, so sigma follows the segment's latitude, as in GL JS.
    highp float sigma = abs(radius) / 3.0 * u_extrude_scale * projectLineThickness((start.y + end.y) * 0.5);
    highp float reach = sqrt(max(-2.0 * log(ZERO / max(weight * u_intensity, ZERO)), 0.0));
    highp float len = length(end - start);
    highp vec2 dir = (end - start) / len;
    highp vec2 normal = vec2(-dir.y, dir.x);

    highp float along = a_corner.x * len + (a_corner.x * 2.0 - 1.0) * reach * sigma;
    highp float across = a_corner.y * reach * sigma;
    highp vec2 pos = start + dir * along + normal * across;

    // Distances from the segment's start, in units of sigma.
    v_coord = vec2(along, across) / sigma;
    v_length = len / sigma;

#ifdef PROJECTION_GLOBE
    // On the globe the quad is projected onto the sphere, as in GL JS.
    gl_Position = projectTileWithElevation(pos, 0.0);
#else
    gl_Position = u_matrix * vec4(pos, 0, 1);
#endif
}
