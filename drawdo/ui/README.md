# A small C99 canvas

Include [drawdo_ui.h](../../drawdo_ui.h) for geometry, hit testing, touch tracking and scrolling.
[drawdo_ui_gpu.h](../../drawdo_ui_gpu.h) adds Sokol rendering, native text and RGBA sprites. The screen owns
the layout, gesture policy, animation state and subscriptions. A Datafriend watch
can mark that screen dirty directly.

The `drawdo_ui_draw_*` functions add geometry to a scene through a canvas.
`drawdo_ui_render_to_screen` renders the scene inside the current display pass.
`drawdo_ui_render_to_texture` runs its own offscreen pass to produce a reusable texture.

```c
// Keep scene zero-initialized in the app. Rebuild when content or geometry changes.
drawdo_ui_text_begin();
DrawdoUiCanvas page = drawdo_ui_begin_scene_scaled(&scene, (DrawdoUiRect){0, 0, width, height}, dpi);
DrawdoUiCanvas list = drawdo_ui_transform(page, 0, -offset, 1, 0);
DrawdoUiRect box = {40, 80, 44, 44};
drawdo_ui_draw_dot(list, (DrawdoUiPoint){62, 102}, 5, 0xf44336ff);
bool over = drawdo_ui_hit(list, box, finger.last);
```

Canvas values carry a translation, uniform scale, rotation in radians and screen
scissor. Pass them by value into ordinary functions. Use `drawdo_ui_local` for drawing
coordinates. A rotated clip uses its axis-aligned bounding box. Pointer IDs
stay captured until release or cancellation. Timestamps and frame deltas use
seconds. Offsets, geometry and velocity use logical points and points per second.

Pass the render target's pixels per point as `dpi`. The canvas carries this
value in `pixel_scale` through transforms and clips. Use it for `drawdo_ui_text` and
component styles. Each canvas has its own scale so a preview and a window
can use different pixel grids. The original `drawdo_ui_begin_scene` leaves the scale
unspecified (zero) and preserves fractional placement.

`drawdo_ui_draw_label` aligns the label origin after translation, including scrolling.
It preserves the bitmap dimensions and skips alignment under zoom or rotation.
Sprites and paths retain their original coordinates. Use `drawdo_ui_pixel_align` for
a shared baseline or `drawdo_ui_pixel_bounds` for adjacent panes in scene coordinates.
Use the aligned bounds for input and clipping too.

## Visible ranges and pointer capture

Link `drawdo_visibility` and include [drawdo_ui_visibility.h](../../drawdo_ui_visibility.h).
Each scrolling component owns a Datafriend index and a movable range watch.
The component reads the range directly when it draws or tests a touch.

```c
// by_y comes from datafriend_order(geometry->result, ROW_Y).
// Keep window between frames and initialize it to NULL.
if (!drawdo_ui_project_range(&window, by_y, camera, UI_BY_Y, max_height))
    return false;

DrawdoUiRangeCursor cursor;
if (!drawdo_ui_range_begin(&cursor, window->result, UI_FORWARD))
    return false;
uint32_t id;
while (drawdo_ui_range_next(&cursor, &id)) {
    DrawdoUiRect box = task_bounds(window->result, id);
    if (drawdo_ui_intersects(camera, box))
        draw_task(camera, id, box);
}
```

- `drawdo_ui_project_range` projects the clip onto the chosen axis. The maximum
  extent includes items that start before the viewport and overlap it.
  Use separate watches for simultaneous appearances at different scales.
- `drawdo_ui_range_begin` borrows the ordered IDs. Finish iteration before editing
  the range. `drawdo_ui_range_sorted` can order that subset by another attribute,
  using a caller-owned `DatafriendEntities` buffer. Release the buffer with
  `datafriend_entities_free` and the watch with `datafriend_watch_remove` before closing
  the source query.
- On pointer down, read the existing range in `UI_REVERSE` order and
  test the point using the displayed camera. Fixed controls can test
  their bounds directly. Offer each match with
  `drawdo_ui_offer_hit(&query, id, group, height)`. The highest match wins.
  Equal heights in a group keep the last painted item. Debug builds
  flag competing groups tied at the winning height.
- Pass the completed query to `drawdo_ui_dispatch_pointer` on down. Move, up and
  cancel follow the same pointer ID and accept a null query, even when the
  original range has closed.

The [range tests](../tests/visibility_test.c) cover independent
cameras, ordering, clipping, capture and cleanup.

## Component facts

[drawdo_ui_components.h](../../drawdo_ui_components.h) provides optional Datafriend conventions. Layout
stages facts in the caller's edit. Geometry helpers only calculate rectangles.
The last argument of `drawdo_ui_row`, `drawdo_ui_column` and `drawdo_ui_split` is a zero-based index.
Out-of-range indices return an empty rectangle.

