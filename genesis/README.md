# Genesis

Genesis runs a C program from one Datafriend database against a second database containing
application data. A program can itself use [the public API](../genesis.h) to create and run other
programs. The native MIR backend runs trusted code in process on macOS and Linux.
The host supplies the event loop and graphics target.

## Try it

From the Turtle Software root, with CMake 3.22 or newer and a C11 compiler installed, run

```sh
cmake -S genesis -B genesis/build -DCMAKE_BUILD_TYPE=Debug
cmake --build genesis/build --parallel
ctest --test-dir genesis/build --output-on-failure
```

## Live documents and watched files

[genesis_collaboration.h](../genesis_collaboration.h) opens a program directly
from collaborative documents. The host can opt out at build time with
`-DGENESIS_COLLABORATION=OFF`. Each source document has a local compiler path
(attribute 2020). Rebinding replaces the source membership atomically.
A single program database can contain other unbound experiments.

```c
GenesisDocument files[] = {{"main.c", main_doc}, {"step.h", step_doc}};
if (!genesis_collaboration_bind(program, files, 2)) return false;
Genesis *app = genesis_collaboration_open((GenesisConfig){
    .program = program, .data = data, .schedule = schedule, .context = host,
});
```

Bind documents in the same database. The binding survives restart.
Call `genesis_collaboration_open` directly on subsequent launches.
The runtime keeps its own document readers. Edit handles may be released
after binding unless a checkout or watch still borrows them.

The subscription follows membership, document names and live update tails.
A committed edit or peer pull requests a frame. Before that frame, the
runtime reads the missing updates and compiles a consistent source snapshot.
The existing hot reload rules apply. Invalid code leaves the previous program
running. Unbound documents, file metadata and version snapshots do not wake
the instance. **Only bind trusted documents.** Edits can execute as native
code in the host process.

[examples/watch.c](examples/watch.c) is a standalone host for one watched
source file. On macOS or Linux with the POSIX adapter enabled, build the test
targets above and run from the Turtle repository root.

```sh
demo=$(mktemp -d)
mkdir "$demo/db"
cp genesis/examples/watched_counter.c "$demo/main.c"
echo "$demo/main.c"
genesis/build/genesis_watch "$demo/db" "$demo/main.c"
```

Edit the printed file in another window. Change `count += 1` to `count += 5`
and save. The next frame prints 6. Press Enter to exit. Reuse the same
directory and path to resume after offline edits.

The host sleeps on a pipe, stdin and any deadline requested by the program.
[Collaboration](../collaboration/README.md) signals the pipe on file or document
changes. All reconciliation runs on the database owner thread. There is no
periodic scan or custom mount. Directory replacement and arbitrary new files
require explicit binding changes. A quiet interval coalesces ordinary saves.
Use an atomic rename for tools that pause between writes.

## Two counters through Littlebear

Build the default test targets above. Run the [integration test](tests/shared_counter.py)
with Python 3 and the numeric address and port of a Littlebear relay you control.

```sh
python3 genesis/tests/shared_counter.py 127.0.0.1 7777
```

The test launches two [hosts](examples/shared_counter.c), each with a fresh
signing key, database directory, source checkout and counter. It exchanges public
keys over stdin. Each process pushes its own log, follows the other publisher
and pulls new updates when the mirror's document tails change. Both processes
sleep on filesystem notifications, network readiness, network deadlines and stdin.
The test edits real files using both in-place saves and atomic replacements.

To run the second host on another machine, put a build of
`genesis_shared_counter` and Python 3 there. Use a relay address reachable
from both machines. SSH launches the host and drives local file edits. Only
Littlebear carries the collaborative updates.

```sh
python3 genesis/tests/shared_counter.py "$RELAY_IP" 7777 \
  --ssh "ssh -T user@linux" --remote-binary /path/to/genesis_shared_counter
```

The test checks every frame and reload, including independent offline changes,
reconnection, switching one host to a fork while the other stays on main, and
a two-parent merge. It also pauses one publisher while receiving a change,
resumes to converge, compares both pairs of files byte for byte and waits for
both withdrawals before exit.
Main adds 7 + 1 and trial adds 7 + 5. The counters finish at 79 and 60 because
they ran different frames.

For a manual session, run the binary twice with `ADDRESS PORT create` and
`ADDRESS PORT join`. Paste each printed public key into the other terminal.
Only change the single digits returned by `step` and `bonus` in the printed
directories. The host checks the whole source against this template before
execution and exits on other edits. Try `tick`, `offline`, `online`, `fork`
(creator), `use trial`, `use main`, `merge` (creator with divergent branches)
and `quit`. Use `pause` to suspend outgoing edits, `share` to publish the
full history again, and `private` to withdraw this host's published copy.
Wait for `withdrawn` before quitting to confirm removal. The demo explicitly
starts sharing each new database. These are disposable checkouts. Normal exit removes local files
and keys. The relay can retain published demo data. Use a trusted relay and
test peers. Native code execution has no sandbox.

