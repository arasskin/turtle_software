// Experimental, per preserved target. No widget IDs and no references to
// caller-owned frame storage. Compare before uploading anything to the GPU.
#include "canvas_renderer_internal.h"

typedef struct {
    unsigned view;
    uint64_t version;
} CanvasSource;

typedef struct {
    CanvasInstance *items;
    CanvasSource *sources;
    bool external;
    unsigned count, target;
    uint64_t target_version;
    int width, height;
    float logical_width, logical_height;
} CanvasSnapshot;

typedef struct {
    CanvasSnapshot previous, next;
    unsigned capacity;
    CanvasRenderer *renderer;
    sg_pipeline replace;
    sg_buffer transparent;
} CanvasHistory;

typedef struct { int x, y, w, h; } CanvasDamage;
// Zero means the texture may have changed. A version is valid for one view.
typedef uint64_t (*CanvasRevision)(unsigned view, void *user);

static bool canvas_same_item(const CanvasSnapshot *a, unsigned i, const CanvasSnapshot *b, unsigned j) {
    if (a->external || b->external) {
        CanvasSource x=a->external ? a->sources[i] : (CanvasSource){0,1};
        CanvasSource y=b->external ? b->sources[j] : (CanvasSource){0,1};
        if (!x.version || x.version!=y.version || x.view!=y.view) return false;
    }
    return !memcmp(&a->items[i],&b->items[j],sizeof(CanvasInstance));
}

static void canvas_include(CanvasRect *area, CanvasRect box) {
    if (!area->w) { *area=box; return; }
    float right=fmaxf(area->x+area->w,box.x+box.w);
    float bottom=fmaxf(area->y+area->h,box.y+box.h);
    area->x=fminf(area->x,box.x);
    area->y=fminf(area->y,box.y);
    area->w=right-area->x;
    area->h=bottom-area->y;
}

static CanvasDamage canvas_difference(const CanvasSnapshot *before, const CanvasSnapshot *after) {
    if (before->target!=after->target || before->target_version!=after->target_version ||
        before->width!=after->width ||
        before->height!=after->height || before->logical_width!=after->logical_width ||
        before->logical_height!=after->logical_height)
        return (CanvasDamage){0,0,after->width,after->height};

    const CanvasInstance *a=before->items, *b=after->items;
    unsigned n=before->count, m=after->count;
    CanvasRect area={0};
    if (n==m) {
        for (unsigned i=0; i<n;) {
            // Skip identical runs in one comparison. Only the blocks that
            // differ need individual crop tests. No hashes or collisions.
            unsigned len=n-i<32 ? n-i : 32;
            unsigned end=i+len;
            if (!before->external && !after->external && !memcmp(a+i,b+i,len*sizeof *a)) {
                i=end;
                continue;
            }
            for (;i<end;i++) {
                if (canvas_same_item(before,i,after,i)) continue;
                canvas_include(&area,a[i].crop);
                canvas_include(&area,b[i].crop);
            }
        }
    } else {
        // An insert at the start need not invalidate every item after it.
        unsigned start=0;
        while (start<n && start<m && canvas_same_item(before,start,after,start)) ++start;
        while (n>start && m>start && canvas_same_item(before,n-1,after,m-1)) { --n; --m; }
        for (unsigned i=start; i<n; ++i) canvas_include(&area,a[i].crop);
        for (unsigned i=start; i<m; ++i) canvas_include(&area,b[i].crop);
    }
    if (!area.w) return (CanvasDamage){0};
    // Round outwards with a pixel of slack for rasterization and float error.
    double sx=after->width/(double)after->logical_width, sy=after->height/(double)after->logical_height;
    int x=(int)fmax(0,floor(area.x*sx)-1);
    int y=(int)fmax(0,floor(area.y*sy)-1);
    int end_x=(int)fmin(after->width,ceil((area.x+area.w)*sx)+1);
    int end_y=(int)fmin(after->height,ceil((area.y+area.h)*sy)+1);
    return (CanvasDamage){x,y,end_x-x,end_y-y};
}

