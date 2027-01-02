# Fugue

A standalone C99 plain-text CRDT based on Algorithm 1 of
[The Art of the Fugue](https://arxiv.org/abs/2305.00583). Compile
[../fugue.c](../fugue.c) and include [fugue.h](../fugue.h), or use
`add_subdirectory(path/to/fugue)` and link `fugue::fugue`. The only
runtime dependency is the C standard library.

## Editing

```c
#include "fugue.h"
#include <stdlib.h>

char *example(void) {
  Fugue *a = fugue_open(1, "int x = 1;");
  Fugue *b = fugue_open(2, "int x = 1;");
  FugueEdit edits[] = {{4, 1, "count"}, {8, 1, "42"}};
  FugueUpdate u = fugue_edit(a, edits, 2);
  char *text = NULL;
  if (u.data && fugue_receive(b, u) && fugue_complete(b) && !fugue_rejected(b))
    text = fugue_text(b);
  fugue_close(a);
  fugue_close(b);
  return text;  // caller frees "int count = 42;"
}
```

* Each replica has a single writer. Serialize access to a replica. Assign
  unique nonzero 64-bit writer IDs within a document generation.
* Use identical UTF-8 seed bytes on every replica. Embedded NULs are
  unsupported. Positions and removal lengths count bytes. Both ends must
  be at code point boundaries. The library preserves line endings.
* Use `fugue_splice(doc, at, remove, insert)` for one change. A single
  `fugue_edit` accepts multiple nonempty splices against the **original**
  text, sorted by strictly increasing start with no overlaps. All take
  effect together. Prefer small edits to replacing an entire file.
* Packets are borrowed until the owning replica closes. Receive copies the
  bytes. Identical duplicates succeed. Reusing a packet ID with different
  contents fails with `FUGUE_CONFLICT`. Inspect `fugue_error` immediately
  after a failed edit or receive. A failure leaves integrated text intact.
* Concurrent deletions hide only the spans seen by the deleting writer.
  Concurrent replacements can both survive. For example two writers changing
  `return 1;` to `return 2;` and `return 3;` may produce `return 23;`.
  The application decides how to review conflicting intent.

## Saving and reopening

Persist the document ID, generation, seed, writer identity and a framed log
of complete updates. The surrounding application must check document and
generation before calling `fugue_receive`. Packets carry neither of them.
A source version can reference a point in the log without resetting the
generation.

1. For a complete replica, `fugue_update_count` and `fugue_update_at`
   expose integrated packets in replay order, excluding the seed. Append
   new entries since the last saved index. Indexes are local to a replica.
   Keep out-of-order incoming packets separately until they integrate.
2. Open the original seed and replay the log. Check each receive, zero
   deferred rejections, and completeness. Verify the expected log contents
   separately. An independent missing edit cannot be detected by the CRDT.
3. Reuse a writer ID only after replaying its full history. The next local
   sequence advances past the largest integrated sequence for that writer.
   Use a fresh ID for a branch from an earlier checkout or after history
   loss. Persist updates before publishing them to avoid reusing IDs after
   a crash.

Packets with missing dependencies wait for the first missing ID. While
waiting, `fugue_complete` returns false and text export and editing are
unavailable. If a dependency reveals an invalid reference, its waiting
packet is dropped and `fugue_rejected` increments. The valid dependency
still integrates. A cycle or permanently missing dependency can leave a
replica incomplete. For untrusted batches use an isolated replica, check
the expected batch, and discard it on failure.

## Format and costs

Version 1 packets use canonical unsigned LEB128 integers. Preserve packet
boundaries. The format is specific to this implementation and incompatible
with Yjs, Yrs and the earlier unversioned experiment.

```text
header     version=1  actor  sequence  insertion_count  deleted_byte_count
insert     parent_actor  parent_sequence  part  anchor  byte_count  raw_utf8
delete     target_actor  target_sequence  part  start   byte_count
```

The header is followed by all insertion records and then deletion records
through the end of the packet. Deleted lengths must sum to the declared
count. A run's part is its zero-based insertion index within its packet.
Root and seed use IDs (0,0,0) and (0,1,0). Each run represents a chain
of right children. An anchor inside the run attaches to the left of that
character. An anchor at the end attaches to the right of the final
character. Siblings sort by actor, sequence and part.

Two AVL indexes locate visible bytes and original run offsets. Deleted
pieces remain as anchors. Resolving concurrent siblings may walk their
lists and subtree edges. Exporting the complete text traverses the pieces
and copies visible bytes. History consumes memory until close. Reclaiming
history requires a coordinated new generation and a plan for offline edits.

`fugue_open_with_limits` defaults to 256 MiB of library allocations, 16 MiB
per packet and 65,536 pending packets. The allocation budget includes
internal scratch space and reserved pieces. It excludes allocator overhead
and caller-owned strings from `fugue_text`. A seed or individual packet
is limited to UINT32_MAX bytes. Enforce transport and CPU budgets outside
the library.

## Verification

From the Turtle repository root run

```sh
./fugue/run test
./fugue/run sanitize
./fugue/run wasm
./fugue/run bench
```

Native tests exercise shuffled delivery across three writers and replay on
a fourth replica, compare local changes with ordinary string edits, replay
a 16,384-update chain backwards, reject malformed packets and inject
allocation failures. The WASI target uses Zig and Node for a shorter run.
The benchmark prints CSV for native C source files and a synthetic large
file. It times local editing with packet generation, in-order receive and
whole-text export separately.

On an Apple M3 with the 67,089-byte `datafriend_engine.c` seed, five
rounds of 8,192 operations gave these median timings in microseconds.
Local and receive are per operation. Export measures one complete string
after replay. Retained bytes are measured on the receiving replica.

| Implementation | Trace | Local | Receive | Export | Retained bytes |
| --- | --- | ---: | ---: | ---: | ---: |
| Flat prototype | Typing | 2.227 | 1.411 | 14 | 1,191,646 |
| Indexed | Typing | 0.202 | 0.124 | 47 | 2,579,086 |
| Flat prototype | Scattered | 18.871 | 16.037 | 50 | 1,996,470 |
| Indexed | Scattered | 0.521 | 0.365 | 189 | 4,735,182 |

Typing repeats 28 insertions and four backspaces before moving the cursor.
Scattered edits replace one byte at a time at deterministic positions.
These are local microbenchmarks. They exclude persistence and transport.
