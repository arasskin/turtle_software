#include "drawdo_text_buffers_native.h"
#include "drawdo_native_android.h"
#include <string.h>
static DrawdoNativePeer peer;
JNIEXPORT void JNICALL Java_dev_drawdo_textbuffers_TextEditor_install(JNIEnv *e, jobject self) {
  drawdo_native_install(e, &peer, self);
}
#include <pthread.h>
static pthread_mutex_t mailbox_lock = PTHREAD_MUTEX_INITIALIZER;
static DrawdoTextBuffersEditorSnapshot mailbox;
static bool present;
static void (*notify)(void);
void drawdo_text_buffers_editor_native_notify(void (*wake)(void)) {
  pthread_mutex_lock(&mailbox_lock);
  notify = wake;
  pthread_mutex_unlock(&mailbox_lock);
}
JNIEXPORT void JNICALL Java_dev_drawdo_textbuffers_TextEditor_finishEditor(
    JNIEnv *e, jclass cls, jlong id, jlong revision, jbyteArray bytes, jint anchor, jint caret,
    jint start, jint end, jint events) {
  (void)cls;
  DrawdoTextBuffersEditorSnapshot next = {0};
  jsize n = (*e)->GetArrayLength(e, bytes);
  if (n < 0 || !containers_array_reserve(&next.text.data, &next.text.capacity, (size_t)n + 1, 1))
    return;
  (*e)->GetByteArrayRegion(e, bytes, 0, n, (jbyte *)next.text.data);
  if (!drawdo_native_checked(e)) {
    containers_bytes_free(&next.text);
    return;
  }
  next.text.data[n] = 0;
  next.text.size = (size_t)n;
  next.id = (uint64_t)id;
  next.revision = (uint64_t)revision;
  next.anchor = anchor;
  next.caret = caret;
  next.marked_start = start;
  next.marked_end = end;
  next.events = (unsigned)events;
  pthread_mutex_lock(&mailbox_lock);
  if (present && mailbox.id == next.id)
    next.events |= mailbox.events;
  containers_bytes_free(&mailbox.text);
  mailbox = next;
  present = true;
  if (notify)
    notify();
  pthread_mutex_unlock(&mailbox_lock);
}
bool drawdo_text_buffers_platform_editor_poll(DrawdoTextBuffersEditorSnapshot *out) {
  pthread_mutex_lock(&mailbox_lock);
  bool found = present;
  if (found) {
    *out = mailbox;
    memset(&mailbox, 0, sizeof(mailbox));
    present = false;
  }
  pthread_mutex_unlock(&mailbox_lock);
  return found;
}
static jbyteArray drawdo_text_buffers_utf8(JNIEnv *e, const char *text) {
  size_t n = strlen(text);
  if (n > INT32_MAX)
    return NULL;
  jbyteArray bytes = (*e)->NewByteArray(e, (jsize)n);
  if (bytes)
    (*e)->SetByteArrayRegion(e, bytes, 0, (jsize)n, (const jbyte *)text);
  return bytes;
}
bool drawdo_text_buffers_platform_editor_open(uint64_t id, const char *text, DrawdoTextBuffersEditorOptions o) {
  DrawdoNativeEnv j;
  if (!drawdo_native_acquire(&peer, &j))
    return false;
  JNIEnv *e = j.e;
  jclass cls = (*e)->GetObjectClass(e, peer.object);
  jmethodID method = cls ? (*e)->GetMethodID(e, cls, "openEditor", "(J[BIIIIFIIZZ[BZFFZZFFZZ)V") : NULL;
  jbyteArray bytes = drawdo_text_buffers_utf8(e, text), label = drawdo_text_buffers_utf8(e, o.label ? o.label : "Text");
  bool ok = drawdo_native_checked(e) && method && bytes && label;
  if (ok) {
    (*e)->CallVoidMethod(e, peer.object, method, (jlong)id, bytes, (jint)o.bounds.x,
                         (jint)o.bounds.y, (jint)o.bounds.w, (jint)o.bounds.h,
                         (jfloat)o.font_pixels, (jint)o.foreground, (jint)o.background,
                         (jboolean)o.multiline, (jboolean)o.live, label, (jboolean)o.place_at_point,
                         (jfloat)o.point_x, (jfloat)o.point_y, (jboolean)o.embedded,
                         (jboolean)o.retain_on_submit, (jfloat)o.axis_x, (jfloat)o.axis_y,
                         (jboolean)(o.font_name && !strcmp(o.font_name, "Dekko")),
                         (jboolean)o.centered);
    ok = drawdo_native_checked(e);
  }
  drawdo_native_release(&j);
  return ok;
}
bool drawdo_text_buffers_platform_editor_set(uint64_t id, uint64_t expected, const char *text, size_t anchor,
                         size_t caret) {
  if (anchor > INT32_MAX || caret > INT32_MAX)
    return false;
  DrawdoNativeEnv j;
  if (!drawdo_native_acquire(&peer, &j))
    return false;
  JNIEnv *e = j.e;
  jclass cls = (*e)->GetObjectClass(e, peer.object);
  jmethodID method = cls ? (*e)->GetMethodID(e, cls, "updateEditor", "(JJ[BII)V") : NULL;
  jbyteArray bytes = drawdo_text_buffers_utf8(e, text);
  bool ok = drawdo_native_checked(e) && method && bytes;
  if (ok) {
    (*e)->CallVoidMethod(e, peer.object, method, (jlong)id, (jlong)expected, bytes, (jint)anchor,
                         (jint)caret);
    ok = drawdo_native_checked(e);
  }
  drawdo_native_release(&j);
  return ok;
}
bool drawdo_text_buffers_platform_editor_layout(uint64_t id, DrawdoTextBuffersEditorRect r) {
  DrawdoNativeEnv j;
  if (!drawdo_native_acquire(&peer, &j))
    return false;
  JNIEnv *e = j.e;
  jclass cls = (*e)->GetObjectClass(e, peer.object);
  jmethodID method = cls ? (*e)->GetMethodID(e, cls, "layoutEditor", "(JIIII)V") : NULL;
  bool ok = drawdo_native_checked(e) && method;
  if (ok) {
    (*e)->CallVoidMethod(e, peer.object, method, (jlong)id, (jint)r.x, (jint)r.y, (jint)r.w,
                         (jint)r.h);
    ok = drawdo_native_checked(e);
  }
  drawdo_native_release(&j);
  return ok;
}
static void drawdo_text_buffers_finish_editor(uint64_t id, const char *method_name) {
  DrawdoNativeEnv j;
  if (!drawdo_native_acquire(&peer, &j))
    return;
  JNIEnv *e = j.e;
  jclass cls = (*e)->GetObjectClass(e, peer.object);
  jmethodID method = cls ? (*e)->GetMethodID(e, cls, method_name, "(J)V") : NULL;
  if (drawdo_native_checked(e) && method) {
    (*e)->CallVoidMethod(e, peer.object, method, (jlong)id);
    drawdo_native_checked(e);
  }
  drawdo_native_release(&j);
}
void drawdo_text_buffers_platform_editor_submit(uint64_t id) { drawdo_text_buffers_finish_editor(id, "submitEditor"); }
void drawdo_text_buffers_platform_editor_close(uint64_t id) { drawdo_text_buffers_finish_editor(id, "cancelEditor"); }

#ifdef TEXT_BUFFERS_TRACE
#include "drawdo_text_buffers_trace.h"
#endif
JNIEXPORT jboolean JNICALL Java_dev_drawdo_textbuffers_TextEditor_timingEnabled(JNIEnv *e,
                                                                                jclass c) {
  (void)e;
  (void)c;
#ifdef TEXT_BUFFERS_TRACE
  return JNI_TRUE;
#else
  return JNI_FALSE;
#endif
}
JNIEXPORT void JNICALL Java_dev_drawdo_textbuffers_TextEditor_trace(JNIEnv *e, jclass c, jint tag,
                                                                    jint stage, jlong ns) {
  (void)e;
  (void)c;
#ifdef TEXT_BUFFERS_TRACE
  drawdo_text_buffers_trace_record((uint32_t)tag, (unsigned)stage, (uint64_t)ns);
#else
  (void)tag;
  (void)stage;
  (void)ns;
#endif
}
