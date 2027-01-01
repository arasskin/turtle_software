#ifndef DRAWDO_APP_LINKS_H
#define DRAWDO_APP_LINKS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Kinds are assigned by the app. Zero means no link. */
typedef struct {
  uint32_t kind;
  char key[1024];
} DrawdoAppLinksEvent;
typedef struct {
  const char *prefix;
  uint32_t kind;
  bool (*accept)(const char *key);
} DrawdoAppLinksRule;

/* Literal prefixes in declaration order. The first match owns validation
 * of the entire suffix, without URL decoding or normalization. */
bool drawdo_app_links_receive(const char *url, const DrawdoAppLinksRule *rules, size_t count);
/* Keep the latest accepted navigation, including before startup. Nonempty
 * event IDs deduplicate the last 16 events. Inputs are copied. */
bool drawdo_app_links_post(uint32_t kind, const char *key, const char *event_id);
bool drawdo_app_links_take(DrawdoAppLinksEvent *target);
void drawdo_app_links_wake(void (*wake)(void));
#endif
