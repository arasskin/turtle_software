#include "genesis_graphics.h"
#include <stdlib.h>

void genesis_surface_destroy(GenesisSurface *s) {
  if (!s) return;
  if (s->texture.id) sg_destroy_view(s->texture);
  if (s->color.id) sg_destroy_view(s->color);
  if (s->image.id) sg_destroy_image(s->image);
  free(s);
}

GenesisSurface *genesis_surface_create(GenesisSurfaceConfig c) {
  if (!sg_isvalid()) return NULL;
  int limit = sg_query_limits().max_image_size_2d;
  if (c.width <= 0 || c.height <= 0 || c.width > limit || c.height > limit) return NULL;
  if (!c.format) c.format = SG_PIXELFORMAT_RGBA8;
  if (c.format <= SG_PIXELFORMAT_NONE || c.format >= _SG_PIXELFORMAT_NUM) return NULL;
  sg_pixelformat_info info = sg_query_pixelformat(c.format);
  if (!info.render || !info.sample || info.depth) return NULL;

  GenesisSurface *s = calloc(1, sizeof *s);
  if (!s) return NULL;
  s->width = c.width;
  s->height = c.height;
  s->format = c.format;
  s->image = sg_make_image(&(sg_image_desc){
      .width = c.width, .height = c.height, .pixel_format = c.format,
      .usage.color_attachment = true, .sample_count = 1});
  if (sg_query_image_state(s->image) != SG_RESOURCESTATE_VALID) goto fail;
  s->color = sg_make_view(&(sg_view_desc){.color_attachment.image = s->image});
  if (sg_query_view_state(s->color) != SG_RESOURCESTATE_VALID) goto fail;
  s->texture = sg_make_view(&(sg_view_desc){.texture.image = s->image});
  if (sg_query_view_state(s->texture) != SG_RESOURCESTATE_VALID) goto fail;
  return s;

fail:
  genesis_surface_destroy(s);
  return NULL;
}
