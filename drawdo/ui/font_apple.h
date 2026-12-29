#ifndef DRAWDO_FONT_APPLE_H
#define DRAWDO_FONT_APPLE_H
#include "font.h"
bool drawdo_text_font_normalize(ui_font *font);
void drawdo_text_font_shutdown(void);
#ifdef __OBJC__
#import <AppKit/AppKit.h>
NSDictionary *drawdo_text_font_attributes(ui_font font, NSMutableParagraphStyle *style);
#endif
#endif
