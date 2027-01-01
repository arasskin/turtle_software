#ifndef DRAWDO_FILE_PICKER_H
#define DRAWDO_FILE_PICKER_H
#include <stdbool.h>
#include <stdint.h>

typedef enum DrawdoFilePickerKind {
  FILE_PICKER_FILE,
  FILE_PICKER_PHOTO
} DrawdoFilePickerKind;

typedef enum DrawdoFilePickerStatus {
  FILE_PICKER_NONE,
  FILE_PICKER_SELECTED,
  FILE_PICKER_CANCELLED,
  FILE_PICKER_ERROR
} DrawdoFilePickerStatus;

typedef struct DrawdoFilePickerResult {
  DrawdoFilePickerStatus status;
  char *path; /* App-private temporary copy. Readable with fopen(). */
  char *name; /* Display name, not a safe destination path. UTF-8. */
  char *mime; /* Provider's MIME type; application/octet-stream if unknown. */
  uint64_t size;
  char error[256];
} DrawdoFilePickerResult;

/* One selection per request. False: invalid kind, not initialized, or busy.
 * Accepted requests finish asynchronously. Consume the result before reopening.
 * Call from the app thread in response to a user action. */
bool drawdo_file_picker_open(DrawdoFilePickerKind kind);
/* Nonblocking. out must be zero-initialized or previously freed.
 * False leaves out unchanged; true transfers ownership to the caller. */
bool drawdo_file_picker_poll(DrawdoFilePickerResult *out);
/* Deletes the temporary copy, frees metadata and zeros the result.
 * Move/copy the file into permanent storage first if you want to keep it. */
void drawdo_file_picker_free(DrawdoFilePickerResult *result);
/* Optional wake signal, possibly called from a worker thread. Must not call
 * picker APIs or block. Unregister with NULL before closing your event loop. */
void drawdo_file_picker_notify(void (*wake)(void));

#endif
