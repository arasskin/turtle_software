#include "accessible_ui/native.h"
#include "native/android.h"
#include <pthread.h>
static native_peer peer;
typedef struct bounds_entry {
  uint64_t id;
  access_rect rect;
} bounds_entry;
/* Latest geometry only. The app never waits for the UI thread to catch up,
 * and the UI thread never queues one snapshot per animation frame. */
static pthread_mutex_t bounds_lock = PTHREAD_MUTEX_INITIALIZER;
static bounds_entry *bounds;
static size_t bounds_count, bounds_capacity;
static bounds_entry *ui_bounds; /* UI thread only; reused between deliveries. */
static size_t ui_capacity;
static jmethodID move_method, schedule_method;
static bool store_bounds(const access_snapshot *s) {
  pthread_mutex_lock(&bounds_lock);
  bool ok = ct_array_reserve(&bounds, &bounds_capacity, s->count, sizeof(*bounds));
  if (ok) {
    for (size_t i = 0; i < s->count; i++)
      bounds[i] = (bounds_entry){s->nodes[i].id, s->nodes[i].bounds};
    bounds_count = s->count;
  }
  pthread_mutex_unlock(&bounds_lock);
  return ok;
}
JNIEXPORT void JNICALL Java_dev_drawdo_accessibleui_Accessibility_install(JNIEnv *e, jobject self) {
  drawdo_native_install(e, &peer, self);
  jclass cls = (*e)->GetObjectClass(e, self);
  move_method = (*e)->GetMethodID(e, cls, "moveBounds", "(JFFFF)V");
  schedule_method = (*e)->GetMethodID(e, cls, "scheduleBounds", "()Z");
  (*e)->DeleteLocalRef(e, cls);
  pthread_mutex_lock(&bounds_lock);
  bounds_count = 0;
  pthread_mutex_unlock(&bounds_lock);
}
JNIEXPORT void JNICALL Java_dev_drawdo_accessibleui_Accessibility_applyBounds(JNIEnv *e,
                                                                            jobject self) {
  if (!move_method)
    return;
  pthread_mutex_lock(&bounds_lock);
  size_t count = bounds_count;
  bool ok = ct_array_reserve(&ui_bounds, &ui_capacity, count, sizeof(*ui_bounds));
  if (ok && count)
    memcpy(ui_bounds, bounds, count * sizeof(*bounds));
  pthread_mutex_unlock(&bounds_lock);
  if (!ok)
    return;
  for (size_t i = 0; i < count; i++) {
    access_rect b = ui_bounds[i].rect;
    (*e)->CallVoidMethod(e, self, move_method, (jlong)ui_bounds[i].id, b.x, b.y, b.w, b.h);
    if ((*e)->ExceptionCheck(e))
      break;
  }
}
bool drawdo_platform_accessibility_bounds(const access_snapshot *s) {
  if (!store_bounds(s))
    return false;
  native_env j;
  if (!drawdo_native_acquire(&peer, &j))
    return false;
  bool ok = schedule_method &&
            (*j.e)->CallBooleanMethod(j.e, peer.object, schedule_method) == JNI_TRUE;
  ok = drawdo_native_checked(j.e) && ok;
  drawdo_native_release(&j);
  return ok;
}
JNIEXPORT jboolean JNICALL Java_dev_drawdo_accessibleui_Accessibility_activate(JNIEnv *e,
                                                                               jclass cls,
                                                                               jlong key,
                                                                               jint action) {
  (void)e;
  (void)cls;
  return drawdo_platform_accessibility_send((uint64_t)key, (unsigned)action);
}
bool drawdo_platform_accessibility_set(const access_snapshot *s) {
  if (s->count > INT32_MAX / 4)
    return false;
  native_env j;
  if (!drawdo_native_acquire(&peer, &j))
    return false;
  JNIEnv *e = j.e;
  jsize count = (jsize)s->count;
  jmethodID method = drawdo_native_method(&j, &peer, "update", "([J[F[I[[B[[B)V");
  jlongArray keys = (*e)->NewLongArray(e, count);
  jfloatArray rects = (*e)->NewFloatArray(e, count * 4);
  jintArray flags = (*e)->NewIntArray(e, count);
  jclass bytes = (*e)->FindClass(e, "[B");
  jobjectArray labels = bytes ? (*e)->NewObjectArray(e, count, bytes, NULL) : NULL;
  jobjectArray values = bytes ? (*e)->NewObjectArray(e, count, bytes, NULL) : NULL;
  bool ok = drawdo_native_checked(e) && method && keys && rects && flags && labels && values;
  for (jsize i = 0; ok && i < count; i++) {
    const access_node *n = &s->nodes[i];
    jlong key = (jlong)n->id;
    jint f = (jint)n->flags;
    jfloat r[] = {n->bounds.x, n->bounds.y, n->bounds.w, n->bounds.h};
    (*e)->SetLongArrayRegion(e, keys, i, 1, &key);
    (*e)->SetIntArrayRegion(e, flags, i, 1, &f);
    (*e)->SetFloatArrayRegion(e, rects, i * 4, 4, r);
    jbyteArray label = drawdo_native_utf8(e, (const char *)s->strings.data + n->label);
    jbyteArray value = drawdo_native_utf8(e, (const char *)s->strings.data + n->value);
    ok = drawdo_native_checked(e) && label && value;
    if (ok) {
      (*e)->SetObjectArrayElement(e, labels, i, label);
      (*e)->SetObjectArrayElement(e, values, i, value);
      ok = drawdo_native_checked(e);
    }
    if (label)
      (*e)->DeleteLocalRef(e, label);
    if (value)
      (*e)->DeleteLocalRef(e, value);
  }
  if (ok)
    ok = store_bounds(s);
  if (ok) {
    (*e)->CallVoidMethod(e, peer.object, method, keys, rects, flags, labels, values);
    ok = drawdo_native_checked(e);
  }
  drawdo_native_release(&j);
  return ok;
}
