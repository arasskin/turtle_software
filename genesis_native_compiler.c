// Native backend for trusted C. Each generation owns its own MIR allocations.
#include "genesis_internal.h"
#ifdef GENESIS_FILES
#include "genesis_files.h"
#endif
#ifdef GENESIS_SOKOL
#include "genesis_graphics.h"
#endif
#include "datafriend_spaces.h"
#include "c2mir.h"
#include "mir-gen.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct GenesisDefinition {
  MIR_item_t item;
  const char *name, *file;
  unsigned line, column, start_line, start_column;
  struct GenesisDefinition *prior;
  bool dirty;
} GenesisDefinition;

typedef struct {
  MIR_item_t item;
  const char *name;
  void *entry, *private_address;
} GenesisSymbol;

struct GenesisImage {
  MIR_context_t ctx;
  MIR_module_t module;
  GenesisSources *sources;
  GenesisDefinition *defs;
  size_t count, capacity;
  GenesisSymbol *symbols;
  size_t symbol_count;
  bool failed;
  unsigned generation;
  GenesisImage *previous;
};

#include "arrays.inc"

static _Thread_local GenesisImage *compiling;

const char *genesis_include(const char *name) {
  static const GenesisFile sdk[] = {
#include "sdk.inc"
  };
  for (size_t i = 0; i < sizeof sdk / sizeof *sdk; ++i)
    if (!strcmp(sdk[i].name, name)) return sdk[i].raw_source;
  return genesis_source(compiling->sources, name);
}

void genesis_definition(MIR_item_t item, const char *file, unsigned line, unsigned column,
                        unsigned start_line, unsigned start_column) {
  GenesisImage *p = compiling;
  if (p->failed || !genesis_source(p->sources, file)) return;
  if (p->count == p->capacity) {
    size_t capacity = p->capacity ? p->capacity * 2 : 16;
    void *defs = realloc(p->defs, capacity * sizeof(GenesisDefinition));
    if (!defs) {
      p->failed = true;
      return;
    }
    p->defs = defs;
    p->capacity = capacity;
  }
  GenesisDefinition *d = &p->defs[p->count++];
  *d = (GenesisDefinition){.item = item,
                    .name = item->u.func->name,
                    .file = strdup(file),
                    .line = line,
                    .column = column,
                    .start_line = start_line,
                    .start_column = start_column};
  if (!d->file) p->failed = true;
}

