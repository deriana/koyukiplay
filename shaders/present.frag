#version 450

// Aspect-ratio-preserving swapchain present pass with optional temporal frame interpolation
// (smooth 23.976 fps panning on 60 Hz monitors, PRD §4.2.3).
layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D tex_curr;
layout(set = 0, binding = 1) uniform sampler2D tex_prev;

layout(push_constant) uniform PresentPush {
    vec2 scale;
    vec2 offset;
    float blend_alpha; // 1.0 = sharp current frame; [0..1) = temporal blend mix(prev, curr, alpha)
    float _pad;
} pc;

void main() {
    vec2 uv = (in_uv - pc.offset) / max(pc.scale, vec2(1e-5));
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        out_color = vec4(0.039, 0.039, 0.047, 1.0);
        return;
    }

    vec3 curr_rgb = texture(tex_curr, uv).rgb;
    if (pc.blend_alpha < 0.999) {
        vec3 prev_rgb = texture(tex_prev, uv).rgb;
        curr_rgb = mix(prev_rgb, curr_rgb, clamp(pc.blend_alpha, 0.0, 1.0));
    }
    out_color = vec4(curr_rgb, 1.0);
}
