// Test-only vocabulary. The engine accepts arbitrary nonzero uint32 attributes.
#ifndef DATAFRIEND_SCHEMA_H
#define DATAFRIEND_SCHEMA_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
enum df_test_attribute {
  DF_ATTR_KIND = 1,
  DF_ATTR_TITLE = 2,
  DF_ATTR_DONE = 3,
  DF_ATTR_ORDER = 4,
  DF_ATTR_ID = 5,
  DF_ATTR_ASSET = 6,
  DF_ATTR_LABEL = 7,
  DF_ATTR_X = 8,
  DF_ATTR_Y = 9,
  DF_ATTR_STROKE = 10,
  DF_ATTR_PART = 11,
  DF_ATTR_PAGE = 12,
  DF_ATTR_COLOR = 13,
  DF_ATTR_POINTS = 14,
  DF_ATTR_APP_INITIALIZED = 15,
  DF_ATTR_OWNER = 16,
  DF_ATTR_NAME = 17,
  DF_ATTR_PROJECT = 18,
  DF_ATTR_PARENT = 19,
  DF_ATTR_GROUP = 20,
  DF_ATTR_TEAM = 21,
  DF_ATTR_REGION = 22,
  DF_ATTR_NEXT = 23,
  DF_ATTR_OWNER_TEAM = 24,
  DF_ATTR_SKEW = 25,
  DF_ATTR_SIMULATION_COUNT = 26,
  DF_ATTR_SIMULATION_PAUSED = 27,
  DF_ATTR_SIMULATION_LOCAL = 28,
  DF_ATTR_SIMULATION_PATCH_COLUMN = 29,
  DF_ATTR_SIMULATION_PATCH_ROW = 30,
  DF_ATTR_SIMULATION_AUTOMATIC = 31,
  DF_ATTR_TASK_FILTER = 32,
  DF_ATTR_TASK_SELECTED = 33,
  DF_ATTR_DOCUMENT_TEXT = 34,
  DF_ATTR_DOCUMENT_STATE = 35,
  DF_ATTR_DOCUMENT_ACK = 36,
  DF_ATTR_A = 1001,
  DF_ATTR_B = 1002,
  DF_ATTR_BIG = 1003,
  DF_ATTR_BLOB = 1004,
  DF_ATTR_BYTES = 1005,
  DF_ATTR_EXTRA = 1006,
  DF_ATTR_HIDDEN = 1007,
  DF_ATTR_LATER = 1008,
  DF_ATTR_NIL = 1009,
  DF_ATTR_NULLABLE = 1010,
  DF_ATTR_MIRROR = 1011,
  DF_ATTR_SELF = 1012,
  DF_ATTR_MISSING = 1013,
  DF_ATTR_ABSENT = 1014,
  DF_ATTR_UNKNOWN = 1015,
  DF_ATTR_UNRELATED = 1016,
  DF_ATTR_REF = 1017,
  DF_ATTR_VALUE = 1018,
  DF_ATTR_IMPORTED = 1019,
  DF_ATTR_OTHER = 1020,
  DF_ATTR_FIELD0 = 1021,
  DF_ATTR_FIELD1 = 1022,
  DF_ATTR_FIELD2 = 1023,
  DF_ATTR_FIELD3 = 1024,
  DF_ATTR_FIELD4 = 1025,
  DF_ATTR_FIELD5 = 1026,
  DF_ATTR_FIELD6 = 1027,
  DF_ATTR_FIELD7 = 1028,
  DF_ATTR_FIELD8 = 1029,
  DF_ATTR_FIELD9 = 1030,
  DF_ATTR_FIELD10 = 1031,
  DF_ATTR_FIELD11 = 1032,
  DF_ATTR_FIELD12 = 1033,
  DF_ATTR_FIELD13 = 1034,
  DF_ATTR_FIELD14 = 1035,
  DF_ATTR_FIELD15 = 1036,
  DF_ATTR_FIELD16 = 1037,
  DF_ATTR_FIELD17 = 1038,
  DF_ATTR_FIELD18 = 1039,
  DF_ATTR_FIELD19 = 1040,
  DF_ATTR_FIELD20 = 1041,
  DF_ATTR_FIELD21 = 1042,
  DF_ATTR_FIELD22 = 1043,
  DF_ATTR_FIELD23 = 1044,
  DF_ATTR_FIELD24 = 1045,
  DF_ATTR_FIELD25 = 1046,
  DF_ATTR_FIELD26 = 1047,
  DF_ATTR_FIELD27 = 1048,
  DF_ATTR_FIELD28 = 1049,
  DF_ATTR_FIELD29 = 1050,
  DF_ATTR_FIELD30 = 1051,
  DF_ATTR_FIELD31 = 1052,
};
typedef struct df_attribute_definition { uint32_t id; const char *name; } df_attribute_definition;
static const df_attribute_definition df_attributes[] = {
  {1, "kind"},
  {2, "title"},
  {3, "done"},
  {4, "order"},
  {5, "id"},
  {6, "asset"},
  {7, "label"},
  {8, "x"},
  {9, "y"},
  {10, "stroke"},
  {11, "part"},
  {12, "page"},
  {13, "color"},
  {14, "points"},
  {15, "app/initialized"},
  {16, "owner"},
  {17, "name"},
  {18, "project"},
  {19, "parent"},
  {20, "group"},
  {21, "team"},
  {22, "region"},
  {23, "next"},
  {24, "owner_team"},
  {25, "skew"},
  {26, "simulation/count"},
  {27, "simulation/paused"},
  {28, "simulation/local"},
  {29, "simulation/patch-column"},
  {30, "simulation/patch-row"},
  {31, "simulation/automatic"},
  {32, "tasks/filter"},
  {33, "tasks/selected"},
  {34, "document/text"},
  {35, "document/state"},
  {36, "document/ack"},
  {1001, "a"},
  {1002, "b"},
  {1003, "big"},
  {1004, "blob"},
  {1005, "bytes"},
  {1006, "extra"},
  {1007, "hidden"},
  {1008, "later"},
  {1009, "nil"},
  {1010, "nullable"},
  {1011, "mirror"},
  {1012, "self"},
  {1013, "missing"},
  {1014, "absent"},
  {1015, "unknown"},
  {1016, "unrelated"},
  {1017, "ref"},
  {1018, "value"},
  {1019, "imported"},
  {1020, "other"},
  {1021, "field0"},
  {1022, "field1"},
  {1023, "field2"},
  {1024, "field3"},
  {1025, "field4"},
  {1026, "field5"},
  {1027, "field6"},
  {1028, "field7"},
  {1029, "field8"},
  {1030, "field9"},
  {1031, "field10"},
  {1032, "field11"},
  {1033, "field12"},
  {1034, "field13"},
  {1035, "field14"},
  {1036, "field15"},
  {1037, "field16"},
  {1038, "field17"},
  {1039, "field18"},
  {1040, "field19"},
  {1041, "field20"},
  {1042, "field21"},
  {1043, "field22"},
  {1044, "field23"},
  {1045, "field24"},
  {1046, "field25"},
  {1047, "field26"},
  {1048, "field27"},
  {1049, "field28"},
  {1050, "field29"},
  {1051, "field30"},
  {1052, "field31"},
};
#define DF_ATTRIBUTE_COUNT (sizeof(df_attributes)/sizeof(df_attributes[0]))
#define DF_ATTRIBUTE_LIMIT 1053
static inline size_t df_attribute_index(uint32_t id) {
  switch(id) {
    case 1: return 0;
    case 2: return 1;
    case 3: return 2;
    case 4: return 3;
    case 5: return 4;
    case 6: return 5;
    case 7: return 6;
    case 8: return 7;
    case 9: return 8;
    case 10: return 9;
    case 11: return 10;
    case 12: return 11;
    case 13: return 12;
    case 14: return 13;
    case 15: return 14;
    case 16: return 15;
    case 17: return 16;
    case 18: return 17;
    case 19: return 18;
    case 20: return 19;
    case 21: return 20;
    case 22: return 21;
    case 23: return 22;
    case 24: return 23;
    case 25: return 24;
    case 26: return 25;
    case 27: return 26;
    case 28: return 27;
    case 29: return 28;
    case 30: return 29;
    case 31: return 30;
    case 32: return 31;
    case 33: return 32;
    case 34: return 33;
    case 35: return 34;
    case 36: return 35;
    case 1001: return 36;
    case 1002: return 37;
    case 1003: return 38;
    case 1004: return 39;
    case 1005: return 40;
    case 1006: return 41;
    case 1007: return 42;
    case 1008: return 43;
    case 1009: return 44;
    case 1010: return 45;
    case 1011: return 46;
    case 1012: return 47;
    case 1013: return 48;
    case 1014: return 49;
    case 1015: return 50;
    case 1016: return 51;
    case 1017: return 52;
    case 1018: return 53;
    case 1019: return 54;
    case 1020: return 55;
    case 1021: return 56;
    case 1022: return 57;
    case 1023: return 58;
    case 1024: return 59;
    case 1025: return 60;
    case 1026: return 61;
    case 1027: return 62;
    case 1028: return 63;
    case 1029: return 64;
    case 1030: return 65;
    case 1031: return 66;
    case 1032: return 67;
    case 1033: return 68;
    case 1034: return 69;
    case 1035: return 70;
    case 1036: return 71;
    case 1037: return 72;
    case 1038: return 73;
    case 1039: return 74;
    case 1040: return 75;
    case 1041: return 76;
    case 1042: return 77;
    case 1043: return 78;
    case 1044: return 79;
    case 1045: return 80;
    case 1046: return 81;
    case 1047: return 82;
    case 1048: return 83;
    case 1049: return 84;
    case 1050: return 85;
    case 1051: return 86;
    case 1052: return 87;
    default: return DF_ATTRIBUTE_COUNT;
  }
}
static inline const char *df_attribute_name(uint32_t id) {
  size_t i=df_attribute_index(id);return i<DF_ATTRIBUTE_COUNT?df_attributes[i].name:NULL;
}
static inline uint32_t df_attribute_id(const void *name,size_t size) {
  for(size_t i=0;i<DF_ATTRIBUTE_COUNT;++i)if(strlen(df_attributes[i].name)==size&&(!size||!memcmp(df_attributes[i].name,name,size)))return df_attributes[i].id;
  return 0;
}
#endif