// Explicit imports also keep static linking independent of executable exports.
// This is an ABI list, not a sandbox for native code.
static void *genesis_resolve(const char *name) {
#define IMPORT(f)                                                                                  \
  if (!strcmp(name, #f)) return (void *)f
  IMPORT(genesis_open);
  IMPORT(genesis_frame);
  IMPORT(genesis_close);
  IMPORT(genesis_reload);
  IMPORT(genesis_restart);
  IMPORT(genesis_write_program);
  IMPORT(genesis_read_source);
#ifdef GENESIS_FILES
  IMPORT(genesis_files_import);
  IMPORT(genesis_files_export);
#endif
  IMPORT(genesis_request_frame);
  IMPORT(genesis_request_frame_at);
#ifdef GENESIS_SOKOL
  // The host alone initializes the device and commits frames.
  IMPORT(genesis_surface_create);
  IMPORT(genesis_surface_destroy);
  IMPORT(sg_query_backend);
  IMPORT(sg_query_limits);
  IMPORT(sg_query_features);
  IMPORT(sg_query_pixelformat);
  IMPORT(sg_begin_pass);
  IMPORT(sg_end_pass);
  IMPORT(sg_apply_pipeline);
  IMPORT(sg_apply_bindings);
  IMPORT(sg_apply_viewport);
  IMPORT(sg_apply_scissor_rect);
  IMPORT(sg_apply_uniforms);
  IMPORT(sg_draw);
  IMPORT(sg_dispatch);
  IMPORT(sg_update_buffer);
  IMPORT(sg_append_buffer);
  IMPORT(sg_update_image);
  IMPORT(sg_make_buffer);
  IMPORT(sg_destroy_buffer);
  IMPORT(sg_query_buffer_state);
  IMPORT(sg_make_image);
  IMPORT(sg_destroy_image);
  IMPORT(sg_query_image_state);
  IMPORT(sg_make_sampler);
  IMPORT(sg_destroy_sampler);
  IMPORT(sg_query_sampler_state);
  IMPORT(sg_make_shader);
  IMPORT(sg_destroy_shader);
  IMPORT(sg_query_shader_state);
  IMPORT(sg_make_pipeline);
  IMPORT(sg_destroy_pipeline);
  IMPORT(sg_query_pipeline_state);
  IMPORT(sg_make_view);
  IMPORT(sg_destroy_view);
  IMPORT(sg_query_view_state);
#endif
  IMPORT(datafriend_storage_open);
  IMPORT(datafriend_storage_close);
  IMPORT(datafriend_database_open);
  IMPORT(datafriend_database_find);
  IMPORT(datafriend_get);
  IMPORT(datafriend_get_fresh);
  IMPORT(datafriend_text_z);
  IMPORT(datafriend_ensure_attribute);
  IMPORT(datafriend_ensure_schema);
  IMPORT(datafriend_edit_create_entity);
  IMPORT(datafriend_set);
  IMPORT(datafriend_unset);
  IMPORT(datafriend_edit_apply);
  IMPORT(datafriend_edit_apply_async);
  IMPORT(datafriend_database_drain);
  IMPORT(datafriend_watch_entity);
  IMPORT(datafriend_watch_query);
  IMPORT(datafriend_watch_remove);
  IMPORT(datafriend_edit_free);
  IMPORT(datafriend_empty);
  IMPORT(datafriend_is_empty);
  IMPORT(datafriend_producer_set);
  IMPORT(datafriend_view_text_z);
  IMPORT(datafriend_int);
  IMPORT(datafriend_value_int);
  IMPORT(datafriend_string);
  IMPORT(datafriend_value_text_z);
  IMPORT(datafriend_bool);
  IMPORT(datafriend_value_bool);
  IMPORT(datafriend_real);
  IMPORT(datafriend_value_real);
  IMPORT(datafriend_entity);
  IMPORT(datafriend_value_entity);
  IMPORT(datafriend_free);
  IMPORT(datafriend_query_once);
  IMPORT(datafriend_relation_query_once);
  IMPORT(datafriend_view_size);
  IMPORT(datafriend_view_get);
  IMPORT(datafriend_view_release);
  IMPORT(datafriend_view_at);
  IMPORT(datafriend_text_without_nul);
  IMPORT(datafriend_value_count);
  IMPORT(datafriend_value_type);
  IMPORT(fabsf);
  IMPORT(floorf);
  IMPORT(ceilf);
  IMPORT(roundf);
  IMPORT(fminf);
  IMPORT(fmaxf);
  IMPORT(snprintf);
  IMPORT(strlen);
  IMPORT(strcmp);
  IMPORT(strncmp);
  IMPORT(memcmp);
  IMPORT(memcpy);
  IMPORT(memmove);
  IMPORT(memset);
#undef IMPORT
  return NULL;
}

static int genesis_read_byte(void *context) {
  const unsigned char **p = context;
  return **p ? *(*p)++ : EOF;
}

#define EACH_ITEM(p, it)                                                                           \
  for (MIR_item_t it = DLIST_HEAD(MIR_item_t, (p)->module->items); it;                             \
       it = DLIST_NEXT(MIR_item_t, it))

static bool genesis_parse(GenesisImage *p) {
  p->ctx = MIR_init();
  if (!p->ctx) return false;
  struct c2mir_macro_command guest = {1, "GENESIS_PROGRAM", "1"};
  struct c2mir_options options = {
      .message_file = stderr, .macro_commands = &guest, .macro_commands_num = 1};
  const unsigned char *cursor = (const unsigned char *)genesis_source(p->sources, "main.c");
  compiling = p;
  c2mir_init(p->ctx);
  bool ok = c2mir_compile(p->ctx, &options, genesis_read_byte, &cursor, "main.c", NULL);
  c2mir_finish(p->ctx);
  compiling = NULL;
  p->module = DLIST_HEAD(MIR_module_t, *MIR_get_module_list(p->ctx));
  if (!ok || p->failed || !p->module) return false;

  // MIR's default unresolved import handler terminates the process. Reject
  // missing bindings here, before the candidate can affect the running code.
  bool init = false, frame = false;
  EACH_ITEM(p, it) {
    if (it->item_type == MIR_import_item && !genesis_resolve(it->u.import_id)) {
      fprintf(stderr, "Genesis cannot resolve %s\n", it->u.import_id);
      return false;
    }
    if (it->item_type != MIR_func_item) continue;
    MIR_func_t fn = it->u.func;
    unsigned args = 1;
    if (!strcmp(fn->name, "init")) {
      init = true;
      args = 2;
    } else if (!strcmp(fn->name, "frame"))
      frame = true;
    else if (!strcmp(fn->name, "shutdown"))
      args = 0;
    else
      continue;
    if (fn->vararg_p || fn->nres || fn->nargs != args) return false;
    for (unsigned i = 0; i < args; ++i)
      if (!MIR_int_type_p(VARR_GET(MIR_var_t, fn->vars, i).type)) return false;
  }
  return init && frame;
}

#include "genesis_native_reload.h"

static void genesis_destroy(GenesisImage *p) {
  if (p->ctx) MIR_finish(p->ctx);
  for (size_t i = 0; i < p->count; ++i)
    free((void *)p->defs[i].file);
  free(p->defs);
  free(p->symbols);
  genesis_free_sources(p->sources);
  free(p);
}

void genesis_unload(GenesisProgram *program) {
  GenesisImage *p = program->image;
  while (p) {
    GenesisImage *previous = p->previous;
    genesis_destroy(p);
    p = previous;
  }
  *program = (GenesisProgram){0};
}

GenesisReload genesis_compile(GenesisProgram *program, GenesisSources *sources) {
  GenesisImage *old = program->image;
  if (old && genesis_identical(old->sources, sources)) {
    genesis_free_sources(sources);
    return GENESIS_UNCHANGED;
  }
  GenesisImage *p = calloc(1, sizeof *p);
  if (!p) {
    genesis_free_sources(sources);
    return GENESIS_COMPILE_ERROR;
  }
  p->sources = sources;
  if (!genesis_parse(p)) {
    genesis_destroy(p);
    return GENESIS_COMPILE_ERROR;
  }
  if (old && (old->generation >= 32 || !genesis_compatible(old, p))) {
    genesis_destroy(p);
    return GENESIS_RESTART_REQUIRED;
  }
  if (!genesis_link_image(p, old)) {
    genesis_destroy(p);
    return old ? GENESIS_RESTART_REQUIRED : GENESIS_COMPILE_ERROR;
  }
  p->previous = old;
  p->generation = old ? old->generation + 1 : 0;
  program->image = p;
  for (size_t i = 0; i < p->symbol_count; ++i) {
    GenesisSymbol *s = &p->symbols[i];
    if (s->item->item_type != MIR_func_item) continue;
    if (!strcmp(s->name, "init")) program->init = s->entry;
    if (!strcmp(s->name, "frame")) program->frame = s->entry;
    if (!strcmp(s->name, "shutdown")) program->shutdown = s->entry;
  }
  return GENESIS_RELOADED;
}
