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
} GenesisSurface;

GenesisSurface *genesis_surface_create(GenesisSurfaceConfig config);
void genesis_surface_destroy(GenesisSurface *surface);
#endif
