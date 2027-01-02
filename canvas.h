#ifndef CANVAS_H
#define CANVAS_H
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// CPU display list. Coordinates are logical points, origin at the top left.
// The caller owns all storage for the duration of recording and consumption.
typedef struct { float x, y, w, h; } CanvasRect;
// Clockwise from the top left. Colors in styles and masks are 0xRRGGBBAA.
typedef struct { float top_left, top_right, bottom_right, bottom_left; } CanvasCorners;
typedef struct { float top, right, bottom, left; } CanvasEdges;
typedef struct {
    unsigned fill, border;
    CanvasCorners radii;
    CanvasEdges widths;
} CanvasQuad;
typedef struct { unsigned color; float sigma; CanvasCorners radii; } CanvasShadow;
typedef struct { unsigned id; } CanvasTile;
typedef struct { CanvasTile tile; unsigned color; } CanvasMask;
typedef union { CanvasQuad quad; CanvasShadow shadow; CanvasMask mask; } CanvasStyle;
typedef enum {
    CANVAS_FILL, CANVAS_QUAD, CANVAS_SHADOW, CANVAS_MASK, CANVAS_IMAGE, CANVAS_TEXTURE
} CanvasKind;
typedef struct {
    CanvasRect rect;
    CanvasKind kind;
    unsigned value; // Fill RGB, style index, tile ID or borrowed texture view ID.
    unsigned space; // The rect is transformed but uncut. Zero means no clip.
} CanvasCommand;

// A marker sits at an execution-order boundary, after command_index commands.
// The boundary can be zero, repeated, or equal to the final command count.
typedef struct { unsigned command_index, value; } CanvasMarker;

// Each run is contiguous in both arrays. A group follows the run, before
// its next sibling. Layer, range and space links are one-based, zero is null.
typedef struct { unsigned first_command, first_marker, next, group; } CanvasRange;
typedef struct { unsigned first, last, above, parent, resume; } CanvasLayer;
typedef struct {
    float x, y, scale;
    bool clipped;
    CanvasRect clip;
} CanvasSpace;

typedef struct {
    CanvasCommand *commands;
    unsigned command_capacity;
    CanvasMarker *markers;
    unsigned marker_capacity;
    CanvasLayer *layers;
    unsigned layer_capacity;
    CanvasRange *ranges;
    unsigned range_capacity;
    CanvasSpace *spaces;
    unsigned space_capacity;
    CanvasStyle *styles;
    unsigned style_capacity;
} CanvasBuffers;

// Persistent, exclusively owned by one recorder. A resize failure must leave
// the old allocation intact. A zero new size releases the allocation.
typedef void *(*CanvasResize)(void *user, void *old, size_t old_size, size_t new_size);
typedef struct {
    CanvasBuffers buffers;
    CanvasResize resize;
    void *user;
} CanvasStorage;

CanvasStorage canvas_storage_create(void);
void canvas_storage_free(CanvasStorage *storage);

typedef struct {
    CanvasBuffers buffers;
    unsigned command_count, marker_count, layer_count, range_count, space_count, style_count, active;
    bool failed, exhausted;
    CanvasStorage *storage; // NULL for fixed, borrowed buffers.
} CanvasFrame;

// Copies share the append-only frame and select immutable coordinate spaces.
typedef struct {
    CanvasFrame *frame;
    unsigned layer, space;
} Canvas;

// Slow path shared with Drawdo. Capacities change only after a successful
// resize. An unsigned count wrapping back to zero cannot be satisfied.
static inline void *canvas_reserve(CanvasFrame *f, void *old, unsigned *capacity,
                                   unsigned need, size_t stride) {
    CanvasStorage *s=f->storage;
    if (!f->failed && s && s->resize && need && stride) {
        unsigned n=*capacity ? *capacity : 8;
        while (n<need) {
            if (n>(~0u)/2) { n=need; break; }
            n*=2;
        }
        if (n<=(size_t)-1/stride) {
            void *p=s->resize(s->user,old,*capacity*stride,n*stride);
            if (p) {
                *capacity=n;
                return p;
            }
        }
    }
    f->failed=f->exhausted=true;
    return NULL;
}

