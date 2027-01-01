#include "check.h"
#include "../../littlebear_heap.h"

void sizes(void) {
  // Independent, explicit sequence of allowed physical sizes.
  uint32_t slots[LB_SIZE_CLASSES] = {32};
  size_t n = 1;
  for (uint32_t base = 32; base < 65536; base *= 2)
    for (uint32_t size = base + base / 8; size <= base * 2; size += base / 8)
      slots[n++] = size;
  for (uint32_t bytes = 1; bytes <= UINT16_MAX; ++bytes) {
    size_t i = 0;
    while (i < n && slots[i] < bytes)
      ++i;
    CHECK(i < n);
    uint32_t expected = slots[i];
    uint32_t actual = littlebear_slot_size(littlebear_size_class(bytes));
    if (actual != expected)
      fprintf(stderr, "request=%u expected=%u actual=%u\n", bytes, expected, actual);
    CHECK(actual == expected);
    const uint8_t index = littlebear_size_class(bytes);
    CHECK(index == i);
    CHECK(littlebear_slot_size(index) == expected);
  }
  CHECK(n == LB_SIZE_CLASSES);
  size_t bad[] = {0, 65536, SIZE_MAX};
  for (size_t i = 0; i < COUNT(bad); i++) {
    size_t invalid = bad[i];
    CHECK(littlebear_size_class(invalid) == LB_INVALID_CLASS);
    CHECK(littlebear_slot_size(littlebear_size_class(invalid)) == 0);
  }
  CHECK(littlebear_slot_size(LB_INVALID_CLASS) == 0);
  CHECK(littlebear_slot_size(LB_SIZE_CLASSES) == 0);
  puts("PASS: all 65,535 supported request sizes");
}

LittlebearHeap create(uint64_t limit) {
  LittlebearHeap a = {0};
  a.limit = limit;
  for (size_t i = 0; i < LB_SIZE_CLASSES; i++)
    a.size_class_heads[i].next_slab_index = -1;
  a.slab_allocator = containers_arena_create(sizeof(LittlebearHeapSlot), 32);
  CHECK(!containers_arena_bad(&a.slab_allocator));
  return a;
}

void every_size_reuses_class(void) {
  size_t first_size = 1;
  for (uint8_t c = 0; c < LB_SIZE_CLASSES; ++c) {
    const uint32_t physical = littlebear_slot_size(c);
    LittlebearHeap a = create(physical);
    for (size_t size = first_size; size <= (physical < LB_MAX_VALUE ? physical : LB_MAX_VALUE);
         ++size) {
      LittlebearOffset allocation = littlebear_heap_reserve(&a, size);
      CHECK(!allocation.has_error && allocation.offset == 0);
      CHECK(a.high_watermark == physical);
      CHECK(littlebear_heap_reserve(&a, size).has_error);
      CHECK(littlebear_heap_release(&a, allocation.offset, size));
    }
    first_size = physical + 1;
    containers_arena_destroy(&a.slab_allocator);
  }
}

void capacity_and_reuse(void) {
  LittlebearHeap a = create(32);
  CHECK(littlebear_heap_reserve(&a, 0).has_error);
  CHECK(littlebear_heap_reserve(&a, 65536).has_error);
  CHECK(littlebear_heap_reserve(&a, SIZE_MAX).has_error);
  CHECK(a.high_watermark == 0);
  LittlebearOffset first = littlebear_heap_reserve(&a, 32);
  CHECK(!first.has_error && first.offset == 0);
  CHECK(littlebear_heap_reserve(&a, 1).has_error);
  CHECK(littlebear_heap_release(&a, first.offset, 32));
  CHECK(littlebear_heap_reserve(&a, 33).has_error); // another class cannot consume this slot
  LittlebearOffset reused = littlebear_heap_reserve(&a, 1);
  CHECK(!reused.has_error && reused.offset == 0);
  CHECK(!littlebear_heap_release(&a, 0, 0));
  CHECK(!littlebear_heap_release(&a, 0, 65536));
  CHECK(!littlebear_heap_release(&a, 32, 32));
  containers_arena_destroy(&a.slab_allocator);

  a = create(65535);
  CHECK(littlebear_heap_reserve(&a, 65535).has_error);
  a.limit = 65536;
  CHECK(!littlebear_heap_reserve(&a, 65535).has_error);
  CHECK(a.high_watermark == 65536);
  CHECK(littlebear_heap_release(&a, 0, 65535));
  CHECK(!littlebear_heap_reserve(&a, 65535).has_error);
  a.high_watermark = UINT64_MAX - 15;
  a.limit = UINT64_MAX;
  CHECK(littlebear_heap_reserve(&a, 32).has_error); // addition must not wrap
  containers_arena_destroy(&a.slab_allocator);
}

