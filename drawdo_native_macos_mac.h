#ifndef DRAWDO_NATIVE_MACOS_MAC_H
#define DRAWDO_NATIVE_MACOS_MAC_H
#include "datafriend_db.h"

/* Created on first use, stable until exit. */
const char *drawdo_native_mac_data_directory(void);

#ifdef DRAWDO_RELOAD
/* Call after seeding transient defaults, before subscribing. NULL accepts all facts. */
void drawdo_native_mac_reload_start(DatafriendDatabase *, bool (*accept)(uint32_t, uint32_t, DatafriendSlice));
/* At the end of a submitted frame. Defer replacement while input is unfinished. */
void drawdo_native_mac_reload_frame(DatafriendDatabase *, bool busy);
#endif
#endif
