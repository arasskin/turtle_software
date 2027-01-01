#ifndef DRAWDO_TEXT_BUFFERS_EDITOR_H
#define DRAWDO_TEXT_BUFFERS_EDITOR_H
#include "drawdo_text_buffers_text.h"
typedef struct DrawdoTextBuffersEditorRect {
  float x, y, w, h;
} DrawdoTextBuffersEditorRect;
typedef struct DrawdoTextBuffersEditorOptions {
  DrawdoTextBuffersEditorRect bounds; /* Platform pixels; caller owns layout. */
  float font_pixels;
  uint32_t foreground, background; /* RGBA. */
  bool multiline, live;
  const char *label;
  bool place_at_point;
  float point_x, point_y; /* Initial hit test, pixels relative to bounds origin. */
  bool embedded;          /* Persistent native view; tapping focuses it, blur leaves it visible. */
  bool retain_on_submit;  /* Non-live overlay: freeze on Done until drawdo_text_buffers_editor_release(). */
  bool submit_on_return;
  const char *font_name;
  /* Local x axis in screen space. (0,0) defaults to identity. The origin
   * stays at bounds.x/y, dimensions and selection points stay local. */
  float axis_x, axis_y;
  bool centered; /* Center a single-line field within its bounds. */
} DrawdoTextBuffersEditorOptions;
enum DrawdoTextBuffersEditorEvents {
  EDITOR_TEXT = 1,
  EDITOR_SELECTION = 2,
  EDITOR_COMPOSITION = 4,
  EDITOR_SUBMITTED = 8,
  EDITOR_CANCELLED = 16,
  EDITOR_ACK = 32,
  EDITOR_REJECTED = 64,
  EDITOR_ERROR = 128
};
typedef void (*DrawdoTextBuffersEditorCallback)(void *, const char *);
/* App-owned, zero-init. Only native mailbox delivery is cross-thread.
 * One active session per application. Screens may borrow this session.
 * Poll flags last until the next poll. Callback text is borrowed for the call.
 * Callback must not reopen/poll/destroy this session recursively. */
typedef struct DrawdoTextBuffersEditorSession {
  DrawdoTextBuffersBuffer buffer;
  ContainersBytes delivered;
  DrawdoTextBuffersEditorOptions options;
  uint64_t id, native_revision;
  unsigned events;
  bool active, pending, retained;
  DrawdoTextBuffersEditorCallback callback;
  void *context;
} DrawdoTextBuffersEditorSession;
bool drawdo_text_buffers_editor_open(DrawdoTextBuffersEditorSession *, const char *, DrawdoTextBuffersEditorOptions, DrawdoTextBuffersEditorCallback, void *);
void drawdo_text_buffers_editor_poll(DrawdoTextBuffersEditorSession *);
void drawdo_text_buffers_editor_cancel(DrawdoTextBuffersEditorSession *);
void drawdo_text_buffers_editor_free(DrawdoTextBuffersEditorSession *);
/* Call after the replacement scene is presented. Cancel/free also release it. */
void drawdo_text_buffers_editor_release(DrawdoTextBuffersEditorSession *);
bool drawdo_text_buffers_editor_layout(DrawdoTextBuffersEditorSession *, DrawdoTextBuffersEditorRect);
/* Commands are acknowledged asynchronously by poll. Rejected while composing
 * or a command is outstanding. A race with newer native input sets REJECTED;
 * poll restores the latest native snapshot, never overwrites newer typing.
 * Caller can retry/rebase against that snapshot. UTF-8 byte positions. */
bool drawdo_text_buffers_editor_set(DrawdoTextBuffersEditorSession *, const char *, size_t, size_t anchor, size_t caret);
bool drawdo_text_buffers_editor_select(DrawdoTextBuffersEditorSession *, size_t anchor, size_t caret);
bool drawdo_text_buffers_editor_move_to(DrawdoTextBuffersEditorSession *, size_t byte, bool extend);
bool drawdo_text_buffers_editor_replace(DrawdoTextBuffersEditorSession *, size_t start, size_t end, const char *, size_t);
#endif
