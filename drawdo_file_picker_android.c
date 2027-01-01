#include "drawdo_file_picker_private.h"
#include "drawdo_native_android.h"
#include <pthread.h>
#include <stdlib.h>

static DrawdoNativePeer peer;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

JNIEXPORT void JNICALL Java_dev_drawdo_filepicker_FilePicker_install(JNIEnv *e, jobject self) {
  pthread_mutex_lock(&mutex);
  drawdo_native_install(e, &peer, self);
  pthread_mutex_unlock(&mutex);
}
JNIEXPORT void JNICALL Java_dev_drawdo_filepicker_FilePicker_uninstall(JNIEnv *e, jobject self) {
  pthread_mutex_lock(&mutex);
  if (peer.object && (*e)->IsSameObject(e, peer.object, self)) {
    (*e)->DeleteGlobalRef(e, peer.object);
    peer.object = NULL;
  }
  pthread_mutex_unlock(&mutex);
}
bool drawdo_file_picker_platform_open(uint64_t id, DrawdoFilePickerKind kind) {
  DrawdoNativeEnv j;
  pthread_mutex_lock(&mutex);
  bool ready = drawdo_native_acquire(&peer, &j);
  jobject object = ready ? (*j.e)->NewLocalRef(j.e, peer.object) : NULL;
  pthread_mutex_unlock(&mutex);
  if (!ready)
    return false;
  jclass cls = object ? (*j.e)->GetObjectClass(j.e, object) : NULL;
  jmethodID method = cls ? (*j.e)->GetMethodID(j.e, cls, "open", "(JI)Z") : NULL;
  bool ok = drawdo_native_checked(j.e) && method;
  if (ok) {
    ok = (*j.e)->CallBooleanMethod(j.e, object, method, (jlong)id, (jint)kind);
    ok = drawdo_native_checked(j.e) && ok;
  }
  drawdo_native_release(&j);
  return ok;
}
static char *drawdo_file_picker_bytes(JNIEnv *e, jbyteArray a) {
  if (!a)
    return NULL;
  jsize n = (*e)->GetArrayLength(e, a);
  char *s = malloc((size_t)n + 1);
  if (s) {
    (*e)->GetByteArrayRegion(e, a, 0, n, (jbyte *)s);
    s[n] = 0;
  }
  return s;
}
JNIEXPORT jboolean JNICALL Java_dev_drawdo_filepicker_FilePicker_complete(
    JNIEnv *e, jobject self, jlong id, jint status, jbyteArray path, jbyteArray name,
    jbyteArray mime, jlong size, jbyteArray error) {
  (void)self;
  char *p = drawdo_file_picker_bytes(e, path), *n = drawdo_file_picker_bytes(e, name), *m = drawdo_file_picker_bytes(e, mime), *message = drawdo_file_picker_bytes(e, error);
  bool ok = drawdo_native_checked(e) && (!path || p) && (!name || n) && (!mime || m) && (!error || message);
  if (ok)
    drawdo_file_picker_finish((uint64_t)id, (DrawdoFilePickerStatus)status, p, n, m,
                  size > 0 ? (uint64_t)size : 0, message);
  else
    drawdo_file_picker_finish((uint64_t)id, FILE_PICKER_ERROR, NULL, NULL, NULL, 0,
                  "Cannot allocate file metadata");
  free(p);
  free(n);
  free(m);
  free(message);
  /* False leaves temporary-file cleanup to Java. */
  return ok;
}