The x86-64 Linux run used a release build. Zig's checked debug build traps
on an unaligned load in MIR's `mir_get_key_part` during compiler startup.

## Plain source folders

[genesis_files.h](../genesis_files.h) provides two optional operations on POSIX
hosts. Set `-DGENESIS_FILES=OFF` to build without the directory adapter.

```c
// Export once when creating a new folder.
bool created = genesis_files_export(program, "/projects/counter");

// Import on startup or after a file change, on the program database thread.
GenesisFilesResult result = genesis_files_import(program, "/projects/counter");
```

Export writes a new directory and refuses existing paths. Import reads
ordinary `.c`, `.h` and `.inc` files recursively, with `main.c` at the root.
It skips hidden entries and symlinks. Use a dedicated source folder and
keep build outputs outside it. Git is independent. The adapter does not
consult ignore rules, the index or repository metadata.

Import replaces the complete program in one edit only after two reads
agree. On `GENESIS_FILES_BUSY`, retry after the files settle. This is a
consistency check, not a filesystem transaction. Standard unresolved
text conflict blocks return `GENESIS_FILES_CONFLICT` and leave the program
unchanged. The existing limits of 256 files and 4 MiB apply. Only import
trusted source because Genesis executes it in the host process.

## Running a child program

Start with [the parent](examples/parent.c). It reads the counter's storage path from its
own data during `init`. It opens that directory once, finds the installed `program`
database and opens the counter's `data` database. It forwards each frame to the
child and closes the child before closing storage. The [counter](tests/child.c) uses an integer as its
drawing target so it can run without a window.

The [test host](tests/runtime.c) installs the counter before launching the parent.
The file name and raw C text are only needed at installation or when editing the program.

```c
GenesisFile file = {.name = "main.c", .raw_source = counter_code};
bool installed = genesis_write_program(counter_program, &file, 1);
```

The test verifies the counter survives a parent restart and can subsequently run on
its own. A separate [test fixture](tests/parent.c) exercises creating a new child
from inside MIR, editing it live and waking the parent between frames.

## Presentation targets

The host supplies one or more targets and calls the application once. A standalone
window can use ID zero and the default kind.

```c
GenesisTarget window = {
    .surface = output, .width = width, .height = height, .scale = scale,
};
GenesisFrame f = {
    .targets = &window, .target_count = 1,
    .events = events, .event_count = event_count, .time = now, .delta = elapsed,
};
genesis_frame(app, &f);
```

A single-view program can draw directly to `f->targets[0]`. To render several
presentations together, supply a longer array. The application defines the
numeric `kind` and the type of the object behind `surface`. A target's ID is
stable within one running application across resizes and array reordering.
The host owns the output and decides how to retain and composite it. There is
no registration step.

```c
void frame(const GenesisFrame *f) {
    for (unsigned i = 0; i < f->event_count; ++i) {
        const GenesisEvent *event = &f->events[i];
        const GenesisTarget *target = genesis_target(f, event->target_id);
        if (target) handle_input(target, event);
    }
    update(f->delta);
    for (unsigned i = 0; i < f->target_count; ++i)
        draw(f->targets[i]);
}
```

The presenter converts coordinates to local points using the placement that
was visible when the event occurred. Keep the input stream in delivery order.
A delayed event can name a removed target. The lookup then returns NULL, so
avoid recycling that ID while its events are outstanding. A missing target
array, duplicate IDs, zero targets or a missing nonempty event array return
`GENESIS_INVALID_FRAME` before consuming a scheduled wake or pending reload.

## Optional GPU surfaces

Set `GENESIS_SOKOL=ON` before adding the Genesis subdirectory to expose
[genesis_graphics.h](../genesis_graphics.h) and Sokol GFX to trusted MIR programs.
The host supplies the Sokol implementation, initializes the device and submits
the whole frame with one `sg_commit()`. The default build has no graphics dependency.

A GPU host can pass a `GenesisSurface *` through `GenesisTarget.surface`. A
surface is one single-sample color image with two views. The dimensions are
physical pixels. The creator calls `genesis_surface_destroy` before Sokol shutdown.

```c
GenesisSurface *out = genesis_surface_create((GenesisSurfaceConfig){
    .width = 1280, .height = 720, .format = SG_PIXELFORMAT_RGBA8,
});
```

Check for a null result before use. A child borrows the output for its frame
and can use `out->color` as a pass attachment. It can allocate intermediate
images, depth attachments and pipelines independently. End all passes before
returning or entering a child. The parent can then bind `out->texture` in a
later pass, retaining the same image across frames until resize or close.

End a pass that writes a Genesis surface with `genesis_surface_end_pass(out)`.
It calls `sg_end_pass()` and advances `out->content_version` immediately so a
parent composing later in the same host frame sees the write. If a separate
graphics library ends the pass or writes the surface directly, call
`genesis_surface_mark_written(out)` once after that write instead.

