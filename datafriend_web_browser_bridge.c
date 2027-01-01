#include "datafriend_web_db.h"
#include "datafriend_web_network.h"
#include <emscripten/emscripten.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char last_error[512];
static char *text_result;
static void datafriend_web_buffer_error(DatafriendWebBuffer *b) {
  snprintf(last_error, sizeof(last_error), "%.*s", (int)b->size, b->data ? (char *)b->data : "");
  datafriend_web_free(b->data);
}
EMSCRIPTEN_KEEPALIVE const char *datafriend_web_browser_error(void) { return last_error; }
EMSCRIPTEN_KEEPALIVE void *datafriend_web_browser_identity(void) {
  DatafriendWebBuffer error = {0};
  void *identity = datafriend_web_identity_open(NULL, 0, 1, &error);
  if (!identity) datafriend_web_buffer_error(&error); else datafriend_web_free(error.data);
  return identity;
}
EMSCRIPTEN_KEEPALIVE const char *datafriend_web_browser_key(void *identity) {
  static char hex[65];
  const uint8_t *key = datafriend_web_identity_public(identity);
  for (int i=0; i<32; ++i) snprintf(hex+i*2, 3, "%02x", key[i]);
  return hex;
}
EMSCRIPTEN_KEEPALIVE void datafriend_web_browser_identity_close(void *identity) { datafriend_web_identity_close(identity); }
EMSCRIPTEN_KEEPALIVE void *datafriend_web_browser_open(const char *directory, const char *name) {
  DatafriendWebBuffer error = {0};
  DatafriendWebOptions opts = {directory, name, DF_BUFFERED, 8*1024*1024};
  void *s = datafriend_web_database_open_standalone(&opts, &error);
  if (!s) datafriend_web_buffer_error(&error);
  return s;
}
EMSCRIPTEN_KEEPALIVE int datafriend_web_browser_close(DatafriendWebDatabase *s) {
  DatafriendWebBuffer error = {0};
  int status = datafriend_web_database_close(s, &error);
  if (status != DF_OK) datafriend_web_buffer_error(&error);
  return status;
}
EMSCRIPTEN_KEEPALIVE double datafriend_web_browser_revision(void *s) { return (double)datafriend_web_revision(s); }
EMSCRIPTEN_KEEPALIVE int datafriend_web_browser_write(DatafriendWebDatabase *s, const char *json) {
  DatafriendWebEdit edit = {0};
  bool ok = datafriend_web_edit_set(&edit, 1, DF_ATTR_DOCUMENT_STATE, datafriend_web_string_z(json));
  int status = ok ? datafriend_web_edit_apply(s, &edit) : DF_ERROR;
  datafriend_web_edit_free(&edit);
  if (status != DF_OK) snprintf(last_error, sizeof(last_error), "%s", datafriend_web_database_error(s));
  return status;
}
EMSCRIPTEN_KEEPALIVE const char *datafriend_web_browser_read(DatafriendWebDatabase *s) {
  DatafriendWebSlice encoded, text;
  int status = datafriend_web_get(s, 1, DF_ATTR_DOCUMENT_STATE, &encoded);
  if (status == DF_ABSENT) return "null";
  if (status != DF_OK || datafriend_web_value_text(encoded, &text) != DF_OK) {
    snprintf(last_error, sizeof(last_error), "Invalid state document"); return NULL;
  }
  char *next = realloc(text_result, text.size+1);
  if (!next) { snprintf(last_error, sizeof(last_error), "Out of memory"); return NULL; }
  text_result = next;
  memcpy(text_result, text.data, text.size); text_result[text.size] = 0;
  return text_result;
}
EMSCRIPTEN_KEEPALIVE void *datafriend_web_browser_connect(void) {
  DatafriendWebBuffer error = {0};
  /* Emscripten replaces this address with Module.websocket.url. */
  void *n = datafriend_web_network_open("127.0.0.1", 7777, &error);
  if (!n) datafriend_web_buffer_error(&error);
  return n;
}
EMSCRIPTEN_KEEPALIVE unsigned datafriend_web_browser_push(void *n, void *s, void *identity) {
  DatafriendWebBuffer error = {0}; unsigned channel = datafriend_web_network_push(n,s,identity,&error);
  if (!channel) datafriend_web_buffer_error(&error); return channel;
}
EMSCRIPTEN_KEEPALIVE unsigned datafriend_web_browser_follow(void *n, DatafriendWebDatabase *s) {
  DatafriendWebBuffer error = {0}; unsigned channel = datafriend_web_network_follow(n,s,&error);
  if (!channel) datafriend_web_buffer_error(&error); return channel;
}
EMSCRIPTEN_KEEPALIVE void datafriend_web_browser_pump(void *n) { datafriend_web_network_pump(n,2000); }
EMSCRIPTEN_KEEPALIVE const char *datafriend_web_browser_network_error(void *n) { return datafriend_web_network_error(n); }
EMSCRIPTEN_KEEPALIVE int datafriend_web_browser_connected(void *n) { return datafriend_web_network_connected(n); }
EMSCRIPTEN_KEEPALIVE void datafriend_web_browser_disconnect(void *n) { datafriend_web_network_close(n); }
