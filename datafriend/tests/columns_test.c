#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "store.h"
#include "spaces.h"
#include <unistd.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)

static df_box *number(uint32_t n, uint64_t hash) {
  uint8_t bytes[9] = {1};
  df_store64(bytes + 1, n);
  df_box *b = df_box_new(df_span(bytes, sizeof bytes));
  CHECK(b);
  b->hash = hash; /* Force identical hashes and a split at the last digit. */
  return b;
}
static void put(df_store *s, uint32_t e, uint32_t a, df_box *b) {
  CHECK(df_index_fact(s, df_pair_key(e, a), b));
}
static void verify(df_store *s) {
  size_t attributes = 0;
  DF_COLUMNS(s, column) {
    ++attributes;
    df_column *c = column.value;
    CHECK(c == df_column_get(s, (uint32_t)column.key));
    size_t n = 0, postings = 0, reverse = 0;
    DF_TREE_EACH(&c->entities, fact) {
      ++n;
      df_box *b = fact.value;
      CHECK(df_current(s, df_pair_key((uint32_t)fact.key, (uint32_t)column.key)) == b);
      df_value set = df_box_ref(b);
      if (df_value_count(set) > 1) {
        df_iterator it = df_each(set);
        df_value member;
        while (df_next(&it, &member)) {
          df_writer w = {0};
          CHECK(df_encode_value(&w, member, 9));
          df_bytes bytes = df_written(&w);
          df_values *group = df_values_find(c, bytes, df_hash(bytes));
          CHECK(group && (group->ids.size ? df_tree_get(&group->ids, fact.key) != NULL :
                                           group->single == fact.key));
          ++postings;
          df_writer_free(&w);
        }
      }
      df_values *v = df_values_find(c, df_box_bytes(b), b->hash);
      CHECK(v && (v->ids.size ? df_tree_get(&v->ids, fact.key) != NULL : v->single == fact.key));
    }
    DF_TREE_EACH(&c->values, bucket) {
      for (df_values *v = bucket.value; v; v = v->next) {
        CHECK(v->value->hash == bucket.key && v->ids.size != 1);
        reverse += v->ids.size ? v->ids.size : 1;
      }
    }
    CHECK(n == c->entities.size && reverse == n + postings);
  }
  CHECK(attributes == s->columns.size);
}
#ifdef LB_MEMBER_IDS
static void check_physical(df_store *s, MDB_dbi table, uint64_t ea, uint64_t member,
                           int expected_size) {
  MDB_txn *tx;
  CHECK(!mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx));
  uint8_t buf[DF_DISK_KEY_MAX];
  MDB_val key = df_disk_key(s->namespace_id, lb_pair(ea, member), buf), body;
  int rc = mdb_get(tx, table, &key, &body);
  if (expected_size < 0) CHECK(rc == MDB_NOTFOUND);
  else CHECK(!rc && body.mv_size == (size_t)expected_size);
  mdb_txn_abort(tx);
}
static void member_policy(df_store *s, df_store *r) {
  df_attribute scores = {.id = 4211, .type = df_integer_value, .distribution = df_published,
                         .cardinality = df_one};
  df_edit e = {0};
  uint64_t ea = df_pair_key(1, scores.id), member = UINT64_C(1) << 63;
  CHECK(df_declare_attribute(&e, &scores) && df_set_field(&e, 1, &scores, df_int(0)));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  check_physical(s, s->db, ea, 0, 17);
  scores.cardinality = df_many;
  CHECK(df_declare_attribute(&e, &scores) && df_edit_apply(s, &e) == DF_OK);
  check_physical(s, s->db, ea, 0, -1);
  check_physical(s, s->db, ea, member, 9);
  df_owned_value v = df_union(df_int(0), df_int(INT64_MIN));
  CHECK(df_set_field(&e, 1, &scores, df_borrow(&v)) && df_edit_apply(s, &e) == DF_OK);
  df_value_release(&v);
  check_physical(s, s->db, ea, 0, 9);
  scores.cardinality = df_one;
  CHECK(df_declare_attribute(&e, &scores) && df_edit_apply(s, &e) == DF_ERROR);
  check_physical(s, s->db, ea, 0, 9);
  check_physical(s, s->db, ea, member, 9);
  scores.cardinality = df_many;
  scores.distribution = df_local;
  df_track(s);
  uint64_t revision = df_revision(s);
  CHECK(df_declare_attribute(&e, &scores) && df_edit_apply(s, &e) == DF_OK);
  check_physical(s, s->db, ea, member, -1);
  check_physical(s, s->db, ea, 0, -1);
  check_physical(s, s->local, ea, member, 9);
  check_physical(s, s->local, ea, 0, 9);
  df_writer delta = {0}, out = {0};
  bool available = false, mismatch = false;
  CHECK(df_sync_delta(s, revision, &delta, &available) && available && delta.size == 12 + 2 * 17);
  /* A scalar peer must reject member addresses, even when they are deletions. */
  CHECK(!df_sync_apply_delta(r, df_written(&delta), &out, &mismatch));
  df_sync_cancel(s);
  df_writer_free(&delta);
  df_writer_free(&out);
  scores.cardinality = df_one;
  CHECK(df_declare_attribute(&e, &scores) && df_set_field(&e, 1, &scores, df_int(1)) &&
        df_edit_apply(s, &e) == DF_OK);
  check_physical(s, s->local, ea, member, -1);
  check_physical(s, s->local, ea, 0, 17);
  df_edit_free(&e);
}
#endif
static void policy_migration(void) {
  char dir[]="/tmp/df-policies-XXXXXX";
  CHECK(mkdtemp(dir));
  df_buffer error={0};
  df_database *db=df_database_open(dir,DF_BUFFERED,1u<<26,&error);
  df_store *s=df_namespace_open(db,"owner",&error);
  df_store *r=df_namespace_open(db,"receiver",&error);
  df_edit e={0};
  df_value raw;
  int64_t n;
  const df_attribute count={.id=4200,.type=df_integer_value,.lifetime=df_transient,.distribution=df_local};
  const df_attribute high={.id=UINT32_MAX,.type=df_text_value};
  CHECK(s && r && df_field_key(&count)==4200 && df_field_key(&high)==UINT32_MAX);
  CHECK(df_set_field(&e,1,&count,df_int(42)) && df_set_field(&e,2,&count,df_int(17)));
  CHECK(df_declare_attribute(&e,&count) && df_declare_attribute(&e,&high));
  CHECK(df_set_field(&e,1,&high,df_string_z("durable")) && df_edit_apply(s,&e)==DF_OK);
  CHECK(!df_revision(s) && s->next_entity==2 && s->transient.size==2);
  CHECK(df_storage(s,4200)==DF_TRANSIENT && df_storage(s,UINT32_MAX)==DF_LOCAL);
  CHECK(df_edit_set(&e,4200,DF_ATTRIBUTE_LIFETIME,df_int(df_persistent)));
  df_test_commit_failure(s);
  CHECK(df_edit_apply(s,&e)==DF_ERROR && df_storage(s,4200)==DF_TRANSIENT);
  CHECK(df_store_get(s,1,4200,&raw)==DF_OK && df_value_int(raw,&n)==DF_OK && n==42);
  CHECK(df_edit_set(&e,4200,DF_ATTRIBUTE_LIFETIME,df_int(df_persistent)));
  CHECK(df_edit_set(&e,2,4200,df_int(18)) && df_edit_apply(s,&e)==DF_OK);
  CHECK(s->transient.size==0 && df_database_close(db,&error)==DF_OK);
  db=df_database_open(dir,DF_BUFFERED,1u<<26,&error);
  s=df_namespace_find(db,"owner",&error);
  r=df_namespace_find(db,"receiver",&error);
  CHECK(s && r && df_storage(s,4200)==DF_LOCAL && !strcmp(df_store_text_z(s,1,UINT32_MAX),"durable"));
  CHECK(df_store_get(s,2,4200,&raw)==DF_OK && df_value_int(raw,&n)==DF_OK && n==18);
  CHECK(df_store_get(s,1,4200,&raw)==DF_OK && df_value_int(raw,&n)==DF_OK && n==42);
  CHECK(df_edit_set(&e,4200,DF_ATTRIBUTE_TYPE,df_int(df_boolean)) && df_edit_apply(s,&e)==DF_ERROR);
  CHECK(df_edit_set(&e,4200,DF_ATTRIBUTE_LIFETIME,df_int(9)) && df_edit_apply(s,&e)==DF_ERROR);
  CHECK(df_edit_set(&e,1,4200,df_string_z("bad")) && df_edit_apply(s,&e)==DF_ERROR);
  CHECK(df_edit_set(&e,DF_ATTRIBUTE_TYPE,DF_ATTRIBUTE_DISTRIBUTION,df_int(df_published)) &&
        df_edit_apply(s,&e)==DF_ERROR);
  CHECK(df_edit_unset(&e,4200,DF_ATTRIBUTE_DISTRIBUTION) && df_edit_apply(s,&e)==DF_ERROR);
  df_track(s);
  for (unsigned i=0;i<2;i++) {
    uint64_t revision=s->revision;
    if (i) CHECK(df_edit_set(&e,1,4200,df_int(999)));
    CHECK(df_edit_set(&e,4200,DF_ATTRIBUTE_DISTRIBUTION,df_int(i?df_local:df_published)));
    CHECK(df_edit_apply(s,&e)==DF_OK && s->revision==revision+1);
    df_writer delta={0}, ids={0};
    bool available=false, mismatch=false;
    CHECK(df_sync_delta(s,revision,&delta,&available) && available);
    CHECK(df_sync_apply_delta(r,df_written(&delta),&ids,&mismatch) && !mismatch);
    if (!i) CHECK(df_store_get(r,1,4200,&raw)==DF_OK && df_value_int(raw,&n)==DF_OK && n==42);
    else CHECK(delta.size==12+2*(sizeof(lb_record_id)+1) && df_store_get(r,1,4200,&raw)==DF_ABSENT);
    df_writer_free(&delta);
    df_writer_free(&ids);
    df_sync_cancel(s);
  }
  CHECK(df_store_get(s,1,4200,&raw)==DF_OK && df_value_int(raw,&n)==DF_OK && n==999);
  CHECK(df_edit_set(&e,4200,DF_ATTRIBUTE_DISTRIBUTION,df_int(df_published)));
  CHECK(df_edit_set(&e,4200,DF_ATTRIBUTE_LIFETIME,df_int(df_transient)) && df_edit_apply(s,&e)==DF_OK);
  CHECK(s->presence_bytes==42 && s->presence_revision && s->transient.size==2);
  CHECK(df_edit_set(&e,4200,DF_ATTRIBUTE_DISTRIBUTION,df_int(df_local)) && df_edit_apply(s,&e)==DF_OK);
  CHECK(!s->presence_bytes && s->transient.size==2);
  CHECK(df_database_close(db,&error)==DF_OK);
  db=df_database_open(dir,DF_BUFFERED,1u<<26,&error);
  s=df_namespace_find(db,"owner",&error);
  CHECK(s && df_storage(s,4200)==DF_TRANSIENT && df_store_get(s,1,4200,&raw)==DF_ABSENT);
#ifdef LB_MEMBER_IDS
  r = df_namespace_find(db, "receiver", &error);
  CHECK(r);
  member_policy(s,r);
#endif
  CHECK(df_database_close(db,&error)==DF_OK);
  df_edit_free(&e);
  char file[128];
  const char *files[]={"data.mdb","lock.mdb","datafriend.owner"};
  for (size_t i=0;i<3;++i) {
    snprintf(file,sizeof file,"%s/%s",dir,files[i]);
    unlink(file);
  }
  rmdir(dir);
}

