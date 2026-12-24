// Include once in the browser compiler's host translation unit.
#include <emscripten.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "c2mir.h"
static MIR_context_t ctx;
static MIR_item_t probe;
#include "../mir-gen-wasm.c"
static void reserved_slot(MIR_context_t c,MIR_item_t item) {}
EMSCRIPTEN_KEEPALIVE void close_program(void) {
  if (ctx) MIR_finish(ctx);
  free(arena);
  arena=NULL;
  ctx=NULL;
  probe=NULL;
}
EMSCRIPTEN_KEEPALIVE int emit_program(void) {
  return probe && generate_wasm(probe->module);
}
EM_JS(void, take_snapshot, (void), {
  Module.image=Module.layout.sections.map(([start,n])=>{
    if (start<0 || n<0 || start+n>HEAPU8.length) throw Error("Invalid MIR data range");
    return [start,HEAPU8.slice(start,start+n)];
  });
});
EMSCRIPTEN_KEEPALIVE void snapshot(void) { take_snapshot(); }
