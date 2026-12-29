# AELMDB for Datafriend

Pinned upstream: https://github.com/amparore/aelmdb at
`359b89807d638e0f255e012cfe8c64dca33a0c02` (0.2.0). Original file hashes are in
UPSTREAM.json; the original license is included.

Local changes: aggregate add/subtract use bytewise XOR; the persisted format tag
is 0xDFA1 instead of 0xA335. Build with MDB_HASH_SIZE=8. Counts remain ordinary
integers. This format cannot open an upstream additive database. Datafriend uses
a separate, versioned database directory and validates its own codec metadata.

## Private maps and page storage

The Turtle fork adds two entry points in [lmdb.h](src/lmdb.h) for POSIX and
WebAssembly. The normal file-backed path and its on-disk format are unchanged.

1. Configure a fixed capacity with `mdb_env_set_mapsize`. Open a temporary
   database with `mdb_env_open_memory(env, 4096, NULL)`. The caller owns the
   map exclusively and serializes transactions, including readers.
2. Optionally seed an empty backing store with `mdb_env_bind_pages(env, &io)`
   between transactions. This writes the initial image once. Publish it only
   after the call succeeds. The caller owns the backing store and its lock.
3. Reopen with `mdb_env_open_memory(env, 4096, &io)`, supplying the existing
   length and read, write and flush callbacks. Reads fill the private map
   at startup. Each commit writes dirty pages and overflow runs, flushes,
   writes the alternating metadata page, then flushes again. Each callback
   must transfer the entire range or return an error. Close and reopen the
   environment after a failed commit.

The two metadata pages carry checksums in their unused tails. An incomplete
root can be discarded on reopen. An image with neither root valid is rejected.
This format requires the same build ABI and page size. Use logical export to
move data between incompatible targets. Browser handles and migration policy
belong to the host application.

The [page I/O test](../../datafriend/tests/page_io_test.c) exercises overflow
pages, commit ordering, failed writes and flushes, and torn-root recovery.
