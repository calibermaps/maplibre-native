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

uniform sampler2D u_dem;

out highp vec2 v_pos;
out highp float v_tile_units_per_pixel;

// Projects the tile's ground as heatmap_fill.vertex.glsl projects polygons, onto 3D terrain where it
// is on, and carries its tile coordinates and how many tile units a pixel of ground is, as GL JS does.
void main() {
    v_pos = a_pos;
    v_tile_units_per_pixel = u_extrude_scale;
    // The quads past the north and south edges of the world have no terrain.
    highp float elevation = a_pos.y < 0.0 || a_pos.y > 8192.0 ? 0.0 : get_elevation(a_pos, u_dem, u_dem_coords, u_dem_unpack, u_dem_dim, u_dem_exaggeration, u_dem_enabled);
    gl_Position = u_matrix * vec4(a_pos, elevation, 1);
}
