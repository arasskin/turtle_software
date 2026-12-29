#include "haptics/haptics.h"
#include "native/android.h"
static native_peer peer;
JNIEXPORT void JNICALL Java_dev_drawdo_haptics_Haptics_install(JNIEnv *e, jobject self) {
  drawdo_native_install(e, &peer, self);
}
void drawdo_haptic_play(enum haptic_kind kind) {
  native_env j;
  if (!drawdo_native_acquire(&peer, &j))
    return;
  jmethodID method = drawdo_native_method(&j, &peer, "play", "(I)V");
  if (drawdo_native_checked(j.e) && method) {
    (*j.e)->CallVoidMethod(j.e, peer.object, method, (jint)kind);
    drawdo_native_checked(j.e);
  }
  drawdo_native_release(&j);
}
