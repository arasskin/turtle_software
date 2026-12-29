#ifndef NATIVE_LOOP_H
#define NATIVE_LOOP_H
#include "datafriend/network.h"
#include <stdbool.h>
/* Open/watch/close run on the app's existing owner thread. Wake is thread-safe,
 * coalesces notifications, and never invokes process inline. */
bool drawdo_loop_open(void (*process)(void));
bool drawdo_loop_watch(df_network_watch);
void drawdo_loop_wake(void);
void drawdo_loop_close(void);
#endif
