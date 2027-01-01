#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_subscribe.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "line %d: %s\n", __LINE__, #test); exit(1); } } while (0)
static const DatafriendSubscriptionsAttribute count = {.id=100, .type=df_integer_value};
static const DatafriendSubscriptionsAttribute copy = {.id=101, .type=df_integer_value};
static const DatafriendSubscriptionsQuery counts = {.entity=1, .fields={&count}};
static const DatafriendSubscriptionsQuery copies = {.entity=1, .fields={&copy}};
static unsigned calls, copied, sibling, replacement;
static int64_t last;

static void put(DatafriendDatabase *s, int n) {
  DatafriendEdit e = {0};
  CHECK(datafriend_set_checked(&e, 1, &count, datafriend_int(n)) && datafriend_edit_apply(s, &e)==DF_OK);
  datafriend_edit_free(&e);
}

static int64_t read_number(DatafriendView *v, const DatafriendSubscriptionsAttribute *a) {
  DatafriendValue raw;
  int64_t n;
  CHECK(datafriend_view_get_checked(v, 1, a, &raw)==DF_OK && datafriend_value_int(raw, &n)==DF_OK);
  return n;
}

static const char *observe(DatafriendEdit *e, unsigned id, DatafriendView *v, DatafriendSubscriptionsReport *report) {
  (void)e; (void)id; (void)report;
  ++calls;
  last=read_number(v, &count);
  return NULL;
}

static const char *mirror(DatafriendEdit *e, unsigned id, DatafriendView *v, DatafriendSubscriptionsReport *report) {
  (void)id; (void)report;
  CHECK(datafriend_set_checked(e, 1, &copy, datafriend_int(read_number(v, &count))));
  return NULL;
}

static const char *check_copy(DatafriendEdit *e, unsigned id, DatafriendView *v, DatafriendSubscriptionsReport *report) {
  (void)e; (void)id; (void)report;
  if (++copied==1) CHECK(!datafriend_view_size(v)); // The earlier reaction hasn't committed yet.
  else last=read_number(v, &copy);
  return NULL;
}

static const char *replace(DatafriendEdit *e, unsigned id, DatafriendView *v, DatafriendSubscriptionsReport *report) {
  (void)e; (void)report;
  CHECK(datafriend_unsubscribe(id) && datafriend_unsubscribe(sibling));
  replacement=datafriend_subscribe(&counts, observe);
  CHECK(replacement && replacement!=id && replacement!=sibling);
  CHECK(read_number(v, &count)==7); // Still borrowed until this reaction returns.
  CHECK(!datafriend_settle());
  return NULL;
}

int main(void) {
  char path[]="/tmp/df-react-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendBuffer error={0};
  DatafriendStorage *db=datafriend_storage_open_wire(path,DF_BUFFERED,1<<25,&error);
  CHECK(db);
  DatafriendDatabase *a=datafriend_database_open(db,"left",&error);
  DatafriendDatabase *b=datafriend_database_open(db,"right",&error);
  CHECK(a && b);
  put(a,7);
  put(b,13);
  CHECK(datafriend_open_subscriptions(a,NULL));
  CHECK(!datafriend_open_subscriptions(b,NULL));
  DatafriendSubscriptionsQuery invalid={.fields={&count,NULL,&copy}};
  CHECK(!datafriend_subscribe(&invalid,observe) && !datafriend_subscribe_to(NULL,&counts,observe));
  CHECK(!datafriend_database_watch_count(a));

  unsigned one=datafriend_subscribe_to(b,&counts,mirror);
  unsigned two=datafriend_subscribe(&copies,check_copy);
  CHECK(one && two && one!=two && !copied);
  CHECK(datafriend_settle() && copied==2 && last==13);
  put(b,14);
  put(b,15);
  CHECK(copied==2 && datafriend_settle() && copied==3 && last==15);
  CHECK(datafriend_unsubscribe(one) && !datafriend_unsubscribe(one) && !datafriend_database_watch_count(b));
  CHECK(datafriend_unsubscribe(two));

  unsigned first=datafriend_subscribe(&counts,replace);
  sibling=datafriend_subscribe(&counts,observe);
  CHECK(first && sibling && datafriend_settle() && calls==1 && last==7);
  CHECK(!datafriend_unsubscribe(first) && datafriend_database_watch_count(a)==1);
  put(a,9);
  CHECK(datafriend_settle() && calls==2 && last==9);
  CHECK(!datafriend_reschedule(first) && datafriend_reschedule(replacement) && datafriend_reschedule(replacement));
  CHECK(datafriend_settle() && calls==3 && last==9);
  datafriend_close_subscriptions();
  CHECK(!datafriend_database_watch_count(a) && !datafriend_settle());

  DatafriendSubscriptions other={0};
  CHECK(datafriend_subscriptions_open(&other,b,NULL));
  CHECK(datafriend_subscriptions_subscribe_in(&other,NULL,&counts,observe));
  CHECK(datafriend_subscriptions_settle(&other,false) && calls==4 && last==15);
  datafriend_subscriptions_close(&other);
  CHECK(!datafriend_database_watch_count(b));
  CHECK(datafriend_storage_close(db,&error)==DF_OK);
  datafriend_free(error.data);
  const char *files[]={"data.mdb","lock.mdb","datafriend.owner"};
  for (unsigned i=0;i<sizeof files/sizeof *files;i++) {
    char file[96];
    snprintf(file,sizeof file,"%s/%s",path,files[i]);
    unlink(file);
  }
  CHECK(!rmdir(path));
  return 0;
}