static inline Canvas canvas_begin(CanvasFrame *frame, CanvasBuffers buffers) {
    *frame = (CanvasFrame){.buffers=buffers};
    if (!buffers.layers || !buffers.layer_capacity ||
        (buffers.command_capacity && !buffers.commands) ||
        (buffers.marker_capacity && !buffers.markers) ||
        (buffers.range_capacity && !buffers.ranges) ||
        (buffers.space_capacity && !buffers.spaces) ||
        (buffers.style_capacity && !buffers.styles)) {
        frame->failed = true;
        return (Canvas){.frame=frame};
    }
    buffers.layers[0] = (CanvasLayer){0};
    frame->layer_count = 1;
    return (Canvas){.frame=frame, .layer=1};
}

// A recording borrows the storage until its commands have been consumed.
// Buffers may move while recording. Retain indices across calls, not pointers.
static inline Canvas canvas_begin_growing(CanvasFrame *frame, CanvasStorage *storage) {
    if (!storage || !storage->resize) {
        *frame=(CanvasFrame){.failed=true};
        return (Canvas){.frame=frame};
    }
    CanvasBuffers *b=&storage->buffers;
    if (!b->layer_capacity) {
        *frame=(CanvasFrame){.storage=storage};
        b->layers=canvas_reserve(frame,NULL,&b->layer_capacity,1,sizeof(CanvasLayer));
        if (!b->layers) return (Canvas){.frame=frame};
    }
    Canvas root=canvas_begin(frame,*b);
    frame->storage=storage;
    return root;
}

static inline CanvasRect canvas_intersect(CanvasRect a, CanvasRect b) {
    float x = a.x > b.x ? a.x : b.x;
    float y = a.y > b.y ? a.y : b.y;
    float r = a.x+a.w < b.x+b.w ? a.x+a.w : b.x+b.w;
    float q = a.y+a.h < b.y+b.h ? a.y+a.h : b.y+b.h;
    return (CanvasRect){x,y,r > x ? r-x : 0,q > y ? q-y : 0};
}

static inline CanvasSpace canvas_space(Canvas c) {
    return c.space ? c.frame->buffers.spaces[c.space-1] : (CanvasSpace){.scale=1};
}

static inline Canvas canvas_with_space(Canvas c, CanvasSpace space) {
    CanvasFrame *f = c.frame;
    if (!f || f->failed) return c;
    if (!(space.scale > 0)) { f->failed=true; return c; }
    if (f->space_count == f->buffers.space_capacity) {
        CanvasSpace *items = canvas_reserve(f,f->buffers.spaces,&f->buffers.space_capacity,
            f->space_count+1, sizeof(CanvasSpace));
        if (!items) return c;
        f->buffers.spaces=items;
        f->storage->buffers=f->buffers;
    }
    f->buffers.spaces[f->space_count++] = space;
    c.space = f->space_count;
    return c;
}

// Compose local translation and positive uniform scale. An existing clip
// stays fixed in destination coordinates when descendants move.
static inline Canvas canvas_translate(Canvas c, float x, float y) {
    CanvasSpace s = canvas_space(c);
    s.x += x*s.scale;
    s.y += y*s.scale;
    return canvas_with_space(c,s);
}

static inline Canvas canvas_scale(Canvas c, float scale) {
    CanvasSpace s = canvas_space(c);
    s.scale *= scale;
    return canvas_with_space(c,s);
}

static inline CanvasRect canvas_transform(Canvas c, CanvasRect r) {
    if (!c.space) return r;
    const CanvasSpace *s = &c.frame->buffers.spaces[c.space-1];
    return (CanvasRect){s->x+r.x*s->scale, s->y+r.y*s->scale, r.w*s->scale, r.h*s->scale};
}

static inline CanvasRect canvas_visible(Canvas c, CanvasRect transformed) {
    if (!c.space) return transformed;
    const CanvasSpace *s = &c.frame->buffers.spaces[c.space-1];
    return s->clipped ? canvas_intersect(transformed,s->clip) : transformed;
}

static inline Canvas canvas_clip(Canvas c, CanvasRect bounds) {
    CanvasSpace s = canvas_space(c);
    s.clip = canvas_visible(c,canvas_transform(c,bounds));
    s.clipped = true;
    return canvas_with_space(c,s);
}

