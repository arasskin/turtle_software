// Drive the same persistent surface through both full and incremental rendering.
static uint64_t surface_revision(unsigned view, void *context) {
    const GenesisSurface *surface=context;
    return surface->texture.id==view ? surface->content_version : 0;
}

static void damage_test(void) {
    CanvasRenderer *r=canvas_renderer_create((CanvasRendererConfig){.capacity=1,.atlas_size=16});
    GenesisSurface *s=genesis_surface_create((GenesisSurfaceConfig){256,128,0});
    GenesisSurface *ref=genesis_surface_create((GenesisSurfaceConfig){256,128,0});
    GenesisSurface *child=genesis_surface_create((GenesisSurfaceConfig){16,16,0});
    assert(r && s && ref && child);
    CanvasHistory h;
    canvas_history_init(&h,r);
    assert(!child->content_version && !s->content_version);
    for (int i=0;i<21;i++) @autoreleasepool {
        if (i==0 || i==11 || i==13) {
            float v=i==0 ? 0 : i==11 ? 0.5f : 1;
            sg_begin_pass(&(sg_pass){.attachments.colors[0]=child->color,
                .action.colors[0]={.load_action=SG_LOADACTION_CLEAR,.clear_value={v,0,1,1}}});
            genesis_surface_end_pass(child);
            sg_commit();
            assert(child->content_version==(i==0 ? 1u : i==11 ? 2u : 3u));
        }
        PreviewStorage storage;
        CanvasSpace spaces[4];
        CanvasMarker markers[2];
        CanvasBuffers b=preview_buffers(&storage);
        b.spaces=spaces; b.space_capacity=4;
        b.markers=markers; b.marker_capacity=2;
        CanvasFrame f;
        Canvas c=canvas_begin(&f,b);
        canvas_marker(c,(unsigned)i);
        if (i>=1 && i<=15) {
            if (i==4) canvas_fill(c,(CanvasRect){4,4,2,2},0x110033);
            Canvas left=canvas_clip(c,(CanvasRect){i<6 ? 10.25f : 14.75f,2,45,54});
            if (i>=7) left=canvas_scale(left,1.3f);
            Canvas front=i>=8 ? canvas_group(canvas_overlay(left)) : left;
            canvas_quad(front,(CanvasRect){4,8,25,18},(CanvasQuad){
                .fill=i<3 ? 0xff114488 : 0x2222aa88,.radii={4,4,4,4}});
            canvas_quad(c,(CanvasRect){18,12,25,27},(CanvasQuad){.fill=0x99ff5599});
            canvas_shadow(c,(CanvasRect){50.25f,26.5f,12,12},(CanvasShadow){
                .color=0x33333388,.sigma=i>=9 ? 4.5f : 1.5f});
            canvas_texture(c,(CanvasRect){88,2,30,30},child->texture.id);
        }
        if (i==18) {
            // Another producer overwrote the same target outside our history.
            sg_begin_pass(&(sg_pass){.attachments.colors[0]=s->color,
                .action.colors[0]={.load_action=SG_LOADACTION_CLEAR,.clear_value={1,0,0,1}}});
            genesis_surface_end_pass(s);
            sg_commit();
        }
        if (i==19) canvas_fill(c,(CanvasRect){0,0,8,8},0x112233);
        float width=i==20 ? 120 : 128;
        CanvasDamage d;
        if (i==3) {
            // A failed frame must leave the last successful snapshot intact.
            f.failed=true;
            assert(!canvas_damage_plan(&h,s,&f,width,64,surface_revision,child,&d));
            f.failed=false;
        }
        assert(canvas_damage_plan(&h,s,&f,width,64,i==13 ? NULL : surface_revision,child,&d));
        if (i==0 || i==18 || i==20) assert(d.w==256 && d.h==128);
        if (i==2 || i==10 || i==12 || i==15 || i==17) assert(!d.w);
        if (i==4 || i==5) assert(d.w<=6 && d.h<=6);
        if (i==11 || i==13) assert(d.x==175 && d.w==62);
        if (i==19) continue; // Discard the plan without rendering.
        uint64_t before=s->content_version;
        assert(canvas_damage_render(&h,s,d));
        assert(s->content_version==before+(d.w!=0));
        if (d.w) sg_commit();
        canvas_damage_accept(&h);
        assert(canvas_renderer_prepare(r,&f,width,64));
        begin(ref);
        assert(canvas_renderer_draw(r));
        genesis_surface_end_pass(ref);
        sg_commit();
        id<MTLBuffer> a=readback(s), b2=readback(ref);
        if (memcmp(a.contents,b2.contents,a.length)) {
            fprintf(stderr,"incremental mismatch at step %d, scissor %d %d %d %d\n",i,d.x,d.y,d.w,d.h);
            abort();
        }
    }
    canvas_history_free(&h);
    genesis_surface_destroy(child);
    genesis_surface_destroy(ref);
    genesis_surface_destroy(s);
    canvas_renderer_destroy(r);
}

