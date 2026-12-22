# Edit history from Genesis Studio+

The most useful result was that the sidebar drag had 1,804 edits, but changing
just one preference restored the layout. Full edit traces are useful for
debugging. User undo can be much smaller if the workspace identifies the
authoritative edit and lets its subscriptions recompute the rest.

## Run on macOS

Use sibling turtle_software and genesis_studio_plus checkouts, the Studio
Metal prerequisites and a logged-in desktop. Run from turtle_software.

```sh
sh datafriend/experiments/history/run.sh
DF_HISTORY_LIVE=1 sh datafriend/experiments/history/run.sh run
DF_HISTORY_OFF=1 sh datafriend/experiments/history/run.sh run
```

The first command builds under `build/history` and runs the fixture. Pass
`build` alone to compile. The private host accepts only `--smoke`. It uses
a temporary database and Studio's local test agent. The script disables
provider and volume-mount tests. The modified socket format is for this
paired host and worker only. Do not deploy this recorder or attach to an
existing database. It assumes an empty database, one serialized host thread,
no deferred local batches and at most 31 namespace IDs.

## Workload

Studio opens a workspace, resizes the window, drags the sidebar in 180
steps, edits the prompt, selects providers, lassos controls, captures a PNG,
exercises read-only session access, saves invalid C, fixes and reloads it,
runs a mock turn, edits layout.c, switches workspaces and returns. The
fixture releases at the new sidebar position, 440 points instead of 260.
The app checks both widths during the optional live test.

## Measurements

Two Release runs on Apple M3 took 4.45–4.51 s each, excluding offline
analysis. In the 4.51 s run the fixture produced 428 edits and 2,111 changed
facts per second. Of 8,900 non-deletion values, 7,429 repeated a previous
encoded value somewhere in the trace. The recorder checks byte equality
after a hash match. Repeats accounted for 126,208 of 215,105 payload bytes.

| Class | Edits touching class | Fact changes | Forward bytes | Forward bytes with zlib |
| --- | ---: | ---: | ---: | ---: |
| Transient | 1,910 | 9,359 | 275,686 | 77,410 |
| Local | 25 | 168 | 138,883 | 41,937 |
| Shared | 0 | 0 | 0 | 0 |
| Combined | 1,933 | 9,527 | 414,481 | 121,635 |

Mixed edits count once per affected class. The shared path was unexercised.
The source seed and opening a second workspace contribute heavily to local
bytes. A three-second drag alone generated 236,001 forward bytes, all
transient. Sustaining that motion continuously projects to 269 MiB/hour
raw or 74 MiB/hour compressed. This is a stress rate. The fixture includes
neither long idle periods nor a real provider stream.

The capture hooks took 0.32–0.34 ms total. This measures retention and
bookkeeping only. It excludes IPC tagging, analysis, printing, releasing the
log and persistence. Drag time was 3.008–3.009 s versus 3.007 s with the
recorder off. The display limits this test. The off mode still uses the same
modified protocol. Record arrays allocated 469,392 bytes and replaced
boxes occupied about 151,344 bytes of shared arena slots, excluding heap
headers. Retaining those references indefinitely would pin a finite arena.

## Encodings and replay

The memory log retains boxes before and after each normalized change. A
separate sequence number counts committed edits across namespaces. It is
independent of the shared replication revision. The forward stream stores
a 44-byte header (sequence, monotonic timestamp, namespace number, origin,
callback trigger, entity counter and count) and an 8-byte key plus a
length-prefixed value per change. A sentinel length represents deletion.
The namespace catalog is supplied separately. Compression uses independent
64 KiB chunks at zlib level 1.

Recording old values as well took 543,087 bytes. Storing that information
in a fresh local Datafriend namespace increased data.mdb by 802,816 bytes
for one blob per edit (split at 60,000 bytes) or 2,654,208 bytes for a
separate entity per edit and per change. Offline writes took roughly 17
and 37 ms respectively. These are buffered file growth measurements with
page overhead, not estimates of steady-state disk use or synchronous flush
latency. The recorder does not implement a crash-safe journal.

Replay decoded the forward stream into an empty buffered database in
2.40–2.49 ms. It compared every fact, namespace size and entity counter
after the drag and at the end. The timing excludes comparisons and the
undo exercise. It reconstructs data without running app code, providers
or external effects.

## Causality and undo

The experiment tags writes by host, worker connection or session volume.
A worker receives the common originating edit number of the subscription
updates in a reply. Distinct merged triggers are marked ambiguous. The
client echoes this context on edits inside synchronous callbacks. In these
runs, 1,656 of 1,697 worker edits had one trigger, two had merged triggers
and 39 had none. The longest chain was five hops. These tags describe
delivery, not data dependencies. Initial callbacks, delayed work and user
intent require separate handling. Worker-provided tags cannot confer authority.

The test knows the gesture boundaries. Its 7,459 fact changes touched
54 keys and left 52 different. The net before/after record was 1,803 bytes
versus 332,945 for the detailed trace. Replaying one inverse edit and one
redo restored both exact states. A simulated per-key version check rejected
the entire undo after a later write, even after the value changed back.
A production implementation would update versions on all publications,
including deletions. The raw inverse includes input state, which makes it
unsuitable as a universal user-facing undo operation.

The separate live run changed only the sidebar width preference, using the
first old value for undo and the last new value for redo. The original
worker recomputed all 140 stored geometry facts correctly in both directions.
This is a workspace-specific test. Datafriend cannot infer that preference
from the trace alone.

History may contain deleted source, messages, input and revoked grants.
Any future history service needs bounds, namespace access checks and a
separate policy for sensitive metadata. Keep the raw trace in the host.
