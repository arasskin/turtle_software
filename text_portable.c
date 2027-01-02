#include "text_internal.h"
#include <SheenBidi.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ot.h>
#include <utf8proc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// All face state stays on the recording thread. FreeType is used only for
// rasterization and coverage. Changing its pixel size cannot affect shaping.
typedef struct {
    hb_blob_t *bytes;
    hb_font_t *font;
    FT_Face face;
    const char *name;
    uint64_t key;
} TextFont;

typedef struct {
    FT_Library library;
    size_t count;
    TextFont fonts[];
} TextCollection;

void text_platform_destroy(TextFonts *fonts) {
    TextCollection *c=fonts->native;
    if (!c) return;
    for (size_t i=0;i<c->count;i++) {
        TextFont *f=c->fonts+i;
        if (f->face) FT_Done_Face(f->face);
        if (f->font) hb_font_destroy(f->font);
        if (f->bytes) hb_blob_destroy(f->bytes);
    }
    if (c->library) FT_Done_FreeType(c->library);
    free(c);
}

bool text_platform_fonts(TextFonts *fonts, const TextFontData *data, size_t count) {
    if (!count || count>(SIZE_MAX-sizeof(TextCollection))/sizeof(TextFont)) return false;
    TextCollection *c=calloc(1,sizeof *c+count*sizeof(TextFont));
    if (!c) return false;
    fonts->native=c;
    if (FT_Init_FreeType(&c->library)) return false;
    c->count=count;
    for (size_t i=0;i<count;i++) {
        TextFont *f=c->fonts+i;
        f->bytes=hb_blob_create_or_fail(data[i].bytes,(unsigned)data[i].length,
                                        HB_MEMORY_MODE_DUPLICATE,NULL,NULL);
        if (!f->bytes || FT_New_Memory_Face(c->library,
            (const FT_Byte *)hb_blob_get_data(f->bytes,NULL),(FT_Long)data[i].length,0,&f->face))
            return false;
        if (!FT_IS_SFNT(f->face) || !FT_IS_SCALABLE(f->face) ||
            FT_Select_Charmap(f->face,FT_ENCODING_UNICODE)) return false;
        f->name=FT_Get_Postscript_Name(f->face);
        if (!f->name) return false;
        hb_face_t *face=hb_face_create(f->bytes,0);
        f->font=hb_font_create(face);
        hb_face_destroy(face);
        if (f->font==hb_font_get_empty()) return false;
        hb_ot_font_set_funcs(f->font);
        f->key=text_hash(fonts->key,data[i].bytes,data[i].length);
    }
    return true;
}

static void text_metrics(TextRecord *r, TextFont *f) {
    FT_Face face=f->face;
    float scale=r->size/face->units_per_EM;
    r->line.ascent=fmaxf(r->line.ascent,face->ascender*scale);
    r->line.descent=fmaxf(r->line.descent,-face->descender*scale);
    r->line.height=fmaxf(r->line.height,fmaxf(face->height*scale,r->line.ascent+r->line.descent));
}

typedef struct {
    size_t byte;
    TextFont *font;
    hb_script_t script;
    bool boundary;
} TextChar;

typedef struct {
    uint32_t *codes;
    TextChar *chars;
    size_t length, capacity, glyphs;
    hb_buffer_t *buffer;
} TextLayout;

static bool text_covers(TextFont *f, const uint32_t *codes, size_t length) {
    for (size_t i=0;i<length;i++) {
        uint32_t u=codes[i];
        if (u==0x200d || u==0x200c || (u>=0xfe00 && u<=0xfe0f)) continue;
        if (!FT_Get_Char_Index(f->face,u)) return false;
    }
    return true;
}

// Track the original byte offset independently of shaping clusters. A single
// cluster may cover several cursor stops, or several glyphs may share a stop.
static bool text_decode(TextRecord *r, TextLayout *l, TextFont *primary) {
    size_t n=r->line.length;
    l->codes=calloc(n,sizeof *l->codes);
    l->chars=calloc(n+1,sizeof *l->chars);
    if (!l->codes || !l->chars) return false;
    int32_t state=0,prev=0;
    for (size_t byte=0;byte<n;) {
        int32_t u;
        utf8proc_ssize_t step=utf8proc_iterate((const uint8_t *)r->bytes+byte,n-byte,&u);
        if (step<=0 || u==11 || u==12 || u==0x85 || u==0x2028 || u==0x2029) return false;
        size_t i=l->length++;
        l->codes[i]=(uint32_t)u;
        l->chars[i].byte=byte;
        l->chars[i].boundary=!i || utf8proc_grapheme_break_stateful(prev,u,&state);
        prev=u;
        byte+=step;
    }
    l->chars[l->length]=(TextChar){.byte=n,.boundary=true};
    TextCollection *c=r->fonts->native;
    for (size_t i=0,end;i<l->length;i=end) {
        end=i+1;
        while (!l->chars[end].boundary) ++end;
        TextFont *font=primary;
        if (c->count>1 && !text_covers(primary,l->codes+i,end-i)) {
            for (size_t k=0;k<c->count;k++) {
                if (text_covers(c->fonts+k,l->codes+i,end-i)) { font=c->fonts+k; break; }
            }
        }
        hb_script_t script=hb_unicode_script(hb_unicode_funcs_get_default(),l->codes[i]);
        if (script==HB_SCRIPT_COMMON || script==HB_SCRIPT_INHERITED)
            script=i ? l->chars[i-1].script : HB_SCRIPT_COMMON;
        for (size_t j=i;j<end;j++) {
            l->chars[j].font=font;
            l->chars[j].script=script;
        }
    }
    return true;
}

