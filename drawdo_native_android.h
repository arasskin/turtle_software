#ifndef DRAWDO_NATIVE_ANDROID_H
#define DRAWDO_NATIVE_ANDROID_H
#include <jni.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef struct DrawdoNativePeer {
  JavaVM *vm;
  jobject object;
} DrawdoNativePeer;
typedef struct DrawdoNativeEnv {
  JavaVM *vm;
  JNIEnv *e;
  bool attached, frame;
} DrawdoNativeEnv;
static inline bool drawdo_native_checked(JNIEnv *e) {
  if (!(*e)->ExceptionCheck(e))
    return true;
  (*e)->ExceptionDescribe(e);
  (*e)->ExceptionClear(e);
  return false;
}
/* Install before starting the app loop; dispose after stopping it. */
static inline void drawdo_native_install(JNIEnv *e, DrawdoNativePeer *p, jobject object) {
  if (p->object)
    (*e)->DeleteGlobalRef(e, p->object);
  (*e)->GetJavaVM(e, &p->vm);
  p->object = (*e)->NewGlobalRef(e, object);
}
static inline void drawdo_native_release(DrawdoNativeEnv *j) {
  if (j->frame)
    (*j->e)->PopLocalFrame(j->e, NULL);
  if (j->attached)
    (*j->vm)->DetachCurrentThread(j->vm);
}
static inline bool drawdo_native_acquire(DrawdoNativePeer *p, DrawdoNativeEnv *j) {
  memset(j, 0, sizeof(*j));
  if (!p->object)
    return false;
  j->vm = p->vm;
  if ((*j->vm)->GetEnv(j->vm, (void **)&j->e, JNI_VERSION_1_6) != JNI_OK) {
    if ((*j->vm)->AttachCurrentThread(j->vm, &j->e, NULL) != JNI_OK)
      return false;
    j->attached = true;
  }
  if ((*j->e)->PushLocalFrame(j->e, 16) != JNI_OK) {
    drawdo_native_checked(j->e);
    drawdo_native_release(j);
    return false;
  }
  j->frame = true;
  return true;
}
static inline jmethodID drawdo_native_method(DrawdoNativeEnv *j, DrawdoNativePeer *p, const char *name,
                                      const char *signature) {
  jclass cls = (*j->e)->GetObjectClass(j->e, p->object);
  return cls ? (*j->e)->GetMethodID(j->e, cls, name, signature) : NULL;
}
static inline jbyteArray drawdo_native_utf8(JNIEnv *e, const char *s) {
  size_t n = strlen(s);
  if (n > INT32_MAX)
    return NULL;
  jbyteArray a = (*e)->NewByteArray(e, (jsize)n);
  if (a)
    (*e)->SetByteArrayRegion(e, a, 0, (jsize)n, (const jbyte *)s);
  return a;
}
#endif