static void canvas_history_init(CanvasHistory *h, CanvasRenderer *r) {
    *h=(CanvasHistory){.renderer=r,.capacity=r->capacity};
    h->previous.items=calloc(r->capacity,sizeof(CanvasInstance));
    h->previous.sources=calloc(r->capacity,sizeof(CanvasSource));
    h->next.sources=calloc(r->capacity,sizeof(CanvasSource));
    assert(h->previous.items && h->previous.sources && h->next.sources);
    // A scissored pass must be able to erase removed/translucent content
    // even when nothing opaque is drawn behind it.
    sg_pipeline_desc p=sg_query_pipeline_desc(r->pipeline);
    p.colors[0].blend.enabled=false;
    h->replace=sg_make_pipeline(&p);
    const CanvasInstance zero={.box={0,0,1,1},.crop={0,0,1,1}};
    h->transparent=sg_make_buffer(&(sg_buffer_desc){.data=SG_RANGE(zero)});
    assert(sg_query_pipeline_state(h->replace)==SG_RESOURCESTATE_VALID &&
           sg_query_buffer_state(h->transparent)==SG_RESOURCESTATE_VALID);
}

static void canvas_history_free(CanvasHistory *h) {
    sg_destroy_pipeline(h->replace);
    sg_destroy_buffer(h->transparent);
    free(h->previous.items);
    free(h->previous.sources);
    free(h->next.sources);
    *h=(CanvasHistory){0};
}

static bool canvas_damage_plan(CanvasHistory *h, GenesisSurface *s, const CanvasFrame *frame,
                               float width, float height, CanvasRevision revision, void *user,
                               CanvasDamage *damage) {
    CanvasRenderer *r=h->renderer;
    CanvasSnapshot *next=&h->next;
    if (!canvas_renderer_pack(r,frame,width,height,&next->count)) return false;
    // The previous instance array rotates into the renderer after acceptance.
    // Bring it and both source arrays up to the new packing capacity first.
    if (h->capacity<r->capacity) {
        CanvasInstance *items=realloc(h->previous.items,r->capacity*sizeof *items);
        if (!items) return false;
        h->previous.items=items;
        CanvasSource *sources=realloc(h->previous.sources,r->capacity*sizeof *sources);
        if (!sources) return false;
        h->previous.sources=sources;
        sources=realloc(next->sources,r->capacity*sizeof *sources);
        if (!sources) return false;
        next->sources=sources;
        h->capacity=r->capacity;
    }
    next->target=s->color.id;
    next->target_version=s->content_version;
    next->width=s->width;
    next->height=s->height;
    next->logical_width=width;
    next->logical_height=height;
    next->items=r->instances;
    // Pure Canvas draws use immutable atlas entries. Only fill in the
    // companion source array when a batch samples an external texture.
    next->external=r->count>1 || (r->count && r->batches[0].view.id!=r->view.id);
    if (next->external) {
        for (unsigned b=0;b<r->count;b++) {
            CanvasBatch batch=r->batches[b];
            CanvasSource source={0,1};
            if (batch.view.id!=r->view.id) {
                source.view=batch.view.id;
                source.version=revision ? revision(source.view,user) : 0;
            }
            for (unsigned i=batch.first;i<batch.first+batch.count;i++)
                next->sources[i]=source;
        }
    }
    *damage=canvas_difference(&h->previous,next);
    return true;
}

static bool canvas_damage_render(CanvasHistory *h, GenesisSurface *s, CanvasDamage d) {
    if (!d.w) return true;
    CanvasRenderer *r=h->renderer;
    if (!canvas_renderer_upload(r,h->next.count)) return false;
    if (d.w==s->width && d.h==s->height) {
        begin(s);
    } else {
        sg_begin_pass(&(sg_pass){.attachments.colors[0]=s->color,
            .action.colors[0]={.load_action=SG_LOADACTION_LOAD,.store_action=SG_STOREACTION_STORE}});
        sg_apply_scissor_rect(d.x,d.y,d.w,d.h,true);
        sg_apply_pipeline(h->replace);
        canvas_view_t unit={.size={1,1}};
        sg_apply_uniforms(UB_canvas_view,&SG_RANGE(unit));
        sg_apply_bindings(&(sg_bindings){.vertex_buffers={r->corners,h->transparent},
            .views[VIEW_tex]=r->view,.samplers[SMP_smp]=r->sampler});
        sg_draw(0,4,1);
    }
    bool ok=canvas_renderer_draw(r);
    genesis_surface_end_pass(s);
    h->next.target_version=s->content_version;
    return ok;
}

// Only advance after the target actually received the proposed rendering.
// Set previous.target to zero when the previous pixels are no longer available.
static void canvas_damage_accept(CanvasHistory *h) {
    CanvasSnapshot saved=h->previous;
    h->previous=h->next;
    h->next=saved;
    // The draw uses uploaded data. Rotate the two CPU buffers instead of
    // copying the new instances into a separate history on every frame.
    h->renderer->instances=saved.items;
    h->next.items=NULL;
}
