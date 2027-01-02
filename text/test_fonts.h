#ifndef TEXT_TEST_FONTS_H
#define TEXT_TEST_FONTS_H
#include "../text.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef TEXT_FONT_DIR
#define TEXT_TEST_FACE "DejaVuSans"
static TextSystem *text_test_system(void) {
    const char *paths[]={TEXT_FONT_DIR "DejaVuSans.ttf",TEXT_FONT_DIR "DejaVuSerif.ttf"};
    TextFontData fonts[2];
    for (int i=0;i<2;i++) {
        FILE *file=fopen(paths[i],"rb");
        assert(file && !fseek(file,0,SEEK_END));
        long size=ftell(file);
        assert(size>0);
        rewind(file);
        void *bytes=malloc((size_t)size);
        assert(bytes && fread(bytes,1,(size_t)size,file)==(size_t)size);
        fclose(file);
        fonts[i]=(TextFontData){bytes,(size_t)size};
    }
    TextSystem *s=text_create_with_fonts(fonts,2);
    for (int i=0;i<2;i++) free((void *)fonts[i].bytes);
    assert(s);
    return s;
}
#else
#define TEXT_TEST_FACE "HelveticaNeue-Medium"
#define text_test_system text_create
#endif
#endif
