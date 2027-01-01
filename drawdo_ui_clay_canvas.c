#include "drawdo_ui_clay.h"
#include "containers_array.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

struct DrawdoUiClay {
  Clay_Context *context;
  DrawdoUiClayLabel label;
  float scale;
  char *text;
  DrawdoUiRect *clips;
  size_t text_capacity, clip_capacity;
  char error[256];
  unsigned char arena[];
};

static void drawdo_ui_report(Clay_ErrorData error) {
  DrawdoUiClay *d = error.userData;
  if (d->error[0]) return;
  size_t n = (size_t)error.errorText.length;
  if (n >= sizeof d->error) n = sizeof d->error - 1;
  memcpy(d->error, error.errorText.chars, n);
  d->error[n] = 0;
}
static bool drawdo_ui_fail(DrawdoUiClay *d, const char *message) {
  if (!d->error[0]) strcpy(d->error, message);
  return false;
}
const char *drawdo_ui_clay_error(const DrawdoUiClay *d) {
  return d->error[0] ? d->error : NULL;
}
static bool drawdo_ui_label_for(DrawdoUiClay *d, DrawdoUiLabel *out, Clay_StringSlice slice,
                      uint16_t font, uint16_t size, uint16_t spacing) {
  if (slice.length <= 0 || !slice.chars || !size) return drawdo_ui_fail(d, "Invalid Clay text or font size");
  if (!containers_array_reserve(&d->text, &d->text_capacity, (size_t)slice.length + 1, 1))
    return drawdo_ui_fail(d, "Clay text allocation failed");
  memcpy(d->text, slice.chars, (size_t)slice.length);
  d->text[slice.length] = 0;
  if (d->label) {
    if (d->label(out, d->text, font, size, spacing, d->scale)) return true;
  } else {
    if (font || spacing) return drawdo_ui_fail(d, "Provide a label callback for custom fonts or spacing");
    // A zero height requests a single unwrapped line. Clay owns line breaking.
    if (drawdo_ui_text(out, d->text, size, d->scale, 16384 / d->scale, 0)) return true;
  }
  return drawdo_ui_fail(d, "Clay text measurement or drawing failed");
}
static Clay_Dimensions drawdo_ui_measure(Clay_StringSlice slice, Clay_TextElementConfig *cfg, void *user) {
  DrawdoUiLabel l;
  if (!slice.length || !drawdo_ui_label_for(user, &l, slice, cfg->fontId, cfg->fontSize, cfg->letterSpacing))
    return (Clay_Dimensions){0, cfg->fontSize};
  return (Clay_Dimensions){l.content_width, l.h};
}
DrawdoUiClay *drawdo_ui_clay_create(DrawdoUiClayLabel label) {
  Clay_Context *previous = Clay_GetCurrentContext();
  Clay_SetCurrentContext(NULL);
  size_t size = Clay_MinMemorySize();
  DrawdoUiClay *d = calloc(1, sizeof(*d) + size);
  if (d) {
    d->label = label;
    d->context = Clay_Initialize(Clay_CreateArenaWithCapacityAndMemory(size, d->arena),
                                 (Clay_Dimensions){0}, (Clay_ErrorHandler){drawdo_ui_report, d});
    if (!d->context || d->error[0]) {
      free(d);
      d = NULL;
    }
  }
  Clay_SetCurrentContext(previous);
  return d;
}
void drawdo_ui_clay_destroy(DrawdoUiClay *d) {
  if (!d) return;
  if (d->context == Clay_GetCurrentContext()) Clay_SetCurrentContext(NULL);
  free(d->text);
  free(d->clips);
  free(d);
}
void drawdo_ui_clay_begin(DrawdoUiClay *d, float width, float height, float scale) {
  Clay_SetCurrentContext(d->context);
  Clay_SetMeasureTextFunction(drawdo_ui_measure, d);
  d->error[0] = 0;
  if (!(scale > 0 && isfinite(scale))) scale = 1;
  if (d->scale && d->scale != scale) Clay_ResetMeasureTextCache();
  d->scale = scale;
  Clay_SetLayoutDimensions((Clay_Dimensions){fmaxf(0,width), fmaxf(0,height)});
  Clay_BeginLayout();
}
static uint32_t drawdo_ui_channel(float value) {
  return (uint32_t)(fminf(255, fmaxf(0, value)) + .5f);
}
static uint32_t drawdo_ui_tint(Clay_Color c) {
  return drawdo_ui_channel(c.r) << 24 | drawdo_ui_channel(c.g) << 16 | drawdo_ui_channel(c.b) << 8 | drawdo_ui_channel(c.a);
}

