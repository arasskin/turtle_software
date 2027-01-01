#include "drawdo_clipboard.h"
#include "drawdo_text_buffers_text.h"
#include "drawdo_native_android.h"
static DrawdoNativePeer peer;
JNIEXPORT void JNICALL Java_dev_drawdo_clipboard_Clipboard_install(JNIEnv *e, jobject self) {
  drawdo_native_install(e, &peer, self);
}
bool drawdo_clipboard_set(const char *text) {
  if (!text || !drawdo_text_buffers_valid(text, strlen(text)))
    return false;
  DrawdoNativeEnv j;
  if (!drawdo_native_acquire(&peer, &j))
    return false;
  jmethodID method = drawdo_native_method(&j, &peer, "set", "([B)V");
  jbyteArray bytes = drawdo_native_utf8(j.e, text);
  bool ok = drawdo_native_checked(j.e) && method && bytes;
  if (ok) {
    (*j.e)->CallVoidMethod(j.e, peer.object, method, bytes);
    ok = drawdo_native_checked(j.e);
  }
  drawdo_native_release(&j);
  return ok;
}
bool drawdo_clipboard_get(ContainersBytes *out) {
  DrawdoNativeEnv j;
  if (!drawdo_native_acquire(&peer, &j))
    return false;
  jmethodID method = drawdo_native_method(&j, &peer, "get", "()[B");
  jbyteArray bytes = method ? (*j.e)->CallObjectMethod(j.e, peer.object, method) : NULL;
  bool ok = drawdo_native_checked(j.e) && bytes;
  ContainersBytes next = {0};
  if (ok) {
    jsize n = (*j.e)->GetArrayLength(j.e, bytes);
    ok = containers_array_reserve(&next.data, &next.capacity, (size_t)n + 1, 1);
    if (ok) {
      (*j.e)->GetByteArrayRegion(j.e, bytes, 0, n, (jbyte *)next.data);
      next.data[n] = 0;
      next.size = (size_t)n;
      ok = drawdo_native_checked(j.e) && drawdo_text_buffers_valid(containers_bytes_string(&next), next.size);
    }
  }
  if (ok) {
    ContainersBytes old = *out;
    *out = next;
    next = old;
  }
  containers_bytes_free(&next);
  drawdo_native_release(&j);
  return ok;
}
