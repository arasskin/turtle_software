// Private libc and explicit host ABI for one compiled workspace. This target
// links no compiler objects. Its host header defines guest_import(name).
#include <emscripten.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include GUEST_IMPORTS
EM_JS_DEPS(guest_deps,"$wasmTable");
EM_JS(void, publish_handles, (void), {
  Module.guestMemory=wasmMemory;
  Module.guestTable=wasmTable;
});
EMSCRIPTEN_KEEPALIVE uintptr_t reserve_image(size_t end) {
  publish_handles();
  return (uintptr_t)malloc(end);
}
EMSCRIPTEN_KEEPALIVE uintptr_t import_index(const char *name) {
  return (uintptr_t)guest_import(name);
}
