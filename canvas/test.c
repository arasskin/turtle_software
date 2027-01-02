#include "canvas.h"
#include <assert.h>
#include <stddef.h>

static const CanvasRect rect = {0,0,10,10};

static void boundaries(void) {
    CanvasFrame frame;
    CanvasCommand commands[4];
    CanvasMarker markers[8];
    CanvasLayer layers[6];
    CanvasRange runs[12];
    unsigned paint[4], order[8];
    Canvas root = canvas_begin(&frame,(CanvasBuffers){
        .commands=commands,.command_capacity=4,.markers=markers,.marker_capacity=8,
        .layers=layers,.layer_capacity=6,.ranges=runs,.range_capacity=12
    });
    CanvasOutput out = {.paint=paint,.paint_capacity=4,.markers=order,.marker_capacity=8};
    Canvas top = canvas_overlay(root);
    canvas_marker(top,7);
    canvas_marker(root,0);
    canvas_fill(root,rect,1);
    Canvas group = canvas_group(root);
    canvas_marker(root,5);
    canvas_marker(canvas_overlay(group),4);
    canvas_marker(group,1);
    Canvas nested = canvas_group(group);
    canvas_fill(top,rect,4);
    canvas_fill(root,rect,3);
    canvas_marker(root,6);
    canvas_marker(nested,2);
    canvas_fill(nested,rect,2);
    canvas_marker(group,3);
    assert(canvas_end(&frame,&out));
    assert(out.paint_count == 4 && out.marker_count == 8);
    const unsigned locations[] = {0,1,3,4,1,1,3,0};
    for (unsigned i=0; i<4; ++i) assert(commands[paint[i]].value == i+1);
    for (unsigned i=0; i<8; ++i) {
        assert(markers[order[i]].value == i);
        assert(markers[order[i]].command_index == locations[i]);
    }
    out.paint_capacity = 3;
    assert(!canvas_end(&frame,&out) && !out.paint_count && !out.marker_count);
    out.paint_capacity = 4;
    out.marker_capacity = 7;
    assert(!canvas_end(&frame,&out) && !out.paint_count && !out.marker_count);
}

static void transform(void) {
    CanvasFrame frame;
    CanvasCommand commands[3];
    CanvasLayer layer;
    CanvasRange range;
    CanvasSpace spaces[5];
    Canvas root = canvas_begin(&frame,(CanvasBuffers){
        .commands=commands,.command_capacity=3,.layers=&layer,.layer_capacity=1,
        .ranges=&range,.range_capacity=1,.spaces=spaces,.space_capacity=5
    });
    Canvas area = canvas_translate(canvas_scale(root,2),10,20);
    Canvas view = canvas_clip(area,(CanvasRect){1,2,4,3});
    Canvas scrolled = canvas_translate(view,3,-1);
    canvas_fill(scrolled,rect,1);
    canvas_fill(canvas_clip(view,(CanvasRect){5,2,1,1}),rect,2);
    canvas_fill(area,rect,3);
    canvas_fill(root,rect,4);
    unsigned paint[3];
    CanvasOutput out = {.paint=paint,.paint_capacity=3};
    assert(canvas_end(&frame,&out) && out.paint_count == 3 && !out.marker_count);
    assert(commands[0].rect.w==20 && commands[0].rect.h==20);
    CanvasRect r = canvas_command_visible(spaces,commands[0]);
    assert(r.x==26 && r.y==44 && r.w==4 && r.h==6);
    r = commands[1].rect;
    assert(r.x==20 && r.y==40 && r.w==20 && r.h==20);
    r = commands[2].rect;
    assert(r.x==0 && r.y==0 && r.w==10 && r.h==10);
    canvas_translate(root,1,2);
    assert(!canvas_end(&frame,&out) && !out.paint_count);
}

static void limits(void) {
    CanvasFrame frame;
    CanvasLayer layer;
    CanvasRange run;
    CanvasMarker marker;
    unsigned index;
    CanvasBuffers buffers = {.layers=&layer,.layer_capacity=1,.ranges=&run,.range_capacity=1,
                             .markers=&marker,.marker_capacity=1};
    CanvasOutput out = {.markers=&index,.marker_capacity=1};
    Canvas root = canvas_begin(&frame,buffers);
    assert(canvas_end(&frame,&out) && !out.paint_count && !out.marker_count);
    canvas_marker(root,42);
    assert(canvas_end(&frame,&out) && out.marker_count==1 && index==0 && marker.command_index==0);
    canvas_marker(root,43);
    assert(!canvas_end(&frame,&out) && !out.marker_count);
    canvas_fill(canvas_overlay(canvas_begin(&frame,buffers)),rect,1);
    assert(!canvas_end(&frame,&out));
    canvas_group(canvas_begin(&frame,buffers));
    assert(!canvas_end(&frame,&out));
    buffers.markers = NULL;
    canvas_marker(canvas_begin(&frame,buffers),0);
    assert(!canvas_end(&frame,&out));
    canvas_begin(&frame,(CanvasBuffers){0});
    assert(!canvas_end(&frame,&out));
}

