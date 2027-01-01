#define SOKOL_DUMMY_BACKEND
#define SOKOL_GFX_IMPL
#include "genesis_graphics.h"
#include <stdlib.h>

void test_graphics(void) {
  if (genesis_surface_create((GenesisSurfaceConfig){64, 32, 0})) abort();
  sg_setup(&(sg_desc){0});
  if (genesis_surface_create((GenesisSurfaceConfig){-1, 32, 0})) abort();
  if (genesis_surface_create((GenesisSurfaceConfig){64, 32, SG_PIXELFORMAT_DEPTH})) abort();
  GenesisSurface *s = genesis_surface_create((GenesisSurfaceConfig){64, 32, 0});
  if (!s || s->format != SG_PIXELFORMAT_RGBA8 || s->width != 64 || s->height != 32) abort();
  sg_image image = s->image;
  sg_view texture = s->texture, color = s->color;
  if (sg_query_view_state(texture) != SG_RESOURCESTATE_VALID ||
      sg_query_view_state(color) != SG_RESOURCESTATE_VALID) abort();
  genesis_surface_destroy(s);
  if (sg_query_view_state(texture) != SG_RESOURCESTATE_INVALID ||
      sg_query_view_state(color) != SG_RESOURCESTATE_INVALID ||
      sg_query_image_state(image) != SG_RESOURCESTATE_INVALID) abort();
  genesis_surface_destroy(NULL);
  sg_shutdown();
}
