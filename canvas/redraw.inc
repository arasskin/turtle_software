// Compare strategies for a moving popup on the preview. This benchmark owns
// its targets, so loading the previous frame is valid even without a swapchain.
#include <mach/mach_time.h>

enum { RedrawAll, ReplayPanel, SamplePanel, ModeCount };
typedef struct {
    CanvasRenderer *renderer;
    PreviewText text;
    GenesisSurface *chart, *panel, *target;
    CanvasTile gradient;
    CanvasFrame recorded;
    PreviewStorage frozen, scratch;
    int scale;
} RedrawTest;

static void redraw_init(RedrawTest *t, int scale) {
    t->renderer=canvas_renderer_create((CanvasRendererConfig){0});
    t->scale=scale;
    t->text=(PreviewText){text_test_system(),t->renderer,scale};
    GenesisSurfaceConfig size={896*scale,576*scale,0};
    t->target=genesis_surface_create(size);
    t->panel=genesis_surface_create(size);
    t->chart=genesis_surface_create((GenesisSurfaceConfig){640,192,0});
    assert(t->renderer && t->target && t->panel && t->chart);
    t->gradient=preview_assets(t->renderer,t->chart);
    Canvas c=canvas_begin(&t->recorded,preview_buffers(&t->frozen));
    preview_panel(t->text,c,t->chart,t->gradient);
    text_end_frame(t->text.system);
    assert(canvas_renderer_prepare(t->renderer,&t->recorded,896,576));
    begin(t->panel);
    assert(canvas_renderer_draw(t->renderer));
    genesis_surface_end_pass(t->panel);
    sg_commit();
}

static void redraw_free(RedrawTest *t) {
    genesis_surface_destroy(t->chart);
    genesis_surface_destroy(t->panel);
    genesis_surface_destroy(t->target);
    text_destroy(t->text.system);
    canvas_renderer_destroy(t->renderer);
}

// Copy just the used prefix so the popup can be appended to a fresh list.
// The static panel has no spaces or markers and uses only the base layer.
static void redraw_record(RedrawTest *t, CanvasFrame *f, int mode, int dx) {
    CanvasBuffers b=preview_buffers(&t->scratch);
    Canvas c=canvas_begin(f,b);
    if (mode==RedrawAll) {
        preview_panel(t->text,c,t->chart,t->gradient);
    } else if (mode==ReplayPanel) {
        *f=t->recorded;
        assert(f->layer_count==1 && f->range_count==1 && !f->space_count && !f->marker_count);
        f->buffers=b;
        *b.layers=t->frozen.layers[0];
        *b.ranges=t->frozen.ranges[0];
        memcpy(b.commands,t->frozen.commands,f->command_count*sizeof *b.commands);
        memcpy(b.styles,t->frozen.styles,f->style_count*sizeof *b.styles);
    } else {
        canvas_texture(c,(CanvasRect){0,0,896,576},t->panel->texture.id);
    }
    preview_popup(t->text,c,dx);
    text_end_frame(t->text.system);
}

typedef struct { double build, cpu, gpu; } RedrawTime;

static RedrawTime redraw_once(RedrawTest *t, int mode, bool partial, int last, int dx) {
    CanvasFrame f;
    uint64_t start=clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    redraw_record(t,&f,mode,dx);
    uint64_t built=clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    assert(canvas_renderer_prepare(t->renderer,&f,896,576));
    if (partial) {
        sg_begin_pass(&(sg_pass){.attachments.colors[0]=t->target->color,
            .action.colors[0]={.load_action=SG_LOADACTION_LOAD,.store_action=SG_STOREACTION_STORE}});
        // Union of previous and current popup bounds, including 3 sigma of
        // shadow on all sides. The first primitive covers the region opaquely.
        int lo=last<dx ? last : dx;
        int scale=t->scale;
        sg_apply_scissor_rect((479+lo)*scale,200*scale,(122+abs(last-dx))*scale,65*scale,true);
    } else begin(t->target);
    assert(canvas_renderer_draw(t->renderer));
    genesis_surface_end_pass(t->target);
    // Benchmark-only access to the pinned Sokol implementation, to time the
    // exact submitted command buffer. No changes to Sokol or the renderer.
    id<MTLCommandBuffer> cmd=_sg.mtl.cmd_buffer;
    sg_commit();
    uint64_t submitted=clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    [cmd waitUntilCompleted];
    assert(cmd.status==MTLCommandBufferStatusCompleted);
    double gpu=(cmd.GPUEndTime-cmd.GPUStartTime)*1e6;
    assert(gpu>=0);
    return (RedrawTime){(built-start)/1e3,(submitted-start)/1e3,gpu};
}

