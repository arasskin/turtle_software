#ifndef CANVAS_RENDERER_INTERNAL_H
#define CANVAS_RENDERER_INTERNAL_H
#include "canvas_renderer.h"
#include <limits.h>
#include "canvas_shaders.h"

typedef struct {
    CanvasRect box, crop;
    CanvasCorners radii;
    float extra[4];
    unsigned char fill[4], border[4];
    float mode, sigma;
} CanvasInstance;

typedef struct {
    uint64_t key;
    CanvasFormat format;
    CanvasRect uv;
} CanvasEntry;

typedef struct { sg_view view; unsigned first, count; } CanvasBatch;

struct CanvasRenderer {
    sg_shader shader;
    sg_pipeline pipeline;
    sg_buffer corners, stream;
    // Each replacement at least doubles capacity, except the final clamp.
    sg_buffer retired[sizeof(unsigned)*CHAR_BIT];
    unsigned retired_count, stream_capacity, submitted;
    sg_sampler sampler;
    sg_image atlas;
    sg_view view;
    unsigned char *pixels;
    unsigned size, x, y, row;
    CanvasEntry *entries;
    unsigned slots;
    CanvasInstance *instances;
    CanvasBatch *batches;
    unsigned capacity, count;
    int offset;
    canvas_view_t viewport;
    bool dirty, uploaded, prepared, listening;
};

// Separate CPU packing from submission for the incremental rendering experiment.
bool canvas_renderer_pack(CanvasRenderer *, const CanvasFrame *, float, float, unsigned *);
bool canvas_renderer_upload(CanvasRenderer *, unsigned);
#endif