static df_box *pair_box(int a, int b) {
  df_owned_value pair = df_union(df_int(a), df_int(b));
  df_writer w = {0};
  CHECK(df_encode_value(&w, df_borrow(&pair), DF_LOCAL_VALUE_MAX));
  df_box *box = df_box_new(df_written(&w));
  CHECK(box);
  df_writer_free(&w);
  df_value_release(&pair);
  return box;
}
static void member_snapshots(void) {
  df_store original = {0};
  df_box *a = pair_box(-7, 42), *b = pair_box(42, 99);
  put(&original, 0, 22, a);
  put(&original, 1, 22, a);
  put(&original, 2, 22, b);
  bool ok = false;
  for (int fail = 0; !ok && fail < 100; ++fail) {
    df_store copy = {0};
    copy.columns = df_directory_retain(original.columns);
    df_test_allocation_failure(fail);
    ok = df_index_fact(&copy, df_pair_key(1, 22), b);
    df_test_allocation_failure(-1);
    if (ok) verify(&copy);
    df_indexes_free(&copy);
    verify(&original);
  }
  CHECK(ok);
  df_indexes_free(&original);
  CHECK(a->refs == 1 && b->refs == 1);
  df_release(a);
  df_release(b);
}
int main(void) {
  member_snapshots();
  policy_migration();
  df_store s = {0}, joined = {0}, prior = {0};
  df_box *a = number(1, 0), *b = number(2, 0), *c = number(3, UINT64_C(1)<<63);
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
  prior.columns = df_directory_retain(s.columns);
  CHECK(df_column_share(&joined, 12, df_column_get(&s, 12)));
  for (unsigned i = 0; i < 160; i++) {
    put(&s, i, 12, NULL);
    put(&s, i, DF_LOCAL | 12, c);
    put(&s, i, DF_TRANSIENT | 12, b);
  }
  put(&s, UINT32_MAX, 12, NULL);
  put(&s, 1u << 31, 12, NULL);
  CHECK(!df_column_get(&s, 12)->entities.size);
  CHECK(df_column_get(&prior, 12)->entities.size == 162);
  CHECK(df_column_get(&prior, DF_PRESENCE | 12) == df_column_get(&s, DF_PRESENCE | 12));
  CHECK(df_current(&prior, df_pair_key(0, 12)) == b);
  CHECK(df_current(&s, df_pair_key(0, DF_LOCAL | 12)) == c);
  verify(&s);
  verify(&prior);
  df_indexes_free(&s);
  put(&joined, 0, 12, c);
  verify(&joined);
  CHECK(df_current(&prior, df_pair_key(0, 12)) == b);
  df_indexes_free(&joined);
  /* Fault a private write at each allocation. Dropping a failed edit must
   * release its private nodes without changing any retained version. */
  for (int fail = 0; fail < 48; ++fail) {
    s.columns = df_directory_retain(prior.columns);
    df_test_allocation_failure(fail);
    bool ok = df_index_fact(&s, df_pair_key(1, 12), c);
    df_test_allocation_failure(-1);
    if (ok) verify(&s);
    df_indexes_free(&s);
    verify(&prior);
  }
  df_indexes_free(&prior);
  CHECK(a->refs == 1 && b->refs == 1 && c->refs == 1);
  df_release(a);
  df_release(b);
  df_release(c);
  return 0;
}
