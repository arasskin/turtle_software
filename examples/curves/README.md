# DrawDo on macOS

Use Xcode's command line tools, CMake and Ninja. The Janet launcher builds
its interpreter from the vendored sources on first use.

From the repository root, run any of these commands.

```sh
drawdo/tools/build --mac           # Compile Curves and print the .app path
drawdo/tools/reload --mac          # Build, then start or replace Curves
drawdo/tools/reload --mac --cold   # Restart using the new build's defaults
```

Drag either orange handle, resize the window, edit [main.c](main.c) and
run `reload --mac` again. The handle positions and window frame should survive.
Press **R** to reset the curve. A build failure leaves the running app alone.
There is no file watcher. Start the development session with `reload`, since
opening the bundle directly skips the handoff.

## Start another app

Copy [CMakeLists.txt](CMakeLists.txt) and [main.c](main.c) into a sibling
directory. Give the target and bundle identifier unique names. Point the
commands at that directory, for example `drawdo/tools/reload --mac examples/my-app`.
The [CMake helper](../../drawdo/cmake/DrawDoMac.cmake) links Sokol, Metal, the DrawDo
canvas, TextKit and Datafriend. Use one app target per project. Sokol owns
the window and input callbacks. Mouse positions are in framebuffer pixels,
so divide by `sapp_dpi_scale()` to work in canvas points.

The sample opens a scoped store under `~/Library/Application Support/<bundle-id>/`.
Keep local and shared facts in that store. For state that should last only
through development restarts, use stable `DF_TRANSIENT` attribute numbers.

1. Seed transient defaults in the init callback. Call `drawdo_native_mac_reload_start(store, NULL)`
   before subscribing. An optional predicate can reject obsolete facts.
2. After `sg_commit()`, call `drawdo_native_mac_reload_frame(store, busy)`. Pass true during a
   drag, unfinished edit or other operation that must complete before quitting.
3. Release watches and close the store in the ordinary Sokol cleanup callback.
   Guard both reload calls with `#ifdef DRAWDO_RELOAD`. Release builds omit them.

The running app saves its window frame and [transient snapshot](../../drawdo_ui_snapshot.c)
in the project's `build/mac/` directory, then quits. The command waits for it to
exit, starts the new process, and reports the time between frame submissions.
Compilation happens before this interval. The snapshot is limited to 8 MiB.
Quitting normally or using `--cold` drops transient state. Both keep durable data.
If a request times out, finish input and bring the window forward. See
`build/mac/app.log` for app output.
