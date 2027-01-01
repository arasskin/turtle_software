#include "drawdo_app_links.h"
#include <pthread.h>
#include <string.h>
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static DrawdoAppLinksEvent pending;
static void (*notify)(void);
static char seen[16][256];
static unsigned cursor;
void drawdo_app_links_wake(void (*wake)(void)) {
  pthread_mutex_lock(&lock);
  notify = wake;
  bool waiting = pending.kind != 0;
  pthread_mutex_unlock(&lock);
  if (waiting && wake)
    wake();
}
bool drawdo_app_links_post(uint32_t kind, const char *key, const char *event_id) {
  if (!kind || !key || strlen(key) >= sizeof(pending.key) ||
      (event_id && strlen(event_id) >= sizeof(seen[0])))
    return false;
  pthread_mutex_lock(&lock);
  if (event_id && *event_id) {
    for (size_t i = 0; i < sizeof(seen) / sizeof(*seen); ++i)
      if (!strcmp(event_id, seen[i])) {
        pthread_mutex_unlock(&lock);
        return false;
      }
    strcpy(seen[cursor++ % (sizeof(seen) / sizeof(*seen))], event_id);
  }
  pending.kind = kind;
  strcpy(pending.key, key);
  void (*wake)(void) = notify;
  pthread_mutex_unlock(&lock);
  if (wake)
    wake();
  return true;
}

bool drawdo_app_links_receive(const char *url, const DrawdoAppLinksRule *rules, size_t count) {
  if (!url || !rules)
    return false;
  for (size_t i = 0; i < count; ++i) {
    const DrawdoAppLinksRule *r = &rules[i];
    if (!r->prefix || !*r->prefix)
      continue;
    size_t n = strlen(r->prefix);
    if (!strncmp(url, r->prefix, n)) {
      const char *key = url + n;
      return (!r->accept || r->accept(key)) && drawdo_app_links_post(r->kind, key, NULL);
    }
  }
  return false;
}

bool drawdo_app_links_take(DrawdoAppLinksEvent *target) {
  if (!target)
    return false;
  pthread_mutex_lock(&lock);
  *target = pending;
  pending = (DrawdoAppLinksEvent){0};
  pthread_mutex_unlock(&lock);
  return target->kind != 0;
}
