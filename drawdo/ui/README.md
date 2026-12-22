# A small C99 canvas

Include [ui.h](ui.h) for geometry, hit testing, touch tracking and scrolling.
[gpu.h](gpu.h) adds Sokol rendering, native text and RGBA sprites. The screen owns
the layout, gesture policy, animation state and subscriptions. A Datafriend watch
can mark that screen dirty directly.

The `ui_draw_*` functions add geometry to a scene through a canvas.
`ui_render_to_screen` renders the scene inside the current display pass.
`ui_render_to_texture` runs its own offscreen pass to produce a reusable texture.

```c
// Keep scene zero-initialized in the app. Rebuild when content or geometry changes.
ui_text_begin();
ui_canvas page = ui_begin_scene(&scene, (ui_rect){0, 0, width, height});
ui_canvas list = ui_transform(page, 0, -offset, 1, 0);
ui_rect box = {40, 80, 44, 44};
ui_draw_dot(list, (ui_point){62, 102}, 5, 0xf44336ff);
bool over = ui_hit(list, box, finger.last);
```

Canvas values carry a translation, uniform scale, rotation in radians and screen
scissor. Pass them by value into ordinary functions. Use `ui_local` for drawing
coordinates. A rotated clip uses its axis-aligned bounding box. Pointer IDs
stay captured until release or cancellation. Timestamps and frame deltas use
seconds. Offsets, geometry and velocity use logical points and points per second.

## Visible ranges and pointer capture

Link `drawdo_visibility` and include [visibility.h](visibility.h).
Each scrolling component owns a Datafriend index and a movable range watch.
The component reads the range directly when it draws or tests a touch.

```c
// by_y comes from df_order(geometry->result, ROW_Y).
// Keep window between frames and initialize it to NULL.
if (!ui_project_range(&window, by_y, camera, UI_BY_Y, max_height))
    return false;

ui_range_cursor cursor;
if (!ui_range_begin(&cursor, window->result, UI_FORWARD))
    return false;
uint32_t id;
while (ui_range_next(&cursor, &id)) {
    ui_rect box = task_bounds(window->result, id);
    if (ui_intersects(camera, box))
        draw_task(camera, id, box);
}
```

- `ui_project_range` projects the clip onto the chosen axis. The maximum
  extent includes items that start before the viewport and overlap it.
  Use separate watches for simultaneous appearances at different scales.
- `ui_range_begin` borrows the ordered IDs. Finish iteration before editing
  the range. `ui_range_sorted` can order that subset by another attribute,
  using a caller-owned `df_entities` buffer. Release the buffer with
  `df_entities_free` and the watch with `df_watch_remove` before closing
  the source query.
- On pointer down, read the existing range in `UI_REVERSE` order and
  test the point using the displayed camera. Fixed controls can test
  their bounds directly. Offer each match with
  `ui_offer_hit(&query, id, group, height)`. The highest match wins.
  Equal heights in a group keep the last painted item. Debug builds
  flag competing groups tied at the winning height.
- Pass the completed query to `ui_dispatch_pointer` on down. Move, up and
  cancel follow the same pointer ID and accept a null query, even when the
  original range has closed.

The [range tests](../tests/visibility_test.c) cover independent
cameras, ordering, clipping, capture and cleanup.

## Component facts

[components.h](components.h) is an optional header for applications using
Datafriend with `drawdo_visibility`. Supply your own `ui_component_fields`
attribute IDs. `ui_place_component` stages the geometry, hit flag, stable
subject and default draw and paint order in an existing edit. A null label
leaves the caption to a separate callback. Include x in the visibility query
so placing an empty rectangle hides the component.

For a single pointer, pass the current hit ID and phase to
`ui_component_press` and keep its capture value between samples. A matching
release returns the activated ID. Cancellation clears the capture. Zero
means no hit. Use `ui_dispatch_pointer` for pointer IDs and drag thresholds.

## Rendering