static RedrawTime damage_once(RedrawTest *t, CanvasHistory *h, int dx, double *plan_us, double *percent) {
    CanvasFrame f;
    uint64_t start=clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    redraw_record(t,&f,RedrawAll,dx);
    uint64_t built=clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    CanvasDamage d;
    assert(canvas_damage_plan(h,t->target,&f,896,576,surface_revision,t->chart,&d));
    uint64_t packed=clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    *plan_us=(packed-built)/1e3;
    *percent=100.0*d.w*d.h/t->target->width/t->target->height;
    assert(canvas_damage_render(h,t->target,d));
    id<MTLCommandBuffer> cmd=_sg.mtl.cmd_buffer;
    if (d.w) sg_commit();
    else assert(!cmd);
    uint64_t submitted=clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    if (d.w) {
        [cmd waitUntilCompleted];
        assert(cmd.status==MTLCommandBufferStatusCompleted);
    }
    canvas_damage_accept(h);
    return (RedrawTime){(built-start)/1e3,(submitted-start)/1e3,
        d.w ? (cmd.GPUEndTime-cmd.GPUStartTime)*1e6 : 0};
}

static void damage_benchmark(bool paced) {
    const char *names[]={"full","manual","auto"};
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    enum { Warmup=12, Samples=60 };
    puts("scale,trial,mode,cpu_us,gpu_us,pack_and_compare_us,area_percent");
    for (int scale=1;scale<=2;scale++) @autoreleasepool {
        RedrawTest t={0};
        redraw_init(&t,scale);
        CanvasHistory history;
        canvas_history_init(&history,t.renderer);
        GenesisSurface *reference_target=genesis_surface_create((GenesisSurfaceConfig){
            t.target->width,t.target->height,0});
        assert(reference_target);
        int offsets[]={-120,-112,40,20,20,-118};
        for (unsigned i=0;i<sizeof offsets/sizeof *offsets;++i) @autoreleasepool {
            double plan, percent;
            damage_once(&t,&history,offsets[i],&plan,&percent);
            if (i==4) assert(percent==0);
            else assert(i==0 ? percent==100 : (percent>0 && percent<5));
            id<MTLBuffer> current=readback(t.target);
            // Reference rendering must leave the tracked target untouched.
            GenesisSurface *saved=t.target;
            t.target=reference_target;
            redraw_once(&t,RedrawAll,false,0,offsets[i]);
            id<MTLBuffer> reference=readback(t.target);
            t.target=saved;
            assert(!memcmp(current.contents,reference.contents,current.length));
        }
        genesis_surface_destroy(reference_target);
        for (int round=0;round<(paced ? 3 : 1);round++) for (int k=0;k<3;k++) {
            int mode=(k+round)%3, last=0;
            history.previous.target=0;
            double gpu[Samples],cpu[Samples],plan[Samples]={0},area[Samples]={0};
            uint64_t base=mach_absolute_time();
            for (int i=0;i<Warmup+Samples;i++) @autoreleasepool {
                if (paced) mach_wait_until(base+(uint64_t)i*1000000000*tb.denom/(60*tb.numer));
                int dx=(int)roundf(100*sinf(i*0.104719755f));
                double cost=0,coverage=100;
                RedrawTime sample;
                if (mode==2) sample=damage_once(&t,&history,dx,&cost,&coverage);
                else {
                    sample=redraw_once(&t,RedrawAll,mode==1 && i!=0,last,dx);
                    if (mode==1) coverage=100.0*(122+abs(last-dx))*65/(896*576);
                }
                last=dx;
                if (i>=Warmup) {
                    gpu[i-Warmup]=sample.gpu;
                    cpu[i-Warmup]=sample.cpu;
                    plan[i-Warmup]=cost;
                    area[i-Warmup]=coverage;
                }
            }
            qsort(gpu,Samples,sizeof(double),redraw_compare);
            qsort(cpu,Samples,sizeof(double),redraw_compare);
            qsort(plan,Samples,sizeof(double),redraw_compare);
            qsort(area,Samples,sizeof(double),redraw_compare);
            printf("%d,%d,%s,%.2f,%.2f,%.2f,%.2f\n",scale,round,names[mode],cpu[Samples/2],
                   gpu[Samples/2],plan[Samples/2],area[Samples/2]);
            fflush(stdout);
        }
        canvas_history_free(&history);
        redraw_free(&t);
    }
}


