#include <QApplication>
#include <QEvent>
#include <QWidget>
#include <QSlider>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

bool QApplication::notify(QObject *receiver, QEvent *event)
{
   typedef bool (*notify_t)(QApplication *, QObject *, QEvent *);
   static notify_t next = reinterpret_cast<notify_t>(
         dlsym(RTLD_NEXT, "_ZN12QApplication6notifyEP7QObjectP6QEvent"));
   const char *path = getenv("RETROARCH_QT_CYCLE_TEST_EVENTS");

   if (path && event->type() == QEvent::KeyPress)
   {
      QKeyEvent *key = static_cast<QKeyEvent*>(event);
      if (key->key() == Qt::Key_F7 || key->key() == Qt::Key_F8)
      {
         QSlider *slider = NULL;
         QDoubleSpinBox *spin = NULL;
         QWidgetList widgets = QApplication::allWidgets();
         int i;
         for (i = 0; i < widgets.size(); i++)
         {
            if (widgets[i]->objectName() == "quickMenuOpacitySlider")
               slider = qobject_cast<QSlider*>(widgets[i]);
            else if (widgets[i]->objectName() == "quickMenuOpacitySpinBox")
               spin = qobject_cast<QDoubleSpinBox*>(widgets[i]);
         }
         if (slider && spin)
         {
            FILE *file;
            bool valid = slider->minimum() == 20 && slider->maximum() == 100
               && spin->minimum() == 0.2 && spin->maximum() == 1.0
               && !slider->toolTip().isEmpty() && !spin->toolTip().isEmpty();
            if (key->key() == Qt::Key_F7)
               slider->setValue(35);
            else
               spin->setValue(0.8);
            valid = valid && slider->value() == (key->key() == Qt::Key_F7 ? 35 : 80)
               && spin->value() == (key->key() == Qt::Key_F7 ? 0.35 : 0.8);
            file = fopen(path, "a");
            if (file)
            {
               fprintf(file, "opacity control %s\n", valid ? "ok" : "failed");
               fclose(file);
            }
         }
         return true;
      }
   }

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
