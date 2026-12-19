#include "app_links/links.h"
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)

static int wakes;
static void wake(void) { ++wakes; }
static bool number(const char *s) { return *s && strspn(s, "0123456789") == strlen(s); }

int main(void) {
  const link_rule rules[] = {{"maps://place/", 7, number}, {"maps://", 8, NULL}};
  app_link event;
  CHECK(!links_receive("maps://place/12x", rules, 2));
  CHECK(!links_receive("other://place/12", rules, 2));
  CHECK(links_receive("maps://place/42", rules, 2));
  links_wake(wake);
  CHECK(wakes == 1 && links_take(&event) && event.kind == 7 && !strcmp(event.key, "42"));
  CHECK(!links_take(&event));
  CHECK(links_receive("maps://search/north", rules, 2));
  CHECK(links_take(&event) && event.kind == 8 && !strcmp(event.key, "search/north"));
  char key[] = "sunset";
  CHECK(links_post(19, key, "tap-1"));
  key[0] = 'x';
  CHECK(!links_post(19, key, "tap-1"));
  CHECK(!links_post(0, key, NULL));
  CHECK(links_take(&event) && event.kind == 19 && !strcmp(event.key, "sunset"));
  CHECK(!links_post(19, key, "tap-1") && wakes == 3);
  char oversized[sizeof(event.key) + 1];
  memset(oversized, 'a', sizeof(oversized) - 1);
  oversized[sizeof(oversized) - 1] = 0;
  CHECK(!links_post(8, oversized, NULL));
  CHECK(!links_post(8, key, oversized));
  links_wake(NULL);
  CHECK(links_post(1, "old", NULL) && links_post(2, "latest", NULL));
  CHECK(links_take(&event) && event.kind == 2 && !strcmp(event.key, "latest") && wakes == 3);
  return 0;
}
