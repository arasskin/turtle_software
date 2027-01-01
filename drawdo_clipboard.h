#ifndef DRAWDO_CLIPBOARD_H
#define DRAWDO_CLIPBOARD_H
#include "containers_bytes.h"
/* Synchronous UTF-8 text operations. Get only in response to a paste action.
 * No text returns an empty string; failure preserves out. Caller frees out.
 * Input must be valid UTF-8 without embedded NUL. Apple: main thread only. */
bool drawdo_clipboard_set(const char *utf8);
bool drawdo_clipboard_get(ContainersBytes *out);
#endif
