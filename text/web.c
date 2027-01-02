// The browser supplies only a WebGL2 context. Shaping and glyph rasterization
// run in the same C library as the native portable tests.
#define SOKOL_GLES3
#define SOKOL_GFX_IMPL
#define SOKOL_LOG_IMPL
#include "canvas_renderer.h"
#include "text_canvas.h"
#include "sokol_log.h"
#include "test_fonts.h"
#include <emscripten.h>
#include <emscripten/html5.h>
#include <GLES3/gl3.h>

enum { Width=440, Height=216, Scale=2 };

static void text_web_frame(CanvasRenderer *renderer, const TextLine **lines) {
    CanvasFrame frame;
    Canvas c=canvas_begin(&frame,(CanvasBuffers){
        .commands=(CanvasCommand[128]){0},.command_capacity=128,
        .layers=(CanvasLayer[1]){0},.layer_capacity=1,
        .ranges=(CanvasRange[1]){0},.range_capacity=1,
        .styles=(CanvasStyle[128]){0},.style_capacity=128});
    canvas_fill(c,(CanvasRect){0,0,Width,Height},0xffffff);
    for (int i=0;i<3;i++) {
        const TextLine *line=lines[i];
        float baseline=53+i*66;
        TextSpan spans[2];
        size_t count=text_selection(line,0,i==1 ? 6 : line->length,spans,2);
        assert(count==(i==1 ? 2 : 1));
        for (size_t j=0;j<count;j++)
            canvas_fill(c,(CanvasRect){24+spans[j].x,baseline-33,spans[j].width,42},0xe5e3ff);
        assert(text_draw(c,line,(TextPaint){.renderer=renderer,.x=24,.baseline=baseline,
                                             .scale=Scale,.color=0x22233dff}));
    }
    assert(canvas_renderer_prepare(renderer,&frame,Width,Height));
    sg_begin_pass(&(sg_pass){.swapchain={.width=Width*Scale,.height=Height*Scale,
        .color_format=SG_PIXELFORMAT_RGBA8,.depth_format=SG_PIXELFORMAT_NONE,.sample_count=1}});
    assert(canvas_renderer_draw(renderer));
    sg_end_pass();
    sg_commit();
}

int main(void) {
    EmscriptenWebGLContextAttributes attr;
    emscripten_webgl_init_context_attributes(&attr);
    attr.majorVersion=2;
    attr.antialias=attr.depth=attr.stencil=false;
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx=emscripten_webgl_create_context("#canvas",&attr);
    assert(ctx>0 && emscripten_webgl_make_context_current(ctx)==EMSCRIPTEN_RESULT_SUCCESS);
    sg_setup(&(sg_desc){.logger.func=slog_func});
    CanvasRenderer *renderer=canvas_renderer_create((CanvasRendererConfig){.atlas_size=1024});
    assert(renderer);
    TextSystem *s=text_test_system();
    const char *samples[]={"office · café","abc אבג","سلام"};
    const TextLine *lines[3];
    for (int i=0;i<3;i++) {
        lines[i]=text_retain(text_shape(s,(TextStyle){.string=samples[i],.size=34}));
        assert(lines[i]);
    }
    text_destroy(s);
    for (int pass=0;pass<2;pass++) {
        text_web_frame(renderer,lines);
        assert(sg_query_stats().prev_frame.num_update_image==(pass ? 0u : 1u));
    }
    static unsigned char pixels[Height*Scale][Width*Scale][4];
    glReadPixels(0,0,Width*Scale,Height*Scale,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    assert(glGetError()==GL_NO_ERROR);
    for (int i=0;i<3;i++) {
        unsigned ink=0;
        for (int y=(20+i*66)*Scale;y<(62+i*66)*Scale;y++)
            for (int x=24*Scale;x<(24+lines[i]->width)*Scale;x++)
                if (pixels[Height*Scale-1-y][x][0]<80) ++ink;
        assert(ink>300);
        text_release(lines[i]);
    }
    canvas_renderer_destroy(renderer);
    sg_shutdown();
    EM_ASM({ document.body.dataset.result="passed"; });
    return 0;
}
