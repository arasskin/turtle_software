#include "drawdo_notifications.h"
#include "drawdo_native_android.h"

/* The Java host binds the activity before starting its native loop and
 * detaches it after the loop stops. No dependency on a particular activity. */
static DrawdoNativePeer peer;

JNIEXPORT void JNICALL Java_dev_drawdo_notifications_MessagingService_bind(
    JNIEnv *env, jclass cls, jobject host) {
  (void)cls;
  if (host)
    drawdo_native_install(env, &peer, host);
  else if (peer.object) {
    (*env)->DeleteGlobalRef(env, peer.object);
    peer = (DrawdoNativePeer){0};
  }
}

JNIEXPORT void JNICALL Java_dev_drawdo_notifications_MessagingService_registration(
    JNIEnv *env, jclass cls, jstring fid) {
  (void)cls;
  const char *id = fid ? (*env)->GetStringUTFChars(env, fid, NULL) : NULL;
  if (id) {
    drawdo_notifications_registered(id);
    (*env)->ReleaseStringUTFChars(env, fid, id);
  } else {
    drawdo_notifications_failed();
  }
}

void drawdo_notifications_start(bool ask) {
  DrawdoNativeEnv j;
  if (!drawdo_native_acquire(&peer, &j))
    return;
  jmethodID start = drawdo_native_method(&j, &peer, "start", "(Z)V");
  if (drawdo_native_checked(j.e) && start) {
    (*j.e)->CallVoidMethod(j.e, peer.object, start, (jboolean)ask);
    drawdo_native_checked(j.e);
  }
  drawdo_native_release(&j);
}
