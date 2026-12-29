#include "gpu.h"
#ifdef DRAWDO_NATIVE_FONTS
#include "font_apple.h"
#endif
#include "raster.h"
#include "text_cache.h"
#include "sokol/sokol_gfx.h"
#include "shaders.h"
#ifdef DRAWDO_METALLIB
#include "drawdo_metallib.h"
#endif
#include <math.h>
#include <limits.h>

static text_cache cache;
static sg_sampler sampler;
static sg_buffer buffer;
static size_t capacity;
static sg_shader shape_shader, sprite_shader;
static sg_pipeline shape, sprite, target_shape, target_sprite;
static sg_buffer stream, clear_triangle;
static sg_pipeline target_clear;
static ui_scene *resident;
void drawdo_destroy_image(ui_image *r) {
  if (r->view)
    sg_destroy_view((sg_view){r->view});
  if (r->image)
    sg_destroy_image((sg_image){r->image});
  *r = (ui_image){0};
}
static void release(cache_resource *r) {
  ui_image image = {r->image, r->view};
  drawdo_destroy_image(&image);
}
static ui_image upload(const uint8_t *pixels, int w, int h, sg_pixel_format format) {
  ui_image out = {0};
  size_t channels = format == SG_PIXELFORMAT_R8 ? 1 : 4;
  if (!pixels || w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / channels / (size_t)h)
    return out;
  sg_image im =
      sg_make_image(&(sg_image_desc){.width = w,
                                     .height = h,
                                     .pixel_format = format,
                                     .data.mip_levels[0] = {pixels, (size_t)w * h * channels}});
  out.image = im.id;
  if (sg_query_image_state(im) == SG_RESOURCESTATE_VALID) {
    sg_view view = sg_make_view(&(sg_view_desc){.texture.image = im});
    out.view = view.id;
    if (sg_query_view_state(view) == SG_RESOURCESTATE_VALID)
      return out;
  }
  drawdo_destroy_image(&out);
  return out;
}
ui_image drawdo_upload(const uint8_t *pixels, int w, int h) {
  return upload(pixels, w, h, SG_PIXELFORMAT_RGBA8);
}
static bool build(void *ctx, cache_resource *r) {
  text_bitmap *b = ctx;
  ui_image image =
      upload(b->pixels, b->width, b->height, b->color ? SG_PIXELFORMAT_RGBA8 : SG_PIXELFORMAT_R8);
  r->width = b->layout_width;
  r->height = b->layout_height;
  r->content_width = b->content_width;
  r->color = b->color;
  r->image = image.image;
  r->view = image.view;
  return image.view != 0;
}
bool drawdo_gpu_open(void) {
  // Every text entry owns an image and a view. Evict before allocating
  // when an application uses Sokol's smaller default pools.
  sg_desc desc = sg_query_desc();
  int slots = desc.image_pool_size < desc.view_pool_size ? desc.image_pool_size : desc.view_pool_size;
  if (slots <= 0)
    return false;
  drawdo_cache_init(&cache, 16u << 20, slots < 480 ? (size_t)slots : 480, release);
  if (!drawdo_text_raster_init())
    return false;
  sampler = sg_make_sampler(&(sg_sampler_desc){.min_filter = SG_FILTER_LINEAR,
                                               .mag_filter = SG_FILTER_LINEAR,
                                               .wrap_u = SG_WRAP_CLAMP_TO_EDGE,
                                               .wrap_v = SG_WRAP_CLAMP_TO_EDGE});
  sg_shader_desc shapes = *shape_shader_desc(sg_query_backend());
  sg_shader_desc text = *text_shader_desc(sg_query_backend());
#ifdef DRAWDO_METALLIB
  shapes.vertex_func.source = shapes.fragment_func.source = NULL;
  text.vertex_func.source = text.fragment_func.source = NULL;
  shapes.vertex_func.bytecode = SG_RANGE(shape_vs_metallib);
  shapes.fragment_func.bytecode = SG_RANGE(shape_fs_metallib);
  text.vertex_func.bytecode = SG_RANGE(text_vs_metallib);
  text.fragment_func.bytecode = SG_RANGE(text_fs_metallib);
#endif
  shape_shader = sg_make_shader(&shapes);
  sprite_shader = sg_make_shader(&text);
  sg_pipeline_desc p = {0};
  p.layout.buffers[0].stride = sizeof(ui_vertex);
  p.layout.attrs[0].format = p.layout.attrs[1].format = SG_VERTEXFORMAT_FLOAT2;
  p.layout.attrs[2].format = SG_VERTEXFORMAT_UBYTE4N;
  p.layout.attrs[3].format = SG_VERTEXFORMAT_FLOAT;
  p.colors[0].blend.enabled = true;
  p.colors[0].blend.src_factor_rgb = p.colors[0].blend.src_factor_alpha = SG_BLENDFACTOR_ONE;
  p.colors[0].blend.dst_factor_rgb = p.colors[0].blend.dst_factor_alpha =
      SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
  p.shader = sprite_shader;
  sprite = sg_make_pipeline(&p);
  p.shader = shape_shader;
  shape = sg_make_pipeline(&p);
  p.depth.pixel_format = SG_PIXELFORMAT_NONE;
  p.colors[0].pixel_format = SG_PIXELFORMAT_RGBA8;
  p.sample_count = 1;
  target_shape = sg_make_pipeline(&p);
  p.shader = sprite_shader;
  target_sprite = sg_make_pipeline(&p);
  /* Loading the old attachment preserves pixels outside the scissor.
   * A transparent draw must replace the destination, including its alpha. */
  p.shader = shape_shader;
  p.colors[0].blend.enabled = false;
  target_clear = sg_make_pipeline(&p);
  const ui_vertex triangle[] = {{.extent=-1}, {.x=2,.extent=-1}, {.y=2,.extent=-1}};
  clear_triangle = sg_make_buffer(&(sg_buffer_desc){.data=SG_RANGE(triangle)});
  return sg_query_buffer_state(clear_triangle) == SG_RESOURCESTATE_VALID &&
         sg_query_pipeline_state(target_clear) == SG_RESOURCESTATE_VALID &&
         sg_query_pipeline_state(target_shape) == SG_RESOURCESTATE_VALID &&
         sg_query_pipeline_state(target_sprite) == SG_RESOURCESTATE_VALID &&
         sg_query_pipeline_state(shape) == SG_RESOURCESTATE_VALID &&
         sg_query_pipeline_state(sprite) == SG_RESOURCESTATE_VALID;
}
void drawdo_gpu_close(void) {
  drawdo_cache_clear(&cache);
  sg_destroy_buffer(buffer);
  sg_destroy_sampler(sampler);
  sg_destroy_buffer(stream);
  stream = (sg_buffer){0};
  sg_destroy_buffer(clear_triangle);
  sg_destroy_pipeline(target_clear);
  sg_destroy_pipeline(target_shape);
  sg_destroy_pipeline(target_sprite);
  sg_destroy_pipeline(sprite);
  sg_destroy_pipeline(shape);
  sg_destroy_shader(sprite_shader);
  sg_destroy_shader(shape_shader);
  capacity = 0;
  resident = NULL;
  drawdo_text_raster_shutdown();
}
void drawdo_text_begin(void) { drawdo_cache_end_frame(&cache); }
size_t drawdo_text_begin_temporary(void) { return drawdo_cache_begin_temporary(&cache); }
void drawdo_text_end_temporary(size_t retained) { drawdo_cache_end_temporary(&cache, retained); }
bool drawdo_text(ui_label *out, const char *text, float size, float scale, float max_width,
             float max_height) {
  return drawdo_text_face(out, text, size, scale, max_width, max_height, false);
}
bool drawdo_text_face(ui_label *out, const char *text, float size, float scale, float max_width,
                  float max_height, bool alternate) {
  return drawdo_text_scaled(out, text, size, scale, max_width, max_height, alternate, scale);
}
static bool label(ui_label *out, const char *text, ui_font font, float scale, float max_width,
                  float max_height, bool alternate, float target_scale, cache_font key) {
  if (!(scale > 0 && max_width > 0 && target_scale > 0))
    return false;
  float ratio = fminf(1, target_scale / scale);
  float pixels = key.style ? font.size : font.size * scale;
  int width = (int)(max_width * scale);
  int height = (int)(max_height * scale);
  cache_resource *r = drawdo_cache_find_font(&cache, key, text, alternate ? -pixels : pixels, ratio, width, height);
  if (!r) {
    text_bitmap b;
#ifdef DRAWDO_NATIVE_FONTS
    if (key.style) {
      if (!drawdo_text_raster_styled(text, font, scale, width, height, &b)) return false;
    } else
#endif
    if (!drawdo_text_raster_render(text, pixels, width, height, alternate, ratio, &b))
      return false;
    drawdo_text_compact(&b);
    r = drawdo_cache_insert_font(&cache, key, text, alternate ? -pixels : pixels, ratio, width, height, b.size,
                     build, &b);
    free(b.pixels);
    if (!r)
      return false;
  }
  *out =
      (ui_label){r->view, r->width / scale, r->height / scale, r->content_width / scale, r->color};
  return true;
}
bool drawdo_text_scaled(ui_label *out, const char *text, float size, float scale, float max_width,
                    float max_height, bool alternate, float target_scale) {
  return label(out, text, (ui_font){.size = size}, scale, max_width, max_height,
               alternate, target_scale, (cache_font){0});
}
#ifdef DRAWDO_NATIVE_FONTS
bool drawdo_text_styled(ui_label *out, const char *text, ui_font font, float scale, float width, float height) {
  if (!out || !text || !drawdo_text_font_normalize(&font) ||
      !(scale > 0 && scale <= 64 && width > 0 && height >= 0 &&
        width * scale < (float)INT_MAX && height * scale < (float)INT_MAX)) return false;
  // Normalized weight is nonzero, so styled labels never alias legacy ones.
  uint64_t style = ((uint64_t)font.face << 32) | (font.family << 16) |
                   ((unsigned)font.italic << 12) | font.weight;
  return label(out, text, font, scale, width, height, false, scale, (cache_font){style, scale});
}
#endif
static void encode(const ui_scene *s, float w, float h, float scale, sg_buffer vertices, int offset,
                   sg_pipeline shapes, sg_pipeline sprites, const ui_pixel_rect *limit) {
  for (size_t i = 0; i < s->length; ++i) {
    ui_batch b = s->batches[i];
    ui_rect r = b.clip;
    int x = (int)lroundf(r.x * scale), y = (int)lroundf(r.y * scale);
    int right = (int)lroundf((r.x + r.w) * scale), bottom = (int)lroundf((r.y + r.h) * scale);
    if (limit) {
      if (x < limit->left) x = limit->left;
      if (y < limit->top) y = limit->top;
      if (right > limit->right) right = limit->right;
      if (bottom > limit->bottom) bottom = limit->bottom;
    }
    if (right <= x || bottom <= y)
      continue;
    sg_apply_scissor_rect(x, y, right - x, bottom - y, true);
    sg_bindings bindings = {.vertex_buffers[0] = vertices, .vertex_buffer_offsets[0] = offset};
    if (b.texture) {
      sg_apply_pipeline(sprites);
      text_vs_params_t params = {.fb_size = {w / scale, h / scale}};
      sg_apply_uniforms(UB_text_vs_params, &SG_RANGE(params));
      bindings.views[VIEW_tex] = (sg_view){b.texture};
      bindings.samplers[SMP_smp] = sampler;
    } else {
      sg_apply_pipeline(shapes);
      shape_params_t params = {.fb_size = {w / scale, h / scale}};
      sg_apply_uniforms(UB_shape_params, &SG_RANGE(params));
    }
    sg_apply_bindings(&bindings);
    sg_draw((int)b.first, (int)b.count, 1);
  }
  sg_apply_scissor_rect(0, 0, (int)w, (int)h, true);
}
bool drawdo_render_to_screen(ui_scene *s, float w, float h, float scale) {
  if (s->failed || s->count > INT_MAX)
    return false;
  if (!s->count)
    return true;
  if (capacity < s->count) {
    sg_destroy_buffer(buffer);
    buffer =
        sg_make_buffer(&(sg_buffer_desc){.size = s->capacity * sizeof(ui_vertex),
                                         .usage = {.vertex_buffer = true, .dynamic_update = true}});
    if (sg_query_buffer_state(buffer) != SG_RESOURCESTATE_VALID)
      return false;
    capacity = s->capacity;
  }
  if (s->dirty || resident != s) {
    sg_update_buffer(buffer, &(sg_range){s->vertices, s->count * sizeof(ui_vertex)});
    s->dirty = false;
    resident = s;
  }
  encode(s, w, h, scale, buffer, 0, shape, sprite, NULL);
  return true;
}

