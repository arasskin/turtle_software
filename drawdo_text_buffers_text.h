#ifndef DRAWDO_TEXT_BUFFERS_TEXT_H
#define DRAWDO_TEXT_BUFFERS_TEXT_H
#include "containers_bytes.h"
/* All public positions are UTF-8 byte boundaries. Native adapters translate
 * UTF-16 explicitly. User-visible grapheme/word movement belongs to the native
 * editor; move_to sets an exact logical position, not a visual column. */
typedef enum DrawdoTextBuffersAffinity { TEXT_BEFORE, TEXT_AFTER } DrawdoTextBuffersAffinity;
typedef struct DrawdoTextBuffersBuffer {
  ContainersBytes bytes;
  size_t anchor, caret;
  DrawdoTextBuffersAffinity anchor_affinity, caret_affinity;
  size_t marked_start, marked_end;
  bool composing;
  uint64_t revision;
} DrawdoTextBuffersBuffer;
bool drawdo_text_buffers_valid(const char *text, size_t size);
bool drawdo_text_buffers_boundary(const char *text, size_t size, size_t byte);
bool drawdo_text_buffers_to_utf16(const char *text, size_t size, size_t byte, size_t *units);
bool drawdo_text_buffers_from_utf16(const char *text, size_t size, size_t units, size_t *byte);
/* Set resets selection to end and clears composition. Input must not alias the
 * buffer for set/replace. Failed operations leave content and selection intact. */
bool drawdo_text_buffers_set(DrawdoTextBuffersBuffer *, const char *, size_t);
bool drawdo_text_buffers_select(DrawdoTextBuffersBuffer *, size_t anchor, size_t caret);
bool drawdo_text_buffers_move_to(DrawdoTextBuffersBuffer *, size_t byte, bool extend);
bool drawdo_text_buffers_mark(DrawdoTextBuffersBuffer *, size_t start, size_t end, bool composing);
/* Replace [start,end), remapping selection with explicit endpoint affinities.
 * Programmatic replacements during native composition are rejected. */
bool drawdo_text_buffers_replace(DrawdoTextBuffersBuffer *, size_t start, size_t end, const char *, size_t);
/* Replaces the selected range and collapses the caret after inserted text. */
bool drawdo_text_buffers_insert(DrawdoTextBuffersBuffer *, const char *, size_t);
void drawdo_text_buffers_free(DrawdoTextBuffersBuffer *);
#endif
