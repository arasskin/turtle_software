# Genesis

Genesis runs a C program from one Datafriend database against a second database containing
application data. A program can itself use [the public API](../genesis.h) to create and run other
programs. This first library runs trusted code in process on macOS with the native MIR backend.
The host supplies the event loop and graphics target.

## Try it

From the Turtle Software root, with CMake 3.22 or newer and a C11 compiler installed, run

```sh
cmake -S genesis -B genesis/build -DCMAKE_BUILD_TYPE=Debug
cmake --build genesis/build --parallel
ctest --test-dir genesis/build --output-on-failure
```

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
