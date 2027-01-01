#include "datafriend_borrow.h"
#include <node_api.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "fixture line %d: %s\n", __LINE__, #x);                                      \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
#define OK(x) CHECK((x) == napi_ok)
static DatafriendDatabase *ns;
static DatafriendWatch *watch;
enum {
  TITLE = DF_LOCAL | 1,
  SOURCE = DF_LOCAL | 2,
  POINTER_X = DF_TRANSIENT | 3,
  PRIVATE = DF_LOCAL | 4
};
static napi_value facts(napi_env env, napi_callback_info info) {
  napi_value args[1], result, val;
  size_t n = 1;
  OK(napi_get_cb_info(env, info, &n, args, NULL, NULL));
  if (n) {
    napi_valuetype t;
    OK(napi_typeof(env, args[0], &t));
    DatafriendEdit edit = {0};
    if (t == napi_number) {
      int32_t x;
      OK(napi_get_value_int32(env, args[0], &x));
      CHECK(datafriend_set(&edit, 0, POINTER_X, datafriend_int(x)));
    } else {
      char s[60001];
      size_t len;
      OK(napi_get_value_string_utf8(env, args[0], NULL, 0, &len));
      CHECK(len < sizeof(s));
      OK(napi_get_value_string_utf8(env, args[0], s, sizeof(s), &len));
      CHECK(datafriend_set(&edit, 42, SOURCE, datafriend_string(s, len)));
    }
    CHECK(datafriend_edit_apply(ns, &edit) == DF_OK);
    datafriend_edit_free(&edit);
  }
  OK(napi_create_object(env, &result));
  DatafriendView *v = watch->result;
  for (size_t i = 0; i < datafriend_view_size(v); i++) {
    uint64_t k;
    CHECK(datafriend_view_at(v, i, &k));
    unsigned e = k >> 32, a = (unsigned)k;
    const char *attr = e == 42 && a == TITLE      ? "title"
                       : e == 42 && a == SOURCE   ? "source"
                       : e == 0 && a == POINTER_X ? "pointer_x"
                                                  : NULL;
    if (!attr)
      continue;
    char path[64], buf[40];
    DatafriendValue raw; DatafriendSlice value;
    snprintf(path, sizeof path, "/%u/%s", e, attr);
    CHECK(datafriend_view_get(v, e, a, &raw) == DF_OK);
    if (a == POINTER_X) {
      int64_t x;
      CHECK(datafriend_value_int(raw, &x) == DF_OK);
      int len = snprintf(buf, sizeof buf, "%lld\n", (long long)x);
      OK(napi_create_string_utf8(env, buf, len, &val));
    } else {
      CHECK(datafriend_value_text(raw, &value) == DF_OK);
      OK(napi_create_string_utf8(env, (const char *)value.data, value.size, &val));
    }
    OK(napi_set_named_property(env, result, path, val));
  }
  return result;
}
static void cleanup(void *unused) {
  (void)unused;
  datafriend_watch_remove(ns, &watch);
  DatafriendBuffer err = {0};
  CHECK(datafriend_database_close(ns, &err) == DF_OK);
}
NAPI_MODULE_INIT() {
  (void)exports;
  DatafriendBuffer err = {0};
  CHECK(getenv("FIXTURE_DIR"));
  ns = datafriend_database_open_wire(
      &(DatafriendOptions){.directory = getenv("FIXTURE_DIR"), .database_name = "example"}, &err);
  if (!ns)
    fprintf(stderr, "%.*s\n", (int)err.size, err.data);
  CHECK(ns);
  DatafriendEdit e = {0};
  CHECK(datafriend_set(&e, 0, POINTER_X, datafriend_int(100)));
  CHECK(datafriend_set(&e, 42, TITLE, datafriend_string_z("Layout\n")));
  CHECK(datafriend_set(&e, 42, SOURCE, datafriend_string_z("int x = 1;\n")));
  CHECK(datafriend_set(&e, 42, PRIVATE, datafriend_string_z("hidden")));
  CHECK(datafriend_edit_apply(ns, &e) == DF_OK);
  datafriend_edit_free(&e);
  watch = datafriend_watch_query(ns, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0});
  CHECK(watch && datafriend_view_size(watch->result) == 4);
  OK(napi_add_env_cleanup_hook(env, cleanup, NULL));
  napi_value f;
  OK(napi_create_function(env, "facts", NAPI_AUTO_LENGTH, facts, NULL, &f));
  return f;
}
