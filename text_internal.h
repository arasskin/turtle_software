#ifndef TEXT_INTERNAL_H
#define TEXT_INTERNAL_H
#include "text.h"
#include <stdint.h>

typedef struct {
    size_t start, end;
    float left, right;
    bool rtl;
} TextCell;

typedef struct {
    void *native;
    uint64_t key;
    float size;
} TextFace;

typedef struct {
    float x, y, w, h;
} TextInk;

typedef struct {
    size_t refs;
    void *native;
    uint64_t key;
} TextFonts;

typedef struct TextRecord {
    TextLine line;  // first, so a public line can be retained without its system
    struct TextRecord *next;
    size_t refs;
    bool used;
    uint64_t hash;
    float size;
    const char *requested_font;
    TextFonts *fonts;
    TextCell *cells;
    size_t cell_count;
    TextRun *runs;
    TextFace *faces;
    TextGlyph *glyphs;
    TextInk *ink;
    char bytes[];
} TextRecord;

uint64_t text_hash(uint64_t hash, const void *bytes, size_t length);
bool text_platform_fonts(TextFonts *fonts, const TextFontData *data, size_t count);
void text_platform_destroy(TextFonts *fonts);
bool text_platform_shape(TextRecord *record);
void text_platform_free(TextRecord *record);
// Bottom-up font coordinates for the glyph's baseline within the bitmap.
// The output has top-down rows, one channel or four straight RGBA channels.
bool text_platform_raster(TextFace face, unsigned glyph, bool color, float scale,
                          float x, float y, unsigned width, unsigned height, unsigned char *pixels);
#endif
