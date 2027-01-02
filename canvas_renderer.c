#include "canvas_renderer_internal.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static void canvas_release_streams(CanvasRenderer *r) {
    while (r->retired_count) sg_destroy_buffer(r->retired[--r->retired_count]);
}

static void canvas_committed(void *user) {
    CanvasRenderer *r = user;
    canvas_release_streams(r);
    r->submitted=0;
    r->uploaded = r->prepared = false;
}

void canvas_renderer_destroy(CanvasRenderer *r) {
    if (!r) return;
    if (r->listening) sg_remove_commit_listener((sg_commit_listener){canvas_committed,r});
    if (r->pipeline.id) sg_destroy_pipeline(r->pipeline);
    if (r->shader.id) sg_destroy_shader(r->shader);
    if (r->sampler.id) sg_destroy_sampler(r->sampler);
    if (r->view.id) sg_destroy_view(r->view);
    if (r->atlas.id) sg_destroy_image(r->atlas);
    canvas_release_streams(r);
    if (r->stream.id) sg_destroy_buffer(r->stream);
    if (r->corners.id) sg_destroy_buffer(r->corners);
    free(r->instances);
    free(r->batches);
    free(r->pixels);
    free(r->entries);
    free(r);
}

CanvasRenderer *canvas_renderer_create(CanvasRendererConfig c) {
    if (!sg_isvalid()) return NULL;
    const sg_shader_desc *desc = canvas_gpu_shader_desc(sg_query_backend());
    if (!desc) return NULL;
    if (!c.capacity) c.capacity = 256;
    if (!c.atlas_size) c.atlas_size = 512;
    if (!c.tile_capacity) c.tile_capacity = 2048;
    if (c.capacity > INT_MAX/sizeof(CanvasInstance) || c.atlas_size < 3 ||
        c.atlas_size > (unsigned)sg_query_limits().max_image_size_2d ||
        c.atlas_size > SIZE_MAX/4/c.atlas_size || c.samples < 0) return NULL;
    CanvasRenderer *r = calloc(1,sizeof *r);
    if (!r) return NULL;
    r->capacity = r->stream_capacity = c.capacity;
    r->size = c.atlas_size;
    r->slots = c.tile_capacity;
    r->instances = calloc(r->capacity,sizeof *r->instances);
    r->batches = calloc(r->capacity,sizeof *r->batches);
    r->entries = calloc(r->slots,sizeof *r->entries);
    r->pixels = calloc((size_t)r->size*r->size,4);
    if (!r->instances || !r->batches || !r->entries || !r->pixels) goto fail;

    const float corners[] = {0,0, 1,0, 0,1, 1,1};
    r->corners = sg_make_buffer(&(sg_buffer_desc){.data=SG_RANGE(corners)});
    r->stream = sg_make_buffer(&(sg_buffer_desc){
        .size=r->capacity*sizeof(CanvasInstance),.usage.stream_update=true});
    r->atlas = sg_make_image(&(sg_image_desc){.width=(int)r->size,.height=(int)r->size,
        .usage.dynamic_update=true,.pixel_format=SG_PIXELFORMAT_RGBA8});
    if (sg_query_image_state(r->atlas)!=SG_RESOURCESTATE_VALID) goto fail;
    r->view = sg_make_view(&(sg_view_desc){.texture.image=r->atlas});
    r->sampler = sg_make_sampler(&(sg_sampler_desc){
        .min_filter=SG_FILTER_LINEAR,.mag_filter=SG_FILTER_LINEAR,
        .wrap_u=SG_WRAP_CLAMP_TO_EDGE,.wrap_v=SG_WRAP_CLAMP_TO_EDGE});
    r->shader = sg_make_shader(desc);
    if (sg_query_shader_state(r->shader)!=SG_RESOURCESTATE_VALID ||
        sg_query_view_state(r->view)!=SG_RESOURCESTATE_VALID ||
        sg_query_sampler_state(r->sampler)!=SG_RESOURCESTATE_VALID ||
        sg_query_buffer_state(r->stream)!=SG_RESOURCESTATE_VALID ||
        sg_query_buffer_state(r->corners)!=SG_RESOURCESTATE_VALID) goto fail;

    sg_pipeline_desc p = {.shader=r->shader,.primitive_type=SG_PRIMITIVETYPE_TRIANGLE_STRIP,
        .sample_count=c.samples ? c.samples : 1};
    p.colors[0].pixel_format = c.color_format ? c.color_format : SG_PIXELFORMAT_RGBA8;
    p.depth.pixel_format = c.depth_format ? c.depth_format : SG_PIXELFORMAT_NONE;
    p.colors[0].blend = (sg_blend_state){.enabled=true,
        .src_factor_rgb=SG_BLENDFACTOR_ONE,.dst_factor_rgb=SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
        .src_factor_alpha=SG_BLENDFACTOR_ONE,.dst_factor_alpha=SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA};
    p.layout.buffers[0].stride = 2*sizeof(float);
    p.layout.buffers[1].stride = sizeof(CanvasInstance);
    p.layout.buffers[1].step_func = SG_VERTEXSTEP_PER_INSTANCE;
    p.layout.attrs[0].format = SG_VERTEXFORMAT_FLOAT2;
    for (int i=1; i<=7; ++i) {
        p.layout.attrs[i].buffer_index = 1;
        p.layout.attrs[i].format = i<=4 ? SG_VERTEXFORMAT_FLOAT4 :
            i<=6 ? SG_VERTEXFORMAT_UBYTE4N : SG_VERTEXFORMAT_FLOAT2;
    }
    r->pipeline = sg_make_pipeline(&p);
    if (sg_query_pipeline_state(r->pipeline)!=SG_RESOURCESTATE_VALID) goto fail;
    r->listening = sg_add_commit_listener((sg_commit_listener){canvas_committed,r});
    if (r->listening) return r;
fail:
    canvas_renderer_destroy(r);
    return NULL;
}

