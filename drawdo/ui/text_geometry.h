#ifndef DRAWDO_UI_TEXT_GEOMETRY_H
#define DRAWDO_UI_TEXT_GEOMETRY_H
#include "ui/ui.h"

// Same logical points, font and constraints as drawdo_text. A zero height
// requests a single line. Ranges are half-open UTF-8 byte offsets.
typedef struct {
  const char *text;
  unsigned length;
  float font, scale, width, height;
} ui_text_layout;
typedef struct { unsigned start, end; } ui_text_range;
typedef struct {
  unsigned offset;
  ui_text_range word, paragraph;
} ui_text_hit;

bool drawdo_get_text_hit(const ui_text_layout *line, float x, float y, ui_text_hit *hit);
bool drawdo_get_text_caret(const ui_text_layout *line, unsigned offset, ui_rect *caret);
// Returns total count even when the caller supplies fewer slots.
unsigned drawdo_get_text_rects(const ui_text_layout *line, unsigned start, unsigned end,
                           ui_rect *rects, unsigned capacity);

#include "font.h"
typedef struct {
  const char *text;
  unsigned length;
  ui_font font;
  float scale, width, height;
} ui_styled_text_layout;
bool drawdo_get_styled_text_hit(const ui_styled_text_layout *, float x, float y, ui_text_hit *);
bool drawdo_get_styled_text_caret(const ui_styled_text_layout *, unsigned offset, ui_rect *);
unsigned drawdo_get_styled_text_rects(const ui_styled_text_layout *, unsigned start, unsigned end,
                                  ui_rect *, unsigned capacity);
#endif