static inline bool canvas_start_run(CanvasFrame *f, unsigned layer_id) {
    if (f->range_count == f->buffers.range_capacity) {
        CanvasRange *items = canvas_reserve(f,f->buffers.ranges,&f->buffers.range_capacity,
            f->range_count+1, sizeof(CanvasRange));
        if (!items) return false;
        f->buffers.ranges=items;
        f->storage->buffers=f->buffers;
    }
    CanvasLayer *layer = &f->buffers.layers[layer_id-1];
    CanvasRange *runs = f->buffers.ranges;
    unsigned id = ++f->range_count;
    runs[id-1] = (CanvasRange){.first_command=f->command_count,.first_marker=f->marker_count};
    if (layer->last) runs[layer->last-1].next = id;
    else layer->first = id;
    layer->last = id;
    f->active = layer_id;
    return true;
}

// Keep the original geometry for borders, UVs and shadow falloff.
static inline CanvasRect canvas_command_visible(const CanvasSpace *spaces, CanvasCommand cmd) {
    if (!cmd.space || !spaces[cmd.space-1].clipped) return cmd.rect;
    return canvas_intersect(cmd.rect,spaces[cmd.space-1].clip);
}

// Command and style pointers are valid only until the next append.
static inline CanvasCommand *canvas_record(const Canvas *c, const CanvasRect *rect,
                                           CanvasKind kind, unsigned value, float outset) {
    CanvasFrame *f = c->frame;
    if (!f || f->failed || !(rect->w > 0 && rect->h > 0)) return 0;
    CanvasRect mapped;
    if (c->space) {
        mapped = canvas_transform(*c,*rect);
        rect = &mapped;
        CanvasRect area = mapped;
        if (outset > 0) {
            area.x -= outset;
            area.y -= outset;
            area.w += 2*outset;
            area.h += 2*outset;
        }
        area = canvas_visible(*c,area);
        if (!(area.w > 0 && area.h > 0)) return 0;
    }
    if (f->command_count == f->buffers.command_capacity) {
        // The caller may have borrowed a rectangle from a previous command.
        if (rect!=&mapped) { mapped=*rect; rect=&mapped; }
        CanvasCommand *items = canvas_reserve(f,f->buffers.commands,&f->buffers.command_capacity,
            f->command_count+1, sizeof(CanvasCommand));
        if (!items) return 0;
        f->buffers.commands=items;
        f->storage->buffers=f->buffers;
    }
    if (c->layer != f->active && !canvas_start_run(f,c->layer)) return 0;
    CanvasCommand *cmd = &f->buffers.commands[f->command_count++];
    cmd->rect = *rect;
    cmd->kind = kind;
    cmd->value = value;
    cmd->space = c->space;
    return cmd;
}

static inline void canvas_record_fill(const Canvas *c, const CanvasRect *rect, unsigned rgb) {
    canvas_record(c,rect,CANVAS_FILL,rgb,0);
}

static inline void canvas_fill(Canvas c, CanvasRect rect, unsigned rgb) {
    canvas_record_fill(&c,&rect,rgb);
}

static inline CanvasStyle *canvas_style(Canvas c, CanvasRect rect, CanvasKind kind, float outset) {
    CanvasFrame *f = c.frame;
    if (!f || !canvas_record(&c,&rect,kind,f->style_count,outset)) return 0;
    if (f->style_count == f->buffers.style_capacity) {
        CanvasStyle *items = canvas_reserve(f,f->buffers.styles,&f->buffers.style_capacity,
            f->style_count+1, sizeof(CanvasStyle));
        if (!items) return 0;
        f->buffers.styles=items;
        f->storage->buffers=f->buffers;
    }
    return &f->buffers.styles[f->style_count++];
}

static inline void canvas_quad(Canvas c, CanvasRect rect, CanvasQuad quad) {
    CanvasStyle *style = canvas_style(c,rect,CANVAS_QUAD,0);
    if (style) style->quad = quad;
}

static inline void canvas_shadow(Canvas c, CanvasRect rect, CanvasShadow shadow) {
    if (!(shadow.sigma >= 0)) {
        if (c.frame) c.frame->failed = true;
        return;
    }
    CanvasStyle *style = canvas_style(c,rect,CANVAS_SHADOW,3*shadow.sigma*canvas_space(c).scale);
    if (style) style->shadow = shadow;
}

static inline void canvas_mask(Canvas c, CanvasRect rect, CanvasTile tile, unsigned color) {
    CanvasStyle *style = canvas_style(c,rect,CANVAS_MASK,0);
    if (style) style->mask = (CanvasMask){tile,color};
}

static inline void canvas_image(Canvas c, CanvasRect rect, CanvasTile tile) {
    canvas_record(&c,&rect,CANVAS_IMAGE,tile.id,0);
}

