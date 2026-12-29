#include "native/macos/mac.h"
#include "sokol/sokol_app.h"
#include "sokol/sokol_gfx.h"
#include "sokol/sokol_glue.h"
#include "sokol/sokol_log.h"
#include "ui/gpu.h"
#include "ui/view.h"
#include <stdio.h>
#include <stdlib.h>

/* Normalized control points survive a reload and scale with the window. */
static const uint32_t coords[] = {DF_TRANSIENT | 1, DF_TRANSIENT | 2,
                                  DF_TRANSIENT | 3, DF_TRANSIENT | 4};
static df_store *store;
static df_watch *curve;
static df_edit changes;
static ui_scene scene;
static bool dirty = true;
static int drag = -1;

static void changed(void *unused, df_view *view) {
  (void)unused;
  (void)view;
  dirty = true;
}

static void commit(void) {
  if (df_edit_apply(store, &changes) != DF_OK) {
    fprintf(stderr, "Edit failed: %s\n", df_store_error(store));
    sapp_quit();
  }
}

static void reset(void) {
  const double values[] = {.18, .02, .82, .98};
  for (int i = 0; i < 4; i++)
    df_set(&changes, 0, coords[i], df_real(values[i]));
  commit();
}

static void init(void) {
  sg_setup(&(sg_desc){.environment = sglue_environment(), .logger.func = slog_func,
                     .image_pool_size = 512, .view_pool_size = 512});
  df_buffer error = {0};
  const char *dir = drawdo_mac_data_directory();
  if (dir)
    store = df_store_open_scoped(&(df_options){dir, "curves", DF_ASYNC, 0}, &error);
  if (!store || !drawdo_gpu_open()) {
    fprintf(stderr, "Cannot initialize Curves: %.*s\n", (int)error.size,
            error.data ? (const char *)error.data : "");
    exit(1);
  }
  reset();
#ifdef DRAWDO_RELOAD
  drawdo_mac_reload_start(store, NULL);
#endif
  curve = df_watch_entity(store, 0, coords, 4, (df_closure){changed, NULL});
  if (!curve) {
    fprintf(stderr, "Cannot watch curve: %s\n", df_store_error(store));
    exit(1);
  }
}

static ui_rect plot(void) {
  float k = sapp_dpi_scale();
  return (ui_rect){44, 52, fmaxf(1, sapp_widthf() / k - 88), fmaxf(1, sapp_heightf() / k - 132)};
}

static ui_point handle(ui_rect box, df_view *view, int i) {
  return (ui_point){box.x + box.w * drawdo_view_real(view, coords[i]),
                    box.y + box.h * drawdo_view_real(view, coords[i + 1])};
}

static void label(ui_canvas c, const char *text, float x, float y, float size, uint32_t tint) {
  ui_label l;
  if (drawdo_text(&l, text, size, sapp_dpi_scale(), c.clip.w - x, 0))
    drawdo_draw_label(c, l, x, roundf(y - l.h / 2), tint);
}