static void redraw_verify(RedrawTest *t) {
    const int offsets[]={-120,-112,40,20,20,-118};
    enum { Steps=sizeof offsets/sizeof *offsets };
    id<MTLBuffer> references[Steps];
    for (int i=0;i<Steps;i++) {
        redraw_once(t,RedrawAll,false,0,offsets[i]);
        references[i]=readback(t->target);
    }
    for (int mode=0;mode<ModeCount;mode++) for (int i=0;i<Steps;i++) {
        redraw_once(t,mode,i!=0,i ? offsets[i-1] : 0,offsets[i]);
        id<MTLBuffer> current=readback(t->target);
        if (memcmp(current.contents,references[i].contents,current.length)) {
            fprintf(stderr,"pixel mismatch at scale %d, mode %d, step %d\n",t->scale,mode,i);
            abort();
        }
    }
}

static int redraw_compare(const void *a, const void *b) {
    double x=*(const double *)a, y=*(const double *)b;
    return (x>y)-(x<y);
}

static void redraw_benchmark(bool paced) {
    const char *names[]={"rebuild","commands","texture"};
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    enum { Warmup=12, Samples=60, Variants=ModeCount*2 };
    puts("scale,trial,mode,partial,build_cpu_us,submit_cpu_us,gpu_us,gpu_p95_us,draws,instance_bytes");
    for (int scale=1;scale<=2;scale++) @autoreleasepool {
        RedrawTest t={0};
        redraw_init(&t,scale);
        redraw_verify(&t);
        for (int round=0;round<(paced ? 3 : 1);round++) for (int k=0;k<Variants;k++) {
            int v=(k+round*2)%Variants;
            int mode=v%ModeCount, last=0;
            bool partial=v>=ModeCount;
            double build[Samples], cpu[Samples], gpu[Samples];
            uint64_t base=mach_absolute_time();
            for (int i=0;i<Warmup+Samples;i++) @autoreleasepool {
                if (paced) mach_wait_until(base+(uint64_t)i*1000000000*tb.denom/(60*tb.numer));
                int dx=(int)roundf(100*sinf(i*0.104719755f));
                RedrawTime sample=redraw_once(&t,mode,partial && i!=0,last,dx);
                last=dx;
                if (i>=Warmup) {
                    build[i-Warmup]=sample.build;
                    cpu[i-Warmup]=sample.cpu;
                    gpu[i-Warmup]=sample.gpu;
                }
            }
            qsort(build,Samples,sizeof(double),redraw_compare);
            qsort(cpu,Samples,sizeof(double),redraw_compare);
            qsort(gpu,Samples,sizeof(double),redraw_compare);
            sg_frame_stats stats=sg_query_stats().prev_frame;
            assert(!stats.num_update_image);
            printf("%d,%d,%s,%d,%.2f,%.2f,%.2f,%.2f,%u,%u\n",scale,round,names[mode],partial,
                build[Samples/2],cpu[Samples/2],gpu[Samples/2],gpu[56],stats.num_draw,stats.size_append_buffer);
            fflush(stdout);
        }
        redraw_free(&t);
    }
}