// A deep chain must not consume the C call stack. Include empty groups and
// markers on return to exercise both directions of the range links.
static void deep(void) {
    enum { N = 10000 };
    static CanvasLayer layers[N+1];
    static CanvasRange ranges[2*N+1];
    static CanvasMarker markers[N];
    static Canvas parents[N];
    static unsigned order[N];
    CanvasFrame f;
    Canvas c = canvas_begin(&f,(CanvasBuffers){.markers=markers,.marker_capacity=N,.layers=layers,
                            .layer_capacity=N+1,.ranges=ranges,.range_capacity=2*N+1});
    for (unsigned i=0; i<N; ++i) {
        parents[i] = c;
        c = canvas_group(c);
    }
    for (unsigned i=0; i<N; ++i) canvas_marker(parents[i],i);
    CanvasOutput out = {.markers=order,.marker_capacity=N};
    assert(canvas_end(&f,&out) && out.marker_count==N && out.paint_count==0);
    for (unsigned i=0; i<N; ++i) assert(order[i] == N-i-1);
}

static void styles(void) {
    CanvasFrame f;
    CanvasLayer layer;
    CanvasRange run;
    CanvasSpace space;
    CanvasCommand commands[3];
    CanvasStyle styles[2];
    CanvasBuffers storage={.commands=commands,.command_capacity=3,.styles=styles,.style_capacity=2,
        .layers=&layer,.layer_capacity=1,.ranges=&run,.range_capacity=1,.spaces=&space,.space_capacity=1};
    Canvas c=canvas_clip(canvas_begin(&f,storage),(CanvasRect){11,0,10,10});
    canvas_quad(c,rect,(CanvasQuad){.fill=0x112233ff});
    assert(!f.command_count && !f.style_count);
    // The shadow reaches into the clip even though its caster does not.
    canvas_shadow(c,rect,(CanvasShadow){.color=0xff,.sigma=2});
    canvas_mask(c,(CanvasRect){9,1,8,8},(CanvasTile){3},0x998877ff);
    assert(!f.failed && f.command_count==2 && f.style_count==2);
    assert(commands[0].kind==CANVAS_SHADOW && styles[commands[0].value].shadow.sigma==2);
    assert(commands[1].kind==CANVAS_MASK && styles[commands[1].value].mask.tile.id==3);
    canvas_quad(c,(CanvasRect){12,0,8,8},(CanvasQuad){0});
    unsigned paint[3];
    CanvasOutput out={.paint=paint,.paint_capacity=3};
    assert(f.failed && !canvas_end(&f,&out) && !out.paint_count);
    c=canvas_begin(&f,storage);
    canvas_shadow(c,rect,(CanvasShadow){.sigma=-1});
    assert(f.failed);
    storage.styles=NULL;
    canvas_begin(&f,storage);
    assert(f.failed);
}

static void growing(void) {
    CanvasStorage storage=canvas_storage_create();
    CanvasFrame f;
    Canvas root=canvas_begin_growing(&f,&storage);
    canvas_fill(root,rect,1);
    unsigned cap=f.buffers.command_capacity;
    assert(cap>0);
    for (unsigned i=1;i<cap;++i) canvas_fill(root,rect,1);
    // A borrowed input rectangle must survive this particular append.
    canvas_record_fill(&root,&f.buffers.commands[0].rect,2);
    assert(!f.failed && f.command_count==cap+1 && f.buffers.commands[cap].rect.w==10);
    CanvasCommand *grown=f.buffers.commands;
    root=canvas_begin_growing(&f,&storage);
    assert(!f.command_count && grown==f.buffers.commands);
    canvas_fill(root,rect,3);
    assert(!f.failed && f.buffers.commands[0].value==3);
    canvas_storage_free(&storage);
}

int main(void) {
    growing();
    styles();
    boundaries();
    transform();
    limits();
    deep();
    return 0;
}