// Compare the identical renderer packing pass with and without a snapshot.
// Alternate the color of one cell. Timings exclude recording and GPU calls.
static void damage_grid(void) {
    enum { N=4096, Repeats=300 };
    CanvasRenderer *r=canvas_renderer_create((CanvasRendererConfig){.capacity=N,.atlas_size=16});
    GenesisSurface *s=genesis_surface_create((GenesisSurfaceConfig){1024,1024,0});
    assert(r && s);
    CanvasHistory history;
    canvas_history_init(&history,r);
    CanvasCommand *commands=calloc(N,sizeof *commands);
    CanvasLayer layer;
    CanvasRange run;
    CanvasFrame f;
    Canvas c=canvas_begin(&f,(CanvasBuffers){.commands=commands,.command_capacity=N,
        .layers=&layer,.layer_capacity=1,.ranges=&run,.range_capacity=1});
    for (int i=0;i<N;i++) canvas_fill(c,(CanvasRect){(i%64)*16,(i/64)*16,14,14},0x123456);
    assert(f.command_count==N);
    double times[2][Repeats];
    for (int i=-32;i<Repeats;i++) {
        commands[N/2+1].value^=1;
        for (int k=0;k<2;k++) {
            int diff=(i+k+32)%2;
            unsigned count;
            CanvasDamage d;
            uint64_t a=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            if (diff) {
                assert(canvas_damage_plan(&history,s,&f,1024,1024,NULL,NULL,&d));
                canvas_damage_accept(&history);
            } else assert(canvas_renderer_pack(r,&f,1024,1024,&count));
            uint64_t b=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            if (diff && i>=0) assert(d.w==16 && d.h==16);
            if (!diff) assert(count==N);
            if (i>=0) times[diff][i]=(b-a)/1e3;
        }
    }
    for (int i=0;i<2;i++) qsort(times[i],Repeats,sizeof(double),redraw_compare);
    fprintf(stderr,"%d cells: %.2f us pack, %.2f us pack + diff, %zu bytes history\n",
            N,times[0][Repeats/2],times[1][Repeats/2],N*(sizeof(CanvasInstance)+2*sizeof(CanvasSource)));
    free(commands);
    canvas_history_free(&history);
    genesis_surface_destroy(s);
    canvas_renderer_destroy(r);
}
