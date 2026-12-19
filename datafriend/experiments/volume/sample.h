#pragma once
#import <Foundation/Foundation.h>
#include "datafriend/db.h"
#include <assert.h>
#include <unistd.h>
#ifdef NDEBUG
#error "Run these probes with assertions enabled"
#endif
enum {
  TITLE = DF_LOCAL | 1,
  SOURCE = DF_LOCAL | 2,
  POINTER_X = DF_TRANSIENT | 3,
  PRIVATE = DF_LOCAL | 4,
  SAMPLE_GRANT = DF_TRANSIENT | 5
};
static void set(df_store *s, unsigned entity, unsigned attr, df_value value) {
  df_edit e = {0};
  assert(df_edit_set(&e, entity, attr, value) && df_edit_apply(s, &e) == DF_OK);
  df_edit_free(&e);
}
static df_store *sampleStore(char *dir) {
  assert(mkdtemp(dir));
  df_buffer err = {0};
  df_store *s = df_store_open_scoped(&(df_options){.directory = dir, .namespace_name = "example"}, &err);
  assert(s);
  set(s, 42, SOURCE, df_string_z("int x = 1;\n"));
  set(s, 42, TITLE, df_string_z("Layout\n"));
  set(s, 42, PRIVATE, df_string_z("hidden"));
  set(s, 0, POINTER_X, df_int(100));
  return s;
}
static void closeSample(df_store *s, const char *dir) {
  df_buffer err = {0};
  assert(df_store_close(s, &err) == DF_OK);
  assert([NSFileManager.defaultManager removeItemAtPath:@(dir) error:nil]);
}