```c
DrawdoUiRect bar = {16, 20, 300, 32};
drawdo_ui_set_button(e, Play, (DrawdoUiButton){
    .label = "Play", .bounds = drawdo_ui_row(bar, 4, 2, 0), .enabled = true, .background = Blue
});
```

- Use individual setters such as `drawdo_ui_set_bounds`, `drawdo_ui_set_label`, and
  `drawdo_ui_set_enabled` when several callbacks own different fields. The compound
  setter creates a visible hit region and preserves interaction feedback.
  `drawdo_ui_set_interactive` controls hit testing independently of activation.
- Pass `DatafriendMatch terms[UI_CONTROL_FIELDS]` to `drawdo_ui_query_buttons(terms)` for
  visible buttons or `drawdo_ui_query_controls(terms)` for a mixed paint list.
  The returned query borrows the array until you register or evaluate it.
  `drawdo_ui_get_button(view, id)` returns a value with a label borrowed from the view.
  Resolve your colors and call `drawdo_ui_draw_text_button` or draw directly.
- Give `drawdo_ui_interact_button(store, e, row, phase, hit, serial)` the topmost hit
  or zero. Apply the edit between ordered samples. Custom interactions can
  call `drawdo_ui_set_capture`, `drawdo_ui_set_pressed`, `drawdo_ui_set_hovered` and `drawdo_ui_set_activated`
  themselves. Use distinct button entities for simultaneous appearances.
- `drawdo_ui_query_activation(terms, Play)` selects the last activation serial.
  Match it to fresh input before acting. A restored or newly subscribed view
  may already contain a previous serial.

### Controls with values

The mixed control query includes optional value facts. Use separate edits
for layout and value changes, or stage both together when creating a control.
A layout edit preserves the current value, press and capture.

| Layout | Value setter | Read from a control view | Default paint |
| --- | --- | --- | --- |
| `drawdo_ui_set_toggle` | `drawdo_ui_set_checked` | `drawdo_ui_get_toggle` | `drawdo_ui_draw_toggle` |
| `drawdo_ui_set_slider` | `drawdo_ui_set_value` | `drawdo_ui_get_slider` | `drawdo_ui_draw_slider` |
| `drawdo_ui_set_input` | `drawdo_ui_set_input_text` | `drawdo_ui_get_input` | `drawdo_ui_draw_input` |

```c
// In layout
drawdo_ui_set_slider(e, Volume, (DrawdoUiSlider){
  .bounds=row, .label="Volume", .min=0, .max=100, .enabled=true
});

// In a separate callback, for example when a device reports its volume
drawdo_ui_set_value(e, Volume, 75);

// In paint
drawdo_ui_draw_slider(c, drawdo_ui_get_slider(view, Volume), (DrawdoUiTrackStyle){
  .track=gray, .fill=blue, .thumb=white
});
```

The getters include the current value. The layout setters ignore `.checked`,
`.value` and `.text`. Read those fields individually with `drawdo_ui_checked`,
`drawdo_ui_value` and `drawdo_ui_input_text`. They default to false, zero and empty text.
Strings are borrowed from the view. Values use transient `UI_CHECKED`,
`UI_VALUE` and `UI_INPUT_TEXT` facts. A workspace can also supply its own
value directly to the painter, for example `slider.value = mixerGain;`.

Call the pointer helper **once** per sample. Use the control view from
before the edit and apply the edit before the next sample.

```c
unsigned activated = drawdo_ui_interact_button(store, e, surface, phase, hit, serial);
if (activated == Mute) drawdo_ui_interact_toggle(e, view, activated);
drawdo_ui_interact_slider(store, e, surface, view, Volume, phase, hit, point.x);
```

Pass the pointer in the same coordinates as the slider bounds, even outside
the track. Capture keeps the drag active through release. Cancellation keeps
the last applied value. Supply a finite increasing range with finite span.
Invalid ranges or nonfinite values fail the edit. Pointer input and paint
clamp to the range. Changing the range leaves the underlying value alone.

`drawdo_ui_interact_input(e, view, focusedID, text)` accepts the complete text
from the selected editor. The workspace handles focus. The editor owns
selection, composition and undo. Use `drawdo_ui_draw_input` for the text or
placeholder while the editor is detached.

For adjacent choices, pass an array of ordinary `DrawdoUiButton` values to
`drawdo_ui_draw_segments` with the selected zero-based index. Selection comes
from the workspace. Each button keeps its own activation.

For custom attribute IDs, pass `DrawdoUiComponentFields` to `drawdo_ui_place_component`.
A null label leaves the caption to a separate callback. Include x in the
visibility query so placing an empty rectangle hides the component.

