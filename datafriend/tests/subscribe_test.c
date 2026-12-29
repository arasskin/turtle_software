#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend/subscribe.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "line %d: %s\n", __LINE__, #test); exit(1); } } while (0)
static const Attribute count = {.id=100, .type=df_integer_value};
static const Attribute copy = {.id=101, .type=df_integer_value};
static const Query counts = {.entity=1, .fields={&count}};
static const Query copies = {.entity=1, .fields={&copy}};
static unsigned calls, copied, sibling, replacement;
static int64_t last;

static void put(df_store *s, int n) {
  df_edit e = {0};
  CHECK(df_set_checked(&e, 1, &count, df_int(n)) && df_edit_apply(s, &e)==DF_OK);
  df_edit_free(&e);
}

static int64_t read_number(df_view *v, const Attribute *a) {
  df_value raw;
  int64_t n;
  CHECK(df_view_get_checked(v, 1, a, &raw)==DF_OK && df_value_int(raw, &n)==DF_OK);
  return n;
}

static const char *observe(df_edit *e, unsigned id, df_view *v, Report *report) {
  (void)e; (void)id; (void)report;
  ++calls;
  last=read_number(v, &count);
  return NULL;
}

static const char *mirror(df_edit *e, unsigned id, df_view *v, Report *report) {
  (void)id; (void)report;
  CHECK(df_set_checked(e, 1, &copy, df_int(read_number(v, &count))));
  return NULL;
}

static const char *check_copy(df_edit *e, unsigned id, df_view *v, Report *report) {
  (void)e; (void)id; (void)report;
  if (++copied==1) CHECK(!df_view_size(v)); // The earlier reaction hasn't committed yet.
  else last=read_number(v, &copy);
  return NULL;
}

static const char *replace(df_edit *e, unsigned id, df_view *v, Report *report) {
  (void)e; (void)report;
  CHECK(df_unsubscribe(id) && df_unsubscribe(sibling));
  replacement=df_subscribe(&counts, observe);
  CHECK(replacement && replacement!=id && replacement!=sibling);
  CHECK(read_number(v, &count)==7); // Still borrowed until this reaction returns.
  CHECK(!df_settle());
  return NULL;
}

int main(void) {
  char path[]="/tmp/df-react-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer error={0};
  df_database *db=df_database_open(path,DF_BUFFERED,1<<25,&error);
  CHECK(db);
  df_store *a=df_namespace_open(db,"left",&error);
  df_store *b=df_namespace_open(db,"right",&error);
  CHECK(a && b);
  put(a,7);
  put(b,13);
  CHECK(df_open_subscriptions(a,NULL));
  CHECK(!df_open_subscriptions(b,NULL));
  Query invalid={.fields={&count,NULL,&copy}};
  CHECK(!df_subscribe(&invalid,observe) && !df_subscribe_to(NULL,&counts,observe));
  CHECK(!df_store_watch_count(a));

  unsigned one=df_subscribe_to(b,&counts,mirror);
  unsigned two=df_subscribe(&copies,check_copy);
  CHECK(one && two && one!=two && !copied);
  CHECK(df_settle() && copied==2 && last==13);
  put(b,14);
  put(b,15);
  CHECK(copied==2 && df_settle() && copied==3 && last==15);
  CHECK(df_unsubscribe(one) && !df_unsubscribe(one) && !df_store_watch_count(b));
  CHECK(df_unsubscribe(two));

  unsigned first=df_subscribe(&counts,replace);
  sibling=df_subscribe(&counts,observe);
  CHECK(first && sibling && df_settle() && calls==1 && last==7);
  CHECK(!df_unsubscribe(first) && df_store_watch_count(a)==1);
  put(a,9);
  CHECK(df_settle() && calls==2 && last==9);
  CHECK(!df_reschedule(first) && df_reschedule(replacement) && df_reschedule(replacement));
  CHECK(df_settle() && calls==3 && last==9);
  df_close_subscriptions();
  CHECK(!df_store_watch_count(a) && !df_settle());

  DfSubscriptions other={0};
  CHECK(df_subscriptions_open(&other,b,NULL));
  CHECK(df_subscribe_in(&other,NULL,&counts,observe));
  CHECK(df_sub_settle(&other,false) && calls==4 && last==15);
  df_subscriptions_close(&other);
  CHECK(!df_store_watch_count(b));
  CHECK(df_database_close(db,&error)==DF_OK);
  df_free(error.data);
  const char *files[]={"data.mdb","lock.mdb","datafriend.owner"};
  for (unsigned i=0;i<sizeof files/sizeof *files;i++) {
    char file[96];
    snprintf(file,sizeof file,"%s/%s",path,files[i]);
    unlink(file);
  }
  CHECK(!rmdir(path));
  return 0;
}
