#include "notifications/notifications.h"
#include "native/android.h"

/* The Java host binds the activity before starting its native loop and
 * detaches it after the loop stops. No dependency on a particular activity. */
static native_peer peer;

JNIEXPORT void JNICALL Java_dev_drawdo_notifications_MessagingService_bind(
    JNIEnv *env, jclass cls, jobject host) {
  (void)cls;
  if (host)
    native_install(env, &peer, host);
  else if (peer.object) {
    (*env)->DeleteGlobalRef(env, peer.object);
    peer = (native_peer){0};
  }
}

JNIEXPORT void JNICALL Java_dev_drawdo_notifications_MessagingService_registration(
    JNIEnv *env, jclass cls, jstring fid) {
  (void)cls;
  const char *id = fid ? (*env)->GetStringUTFChars(env, fid, NULL) : NULL;
  if (id) {
    notifications_registered(id);
    (*env)->ReleaseStringUTFChars(env, fid, id);
  } else {
    notifications_failed();
  }
}

void notifications_start(bool ask) {
  native_env j;
  if (!native_acquire(&peer, &j))
    return;
  jmethodID start = native_method(&j, &peer, "start", "(Z)V");
  if (native_checked(j.e) && start) {
    (*j.e)->CallVoidMethod(j.e, peer.object, start, (jboolean)ask);
    native_checked(j.e);
  }
  native_release(&j);
}
