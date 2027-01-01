#ifndef DRAWDO_TEXT_BUFFERS_NATIVE_H
#define DRAWDO_TEXT_BUFFERS_NATIVE_H
#include "drawdo_text_buffers_editor.h"
/* Internal native bridge. Positions use UTF-16 code units; -1 means no marked
 * range. Snapshots carry monotonic native revision and session generation.
 * A mailbox may coalesce snapshots, but must preserve ACK/REJECTED/end flags. */
typedef struct DrawdoTextBuffersEditorSnapshot {
  uint64_t id, revision;
  ContainersBytes text;
  int64_t anchor, caret, marked_start, marked_end;
  unsigned events;
} DrawdoTextBuffersEditorSnapshot;
bool drawdo_text_buffers_platform_editor_open(uint64_t, const char *, DrawdoTextBuffersEditorOptions);
bool drawdo_text_buffers_platform_editor_poll(DrawdoTextBuffersEditorSnapshot *);
/* Optional mailbox wake. Install/remove on the owner thread. Called by the
 * native producer; it must only signal the owner, never poll/reenter editing.
 * Passing NULL unregisters and waits for an in-flight notification on Android. */
void drawdo_text_buffers_editor_native_notify(void (*wake)(void));
bool drawdo_text_buffers_platform_editor_set(uint64_t id, uint64_t expected_revision, const char *, size_t anchor_utf16,
                         size_t caret_utf16);
bool drawdo_text_buffers_platform_editor_layout(uint64_t, DrawdoTextBuffersEditorRect);
/* End an overlay through the same native submit path as the Return key. */
void drawdo_text_buffers_platform_editor_submit(uint64_t);
void drawdo_text_buffers_platform_editor_close(uint64_t);
/* Shared snapshot adoption is public to the bridge and host regression tests. */
bool drawdo_text_buffers_editor_receive(DrawdoTextBuffersEditorSession *, const DrawdoTextBuffersEditorSnapshot *);
#if defined(__APPLE__)
void drawdo_text_buffers_editor_apple_init(void *window);
#endif
#endif
