#ifndef LITTLEBEAR_HEAP_H
#define LITTLEBEAR_HEAP_H
#include "containers_arena.h"
#include <fcntl.h>
#include <unistd.h>
enum { LB_SIZE_CLASSES = 89, LB_INVALID_CLASS = UINT8_MAX, LB_MAX_VALUE = UINT16_MAX };
typedef struct LittlebearHeapSlot {
  int next_slab_index;
  uint64_t file_offset;
} LittlebearHeapSlot;
typedef struct LittlebearHeap {
  uint64_t high_watermark, limit;
  LittlebearHeapSlot size_class_heads[LB_SIZE_CLASSES];
  ContainersArena slab_allocator;
} LittlebearHeap;
typedef struct LittlebearFile {
  int file_descriptor;
  LittlebearHeap file_allocator;
  bool has_error;
} LittlebearFile;
typedef struct LittlebearOffset {
  uint64_t offset;
  bool has_error;
} LittlebearOffset;
static inline LittlebearFile littlebear_file_create(const char *path, size_t limit) {
  LittlebearFile f = CT_ZERO;
  size_t i;
  f.file_descriptor = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
  f.has_error = true;
  if (f.file_descriptor < 0)
    return f;
  f.file_allocator.slab_allocator = containers_arena_create(sizeof(LittlebearHeapSlot), 8192);
  if (containers_arena_bad(&f.file_allocator.slab_allocator)) {
    close(f.file_descriptor);
    f.file_descriptor = -1;
    return f;
  }
  f.file_allocator.limit = limit;
  for (i = 0; i < LB_SIZE_CLASSES; ++i)
    f.file_allocator.size_class_heads[i].next_slab_index = -1;
  f.has_error = false;
  return f;
}
static inline void littlebear_file_destroy(LittlebearFile *f) {
  containers_arena_destroy(&f->file_allocator.slab_allocator);
  if (f->file_descriptor >= 0)
    close(f->file_descriptor);
  f->file_descriptor = -1;
}
static inline uint8_t littlebear_size_class(size_t bytes) {
  uint32_t last;
  unsigned log2, sub;
  if (!bytes || bytes > LB_MAX_VALUE)
    return LB_INVALID_CLASS;
  if (bytes <= 32)
    return 0;
  last = (uint32_t)(bytes - 1);
  log2 = 31 - containers_clz32(last);
  sub = (last >> (log2 - 3)) & 7;
  return (uint8_t)(1 + (log2 - 5) * 8 + sub);
}
static inline uint32_t littlebear_slot_size(uint8_t index) {
  unsigned log2;
  if (index >= LB_SIZE_CLASSES)
    return 0;
  if (!index)
    return 32;
  --index;
  log2 = index / 8 + 5;
  return (1u << log2) + ((index % 8 + 1u) << (log2 - 3));
}
static inline LittlebearOffset littlebear_heap_reserve(LittlebearHeap *a, size_t size) {
  LittlebearOffset out = {0, true};
  uint8_t cl = littlebear_size_class(size);
  LittlebearHeapSlot *head;
  uint32_t fitting;
  int i;
  if (cl == LB_INVALID_CLASS)
    return out;
  head = &a->size_class_heads[cl];
  i = head->next_slab_index;
  if (i != -1) {
    LittlebearHeapSlot *s = (LittlebearHeapSlot *)containers_arena_at(&a->slab_allocator, i);
    out.offset = s->file_offset;
    head->next_slab_index = s->next_slab_index;
    containers_arena_release(&a->slab_allocator, i);
    out.has_error = false;
    return out;
  }
  fitting = littlebear_slot_size(cl);
  if (a->high_watermark <= a->limit && fitting <= a->limit - a->high_watermark) {
    out.offset = a->high_watermark;
    a->high_watermark += fitting;
    out.has_error = false;
  }
  return out;
}
static inline int littlebear_heap_prepare(LittlebearHeap *a) {
  return containers_arena_reserve(&a->slab_allocator);
}
static inline void littlebear_heap_cancel(LittlebearHeap *a, int ticket) {
  if (ticket != -1)
    containers_arena_release(&a->slab_allocator, ticket);
}
static inline void littlebear_heap_release_prepared(LittlebearHeap *a, uint64_t offset, size_t size, int ticket) {
  LittlebearHeapSlot *head = &a->size_class_heads[littlebear_size_class(size)],
               *s = (LittlebearHeapSlot *)containers_arena_at(&a->slab_allocator, ticket);
  s->file_offset = offset;
  s->next_slab_index = head->next_slab_index;
  head->next_slab_index = ticket;
}
static inline bool littlebear_heap_release(LittlebearHeap *a, uint64_t offset, size_t size) {
  uint8_t cl = littlebear_size_class(size);
  int ticket;
  if (cl == LB_INVALID_CLASS || offset >= a->high_watermark ||
      littlebear_slot_size(cl) > a->high_watermark - offset)
    return false;
  ticket = littlebear_heap_prepare(a);
  if (ticket == -1)
    return false;
  littlebear_heap_release_prepared(a, offset, size, ticket);
  return true;
}
#endif
