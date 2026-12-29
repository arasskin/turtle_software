# Typed subscriptions

For a C program in one translation unit include `datafriend/subscribe.h`.
The following functions share one default runtime in that translation unit.

```c
static const Attribute count = {.id=100, .type=df_integer_value};
static const Attribute total = {.id=101, .type=df_integer_value};
static const Query counts = {.entity=1, .fields={&count}};

static const char *copy_count(df_edit *edit, unsigned handle, df_view *view, Report *report) {
  df_value value;
  if (df_view_get_checked(view, 1, &count, &value) == DF_OK)
    df_set_checked(edit, 1, &total, value);
  return NULL;
}

bool start(df_store *store) {
  return df_open_subscriptions(store, NULL) &&
         df_subscribe(&counts, copy_count) && df_settle();
}
```

Call `df_settle()` after edits or polling. Each round delivers pending
reactions in registration order and commits their shared edit once. A
reaction returns NULL on success. On error, leave the edit unchanged and
return an error string. Keep query definitions alive while subscribed.
Each registration returns a handle or zero on failure. Use
`df_unsubscribe(handle)` to remove a reaction and `df_close_subscriptions()`
before closing the store. A running reaction may remove itself or a later
reaction. New registrations start in the next round.
Use `df_reschedule(handle)` to run a state reaction again with its current
view, for example when a builder receives new bounds. Repeated calls coalesce.

`df_subscribe_to(source, query, reaction)` reads another open store and
writes locally. Remove the watch before closing its source. Named stores
and multi-store joins require a host that resolves them. Studio adds this
and source reflection through its workspace subscription adapter.

For multiple independent runtimes include `datafriend/subscriptions/reactions.h`.
Keep a zero-initialized `DfSubscriptions` at a stable address and pass it to
`df_subscriptions_open`, `df_subscribe_in` (NULL source for local reads),
`df_sub_settle` (false for state), `df_unsubscribe_in` and
`df_subscriptions_close`. Handles belong to their runtime.

# Saved subscription facts

Include `datafriend/subscriptions/bindings.h` for the shared definition watch.
The headers run on the application's store thread. The caller supplies the kind
attribute and value. The subscription ID identifies a stable binding.

| Field | Value |
| --- | --- |
| local.1310 | Query entity |
| local.1311 | Symbolic C callback name |
| local.1312 | Enabled flag |
| local.1327 | Event flag |
| transient.1315 | Calls since worker start |
| transient.1316 | Pause or error message, when present |
| transient.1361 | Source file of the resolved callback |

Use `subDefine` in a seed edit, setting the kind and optional event flag
alongside it. Use `subWatch` to watch definitions and `subRead` on its result.
Names are borrowed until the next edit. Validate names against the callbacks
that can consume the query result. Store function pointers only in the worker.
Use `subStatus` to publish the resolved file and any error. Diagnostics are
excluded from the definition watch. Remove the watch on shutdown.

## Native queries

Keep ordinary Datafriend watches and their delivery semantics. Resolve
bindings when definitions change. Dispatch on the next watch notification.
A native adapter owns event ordering and any guards against replay on startup.
Conversation in Genesis Studio+ is an example.

## Saved queries

Include `datafriend/subscriptions/subscriptions.h` for the optional saved
query scheduler. Declare the query reference field as type query. Pass a
resolver and optional report function to `subOpen`. Call `subSettle` with
false on startup and for state updates. Pass true once for each fresh ordered
sample. Event subscriptions skip initialization and reactivation. A handler
reads a common snapshot and stages edits, leaving the edit unchanged on error.
Each round commits once. Call `subClose` before closing the store.

A worker may set `Subscriptions.validate` before the first settlement.
This read-only hook receives the subscription ID, binding, query library
and a change flag. Check the event mode on each visit. Inspect projections
with `df_queries_inspect` when the flag is true, including initial registration
and repairs. Return NULL for compatibility or a diagnostic string that
remains valid until the scheduler copies it. Errors skip dispatch, clear
the active binding and appear on the subscription. Repair runs state
handlers again and arms event handlers for the next sample.

Transient fields 1317 and 1318 identify the active query and callback.
1328 and 1329 report non-settling rounds and diagnostic changes. The saved
scheduler stops after 16 unsettled rounds. It tracks 128 dirty queries per
round. Overflow refreshes all state handlers and can miss event notifications.

For each successful reaction, the optional recorder receives the supplied
argument and result summaries and scheduler metadata. The store is
borrowed. The query ID, one-based round, one-based delivery ordinal in the
current edit, event and initial flags, input view size and number of staged
operations describe that invocation. Record into the supplied edit and
avoid watching diagnostic outputs in recorded callbacks.

If 16 attempts to advance propagation still leave watches pending,
`subSettle` attempts to write `SUB_STALL` (transient.1330) on entity 0
and returns false. This distinguishes input and state stalls. The last
stall remains available across reloads until explicitly cleared or the
store loses its transient facts. A stall can occur during a nested
notification or with an exhausted budget. Only the pending status is known.
