#ifndef DRAWDO_UI_IDS_H
#define DRAWDO_UI_IDS_H

// Drawdo reserves 0..999 in each namespace. Start application enums here.
// Entity and attribute IDs are independent. Static entities fit in 16 bits.
enum {
  DRAWDO_FIRST_APP_ATTRIBUTE = 1000,
  DRAWDO_FIRST_APP_ENTITY = 1000
};

enum { UI_SIGNAL_TARGET = 60, UI_SIGNAL_VALUE, UI_DECLARATION_LINE };
// Instance declarations produced by the immediate Drawdo builders.
enum {
  UI_BUILDER_TARGET = 70, UI_BUILDER_QUERY, UI_BUILDER_FUNCTION, UI_BUILDER_PRODUCER,
  UI_BUILDER_SOURCE, UI_BUILDER_X, UI_BUILDER_Y, UI_BUILDER_WIDTH, UI_BUILDER_HEIGHT,
  UI_RENDERER, UI_TEXT_LAYOUT, UI_POINTER_MACHINE, UI_SETTING_TARGET, UI_SETTING_ATTRIBUTE
};

// Start of the framework region above dynamic workspace IDs.
#define DRAWDO_TRACE_FIRST 0x3ffd0000u

#endif
