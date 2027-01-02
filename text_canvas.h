#ifndef TEXT_CANVAS_H
#define TEXT_CANVAS_H
#include "text.h"
#include "canvas.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    struct CanvasRenderer *renderer;
    float x, baseline;    // Local logical coordinates
    float scale;          // Device pixels per canvas point, zero means 1
    unsigned color;       // 0xRRGGBBAA, color glyphs retain their own colors
    // Optional per-byte tints for syntax highlighting. Supply line->length
    // entries. Each glyph uses the color at its UTF-8 cluster start.
    const unsigned *colors;
} TextPaint;

// Borrow the line during recording only. Tiles live in the supplied renderer.
bool text_draw(Canvas canvas, const TextLine *line, TextPaint paint);

#ifdef __cplusplus
}
#endif
#endif
