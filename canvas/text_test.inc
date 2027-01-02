// Use the same retained geometry both before and after the shaping system
// is destroyed. Repeating the draw should not require another atlas upload.
static void test_text(const char *path) {
    const char *samples[]={"office","cafe\xcc\x81","👩‍💻","abc אבג","سلام"};
    const char *notes[]={"Caret inside fi","Combining accent","One emoji","One range, two spans","Right to left"};
    size_t ends[]={3,6,11,6,4};
#ifdef TEXT_FONT_DIR
    samples[2]="A\xcc\x8a";
    notes[2]="One grapheme";
    ends[2]=3;
#endif
    enum { Rows=5, Width=512, Height=336, Scale=2 };
    const TextLine *lines[Rows];
    TextSystem *system=text_test_system();
    for (int i=0;i<Rows;i++) {
        lines[i]=text_retain(text_shape(system,(TextStyle){
            .string=samples[i],.size=28,.font=TEXT_TEST_FACE}));
        assert(lines[i]);
    }
    text_end_frame(system);
    text_end_frame(system);
    text_destroy(system);

    GenesisSurface *target=genesis_surface_create((GenesisSurfaceConfig){Width*Scale,Height*Scale,0});
    CanvasRenderer *r=canvas_renderer_create((CanvasRendererConfig){.atlas_size=1024});
    assert(target && r);
    PreviewText text={text_test_system(),r,Scale};
    for (int pass=0;pass<2;pass++) {
        PreviewStorage storage;
        CanvasFrame frame;
        Canvas c=canvas_begin(&frame,preview_buffers(&storage));
        canvas_fill(c,(CanvasRect){0,0,Width,Height},0xffffff);
        for (int i=0;i<Rows;i++) {
            const TextLine *line=lines[i];
            float x=36, baseline=51+i*60;
            if (i) canvas_fill(c,(CanvasRect){32,baseline-40,448,1},0xededf5);
            if (!i) {
                float caret=text_position_at(line,ends[i]);
                assert(text_index_at(line,caret)==ends[i]);
                canvas_fill(c,(CanvasRect){x+caret,baseline-27,1,34},0x6354e8);
            } else {
                TextSpan selection[2];
                size_t count=text_selection(line,i==1 ? 3 : 0,ends[i],selection,2);
                assert(count==(i==3 ? 2 : 1));
                for (size_t j=0;j<count;j++) {
                    CanvasRect rect={x+selection[j].x,baseline-28,selection[j].width,36};
                    canvas_fill(c,rect,0xe0ddff);
                }
            }
            assert(text_draw(c,line,(TextPaint){
                .renderer=r,.x=x,.baseline=baseline,.color=0x22233dff,.scale=Scale}));
            label(text,c,notes[i],16,262,baseline-3,0x62647bff,false);
        }
        text_end_frame(text.system);
        assert(canvas_renderer_prepare(r,&frame,Width,Height));
        begin(target);
        assert(canvas_renderer_draw(r));
        genesis_surface_end_pass(target);
        sg_commit();
        assert(sg_query_stats().prev_frame.num_update_image==(pass ? 0u : 1u));
    }
    id<MTLBuffer> __attribute__((objc_precise_lifetime)) buf=readback(target);
    const unsigned char *rgba=buf.contents;
    for (int i=0;i<Rows;i++) {
        int pixels=0;
        for (int y=Scale*(22+i*60);y<Scale*(60+i*60);y++)
            for (int x=Scale*32;x<Scale*220;x++) {
                const unsigned char *p=rgba+4*(y*Width*Scale+x);
                if (lines[i]->runs[0].color ? abs(p[0]-p[2])>55 : p[0]<80) ++pixels;
            }
        assert(pixels>40);
        text_release(lines[i]);
    }
    if (path) save_png(target,path);
    text_destroy(text.system);
    canvas_renderer_destroy(r);
    genesis_surface_destroy(target);
}
