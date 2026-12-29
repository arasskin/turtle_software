#ifndef ACCESS_NATIVE_H
#define ACCESS_NATIVE_H
#include "accessible_ui/access.h"
bool drawdo_platform_accessibility_set(const access_snapshot *);
/* Same IDs, order, flags and strings as the last set. Geometry only. */
bool drawdo_platform_accessibility_bounds(const access_snapshot *);
bool drawdo_platform_accessibility_send(uint64_t, unsigned);
#if defined(__APPLE__)
void drawdo_access_apple_init(void *window);
#endif
#endif
