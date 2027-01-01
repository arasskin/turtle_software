#ifndef DRAWDO_HAPTICS_H
#define DRAWDO_HAPTICS_H
enum DrawdoHapticsKind { HAPTIC_SELECTION, HAPTIC_IMPACT, HAPTIC_SUCCESS };
/* Best effort; respects system settings. Apple: main thread only. */
void drawdo_haptics_play(enum DrawdoHapticsKind);
#endif
