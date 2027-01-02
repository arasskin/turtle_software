#ifndef GENESIS_GRAPHICS_H
#define GENESIS_GRAPHICS_H
#include "genesis.h"
#include "sokol_gfx.h"

typedef struct {
  int width, height; // Physical pixels.
  sg_pixel_format format; // Zero defaults to RGBA8.
} GenesisSurfaceConfig;

// A single-sample color output. Pass it through GenesisTarget.surface.
// The creator owns the surface. Borrowers may render into it or sample it in
// a later pass on the same device. Only the outer host calls sg_commit().
typedef struct GenesisSurface {
  int width, height;
  sg_pixel_format format;
  sg_image image;
  sg_view color, texture;
  uint64_t content_version; // Per texture. Zero until its first write.
} GenesisSurface;

GenesisSurface *genesis_surface_create(GenesisSurfaceConfig config);
void genesis_surface_destroy(GenesisSurface *surface);

// Publish a write to subsequent readers on the same graphics queue. This
// signals neither GPU completion nor a request to run another frame.
static inline void genesis_surface_mark_written(GenesisSurface *surface) {
  if (++surface->content_version == 0) surface->content_version = 1;
}

// Use in place of sg_end_pass for a pass writing this surface.
static inline void genesis_surface_end_pass(GenesisSurface *surface) {
  sg_end_pass();
  genesis_surface_mark_written(surface);
}
#endif
