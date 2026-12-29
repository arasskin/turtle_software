#ifndef DRAWDO_MACOS_EDITOR_H
#define DRAWDO_MACOS_EDITOR_H
#include "text_buffers/native.h"
// AppKit operations run on the main thread, after drawdo_editor_apple_init(NSWindow *).
void drawdo_editor_macos_focus(void);
// Limit edits in the active control. Zero removes the limit.
void drawdo_editor_macos_limit(size_t bytes);
#endif
