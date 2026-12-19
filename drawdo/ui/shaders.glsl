@vs text_vs
layout(binding=0) uniform text_vs_params {
    vec2 fb_size;
};

in vec2 pos;
in vec2 texcoord0;
in vec4 color0;
in float mode0;

out vec2 uv;
out vec4 color;
flat out float mode;

void main() {
    vec2 ndc = pos / fb_size * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.5, 1.0);
    uv = texcoord0;
    color = color0;
    mode = mode0;
}
@end

@fs text_fs
layout(binding=0) uniform texture2D tex;
layout(binding=0) uniform sampler smp;

in vec2 uv;
in vec4 color;
flat in float mode;
out vec4 frag_color;

void main() {
    vec4 texel = texture(sampler2D(tex, smp), uv);
    if (mode == 1.0) {
        frag_color = color * texel.r;
    } else if (mode == 2.0) {
        // Mixed label. Only foreground glyphs use the requested tint.
        bool foreground = all(equal(texel.rgb, vec3(texel.a, 0.0, texel.a)));
        frag_color = foreground ? color * texel.a : texel * color.a;
    } else {
        frag_color = texel * color;
    }
}
@end

@program text text_vs text_fs

@vs shape_vs
layout(binding=0) uniform shape_params {
    vec2 fb_size;
};
in vec2 pos;
in vec2 uv0;
in vec4 color0;
in float extent0;
out vec2 uv;
out vec4 color;
out float extent;
void main() {
    vec2 ndc = pos / fb_size * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.5, 1.0);
    uv = uv0;
    color = color0;
    extent = extent0;
}
@end
@fs shape_fs
in vec2 uv;
in vec4 color;
in float extent;
out vec4 frag_color;
void main() {
    // In units of stroke radius. A dot is a segment of length zero.
    float distanceToLine = length(vec2(max(abs(uv.x) - extent, 0.0), uv.y));
    float aa = max(0.001, 0.5 * fwidth(distanceToLine));
    float alpha = extent < 0.0 ? 1.0 : 1.0 - smoothstep(1.0-aa, 1.0+aa, distanceToLine);
    frag_color = color * alpha;
}
@end
@program shape shape_vs shape_fs
