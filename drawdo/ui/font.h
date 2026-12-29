#ifndef DRAWDO_UI_FONT_H
#define DRAWDO_UI_FONT_H
#include "ui.h"

// macOS. Use the rendering thread. A zero face selects the system family.
// Imported faces supply their own weight and slant. The family still
// selects tab and ligature policy and the fallback for a released face.
typedef uint32_t ui_font_id;
enum { UI_FONT_SYSTEM, UI_FONT_MONOSPACE };
typedef struct {
  float size;       // Logical points
  ui_font_id face;
  unsigned family;
  unsigned weight;  // 100..900 in hundreds, zero means regular
  bool italic;
} ui_font;
typedef struct {
  float advance;    // Width of a zero
  float line_height, ascent, descent;
} ui_font_metrics;

// Copies a single OTF/TTF face. Each successful registration owns one
// reference. Zero means invalid input or the process budget was reached.
ui_font_id drawdo_font_register(const void *bytes, size_t length);
void drawdo_font_unregister(ui_font_id face);
bool drawdo_font_measure(ui_font font, ui_font_metrics *out);
#endif
