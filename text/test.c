#include "text_internal.h"
#include "test_fonts.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const TextLine *shape(TextSystem *s, const char *str) {
    const TextLine *l=text_shape(s,(TextStyle){.string=str,.font=TEXT_TEST_FACE,.size=24});
    if (!l) fprintf(stderr,"Unable to shape %s\n",str);
    assert(l && l->length==strlen(str) && !strcmp(l->string,str));
    return l;
}

static void test_lifetime(void) {
    TextSystem *s=text_test_system();
    char bytes[]="office!";
    char font[]=TEXT_TEST_FACE;
    TextStyle style={.string=bytes,.length=6,.font=font,.size=24};
    const TextLine *l=text_retain(text_shape(s,style));
    assert(l && l->length==6 && l->string!=bytes && !strcmp(l->string,"office"));
    bytes[0]='x';
    font[0]='?';
    assert(shape(s,"office")==l);
    assert(text_shape(s,(TextStyle){.string="office",.size=14})!=l);
    assert(text_shape(s,(TextStyle){.string="office",.size=24,.font="Menlo"})!=l);
    for (int i=0;i<1000;i++) {
        char b[32];
        snprintf(b,sizeof b,"line %d",i);
        shape(s,b);
    }
    text_end_frame(s);
    assert(shape(s,"office")==l);
    text_end_frame(s);
    text_end_frame(s); // unseen for a whole frame
    assert(shape(s,"office")!=l); // the original is still retained
    text_destroy(s);
    assert(l->width>0 && text_index_at(l,l->width)==6 && !strcmp(l->string,"office"));
    assert(!strcmp(l->runs[0].font,TEXT_TEST_FACE));
    text_release(l);
}

static void test_geometry(void) {
    TextSystem *s=text_test_system();
    const TextLine *empty=shape(s,"");
    assert(!empty->width && empty->height>0 && !text_index_at(empty,1));
    assert(!text_shape(s,(TextStyle){.string="abc\nxyz",.size=16}));
    assert(!text_shape(s,(TextStyle){.string="abc\r",.size=16}));
    assert(!text_shape(s,(TextStyle){.string="\xff",.size=16}));
    assert(!text_shape(s,(TextStyle){.string="a",.size=NAN}));
    const TextLine *l=shape(s,"office");
    for (size_t i=0;i<=6;i++) {
        float x=text_position_at(l,i);
        assert(text_index_at(l,x)==i);
        if (i) assert(x>text_position_at(l,i-1));
    }
    assert(l->height>=l->ascent+l->descent-0.001f);
    TextSpan span;
    assert(text_selection(l,4,2,&span,1)==1);
    assert(span.x==text_position_at(l,2) && span.x+span.width==text_position_at(l,4));
    assert(!text_selection(l,3,3,NULL,0));
    for (int i=0;i<3;i++) {
        const char *strings[]={"e\xcc\x81","👩‍💻","🇮🇹"};
        l=shape(s,strings[i]);
        assert(text_index_at(l,l->width*0.25f)==0);
        assert(text_index_at(l,l->width*0.75f)==l->length);
        assert(text_position_at(l,1)==0);
        assert(text_selection(l,0,1,&span,1)==1 && fabsf(span.width-l->width)<0.01);
#ifndef TEXT_FONT_DIR
        if (i) assert(l->run_count==1 && l->runs[0].color);
#endif
    }
    l=shape(s,"سلام");
    assert(text_index_at(l,-1)==l->length && text_index_at(l,l->width+1)==0);
    l=shape(s,"abc אבג");
    TextSpan a[2];
    assert(text_selection(l,0,6,a,2)==2);
    assert(a[0].x==0 && a[0].width<a[1].x);
    assert(text_selection(l,0,6,&span,1)==2 && span.width==a[0].width);
    assert(text_selection(l,0,l->length,NULL,0)==1);
    TextHit left=text_hit_at(l,a[0].width-0.01f), right=text_hit_at(l,l->width);
    assert(left.index==4 && right.index==4 && left.x!=right.x);
    const char *cases[]={"a\tb", "Hello, 世界", "नमस्ते", "لا", "a\u200bb",
        "abc 👨‍👩‍👧‍👦 😊", "🏃🏽‍♀️", "مرحبا abc 123", "\xE2\x80\x8F", "Áá", "abc   "};
    for (size_t i=0;i<sizeof cases/sizeof cases[0];i++) shape(s,cases[i]);
    text_destroy(s);
}

static void test_raster(void) {
    TextSystem *s=text_test_system();
    const TextLine *line=text_retain(shape(s,"A"));
#ifdef TEXT_FONT_DIR
    const TextLine *mixed=text_shape(s,(TextStyle){.string="a سلام",.size=24,.font="DejaVuSerif"});
    assert(mixed && mixed->run_count>=2);
    assert(!strcmp(mixed->runs[0].font,"DejaVuSerif"));
#ifdef TEXT_PORTABLE
    assert(!strcmp(mixed->runs[mixed->run_count-1].font,"DejaVuSans"));
    assert(shape(s,"office")->runs[0].count<6);
    assert(!text_create());
#endif
#endif
    text_destroy(s);
    const TextRecord *record=(const TextRecord *)line;
    unsigned char mask[64*64]={0};
    assert(text_platform_raster(record->faces[0],line->runs[0].glyphs[0].id,false,
                                2,8.25f,16,64,64,mask));
    unsigned filled=0;
    for (int i=0;i<64*64;i++) {
        if (mask[i]) {
            assert(i/64<=48 && i/64>3 && i%64>=6 && i%64<60);
            ++filled;
        }
    }
    assert(filled>150);
    printf("A at 2x, %u pixels, advance %.4f\n",filled,line->width);
    text_release(line);
}

int main(void) {
    assert(!text_create_with_fonts(NULL,1));
    assert(!text_create_with_fonts(&(TextFontData){"bad",3},1));
    test_raster();
    test_lifetime();
    test_geometry();
    return 0;
}
