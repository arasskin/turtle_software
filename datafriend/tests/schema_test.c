#include "test_support.h"
#include "datafriend_spaces.h"

enum { Model = 1000, Count = 1000, Tags, Layout, X };
static const DatafriendAttribute schema[] = {
    {.id = Count, .type = df_integer_value},
    {.id = Tags, .type = df_reference, .cardinality = df_many},
    {.id = X, .type = df_integer_value, .lifetime = df_instance},
};
static int64_t number(DatafriendDatabase *s, uint32_t e, uint32_t a) {
  DatafriendValue v;
  int64_t n;
  REQUIRE(datafriend_get(s, e, a, &v) == DF_OK && datafriend_value_int(v, &n) == DF_OK, "integer");
  return n;
}
static void missing(DatafriendDatabase *s, uint32_t e, uint32_t a) {
  DatafriendValue v;
  REQUIRE(datafriend_get(s, e, a, &v) == DF_ABSENT, "unexpected fact");
}
static DatafriendDatabase *open_schema(const char *path) {
  DatafriendBuffer error = {0};
  DatafriendDatabase *s = datafriend_database_open_scoped(&(DatafriendOptions){path, "schema", DF_BUFFERED, 1 << 26}, &error);
  REQUIRE(s, "open scoped namespace");
  return s;
}
int main(void) {
  char *path = directory();
  DatafriendDatabase *s = open_schema(path);
  DatafriendEdit e = {0}, stale = {0};
  REQUIRE(datafriend_set(&e, Model, Count, datafriend_int(99)) && datafriend_edit_apply(s, &e) == DF_ERROR,
          "schema required before first write");
  REQUIRE(datafriend_ensure_schema(&e, s, schema, COUNT(schema)) &&
          datafriend_set(&e, Model, Count, datafriend_string_z("bad")) && datafriend_edit_apply(s, &e) == DF_ERROR,
          "failed initialization");
  missing(s, 0, DF_SCHEMA_VERSION);
  REQUIRE(!datafriend_attribute_entity(s, Count), "failed initialization leaked ID");
  REQUIRE(datafriend_ensure_attribute(&stale, s, schema[0]), "concurrent ensure");
  REQUIRE(datafriend_set(&e, Model, Count, datafriend_int(42)), "before declaration");
  DatafriendProducer p = datafriend_producer_begin(s, &e, Layout);
  REQUIRE(datafriend_producer_set(p, Model, X, datafriend_int(8)) && datafriend_producer_apply(p), "instance output");
  REQUIRE(datafriend_ensure_schema(&e, s, schema, COUNT(schema)), "ensure");
  uint32_t row = datafriend_ensure_attribute(&e, s, schema[0]);
  REQUIRE(row >= 65536 && datafriend_edit_apply(s, &e) == DF_OK, datafriend_database_error(s));
  REQUIRE(datafriend_edit_apply(s, &stale) == DF_ERROR, "stale allocation");
  datafriend_edit_free(&stale);
  REQUIRE(datafriend_attribute_entity(s, Count) == row && number(s, row, DF_ATTRIBUTE_ID) == Count, "id");
  REQUIRE(number(s, Model, Count) == 42 && number(s, Model, X) == 8, "same edit");
  REQUIRE(number(s, Layout, DF_INSTANCE_OUTPUTS) == (int64_t)pair_key(Model, X), "partition");
  missing(s, Model, DF_ATTRIBUTE_TYPE);
  REQUIRE(datafriend_set(&e, Model, Count, datafriend_int(90)) && datafriend_set(&e, Model, 88, datafriend_int(1)) &&
          datafriend_edit_apply(s, &e) == DF_ERROR && number(s, Model, Count) == 42, "unknown, atomic");
  REQUIRE(datafriend_set(&e, Model, DF_LOCAL | 8, datafriend_int(0)) && datafriend_edit_apply(s, &e) == DF_ERROR, "no bit fallback");
  REQUIRE(datafriend_set(&e, Model, Count, datafriend_bool(true)) && datafriend_edit_apply(s, &e) == DF_ERROR, "wrong type");
  DatafriendOwnedValue two = datafriend_add(datafriend_int(2), datafriend_int(3));
  REQUIRE(datafriend_set(&e, Model, Count, datafriend_borrow(&two)) && datafriend_edit_apply(s, &e) == DF_ERROR, "one");
  datafriend_value_release(&two);
  two = datafriend_add(datafriend_entity(2), datafriend_entity(3));
  REQUIRE(datafriend_set(&e, Model, Tags, datafriend_borrow(&two)) && datafriend_edit_apply(s, &e) == DF_OK, "many");
  datafriend_value_release(&two);
  REQUIRE(datafriend_set(&e, row, DF_ATTRIBUTE_ID, datafriend_int(9)) && datafriend_edit_apply(s, &e) == DF_ERROR, "immutable id");
  REQUIRE(datafriend_set(&e, row, DF_ATTRIBUTE_LIFETIME, datafriend_entity(df_session)) &&
          datafriend_edit_apply(s, &e) == DF_ERROR, "policy values must be integers");
  REQUIRE(datafriend_edit_delete(&e, row) && datafriend_edit_apply(s, &e) == DF_ERROR, "metadata protected");
  REQUIRE(datafriend_set(&e, row, DF_ATTRIBUTE_DISTRIBUTION, datafriend_int(df_published)) &&
          datafriend_edit_apply(s, &e) == DF_OK, "move existing column");
  REQUIRE(datafriend_ensure_schema(&e, s, schema, COUNT(schema)) && !e.count, "idempotent");
  DatafriendAttribute conflict = schema[0];
  conflict.cardinality = df_many;
  REQUIRE(!datafriend_ensure_attribute(&e, s, conflict) && datafriend_edit_apply(s, &e) == DF_ERROR, "shape mismatch");
  conflict = schema[0];
  conflict.type = df_text_value;
  REQUIRE(!datafriend_ensure_attribute(&e, s, conflict) && datafriend_edit_apply(s, &e) == DF_ERROR, "type mismatch");
  conflict.id = 88;
  uint32_t added = datafriend_ensure_attribute(&e, s, conflict);
  REQUIRE(added && datafriend_set(&e, added, DF_ATTRIBUTE_ID, datafriend_int(Count)) &&
          datafriend_edit_apply(s, &e) == DF_ERROR && !datafriend_attribute_entity(s, 88), "duplicate id");
  REQUIRE(datafriend_ensure_attribute(&e, s, conflict) == added && datafriend_set(&e, Model, 88, datafriend_int(9)) &&
          datafriend_edit_apply(s, &e) == DF_ERROR && !datafriend_attribute_entity(s, 88), "rollback new schema");
  close_namespace(s);
  s = open_schema(path);
  REQUIRE(datafriend_attribute_entity(s, Count) == row && number(s, Model, Count) == 42, "reopen");
  REQUIRE(number(s, row, DF_ATTRIBUTE_DISTRIBUTION) == df_published &&
          datafriend_ensure_schema(&e, s, schema, 1) && !e.count, "respect policy overrides");
  REQUIRE(datafriend_attribute_entity(s, Tags), "omission retains schema");
  missing(s, Model, X);
  REQUIRE(datafriend_edit_delete(&e, Model) && datafriend_edit_apply(s, &e) == DF_OK &&
          datafriend_attribute_entity(s, Count) == row, "delete model independently");
  close_namespace(s);

  s = open_options(path, DF_BUFFERED, 1 << 26, "schema", true);
  REQUIRE(datafriend_set(&e, Model, 88, datafriend_int(1)) && datafriend_edit_apply(s, &e) == DF_ERROR,
          "wire open cannot downgrade");
  close_namespace(s);
  s = open_schema(path);
  REQUIRE(datafriend_set(&e, Count, DF_ATTRIBUTE_LIFETIME, datafriend_int(df_session)) &&
          datafriend_edit_apply(s, &e) == DF_ERROR, "an attribute ID is not a descriptor");
  REQUIRE(datafriend_attribute_entity(s, Count) == row &&
          number(s, row, DF_ATTRIBUTE_LIFETIME) == df_persistent, "policy unchanged");
  close_namespace(s);
  DatafriendBuffer error = {0};
  DatafriendStorage *db = datafriend_storage_open(directory(), DF_BUFFERED, 1 << 26, &error);
  REQUIRE(db, "open namespace database");
  DatafriendDatabase *first = datafriend_database_open(db, "first", &error);
  DatafriendDatabase *second = datafriend_database_open(db, "second", &error);
  REQUIRE(first && second, "namespaces");
  REQUIRE(datafriend_ensure_schema(&e, first, NULL, 0) && datafriend_edit_apply(first, &e) == DF_OK,
          "empty schema");
  REQUIRE(datafriend_edit_create_entity(&e, first) >= DF_SCHEMA_ENTITY_START, "static range reserved");
  REQUIRE(datafriend_ensure_attribute(&e, first, schema[0]) && datafriend_edit_apply(first, &e) == DF_OK, "first");
  REQUIRE(!datafriend_attribute_entity(second, Count) && datafriend_set(&e, Model, Count, datafriend_int(2)) &&
          datafriend_edit_apply(second, &e) == DF_ERROR, "schema belongs to namespace");
  REQUIRE(datafriend_ensure_attribute(&e, second, (DatafriendAttribute){.id = Count, .type = df_boolean}) &&
          datafriend_set(&e, Model, Count, datafriend_bool(true)) && datafriend_edit_apply(second, &e) == DF_OK,
          "independent schema");
  REQUIRE(datafriend_storage_close(db, &error) == DF_OK, "close namespaces");
  datafriend_edit_free(&e);
  cleanup();
}
