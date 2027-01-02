@vs canvas_vs
layout(binding=0) uniform canvas_view {
    vec2 size;
};
in vec2 corner;
in vec4 box;
in vec4 crop;
in vec4 radii;
in vec4 extra;
in vec4 fill;
in vec4 border;
in vec2 params;

out vec2 p;
flat out vec2 extent;
flat out vec4 radius;
flat out vec4 detail;
flat out vec4 color;
flat out vec4 edge;
flat out vec2 mode;

void main() {
    vec2 point = crop.xy + corner * crop.zw;
    vec2 clip = point / size * 2.0 - 1.0;
    gl_Position = vec4(clip.x, -clip.y, 0.5, 1.0);
    extent = box.zw * 0.5;
    p = point - (box.xy + extent);
    radius = clamp(radii, vec4(0.0), vec4(min(extent.x,extent.y)));
    detail = extra;
    color = vec4(fill.rgb * fill.a, fill.a);
    edge = vec4(border.rgb * border.a, border.a);
    mode = params;
}
@end

@fs canvas_fs
layout(binding=0) uniform texture2D tex;
layout(binding=0) uniform sampler smp;
in vec2 p;
flat in vec2 extent;
flat in vec4 radius;
flat in vec4 detail;
flat in vec4 color;
flat in vec4 edge;
flat in vec2 mode;
out vec4 result;

float coverage(vec2 point, vec2 halfsize, vec4 corners) {
    float r = point.y < 0.0 ? (point.x < 0.0 ? corners.x : corners.y)
                             : (point.x < 0.0 ? corners.w : corners.z);
    vec2 q = abs(point) - halfsize + min(r,min(halfsize.x,halfsize.y));
    float d = length(max(q,0.0)) + min(max(q.x,q.y),0.0) - min(r,min(halfsize.x,halfsize.y));
    return clamp(0.5 - d / max(fwidth(d),0.00001), 0.0, 1.0);
}

// Approximate the normal CDF, then integrate horizontal slices of the
// rounded rectangle against the vertical Gaussian. No intermediate target.
float cdf(float x) {
    x = clamp(x,-6.0,6.0);
    return 0.5 + 0.5*tanh(0.79788456*x*(1.0+0.044715*x*x));
}
float inset_at(float y, float r) {
    float d = max(0.0,abs(y)-extent.y+r);
    return r-sqrt(max(0.0,r*r-d*d));
}
float shadow(float sigma) {
    float lo = max(-3.0,(-extent.y-p.y)/sigma);
    float hi = min( 3.0,( extent.y-p.y)/sigma);
    float step_y = (hi-lo)/6.0;
    float sum = 0.0;
    for (int i=0;i<6;i++) {
        float t = lo+(float(i)+0.5)*step_y;
        float y = p.y+t*sigma;
        float left = -extent.x+inset_at(y,y<0.0 ? radius.x : radius.w);
        float right = extent.x-inset_at(y,y<0.0 ? radius.y : radius.z);
        sum += exp(-0.5*t*t)*(cdf((right-p.x)/sigma)-cdf((left-p.x)/sigma));
    }
    return clamp(sum*step_y*0.39894228,0.0,1.0);
}

void main() {
    if (mode.x == 0.0) {
        result = color;
    } else if (mode.x == 1.0) {
        float outer = coverage(p,extent,radius);
        vec2 a = detail.wx, b = detail.yz;
        vec2 halfsize = extent - (a+b)*0.5;
        vec4 inner = max(radius - max(detail,detail.wxyz),0.0);
        float inside = min(halfsize.x,halfsize.y) <= 0.0 ? 0.0 :
            coverage(p+(b-a)*0.5,halfsize,inner);
        result = color*min(inside,outer)+edge*max(0.0,outer-inside);
    } else if (mode.x == 2.0) {
        result = color*(mode.y > 0.0 ? shadow(mode.y) : coverage(p,extent,radius));
    } else {
        vec2 uv = detail.xy + (0.5 + p/(2.0*extent))*detail.zw;
        result = textureLod(sampler2D(tex,smp),uv,0.0)*color;
    }
}
@end
@program canvas_gpu canvas_vs canvas_fs
