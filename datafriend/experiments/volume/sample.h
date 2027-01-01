#pragma once
#import <Foundation/Foundation.h>
#include "datafriend_db.h"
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
static void set(DatafriendDatabase *s, unsigned entity, unsigned attr, DatafriendValue value) {
  DatafriendEdit e = {0};
  assert(datafriend_set(&e, entity, attr, value) && datafriend_edit_apply(s, &e) == DF_OK);
  datafriend_edit_free(&e);
}
static DatafriendDatabase *sampleNamespace(char *dir) {
  assert(mkdtemp(dir));
  DatafriendBuffer err = {0};
  DatafriendDatabase *s = datafriend_database_open_wire(&(DatafriendOptions){.directory = dir, .database_name = "example"}, &err);
  assert(s);
  set(s, 42, SOURCE, datafriend_string_z("int x = 1;\n"));
  set(s, 42, TITLE, datafriend_string_z("Layout\n"));
  set(s, 42, PRIVATE, datafriend_string_z("hidden"));
  set(s, 0, POINTER_X, datafriend_int(100));
  return s;
}
static void closeSample(DatafriendDatabase *s, const char *dir) {
  DatafriendBuffer err = {0};
  assert(datafriend_database_close(s, &err) == DF_OK);
  assert([NSFileManager.defaultManager removeItemAtPath:@(dir) error:nil]);
}
