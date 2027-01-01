# Saved Datafriend queries

Include `datafriend_queries.h` and link `datafriend::datafriend`. Opening
an interpreter opts one store into the local attribute vocabulary in that
header. Reserve those attribute IDs for the interpreter when using it.
Ordinary Datafriend stores incur no catalog or watch cost until opened.

## Store and handle lifetime

Open one interpreter per store and share it between consumers. Each instance
owns its catalog, active query index, pending edits, callback context and watches.
The caller owns the store and callback context. Keep both alive until close.
IDs are local to the instance. Two namespaces can define the same ID differently.
Serialize calls across a database as required by Datafriend.

```c
DatafriendQueries *lib = datafriend_queries_open(store, NULL, NULL);
if (!lib) return false;
DatafriendSavedQuery *preview = datafriend_queries_acquire(lib, selected_id);
if (preview) {
    DatafriendView *view = datafriend_saved_query_result(preview);
    if (view) display(view);
    else show_error(datafriend_saved_query_error(preview));
    datafriend_saved_query_release(&preview);
}
return datafriend_queries_close(&lib);
```

For a live preview keep the handle across frames. After Datafriend finishes
propagating edits, call `datafriend_queries_sync(lib)` before reading results again.
If propagation spans frames, resume with the next budget. If sync fails,
defer reads and retry. A definition error is local to that query. Check
`datafriend_saved_query_error` when the result is NULL. Repairing or restoring a
definition updates existing handles on the next sync.

An optional callback receives the supplied context and a query ID. It can
run synchronously during registration, propagation, plan replacement or
release. Mark dirty state and return. Avoid editing, reading or releasing
handles inside the callback. Multiple notifications can describe one edit.
Call sync even when no result notification arrived so definition and
reference changes take effect.

- Acquire returns NULL for an absent definition or failed allocation.
  Each successful acquire requires a separate release, even when two
  handles have the same address. Release clears the caller's pointer.
- Result views are borrowed. Read them before the next mutation, sync,
  release or close. Copy values the application needs to retain.
- Close releases automatic subscriptions and clears the interpreter pointer.
  It returns false and leaves the instance intact if any acquired handle
  remains. Release those handles and retry before closing the database.

## Definition and subscription facts

The public header names the local attributes used by the workspace.
`DF_SAVED_QUERY_SIZE` identifies a definition and gives its clause count.
Clause entities point to the definition and a field descriptor. Each has
a zero-based clause index, a subject variable, a projection flag, and either
a value variable or a typed literal. The descriptor supplies the attribute
code, type and title. At least one clause must project facts. The current
Datafriend compiler accepts 1–32 clauses and variable indices 0–63.
The catalog has no fixed query count limit.

A descriptor with type `query` declares that facts of its attribute subscribe
to their target definitions. A descriptor with type `entity` keeps references
passive. Use `datafriend_queries_binding(lib, entity, attr)` after sync and pass its
nonzero ID to `datafriend_queries_view(lib, id)` for a borrowed result. The last
reference or explicit handle to disappear releases the watches. A dangling
link remains tracked so restoring a definition can reactivate it.

Each interpreter watches the catalog and descriptor types, plus one watch
per query-valued attribute. Each demanded definition uses one watch with
`DF_PULL`. A valid active plan adds one result watch. The active index
contains only demanded definitions. The [change iterator](README.md#watch-changes)
provides the owner IDs to update. Initial registration, resets and recovery
can rebuild a reference map.

## Inspection and snapshots

`datafriend_queries_catalog` reports a borrowed definition view, the number of active
definitions and the number with valid live results. Compare membership and
binding revisions for equality across syncs on the same instance. Enumerate
active IDs with `datafriend_queries_active_at` and inspect their clause IDs, plan
attributes, projection bits, errors and reference counts with
`datafriend_queries_inspect`. Explicit holds are excluded from the consumer count.
`datafriend_queries_references_at` enumerates declared query attributes and their raw
link views, including dangling links. Re-read borrowed data after changes.

Use `datafriend_queries_once(lib, id, &view)` for a detached snapshot without a live
subscription. On `DF_OK`, release the returned view with `datafriend_view_release`.
A missing definition or an invalid clause description gives `DF_ABSENT`.
A failure executing a query gives `DF_ERROR`.

## Regression tests

From the Datafriend directory, run the native test target with CMake.

```sh
cmake -S . -B build/native -DDATAFRIEND_TESTS=ON
cmake --build build/native --target queries_test engine_test
ctest --test-dir build/native -R '^(queries|engine)_test$' -V
```

The test creates an isolated temporary database with two namespaces. It
checks callback isolation, shared and pending handles, close order, index
growth and deletion, compiler limits, automatic subscriptions, batched
edits, deletion and repair. It also measures replacements with 3 and 4,099
references. Timings include the write, propagation, sync and binding lookup.
Watch counts and correctness are asserted independently of machine speed.
