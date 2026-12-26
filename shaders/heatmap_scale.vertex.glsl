layout (location = 0) in vec2 a_pos;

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

out highp vec2 v_pos;
out highp float v_tile_units_per_pixel;

// Projects the tile's ground as heatmap_fill.vertex.glsl projects polygons, and
// carries its tile coordinates and how many tile units a pixel of ground is, as GL JS does.
void main() {
    v_pos = a_pos;
    v_tile_units_per_pixel = u_extrude_scale;
    gl_Position = u_matrix * vec4(a_pos, 0, 1);
}
