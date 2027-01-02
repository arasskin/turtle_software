#include "genesis.h"

static int count;

void init(Genesis *app, DatafriendDatabase *data) {
  (void)app;
  (void)data;
  count = 0;
}

void frame(const GenesisFrame *f) {
  count += 1;
  *(int *)f->targets[0].surface = count;
}
