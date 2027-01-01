#include "datafriend_db.h"
#ifndef DATAFRIEND_BORROW_H
#define DATAFRIEND_BORROW_H
#ifdef __cplusplus
extern "C" {
#endif
/* Trusted, in-process adapters only. Never send these pointers across a
 * process or Wasm boundary. Borrowed spans expire with the source value.
 * Only namespace/view results and datafriend_encoded have a pre-existing wire image. */
DF_API DatafriendSlice datafriend_borrow_encoded(DatafriendValue value);
DF_API DatafriendStatus datafriend_value_bytes(DatafriendValue value, DatafriendSlice *out);
DF_API DatafriendStatus datafriend_value_text(DatafriendValue value, DatafriendSlice *out);
#ifdef __cplusplus
}
#endif
#endif
