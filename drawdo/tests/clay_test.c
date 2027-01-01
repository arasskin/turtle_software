#include "drawdo_ui_clay.h"
#include <assert.h>
#include <string.h>

static int labels, custom_calls;
static float expected_scale;

bool drawdo_ui_text(DrawdoUiLabel *out, const char *text, float size, float scale, float w, float h) {
  assert(size == 12 && scale == expected_scale && w > 0 && h == 0);
  float width = 4 * strlen(text);
  *out = (DrawdoUiLabel){.view = 4, .w = width, .h = 12, .content_width = width};
  ++labels;
  return true;
}

static bool custom(DrawdoUiCanvas c, const Clay_RenderCommand *cmd) {
  assert(cmd->renderData.custom.customData == &custom_calls);
  DrawdoUiRect r = c.clip;
  switch (custom_calls++) {
  case 0: assert(r.x == 10 && r.y == 20 && r.w == 40 && r.h == 30); break;
  case 1: assert(r.x == 10 && r.y == 0 && r.w == 40 && r.h == 100); break;
  case 2: assert(r.x == 0 && r.y == 0 && r.w == 100 && r.h == 100); break;
  default: assert(false);
  }
  return true;
}

static void test_clips(DrawdoUiClay *d, DrawdoUiCanvas c) {
  DrawdoUiImage image = {.view = 42};
  Clay_RenderCommand check = {.commandType = CLAY_RENDER_COMMAND_TYPE_CUSTOM,
                              .renderData.custom.customData = &custom_calls};
  Clay_RenderCommand pop = {.commandType = CLAY_RENDER_COMMAND_TYPE_SCISSOR_END};
  Clay_RenderCommand list[] = {
    {.commandType = CLAY_RENDER_COMMAND_TYPE_SCISSOR_START,
     .boundingBox = {10, 7, 40, 12}, .renderData.clip.horizontal = true},
    {.commandType = CLAY_RENDER_COMMAND_TYPE_SCISSOR_START,
     .boundingBox = {5, 20, 75, 30}, .renderData.clip.vertical = true},
    check, pop, check, pop, check,
    {.commandType = CLAY_RENDER_COMMAND_TYPE_BORDER, .boundingBox = {0, 0, 40, 20},
     .renderData.border = {.width = {2, 1, 3, 1, 0}, .color = {255, 0, 0, 255},
                           .cornerRadius = {3, 3, 3, 3}}},
    {.commandType = CLAY_RENDER_COMMAND_TYPE_IMAGE, .boundingBox = {0, 0, 10, 10},
     .renderData.image.imageData = &image},
  };
  Clay_RenderCommandArray commands = {.length = sizeof list / sizeof *list, .internalArray = list};
  assert(drawdo_ui_clay_draw(d, c, commands, custom));
  assert(custom_calls == 3 && c.scene->length >= 2);
  assert(c.scene->batches[c.scene->length-1].texture == 42);
  commands = (Clay_RenderCommandArray){.length = 1, .internalArray = &pop};
  assert(!drawdo_ui_clay_draw(d, c, commands, NULL));
  assert(drawdo_ui_clay_error(d));
}

static void layout(DrawdoUiClay *d, DrawdoUiCanvas c, float w) {
  expected_scale = c.pixel_scale;
  drawdo_ui_clay_begin(d, 100, 100, c.pixel_scale);
  assert(!drawdo_ui_clay_error(d));
  CLAY({.id = CLAY_ID("Box"), .layout.sizing.width = CLAY_SIZING_FIXED(w)}) {
    CLAY_TEXT(CLAY_STRING("hello world"), CLAY_TEXT_CONFIG({.fontSize = 12, .textColor = {255,255,255,255}}));
  }
  Clay_RenderCommandArray commands = Clay_EndLayout();
  int lines = w < 44 ? 2 : 1;
  assert(commands.length == lines);
  for (int i = 0; i < lines; ++i) {
    Clay_RenderCommand *cmd = &commands.internalArray[i];
    assert(cmd->commandType == CLAY_RENDER_COMMAND_TYPE_TEXT);
    assert(cmd->renderData.text.stringContents.length == (lines == 2 ? 5 : 11));
  }
  labels = 0;
  assert(drawdo_ui_clay_draw(d, c, commands, NULL) && labels == lines);
  assert(Clay_GetElementData(CLAY_ID("Box")).boundingBox.width == w);
}

// A layout-only target has no render command. It still participates in
// interaction and inherits each axis of its enclosing clips.
struct studio_interaction { int marker; };
static const struct studio_interaction click = {1};
static int visits;
static void visit(Clay_ElementId id, Clay_BoundingBox b, const struct studio_interaction *machine,
                  bool disabled, const char *file, uint32_t line, const char *function) {
  assert(machine == &click && disabled && line && file && !strcmp(function, "test_hit"));
  assert(id.id == CLAY_ID("Transparent").id && b.x == 0 && b.y == 0 && b.width == 30 && b.height == 40);
  ++visits;
}
static void test_hit(DrawdoUiClay *d) {
  drawdo_ui_clay_begin(d, 100, 100, 1);
  Clay_SetInteractionVisitor(visit);
  CLAY({.layout.sizing = {CLAY_SIZING_FIXED(30), CLAY_SIZING_FIXED(80)}, .clip.horizontal = true}) {
    CLAY({.layout.sizing = {CLAY_SIZING_FIXED(80), CLAY_SIZING_FIXED(40)}, .clip.vertical = true}) {
      CLAY({.id = CLAY_ID("Transparent"), .interaction = &click, .disabled = true,
            .layout.sizing = {CLAY_SIZING_FIXED(70), CLAY_SIZING_FIXED(70)}}) {
        assert(Clay_GetOpenElementId() == CLAY_ID("Transparent").id);
      }
    }
  }
  Clay_EndLayout();
  assert(!drawdo_ui_clay_error(d) && visits == 1);
  Clay_SetInteractionVisitor(NULL);
}

int main(void) {
  DrawdoUiScene scene = {0};
  DrawdoUiCanvas c = drawdo_ui_begin_scene_scaled(&scene, (DrawdoUiRect){0,0,100,100}, 1);
  DrawdoUiClay *a = drawdo_ui_clay_create(NULL);
  assert(a);
  test_hit(a);
  layout(a, c, 30);
  Clay_Context *first = Clay_GetCurrentContext();
  DrawdoUiClay *b = drawdo_ui_clay_create(NULL);
  assert(b && Clay_GetCurrentContext() == first);
  layout(b, c, 80);
  assert(Clay_GetCurrentContext() != first);
  test_clips(b, c);
  c.pixel_scale = 2;
  layout(b, c, 30);
  layout(a, c, 80);
  drawdo_ui_clay_destroy(b);
  assert(Clay_GetCurrentContext() == first);
  drawdo_ui_clay_destroy(a);
  assert(!Clay_GetCurrentContext());
  drawdo_ui_free_scene(&scene);
}
