// This code runs inside MIR. The host lends the parent two database handles
// and source text through its test target. The parent owns the child runtime.
#include "genesis.h"
#include "target.h"

static Genesis *parent, *child;

static void wake(void *context, double deadline) {
  genesis_request_frame_at(context, deadline);
}

void init(Genesis *app, DatafriendDatabase *data) { parent = app; }

void frame(const GenesisFrame *f) {
  Target *out = f->targets[0].surface;
  if (!child) {
    GenesisFile file = {"main.c", out->raw_source};
    if (!genesis_write_program(out->program, &file, 1)) return;
    child = genesis_open((GenesisConfig){.program = out->program, .data = out->data,
                                        .schedule = wake, .context = parent});
    if (!child) return;
  }
  GenesisFrame nested = *f;
  GenesisTarget target = f->targets[0];
  target.surface = &out->value;
  nested.targets = &target;
  nested.target_count = 1;
  out->result = genesis_frame(child, &nested);
  genesis_request_frame_at(parent, f->time + 7);
}

void shutdown(void) {
  genesis_close(child);
}
