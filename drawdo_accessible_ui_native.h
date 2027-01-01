#ifndef DRAWDO_ACCESSIBLE_UI_NATIVE_H
#define DRAWDO_ACCESSIBLE_UI_NATIVE_H
#include "drawdo_accessible_ui.h"
bool drawdo_accessible_ui_platform_accessibility_set(const DrawdoAccessibleUiSnapshot *);
/* Same IDs, order, flags and strings as the last set. Geometry only. */
bool drawdo_accessible_ui_platform_accessibility_bounds(const DrawdoAccessibleUiSnapshot *);
bool drawdo_accessible_ui_platform_accessibility_send(uint64_t, unsigned);
#if defined(__APPLE__)
void drawdo_accessible_ui_apple_init(void *window);
#endif
#endif
