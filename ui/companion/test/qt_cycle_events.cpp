#include <QApplication>
#include <QEvent>
#include <QWidget>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

bool QApplication::notify(QObject *receiver, QEvent *event)
{
   typedef bool (*notify_t)(QApplication *, QObject *, QEvent *);
   static notify_t next = reinterpret_cast<notify_t>(
         dlsym(RTLD_NEXT, "_ZN12QApplication6notifyEP7QObjectP6QEvent"));
   const char *path = getenv("RETROARCH_QT_CYCLE_TEST_EVENTS");

   if (path && receiver->isWidgetType()
         && (event->type() == QEvent::Show || event->type() == QEvent::Hide
            || event->type() == QEvent::WindowActivate))
   {
      QWidget *widget = static_cast<QWidget *>(receiver);
      if (widget->isWindow() && (widget->windowTitle() == "RetroArch"
               || widget->objectName() == "coreOptionsDialog"
               || widget->objectName() == "controlsDialog"
               || widget->objectName() == "shaderParamsDialog"))
      {
         FILE *file = fopen(path, "a");
         if (file)
         {
            QByteArray name = widget->windowTitle() == "RetroArch"
               ? QByteArray("main") : widget->objectName().toUtf8();
            fprintf(file, "%s %s\n", event->type() == QEvent::Show ? "show"
                  : event->type() == QEvent::Hide ? "hide" : "activate", name.constData());
            fclose(file);
         }
      }
   }
   return next(this, receiver, event);
}
