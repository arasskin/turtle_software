#ifndef GENESIS_H
#define GENESIS_H

#include "datafriend_db.h"

typedef struct Genesis Genesis;
typedef struct {
  const char *name;
  const char *raw_source;
} GenesisFile;

// Replace the complete source set in a single edit. Entry file is main.c.
bool genesis_write_program(DatafriendDatabase *program, const GenesisFile *files, size_t count);

// Caller owns the returned UTF-8 text. Release with datafriend_free.
char *genesis_read_source(DatafriendDatabase *program, const char *name);

typedef struct {
  DatafriendDatabase *program;
  DatafriendDatabase *data;
  // Arm the host's next wake. Zero means now. Never call back into Genesis inline.
  void (*schedule)(void *context, double deadline);
  void *context;
} GenesisConfig;

typedef enum {
  GENESIS_UNCHANGED,
  GENESIS_RELOADED,
  GENESIS_RESTART_REQUIRED,
  GENESIS_COMPILE_ERROR,
  GENESIS_INVALID_FRAME
} GenesisReload;

typedef enum {
  GENESIS_POINTER_MOVE,
  GENESIS_POINTER_DOWN,
  GENESIS_POINTER_UP,
  GENESIS_POINTER_CANCEL,
  GENESIS_POINTER_ENTER,
  GENESIS_POINTER_LEAVE,
  GENESIS_SCROLL,
  GENESIS_KEY_DOWN,
  GENESIS_KEY_UP,
  GENESIS_KEY_REPEAT,
  GENESIS_MODIFIERS,
  GENESIS_TEXT,
  GENESIS_COMPOSITION,
  GENESIS_COMPOSITION_END,
  GENESIS_FOCUS_GAINED,
  GENESIS_FOCUS_LOST
} GenesisEventType;

typedef struct {
  GenesisEventType type;
  uint64_t target_id; // Stable ID of the originating target. Coordinates are local to it.
  double time;
  unsigned modifiers;
  union {
    struct {
      float x, y, dx, dy;
      unsigned button, id;
    } pointer;
    struct {
      float x, y, dx, dy;
      unsigned phase, momentum;
    } scroll;
    struct {
      unsigned code, symbol;
    } key;
    struct {
      const char *utf8;
      unsigned length;
    } text;
  };
} GenesisEvent;

typedef struct {
  uint64_t id; // Unique within this application. Keep stable across frames and resizes.
  unsigned kind; // Application-defined, zero by default.
  void *surface; // Host-defined output, borrowed for this call.
  float width, height, scale; // Logical points and pixels per point.
} GenesisTarget;

typedef struct GenesisFrame {
  const GenesisTarget *targets; // At least one. A single target can use ID zero.
  unsigned target_count;
  const GenesisEvent *events; // One ordered stream across all targets.
  unsigned event_count;
  double time, delta; // Monotonic seconds.
} GenesisFrame;

// An input may outlive its originating target. Never redirect it to a new slot.
static inline const GenesisTarget *genesis_target(const GenesisFrame *frame, uint64_t id) {
  for (unsigned i = 0; i < frame->target_count; ++i)
    if (frame->targets[i].id == id) return &frame->targets[i];
  return NULL;
}

// The host owns both databases. Calls are serialized on the owning thread.
// Close any children from the parent's shutdown before its code is released.
// Frame checks pending source changes, then executes exactly one frame even
// when the edit is rejected. Only explicit restart runs init a second time.
Genesis *genesis_open(GenesisConfig config);
GenesisReload genesis_frame(Genesis *app, const GenesisFrame *frame);
GenesisReload genesis_reload(Genesis *app);
bool genesis_restart(Genesis *app);
void genesis_close(Genesis *app);

// Requests target a specific running application, including from callbacks.
// Earlier deadlines take precedence. Zero requests the next available frame.
void genesis_request_frame(Genesis *app);
void genesis_request_frame_at(Genesis *app, double deadline);

// The host owns app and data. Remove watches and release children in shutdown.
#ifdef GENESIS_PROGRAM
void init(Genesis *app, DatafriendDatabase *data);
void frame(const GenesisFrame *frame);
void shutdown(void);
#endif

#endif