void drawdo_destroy_texture(ui_target *t) {
  if (t->attachment)
    sg_destroy_view((sg_view){t->attachment});
  drawdo_destroy_image(&t->texture);
  *t = (ui_target){0};
}
static bool allocate_target(ui_target *t, int w, int h) {
  if (t->width == w && t->height == h)
    return true;
  drawdo_destroy_texture(t);
  sg_image image = sg_make_image(&(sg_image_desc){.usage.color_attachment = true,
                                                  .width = w,
                                                  .height = h,
                                                  .pixel_format = SG_PIXELFORMAT_RGBA8,
                                                  .sample_count = 1});
  t->texture.image = image.id;
  if (sg_query_image_state(image) == SG_RESOURCESTATE_VALID) {
    sg_view color = sg_make_view(&(sg_view_desc){.color_attachment.image = image});
    sg_view texture = sg_make_view(&(sg_view_desc){.texture.image = image});
    t->attachment = color.id;
    t->texture.view = texture.id;
    if (sg_query_view_state(color) == SG_RESOURCESTATE_VALID &&
        sg_query_view_state(texture) == SG_RESOURCESTATE_VALID) {
      t->width = w;
      t->height = h;
      return true;
    }
  }
  drawdo_destroy_texture(t);
  return false;
}
bool drawdo_render_to_texture(ui_target *t, const ui_scene *s, int w, int h, float scale) {
  return drawdo_repaint_texture(t, s, w, h, scale, (ui_pixel_rect){0, 0, w, h});
}
bool drawdo_repaint_texture(ui_target *t, const ui_scene *s, int w, int h, float scale, ui_pixel_rect r) {
  bool reuse = t->attachment && t->width == w && t->height == h;
  if (s->failed || s->count > (INT_MAX / 2) / sizeof(ui_vertex) || w <= 0 || h <= 0 ||
      !(scale > 0) || !allocate_target(t, w, h))
    return false;
  if (r.left < 0) r.left = 0;
  if (r.top < 0) r.top = 0;
  if (r.right > w) r.right = w;
  if (r.bottom > h) r.bottom = h;
  if (reuse && (r.left >= r.right || r.top >= r.bottom)) return true;
  bool partial = reuse && (r.left || r.top || r.right < w || r.bottom < h);
  /* Multiple passes may precede a single commit. Give each its own slice,
   * leaving the retained display buffer untouched. */
  size_t bytes = s->count * sizeof(ui_vertex);
  int offset = 0;
  if (bytes) {
    if (!stream.id || sg_query_buffer_will_overflow(stream, bytes)) {
      sg_destroy_buffer(stream);
      stream = sg_make_buffer(
          &(sg_buffer_desc){.size = bytes < 512 * 1024 ? 512 * 1024 : bytes,
                            .usage = {.vertex_buffer = true, .stream_update = true}});
      if (sg_query_buffer_state(stream) != SG_RESOURCESTATE_VALID) {
        sg_destroy_buffer(stream);
        stream = (sg_buffer){0};
        return false;
      }
    }
    offset = sg_append_buffer(stream, &(sg_range){s->vertices, bytes});
  }
  sg_begin_pass(&(sg_pass){.attachments.colors[0] = {t->attachment},
                           .action.colors[0] = {.load_action = partial ? SG_LOADACTION_LOAD : SG_LOADACTION_CLEAR,
                                                .clear_value = {0, 0, 0, 0},
                                                .store_action = SG_STOREACTION_STORE}});
  if (partial) {
    sg_apply_scissor_rect(r.left, r.top, r.right - r.left, r.bottom - r.top, true);
    sg_apply_pipeline(target_clear);
    shape_params_t params = {.fb_size = {1, 1}};
    sg_apply_uniforms(UB_shape_params, &SG_RANGE(params));
    sg_apply_bindings(&(sg_bindings){.vertex_buffers[0] = clear_triangle});
    sg_draw(0, 3, 1);
  }
  encode(s, w, h, scale, stream, offset, target_shape, target_sprite, partial ? &r : NULL);
  sg_end_pass();
  return true;
}
void drawdo_draw_texture(ui_canvas c, const ui_target *t, ui_rect box) {
  ui_rect uv = sg_query_features().origin_top_left ? (ui_rect){0, 0, 1, 1} : (ui_rect){0, 1, 1, -1};
  drawdo_draw_sprite(c, t->texture.view, box, uv, 0xffffffff);
}