static bool text_reserve_glyphs(TextRecord *r, TextLayout *l, size_t count) {
    if (count>SIZE_MAX-l->glyphs) return false;
    size_t needed=l->glyphs+count;
    if (needed<=l->capacity) return true;
    size_t cap=l->capacity ? l->capacity*2 : l->length;
    if (cap<needed) cap=needed;
    if (cap>SIZE_MAX/sizeof(TextGlyph) || cap>SIZE_MAX/sizeof(TextInk)) return false;
    TextGlyph *glyphs=realloc(r->glyphs,cap*sizeof *glyphs);
    if (!glyphs) return false;
    r->glyphs=glyphs;
    TextInk *ink=realloc(r->ink,cap*sizeof *ink);
    if (!ink) return false;
    r->ink=ink;
    l->capacity=cap;
    return true;
}

// Distribute the cluster advance over its graphemes, never its code points.
static void text_cluster(TextRecord *r, TextChar *chars, size_t start, size_t end,
                         bool rtl, float left, float right) {
    size_t first=r->cell_count;
    for (size_t i=start;i<end;) {
        size_t j=i+1;
        while (j<end && !chars[j].boundary) ++j;
        r->cells[r->cell_count++]=(TextCell){.start=chars[i].byte,.end=chars[j].byte,.rtl=rtl};
        i=j;
    }
    size_t count=r->cell_count-first;
    TextCell *cells=r->cells+first;
    for (size_t i=0;rtl && i<count/2;i++) {
        TextCell tmp=cells[i];
        cells[i]=cells[count-1-i];
        cells[count-1-i]=tmp;
    }
    for (size_t i=0;i<count;i++) {
        cells[i].left=i ? cells[i-1].right : left;
        cells[i].right=i+1==count ? right : left+(right-left)*(i+1)/count;
    }
}