For a single pointer, pass the current hit ID and phase to
`drawdo_ui_component_press` and keep its capture value between samples. A matching
release returns the activated ID. Cancellation clears the capture. Zero
means no hit. Use `drawdo_ui_dispatch_pointer` for pointer IDs and drag thresholds.

## Rendering

Use the CMake target `drawdo_ui` with a Sokol implementation and the two
platform functions for text initialization and shutdown plus `drawdo_ui_text_raster_render`
from [drawdo_ui_raster.h](../../drawdo_ui_raster.h). Call `drawdo_ui_gpu_open` after Sokol setup, then
`drawdo_ui_render_to_screen(&scene, pixel_width, pixel_height, scale)` once per frame inside a
Sokol pass. Batch order follows paint order. Unchanged scenes reuse the vertex
buffer. Call `drawdo_ui_free_scene` and `drawdo_ui_gpu_close` before Sokol shutdown.

Generate premultiplied RGBA8 pixels in C, upload once and reuse the view.
UV rectangles are normalized, so the same image can hold an entire sprite sheet.

```c
DrawdoUiImage atlas = drawdo_ui_upload(pixels, width, height);
// At paint time, choose one of eight horizontal frames.
drawdo_ui_draw_sprite(list, atlas.view, (DrawdoUiRect){40,80,44,44},
          (DrawdoUiRect){frame / 8.f, 0, 1.f / 8.f, 1}, 0xffffffff);
// Destroy only after the last scene referencing the atlas is retired.
drawdo_ui_destroy_image(&atlas);
```

Use `drawdo_ui_text` to measure and cache a paragraph and `drawdo_ui_draw_label` to paint it.
Monochrome labels use a single R8 coverage channel. The shader applies the
draw color, so changing it reuses the same texture. Labels with intrinsic
glyph colors (such as emoji) retain premultiplied RGBA8. The cache charges
one or four bytes per pixel respectively.
Use `drawdo_ui_text_scaled` for a smaller render target. It keeps the original
layout scale for measuring and wrapping. The target scale controls the bitmap
resolution and is part of the cache key. Text textures are valid through the current scene. The next `drawdo_ui_text_begin`
allows eviction. The cache has a 16 MiB budget and retains at most 480 labels.
DrawDo caps that count at the smaller of Sokol's image and view pool sizes.
Each label uses one image and one view. For the full cache, size both pools
for 480 labels plus the other resources the application uses.

When preparing an offscreen target while the current scene stays on screen,
save the value returned by `drawdo_ui_text_begin_temporary()`. Pass it to
`drawdo_ui_text_end_temporary()` after submitting the target. This releases only
the new pins and keeps the current scene's labels protected.

To draw a scene into a reusable transparent image, call `drawdo_ui_render_to_texture`
before the display pass with the target size in pixels and pixels per point.
Composite with `drawdo_ui_draw_texture` and release with `drawdo_ui_destroy_texture`. The
caller decides when the contents need repainting. Each target uses one image
and two views from the Sokol pools.

For partial updates, call `drawdo_ui_repaint_texture` with the complete scene and
a half-open rectangle of backing pixels measured from the top left. Include
both old and new locations for moved content. The pass clears this area to
transparent and clips every draw to it. A new or resized target is painted
in full. Use a full repaint when the scale or coordinate mapping changes.

Edit [shaders.glsl](shaders.glsl), run `drawdo/tools/janet drawdo/ui/shaders.janet` from the
workspace root, and rebuild the app. Set `SOKOL_SHDC` or put `sokol-shdc` on
PATH. The generated
header covers Metal for macOS and iOS (simulator and device), plus GLES 3 for Android.
Ordinary builds use the checked-in `drawdo_ui_shaders.h` header. Draw custom Sokol passes before
or after the UI as needed. The host tests exercise the CPU side without a GPU.

## Application IDs

Drawdo defines the first static IDs in [drawdo_ui_ids.h](../../drawdo_ui_ids.h), included by `drawdo_ui.h`.
Use the same starts in each independent Datafriend store.

```c
enum { Model = DRAWDO_FIRST_APP_ENTITY, Card, Number };
enum { CountId = DRAWDO_FIRST_APP_ATTRIBUTE, TitleId };
```

Drawdo reserves 0–999 in both ID spaces. Application enums start at 1,000.
An attribute and an entity can have the same number. Keep static entities
below 65,536. Datafriend allocates descriptors and presentation rows
dynamically. Studio stops workspace allocation at `DRAWDO_TRACE_FIRST`.

## Saved callback diagnostics

Include [drawdo_ui_diagnostics.h](../../drawdo_ui_diagnostics.h) after Datafriend's
`subscriptions.h`. Pass `drawdo_ui_trace_record` to `studio_sub_open` as its report
function, or call it once per successful report in a custom recorder.
Use one dispatcher per store. Set `UI_TRACE_ENABLED` on entity 0 to
`datafriend_bool(true)` to begin recording. Pausing preserves the recent calls.
Use `drawdo_ui_trace_clear(&edit)` to clear the log independently of the switch.

