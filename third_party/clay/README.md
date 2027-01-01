# Clay

Nic Barker's [Clay v0.14](https://github.com/nicbarker/clay/tree/b25a31c1a152915cd7dd6796e6592273e5a10aac)
is vendored here for offline builds. The zlib/libpng license and attribution
are at the end of `clay.h`. The original header's SHA-256 is
`c97241cc423af3fa11267978adce9cbb46274a2ad0709a5d4b2b1092dc27599d`.

This copy uses ordinary enums for matching layout across native C and
Studio's C2MIR compiler. Platform SIMD headers are implementation-only so
the workspace SDK needs no system intrinsics. Use this same header for
both sides of the ABI. The implementation lives in Drawdo's `ui/clay.c`.

The Studio extension adds optional `interaction` and `disabled` fields to
a declaration. The `CLAY` macro records the declaration site. During final
layout, a per-context visitor receives interactive elements in paint order
with ancestor clipping applied. The machine pointer is opaque to Clay.
Layout-only clients can leave the visitor unset. `Clay_GetOpenElementId`
and `Clay_SetBackgroundColor` let a builder read the current identity and
update an existing background inside its element block. The upstream
pointer and scrolling APIs remain available for standalone use.
