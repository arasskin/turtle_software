#include "canvas_renderer.h"
#include "text_canvas.h"
#include "text_internal.h"
#include <math.h>
#include <stdlib.h>

static CanvasTile text_tile(TextPaint paint, TextFace font, unsigned glyph, bool color,
                            float scale, unsigned phase, float x, float y, unsigned w, unsigned h) {
    uint64_t key=text_hash(font.key,&glyph,sizeof glyph);
    key=text_hash(key,&scale,sizeof scale);
    key=text_hash(key,&phase,sizeof phase) | (UINT64_C(1)<<63);
    CanvasTile tile=canvas_renderer_find(paint.renderer,key);
    if (tile.id) return tile;
    unsigned char *pixels=calloc((size_t)w*h,color ? 4 : 1);
    if (!pixels) return tile;
    if (text_platform_raster(font,glyph,color,scale,x,y,w,h,pixels)) {
        CanvasBitmap b={key,color ? CANVAS_RGBA8 : CANVAS_ALPHA8,w,h,pixels};
        tile=canvas_renderer_cache(paint.renderer,b);
    }
    free(pixels);
    return tile;
}

bool text_draw(Canvas c, const TextLine *line, TextPaint paint) {
    if (!line || !paint.renderer || !c.frame || c.frame->failed) return false;
    const TextRecord *r=(const TextRecord *)line;
    CanvasSpace s=canvas_space(c);
    if (paint.scale==0) paint.scale=1;
    float scale=paint.scale*s.scale;
    if (!(scale>0) || !isfinite(scale) || !isfinite(paint.x) || !isfinite(paint.baseline))
        return false;
    for (size_t i=0;i<line->run_count;i++) {
        const TextRun *run=&line->runs[i];
        for (size_t j=0;j<run->count;j++) {
            const TextGlyph *g=&run->glyphs[j];
            TextInk b=r->ink[g-r->glyphs];
            if (b.w<=0 || b.h<=0) continue;
            // Four horizontal raster phases. Snap in destination pixels so
            // a translated canvas and an equivalent local origin agree.
            float x=(paint.x+g->x)*scale+s.x*paint.scale;
            float y=(paint.baseline+g->y)*scale+s.y*paint.scale;
            x=roundf(x*4)*0.25f;
            y=roundf(y);
            float base=floorf(x), fraction=x-base;
            float left=floorf(b.x*scale+fraction)-1;
            float top=ceilf((b.y+b.h)*scale)+1;
            float w=ceilf((b.x+b.w)*scale+fraction)+1-left;
            float h=top-floorf(b.y*scale)+1;
            if (!(w>0 && h>0 && w<=4096 && h<=4096)) goto fail;
            CanvasRect rect={(base+left-s.x*paint.scale)/scale,(y-top-s.y*paint.scale)/scale,
                             w/scale,h/scale};
            if (s.clipped) {
                CanvasRect visible=canvas_visible(c,canvas_transform(c,rect));
                if (!visible.w || !visible.h) continue;
            }
            CanvasTile tile=text_tile(paint,r->faces[i],g->id,run->color,scale,
                (unsigned)(fraction*4),fraction-left,h-top,(unsigned)w,(unsigned)h);
            if (!tile.id) goto fail;
            if (run->color) canvas_image(c,rect,tile);
            else canvas_mask(c,rect,tile,paint.colors && g->index<line->length
                             ? paint.colors[g->index] : paint.color);
            if (c.frame->failed) return false;
        }
    }
    return true;
fail:
    c.frame->failed=true;
    return false;
}
