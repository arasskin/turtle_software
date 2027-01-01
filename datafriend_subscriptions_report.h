#ifndef DATAFRIEND_SUBSCRIPTIONS_REPORT_H
#define DATAFRIEND_SUBSCRIPTIONS_REPORT_H
#include "datafriend_db.h"
#define SUB_ERRORS (DF_TRANSIENT | 1329u)
#define SUB_CYCLE (DF_TRANSIENT | 1328u)
#define SUB_STALL (DF_TRANSIENT | 1330u)
#ifdef DF_TRACE_WRITES
// An optional recorder associates ranges of the supplied edit with calls.
// Keep the evidence for exactly one delivery round. Never infer an edge
// from the order of callbacks or a previous input sample.
#define SUB_TRACE_CALLS 64
typedef struct DatafriendSubscriptionsTrace DatafriendSubscriptionsTrace;
typedef struct { int64_t sequence; size_t begin,end; } DatafriendSubscriptionsSpan;
typedef struct {
  DatafriendSubscriptionsSpan calls[SUB_TRACE_CALLS];
  unsigned count;
  void (*finish)(DatafriendEdit *,const DatafriendSubscriptionsTrace *);
} DatafriendSubscriptionsBatch;
struct DatafriendSubscriptionsTrace {
  DatafriendSubscriptionsBatch batch;
  DatafriendEditTrace edit;
  unsigned query[DF_TRACE_VIEWS];
  bool overflow;
};
#endif
typedef struct {
#ifdef DF_TRACE_WRITES
  DatafriendSubscriptionsBatch *batch;
  const DatafriendSubscriptionsTrace *previous;
  size_t begin;
  DatafriendView *view;
#endif
  char args[120],result[48];
  // Delivery metadata for the optional recorder. Ordinal and round start at 1.
  DatafriendDatabase *ns;
  unsigned query,round,ordinal;
  size_t inputs,edits;
  bool initial,event;
} DatafriendSubscriptionsReport;
typedef const char *(*DatafriendSubscriptionsReaction)(DatafriendEdit *,unsigned,DatafriendView *,DatafriendSubscriptionsReport *);
typedef void (*DatafriendSubscriptionsReportFn)(DatafriendEdit *,unsigned,const char *,DatafriendSubscriptionsReport *);
#endif