static unsigned canvas_slot(const CanvasRenderer *r, uint64_t key) {
    unsigned i = (unsigned)((key*UINT64_C(11400714819323198485) >> 32) % r->slots);
    for (unsigned n=0; n<r->slots; ++n) {
        if (!r->entries[i].key || r->entries[i].key==key) return i;
        if (++i == r->slots) i=0;
    }
    return r->slots;
}

CanvasTile canvas_renderer_find(const CanvasRenderer *r, uint64_t key) {
    if (!r || !key) return (CanvasTile){0};
    unsigned i=canvas_slot(r,key);
    return (CanvasTile){i<r->slots && r->entries[i].key ? i+1 : 0};
}

CanvasTile canvas_renderer_cache(CanvasRenderer *r, CanvasBitmap b) {
    if (!r || !b.key || (b.format!=CANVAS_ALPHA8 && b.format!=CANVAS_RGBA8)) return (CanvasTile){0};
    unsigned i = canvas_slot(r,b.key);
    if (i==r->slots) return (CanvasTile){0};
    CanvasEntry *e = &r->entries[i];
    if (e->key) return (CanvasTile){e->format==b.format ? i+1 : 0};
    if (!b.pixels || !b.width || !b.height || b.width>r->size-2 || b.height>r->size-2)
        return (CanvasTile){0};
    unsigned x=r->x, y=r->y, row=r->row;
    if (x+b.width+2>r->size) { x=0; y+=row; row=0; }
    if (y+b.height+2>r->size) return (CanvasTile){0};
    // Extrude the outer texels by one pixel for linear sampling at any scale.
    for (unsigned j=0; j<b.height+2; ++j) {
        unsigned sy = !j ? 0 : j>b.height ? b.height-1 : j-1;
        unsigned char *dst = r->pixels+4*((size_t)(y+j)*r->size+x);
        for (unsigned k=0; k<b.width+2; ++k,dst+=4) {
            unsigned sx = !k ? 0 : k>b.width ? b.width-1 : k-1;
            size_t pos = (size_t)sy*b.width+sx;
            if (b.format==CANVAS_ALPHA8) memset(dst,b.pixels[pos],4);
            else {
                const unsigned char *src = b.pixels+4*pos;
                for (int c=0; c<3; ++c) dst[c]=(unsigned char)((src[c]*src[3]+127)/255);
                dst[3]=src[3];
            }
        }
    }
    float s = 1.0f/r->size;
    *e = (CanvasEntry){b.key,b.format,{(x+1)*s,(y+1)*s,b.width*s,b.height*s}};
    r->x=x+b.width+2;
    r->y=y;
    r->row=row>b.height+2 ? row : b.height+2;
    r->dirty=true;
    return (CanvasTile){i+1};
}

static void canvas_color(unsigned char *dst, unsigned rgba) {
    dst[0]=(unsigned char)(rgba>>24);
    dst[1]=(unsigned char)(rgba>>16);
    dst[2]=(unsigned char)(rgba>>8);
    dst[3]=(unsigned char)rgba;
}

