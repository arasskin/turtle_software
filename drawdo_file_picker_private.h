#ifndef DRAWDO_FILE_PICKER_PRIVATE_H
#define DRAWDO_FILE_PICKER_PRIVATE_H
#include "drawdo_file_picker.h"
bool drawdo_file_picker_platform_open(uint64_t id, DrawdoFilePickerKind kind);
/* Takes ownership of the temporary file (not the argument strings), even for
 * stale completions. Copies metadata before returning. */
void drawdo_file_picker_finish(uint64_t id, DrawdoFilePickerStatus status, const char *path,
                   const char *name, const char *mime, uint64_t size, const char *error);
#endif
