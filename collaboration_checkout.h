#ifndef COLLABORATION_CHECKOUT_H
#define COLLABORATION_CHECKOUT_H
#include "collaboration.h"

#ifdef __cplusplus
extern "C" {
#endif

// An ordinary buffer's last exchanged text. The document must outlive it.
// All calls run on the document owner thread.
typedef struct CollaborationCheckout CollaborationCheckout;
CollaborationCheckout *collaboration_checkout_open(Collaboration *document);
void collaboration_checkout_close(CollaborationCheckout *checkout);
// Borrowed until the next successful save, resolution, refresh or close.
const char *collaboration_checkout_base(const CollaborationCheckout *checkout);
// A successful save advances the base to the editor's text. The document
// may also contain unseen peer changes. Caller frees any conflict preview.
CollaborationResult collaboration_checkout_save(CollaborationCheckout *checkout, const char *text,
                                                char **preview);
CollaborationResult collaboration_checkout_resolve(CollaborationCheckout *checkout, const char *text,
                                                   const char *expected_live);
// Only refresh an unmodified buffer. Read the new text with checkout_base.
CollaborationResult collaboration_checkout_refresh(CollaborationCheckout *checkout, const char *buffer);

#ifdef __cplusplus
}
#endif
#endif
