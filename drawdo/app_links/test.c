#include "drawdo_app_links.h"
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)

static int wakes;
static void wake(void) { ++wakes; }
static bool number(const char *s) { return *s && strspn(s, "0123456789") == strlen(s); }

int main(void) {
  const DrawdoAppLinksRule rules[] = {{"maps://place/", 7, number}, {"maps://", 8, NULL}};
  DrawdoAppLinksEvent event;
  CHECK(!drawdo_app_links_receive("maps://place/12x", rules, 2));
  CHECK(!drawdo_app_links_receive("other://place/12", rules, 2));
  CHECK(drawdo_app_links_receive("maps://place/42", rules, 2));
  drawdo_app_links_wake(wake);
  CHECK(wakes == 1 && drawdo_app_links_take(&event) && event.kind == 7 && !strcmp(event.key, "42"));
  CHECK(!drawdo_app_links_take(&event));
  CHECK(drawdo_app_links_receive("maps://search/north", rules, 2));
  CHECK(drawdo_app_links_take(&event) && event.kind == 8 && !strcmp(event.key, "search/north"));
  char key[] = "sunset";
  CHECK(drawdo_app_links_post(19, key, "tap-1"));
  key[0] = 'x';
  CHECK(!drawdo_app_links_post(19, key, "tap-1"));
  CHECK(!drawdo_app_links_post(0, key, NULL));
  CHECK(drawdo_app_links_take(&event) && event.kind == 19 && !strcmp(event.key, "sunset"));
  CHECK(!drawdo_app_links_post(19, key, "tap-1") && wakes == 3);
  char oversized[sizeof(event.key) + 1];
  memset(oversized, 'a', sizeof(oversized) - 1);
  oversized[sizeof(oversized) - 1] = 0;
  CHECK(!drawdo_app_links_post(8, oversized, NULL));
  CHECK(!drawdo_app_links_post(8, key, oversized));
  drawdo_app_links_wake(NULL);
  CHECK(drawdo_app_links_post(1, "old", NULL) && drawdo_app_links_post(2, "latest", NULL));
  CHECK(drawdo_app_links_take(&event) && event.kind == 2 && !strcmp(event.key, "latest") && wakes == 3);
  return 0;
}
