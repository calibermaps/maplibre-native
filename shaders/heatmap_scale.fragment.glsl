in highp vec2 v_pos;
in highp float v_tile_units_per_pixel;
#ifdef PROJECTION_GLOBE
in highp vec2 v_pole_scale;
in highp float v_pole;
in highp vec4 v_clip;
#endif

// How many texels of this texture a pixel of ground spans here, across the screen in r and down it
// in g: the spread, along each screen axis, of a circle on the ground one pixel across.
void main() {
    highp vec2 across = dFdx(v_pos);
    highp vec2 down = dFdy(v_pos);
#ifdef PROJECTION_GLOBE
    // The pole caps' scale is in screen units of -1 to 1, which the screen position's step from one
    // texel to the next turns into texels.
    highp vec2 screen = v_clip.xy / v_clip.w;
    highp vec2 texel = vec2(abs(dFdx(screen.x)), abs(dFdy(screen.y)));
    if (v_pole > 0.0) {
        fragColor = vec4(v_pole_scale / max(texel, vec2(1e-20)), 0.0, 1.0);
        return;
    }
#endif
    highp float area = abs(across.x * down.y - across.y * down.x);
    highp float scale = v_tile_units_per_pixel / max(area, 1e-20);
    fragColor = vec4(scale * length(down), scale * length(across), 0.0, 1.0);
}
