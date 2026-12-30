#version 450

// GPU alpha-compositing shader for premultiplied RGBA8 libass subtitle overlay.
// Rendered at native swapchain resolution with premultiplied alpha blending (ONE, ONE_MINUS_SRC_ALPHA).
layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D tex_subtitle;

void main() {
    out_color = texture(tex_subtitle, in_uv);
}
