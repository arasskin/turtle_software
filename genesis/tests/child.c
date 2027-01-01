#include "genesis.h"
#include "datafriend_spaces.h"

static Genesis *self;
static DatafriendDatabase *model;
enum { Counter = 1, Count = 1000 };

void init(Genesis *app, DatafriendDatabase *data) {
  self = app;
  model = data;
  DatafriendEdit edit = {0};
  DatafriendAttribute count = {Count, df_integer_value, df_persistent, df_local};
  if (!datafriend_ensure_attribute(&edit, model, count) || datafriend_edit_apply(model, &edit) != DF_OK)
    model = NULL;
  datafriend_edit_free(&edit);
}

void frame(const GenesisFrame *f) {
  if (!model) return;
  DatafriendValue value;
  int64_t count = 0;
  if (datafriend_get(model, Counter, Count, &value) == DF_OK) datafriend_value_int(value, &count);
  for (unsigned i = 0; i < f->event_count; ++i)
    if (f->events[i].type == GENESIS_POINTER_DOWN) count += 1;
  DatafriendEdit edit = {0};
  if (datafriend_set(&edit, Counter, Count, datafriend_int(count)) && datafriend_edit_apply(model, &edit) == DF_OK)
    for (unsigned i = 0; i < f->target_count; ++i)
      *(int *)f->targets[i].surface = (int)count;
  datafriend_edit_free(&edit);
  genesis_request_frame_at(self, f->time + 11);
}
