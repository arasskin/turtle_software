# Canvas

Canvas records an ordered CPU display list in caller-owned memory. Link
`canvas::canvas` to record and inspect frames or `canvas::renderer` to draw
them into an existing Sokol pass. The host supplies the sokol_gfx implementation.

## Growable storage

Keep one storage object per independent recording. A new recording reuses
the previous allocations. Finish reading each frame before recording again.

```c
CanvasStorage storage = canvas_storage_create();
CanvasFrame frame;
Canvas root = canvas_begin_growing(&frame, &storage);
canvas_fill(root, (CanvasRect){0,0,100,100}, 0x313131);
if (!frame.failed) {
    // Consume the display list here.
}
canvas_storage_free(&storage);
```

The default allocator uses `realloc`. A host can instead initialize a zeroed
`CanvasStorage` with its own `resize` callback and optional `user` pointer.
The callback receives the old and new byte counts. A zero new size releases
the block. On failure return null and leave the old allocation intact.
An exhausted frame sets `failed` and `exhausted`. Its storage is reusable.

Layer and coordinate handles use indices and survive growth. A pointer
returned by `canvas_record` or `canvas_style` is borrowed until the next
append. The optional `CanvasOutput` index lists remain caller-sized.

## Fixed storage, commands and markers

```c
#include "canvas.h"
#include <assert.h>

int main(void) {
    CanvasFrame frame;
    CanvasCommand commands[2];
    CanvasMarker markers[2];
    CanvasLayer layers[2];
    CanvasRange ranges[2];
    Canvas root = canvas_begin(&frame, (CanvasBuffers){
        .commands=commands, .command_capacity=2,
        .markers=markers, .marker_capacity=2,
        .layers=layers, .layer_capacity=2,
        .ranges=ranges, .range_capacity=2
    });
    Canvas popup = canvas_overlay(root);
    canvas_fill(popup, (CanvasRect){20,20,80,40}, 0xff9900);
    canvas_marker(popup, 42);
    canvas_fill(root, (CanvasRect){0,0,200,100}, 0x313131);
    canvas_marker(root, 7);

    unsigned paint[2], order[2];
    CanvasOutput out = {.paint=paint, .paint_capacity=2,
                        .markers=order, .marker_capacity=2};
    if (!canvas_end(&frame, &out)) return 1;
    assert(commands[paint[0]].value == 0x313131);
    assert(markers[order[1]].value == 42);
    return 0;
}
```

- Commands and optional markers stay in execution order. `canvas_end` returns
  separate back-to-front permutations. A marker's `command_index` counts
  commands recorded at insertion. Repeated and trailing boundaries are valid.
- For direct traversal use `canvas_cursor` and `canvas_next`. Within each
  half-open span visit markers at a boundary before its command. Include
  markers at `end_command` even when the span contains no drawings.
- Start with a root layer. Repeated `canvas_overlay` calls on the same layer
  select the same higher layer. `canvas_group` inserts a private layer stack
  behind later siblings. Each uninterrupted run on one layer uses one range.
  A group needs an anchor range even if its parent has drawn nothing.
- The origin is at the top left. `canvas_translate`, `canvas_scale` (positive
  uniform scale) and `canvas_clip` each use one slot in the `CanvasSpace`
  array. Existing clips stay fixed in destination coordinates. Commands keep
  the full transformed bounds for corners, shadows and texture sampling.
- Exhausted storage flags the frame as failed. Check `canvas_end` before
  consuming output. It clears both counts on failure. Keep arrays alive
  until readers finish and reuse them with `canvas_begin`.

## GPU rendering

Pass the canvas and a local rectangle as the first two arguments.

| Function | Remaining arguments |
| --- | --- |
| `canvas_fill` | Opaque RGB as `0xRRGGBB` |
| `canvas_quad` | `CanvasQuad` with fill, border, four radii and four border widths |
| `canvas_shadow` | `CanvasShadow` with color, Gaussian sigma and radii |
| `canvas_mask` | Alpha tile and tint |
| `canvas_image` | Color tile |
| `canvas_texture` | Borrowed Sokol view ID such as `surface->texture.id` |

Style colors and tint use straight `0xRRGGBBAA`. Supply one `CanvasStyle`
slot in `CanvasBuffers.styles` per quad, shadow or mask and set
`style_capacity`. Radii, border widths and sigma scale with the canvas.
Shadows use a six-slice approximation and extend three sigma beyond the caster.

Create a renderer after `sg_setup` and reuse it until shutdown. Defaults
match a single-sample RGBA8 Genesis surface with no depth attachment.
Configure `color_format`, `depth_format` and `samples` for other targets.
For example, to draw a recorded frame into a Genesis surface:

```c
if (canvas_renderer_prepare(renderer, &frame, width, height)) {
    sg_begin_pass(&(sg_pass){.attachments.colors[0]=surface->color});
    canvas_renderer_draw(renderer);
    genesis_surface_end_pass(surface);
}
```

