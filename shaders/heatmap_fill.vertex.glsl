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

layout (std140) uniform HeatmapEvaluatedPropsUBO {
    highp float u_weight;
    highp float u_radius;
    highp float u_intensity;
    lowp float props_pad1;
};

layout (std140) uniform HeatmapFillPropsUBO {
    highp float u_level;
    highp float u_levels_per_doubling;
    highp vec2 u_radius_range;
    highp vec2 u_screen_share;
    lowp float fill_pad1;
    lowp float fill_pad2;
};

// The share of this polygon's weight that the blur at u_level carries: all of it at the polygon's
// own level, falling linearly to none one level away, so that the shares of the two levels around
// its radius add up to the whole.
out highp float v_share;

#pragma mapbox: define highp float weight
#pragma mapbox: define highp float radius

void main() {
    #pragma mapbox: initialize highp float weight
    #pragma mapbox: initialize highp float radius

    highp float level = u_levels_per_doubling * log2(clamp(radius, u_radius_range.x, u_radius_range.y));
    v_share = max(1.0 - abs(level - u_level), 0.0);
    if (v_share == 0.0) {
        // Outside the clip volume, which drops the triangles before any fragment is shaded.
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // With 3D terrain on, each vertex sits at the terrain's elevation, as in GL JS.
    highp float elevation = get_elevation(a_pos, u_dem, u_dem_coords, u_dem_unpack, u_dem_dim, u_dem_exaggeration, u_dem_enabled);
    gl_Position = u_matrix * vec4(a_pos, elevation, 1);
    // Shrinks the screen to the middle of the texture, which leaves the margin around it to what
    // lies just past the screen's edges.
    gl_Position.xy *= u_screen_share;
}
