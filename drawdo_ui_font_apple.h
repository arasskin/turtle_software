#ifndef DRAWDO_UI_FONT_APPLE_H
#define DRAWDO_UI_FONT_APPLE_H
#include "drawdo_ui_font.h"
bool drawdo_ui_text_font_normalize(DrawdoUiFont *font);
void drawdo_ui_text_font_shutdown(void);
#ifdef __OBJC__
#import <AppKit/AppKit.h>
NSDictionary *drawdo_ui_text_font_attributes(DrawdoUiFont font, NSMutableParagraphStyle *style);
#endif
#endif