Preparation takes logical dimensions and visits ordered spans directly.
It packs one instance per visible command and batches adjacent instances
by texture view. Check preparation before drawing. A prepared draw lasts
until the next prepare attempt or `sg_commit`. The host controls viewport,
scissor and commit and restores its own pipeline and bindings after Canvas.
The optional `capacity` sets the initial instance count. CPU packing arrays
grow for one scene. The stream grows for the sum of instances submitted
between commits. Earlier streams stay alive through the commit that uses
them. The atlas and tile cache keep their separate configured limits.
Release the renderer with `canvas_renderer_destroy` before `sg_shutdown`.

### Resource lifetimes

- Look up glyphs via `canvas_renderer_find` and insert misses with
  `canvas_renderer_cache`. A nonzero 64-bit key names one immutable raster.
  Include font, glyph, pixel size and rasterization variant in the key.
  Tile IDs live with the renderer. Zero indicates a failed insertion.
- Alpha masks use one byte per pixel. Images use four straight RGBA bytes
  per pixel. Rows are tightly packed, top first. Insertion copies the
  pixels and pads tile edges. A fixed-size atlas has no eviction. New
  entries cause one full upload on the next nonempty preparation. Cache
  new tiles before preparing the first pass of a frame.
- For live images supply a filterable premultiplied 2D texture view. Finish
  its source pass before sampling. Keep the image and view alive through
  submission. The creator retains ownership of these borrowed resources.

## Tests and examples

Build from the Turtle root. Set `-DCANVAS_RENDERER=OFF` for CPU only.

```sh
cmake -S canvas -B build/canvas
cmake --build build/canvas
ctest --test-dir build/canvas --output-on-failure
```

On macOS `build/canvas/canvas_metal preview.png` writes a real offscreen
render with a chart on its own Genesis surface. The example uses the
[Text library](../text/README.md) to shape labels. With `--text lines.png`
it renders caret, selection, fallback and color glyph examples at 2×.
After 20 warmups it times 200 frames reusing the recorded list and chart,
excluding presentation. Regenerate the shader header from the repository
root with the same sokol-shdc build as Drawdo.

```sh
sokol-shdc -i canvas/shaders.glsl -o canvas_shaders.h -l metal_macos:metal_ios:metal_sim:glsl300es:glsl410:hlsl5:wgsl
```

## Redrawing a moving tooltip

`build/canvas/canvas_metal --redraw` compares rebuilding the panel, copying
its recorded commands and sampling a saved texture. Each case runs with
full redraws and with manual scissoring to the old and new tooltip bounds
including the shadow. The opaque background restores the covered pixels.
The first frame draws the entire target. The test uses preserved Genesis
surfaces at 896 × 576 and 1792 × 1152. Use `--redraw-check` for a quick
unpaced run with pixel comparisons.

Both paced benchmarks rotate mode order across three trials at 60 Hz with
60 samples after 12 warmups. CPU time includes building and submitting the
frame. GPU time comes from Metal command buffer timestamps. The tests
exclude presentation, initial cache construction and host composition.
They do not measure battery consumption.

## Automatic redraw experiment

Run `build/canvas/canvas_metal --damage` for the paced comparison or
`--damage-check` for the quick version. Both run the readback tests. The
prototype lives in [damage.inc](damage.inc) and [damage_test.inc](damage_test.inc).
The regular rendering API still prepares and submits the entire frame.

The test keeps the last successful set of packed GPU instances for each
preserved surface. Each instance already contains paint order implicitly by
its position, destination geometry, clipped coverage including shadow extent,
color, radii, border widths and texture coordinates. Markers and input state
are independent. The renderer rotates CPU buffers after a successful draw.

1. Pack the new frame, resolving style indices and transforms. On first use,
   lost pixels, a target change or a size change, draw the entire target.
2. For equal lengths, compare corresponding instances, skipping identical
   blocks of 32 when all textures belong to the renderer. For insertions or
   removals, strip matching prefixes and suffixes. Accumulate both old and
   new bounds of changed items into one rectangle.
3. Round out to physical pixels with one extra pixel for rasterization.
   A zero-area result skips the upload and pass. Otherwise load the previous
   color attachment, scissor, replace just that area with transparent black
   and replay the list. A full redraw uses a normal clear.
4. Accept the proposed snapshot only after submission succeeds. A failed
   or discarded plan leaves the old one intact. Serialize plan, draw and
   acceptance on the renderer thread before reusing its staging buffer.

Atlas tiles are immutable. External textures need a nonzero content version
from their producer to skip unchanged draws. Without one, repaint the
texture's bounds every time. For a Genesis surface, the host looks up the sampled
view and returns
`surface->content_version`. End each writing pass with
`genesis_surface_end_pass(surface)`, or report a write from another backend
with `genesis_surface_mark_written(surface)`. A skipped pass keeps its version.
The experiment checks the destination version too, so another producer
writing the backing surface forces a full redraw.

This approach assumes a preserved, single-sample color surface.
Reset history after any unreported write or loss of backing pixels. A single
bounding rectangle can grow large for distant
changes, and the renderer still submits the entire list on a partial draw.
No event scheduling, presentation or input routing is changed.

The comparison reruns the full application drawing code in all three
modes. `manual` knows the tooltip bounds and opaque background. `auto`
calculates coverage from the commands and handles transparent backgrounds.
The separate 4,096-cell test times CPU packing with and without comparison
over 300 unpaced samples, changing one cell. It excludes GPU submission.
