#ifndef LB_TEST_PACKETS_H
#define LB_TEST_PACKETS_H
#include "check.h"
#include "reconcile.h"
#include "../containers/array.h"
typedef struct {
  lb_recon_bytes *data;
  size_t count, capacity;
} packets;
static void append_packet(packets *p, lb_recon_output out) {
  CHECK(ct_array_reserve(&p->data, &p->capacity, p->count + 1, sizeof(*p->data)));
  uint8_t *bytes = malloc(out.size);
  CHECK(bytes);
  memcpy(bytes, out.data, out.size);
  p->data[p->count++] = (lb_recon_bytes){bytes, out.size};
}
static void drop_packets(packets *p) {
  for (size_t i = 0; i < p->count; i++)
    free((void *)p->data[i].data);
  free(p->data);
}
#endif