static bool text_shape_run(TextRecord *r, TextLayout *l, size_t start, size_t end, bool rtl) {
    TextFont *f=l->chars[start].font;
    hb_buffer_t *b=l->buffer;
    hb_buffer_clear_contents(b);
    hb_buffer_set_direction(b,rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_script(b,l->chars[start].script);
    hb_buffer_set_language(b,hb_language_from_string("und",-1));
    hb_buffer_add_utf32(b,l->codes,(int)l->length,(unsigned)start,(int)(end-start));
    if (!hb_buffer_allocation_successful(b)) return false;
    hb_glyph_info_t *input=hb_buffer_get_glyph_infos(b,NULL);
    for (size_t i=start+1;i<end;i++)
        if (!l->chars[i].boundary) input[i-start].cluster=input[i-start-1].cluster;
    int scale=(int)roundf(r->size*64);
    hb_font_set_scale(f->font,scale,scale);
    if (!hb_shape_full(f->font,b,NULL,0,NULL) || !hb_buffer_allocation_successful(b)) return false;
    unsigned count;
    const hb_glyph_info_t *info=hb_buffer_get_glyph_infos(b,&count);
    const hb_glyph_position_t *pos=hb_buffer_get_glyph_positions(b,NULL);
    if (!count || !pos || !text_reserve_glyphs(r,l,count)) return false;
    size_t run=r->line.run_count++;
    r->runs[run]=(TextRun){.font=f->name,.count=count};
    r->faces[run]=(TextFace){f,text_hash(f->key,&r->size,sizeof r->size),r->size};
    text_metrics(r,f);
    size_t limit=end;
    for (unsigned i=0;i<count;) {
        size_t cluster=info[i].cluster;
        float left=r->line.width;
        do {
            unsigned id=info[i].codepoint;
            float x=r->line.width+pos[i].x_offset/64.f;
            float y=-pos[i].y_offset/64.f;
            r->glyphs[l->glyphs]=(TextGlyph){l->chars[cluster].byte,id,x,y};
            hb_glyph_extents_t box;
            TextInk ink={0};
            if (hb_font_get_glyph_extents(f->font,id,&box)) {
                ink.x=(box.x_bearing+fminf(0,box.width))/64.f;
                ink.y=(box.y_bearing+fminf(0,box.height))/64.f;
                ink.w=fabsf((float)box.width)/64.f;
                ink.h=fabsf((float)box.height)/64.f;
            }
            r->ink[l->glyphs++]=ink;
            r->line.width+=pos[i].x_advance/64.f;
            ++i;
        } while (i<count && info[i].cluster==cluster);
        if (!rtl) limit=i<count ? info[i].cluster : end;
        text_cluster(r,l->chars,cluster,limit,rtl,left,r->line.width);
        if (rtl) limit=cluster;
    }
    return true;
}

static bool text_layout_runs(TextRecord *r, TextLayout *l, SBLineRef line) {
    size_t n=l->length;
    r->cells=calloc(n,sizeof *r->cells);
    r->runs=calloc(n,sizeof *r->runs);
    r->faces=calloc(n,sizeof *r->faces);
    if (!r->cells || !r->runs || !r->faces) return false;
    const SBRun *runs=SBLineGetRunsPtr(line);
    for (size_t k=0;k<SBLineGetRunCount(line);k++) {
        size_t lo=runs[k].offset, hi=lo+runs[k].length;
        bool rtl=(runs[k].level&1)!=0;
        // SheenBidi yields visual runs. Visit font and script fragments in
        // that same order, feeding HarfBuzz logical text in either direction.
        while (lo<hi) {
            size_t start=rtl ? hi-1 : lo, end=start+1;
            TextChar part=l->chars[start];
            while (rtl ? start>lo : end<hi) {
                TextChar next=l->chars[rtl ? start-1 : end];
                if (next.font!=part.font || next.script!=part.script) break;
                if (rtl) --start;
                else ++end;
            }
            if (!text_shape_run(r,l,start,end,rtl)) return false;
            if (rtl) hi=start;
            else lo=end;
        }
    }
    // Growing the glyph array may have moved it.
    r->line.runs=r->runs;
    for (size_t i=0,base=0;i<r->line.run_count;i++) {
        r->runs[i].glyphs=r->glyphs+base;
        base+=r->runs[i].count;
    }
    return true;
}

bool text_platform_shape(TextRecord *r) {
    if (r->size<1.f/64 || r->size>65535) return false;
    TextCollection *c=r->fonts->native;
    TextFont *primary=c->fonts;
    for (size_t i=0;i<c->count;i++)
        if (!strcmp(r->requested_font,c->fonts[i].name)) { primary=c->fonts+i; break; }
    text_metrics(r,primary);
    if (!r->line.length) return true;
    TextLayout l={0};
    bool ok=false;
    if (text_decode(r,&l,primary)) {
        SBCodepointSequence seq={SBStringEncodingUTF32,l.codes,l.length};
        SBAlgorithmRef a=SBAlgorithmCreate(&seq);
        SBParagraphRef p=a ? SBAlgorithmCreateParagraph(a,0,l.length,SBLevelDefaultLTR) : NULL;
        SBLineRef line=p && SBParagraphGetLength(p)==l.length ? SBParagraphCreateLine(p,0,l.length) : NULL;
        l.buffer=hb_buffer_create();
        ok=line && hb_buffer_allocation_successful(l.buffer) && text_layout_runs(r,&l,line);
        hb_buffer_destroy(l.buffer);
        if (line) SBLineRelease(line);
        if (p) SBParagraphRelease(p);
        if (a) SBAlgorithmRelease(a);
    }
    free(l.chars);
    free(l.codes);
    return ok;
}

void text_platform_free(TextRecord *r) {
    (void)r; // The collection owns the face names and native objects.
}

bool text_platform_raster(TextFace face, unsigned glyph, bool color, float scale,
                          float x, float y, unsigned width, unsigned height, unsigned char *pixels) {
    TextFont *font=face.native;
    FT_Face ft=font->face;
    float size=face.size*scale;
    if (color || !(size>0 && size<=65535) ||
        FT_Set_Char_Size(ft,0,(FT_F26Dot6)roundf(size*64),72,72)) return false;
    FT_Vector delta={(FT_Pos)roundf((x-floorf(x))*64),0};
    FT_Set_Transform(ft,NULL,&delta);
    if (FT_Load_Glyph(ft,glyph,FT_LOAD_NO_HINTING|FT_LOAD_NO_BITMAP) ||
        FT_Render_Glyph(ft->glyph,FT_RENDER_MODE_NORMAL)) return false;
    FT_Bitmap b=ft->glyph->bitmap;
    if (b.pixel_mode!=FT_PIXEL_MODE_GRAY) return false;
    int left=(int)floorf(x)+ft->glyph->bitmap_left;
    int top=(int)height-(int)roundf(y)-ft->glyph->bitmap_top;
    for (unsigned row=0;row<b.rows;row++) {
        int dy=top+(int)row;
        if (dy<0 || (unsigned)dy>=height) continue;
        const unsigned char *src=b.buffer+(ptrdiff_t)row*b.pitch;
        for (unsigned col=0;col<b.width;col++) {
            int dx=left+(int)col;
            if (dx>=0 && (unsigned)dx<width) pixels[(size_t)dy*width+dx]=src[col];
        }
    }
    return true;
}
