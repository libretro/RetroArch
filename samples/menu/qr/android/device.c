/* Host only the activity fields used by the production JNI visitors. */
#include "menu/menu_qr.c"
#include "../camera_stub.h"
#include <android/bitmap.h>
#include <jni.h>
#define JNI_EXCEPTION(e)                                                                     \
   do                                                                                        \
   {                                                                                         \
      if ((*e)->ExceptionCheck(e))                                                           \
      {                                                                                      \
         (*e)->ExceptionDescribe(e);                                                         \
         (*e)->ExceptionClear(e);                                                            \
      }                                                                                      \
   } while (0)
static struct activity
{
   jobject clazz;
} act;
static struct android_app
{
   struct activity *activity;
   jmethodID copyQrBitmap, recycleQrBitmap;
} app, *g_android = &app;
/* The test uses the portable codec paths. */
uint64_t cpu_features_get(void)
{
   return 0;
}
#include "qr_android.inc"
JNIEXPORT jint JNICALL Java_QrDeviceTest_write(JNIEnv *env, jobject self, jstring text,
                                               jobject buffer)
{
   size_t n = android_qr_utf8(env, text, session.result.bytes, sizeof(session.result.bytes));
   if (!n ||
       !rqr_encode(&session.grid, &session.work.scratch, session.result.bytes, n, RQR_LOW))
      return 0;
   return menu_qr_png_write((*env)->GetDirectBufferAddress(env, buffer),
                            (*env)->GetDirectBufferCapacity(env, buffer), &session.grid);
}
JNIEXPORT jstring JNICALL Java_QrDeviceTest_scan(JNIEnv *env, jobject self, jobject buffer)
{
   size_t units;
   bool ok = false;
   if (buffer)
      ok = qr_scan_png((*env)->GetDirectBufferAddress(env, buffer),
                       (*env)->GetDirectBufferCapacity(env, buffer));
   else
   {
      jclass c = (*env)->GetObjectClass(env, self);
      jmethodID read = (*env)->GetMethodID(env, c, "read", "()Landroid/graphics/Bitmap;");
      app.activity = &act;
      act.clazz = self;
      app.copyQrBitmap =
          (*env)->GetMethodID(env, c, "copyQrBitmap", "(Landroid/graphics/Bitmap;)[I");
      app.recycleQrBitmap =
          (*env)->GetMethodID(env, c, "recycleQrBitmap", "(Landroid/graphics/Bitmap;)V");
      if (!android_visit_bitmap(env, self, read, qr_scan_view, &ok))
         return NULL;
   }
   if (!ok || !qr_prepare_text())
      return NULL;
   units = qr_android_text();
   return (*env)->NewString(env, session.work.wide, units);
}
