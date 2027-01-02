#ifndef CANVAS_RENDERER_H
#define CANVAS_RENDERER_H
#include "canvas.h"
#include "sokol_gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CanvasRenderer CanvasRenderer;
typedef struct {
    sg_pixel_format color_format, depth_format; // Defaults to RGBA8 and no depth.
    int samples; // Defaults to 1.
    unsigned capacity; // Initial instance capacity. Grows on demand. Default 256.
    unsigned atlas_size, tile_capacity; // Defaults to 512 x 512 and 2048 entries.
} CanvasRendererConfig;

CanvasRenderer *canvas_renderer_create(CanvasRendererConfig config);
void canvas_renderer_destroy(CanvasRenderer *renderer);

// Keys name immutable rasterizations within one renderer. Include the font,
// glyph, pixel size and variant for text. Zero is reserved for failure.
typedef enum { CANVAS_ALPHA8, CANVAS_RGBA8 } CanvasFormat;
typedef struct {
    uint64_t key;
    CanvasFormat format;
    unsigned width, height;
    const unsigned char *pixels; // Tightly packed, straight alpha. Copied on insert.
} CanvasBitmap;
CanvasTile canvas_renderer_find(const CanvasRenderer *renderer, uint64_t key);
CanvasTile canvas_renderer_cache(CanvasRenderer *renderer, CanvasBitmap bitmap);

// Prepare outside a pass. The most recent successful preparation may be
// drawn in a compatible pass until the next prepare or sg_commit.
// Borrowed texture views must be sampleable, premultiplied, single-sample 2D.
bool canvas_renderer_prepare(CanvasRenderer *renderer, const CanvasFrame *frame,
                             float width, float height);
bool canvas_renderer_draw(CanvasRenderer *renderer);

#ifdef __cplusplus
}
#endif
#endif
