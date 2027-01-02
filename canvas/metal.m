// Offscreen integration test. Sokol is supplied by the host, never by Canvas.
#define SOKOL_METAL
#define SOKOL_GFX_IMPL
#define SOKOL_LOG_IMPL
#include "canvas_renderer.h"
#undef SOKOL_GFX_IMPL
#include "sokol_log.h"
#include "genesis_graphics.h"
#import <Metal/Metal.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#include <assert.h>
#include <stdio.h>

static void begin(GenesisSurface *s) {
    sg_begin_pass(&(sg_pass){.attachments.colors[0]=s->color,
        .action.colors[0]={.load_action=SG_LOADACTION_CLEAR,.clear_value={0,0,0,0}}});
}

static id<MTLBuffer> readback(GenesisSurface *s) {
    id<MTLCommandQueue> q=(__bridge id<MTLCommandQueue>)sg_mtl_command_queue();
    id<MTLTexture> tex=(__bridge id<MTLTexture>)sg_mtl_query_image_info(s->image).tex[0];
    id<MTLBuffer> buffer=[q.device newBufferWithLength:s->width*s->height*4
                                             options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cmd=[q commandBuffer];
    id<MTLBlitCommandEncoder> blit=[cmd blitCommandEncoder];
    [blit copyFromTexture:tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
               sourceSize:MTLSizeMake(s->width,s->height,1) toBuffer:buffer destinationOffset:0
   destinationBytesPerRow:s->width*4 destinationBytesPerImage:s->width*s->height*4];
    [blit endEncoding];
    [cmd commit];
    [cmd waitUntilCompleted];
    assert(cmd.status==MTLCommandBufferStatusCompleted);
    return buffer;
}

static void check_pixel(const unsigned char *p, int x, int y, unsigned expected) {
    p+=4*(128*y+x);
    for (int i=0; i<4; ++i) {
        if (abs((int)p[i]-(int)((expected>>(24-8*i))&255))>2) {
            fprintf(stderr,"(%d,%d) expected %08x got %02x%02x%02x%02x\n",
                    x,y,expected,p[0],p[1],p[2],p[3]);
            abort();
        }
    }
}

// Four separately prepared scenes share one commit. Each fits the initial
// stream alone. Growth must preserve earlier draws and reset on commit.
static void test_stream_growth(void) {
    CanvasRenderer *r=canvas_renderer_create((CanvasRendererConfig){.capacity=2,.atlas_size=16});
    assert(r);
    CanvasStorage storage=canvas_storage_create();
    GenesisSurface *targets[4];
    const unsigned colors[]={0xfa3911,0x1384fa,0x22dd11,0xfab700};
    for (int i=0;i<4;++i) {
        targets[i]=genesis_surface_create((GenesisSurfaceConfig){128,96,0});
        assert(targets[i]);
    }
    for (int round=0;round<2;++round) {
        for (int i=0;i<4;++i) {
            CanvasFrame frame;
            Canvas root=canvas_begin_growing(&frame,&storage);
            canvas_fill(root,(CanvasRect){0,0,64,96},colors[(i+round)%4]);
            canvas_fill(root,(CanvasRect){64,0,64,96},colors[(i+round+1)%4]);
            assert(canvas_renderer_prepare(r,&frame,128,96));
            begin(targets[i]);
            assert(canvas_renderer_draw(r));
            genesis_surface_end_pass(targets[i]);
        }
        sg_commit();
        for (int i=0;i<4;++i) {
            id<MTLBuffer> __attribute__((objc_precise_lifetime)) buf=readback(targets[i]);
            check_pixel(buf.contents,30,50,colors[(i+round)%4]<<8|255);
            check_pixel(buf.contents,90,50,colors[(i+round+1)%4]<<8|255);
        }
    }
    // Exceed Code Tiles' former 32,768 command limit. Verify the final
    // instance actually reached the target, not just that prepare succeeded.
    CanvasFrame burst;
    Canvas root=canvas_begin_growing(&burst,&storage);
    for (unsigned i=0;i<40000;++i)
        canvas_fill(root,(CanvasRect){i%100,(i/100)%96,1,1},0x112233);
    canvas_fill(root,(CanvasRect){110,10,10,10},0x24ac8e);
    assert(canvas_renderer_prepare(r,&burst,128,96));
    begin(targets[0]);
    assert(canvas_renderer_draw(r));
    genesis_surface_end_pass(targets[0]);
    sg_commit();
    id<MTLBuffer> __attribute__((objc_precise_lifetime)) last=readback(targets[0]);
    check_pixel(last.contents,115,15,0x24ac8eff);
    for (int i=0;i<4;++i) genesis_surface_destroy(targets[i]);
    canvas_storage_free(&storage);
    canvas_renderer_destroy(r);
}

static void test_renderer(void) {
    CanvasRenderer *r=canvas_renderer_create((CanvasRendererConfig){
        .capacity=32,.atlas_size=16,.tile_capacity=4});
    assert(r);
    GenesisSurface *s=genesis_surface_create((GenesisSurfaceConfig){128,96,0});
    GenesisSurface *child=genesis_surface_create((GenesisSurfaceConfig){16,16,0});
    assert(s && child);
    unsigned char alpha[]={128};
    unsigned char rgba[]={255,0,0,255, 0,255,0,255};
    CanvasTile mask=canvas_renderer_cache(r,(CanvasBitmap){1,CANVAS_ALPHA8,1,1,alpha});
    CanvasTile image=canvas_renderer_cache(r,(CanvasBitmap){2,CANVAS_RGBA8,2,1,rgba});
    assert(mask.id && image.id && canvas_renderer_find(r,2).id==image.id);
    assert(!canvas_renderer_find(r,3).id);
    assert(!canvas_renderer_cache(r,(CanvasBitmap){3,CANVAS_RGBA8,15,1,rgba}).id);
    CanvasCommand commands[32];
    CanvasLayer layers[3];
    CanvasRange ranges[8];
    CanvasStyle styles[12];
    CanvasSpace spaces[8];
    CanvasFrame f;
    CanvasBuffers storage={.commands=commands,.command_capacity=32,.layers=layers,.layer_capacity=3,
        .ranges=ranges,.range_capacity=8,.styles=styles,.style_capacity=12,.spaces=spaces,.space_capacity=8};
    Canvas c=canvas_begin(&f,storage);
    canvas_fill(c,(CanvasRect){0,0,16,8},0x214580);
    canvas_fill(c,(CanvasRect){0,8,16,8},0xfd7237);
    assert(canvas_renderer_prepare(r,&f,16,16));
    begin(child);
    assert(canvas_renderer_draw(r));
    genesis_surface_end_pass(child);

    c=canvas_begin(&f,storage);
    canvas_quad(canvas_overlay(c),(CanvasRect){94,8,8,8},(CanvasQuad){.fill=0xff000080});
    CanvasQuad q={.fill=0x188855ff,.border=0x112233ff,.radii={8,8,8,8},.widths={2,2,2,2}};
    canvas_quad(canvas_clip(c,(CanvasRect){16,0,16,32}),(CanvasRect){0,0,32,32},q);
    canvas_image(canvas_clip(c,(CanvasRect){48,0,16,32}),(CanvasRect){32,0,32,32},image);
    canvas_mask(c,(CanvasRect){64,0,16,32},mask,0x804020ff);
    canvas_texture(c,(CanvasRect){80,0,32,32},child->texture.id);
    canvas_shadow(c,(CanvasRect){16,48,32,32},(CanvasShadow){.color=0x000000ff,.sigma=4});
    canvas_quad(canvas_scale(canvas_translate(c,64,48),2),(CanvasRect){0,0,16,16},q);
    canvas_fill(c,(CanvasRect){113,0,15,32},0x0000ff);
    canvas_quad(c,(CanvasRect){113,0,15,32},(CanvasQuad){.fill=0xff000080});
    for (int round=0;round<2;++round) {
        assert(canvas_renderer_prepare(r,&f,128,96));
        begin(s);
        assert(canvas_renderer_draw(r));
        genesis_surface_end_pass(s);
        sg_commit();
        sg_frame_stats stats=sg_query_stats().prev_frame;
        assert(stats.num_update_image==(round==0 ? 1u : 0u));
        assert(stats.num_draw==(round==0 ? 4u : 3u));
        assert(!canvas_renderer_draw(r));
        id<MTLBuffer> __attribute__((objc_precise_lifetime)) buf=readback(s);
        const unsigned char *pixels=buf.contents;
        check_pixel(pixels,15,15,0);
        check_pixel(pixels,16,15,0x188855ff);
        check_pixel(pixels,31,15,0x112233ff);
        check_pixel(pixels,31,0,0);
        check_pixel(pixels,47,15,0);
        check_pixel(pixels,63,15,0x00ff00ff);
        check_pixel(pixels,64,15,0x40201080);
        check_pixel(pixels,79,15,0x40201080);
        check_pixel(pixels,84,2,0x214580ff);
        check_pixel(pixels,84,29,0xfd7237ff);
        check_pixel(pixels,96,10,0x902240ff);
        check_pixel(pixels,120,10,0x80007fff);
        check_pixel(pixels,32,64,0x000000ff);
        check_pixel(pixels,66,64,0x112233ff);
        check_pixel(pixels,69,64,0x188855ff);
        assert(pixels[(128*64+15)*4+3]>pixels[(128*64+9)*4+3]);
        assert(pixels[(128*64+9)*4+3]>0);
    }
    c=canvas_begin(&f,storage);
    canvas_mask(c,(CanvasRect){0,0,5,5},image,0xffffffff);
    assert(!canvas_renderer_prepare(r,&f,128,96));
    assert(!canvas_renderer_draw(r));
    c=canvas_begin(&f,storage);
    canvas_texture(c,(CanvasRect){0,0,5,5},child->color.id);
    assert(!canvas_renderer_prepare(r,&f,128,96));
    genesis_surface_destroy(child);
    genesis_surface_destroy(s);
    canvas_renderer_destroy(r);
}

#include "preview.inc"
#include "text_test.inc"
#include "damage.inc"
#include "redraw.inc"
#include "damage_test.inc"

int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> device=MTLCreateSystemDefaultDevice();
        if (!device) return 77;
        sg_setup(&(sg_desc){
            .environment={.defaults={.color_format=SG_PIXELFORMAT_RGBA8,.depth_format=SG_PIXELFORMAT_NONE,.sample_count=1},
                          .metal.device=(__bridge const void *)device},
            .metal.use_command_buffer_with_retained_references=true,.logger.func=slog_func});
        test_renderer();
        if (argc==1) test_stream_growth();
        if ((argc==2 || argc==3) && !strcmp(argv[1],"--text")) test_text(argc==3 ? argv[2] : NULL);
        else if (argc==2 && !strcmp(argv[1],"--redraw")) redraw_benchmark(true);
        else if (argc==2 && !strcmp(argv[1],"--redraw-check")) redraw_benchmark(false);
        else if (argc==2 && (!strcmp(argv[1],"--damage") || !strcmp(argv[1],"--damage-check"))) {
            damage_test();
            damage_grid();
            damage_benchmark(!strcmp(argv[1],"--damage"));
        }
        else if (argc==2) preview(argv[1]);
        sg_shutdown();
    }
    return 0;
}