Compare the pair `(out->texture.id, out->content_version)`. The version is a
64-bit write counter scoped to that surface. Zero means unknown. Skipping a
pass leaves it unchanged. Writing identical pixels still counts as a write.
This counter does not wait for GPU completion or schedule another frame.

All applications share one Sokol device and run serially. This is cooperative
ownership, with no isolation between trusted applications. The compiler's
[import list](../genesis_native_compiler.c) selects the resource, pass and drawing calls
available to MIR. Only the host sets up, commits and shuts down Sokol.

## Reactive frames

Each application receives its own borrowed `Genesis *` in `init`. Pass it through
a Datafriend closure to request a frame from a callback. The target stays the same
even if another application commits the edit or the host drains the queue.

```c
static DatafriendDatabase *model;
static DatafriendWatch *watch;

static void changed(void *context, DatafriendView *view) {
    genesis_request_frame(context);
}

void init(Genesis *app, DatafriendDatabase *data) {
    model = data;
    unsigned field = 1000;
    watch = datafriend_watch_entity(data, 1, &field, 1, (DatafriendClosure){changed, app});
}

void shutdown(void) {
    datafriend_watch_remove(model, &watch);
}
```

The same pattern works for `DatafriendFailure`. The host drains queued writes with
`datafriend_database_drain` between frames. Finish draining before restarting or closing
a program so that its code and callback contexts are still valid. Remove watches
during shutdown. The program database has a separate automatic watch for code edits.

## Embed it

Use `add_subdirectory(path/to/turtle_software/genesis genesis-build)` and link
`genesis::genesis`. Supply two distinct open database handles. Genesis borrows both for
the lifetime of the instance. They can share storage or come from separate
directories. Close the instances before releasing their databases.

```c
Genesis *app = genesis_open((GenesisConfig){
    .program = program,
    .data = data,
    .schedule = wake,
    .context = window,
});
```

- Install or edit the whole set of source files with `genesis_write_program`. It commits
  one edit to the program database and reuses file entities by name. A program
  contains a `main.c` translation unit and optional headers. The initial limits are 256
  files and 4 MiB combined. Use exact names relative to the root of the program.
- Opening compiles the current snapshot, calls `init(app, data)` and requests a frame.
  On failure it returns NULL. Compiler diagnostics go to stderr.
- The optional schedule callback arms a wake at a monotonic deadline in seconds.
  Zero means as soon as possible. This can occur during open or a Datafriend callback.
  Queue work and return. Serialize all calls on one thread.
- On input, resize or a scheduled wake, call `genesis_frame(app, &frame)` with one ordered
  event batch. Targets, events and text are borrowed for that call. Each frame consumes
  pending requests. Reissue future deadlines from the frame if still needed.
- Programs implement `void init(Genesis *, DatafriendDatabase *)`, `void frame(const GenesisFrame *)` and
  optionally `void shutdown(void)`. The runtime supplies `genesis.h` and defines
  `GENESIS_PROGRAM`. Use `genesis_request_frame(app)` for the next frame and
  `genesis_request_frame_at(app, deadline)` for a timed wake. Pass the parent handle
  as the child's schedule context to relay its deadlines to the parent. Close children
  during the parent's shutdown.
- `genesis_close` removes the source watch, calls shutdown and releases all generations.
  The application is responsible for releasing its own resources in shutdown.

## Live edits

An edit wakes each instance. Genesis snapshots the latest sources once before the next frame.
The host may also call `genesis_reload` directly. Both return a `GenesisReload` result.
A compatible patch keeps global storage and existing function pointers. The compiler follows
direct calls before inlining so an edit to a helper also rebuilds its callers. Syntax errors
and missing imports leave the last working version active. The current input batch is delivered
once even if an edit is declined.

Changes to global declarations, function signatures, the file set or the code leading to
`init` generally require an explicit `genesis_restart`. Restart compiles a replacement
before shutting down the old instance. It starts fresh C state and reuses the data database.
Genesis does not migrate schemas or clear application database facts on restart.
MIR generations stay alive until restart or close because pointers to old literals can escape.
After 32 patches the next change requires restart.

## Scope

The native backend uses a private build of the sibling MIR frontend and an embedded SDK.
[The import list](../genesis_native_compiler.c) currently exposes Genesis and a subset of Datafriend and
libc. The source checks and thunk patching adapt the Studio compiler's reload strategy.
There is no Studio build dependency. Native C runs with host privileges. A crashing program
or a fatal MIR error can terminate the host. Only load trusted programs.

The portable C interface has no platform window, graphics backend or worker protocol in it.
The two guest examples also compile as wasm32 objects with freestanding Clang. Browser
compilation, execution, scheduling and persistence still need integration with the web host.
