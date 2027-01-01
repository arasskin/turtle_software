# Recovering one speculative Datafriend interaction

Keep one original box per changed (entity, attribute) pair for a single
checkpoint. Discard the log on success. On failure, abort the AELMDB writer
and apply all originals through the normal in-memory index and query code
in one batch. An absent fact is an entry with a null box. Retaining the box
keeps a deleted value alive without copying its payload.

This experiment patches a private copy of datafriend_engine.c. It leaves production
Datafriend, Genesis and the database format unchanged.

## Reproduce on macOS

Run these commands from the repository root.

```sh
sh datafriend/experiments/recovery/run.sh check
sh datafriend/experiments/recovery/run.sh
```

The check build runs the driver and Datafriend under ASan and UBSan. Both
builds use the uninstrumented vendor library and temporary buffered stores.
The driver tests repeated edits, a callback that writes a second fact,
entity deletion and allocation, shared/local/transient facts, live projections,
ordered ranges, counters, a successful commit followed by an abort, and reopen.
A child process also exits with its writer open. The parent reopens the database
and checks the previous local and shared values. This tests process exit only.

## Alternatives

- **direct** applies four edits separately through Datafriend.
- **batch** shares a single AELMDB writer without keeping an undo log. This
  isolates the cost of versioning from the benefit of fewer disk transactions.
- **inverse** adds a map of first values to the batch. The hook runs after
  normalization and equality checks, so it sees the individual facts of a
  deletion, including changes from nested edits.
- **radix** maintains a persistent 16-way tree over (attribute, entity).
  Keeping a root is constant time. Writes copy shared paths, then reuse the
  new nodes for the rest of the interaction. Abort compares the two roots,
  skips identical subtrees and applies their differences to the mutable
  indexes. This is an additional fact index with shared boxes. It does not
  version reverse indexes, range trees or the subscription graph. Empty
  branches are retained until the tree is released.
- **rebuild** leaves the committed transient map untouched and uses the
  existing full recovery path after aborting the disk writer. Abort only.

Each store starts with two transient facts and one local fact per row,
plus one shared fact. A live query projects both transient fields. A range
watch orders the first field and selects values 1 through 10. Four consecutive
edits each change the same k scattered sort keys. Mixed edits also change one
local fact four times. Timings include the edits and the final decision.
`finish_us` isolates the median time from the last edit through accept or
abort. Version memory counts allocated node and map capacities, excluding
allocator overhead, boxes, ordinary indexes and AELMDB pages. The radix base
is built once, outside the timing loop. Measurements use eight warmups, then
301 trials, 61 for wide edits at 32,000 rows, or 15 for full rebuilds.

## Results on Apple M3

Median microseconds from two runs, with 32,000 rows, eight transient keys
and one local key. The abort column measures the rollback step alone.

| Method | Four edits through acceptance | Abort step | Extra version storage on abort |
| --- | ---: | ---: | ---: |
| Direct | 109–114 | — | — |
| One writer | 85–89 | — | — |
| Inverse | 85–88 | 58–59 | 384 B |
| Persistent radix | 87–146 | 60–66 | 877,200 B base + 6,096 B temporary |
| Rebuild | — | 14,445–16,170 | No version map |

One radix run had a noisy tail (2.72 ms p95 through acceptance, versus
98 µs in the repeat). The data supports the smaller bookkeeping cost of
inverse edits. It does not establish a general speed difference between
mutable and persistent databases.

The largest cost in wide edits came from range maintenance. With 32,000
rows the four edits plus abort took 0.50–0.52 ms for 32 sort keys and
4.96–5.01 ms for 33. With the same projection and no active ordered range,
the two cases took 60–68 µs. See `datafriend_ranges_update` in datafriend_range.c, which
rebuilds and sorts the index above 32 affected entities.

## What this leaves open

This is a serialized single-writer experiment. The candidate can see changes
immediately, and in-process callbacks run. No other reader, network, IPC
subscriber, flush request or concurrent writer participates. Tests require
a fixed subscription graph with no queued propagation at the boundaries.
Abort restores the tested facts, indexes and counters. It cannot undo callback
side effects, changes to C globals, or information already observed by a peer.
The harness uses assertions and does not handle allocation or commit failure.

For Studio, compile before taking the checkpoint. Give the candidate a short
exclusive initialization and first-frame interval. Defer outside observations
and host actions until acceptance. A failed candidate must lose its watches,
pending callbacks and requests. Reusing entity IDs is safe only when none
escaped. AELMDB has one writer across namespaces, so the next experiment
should measure queueing other writers versus saving only net durable changes
when the candidate succeeds. Concurrent readers of older versions would give
persistent indexes a separate purpose.