Use the CMake target `drawdo_ui` with a Sokol implementation and the two
platform functions for text initialization and shutdown plus `text_raster_render`
from [raster.h](raster.h). Call `ui_gpu_open` after Sokol setup, then
`ui_render_to_screen(&scene, pixel_width, pixel_height, scale)` once per frame inside a
Sokol pass. Batch order follows paint order. Unchanged scenes reuse the vertex
buffer. Call `ui_free_scene` and `ui_gpu_close` before Sokol shutdown.

Generate premultiplied RGBA8 pixels in C, upload once and reuse the view.
UV rectangles are normalized, so the same image can hold an entire sprite sheet.

```c
ui_image atlas = ui_upload(pixels, width, height);
// At paint time, choose one of eight horizontal frames.
ui_draw_sprite(list, atlas.view, (ui_rect){40,80,44,44},
          (ui_rect){frame / 8.f, 0, 1.f / 8.f, 1}, 0xffffffff);
// Destroy only after the last scene referencing the atlas is retired.
ui_destroy_image(&atlas);
```

Use `ui_text` to measure and cache a paragraph and `ui_draw_label` to paint it.
Monochrome labels use a single R8 coverage channel. The shader applies the
draw color, so changing it reuses the same texture. Labels with intrinsic
glyph colors (such as emoji) retain premultiplied RGBA8. The cache charges
one or four bytes per pixel respectively.
Use `ui_text_scaled` for a smaller render target. It keeps the original
layout scale for measuring and wrapping. The target scale controls the bitmap
resolution and is part of the cache key. Text textures are valid through the current scene. The next `ui_text_begin`
allows eviction. The cache has a 16 MiB budget and retains at most 480 labels.
DrawDo caps that count at the smaller of Sokol's image and view pool sizes.
Each label uses one image and one view. For the full cache, size both pools
for 480 labels plus the other resources the application uses.

When preparing an offscreen target while the current scene stays on screen,
save the value returned by `ui_text_begin_temporary()`. Pass it to
`ui_text_end_temporary()` after submitting the target. This releases only
the new pins and keeps the current scene's labels protected.

To draw a scene into a reusable transparent image, call `ui_render_to_texture`
before the display pass with the target size in pixels and pixels per point.
Composite with `ui_draw_texture` and release with `ui_destroy_texture`. The
caller decides when the contents need repainting. Each target uses one image
and two views from the Sokol pools.

Edit [shaders.glsl](shaders.glsl), run `drawdo/tools/janet drawdo/ui/shaders.janet` from the
workspace root, and rebuild the app. Set `SOKOL_SHDC` or put `sokol-shdc` on
PATH. The generated
header covers Metal for macOS and iOS (simulator and device), plus GLES 3 for Android.
Ordinary builds use the checked-in header. Draw custom Sokol passes before
or after the UI as needed. The host tests exercise the CPU side without a GPU.

## Saved callback diagnostics

Include [diagnostics.h](diagnostics.h) after Datafriend's
`subscriptions.h`. Pass `ui_trace_record` to `subOpen` as its report
function, or call it once per successful report in a custom recorder.
Use one dispatcher per store. Set `UI_TRACE_ENABLED` on entity 0 to
`df_bool(true)` to begin recording. Pausing preserves the recent calls.
Use `ui_trace_clear(&edit)` to clear the log independently of the switch.

The last eight calls use transient fields only. Entity 0 holds the latest
sequence, and `ui_trace_row(sequence)` selects a slot from 58980 through
58987 by default. Check the slot's sequence before reading. Producers and
readers must agree on `UI_TRACE_FIRST` if they override it.

| Transient field | Recorded value |
| --- | --- |
| 2900 | Recording flag on entity 0 |
| 2901 | Sequence on entity 0 and each slot |
| 2902, 2903 | Subscription and query references |
| 2904 | Callback name |
| 2905, 2906 | One-based settlement round and initial, state or event trigger |
| 2907, 2908 | View size and number of staged operations |
| 2909, 2910 | Optional app-supplied argument and result summaries |

The recorder appends to the same edit as the callback. Keep these fields
out of the queries that trigger recorded handlers. Only put information
appropriate for other local readers in `Report.args` and `Report.result`.
The library never logs raw input values automatically.
