// A small host-side example. The chart is a separate Genesis surface.
#include "text_canvas.h"
#include "../text/test_fonts.h"
static CanvasCorners rounded(float r) { return (CanvasCorners){r,r,r,r}; }

typedef struct {
    TextSystem *system;
    CanvasRenderer *renderer;
    float scale;
} PreviewText;

static void label(PreviewText text, Canvas c, const char *string, float size, float x, float y,
                  unsigned color, bool center) {
    const TextLine *line=text_shape(text.system,(TextStyle){
        .string=string,.font=TEXT_TEST_FACE,.size=size});
    assert(line);
    if (center) x-=line->width/2;
    assert(text_draw(c,line,(TextPaint){
        .renderer=text.renderer,.x=x,.baseline=y,.scale=text.scale,.color=color}));
}

static void save_png(GenesisSurface *target, const char *path) {
    id<MTLBuffer> __attribute__((objc_precise_lifetime)) pixels=readback(target);
    CGColorSpaceRef cs=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef cg=CGBitmapContextCreate(pixels.contents,target->width,target->height,8,
        target->width*4,cs,kCGImageAlphaPremultipliedLast|kCGBitmapByteOrder32Big);
    CGImageRef image=CGBitmapContextCreateImage(cg);
    NSURL *url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
    CGImageDestinationRef file=CGImageDestinationCreateWithURL((__bridge CFURLRef)url,CFSTR("public.png"),1,NULL);
    assert(file);
    CGImageDestinationAddImage(file,image,NULL);
    assert(CGImageDestinationFinalize(file));
    CFRelease(file);
    CGImageRelease(image);
    CGContextRelease(cg);
    CGColorSpaceRelease(cs);
}

typedef struct {
    CanvasCommand commands[180];
    CanvasStyle styles[180];
    CanvasLayer layers[3];
    CanvasRange ranges[12];
} PreviewStorage;

static CanvasBuffers preview_buffers(PreviewStorage *s) {
    return (CanvasBuffers){.commands=s->commands,.command_capacity=180,.layers=s->layers,.layer_capacity=3,
        .ranges=s->ranges,.range_capacity=12,.styles=s->styles,.style_capacity=180};
}

static CanvasTile preview_assets(CanvasRenderer *r, GenesisSurface *chart) {
    PreviewStorage storage;
    CanvasFrame f;
    Canvas c=canvas_begin(&f,preview_buffers(&storage));
    for (int i=0;i<=3;i++) canvas_fill(c,(CanvasRect){0,i*60+10,640,1},0xededf5);
    const int heights[]={76,112,66,126,170,96,92};
    for (int i=0;i<7;i++) {
        CanvasRect bar={24+i*90,190-heights[i],52,heights[i]};
        canvas_quad(c,bar,(CanvasQuad){.fill=i==4 ? 0x6354e8ff : 0xdad7fcff,.radii={9,9,0,0}});
    }
    assert(canvas_renderer_prepare(r,&f,640,192));
    begin(chart);
    assert(canvas_renderer_draw(r));
    genesis_surface_end_pass(chart);
    sg_commit();

    unsigned char gradient[64*64*4];
    for (int y=0;y<64;y++) for (int x=0;x<64;x++) {
        unsigned char *p=gradient+(64*y+x)*4;
        p[0]=230+14*x/64-10*y/64;
        p[1]=235-10*x/64+6*y/64;
        p[2]=254;
        p[3]=255;
    }
    return canvas_renderer_cache(r,(CanvasBitmap){1,CANVAS_RGBA8,64,64,gradient});
}

static void preview_panel(PreviewText text, Canvas c, GenesisSurface *chart, CanvasTile background) {
    canvas_image(c,(CanvasRect){0,0,896,576},background);
    canvas_shadow(c,(CanvasRect){81,72,734,468},(CanvasShadow){0x29286135,26,rounded(30)});
    canvas_shadow(c,(CanvasRect){80,56,736,468},(CanvasShadow){0x29286116,5,rounded(30)});
    canvas_quad(c,(CanvasRect){80,54,736,468},(CanvasQuad){.fill=0xffffffff,.radii=rounded(30)});
    label(text,c,"Focus time",26,128,121,0x22233dff,false);
    label(text,c,"Dec 14 – 20",18,712,119,0x73758aff,true);
    label(text,c,"24h 36m",50,125,190,0x22233dff,false);
    canvas_quad(c,(CanvasRect){355,154,83,34},(CanvasQuad){.fill=0xe3f8f0ff,.radii=rounded(17)});
    label(text,c,"+12%",17,397,177,0x167859ff,true);
    canvas_texture(c,(CanvasRect){128,237,640,192},chart->texture.id);
    const char *days[]={"Mon","Tue","Wed","Thu","Fri","Sat","Sun"};
    for (int i=0;i<7;i++) label(text,c,days[i],17,178+i*90,464,i==4 ? 0x6354e8ff : 0x74758aff,true);
}

static void preview_popup(PreviewText text, Canvas c, int dx) {
    Canvas popup=canvas_overlay(c);
    canvas_shadow(popup,(CanvasRect){494+dx,215,92,35},(CanvasShadow){0x34295c44,5,rounded(10)});
    canvas_quad(popup,(CanvasRect){494+dx,211,92,35},(CanvasQuad){.fill=0x26233eff,.radii=rounded(10)});
    label(text,popup,"5h 40m",16,540+dx,234,0xffffffff,true);
}

static void preview(const char *path) {
    CanvasRenderer *r=canvas_renderer_create((CanvasRendererConfig){0});
    GenesisSurface *target=genesis_surface_create((GenesisSurfaceConfig){896,576,0});
    GenesisSurface *chart=genesis_surface_create((GenesisSurfaceConfig){640,192,0});
    assert(r && target && chart);
    CanvasTile background=preview_assets(r,chart);
    PreviewStorage storage;
    CanvasFrame f;
    Canvas c=canvas_begin(&f,preview_buffers(&storage));
    PreviewText text={text_test_system(),r,1};
    preview_panel(text,c,chart,background);
    preview_popup(text,c,0);
    text_end_frame(text.system);
    text_destroy(text.system);
    assert(canvas_renderer_prepare(r,&f,896,576));
    begin(target);
    assert(canvas_renderer_draw(r));
    genesis_surface_end_pass(target);
    sg_commit();
    save_png(target,path);
    double prepare=0,encode=0,elapsed=0;
    for (int i=0;i<220;i++) @autoreleasepool {
        uint64_t a=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        assert(canvas_renderer_prepare(r,&f,896,576));
        uint64_t b=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        begin(target);
        uint64_t draw=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        assert(canvas_renderer_draw(r));
        genesis_surface_end_pass(target);
        uint64_t end=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        sg_commit();
        if (i>=20) {
            prepare+=(b-a);
            encode+=(end-draw);
            elapsed+=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-a;
        }
    }
    sg_frame_stats stats=sg_query_stats().prev_frame;
    printf("%u commands, %u draws, %u atlas updates, %.2f us prepare, %.2f us encode + end pass, %.2f us loop including waits and commit\n",
        f.command_count,stats.num_draw,stats.num_update_image,prepare/200000,encode/200000,elapsed/200000);
    genesis_surface_destroy(chart);
    genesis_surface_destroy(target);
    canvas_renderer_destroy(r);
}
