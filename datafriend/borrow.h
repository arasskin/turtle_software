#include "db.h"
#ifndef DATAFRIEND_BORROW_H
#define DATAFRIEND_BORROW_H
#ifdef __cplusplus
extern "C" {
#endif
/* Trusted, in-process adapters only. Never send these pointers across a
 * process or Wasm boundary. Borrowed spans expire with the source value.
 * Only store/view results and df_encoded have a pre-existing wire image. */
DF_API df_slice df_borrow_encoded(df_value value);
DF_API df_status df_value_bytes(df_value value, df_slice *out);
DF_API df_status df_value_text(df_value value, df_slice *out);
#ifdef __cplusplus
}
#endif
#endif
