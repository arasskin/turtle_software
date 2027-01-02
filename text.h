#ifndef TEXT_H
#define TEXT_H
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TextSystem TextSystem;
typedef struct {
    const void *bytes; // one OpenType or TrueType font
    size_t length;
} TextFontData;

typedef struct {
    const char *string; // UTF-8, single line
    size_t length;      // bytes, zero uses strlen
    const char *font;   // PostScript name, NULL selects the default face
    float size;         // logical points
} TextStyle;

typedef struct {
    size_t index;       // UTF-8 byte offset, in visual glyph order
    unsigned id;
    float x, y;         // relative to the baseline, positive y down
} TextGlyph;

typedef struct {
    const char *font;   // actual face after fallback
    const TextGlyph *glyphs;
    size_t count;
    bool color;
} TextRun;

typedef struct {
    const char *string;
    size_t length;
    float width, height, ascent, descent;
    const TextRun *runs;
    size_t run_count;
} TextLine;

typedef struct { size_t index; float x; } TextHit;
typedef struct { float x, width; } TextSpan;

// Use on one thread. A successful shape borrows an immutable, owned copy
// until text_end_frame or text_destroy. Retain for an independent lifetime.
// Use the platform font collection where available (Apple only).
TextSystem *text_create(void);
// Copies the fonts. The first is the default. Select others by PostScript name.
TextSystem *text_create_with_fonts(const TextFontData *fonts, size_t count);
void text_destroy(TextSystem *system);
const TextLine *text_shape(TextSystem *system, TextStyle style);
void text_end_frame(TextSystem *system);
const TextLine *text_retain(const TextLine *line);
void text_release(const TextLine *line);

// Local logical coordinates and UTF-8 byte offsets. Keep the hit's x when
// the same logical boundary has two visual positions in bidirectional text.
TextHit text_hit_at(const TextLine *line, float x);
size_t text_index_at(const TextLine *line, float x);
float text_position_at(const TextLine *line, size_t index);
// Half-open byte range in either direction. Returns total visual spans,
// even if capacity is smaller or spans is NULL.
size_t text_selection(const TextLine *line, size_t start, size_t end,
                      TextSpan *spans, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
