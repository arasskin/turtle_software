#include "drawdo_text_buffers_native.h"
static bool drawdo_text_buffers_equal(const ContainersBytes *b, const char *s, size_t n) {
  return b->size == n && (!n || !memcmp(b->data, s, n));
}
bool drawdo_text_buffers_editor_open(DrawdoTextBuffersEditorSession *s, const char *text, DrawdoTextBuffersEditorOptions options, DrawdoTextBuffersEditorCallback cb,
                 void *ctx) {
  drawdo_text_buffers_editor_cancel(s);
  options.retain_on_submit = options.retain_on_submit && !options.live && !options.embedded;
  if (!drawdo_text_buffers_set(&s->buffer, text, strlen(text)) ||
      !containers_bytes_set(&s->delivered, text, strlen(text)))
    return false;
  s->options = options;
  s->callback = cb;
  s->context = ctx;
  s->native_revision = 0;
  s->events = 0;
  s->pending = false;
  s->active = drawdo_text_buffers_platform_editor_open(s->id, text, options);
  if (!s->active) {
    s->callback = NULL;
    s->context = NULL;
    s->events = EDITOR_ERROR;
  }
  return s->active;
}
void drawdo_text_buffers_editor_cancel(DrawdoTextBuffersEditorSession *s) {
  if (s->active || s->retained)
    drawdo_text_buffers_platform_editor_close(s->id);
  ++s->id;
  s->active = s->pending = s->retained = false;
  s->callback = NULL;
  s->context = NULL;
  s->events = EDITOR_CANCELLED;
  drawdo_text_buffers_mark(&s->buffer, 0, 0, false);
}
void drawdo_text_buffers_editor_release(DrawdoTextBuffersEditorSession *s) {
  if (!s->retained)
    return;
  drawdo_text_buffers_platform_editor_close(s->id);
  s->retained = false;
}
void drawdo_text_buffers_editor_free(DrawdoTextBuffersEditorSession *s) {
  drawdo_text_buffers_editor_cancel(s);
  drawdo_text_buffers_free(&s->buffer);
  containers_bytes_free(&s->delivered);
  /* Preserve generation so late callbacks cannot match a reused session. */
}
bool drawdo_text_buffers_editor_receive(DrawdoTextBuffersEditorSession *s, const DrawdoTextBuffersEditorSnapshot *event) {
  if (!s->active || event->id != s->id || event->revision <= s->native_revision)
    return false;
  const char *text = containers_bytes_string(&event->text);
  size_t n = event->text.size, anchor, caret, start = 0, end = 0;
  bool composing = event->marked_start >= 0 && event->marked_end >= 0;
  if (event->anchor < 0 || event->caret < 0 || !drawdo_text_buffers_valid(text, n) ||
      !drawdo_text_buffers_from_utf16(text, n, (size_t)event->anchor, &anchor) ||
      !drawdo_text_buffers_from_utf16(text, n, (size_t)event->caret, &caret) ||
      (composing && (!drawdo_text_buffers_from_utf16(text, n, (size_t)event->marked_start, &start) ||
                     !drawdo_text_buffers_from_utf16(text, n, (size_t)event->marked_end, &end) || start > end))) {
    s->events |= EDITOR_ERROR;
    return false;
  }
  bool changed = !drawdo_text_buffers_equal(&s->buffer.bytes, text, n);
  unsigned flags = event->events;
  if (changed)
    flags |= EDITOR_TEXT;
  if (s->buffer.anchor != anchor || s->buffer.caret != caret)
    flags |= EDITOR_SELECTION;
  if (s->buffer.composing != composing || s->buffer.marked_start != start ||
      s->buffer.marked_end != end)
    flags |= EDITOR_COMPOSITION;
  /* Reserve before adopting the event, so failure preserves the last accepted
   * contents. Poll terminates the session and reports EDITOR_ERROR on failure. */
  bool deliver =
      !(flags & EDITOR_CANCELLED) && !composing &&
      ((flags & EDITOR_SUBMITTED) || (s->options.live && !drawdo_text_buffers_equal(&s->delivered, text, n)));
  if (deliver && !containers_array_reserve(&s->delivered.data, &s->delivered.capacity, n + 1, 1)) {
    s->events |= EDITOR_ERROR;
    return false;
  }
  if (changed && !drawdo_text_buffers_set(&s->buffer, text, n)) {
    s->events |= EDITOR_ERROR;
    return false;
  }
  drawdo_text_buffers_select(&s->buffer, anchor, caret);
  drawdo_text_buffers_mark(&s->buffer, start, end, composing);
  s->native_revision = event->revision;
  s->events |= flags;
  if (flags & (EDITOR_ACK | EDITOR_REJECTED))
    s->pending = false;
  if (flags & (EDITOR_SUBMITTED | EDITOR_CANCELLED))
    s->active = s->pending = false;
  if (flags & EDITOR_SUBMITTED)
    s->retained = s->options.retain_on_submit && !(flags & EDITOR_CANCELLED);
  if (deliver) {
    containers_bytes_set(&s->delivered, text, n);
    if (s->callback)
      s->callback(s->context, containers_bytes_string(&s->buffer.bytes));
  }
  if (!s->active) {
    s->callback = NULL;
    s->context = NULL;
  }
  return true;
}
void drawdo_text_buffers_editor_poll(DrawdoTextBuffersEditorSession *s) {
  s->events = 0;
  DrawdoTextBuffersEditorSnapshot event = {0};
  if (drawdo_text_buffers_platform_editor_poll(&event)) {
    if (!drawdo_text_buffers_editor_receive(s, &event) && (s->events & EDITOR_ERROR)) {
      drawdo_text_buffers_editor_cancel(s);
      s->events |= EDITOR_ERROR;
    }
    containers_bytes_free(&event.text);
  }
}
bool drawdo_text_buffers_editor_layout(DrawdoTextBuffersEditorSession *s, DrawdoTextBuffersEditorRect r) {
  if (!s->active)
    return false;
  DrawdoTextBuffersEditorRect old = s->options.bounds;
  if (old.x == r.x && old.y == r.y && old.w == r.w && old.h == r.h)
    return true;
  if (!drawdo_text_buffers_platform_editor_layout(s->id, r))
    return false;
  s->options.bounds = r;
  return true;
}
bool drawdo_text_buffers_editor_set(DrawdoTextBuffersEditorSession *s, const char *text, size_t n, size_t anchor, size_t caret) {
  size_t a, c;
  if (!s->active || s->pending || s->buffer.composing || n == SIZE_MAX || !drawdo_text_buffers_valid(text, n) ||
      !drawdo_text_buffers_to_utf16(text, n, anchor, &a) || !drawdo_text_buffers_to_utf16(text, n, caret, &c))
    return false;
  /* Bridge accepts C strings; caller's span need not have a terminator. */
  ContainersBytes copy = {0};
  bool ok = containers_bytes_set(&copy, text, n) &&
            drawdo_text_buffers_platform_editor_set(s->id, s->native_revision, containers_bytes_string(&copy), a, c);
  containers_bytes_free(&copy);
  if (ok)
    s->pending = true;
  return ok;
}
bool drawdo_text_buffers_editor_select(DrawdoTextBuffersEditorSession *s, size_t anchor, size_t caret) {
  return drawdo_text_buffers_editor_set(s, containers_bytes_string(&s->buffer.bytes), s->buffer.bytes.size, anchor, caret);
}
bool drawdo_text_buffers_editor_move_to(DrawdoTextBuffersEditorSession *s, size_t byte, bool extend) {
  return drawdo_text_buffers_editor_select(s, extend ? s->buffer.anchor : byte, byte);
}
bool drawdo_text_buffers_editor_replace(DrawdoTextBuffersEditorSession *s, size_t start, size_t end, const char *text, size_t n) {
  if (!s->active || s->pending || s->buffer.composing)
    return false;
  DrawdoTextBuffersBuffer next = {0};
  bool ok = drawdo_text_buffers_set(&next, containers_bytes_string(&s->buffer.bytes), s->buffer.bytes.size) &&
            drawdo_text_buffers_select(&next, s->buffer.anchor, s->buffer.caret);
  next.anchor_affinity = s->buffer.anchor_affinity;
  next.caret_affinity = s->buffer.caret_affinity;
  ok = ok && drawdo_text_buffers_replace(&next, start, end, text, n) &&
       drawdo_text_buffers_editor_set(s, containers_bytes_string(&next.bytes), next.bytes.size, next.anchor, next.caret);
  drawdo_text_buffers_free(&next);
  return ok;
}
