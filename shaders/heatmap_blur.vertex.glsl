layout (location = 0) in vec2 a_pos;
out highp vec2 v_pos;
out highp vec2 v_ndc;

void main() {
    // A quad over the whole target, sampling the source at the same place.
    gl_Position = vec4(a_pos * 2.0 - 1.0, 0, 1);
    v_pos = a_pos;
    v_ndc = a_pos * 2.0 - 1.0;
}
