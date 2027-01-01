# Mapped Datafriend values

This experiment compared an earlier namespace implementation to a private
build that points live boxes at committed AELMDB records. It leaves the
production sources and on-disk format alone.

The patch predates the current radix index and box layout. It needs a port before
these commands can build the mapped variant. The results below are historical.

## Run on macOS

From the repository root, use a checkout path without spaces.

```sh
sh datafriend/experiments/mapped-values/run.sh check
sh datafriend/experiments/mapped-values/run.sh
NO_LOCK=1 SIZES="0 1024" sh datafriend/experiments/mapped-values/run.sh
WILDCARD=1 SIZES=0 sh datafriend/experiments/mapped-values/run.sh
```

The script stages two private source copies under `build/mapped-values`.
Only the mapped copy receives `prototype.patch`. Each invocation uses new
temporary databases with buffered durability and the process-local mutex backend.
The check build instruments Datafriend and the driver with ASan and UBSan.
Both variants compile the vendor translation unit with optimizations and no
sanitizers. The timing builds use Apple Clang at `-O3` without test hooks.

## What changes

1. On open, the mapped build allocates a small reference-counted header per
   fact. Its data pointer refers to the mapped bytes following the fingerprint.
   Text keeps a heap copy for the trailing NUL. Transient facts and pending
   changes also use owned bytes.
2. Before a fact transaction commits, the AELMDB extension in `pages.c`
   records the page numbers of live dirty fact leaves. It discards that list
   on failure. On success, it scans those leaves in the mapping, follows
   overflow references and updates headers in every open namespace represented
   there. This runs before notifications. Readers use the ordinary view API.
3. Removing a version from the entity index first copies its payload if any
   other reference still holds it. This conservative rule handles reverse
   indexes, detached results, rollback and close. It can copy a value that a
   watch is about to release.

The stress test uses four namespaces, 800 randomized edit batches, injected
failures, a cross-namespace write during a deferred local batch, retained
snapshots, repeated values, text, transient facts, 32 KiB overflow records,
deletions and reverse-order reopen. It checks the live view and entity index
against fresh LMDB reads and compares mapped addresses for eligible facts.
Both builds passed 1,296,862 fact checks each. The mapped build inspected
81,510 records belonging to neighboring namespaces. The shared tree grew
to four leaves during setup and shrank to one after deletion.

## Measurements

On this arm64 Mac with 16 KiB pages, one namespace contained 32,768 distinct
values and one live attribute watch. A synthetic frame reads the last byte
of 8,192 randomly selected view values, commits one update, then commits a
batch of 32 random updates. Each run warms up for 80 frames and measures
400. The tables use the median of three run statistics per variant. Timings
exclude rendering, opening, page locking and input generation for reads.

| Payload | Boxed heap MiB | Mapped heap MiB | Mapped file MiB, both builds | Pointers updated per single edit |
| --- | ---: | ---: | ---: | ---: |
| Integer | 14.90 | 14.40 | 3.97 | 407 |
| 64 B | 16.40 | 14.40 | 9.19 | 162 |
| 256 B | 23.40 | 14.40 | 20.69 | 55 |
| 1 KiB | 53.40 | 14.40 | 51.69 | 14 |
| 4 KiB | 173.40 | 14.40 | 273.77 | 2 |

Heap is the change in live default malloc zone bytes after reopening and
creating the watch. The file column is the separately locked extent after
warmup. Allocator size classes explain why a 1 KiB value can save more than
1 KiB of heap. The 14.40 MiB includes 1 MiB of headers and about 13.40 MiB
of other allocations, including the indexes and watch.

Each timing pair is boxed / mapped in microseconds. P99 is per frame.

| Payload | Median reads | Median single | Median batch | Median frame | P99 frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Integer | 90 / 106 | 14 / 23 | 111 / 316 | 214 / 445 | 602 / 1085 |
| 64 B | 95 / 131 | 16 / 19 | 146 / 234 | 257 / 387 | 893 / 990 |
| 256 B | 202 / 171 | 19 / 20 | 179 / 196 | 403 / 387 | 1126 / 1072 |
| 1 KiB | 247 / 237 | 22 / 22 | 198 / 203 | 467 / 462 | 986 / 1123 |
| 4 KiB | 320 / 296 | 26 / 23 | 298 / 283 | 644 / 601 | 1399 / 1259 |

Both variants locked the entire current file extent with `mlock`. File
length stayed constant and `mincore` found all pages resident before and
after timing. Across 12,000 measured frames with this attribute watch,
none exceeded 8.33 ms. With locking disabled, the integer and 1 KiB runs
also had all pages resident at both checks. Median unlocked frame times
were 199 / 415 and 520 / 524 microseconds respectively. This workload had
no forced memory pressure. The heap, indexes and application code were
pageable throughout.

### Watch shape

Repeating the locked integer workload with an all-facts watch returned the
same 32,768 facts. The all-facts path in `datafriend_evaluate` walks the whole
result on each edit. Median frame time rose to 3.74 / 4.31 ms and median
run P99 to 4.64 / 6.34 ms. Of 1,200 measured frames per variant, zero
boxed frames and seven mapped frames exceeded 8.33 ms. The worst mapped
frame took 18.06 ms. Six overruns occurred in a single run. Wall-clock
timing alone cannot identify the cause of those outliers. File residency
by itself did not ensure the deadline.

## Limits

The prototype relies on a single serialized writer, a stable mapping and
the current transaction layout where only fact keys are 12 bytes during
edits. It rejects spills, nested transactions and writable mappings. It
aborts on allocation failure while detaching a retained value. A production
implementation would need recoverable handling and an explicit AELMDB
contract covering remapping, spill and page reuse. A raw slice can become
stale after a neighboring namespace writes even when its own fact stays
unchanged. Retaining the box and fetching its current pointer is essential.
New file pages would also need a residency policy as the file grows.

For small facts, keeping the current boxes avoids most of the extra work.
For large binary payloads, the heap savings justify testing a selective
design. The measurements cover uniform payload sizes and do not establish
an optimal threshold for a mixed Genesis workspace.
