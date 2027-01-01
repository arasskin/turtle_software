#ifndef DRAWDO_UI_FONT_H
#define DRAWDO_UI_FONT_H
#include "drawdo_ui.h"

// macOS. Use the rendering thread. A zero face selects the system family.
// Imported faces supply their own weight and slant. The family still
// selects tab and ligature policy and the fallback for a released face.
typedef uint32_t DrawdoUiFontId;
enum { UI_FONT_SYSTEM, UI_FONT_MONOSPACE };
typedef struct {
  float size;       // Logical points
  DrawdoUiFontId face;
  unsigned family;
  unsigned weight;  // 100..900 in hundreds, zero means regular
  bool italic;
} DrawdoUiFont;
typedef struct {
  float advance;    // Width of a zero
  float line_height, ascent, descent;
} DrawdoUiFontMetrics;

// Copies a single OTF/TTF face. Each successful registration owns one
// reference. Zero means invalid input or the process budget was reached.
DrawdoUiFontId drawdo_ui_font_register(const void *bytes, size_t length);
void drawdo_ui_font_unregister(DrawdoUiFontId face);
bool drawdo_ui_font_measure(DrawdoUiFont font, DrawdoUiFontMetrics *out);
#endif
