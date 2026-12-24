/* The lifetime of loaded data and temporary literals can differ from the IR.
   Track their actual addresses and verify that MIR_finish pairs each free. */
#include "../mir.h"
#include <stdlib.h>

static void *blocks[16];

static void *track (size_t size, void *arg) {
  (void) arg;
  for (size_t i = 0; i < 16; ++i)
    if (blocks[i] == NULL) return blocks[i] = malloc (size);
  abort ();
}

static void **find_block (void *p) {
  for (size_t i = 0; i < 16; ++i)
    if (p != NULL && blocks[i] == p) return &blocks[i];
  abort ();
}

static void release (void *p, void *arg) {
  (void) arg;
  *find_block (p) = NULL;
  free (p);
}

int main (void) {
  struct MIR_alloc data = {.malloc = track, .free = release};
  MIR_context_t ctx = MIR_init3 (NULL, NULL, &data);
  MIR_module_t module = MIR_new_module (ctx, "lifetime");
  char name[50];
  _MIR_get_temp_item_name (ctx, module, name, sizeof (name));
  MIR_item_t literal = MIR_new_string_data (ctx, name, (MIR_str_t){4, "abc"});
  MIR_item_t global = MIR_new_bss (ctx, "counter", sizeof (int));
  MIR_item_t ref = MIR_new_ref_data (ctx, "ptr", global, 0);
  MIR_finish_module (ctx);
  MIR_load_module (ctx, module);
  find_block (literal->u.data);
  find_block (literal->addr);
  find_block (global->addr);
  find_block (ref->addr);
  MIR_finish (ctx);
  for (size_t i = 0; i < 16; ++i)
    if (blocks[i] != NULL) abort ();
  return 0;
}
