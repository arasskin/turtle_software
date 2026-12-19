#ifndef DRAWDO_MACOS_EDITOR_H
#define DRAWDO_MACOS_EDITOR_H
#include "text_buffers/native.h"
// AppKit operations run on the main thread, after editor_apple_init(NSWindow *).
void editor_macos_focus(void);
// Limit edits in the active control. Zero removes the limit.
void editor_macos_limit(size_t bytes);
#endif
