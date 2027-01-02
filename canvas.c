#include "canvas.h"
#include <stdlib.h>

static void *canvas_resize(void *user, void *old, size_t old_size, size_t new_size) {
    (void)user;
    (void)old_size;
    if (new_size) return realloc(old,new_size);
    free(old);
    return NULL;
}

CanvasStorage canvas_storage_create(void) {
    return (CanvasStorage){.resize=canvas_resize};
}

void canvas_storage_free(CanvasStorage *s) {
    if (!s || !s->resize) return;
    CanvasBuffers *b=&s->buffers;
    if (b->commands) s->resize(s->user,b->commands,b->command_capacity*sizeof *b->commands,0);
    if (b->markers) s->resize(s->user,b->markers,b->marker_capacity*sizeof *b->markers,0);
    if (b->layers) s->resize(s->user,b->layers,b->layer_capacity*sizeof *b->layers,0);
    if (b->ranges) s->resize(s->user,b->ranges,b->range_capacity*sizeof *b->ranges,0);
    if (b->spaces) s->resize(s->user,b->spaces,b->space_capacity*sizeof *b->spaces,0);
    if (b->styles) s->resize(s->user,b->styles,b->style_capacity*sizeof *b->styles,0);
    *s=(CanvasStorage){0};
}

bool canvas_end(const CanvasFrame *frame, CanvasOutput *out) {
    if (!out) return false;
    out->paint_count = out->marker_count = 0;
    if (!frame || frame->failed || !frame->layer_count ||
        frame->command_count > out->paint_capacity || (frame->command_count && !out->paint) ||
        frame->marker_count > out->marker_capacity || (frame->marker_count && !out->markers))
        return false;

    CanvasCursor cursor = canvas_cursor(frame);
    CanvasSpan span;
    while (canvas_next(frame,&cursor,&span)) {
        for (unsigned i = span.first_command; i < span.end_command; ++i)
            out->paint[out->paint_count++] = i;
        for (unsigned i = span.first_marker; i < span.end_marker; ++i)
            out->markers[out->marker_count++] = i;
    }
    return true;
}
