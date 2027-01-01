#include "genesis_internal.h"
#include <math.h>
#include <stdlib.h>

struct Genesis {
  GenesisConfig config;
  DatafriendWatch *watch;
  GenesisProgram program;
  double deadline;
  bool dirty, executing;
};

void genesis_request_frame_at(Genesis *app, double deadline) {
  if (!app || !isfinite(deadline)) return;
  if (deadline < 0) deadline = 0;
  if (deadline >= app->deadline) return;
  app->deadline = deadline;
  if (app->config.schedule) app->config.schedule(app->config.context, deadline);
}

void genesis_request_frame(Genesis *app) {
  genesis_request_frame_at(app, 0);
}

static void genesis_edited(void *context, DatafriendView *view) {
  (void)view;
  Genesis *app = context;
  app->dirty = true;
  if (app->watch) genesis_request_frame(app);
}

static void genesis_stop(Genesis *app) {
  if (app->program.shutdown) app->program.shutdown();
  genesis_unload(&app->program);
}

bool genesis_restart(Genesis *app) {
  if (!app || app->executing) return false;
  GenesisProgram next = {0};
  GenesisSources *snapshot = genesis_snapshot(app->watch->result);
  if (!snapshot || genesis_compile(&next, snapshot) != GENESIS_RELOADED) return false;

  app->executing = true;
  app->dirty = false;
  genesis_stop(app);
  app->program = next;
  app->program.init(app, app->config.data);
  genesis_request_frame(app);
  app->executing = false;
  return true;
}

Genesis *genesis_open(GenesisConfig config) {
  if (!config.program || !config.data || config.program == config.data) return NULL;
  Genesis *app = calloc(1, sizeof *app);
  if (!app) return NULL;
  app->config = config;
  app->deadline = INFINITY;
  app->watch = datafriend_watch_query(config.program, (DatafriendQuerySpec){.all = true},
                              (DatafriendClosure){genesis_edited, app});
  if (!app->watch || !genesis_restart(app)) {
    genesis_close(app);
    return NULL;
  }
  return app;
}

static GenesisReload genesis_update(Genesis *app) {
  app->dirty = false;
  GenesisSources *snapshot = genesis_snapshot(app->watch->result);
  if (!snapshot) return GENESIS_COMPILE_ERROR;
  return genesis_compile(&app->program, snapshot);
}

GenesisReload genesis_reload(Genesis *app) {
  if (!app || app->executing) return GENESIS_COMPILE_ERROR;
  GenesisReload result = genesis_update(app);
  if (result == GENESIS_RELOADED) genesis_request_frame(app);
  return result;
}

GenesisReload genesis_frame(Genesis *app, const GenesisFrame *frame) {
  if (!app || app->executing || !frame || !frame->targets || !frame->target_count ||
      (frame->event_count && !frame->events))
    return GENESIS_INVALID_FRAME;
  for (unsigned i = 1; i < frame->target_count; ++i)
    for (unsigned j = 0; j < i; ++j)
      if (frame->targets[i].id == frame->targets[j].id) return GENESIS_INVALID_FRAME;
  app->executing = true;
  app->deadline = INFINITY;
  GenesisReload result = app->dirty ? genesis_update(app) : GENESIS_UNCHANGED;
  app->program.frame(frame);
  app->executing = false;
  return result;
}

void genesis_close(Genesis *app) {
  if (!app || app->executing) return;
  app->executing = true;
  app->config.schedule = NULL;
  if (app->watch) datafriend_watch_remove(app->config.program, &app->watch);
  genesis_stop(app);
  free(app);
}
