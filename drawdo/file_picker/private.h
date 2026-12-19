#ifndef FILE_PICKER_PRIVATE_H
#define FILE_PICKER_PRIVATE_H
#include "picker.h"
bool picker_platform_open(uint64_t id, file_picker_kind kind);
/* Takes ownership of the temporary file (not the argument strings), even for
 * stale completions. Copies metadata before returning. */
void picker_finish(uint64_t id, file_picker_status status, const char *path,
                   const char *name, const char *mime, uint64_t size, const char *error);
#endif
