#ifndef DRAWDO_FILE_PICKER_NATIVE_H
#define DRAWDO_FILE_PICKER_NATIVE_H
/* iOS: pass the UIWindow on the main thread before opening a picker.
 * The library keeps a weak reference. Pass NULL when tearing down the window. */
void drawdo_file_picker_apple_init(void *window);
#endif
