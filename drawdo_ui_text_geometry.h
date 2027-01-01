#ifndef DRAWDO_UI_TEXT_GEOMETRY_H
#define DRAWDO_UI_TEXT_GEOMETRY_H
#include "drawdo_ui.h"

// Same logical points, font and constraints as drawdo_ui_text. A zero height
// requests a single line. Ranges are half-open UTF-8 byte offsets.
typedef struct {
  const char *text;
  unsigned length;
  float font, scale, width, height;
} DrawdoUiTextLayout;
typedef struct { unsigned start, end; } DrawdoUiTextRange;
typedef struct {
  unsigned offset;
  DrawdoUiTextRange word, paragraph;
} DrawdoUiTextHit;

bool drawdo_ui_get_text_hit(const DrawdoUiTextLayout *line, float x, float y, DrawdoUiTextHit *hit);
bool drawdo_ui_get_text_caret(const DrawdoUiTextLayout *line, unsigned offset, DrawdoUiRect *caret);
// Returns total count even when the caller supplies fewer slots.
unsigned drawdo_ui_get_text_rects(const DrawdoUiTextLayout *line, unsigned start, unsigned end,
                           DrawdoUiRect *rects, unsigned capacity);

#include "drawdo_ui_font.h"
typedef struct {
  const char *text;
  unsigned length;
  DrawdoUiFont font;
  float scale, width, height;
} DrawdoUiStyledTextLayout;
bool drawdo_ui_get_styled_text_hit(const DrawdoUiStyledTextLayout *, float x, float y, DrawdoUiTextHit *);
bool drawdo_ui_get_styled_text_caret(const DrawdoUiStyledTextLayout *, unsigned offset, DrawdoUiRect *);
unsigned drawdo_ui_get_styled_text_rects(const DrawdoUiStyledTextLayout *, unsigned start, unsigned end,
                                  DrawdoUiRect *, unsigned capacity);
#endif
