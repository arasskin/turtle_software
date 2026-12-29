#ifndef DATAFRIEND_SUBSCRIPTION_REPORT_H
#define DATAFRIEND_SUBSCRIPTION_REPORT_H
#include "datafriend/db.h"
#define SUB_ERRORS (DF_TRANSIENT | 1329u)
#define SUB_CYCLE (DF_TRANSIENT | 1328u)
#define SUB_STALL (DF_TRANSIENT | 1330u)
#ifdef DF_TRACE_WRITES
// An optional recorder associates ranges of the supplied edit with calls.
// Keep the evidence for exactly one delivery round. Never infer an edge
// from the order of callbacks or a previous input sample.
#define SUB_TRACE_CALLS 64
typedef struct SubTrace SubTrace;
typedef struct { int64_t sequence; size_t begin,end; } SubSpan;
typedef struct {
  SubSpan calls[SUB_TRACE_CALLS];
  unsigned count;
  void (*finish)(df_edit *,const SubTrace *);
} SubBatch;
struct SubTrace {
  SubBatch batch;
  df_edit_trace edit;
  unsigned query[DF_TRACE_VIEWS];
  bool overflow;
};
#endif
typedef struct {
#ifdef DF_TRACE_WRITES
  SubBatch *batch;
  const SubTrace *previous;
  size_t begin;
  df_view *view;
#endif
  char args[120],result[48];
  // Delivery metadata for the optional recorder. Ordinal and round start at 1.
  df_store *store;
  unsigned query,round,ordinal;
  size_t inputs,edits;
  bool initial,event;
} Report;
typedef const char *(*Reaction)(df_edit *,unsigned,df_view *,Report *);
typedef void (*SubReport)(df_edit *,unsigned,const char *,Report *);
#endif