The default retention is 64 calls, with a maximum of 1,000. Entity 0 holds
the latest sequence. Use `drawdo_ui_trace_row(sequence)` and check the slot's
sequence before reading. The ring starts at `DRAWDO_TRACE_FIRST` by default.
Producers and readers must agree on `UI_TRACE_FIRST` if they override it.

| Transient field | Recorded value |
| --- | --- |
| 2900 | Recording flag on entity 0 |
| 2901 | Sequence on entity 0 and each slot |
| 2902, 2903 | DatafriendSubscriptionsBinding and query references |
| 2904 | Callback name |
| 2905, 2906 | One-based settlement round and initial, state or event trigger |
| 2907, 2908 | View size and number of staged operations |
| 2909, 2910 | Optional app-supplied argument and result summaries |

The recorder appends to the same edit as the callback. Keep these fields
out of the queries that trigger recorded handlers. Only put information
appropriate for other local readers in `Report.args` and `Report.result`.
The library never logs raw input values automatically.

## Read-only text selection

Include [drawdo_ui_text_selection.h](../../drawdo_ui_text_selection.h) and link `drawdo_visibility`.
Use a different Datafriend row for each view. The transient fields 4300–4310
store the anchor, focus and gesture. Blocks have nonzero IDs in reading order.
Offsets refer to UTF-8 bytes, with an exclusive end, so wrapping a label
doesn't change its selection.

- Set the label and hit region with `drawdo_ui_set_selectable_text`. Read its layout,
  origin and label with `drawdo_ui_get_selectable_text` at the canvas pixel scale.
- Read `drawdo_ui_get_text_selection` and pass the pointer phase, hit status and
  app-translated keyboard action to `drawdo_ui_get_text_action`. On `UI_TEXT_SELECT`,
  subtract the label origin for `drawdo_ui_get_text_hit`, then pass the hit and
  `DrawdoUiPointerEvent` to `drawdo_ui_get_text_gesture`. Commit the returned state with
  `drawdo_ui_set_text_selection`.
- Pass `drawdo_ui_get_selected_range` for each block to `drawdo_ui_draw_selectable_text`.
  Custom layouts can use [drawdo_ui_text_geometry.h](../../drawdo_ui_text_geometry.h) for hit testing,
  caret positions and selection rectangles. The macOS implementation uses
  TextKit and ships in `drawdo_ui`.
- For copy, `drawdo_ui_get_selected_labels` returns an owned UTF-8 string in reading
  order. Send it to [drawdo_clipboard_set](../clipboard/README.md) on the main
  thread or use `drawdo_ui_set_copy_request` with app-owned fields for a host to
  handle. Free the string after use.

See [the selection test](../tests/text_selection_test.c) for a reverse drag
across two labels and a copy request without a window or system clipboard.

## Clay layout

Link `drawdo_clay` and include [drawdo_ui_clay.h](../../drawdo_ui_clay.h). The target supplies
the Clay implementation. Create a reusable `DrawdoUiClay *layout` with
`drawdo_ui_clay_create(NULL)` for each independently laid out surface. Check
for allocation failure and call `drawdo_ui_clay_destroy(layout)` at teardown.

```c
drawdo_ui_clay_begin(layout, width, height, canvas.pixel_scale);
CLAY({.id = CLAY_ID("Heading"), .layout.padding = CLAY_PADDING_ALL(8)}) {
  CLAY_TEXT(CLAY_STRING("Notes"),
            CLAY_TEXT_CONFIG({.fontSize = 16, .textColor = {255,255,255,255}}));
}
Clay_RenderCommandArray commands = Clay_EndLayout();
Clay_ElementData heading = Clay_GetElementData(CLAY_ID("Heading"));
if (heading.found) { /* heading.boundingBox is in local coordinates */ }
if (!drawdo_ui_clay_draw(layout, canvas, commands, NULL)) {
  /* drawdo_ui_clay_error(layout) describes the first failure this frame. */
}
```

Begin selects Clay's current context. Finish one layout and draw its
commands before starting another on the rendering thread. Keep text,
images and custom data alive through drawing. Copy any bounds you need
for later input or inspection. The command storage is reused on the next
layout. The caller controls invalidation, pointer routing and state.

The default text path uses `drawdo_ui_text` with font ID zero and normal
spacing. Supply a `DrawdoUiClayLabel` to customize both measurement and
drawing. Clay wraps the lines. Image data points to a `DrawdoUiImage` and draws
as a rectangular sprite. For custom painting, pass a callback as the last
argument to `drawdo_ui_clay_draw`. It receives the current clipped canvas
and the command at its position in paint order.
