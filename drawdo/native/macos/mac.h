#ifndef DRAWDO_MAC_H
#define DRAWDO_MAC_H
#include "datafriend/db.h"

/* Created on first use, stable until exit. */
const char *drawdo_mac_data_directory(void);

#ifdef DRAWDO_RELOAD
/* Call after seeding transient defaults, before subscribing. NULL accepts all facts. */
void drawdo_mac_reload_start(df_store *, bool (*accept)(uint32_t, uint32_t, df_slice));
/* At the end of a submitted frame. Defer replacement while input is unfinished. */
void drawdo_mac_reload_frame(df_store *, bool busy);
#endif
#endif
