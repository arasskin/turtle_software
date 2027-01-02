#define SOKOL_DUMMY_BACKEND
#define SOKOL_GFX_IMPL
#include "genesis_graphics.h"
#include <stdlib.h>

void test_graphics(DatafriendDatabase *program, DatafriendDatabase *data) {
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
  // The host must observe writes from MIR before commit, including two
  // writes to the same surface within one host frame.
  GenesisFile source = {
      "main.c",
      "#include \"genesis_graphics.h\"\n"
      "void init(Genesis *app, DatafriendDatabase *data) {}\n"
      "void frame(const GenesisFrame *f) {\n"
      "  if (f->time == 0) return;\n"
      "  GenesisSurface *out = f->targets[0].surface;\n"
      "  sg_pass pass = {0};\n"
      "  pass.attachments.colors[0] = out->color;\n"
      "  sg_begin_pass(&pass);\n"
      "  genesis_surface_end_pass(out);\n"
      "}\n"};
  if (s->content_version || !genesis_write_program(program, &source, 1)) abort();
  Genesis *app = genesis_open((GenesisConfig){.program = program, .data = data});
  if (!app) abort();
  GenesisTarget target = {.surface = s};
  GenesisFrame frame = {.targets = &target, .target_count = 1};
  if (genesis_frame(app, &frame) != GENESIS_UNCHANGED || s->content_version) abort();
  frame.time = 1;
  for (unsigned i = 1; i <= 2; ++i)
    if (genesis_frame(app, &frame) != GENESIS_UNCHANGED || s->content_version != i) abort();
  sg_commit();
  frame.time = 0;
  if (genesis_frame(app, &frame) != GENESIS_UNCHANGED || s->content_version != 2) abort();
  genesis_close(app);
  genesis_surface_mark_written(s);
  if (s->content_version != 3) abort();
  s->content_version = UINT64_MAX;
  genesis_surface_mark_written(s);
  if (s->content_version != 1) abort();
  genesis_surface_destroy(s);
  if (sg_query_view_state(texture) != SG_RESOURCESTATE_INVALID ||
      sg_query_view_state(color) != SG_RESOURCESTATE_INVALID ||
      sg_query_image_state(image) != SG_RESOURCESTATE_INVALID) abort();
  genesis_surface_destroy(NULL);
  sg_shutdown();
}