static inline void canvas_texture(Canvas c, CanvasRect rect, unsigned view) {
    canvas_record(&c,&rect,CANVAS_TEXTURE,view,0);
}

static inline void canvas_record_marker(const Canvas *c, unsigned value) {
    CanvasFrame *f = c->frame;
    if (!f || f->failed) return;
    if (f->marker_count == f->buffers.marker_capacity) {
        CanvasMarker *items = canvas_reserve(f,f->buffers.markers,&f->buffers.marker_capacity,
            f->marker_count+1, sizeof(CanvasMarker));
        if (!items) return;
        f->buffers.markers=items;
        f->storage->buffers=f->buffers;
    }
    if (c->layer != f->active && !canvas_start_run(f,c->layer)) return;
    CanvasMarker *m = &f->buffers.markers[f->marker_count++];
    m->command_index = f->command_count;
    m->value = value;
}

static inline void canvas_marker(Canvas c, unsigned value) {
    canvas_record_marker(&c,value);
}

static inline unsigned canvas_new_layer(CanvasFrame *f, unsigned parent, unsigned resume) {
    if (f->layer_count == f->buffers.layer_capacity) {
        CanvasLayer *items = canvas_reserve(f,f->buffers.layers,&f->buffers.layer_capacity,
            f->layer_count+1, sizeof(CanvasLayer));
        if (!items) return 0;
        f->buffers.layers=items;
        f->storage->buffers=f->buffers;
    }
    f->buffers.layers[f->layer_count++] = (CanvasLayer){.parent=parent,.resume=resume};
    return f->layer_count;
}

static inline Canvas canvas_overlay(Canvas c) {
    CanvasFrame *f = c.frame;
    if (!f || f->failed) return c;
    unsigned index=c.layer-1;
    CanvasLayer base=f->buffers.layers[index];
    if (!base.above) {
        base.above=canvas_new_layer(f,base.parent,base.resume);
        f->buffers.layers[index].above=base.above;
    }
    c.layer=base.above;
    return c;
}

static inline Canvas canvas_group(Canvas c) {
    CanvasFrame *f = c.frame;
    if (!f || f->failed) return c;
    if (c.layer != f->active && !canvas_start_run(f,c.layer)) return c;
    unsigned id = f->range_count;
    c.layer = canvas_new_layer(f,c.layer,id);
    f->buffers.ranges[id-1].group = c.layer;
    f->active = 0;
    return c;
}

// Traverse back to front without recursion or a per-command sort. A consumer
// can pack its own payloads in the same pass instead of building index arrays.
typedef struct { unsigned layer, run; } CanvasCursor;
typedef struct { unsigned first_command, end_command, first_marker, end_marker; } CanvasSpan;

static inline CanvasCursor canvas_cursor(const CanvasFrame *f) {
    if (!f || f->failed || !f->layer_count) return (CanvasCursor){0};
    return (CanvasCursor){1,f->buffers.layers[0].first};
}

static inline bool canvas_next(const CanvasFrame *f, CanvasCursor *it, CanvasSpan *span) {
    const CanvasLayer *layers = f->buffers.layers;
    const CanvasRange *runs = f->buffers.ranges;
    while (it->layer) {
        if (it->run) {
            unsigned id = it->run;
            const CanvasRange *r = &runs[id-1];
            span->first_command = r->first_command;
            span->first_marker = r->first_marker;
            span->end_command = id < f->range_count ? runs[id].first_command : f->command_count;
            span->end_marker = id < f->range_count ? runs[id].first_marker : f->marker_count;
            if (r->group) {
                it->layer = r->group;
                it->run = layers[it->layer-1].first;
            } else it->run = r->next;
            return true;
        }
        const CanvasLayer *layer = &layers[it->layer-1];
        if (layer->above) {
            it->layer = layer->above;
            it->run = layers[it->layer-1].first;
        } else {
            it->layer = layer->parent;
            if (it->layer) it->run = runs[layer->resume-1].next;
        }
    }
    return false;
}

typedef struct {
    unsigned *paint;
    unsigned paint_capacity, paint_count;
    unsigned *markers;
    unsigned marker_capacity, marker_count;
} CanvasOutput;

// Flatten both streams to separate zero-based index lists. No partial output.
bool canvas_end(const CanvasFrame *frame, CanvasOutput *out);

#ifdef __cplusplus
}
#endif
#endif
