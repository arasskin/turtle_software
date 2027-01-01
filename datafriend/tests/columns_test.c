#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_namespace.h"
#include "datafriend_spaces.h"
#include <unistd.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)

static DatafriendBox *number(uint32_t n, uint64_t hash) {
  uint8_t bytes[9] = {1};
  datafriend_store64(bytes + 1, n);
  DatafriendBox *b = datafriend_box_new(datafriend_span(bytes, sizeof bytes));
  CHECK(b);
  b->hash = hash; /* Force identical hashes and a split at the last digit. */
  return b;
}
static void put(DatafriendDatabase *s, uint32_t e, uint32_t a, DatafriendBox *b) {
  CHECK(datafriend_index_fact(s, datafriend_pair_key(e, a), b));
}
static void verify(DatafriendDatabase *s) {
  size_t attributes = 0;
  DF_COLUMNS(s, column) {
    ++attributes;
    DatafriendColumn *c = column.value;
    CHECK(c == datafriend_column_get(s, (uint32_t)column.key));
    size_t n = 0, postings = 0, reverse = 0;
    DF_TREE_EACH(&c->entities, fact) {
      ++n;
      DatafriendBox *b = fact.value;
      CHECK(datafriend_current(s, datafriend_pair_key((uint32_t)fact.key, (uint32_t)column.key)) == b);
      DatafriendValue set = datafriend_box_ref(b);
      if (datafriend_value_count(set) > 1) {
        DatafriendIterator it = datafriend_each(set);
        DatafriendValue member;
        while (datafriend_next(&it, &member)) {
          DatafriendWriter w = {0};
          CHECK(datafriend_encode_value(&w, member, 9));
          DatafriendBytes bytes = datafriend_written(&w);
          DatafriendValues *group = datafriend_values_find(c, bytes, datafriend_hash(bytes));
          CHECK(group && (group->ids.size ? datafriend_tree_get(&group->ids, fact.key) != NULL :
                                           group->single == fact.key));
          ++postings;
          datafriend_writer_free(&w);
        }
      }
      DatafriendValues *v = datafriend_values_find(c, datafriend_box_bytes(b), b->hash);
      CHECK(v && (v->ids.size ? datafriend_tree_get(&v->ids, fact.key) != NULL : v->single == fact.key));
    }
    DF_TREE_EACH(&c->values, bucket) {
      for (DatafriendValues *v = bucket.value; v; v = v->next) {
        CHECK(v->value->hash == bucket.key && v->ids.size != 1);
        reverse += v->ids.size ? v->ids.size : 1;
      }
    }
    CHECK(n == c->entities.size && reverse == n + postings);
  }
  CHECK(attributes == s->columns.size);
}
#ifdef LB_MEMBER_IDS
static void check_physical(DatafriendDatabase *s, MDB_dbi table, uint64_t ea, uint64_t member,
                           int expected_size) {
  MDB_txn *tx;
  CHECK(!mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx));
  uint8_t buf[DF_DISK_KEY_MAX];
  MDB_val key = datafriend_disk_key(s->namespace_id, littlebear_pair(ea, member), buf), body;
  int rc = mdb_get(tx, table, &key, &body);
  if (expected_size < 0) CHECK(rc == MDB_NOTFOUND);
  else CHECK(!rc && body.mv_size == (size_t)expected_size);
  mdb_txn_abort(tx);
}
static void member_policy(DatafriendDatabase *s, DatafriendDatabase *r) {
  DatafriendAttribute scores = {.id = 4211, .type = df_integer_value, .distribution = df_published,
                         .cardinality = df_many};
  DatafriendEdit e = {0};
  uint64_t ea = datafriend_pair_key(1, scores.id), member = UINT64_C(1) << 63;
  uint32_t descriptor = datafriend_ensure_attribute(&e, s, scores);
  CHECK(descriptor && datafriend_set_checked(&e, 1, &scores, datafriend_int(0)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  check_physical(s, s->db, ea, 0, -1);
  check_physical(s, s->db, ea, member, 9);
  DatafriendOwnedValue v = datafriend_union(datafriend_int(0), datafriend_int(INT64_MIN));
  CHECK(datafriend_set_checked(&e, 1, &scores, datafriend_borrow(&v)) && datafriend_edit_apply(s, &e) == DF_OK);
  datafriend_value_release(&v);
  check_physical(s, s->db, ea, 0, 9);
  CHECK(datafriend_set(&e, descriptor, DF_ATTRIBUTE_CARDINALITY, datafriend_int(df_one)) && datafriend_edit_apply(s, &e) == DF_ERROR);
  check_physical(s, s->db, ea, 0, 9);
  check_physical(s, s->db, ea, member, 9);
  datafriend_track(s);
  uint64_t revision = datafriend_revision(s);
  CHECK(datafriend_set(&e, descriptor, DF_ATTRIBUTE_DISTRIBUTION, datafriend_int(df_local)) && datafriend_edit_apply(s, &e) == DF_OK);
  check_physical(s, s->db, ea, member, -1);
  check_physical(s, s->db, ea, 0, -1);
  check_physical(s, s->local, ea, member, 9);
  check_physical(s, s->local, ea, 0, 9);
  DatafriendWriter delta = {0}, out = {0};
  bool available = false, mismatch = false;
  CHECK(datafriend_sync_delta(s, revision, &delta, &available) && available && delta.size == 12 + 2 * 17);
  /* A scalar peer must reject member addresses, even when they are deletions. */
  CHECK(!datafriend_sync_apply_delta(r, datafriend_written(&delta), &out, &mismatch));
  datafriend_sync_cancel(s);
  datafriend_writer_free(&delta);
  datafriend_writer_free(&out);
  CHECK(datafriend_set_checked(&e, 1, &scores, datafriend_int(1)) &&
        datafriend_edit_apply(s, &e) == DF_OK);
  check_physical(s, s->local, ea, member, -1);
  check_physical(s, s->local, ea, 0, -1);
  check_physical(s, s->local, ea, member + 1, 9);
  datafriend_edit_free(&e);
}
#endif
static void policy_migration(void) {
  char dir[]="/tmp/df-policies-XXXXXX";
  CHECK(mkdtemp(dir));
  DatafriendBuffer error={0};
  DatafriendStorage *db=datafriend_storage_open_wire(dir,DF_BUFFERED,1u<<26,&error);
  DatafriendDatabase *s=datafriend_database_open(db,"owner",&error);
  DatafriendDatabase *r=datafriend_database_open(db,"receiver",&error);
  DatafriendEdit e={0};
  DatafriendValue raw;
  int64_t n;
  const DatafriendAttribute count={.id=4200,.type=df_integer_value,.lifetime=df_session,.distribution=df_local};
  const DatafriendAttribute high={.id=UINT32_MAX,.type=df_text_value};
  CHECK(s && r && datafriend_attribute_key(&count)==4200 && datafriend_attribute_key(&high)==UINT32_MAX);
  CHECK(datafriend_set_checked(&e,1,&count,datafriend_int(42)) && datafriend_set_checked(&e,2,&count,datafriend_int(17)));
  uint32_t descriptor=datafriend_ensure_attribute(&e,s,count);
  CHECK(descriptor && datafriend_ensure_attribute(&e,s,high));
  CHECK(datafriend_set_checked(&e,1,&high,datafriend_string_z("durable")) && datafriend_edit_apply(s,&e)==DF_OK);
  CHECK(!datafriend_revision(s) && s->next_entity==DF_SCHEMA_ENTITY_START+2 && s->transient.size==2);
  CHECK(datafriend_fact_storage(s,4200)==DF_TRANSIENT && datafriend_fact_storage(s,UINT32_MAX)==DF_LOCAL);
  CHECK(datafriend_set(&e,descriptor,DF_ATTRIBUTE_LIFETIME,datafriend_int(df_persistent)));
  datafriend_test_commit_failure(s);
  CHECK(datafriend_edit_apply(s,&e)==DF_ERROR && datafriend_fact_storage(s,4200)==DF_TRANSIENT);
  CHECK(datafriend_get(s,1,4200,&raw)==DF_OK && datafriend_value_int(raw,&n)==DF_OK && n==42);
  CHECK(datafriend_set(&e,descriptor,DF_ATTRIBUTE_LIFETIME,datafriend_int(df_persistent)));
  CHECK(datafriend_set(&e,2,4200,datafriend_int(18)) && datafriend_edit_apply(s,&e)==DF_OK);
  CHECK(s->transient.size==0 && datafriend_storage_close(db,&error)==DF_OK);
  db=datafriend_storage_open_wire(dir,DF_BUFFERED,1u<<26,&error);
  s=datafriend_database_find(db,"owner",&error);
  r=datafriend_database_find(db,"receiver",&error);
  CHECK(s && r && datafriend_fact_storage(s,4200)==DF_LOCAL && !strcmp(datafriend_text_z(s,1,UINT32_MAX),"durable"));
  CHECK(datafriend_get(s,2,4200,&raw)==DF_OK && datafriend_value_int(raw,&n)==DF_OK && n==18);
  CHECK(datafriend_get(s,1,4200,&raw)==DF_OK && datafriend_value_int(raw,&n)==DF_OK && n==42);
  CHECK(datafriend_set(&e,descriptor,DF_ATTRIBUTE_TYPE,datafriend_int(df_boolean)) && datafriend_edit_apply(s,&e)==DF_ERROR);
  CHECK(datafriend_set(&e,descriptor,DF_ATTRIBUTE_LIFETIME,datafriend_int(9)) && datafriend_edit_apply(s,&e)==DF_ERROR);
  CHECK(datafriend_set(&e,1,4200,datafriend_string_z("bad")) && datafriend_edit_apply(s,&e)==DF_ERROR);
  CHECK(datafriend_set(&e,DF_ATTRIBUTE_TYPE,DF_ATTRIBUTE_DISTRIBUTION,datafriend_int(df_published)) &&
        datafriend_edit_apply(s,&e)==DF_ERROR);
  CHECK(datafriend_unset(&e,descriptor,DF_ATTRIBUTE_DISTRIBUTION) && datafriend_edit_apply(s,&e)==DF_ERROR);
  datafriend_track(s);
  for (unsigned i=0;i<2;i++) {
    uint64_t revision=s->revision;
    if (i) CHECK(datafriend_set(&e,1,4200,datafriend_int(999)));
    CHECK(datafriend_set(&e,descriptor,DF_ATTRIBUTE_DISTRIBUTION,datafriend_int(i?df_local:df_published)));
    CHECK(datafriend_edit_apply(s,&e)==DF_OK && s->revision==revision+1);
    DatafriendWriter delta={0}, ids={0};
    bool available=false, mismatch=false;
    CHECK(datafriend_sync_delta(s,revision,&delta,&available) && available);
    CHECK(datafriend_sync_apply_delta(r,datafriend_written(&delta),&ids,&mismatch) && !mismatch);
    if (!i) CHECK(datafriend_get(r,1,4200,&raw)==DF_OK && datafriend_value_int(raw,&n)==DF_OK && n==42);
    else CHECK(delta.size==12+2*(sizeof(LittlebearRecordId)+1) && datafriend_get(r,1,4200,&raw)==DF_ABSENT);
    datafriend_writer_free(&delta);
    datafriend_writer_free(&ids);
    datafriend_sync_cancel(s);
  }
  CHECK(datafriend_get(s,1,4200,&raw)==DF_OK && datafriend_value_int(raw,&n)==DF_OK && n==999);
  CHECK(datafriend_set(&e,descriptor,DF_ATTRIBUTE_DISTRIBUTION,datafriend_int(df_published)));
  CHECK(datafriend_set(&e,descriptor,DF_ATTRIBUTE_LIFETIME,datafriend_int(df_session)) && datafriend_edit_apply(s,&e)==DF_OK);
  CHECK(s->presence_bytes==42 && s->presence_revision && s->transient.size==2);
  CHECK(datafriend_set(&e,descriptor,DF_ATTRIBUTE_DISTRIBUTION,datafriend_int(df_local)) && datafriend_edit_apply(s,&e)==DF_OK);
  CHECK(!s->presence_bytes && s->transient.size==2);
  CHECK(datafriend_storage_close(db,&error)==DF_OK);
  db=datafriend_storage_open_wire(dir,DF_BUFFERED,1u<<26,&error);
  s=datafriend_database_find(db,"owner",&error);
  CHECK(s && datafriend_fact_storage(s,4200)==DF_TRANSIENT && datafriend_get(s,1,4200,&raw)==DF_ABSENT);
#ifdef LB_MEMBER_IDS
  r = datafriend_database_find(db, "receiver", &error);
  CHECK(r);
  member_policy(s,r);
#endif
  CHECK(datafriend_storage_close(db,&error)==DF_OK);
  datafriend_edit_free(&e);
  char file[128];
  const char *files[]={"data.mdb","lock.mdb","datafriend.owner"};
  for (size_t i=0;i<3;++i) {
    snprintf(file,sizeof file,"%s/%s",dir,files[i]);
    unlink(file);
  }
  rmdir(dir);
}

static DatafriendBox *pair_box(int a, int b) {
  DatafriendOwnedValue pair = datafriend_union(datafriend_int(a), datafriend_int(b));
  DatafriendWriter w = {0};
  CHECK(datafriend_encode_value(&w, datafriend_borrow(&pair), DF_LOCAL_VALUE_MAX));
  DatafriendBox *box = datafriend_box_new(datafriend_written(&w));
  CHECK(box);
  datafriend_writer_free(&w);
  datafriend_value_release(&pair);
  return box;
}
static void member_snapshots(void) {
  DatafriendDatabase original = {0};
  DatafriendBox *a = pair_box(-7, 42), *b = pair_box(42, 99);
  put(&original, 0, 22, a);
  put(&original, 1, 22, a);
  put(&original, 2, 22, b);
  bool ok = false;
  for (int fail = 0; !ok && fail < 100; ++fail) {
    DatafriendDatabase copy = {0};
    copy.columns = datafriend_directory_retain(original.columns);
    datafriend_test_allocation_failure(fail);
    ok = datafriend_index_fact(&copy, datafriend_pair_key(1, 22), b);
    datafriend_test_allocation_failure(-1);
    if (ok) verify(&copy);
    datafriend_indexes_free(&copy);
    verify(&original);
  }
  CHECK(ok);
  datafriend_indexes_free(&original);
  CHECK(a->refs == 1 && b->refs == 1);
  datafriend_release(a);
  datafriend_release(b);
}
int main(void) {
  member_snapshots();
  policy_migration();
  DatafriendDatabase s = {0}, joined = {0}, prior = {0};
  DatafriendBox *a = number(1, 0), *b = number(2, 0), *c = number(3, UINT64_C(1)<<63);
  for (unsigned scope = 0; scope < 4; scope++) {
    uint32_t key = (scope << 30) | 12;
    for (unsigned i = 0; i < 160; i++) {
      put(&s, i, key, i % 3 ? a : b);
      put(&s, UINT32_MAX, (scope << 30) | (1000 + i), c);
    }
    put(&s, 1u << 31, key, c);
    put(&s, UINT32_MAX, key, a);
  }
  put(&s, UINT32_MAX, UINT32_MAX, b);
  verify(&s);
  prior.columns = datafriend_directory_retain(s.columns);
  CHECK(datafriend_column_share(&joined, 12, datafriend_column_get(&s, 12)));
  for (unsigned i = 0; i < 160; i++) {
    put(&s, i, 12, NULL);
    put(&s, i, DF_LOCAL | 12, c);
    put(&s, i, DF_TRANSIENT | 12, b);
  }
  put(&s, UINT32_MAX, 12, NULL);
  put(&s, 1u << 31, 12, NULL);
  CHECK(!datafriend_column_get(&s, 12)->entities.size);
  CHECK(datafriend_column_get(&prior, 12)->entities.size == 162);
  CHECK(datafriend_column_get(&prior, DF_PRESENCE | 12) == datafriend_column_get(&s, DF_PRESENCE | 12));
  CHECK(datafriend_current(&prior, datafriend_pair_key(0, 12)) == b);
  CHECK(datafriend_current(&s, datafriend_pair_key(0, DF_LOCAL | 12)) == c);
  verify(&s);
  verify(&prior);
  datafriend_indexes_free(&s);
  put(&joined, 0, 12, c);
  verify(&joined);
  CHECK(datafriend_current(&prior, datafriend_pair_key(0, 12)) == b);
  datafriend_indexes_free(&joined);
  /* Fault a private write at each allocation. Dropping a failed edit must
   * release its private nodes without changing any retained version. */
  for (int fail = 0; fail < 48; ++fail) {
    s.columns = datafriend_directory_retain(prior.columns);
    datafriend_test_allocation_failure(fail);
    bool ok = datafriend_index_fact(&s, datafriend_pair_key(1, 12), c);
    datafriend_test_allocation_failure(-1);
    if (ok) verify(&s);
    datafriend_indexes_free(&s);
    verify(&prior);
  }
  datafriend_indexes_free(&prior);
  CHECK(a->refs == 1 && b->refs == 1 && c->refs == 1);
  datafriend_release(a);
  datafriend_release(b);
  datafriend_release(c);
  return 0;
}
