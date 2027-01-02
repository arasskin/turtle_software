#include "collaboration_checkout.h"
#include "collaboration_internal.h"
#include <stdlib.h>
#include <string.h>

struct CollaborationCheckout {
  Collaboration *document;
  char *base;
};

// Both persistent and in-memory checkouts use these two operations. The
// file adapter stages its local base in the same edit as the live patch.
CollaborationResult collaboration_checkout_commit(Collaboration *d, const char *base, const char *text,
                                                  const char *expected, char **preview,
                                                  DatafriendEdit *edit) {
  if (preview) *preview = NULL;
  if (!d || !base || !fugue_valid_text(text) || collaboration_markers(text))
    return COLLABORATION_INVALID;
  if (!collaboration_root(d)) return COLLABORATION_STALE;
  if (!expected && !strcmp(base, text)) return COLLABORATION_OK;
  char *live = collaboration_text(d), *merged = NULL;
  if (!live) return COLLABORATION_STORAGE;
  CollaborationResult status = COLLABORATION_OK;
  if (expected) {
    if (strcmp(expected, live)) status = COLLABORATION_STALE;
  } else
    status = collaboration_merge_text(base, live, text, &merged, preview);
  if (status == COLLABORATION_OK) status = collaboration_patch(d, live, expected ? text : merged, edit);
  free(merged);
  free(live);
  return status;
}

CollaborationResult collaboration_checkout_read(Collaboration *d, const char *base, const char *text,
                                                char **next) {
  *next = NULL;
  if (!d || !text || !base) return COLLABORATION_INVALID;
  if (strcmp(base, text)) return COLLABORATION_DIRTY;
  if (!collaboration_root(d)) return COLLABORATION_STALE;
  char *live = collaboration_text(d);
  if (!live) return COLLABORATION_STORAGE;
  if (collaboration_markers(live)) {
    free(live);
    return COLLABORATION_INVALID;
  }
  *next = live;
  return COLLABORATION_OK;
}

CollaborationCheckout *collaboration_checkout_open(Collaboration *d) {
  CollaborationCheckout *c = calloc(1, sizeof(*c));
  if (!c) return NULL;
  c->document = d;
  c->base = collaboration_text(d);
  if (c->base) return c;
  free(c);
  return NULL;
}
void collaboration_checkout_close(CollaborationCheckout *c) {
  if (c) free(c->base);
  free(c);
}
const char *collaboration_checkout_base(const CollaborationCheckout *c) { return c ? c->base : NULL; }
static CollaborationResult collaboration_checkout_write(CollaborationCheckout *c, const char *text,
                                                        const char *expected, char **preview) {
  if (preview) *preview = NULL;
  if (!c || !text) return COLLABORATION_INVALID;
  char *copy = malloc(strlen(text) + 1);
  if (!copy) return COLLABORATION_STORAGE;
  strcpy(copy, text);
  DatafriendEdit edit = {0};
  CollaborationResult status =
      collaboration_checkout_commit(c->document, c->base, copy, expected, preview, &edit);
  datafriend_edit_free(&edit);
  if (status == COLLABORATION_OK) {
    free(c->base);
    c->base = copy;
  } else
    free(copy);
  return status;
}
CollaborationResult collaboration_checkout_save(CollaborationCheckout *c, const char *text,
                                                char **preview) {
  return collaboration_checkout_write(c, text, NULL, preview);
}
CollaborationResult collaboration_checkout_resolve(CollaborationCheckout *c, const char *text,
                                                   const char *expected) {
  if (!expected) return COLLABORATION_INVALID;
  return collaboration_checkout_write(c, text, expected, NULL);
}
CollaborationResult collaboration_checkout_refresh(CollaborationCheckout *c, const char *text) {
  if (!c) return COLLABORATION_INVALID;
  char *live = NULL;
  CollaborationResult status = collaboration_checkout_read(c->document, c->base, text, &live);
  if (status == COLLABORATION_OK) {
    free(c->base);
    c->base = live;
  }
  return status;
}
