#ifndef DRAWDO_NATIVE_LOOP_H
#define DRAWDO_NATIVE_LOOP_H
#include "datafriend_network.h"
#include <stdbool.h>
/* Open/watch/close run on the app's existing owner thread. Wake is thread-safe,
 * coalesces notifications, and never invokes process inline. */
bool drawdo_native_loop_open(void (*process)(void));
bool drawdo_native_loop_watch(DatafriendNetworkWatch);
void drawdo_native_loop_wake(void);
void drawdo_native_loop_close(void);
#endif
