#ifndef DRAWDO_TEXT_BUFFERS_APPLE_MACOS_H
#define DRAWDO_TEXT_BUFFERS_APPLE_MACOS_H
#include "drawdo_text_buffers_native.h"
// AppKit operations run on the main thread, after drawdo_text_buffers_editor_apple_init(NSWindow *).
void drawdo_text_buffers_editor_macos_focus(void);
// Limit edits in the active control. Zero removes the limit.
void drawdo_text_buffers_editor_macos_limit(size_t bytes);
#endif
