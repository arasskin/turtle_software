#include "packets.h"
#include "check.h"
#include "../../littlebear_reconcile.h"

uint64_t mix(uint64_t x);
typedef struct {
  uint64_t ids[12000], prefix[12001], hashes[12000];
  size_t n, summary_calls, select_calls, list_calls;
  bool sealed;
} snapshot;
static int cmpid(const void *x, const void *y) {
  uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
  return (a > b) - (a < b);
}
static void seal(snapshot *s) {
  if (!s->sealed) {
    qsort(s->ids, s->n, sizeof(uint64_t), cmpid);
    size_t n = 0;
    for (size_t i = 0; i < s->n; i++)
      if (!i || s->ids[i] != s->ids[i - 1]) {
        s->ids[n] = s->ids[i];
        s->hashes[n] = mix(s->ids[i]);
        n++;
      }
    s->n = n;
    s->sealed = true;
  }
  for (size_t i = 0; i < s->n; i++)
    s->prefix[i + 1] = s->prefix[i] ^ s->hashes[i];
}
size_t lower(snapshot *s, uint64_t key) {
  size_t l = 0, h = s->n;
  while (l < h) {
    size_t m = (l + h) / 2;
    if (s->ids[m] < key)
      l = m + 1;
    else
      h = m;
  }
  return l;
}
bool summarize(void *context, LittlebearReconRange part, LittlebearReconSummary *out) {
  snapshot *s = context;
  ++s->summary_calls;
  const size_t first = lower(s, part.low), end = part.high ? lower(s, part.high) : s->n;
  *out = (LittlebearReconSummary){end - first, s->prefix[first] ^ s->prefix[end]};
  return true;
}
bool select_id(void *context, uint64_t rank, uint64_t *out) {
  snapshot *s = context;
  ++s->select_calls;
  if (rank >= s->n)
    return false;
  *out = s->ids[rank];
  return true;
}
size_t list(void *context, LittlebearReconRange part, LittlebearReconItem *out, size_t capacity) {
  snapshot *s = context;
  ++s->list_calls;
  size_t n = 0;
  for (size_t i = lower(s, part.low);
       i < s->n && n < capacity && littlebear_recon_contains(part, s->ids[i]); ++i)
    out[n++] = (LittlebearReconItem){s->ids[i], s->hashes[i]};
  return n;
}
LittlebearReconSource source(snapshot *s) { return (LittlebearReconSource){s, summarize, select_id, list}; }
uint64_t mix(uint64_t x) {
  x += UINT64_C(0x9e3779b97f4a7c15);
  x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
  x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
  return x ^ (x >> 31);
}
typedef struct {
  size_t turns, bytes, calls;
} stats;
static stats exchange(snapshot *a, snapshot *b, size_t capacity, size_t budget) {
  seal(a);
  seal(b);
  bool have[12000] = {0}, need[12000] = {0};
  LittlebearReconWorkspace work = {0};
  uint8_t memory[4096];
  CHECK(capacity <= sizeof(memory));
  LittlebearReconOutput out = {memory, capacity, 0, 0};
  CHECK(littlebear_recon_begin(source(a), &work, &out) == lb_recon_status_complete);
  packets batch = {0};
  append_packet(&batch, out);
  bool to_b = true;
  stats result = {0};
  while (batch.count) {
    CHECK(++result.turns < 100);
    packets replies = {0};
    for (size_t k = 0; k < batch.count; k++) {
      LittlebearReconBytes input = batch.data[k];
      result.bytes += input.size;
      LittlebearReconCursor cursor = {0};
      uint64_t have_ids[lb_recon_LEAF_IDS], need_ids[lb_recon_LEAF_IDS];
      LittlebearReconDifferences diff = {have_ids, lb_recon_LEAF_IDS, 0, need_ids, lb_recon_LEAF_IDS, 0};
      for (;;) {
        const LittlebearReconCursor before = cursor;
        LittlebearReconStatus code = littlebear_recon_receive(
            source(to_b ? b : a), to_b ? lb_recon_role_responder : lb_recon_role_initiator, input,
            &cursor, &work, &out, &diff, budget);
        ++result.calls;
        CHECK(code == lb_recon_status_complete || code == lb_recon_status_more ||
              code == lb_recon_status_output_full || code == lb_recon_status_differences_full);
        if (to_b)
          CHECK(!diff.have_count && !diff.need_count);
        for (size_t i = 0; i < diff.have_count; ++i) {
          size_t j = lower(a, diff.have[i]);
          CHECK(j < a->n && a->ids[j] == diff.have[i] && !have[j]);
          have[j] = true;
        }
        for (size_t i = 0; i < diff.need_count; ++i) {
          size_t j = lower(b, diff.need[i]);
          CHECK(j < b->n && b->ids[j] == diff.need[i] && !need[j]);
          need[j] = true;
        }
        if (out.size > sizeof(lb_recon_MAGIC))
          append_packet(&replies, out);
        if (code == lb_recon_status_complete)
          break;
        CHECK((cursor.offset > before.offset || cursor.working.low != before.working.low ||
               cursor.working.high != before.working.high ||
               cursor.traversing != before.traversing) &&
              cursor.offset < input.size);
      }
    }
    drop_packets(&batch);
    batch = replies;
    to_b = !to_b;
  }
  for (int side = 0; side < 2; ++side) {
    snapshot *left = side ? b : a, *right = side ? a : b;
    bool *got = side ? need : have;
    for (size_t i = 0; i < left->n; i++) {
      size_t j = lower(right, left->ids[i]);
      CHECK(got[i] == (j == right->n || right->ids[j] != left->ids[i] ||
                       left->hashes[i] != right->hashes[j]));
    }
  }
  return result;
}
void scenarios(void) {
  snapshot empty = {0}, singleton = {.ids = {0}, .n = 1},
           boundary = {.ids = {0, UINT64_MAX, UINT64_C(0x8000000000000000)}, .n = 3};
  exchange(&empty, &empty, 4096, 64);
  exchange(&empty, &singleton, 4096, 64);
  exchange(&singleton, &empty, 4096, 64);
  exchange(&empty, &boundary, 4096, 64);
  exchange(&boundary, &boundary, 4096, 64);
  snapshot a = {0}, b = {0};
  for (uint64_t i = 0; i < 12000; ++i) {
    a.ids[a.n++] = mix(i);
    b.ids[b.n++] = mix(i + 4000);
  }
  exchange(&a, &b, lb_recon_MIN_OUTPUT_CAPACITY, 1);
  exchange(&a, &empty, 4096, 64);
  exchange(&empty, &a, 4096, 64);
  stats unchanged = exchange(&a, &a, 4096, 64);
  CHECK(unchanged.turns == 1 && unchanged.bytes == 14);
  b = a;
  b.ids[b.n - 1] = mix(999999);
  b.sealed = false;
  exchange(&a, &b, 4096, 64);
  // Dense shared prefix stresses refinement depth and prefix-compressed lists.
  a.n = 0;
  a.sealed = false;
  b.n = 0;
  b.sealed = false;

  for (uint64_t i = 0; i < 1000; ++i) {
    a.ids[a.n++] = UINT64_C(0xfffffffffff00000) | (mix(i) & 0xfffff);
    b.ids[b.n++] = UINT64_C(0xfffffffffff00000) | (mix(i + 100) & 0xfffff);
  }
  exchange(&a, &b, lb_recon_MIN_OUTPUT_CAPACITY, 2);
  generator gen = seeded(0xBEA8);
  for (size_t trial = 0; trial < 200; ++trial) {
    uint64_t changed[800];
    size_t edits = 0;
    a.n = 0;
    a.sealed = false;
    b.n = 0;
    b.sealed = false;

    const size_t n = 1 + draw(&gen) % 800;
    for (size_t i = 0; i < n; ++i) {
      const uint64_t id = mix(i + trial * 1000);
      if (draw(&gen) % 4 != 0)
        a.ids[a.n++] = id;
      if (draw(&gen) % 4 != 0) {
        b.ids[b.n++] = id;
        if (draw(&gen) % 5 == 0)
          changed[edits++] = id;
      }
    }
    seal(&b);
    for (size_t j = 0; j < edits; j++)
      b.hashes[lower(&b, changed[j])] = mix(changed[j] ^ UINT64_C(0xabcd1234));
    exchange(&a, &b, trial % 2 ? 4096 : lb_recon_MIN_OUTPUT_CAPACITY, 1 + trial % 17);
  }
}
void content_changes(void) {
  size_t sizes[] = {1, 32, 33, 1000};
  for (size_t k = 0; k < COUNT(sizes); k++) {
    size_t size = sizes[k];
    snapshot a = {0}, b = {0};
    for (size_t i = 0; i < size; ++i)
      a.ids[a.n++] = i;
    a.ids[a.n - 1] = UINT64_MAX;
    seal(&a);
    b = a;
    b.hashes[size / 2] ^= mix(777);
    exchange(&a, &b, lb_recon_MIN_OUTPUT_CAPACITY, 1);
    exchange(&b, &a, lb_recon_MIN_OUTPUT_CAPACITY, 1);
    for (size_t i = 0; i < b.n; i++)
      b.hashes[i] = mix(b.ids[i] ^ UINT64_C(0x55555555));
    exchange(&a, &b, lb_recon_MIN_OUTPUT_CAPACITY, 1);
  }
  snapshot a = {.ids = {0, UINT64_MAX}, .hashes = {0, UINT64_MAX}, .n = 2, .sealed = true}, b = a;
  b.hashes[0] = UINT64_MAX;
  b.hashes[1] = 0;
  exchange(&a, &b, 4096, 64); // Equal aggregate XOR; explicit pairs still detect both edits.
}
static void roundtrip(LittlebearReconRange part) {
  uint8_t memory[1024];
  LittlebearReconOutput out = {memory, sizeof(memory), 0, 0};
  LittlebearReconWorkspace work = {0};

  CHECK(littlebear_recon_valid(part));
  LittlebearReconItem items[] = {{part.low, 0}, {part.high ? part.high - 1 : UINT64_MAX, UINT64_MAX}};
  const size_t count = items[0].id == items[1].id ? 1 : 2;
  for (LittlebearReconKind kind = lb_recon_kind_summary; kind <= lb_recon_kind_answer; ++kind) {
    out.size = 0;
    out.previous_high = 0;
    littlebear_recon_write_frame(&out, part, kind, items, count, UINT64_MAX);
    CHECK(out.size == littlebear_recon_frame_size(part, kind, count));
    size_t pos = 0;
    LittlebearReconFrame frame = {0};
    CHECK(littlebear_recon_read_frame((LittlebearReconBytes){memory, out.size}, &pos, &frame, &work, 0));
    CHECK(pos == out.size && frame.part.low == part.low && frame.part.high == part.high &&
          frame.type == kind);
    if (kind == lb_recon_kind_summary)
      CHECK(frame.fingerprint == UINT64_MAX);
    else {
      CHECK(frame.count == count);
      for (size_t i = 0; i < count; ++i)
        CHECK(work.remote[i].id == items[i].id &&
              work.remote[i].fingerprint == items[i].fingerprint);
    }
  }
}
void encoding(void) {
  roundtrip((LittlebearReconRange){0});
  roundtrip((LittlebearReconRange){0, 1});
  roundtrip((LittlebearReconRange){UINT64_MAX, 0});
  for (size_t width = 0; width <= 8; ++width) {
    const uint64_t low = width == 8 ? 0 : UINT64_MAX << (width * 8);
    CHECK(littlebear_recon_suffix_bytes((LittlebearReconRange){low, 0}) == width);
    roundtrip((LittlebearReconRange){low, 0});
  }
  for (uint64_t i = 0; i < 1000; ++i) {
    uint64_t low = mix(i), high = mix(i + 1000);
    if (low > high) {
      uint64_t tmp = low;
      low = high;
      high = tmp;
    }
    if (low != high)
      roundtrip((LittlebearReconRange){low, high});
    roundtrip((LittlebearReconRange){low, low + 1});
  }
  CHECK(littlebear_recon_frame_size((LittlebearReconRange){UINT64_MAX, 0}, lb_recon_kind_offer, 1) == 19);
  CHECK(littlebear_recon_frame_size((LittlebearReconRange){0}, lb_recon_kind_offer, 32) == 515);
  uint64_t high;
  CHECK(!littlebear_recon_upper_bound((LittlebearReconRange){0}, &high));
  CHECK(!littlebear_recon_upper_bound((LittlebearReconRange){UINT64_MAX, 0}, &high));
  CHECK(littlebear_recon_upper_bound((LittlebearReconRange){0, 1}, &high) && high == 1);
}
// Uneven counts and tightly clustered IDs must still produce 16 balanced,
// contiguous ranges, including the peer-only gaps before/after our records.
static bool bad_summary(void *p, LittlebearReconRange r, LittlebearReconSummary *out) {
  (void)p;
  (void)r;
  *out = (LittlebearReconSummary){0};
  return true;
}
static bool bad_select(void *p, uint64_t rank, uint64_t *out) {
  (void)p;
  (void)rank;
  (void)out;
  return false;
}
void counted_splits(void) {
  snapshot s = {.n = 3, .ids = {0, 1, UINT64_MAX}};
  const uint64_t base = UINT64_C(0xffffffffffff0000);

  for (uint64_t i = 0; i < 1003; ++i)
    s.ids[s.n++] = base + i * 3;
  seal(&s);
  uint8_t input[64], memory[lb_recon_MIN_OUTPUT_CAPACITY];
  LittlebearReconWorkspace work = {0};
  LittlebearReconOutput out = {memory, sizeof(memory), 0, 0}, request = {input, sizeof(input), 0, 0};
  CHECK(littlebear_recon_begin(source(&s), &work, &out) == lb_recon_status_complete);
  CHECK(out.size == 14 && s.summary_calls == 1 && s.list_calls == 0 && s.select_calls == 0);
  // Equal roots use cached summaries without listing or selecting any IDs.
  memcpy(input, memory, out.size);
  LittlebearReconCursor cursor = {0};
  LittlebearReconDifferences diff = {0};
  CHECK(littlebear_recon_receive(source(&s), lb_recon_role_responder, (LittlebearReconBytes){input, out.size},
                         &cursor, &work, &out, &diff, 64) == lb_recon_status_complete);
  CHECK(out.size == 4 && s.list_calls == 0 && s.select_calls == 0);
  LittlebearReconRange parents[] = {{0, 0}, {base - 100, UINT64_MAX}};
  for (size_t j = 0; j < 2; j++) {
    LittlebearReconRange parent = parents[j];
    LittlebearReconSummary total;
    CHECK(summarize(&s, parent, &total));
    CHECK(littlebear_recon_initialize_output(&request));
    littlebear_recon_write_frame(&request, parent, lb_recon_kind_summary, NULL, 0, total.fingerprint ^ 1);
    cursor = (LittlebearReconCursor){0};
    const size_t selects = s.select_calls;
    // A short output must leave the frame pending, without publishing a partial split.
    out.capacity = 14;
    CHECK(littlebear_recon_receive(source(&s), lb_recon_role_responder,
                           (LittlebearReconBytes){input, request.size}, &cursor, &work, &out, &diff,
                           64) == lb_recon_status_output_full);
    CHECK(out.size == 4 && cursor.offset == 4);
    out.capacity = sizeof(memory);
    CHECK(littlebear_recon_receive(source(&s), lb_recon_role_responder,
                           (LittlebearReconBytes){input, request.size}, &cursor, &work, &out, &diff,
                           64) == lb_recon_status_complete);
    CHECK(s.select_calls == selects + 30 && s.list_calls == 0);
    size_t position = 4;
    uint64_t low = parent.low, fingerprint = 0;
    for (size_t i = 0; i < lb_recon_FANOUT; ++i) {
      LittlebearReconFrame f;
      CHECK(littlebear_recon_read_frame((LittlebearReconBytes){memory, out.size}, &position, &f, &work,
                                i ? low : 0));
      CHECK(f.type == lb_recon_kind_summary && f.part.low == low);
      LittlebearReconSummary child;
      CHECK(summarize(&s, f.part, &child));
      CHECK(child.count == total.count / 16 + (i < total.count % 16));
      CHECK(child.fingerprint == f.fingerprint);
      fingerprint ^= child.fingerprint;
      low = f.part.high;
    }
    CHECK(position == out.size && low == parent.high && fingerprint == total.fingerprint);
  }
  // Small-count/list disagreement and failed rank selection are source errors.
  LittlebearReconSource bad = source(&s);
  bad.summarize = bad_summary;
  CHECK(littlebear_recon_begin(bad, &work, &out) == lb_recon_status_source_error);
  bad = source(&s);
  bad.select = bad_select;
  cursor = (LittlebearReconCursor){0};
  CHECK(littlebear_recon_receive(bad, lb_recon_role_responder, (LittlebearReconBytes){input, request.size},
                         &cursor, &work, &out, &diff, 64) == lb_recon_status_source_error);
  CHECK(cursor.offset == 4 && out.size == 4);
}
void malformed_and_backpressure(void) {
  snapshot a = {.ids = {1, 2}, .n = 2}, b = {.ids = {3, 4}, .n = 2};
  seal(&a);
  seal(&b);
  uint8_t input[1024], memory[1024];
  LittlebearReconWorkspace work = {0};
  LittlebearReconOutput first = {input, sizeof(input), 0, 0}, out = {memory, sizeof(memory), 0, 0};
  CHECK(littlebear_recon_begin(source(&a), &work, &first) == lb_recon_status_complete);
  LittlebearReconCursor at = {0};
  LittlebearReconDifferences diff = {0};
  CHECK(littlebear_recon_receive(source(&b), lb_recon_role_initiator, (LittlebearReconBytes){input, first.size},
                         &at, &work, &out, &diff, 64) == lb_recon_status_differences_full);
  CHECK(at.offset == sizeof(lb_recon_MAGIC) && out.size == sizeof(lb_recon_MAGIC));
  uint64_t have[32], need[32];
  diff = (LittlebearReconDifferences){have, 32, 0, need, 32, 0};
  out.capacity = sizeof(lb_recon_MAGIC);
  at = (LittlebearReconCursor){0};
  CHECK(littlebear_recon_receive(source(&b), lb_recon_role_responder, (LittlebearReconBytes){input, first.size},
                         &at, &work, &out, &diff, 64) == lb_recon_status_output_full);
  CHECK(diff.have_count == 0 && diff.need_count == 0 && at.offset == sizeof(lb_recon_MAGIC));
  out.capacity = sizeof(memory);
  at = (LittlebearReconCursor){0};
  CHECK(littlebear_recon_receive(source(&b), lb_recon_role_initiator, (LittlebearReconBytes){input, first.size},
                         &at, &work, &out, &diff, 64) == lb_recon_status_complete);
  CHECK(diff.have_count == 2 && diff.need_count == 2);
  for (size_t len = 0; len < first.size; ++len) {
    if (len == sizeof(lb_recon_MAGIC))
      continue; // a valid empty acknowledgment
    at = (LittlebearReconCursor){0};
    CHECK(littlebear_recon_receive(source(&b), lb_recon_role_initiator, (LittlebearReconBytes){input, len}, &at,
                           &work, &out, &diff, 64) == lb_recon_status_invalid_input);
  }
#define INVALID(...)                                                                               \
  do {                                                                                             \
    uint8_t data[] = {__VA_ARGS__};                                                                \
    LittlebearReconCursor cursor = {0};                                                                  \
    CHECK(littlebear_recon_receive(source(&b), lb_recon_role_initiator,                                    \
                           (LittlebearReconBytes){data, sizeof(data)}, &cursor, &work, &out, &diff,      \
                           64) == lb_recon_status_invalid_input);                                  \
  } while (0)
  INVALID(0x61);             // upstream wire marker
  INVALID('L', 'B', 'R', 1); // previous prefix-only protocol
  INVALID('L', 'B', 'R', 2); // previous ID-equals-fingerprint protocol
  INVALID('L', 'B', 'R', 3, 99, 0);
  INVALID('L', 'B', 'R', 3, 1, 0xa0); // boundary wider than uint64
  INVALID('L', 'B', 'R', 3, 1, 0x90); // no preceding boundary to reuse
  INVALID('L', 'B', 'R', 3, 1, 0, 33);
  INVALID('L', 'B', 'R', 3, 1, 0x10, 0);    // noncanonical zero
  INVALID('L', 'B', 'R', 3, 1, 0x11, 5, 5); // empty finite range
  INVALID('L', 'B', 'R', 3, 1, 0x11, 5, 4); // reversed range
  first.size = sizeof(lb_recon_MAGIC);
  LittlebearReconItem duplicate[] = {{1, 123}, {1, 456}};
  littlebear_recon_write_frame(&first, (LittlebearReconRange){0}, lb_recon_kind_offer, duplicate, 2, 0);
#undef INVALID
  at = (LittlebearReconCursor){0};
  CHECK(littlebear_recon_receive(source(&b), lb_recon_role_initiator, (LittlebearReconBytes){input, first.size},
                         &at, &work, &out, &diff, 64) == lb_recon_status_invalid_input);
  // A same-key edit must reserve both result slots before publishing either.
  snapshot local = {.ids = {7}, .sealed = true, .n = 1}, remote = local;
  local.hashes[0] = 100;
  remote.hashes[0] = 200;
  seal(&local);
  seal(&remote);
  CHECK(littlebear_recon_begin(source(&remote), &work, &first) == lb_recon_status_complete);
  at = (LittlebearReconCursor){0};
  diff = (LittlebearReconDifferences){have, 1, 0, NULL, 0, 0};
  CHECK(littlebear_recon_receive(source(&local), lb_recon_role_initiator,
                         (LittlebearReconBytes){input, first.size}, &at, &work, &out, &diff,
                         64) == lb_recon_status_differences_full);
  CHECK(at.offset == 4 && diff.have_count == 0 && diff.need_count == 0);
  diff = (LittlebearReconDifferences){have, 1, 0, need, 1, 0};
  CHECK(littlebear_recon_receive(source(&local), lb_recon_role_initiator,
                         (LittlebearReconBytes){input, first.size}, &at, &work, &out, &diff,
                         64) == lb_recon_status_complete);
  CHECK(diff.have_count == 1 && diff.need_count == 1 && have[0] == 7 && need[0] == 7);
  generator gen = seeded(1);
  for (size_t i = 0; i < 20000; ++i) {
    uint8_t bytes[132];
    size_t len = 4 + draw(&gen) % 128;
    memcpy(bytes, lb_recon_MAGIC, 4);
    for (size_t j = 4; j < len; ++j)
      bytes[j] = (uint8_t)draw(&gen);
    LittlebearReconCursor cursor = {0};
    // Reject or process safely; not all random bytes are necessarily invalid.
    littlebear_recon_receive(source(&b), lb_recon_role_initiator, (LittlebearReconBytes){bytes, len}, &cursor,
                     &work, &out, &diff, 1);
  }
}
int main(void) {
  encoding();
  scenarios();
  counted_splits();
  content_changes();
  malformed_and_backpressure();
  puts("PASS: separate 8-byte IDs/fingerprints, stable-key edits, 200 model exchanges, balanced "
       "counted splits, arbitrary boundaries, resumable bounded buffers, and 20,000 parser inputs");
}
