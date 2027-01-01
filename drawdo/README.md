# DrawDo

DrawDo is a C99 canvas and platform toolkit for Sokol applications on macOS,
iOS and Android. [Sokol](../third_party/sokol/) owns the window, graphics
context and input callbacks. [Datafriend](../datafriend/) supplies scoped
stores, queries and live views. Apps own layout, behavior and attribute IDs.

## Try it on macOS

From the Turtle Software root, run `drawdo/tools/reload --mac`. Drag an orange
handle in [Curves](../examples/curves/README.md) and run the same command
again. For a different app pass its directory after `--mac`. The Janet
launcher builds its interpreter from [the bundled source](../third_party/janet/).

## Components

- [UI](ui/README.md) provides geometry, hit testing, retained scenes, the text cache,
  GLES and Metal rendering, and visible range queries.
- [Native](native/README.md) contains the event loop, Android bridge helpers,
  and [Mac development handoff](../drawdo_native_macos_mac.h). The [snapshot helper](../drawdo_ui_snapshot.h)
  transfers transient Datafriend facts between debug processes.
- [Text buffers](text_buffers/README.md) and [accessibility](accessible_ui/README.md)
  include C interfaces and native mobile adapters. Text buffers also support macOS through AppKit.
- [Clipboard](clipboard/README.md), [haptics](haptics/README.md),
  [file picker](file_picker/README.md), [app links](app_links/README.md) and
  [notifications](notifications/README.md) provide mobile services.

## Host checks

```sh
cmake -S drawdo -B drawdo/build/host -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build drawdo/build/host
ctest --test-dir drawdo/build/host --output-on-failure
```