static ui_point mix(ui_point a, ui_point b, float t) {
  return (ui_point){a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}

static void draw(ui_canvas c, df_view *view) {
  const uint32_t ink = 0x26233bff, orange = 0xe95326ff;
  ui_rect r = plot();
  ui_point a = {r.x, r.y + r.h * .82f}, b = {r.x + r.w, r.y + r.h * .18f};
  ui_point p = handle(r, view, 0), q = handle(r, view, 2);
  float foot = c.clip.h - 48;
  for (float y = 24; y < foot - 8; y += 20)
    for (float x = 24; x < c.clip.w - 8; x += 20)
      drawdo_draw_dot(c, (ui_point){x, y}, 1, 0xd7d7d8ff);
  drawdo_draw_line(c, a, p, 1.5f, orange);
  drawdo_draw_line(c, b, q, 1.5f, orange);
  /* Interpolate from a straight chord to the editable cubic. */
  for (int j = 0; j <= 16; j++) {
    ui_point path[101];
    for (int i = 0; i <= 100; i++) {
      float t = i / 100.f;
      ui_point left = mix(mix(a, p, t), mix(p, q, t), t);
      ui_point right = mix(mix(p, q, t), mix(q, b, t), t);
      path[i] = mix(mix(a, b, t), mix(left, right, t), j / 16.f);
    }
    drawdo_draw_path(c, path, 101, j == 16 ? 4 : 1.2f, j == 16 ? 0x4937cdff : 0x7053ed30 + 8 * j);
  }
  drawdo_draw_dot(c, a, 6, ink);
  drawdo_draw_dot(c, b, 6, ink);
  for (int i = 0; i <= 2; i += 2) {
    ui_point pos = i ? q : p;
    drawdo_draw_dot(c, pos, drag == i ? 14 : 10, orange);
    drawdo_draw_dot(c, pos, 5, 0xffffffff);
    char text[48];
    snprintf(text, sizeof(text), "%.2f, %.2f", drawdo_view_real(view, coords[i]),
             1 - drawdo_view_real(view, coords[i + 1]));
    label(c, text, pos.x + (pos.x > c.clip.w - 110 ? -80 : 17), pos.y, 13, ink);
  }
  drawdo_draw_rect(c, (ui_rect){0, foot, c.clip.w, 48}, 0xffffffff);
  drawdo_draw_rect(c, (ui_rect){0, foot, c.clip.w, 1}, 0xe2e1eaff);
  label(c, "Cubic Bézier", 22, foot + 24, 16, ink);
  if (c.clip.w > 450)
    label(c, "Drag the orange handles", 145, foot + 24, 14, 0x676476ff);
  if (c.clip.w > 210)
    label(c, "R  Reset", c.clip.w - 78, foot + 24, 14, ink);
}

static void frame(void) {
  float k = sapp_dpi_scale();
  if (dirty) {
    dirty = false;
    drawdo_text_begin();
    ui_rect bounds = {0, 0, sapp_widthf() / k, sapp_heightf() / k};
    draw(drawdo_begin_scene(&scene, bounds), curve->result);
  }
  sg_begin_pass(&(sg_pass){.action.colors[0] = {.load_action = SG_LOADACTION_CLEAR,
                                                .clear_value = {.98f, .98f, .99f, 1}},
                           .swapchain = sglue_swapchain()});
  bool ok = drawdo_render_to_screen(&scene, sapp_widthf(), sapp_heightf(), k);
  sg_end_pass();
  sg_commit();
  if (!ok) {
    fprintf(stderr, "Cannot submit scene\n");
    sapp_quit();
    return;
  }
#ifdef DRAWDO_RELOAD
  drawdo_mac_reload_frame(store, drag >= 0);
#endif
}

static float unit(float x) { return fminf(1, fmaxf(0, x)); }

static void event(const sapp_event *e) {
  if (e->type == SAPP_EVENTTYPE_RESIZED)
    dirty = true;
  if (e->type == SAPP_EVENTTYPE_KEY_DOWN && e->key_code == SAPP_KEYCODE_R && !e->key_repeat)
    reset();
  if (e->type == SAPP_EVENTTYPE_UNFOCUSED ||
      (e->type == SAPP_EVENTTYPE_MOUSE_UP && e->mouse_button == SAPP_MOUSEBUTTON_LEFT)) {
    drag = -1;
    dirty = true;
  }
  float k = sapp_dpi_scale();
  ui_point mouse = {e->mouse_x / k, e->mouse_y / k};
  ui_rect box = plot();
  if (e->type == SAPP_EVENTTYPE_MOUSE_DOWN && e->mouse_button == SAPP_MOUSEBUTTON_LEFT) {
    if (sapp_widthf() / k > 210 && mouse.y > sapp_heightf() / k - 48 &&
        mouse.x > sapp_widthf() / k - 90) {
      reset();
      return;
    }
    for (int i = 0; i <= 2; i += 2) {
      ui_point p = handle(box, curve->result, i);
      if (hypotf(mouse.x - p.x, mouse.y - p.y) < 16)
        drag = i;
    }
    dirty = true;
  }
  if (e->type == SAPP_EVENTTYPE_MOUSE_MOVE && drag >= 0) {
    df_set(&changes, 0, coords[drag], df_real(unit((mouse.x - box.x) / box.w)));
    df_set(&changes, 0, coords[drag + 1], df_real(unit((mouse.y - box.y) / box.h)));
    commit();
  }
}

static void cleanup(void) {
  df_watch_remove(store, &curve);
  df_edit_free(&changes);
  df_buffer error = {0};
  df_store_close(store, &error);
  df_free(error.data);
  drawdo_free_scene(&scene);
  drawdo_gpu_close();
  sg_shutdown();
}

sapp_desc sokol_main(int argc, char **argv) {
  (void)argc;
  (void)argv;
  return (sapp_desc){.window_title = "Curves", .width = 860, .height = 560, .high_dpi = true,
                     .init_cb = init, .frame_cb = frame, .event_cb = event,
                     .cleanup_cb = cleanup, .logger.func = slog_func};
}
