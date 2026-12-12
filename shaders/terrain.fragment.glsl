in vec2 v_uv;
in float v_elevation;
in highp float v_depth;

layout (std140) uniform TerrainEvaluatedPropsUBO {
    highp vec4 u_unpack;
    highp float u_exaggeration;
    highp float u_elevation_offset;
    highp float u_fog_ground_blend;
    highp float u_horizon_fog_blend;
    highp vec4 u_haze_color; // premultiplied; clear when there is no haze
    highp vec2 u_haze_ramp; // haze = clamp(x - y / view depth, 0, 1)^2
    highp vec2 u_fog_ramp; // sky fog depth = x - y / view depth
    highp vec4 u_fog_color; // premultiplied
    highp vec4 u_horizon_color; // premultiplied
    highp float u_fog_opacity; // 0 is no sky fog
    lowp float props_pad1;
    lowp float props_pad2;
    lowp float props_pad3;
};

uniform sampler2D u_map;

void main() {
    // Sample the map texture (render-to-texture output) for the surface color
    // Note: Y-coordinate is flipped (1.0 - y) to match OpenGL convention
    fragColor = texture(u_map, vec2(v_uv.x, 1.0 - v_uv.y));

    // The style sky's fog, as maplibre-gl-js draws it over the terrain (fog.fragment.glsl, draw_fog.ts):
    // past fog-ground-blend the fog color, which turns to the horizon color past horizon-fog-blend (mixed
    // in linear light), is blended over the ground at ((fog depth - fog-ground-blend) / (1 - fog-ground-blend))^2.
    // Ground past the fog's far plane (sky::fogPlanes), which gl-js does not draw, takes all of it.
    if (u_fog_opacity > 0.0) {
        highp float fog_depth = u_fog_ramp.x - u_fog_ramp.y / max(v_depth, 1e-6);
        if (fog_depth > u_fog_ground_blend) {
            highp float blend_color = u_horizon_fog_blend < 1.0 ? smoothstep(u_horizon_fog_blend, 1.0, fog_depth) : 0.0;
            highp vec4 fog = pow(mix(pow(u_fog_color, vec4(2.2)), pow(u_horizon_color, vec4(2.2)), blend_color), vec4(1.0 / 2.2));
            highp float factor = clamp((fog_depth - u_fog_ground_blend) / (1.0 - u_fog_ground_blend), 0.0, 1.0);
            fog *= factor * factor * u_fog_opacity;
            fragColor = fog + fragColor * (1.0 - fog.a);
        }
    }

    // Distance haze: past where it begins the ground fades toward the haze color, as gl-js's terrain fog
    // does, to the full color (its alpha) where it ends (the ramp is TerrainLayerTweaker's). A zero
    // ramp leaves the drape as it is.
    highp float haze = clamp(u_haze_ramp.x - u_haze_ramp.y / max(v_depth, 1e-6), 0.0, 1.0);
    haze *= haze;
    fragColor.rgb = fragColor.rgb * (1.0 - u_haze_color.a * haze) + u_haze_color.rgb * (fragColor.a * haze);

#if defined(OVERDRAW_INSPECTOR)
    fragColor = vec4(1.0);
#endif
}