static CanvasCorners canvas_radii(CanvasCorners c, float scale) {
    return (CanvasCorners){c.top_left*scale,c.top_right*scale,c.bottom_right*scale,c.bottom_left*scale};
}

static bool canvas_encode(CanvasRenderer *r, const CanvasFrame *f, const CanvasCommand *cmd,
                          unsigned *count) {
    const CanvasSpace *space = cmd->space ? &f->buffers.spaces[cmd->space-1] : NULL;
    float scale = space ? space->scale : 1;
    CanvasRect area = cmd->rect;
    CanvasInstance v = {.box=area};
    sg_view view = r->view;
    switch (cmd->kind) {
    case CANVAS_FILL:
        canvas_color(v.fill,(cmd->value<<8)|255);
        break;
    case CANVAS_QUAD: {
        CanvasQuad q = f->buffers.styles[cmd->value].quad;
        v.mode=1;
        canvas_color(v.fill,q.fill);
        canvas_color(v.border,q.border);
        v.radii=canvas_radii(q.radii,scale);
        v.extra[0]=fmaxf(0,q.widths.top*scale);
        v.extra[1]=fmaxf(0,q.widths.right*scale);
        v.extra[2]=fmaxf(0,q.widths.bottom*scale);
        v.extra[3]=fmaxf(0,q.widths.left*scale);
        break;
    }
    case CANVAS_SHADOW: {
        CanvasShadow shadow = f->buffers.styles[cmd->value].shadow;
        v.mode=2;
        canvas_color(v.fill,shadow.color);
        v.radii=canvas_radii(shadow.radii,scale);
        v.sigma=scale*shadow.sigma;
        float margin = 3*v.sigma;
        area=(CanvasRect){area.x-margin,area.y-margin,area.w+2*margin,area.h+2*margin};
        break;
    }
    case CANVAS_IMAGE:
    case CANVAS_MASK: {
        bool mask=cmd->kind==CANVAS_MASK;
        CanvasMask m = mask ? f->buffers.styles[cmd->value].mask : (CanvasMask){{cmd->value},0xffffffff};
        if (!m.tile.id || m.tile.id>r->slots) return false;
        const CanvasEntry *e=&r->entries[m.tile.id-1];
        if (!e->key || e->format!=(mask ? CANVAS_ALPHA8 : CANVAS_RGBA8)) return false;
        v.mode=3;
        canvas_color(v.fill,m.color);
        memcpy(v.extra,&e->uv,sizeof v.extra);
        break;
    }
    case CANVAS_TEXTURE: {
        view=(sg_view){cmd->value};
        if (sg_query_view_state(view)!=SG_RESOURCESTATE_VALID ||
            sg_query_view_type(view)!=SG_VIEWTYPE_TEXTURE) return false;
        sg_image img=sg_query_view_image(view);
        if (sg_query_image_state(img)!=SG_RESOURCESTATE_VALID ||
            sg_query_image_type(img)!=SG_IMAGETYPE_2D || sg_query_image_sample_count(img)!=1 ||
            !sg_query_pixelformat(sg_query_image_pixelformat(img)).filter) return false;
        v.mode=3;
        canvas_color(v.fill,0xffffffff);
        v.extra[2]=v.extra[3]=1;
        // GL render targets have a lower-left origin. Uploaded images do not.
        if (!sg_query_features().origin_top_left && sg_query_image_desc(img).usage.color_attachment) {
            v.extra[1]=1;
            v.extra[3]=-1;
        }
        break;
    }
    default: return false;
    }

    if (space && space->clipped) area=canvas_intersect(area,space->clip);
    v.crop=canvas_intersect(area,(CanvasRect){0,0,r->viewport.size[0],r->viewport.size[1]});
    if (!(v.crop.w>0 && v.crop.h>0)) return true;
    if (*count==r->capacity) return false;
    if (!r->count || r->batches[r->count-1].view.id!=view.id)
        r->batches[r->count++]=(CanvasBatch){view,*count,0};
    ++r->batches[r->count-1].count;
    r->instances[(*count)++]=v;
    return true;
}

// Sokol uses signed byte offsets for instance streams.
static unsigned canvas_instance_capacity(unsigned current, unsigned need) {
    const unsigned limit=INT_MAX/sizeof(CanvasInstance);
    if (need>limit) return 0;
    while (current<need) current=current>limit/2 ? limit : current*2;
    return current;
}

