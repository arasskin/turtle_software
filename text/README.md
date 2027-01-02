# Text

The C API in [text.h](../text.h) shapes a single UTF-8 line without a
graphics dependency. Core Text is the default on Apple platforms. The
portable backend runs the same shaping and rasterization code natively
and in WebAssembly. Both use the optional Canvas adapter to draw lines.

## Choosing fonts

Pass application assets to either backend. No path, installed font,
DOM or GPU context is required. The first face is the default.

```c
TextFontData fonts[] = {
    {regular_bytes, regular_length},
    {arabic_bytes, arabic_length}
};
TextSystem *text = text_create_with_fonts(fonts, 2);
```

The call copies the bytes once per system. You can free the input buffers
immediately. Use scalable TrueType or OpenType fonts with a Unicode charmap
and distinct PostScript names. A requested name absent from this collection
selects the default. On Apple, `text_create()` also supports using the system
font collection alone. It returns NULL on the portable backend, which needs
at least one supplied face. Check creation before starting the frame loop.

```c
// During a frame
const TextLine *line = text_shape(text, (TextStyle){
    .string = "int main(void)",
    .font = NULL,
    .size = 14
});
if (line) {
    float width = line->width;
    TextHit hit = text_hit_at(line, mouse_x - left);
    text_draw(canvas, line, (TextPaint){
        .renderer = renderer, .x = left, .baseline = top + line->ascent,
        .scale = device_scale, .color = 0x22233dff
    });
}
text_end_frame(text);

// At shutdown
text_destroy(text);
```

Handle a failed creation, shape or draw before publishing a frame. A
zero string length uses
`strlen`. Pass a nonzero byte length for slices. Invalid UTF-8, newlines
and nonpositive sizes are rejected. Use one recording thread per system.

## Lifetime

- The returned pointer borrows an immutable line until `text_end_frame`
  or `text_destroy`. The cache copies the source and font name and stores
  the actual fallback faces. Positions, colors and target scale are absent
  from the shaping key.
- Current and previous frame entries share one hash table. A lookup marks
  an entry used. Ending a frame evicts entries unused during that frame.
  Cache growth never moves the lines.
- `const TextLine *saved = text_retain(line);` takes a separate reference.
  Call `text_release(saved)` when the snapshot or editor no longer needs it.
  A retained line keeps the font collection alive after system shutdown.
  Do not release a borrowed reference
  or pass a by-value copy of a line into these functions.
- Lines contain no atlas IDs. The Canvas adapter only needs them during
  recording. The renderer owns the resulting tiles. Use the same renderer
  when preparing the commands. Reserve the upper half of Canvas's 64-bit
  tile key space for the text adapter.

## Geometry

The baseline is local to the line, with positive y downward. Width is the
typographic advance. Glyphs in each run appear in visual order. Each source
index is a UTF-8 byte offset. Indices can repeat or decrease. Use the
caret stops for editing, including positions within a ligature.

- `text_hit_at(line, x)` returns a byte offset and the snapped visual x.
  Keep both when a boundary has two visual positions. `text_index_at`
  is the shorthand when only the byte offset matters.
- `text_position_at(line, index)` uses the leading edge of the containing
  caret cell, or the final logical trailing edge at end of line.
- `text_selection(line, start, end, spans, capacity)` returns the number
  of visual spans overlapping the half-open byte range in either direction.
  A contiguous selection in mixed-direction text can yield multiple spans.
  Pass NULL for a count. Draw highlights relative to the same line origin.

## Portable backend

The portable build uses utf8proc for UTF-8 validation and grapheme boundaries,
SheenBidi for visual run order, HarfBuzz for shaping and FreeType for alpha
masks. It tries the requested font first, then the supplied list in order
for each grapheme. Missing coverage yields the font's missing glyph. It
does not synthesize color emoji. Core Text can also fall back to installed
fonts and draw color glyphs. Font metrics and glyph choices can differ.

Portable ligature carets divide the advance evenly across the contained
graphemes. This approximates font-specific caret positions. The supported
logical size range is 1/64 through 65535 points. Use fonts suitable for
your languages and include their licenses when redistributing assets.

The first configure fetches pinned, hash-checked sources listed in
[portable.cmake](portable.cmake). The application interface remains C99.
Building HarfBuzz requires a C++17 compiler. Set CMake's
`FETCHCONTENT_SOURCE_DIR_TEXT_FREETYPE`, `_TEXT_HARFBUZZ`, `_TEXT_BIDI`
and `_TEXT_UTF8` overrides to local sources for offline builds. The tests
also download DejaVu Sans and Serif into the build directory. Disable
`TEXT_TESTS` to build the library without fixtures.

```sh
cmake -S text -B build/portable -DTEXT_PORTABLE=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/portable
ctest --test-dir build/portable --output-on-failure
```

## Browser test

With Emscripten active, build from the Turtle root. The CTest run uses
Node. Serve the resulting directory over local HTTP for the WebGL2 test.

```sh
emcmake cmake -S text -B build/web -DTEXT_CANVAS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/web
ctest --test-dir build/web --output-on-failure
python3 -m http.server 8080 --bind 127.0.0.1 --directory build/web
```

Open `http://127.0.0.1:8080/`. The page draws three rows from retained lines
after destroying their system. It checks pixels in every row and verifies
that the second draw needs no atlas upload. Success sets
`document.body.dataset.result` to `passed`. The test embeds fonts for
convenience. Production hosts can pass bytes from their own asset loaders.

## Build and verify on macOS

From the Turtle repository root:

```sh
cmake -S text -B build/text -DCMAKE_BUILD_TYPE=Release
cmake --build build/text
ctest --test-dir build/text --output-on-failure

cmake -S canvas -B build/canvas -DCMAKE_BUILD_TYPE=Release
cmake --build build/canvas
ctest --test-dir build/canvas --output-on-failure
build/canvas/canvas_metal --text shaped-lines.png
```

Pass `-DTEXT_TEST_BUNDLED=ON` to the text build to exercise supplied fonts
with Core Text. Pass `-DTEXT_PORTABLE=ON` to the canvas build to test the
portable backend with Metal.

Link `text::text` for shaping. Enable `TEXT_CANVAS` or add the Canvas
renderer target first for `text::canvas`. The Metal test retains lines,
destroys their system, and checks the rendered rows and atlas reuse.

The adapter snaps baselines to pixels and uses four horizontal raster
phases. Monochrome glyphs use the paint color. Color glyphs keep their
intrinsic RGBA values. Rasterization is bounded by the renderer's atlas
and a 4096-pixel per-axis glyph limit. The first version has one requested
font and size per line. Paragraph wrapping, rich styling and IME handling
belong outside this prototype.
