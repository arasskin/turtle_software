#ifndef DRAWDO_UI_IDS_H
#define DRAWDO_UI_IDS_H

// Drawdo reserves 0..999 in each store. Start application enums here.
// Attributes occupy entity rows too, so give them a separate range.
enum {
  DRAWDO_FIRST_APP_ATTRIBUTE = 1000,
  DRAWDO_FIRST_APP_ENTITY = 10000
};

enum { UI_SIGNAL_TARGET = 60, UI_SIGNAL_VALUE, UI_DECLARATION_LINE };

// Transient rows for embedded views and diagnostics stay outside app enums.
#define DRAWDO_VIEW_FIRST 0x3ffd0000u
#define DRAWDO_VIEW_END (DRAWDO_VIEW_FIRST + 4000u)

#endif