// Both arrays are scratch for a single prepare. Change them together only
// after both allocations succeed, before any command is encoded.
static bool canvas_reserve_instances(CanvasRenderer *r, unsigned need) {
    if (need<=r->capacity) return true;
    unsigned n=canvas_instance_capacity(r->capacity,need);
    if (!n) return false;
    CanvasInstance *items=malloc(n*sizeof *items);
    CanvasBatch *batches=malloc(n*sizeof *batches);
    if (!items || !batches) {
        free(items);
        free(batches);
        return false;
    }
    free(r->instances);
    free(r->batches);
    r->instances=items;
    r->batches=batches;
    r->capacity=n;
    return true;
}

// Several scenes may share a commit. Size for their combined high-water
// mark, and keep streams referenced by earlier passes alive through commit.
static bool canvas_reserve_stream(CanvasRenderer *r, unsigned count) {
    if (count<=r->stream_capacity-r->submitted) return true;
    unsigned n=canvas_instance_capacity(r->stream_capacity,r->submitted+count);
    if (!n || r->retired_count>=sizeof r->retired/sizeof r->retired[0]) return false;
    sg_buffer stream=sg_make_buffer(&(sg_buffer_desc){
        .size=n*sizeof(CanvasInstance),.usage.stream_update=true});
    if (sg_query_buffer_state(stream)!=SG_RESOURCESTATE_VALID) {
        if (stream.id) sg_destroy_buffer(stream);
        return false;
    }
    if (r->submitted) r->retired[r->retired_count++]=r->stream;
    else sg_destroy_buffer(r->stream);
    r->stream=stream;
    r->stream_capacity=n;
    return true;
}

bool canvas_renderer_pack(CanvasRenderer *r, const CanvasFrame *f, float width, float height,
                          unsigned *packed) {
    if (!r) return false;
    r->prepared=false;
    if (!f || f->failed || !f->layer_count || !isfinite(width) || !isfinite(height) ||
        width<=0 || height<=0 || (r->dirty && r->uploaded)) return false;
    if (!canvas_reserve_instances(r,f->command_count)) return false;
    r->viewport=(canvas_view_t){.size={width,height}};
    r->count=0;
    unsigned count=0;
    CanvasCursor cursor=canvas_cursor(f);
    CanvasSpan span;
    while (canvas_next(f,&cursor,&span)) {
        for (unsigned i=span.first_command; i<span.end_command; ++i)
            if (!canvas_encode(r,f,&f->buffers.commands[i],&count)) return false;
    }
    *packed=count;
    return true;
}

bool canvas_renderer_upload(CanvasRenderer *r, unsigned count) {
    if (count) {
        if (count>r->capacity || !canvas_reserve_stream(r,count)) return false;
        size_t size=count*sizeof(CanvasInstance);
        if (sg_query_buffer_will_overflow(r->stream,size)) return false;
        r->offset=sg_append_buffer(r->stream,&(sg_range){r->instances,size});
        if (r->offset<0 || sg_query_buffer_overflow(r->stream)) return false;
        r->submitted+=count;
        if (r->dirty) {
            sg_image_data data={.mip_levels[0]={r->pixels,4*(size_t)r->size*r->size}};
            sg_update_image(r->atlas,&data);
            r->dirty=false;
            r->uploaded=true;
        }
    }
    r->prepared=true;
    return true;
}

bool canvas_renderer_prepare(CanvasRenderer *r, const CanvasFrame *f, float width, float height) {
    unsigned count;
    return canvas_renderer_pack(r,f,width,height,&count) && canvas_renderer_upload(r,count);
}

bool canvas_renderer_draw(CanvasRenderer *r) {
    if (!r || !r->prepared) return false;
    if (!r->count) return true;
    sg_apply_pipeline(r->pipeline);
    sg_apply_uniforms(UB_canvas_view,&SG_RANGE(r->viewport));
    sg_bindings bindings={.vertex_buffers={r->corners,r->stream},.samplers[SMP_smp]=r->sampler};
    for (unsigned i=0; i<r->count; ++i) {
        const CanvasBatch *batch=&r->batches[i];
        bindings.views[VIEW_tex]=batch->view;
        bindings.vertex_buffer_offsets[1]=r->offset+(int)(batch->first*sizeof(CanvasInstance));
        sg_apply_bindings(&bindings);
        sg_draw(0,4,(int)batch->count);
    }
    return true;
}
