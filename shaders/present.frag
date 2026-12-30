#version 450

layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D tex_frame;

layout(push_constant) uniform PresentPush {
    vec2 scale;  // Letterbox viewport scale
    vec2 offset; // Letterbox viewport offset
} pc;

void main() {
    vec2 uv = (in_uv - pc.offset) / max(pc.scale, vec2(1e-5));
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        out_color = vec4(0.039, 0.039, 0.047, 1.0);
        return;
    }
    out_color = vec4(texture(tex_frame, uv).rgb, 1.0);
}