void randomized_reuse(void) {
  LittlebearHeap a = create(16 * 1024 * 1024);
  generator gen = seeded(0xD0D0);
  struct interval {
    uint64_t offset;
    size_t size, physical;
  } live[512];
  size_t n = 0;
  for (size_t step = 0; step < 30000; ++step) {
    if (n && (n == COUNT(live) || draw(&gen) % 2 == 0)) {
      size_t i = draw(&gen) % n;
      CHECK(littlebear_heap_release(&a, live[i].offset, live[i].size));
      live[i] = live[--n];
    } else {
      size_t size = 1 + draw(&gen) % 65535;
      LittlebearOffset allocation = littlebear_heap_reserve(&a, size);
      if (allocation.has_error)
        continue;
      uint32_t physical = littlebear_slot_size(littlebear_size_class(size));
      for (size_t i = 0; i < n; i++)
        CHECK(allocation.offset + physical <= live[i].offset ||
              live[i].offset + live[i].physical <= allocation.offset);
      live[n++] = (struct interval){allocation.offset, size, physical};
    }
  }
  for (size_t i = 0; i < n; i++)
    CHECK(littlebear_heap_release(&a, live[i].offset, live[i].size));
  // Force metadata growth and verify all saved offsets survive relocation.
  uint64_t offsets[4096];
  for (size_t i = 0; i < 4096; ++i) {
    LittlebearOffset allocation = littlebear_heap_reserve(&a, 32);
    CHECK(!allocation.has_error);
    offsets[i] = allocation.offset;
  }
  for (size_t i = 0; i < COUNT(offsets); i++)
    CHECK(littlebear_heap_release(&a, offsets[i], 32));
  const uint64_t watermark = a.high_watermark;
  for (size_t i = COUNT(offsets); i--;) {
    LittlebearOffset allocation = littlebear_heap_reserve(&a, 32);
    CHECK(!allocation.has_error && allocation.offset == offsets[i]);
  }
  CHECK(a.high_watermark == watermark);
  containers_arena_destroy(&a.slab_allocator);
}

void metadata_growth_and_failure(void) {
  ContainersArena a = containers_arena_create(16, 32);
  CHECK(containers_arena_reserve(&a) == 0);
  CHECK(containers_arena_reserve(&a) == 1);
  containers_arena_release(&a, 0);
  containers_arena_release(&a, 1);
  CHECK(containers_arena_grow(&a));
  CHECK(containers_arena_reserve(&a) == 1);
  CHECK(containers_arena_reserve(&a) == 0);
  CHECK(containers_arena_reserve(&a) == 2);
  a.size = INT_MAX;
  a.high_watermark_index = INT_MAX;
  CHECK(!containers_arena_grow(&a));
  CHECK(a.size == INT_MAX);
  CHECK(containers_arena_reserve(&a) == -1);
  containers_arena_destroy(&a);
  CHECK(containers_arena_reserve(&a) == -1);
  a = containers_arena_create(0, 32);
  CHECK(containers_arena_bad(&a));

  LittlebearHeap h = create(32);
  CHECK(!littlebear_heap_reserve(&h, 32).has_error);
  const int capacity = h.slab_allocator.size;
  h.slab_allocator.size = INT_MAX;
  h.slab_allocator.high_watermark_index = INT_MAX;
  CHECK(!littlebear_heap_release(&h, 0, 32));
  CHECK(h.size_class_heads[0].next_slab_index == -1);
  CHECK(littlebear_heap_reserve(&h, 32).has_error);
  h.slab_allocator.size = capacity;
  h.slab_allocator.high_watermark_index = 0;
  CHECK(littlebear_heap_release(&h, 0, 32));
  CHECK(!littlebear_heap_reserve(&h, 32).has_error);
  containers_arena_destroy(&h.slab_allocator);
}

void file_lifetime(void) {
  char name[] = "/tmp/littlebear-heap-test-XXXXXX";
  int fd = mkstemp(name);
  CHECK(fd >= 0);
  close(fd);
  LittlebearFile file = littlebear_file_create(name, 1024);
  unlink(name);
  CHECK(!file.has_error);
  CHECK(fcntl(file.file_descriptor, F_GETFD) & FD_CLOEXEC);
  CHECK(!littlebear_heap_reserve(&file.file_allocator, 1).has_error);
  littlebear_file_destroy(&file);
  CHECK(file.file_descriptor == -1);
  CHECK(file.file_allocator.slab_allocator.start == NULL);
}

int main(void) {
  sizes();
  every_size_reuses_class();
  capacity_and_reuse();
  randomized_reuse();
  metadata_growth_and_failure();
  file_lifetime();
  puts("PASS: heap capacity, reuse, metadata growth/failure, and file lifetime");
}