// The same perimeter serves the fill and the inset border. A corner with
// no radius collapses to one point, preserving a square join.
enum { Steps = 8, Perimeter = 4 * (Steps + 1) };
static void drawdo_ui_perimeter(DrawdoUiPoint *points, DrawdoUiRect r, Clay_CornerRadius radii, Clay_BorderWidth inset) {
  float radius[] = {radii.topLeft, radii.topRight, radii.bottomRight, radii.bottomLeft};
  for (int i = 0; i < 4; ++i) {
    bool right = i == 1 || i == 2, bottom = i >= 2;
    float w = right ? inset.right : inset.left, h = bottom ? inset.bottom : inset.top;
    float a = fminf(fminf(r.w, r.h) * .5f, fmaxf(0, radius[i]));
    float rx = fmaxf(0, a-w), ry = fmaxf(0, a-h);
    float x = r.x + (right ? r.w-w-rx : w+rx), y = r.y + (bottom ? r.h-h-ry : h+ry);
    for (int j = 0; j <= Steps; ++j) {
      float angle = (2 + i + (float)j/Steps) * 1.57079632679f;
      *points++ = (DrawdoUiPoint){x + rx*cosf(angle), y + ry*sinf(angle)};
    }
  }
}
static bool drawdo_ui_rounded(Clay_CornerRadius r) {
  return r.topLeft || r.topRight || r.bottomLeft || r.bottomRight;
}
static void drawdo_ui_fill(DrawdoUiCanvas c, DrawdoUiRect r, Clay_CornerRadius radius, uint32_t color) {
  if (!drawdo_ui_rounded(radius)) {
    drawdo_ui_draw_rect(c, r, color);
    return;
  }
  DrawdoUiPoint points[Perimeter];
  drawdo_ui_perimeter(points, r, radius, (Clay_BorderWidth){0});
  drawdo_ui_draw_convex(c, points, Perimeter, color);
}
static void drawdo_ui_border(DrawdoUiCanvas c, DrawdoUiRect r, Clay_BorderRenderData b) {
  Clay_BorderWidth w = b.width;
  uint32_t color = drawdo_ui_tint(b.color);
  if (w.left+w.right >= r.w || w.top+w.bottom >= r.h) {
    drawdo_ui_fill(c, r, b.cornerRadius, color);
    return;
  }
  if (!drawdo_ui_rounded(b.cornerRadius)) {
    if (w.top) drawdo_ui_draw_rect(c, (DrawdoUiRect){r.x,r.y,r.w,w.top}, color);
    if (w.bottom) drawdo_ui_draw_rect(c, (DrawdoUiRect){r.x,r.y+r.h-w.bottom,r.w,w.bottom}, color);
    float h = r.h-w.top-w.bottom;
    if (w.left) drawdo_ui_draw_rect(c, (DrawdoUiRect){r.x,r.y+w.top,w.left,h}, color);
    if (w.right) drawdo_ui_draw_rect(c, (DrawdoUiRect){r.x+r.w-w.right,r.y+w.top,w.right,h}, color);
    return;
  }
  DrawdoUiPoint outer[Perimeter], inner[Perimeter];
  drawdo_ui_perimeter(outer, r, b.cornerRadius, (Clay_BorderWidth){0});
  drawdo_ui_perimeter(inner, r, b.cornerRadius, w);
  for (unsigned i = 0; i < Perimeter; ++i) {
    unsigned j = (i+1)%Perimeter;
    drawdo_ui_draw_convex(c, (DrawdoUiPoint[]){outer[i], outer[j], inner[j], inner[i]}, 4, color);
  }
}
bool drawdo_ui_clay_draw(DrawdoUiClay *d, DrawdoUiCanvas c, Clay_RenderCommandArray commands, DrawdoUiClayCustom custom) {
  if (d->error[0]) return false;
  size_t depth = 0;
  for (int32_t i = 0; i < commands.length; ++i) {
    const Clay_RenderCommand *cmd = &commands.internalArray[i];
    Clay_BoundingBox b = cmd->boundingBox;
    DrawdoUiRect r = {b.x, b.y, b.width, b.height};
    const Clay_RenderData *data = &cmd->renderData;
    switch (cmd->commandType) {
    case CLAY_RENDER_COMMAND_TYPE_NONE: break;
    case CLAY_RENDER_COMMAND_TYPE_RECTANGLE:
      drawdo_ui_fill(c, r, data->rectangle.cornerRadius, drawdo_ui_tint(data->rectangle.backgroundColor));
      break;
    case CLAY_RENDER_COMMAND_TYPE_BORDER:
      drawdo_ui_border(c, r, data->border);
      break;
    case CLAY_RENDER_COMMAND_TYPE_TEXT: {
      Clay_TextRenderData t = data->text;
      if (!t.stringContents.length) break;
      DrawdoUiLabel l;
      if (!drawdo_ui_label_for(d, &l, t.stringContents, t.fontId, t.fontSize, t.letterSpacing)) return false;
      drawdo_ui_draw_label(c, l, r.x, r.y + (r.h-l.h)*.5f, drawdo_ui_tint(t.textColor));
      break;
    }
    case CLAY_RENDER_COMMAND_TYPE_IMAGE: {
      const DrawdoUiImage *image = data->image.imageData;
      if (!image || !image->view) return drawdo_ui_fail(d, "Clay image requires a Drawdo image");
      uint32_t color = drawdo_ui_tint(data->image.backgroundColor);
      drawdo_ui_draw_sprite(c, image->view, r, (DrawdoUiRect){0,0,1,1}, color ? color : 0xffffffff);
      break;
    }
    case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START: {
      if (!containers_array_reserve(&d->clips, &d->clip_capacity, depth+1, sizeof(*d->clips)))
        return drawdo_ui_fail(d, "Clay clip stack allocation failed");
      d->clips[depth++] = c.clip;
      DrawdoUiRect clip = drawdo_ui_clip(c, r).clip;
      if (data->clip.horizontal != data->clip.vertical && !c.b) {
        if (data->clip.vertical) { clip.x = c.clip.x; clip.w = c.clip.w; }
        else { clip.y = c.clip.y; clip.h = c.clip.h; }
      }
      c.clip = clip;
      break;
    }
    case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END:
      if (!depth) return drawdo_ui_fail(d, "Unbalanced Clay scissor");
      c.clip = d->clips[--depth];
      break;
    case CLAY_RENDER_COMMAND_TYPE_CUSTOM:
      if (!custom || !custom(c, cmd)) return drawdo_ui_fail(d, "Unhandled custom Clay command");
      break;
    default: return drawdo_ui_fail(d, "Unknown Clay command");
    }
  }
  if (depth) return drawdo_ui_fail(d, "Unbalanced Clay scissor");
  return !c.scene->failed || drawdo_ui_fail(d, "Drawdo scene allocation failed");
}
