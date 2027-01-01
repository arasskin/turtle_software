#ifndef DRAWDO_UI_CLAY_H
#define DRAWDO_UI_CLAY_H
#include "clay/clay.h"
#include "drawdo_ui_gpu.h"

// One reusable arena per independently laid out surface. Use serially on
// the rendering thread. Begin selects this context and calls Clay_BeginLayout.
// Finish with Clay_EndLayout() to inspect the commands or resolved bounds.
typedef struct DrawdoUiClay DrawdoUiClay;
// A label callback receives a temporary terminated copy of a Clay text slice.
// NULL selects Drawdo's system font (fontId 0, normal letter spacing).
typedef bool (*DrawdoUiClayLabel)(DrawdoUiLabel *, const char *text, uint16_t fontId,
                                uint16_t fontSize, uint16_t letterSpacing, float scale);
typedef bool (*DrawdoUiClayCustom)(DrawdoUiCanvas, const Clay_RenderCommand *);
DrawdoUiClay *drawdo_ui_clay_create(DrawdoUiClayLabel label);
void drawdo_ui_clay_destroy(DrawdoUiClay *);
void drawdo_ui_clay_begin(DrawdoUiClay *, float width, float height, float pixel_scale);
// Commands and their text must remain live through drawing. Image data
// points to a DrawdoUiImage. Custom commands are handed the current clipped canvas.
bool drawdo_ui_clay_draw(DrawdoUiClay *, DrawdoUiCanvas, Clay_RenderCommandArray, DrawdoUiClayCustom);
const char *drawdo_ui_clay_error(const DrawdoUiClay *);
#endif
