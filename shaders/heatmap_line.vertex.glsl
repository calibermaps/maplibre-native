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
    lowp float u_depth_enabled;
    // 3D terrain elevation
    highp vec4 u_dem_coords;
    highp vec4 u_dem_unpack;
    highp float u_dem_dim;
    highp float u_dem_exaggeration;
    lowp float u_dem_enabled;
    highp float u_units_to_pixels_y;
};

uniform sampler2D u_dem;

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
    highp float sigma = abs(radius) / 3.0 * u_extrude_scale;
    highp float reach = sqrt(max(-2.0 * log(ZERO / max(weight * u_intensity, ZERO)), 0.0));
    highp float len = length(end - start);
    highp vec2 dir = (end - start) / len;
    highp vec2 normal = vec2(-dir.y, dir.x);

    highp float along = a_corner.x * len + (a_corner.x * 2.0 - 1.0) * reach * sigma;
    highp float across = a_corner.y * reach * sigma;
    highp vec2 pos = start + dir * along + normal * across;

    // With 3D terrain on, each end of the segment sits at its own elevation, and the quad follows the
    // slope between them on past the ends, so that the segments of a line meet, as in GL JS.
    highp float start_elevation = get_elevation(start, u_dem, u_dem_coords, u_dem_unpack, u_dem_dim, u_dem_exaggeration, u_dem_enabled);
    highp float end_elevation = get_elevation(end, u_dem, u_dem_coords, u_dem_unpack, u_dem_dim, u_dem_exaggeration, u_dem_enabled);
    highp float elevation = start_elevation + (end_elevation - start_elevation) * along / len;

    // Distances from the segment's start, in units of sigma.
    v_coord = vec2(along, across) / sigma;
    v_length = len / sigma;

    gl_Position = u_matrix * vec4(pos, elevation, 1);
}
