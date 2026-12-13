#include <QApplication>
#include <QEvent>
#include <QWidget>
#include <QSlider>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QAction>
#include <QMenu>
#include <QContextMenuEvent>
#include <QTimer>
#include <QKeyEvent>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

static QAction *resetAction;
static bool resetMenuSeen;
static bool resetEditMenuSeen;

/* The Reset to Default action is made as its menu opens: armed here,
 * found and triggered on the menu's Show below */
static bool resetArmed;

/* A widget's setting name, asked of its reset menu object (the widgets
 * keep no name of their own) */
static QString setting_name(QWidget *widget)
{
   QString name;
   QObjectList kids = widget->children();
   int i;
   for (i = 0; i < kids.size(); i++)
      if (qstrcmp(kids[i]->metaObject()->className(), "SettingResetMenu") == 0)
      {
         QMetaObject::invokeMethod(kids[i], "settingName",
               Q_RETURN_ARG(QString, name));
         break;
      }
   return name;
}

static bool exercise_reset(QWidget *widget, bool edit)
{
   QWidget *target = widget;
   QContextMenuEvent *event;
   bool result;
   if (!widget)
      return false;
   if (edit && !qobject_cast<QLineEdit*>(widget))
      target = widget->findChild<QLineEdit*>();
   if (!target)
      return false;
   resetMenuSeen = false;
   resetEditMenuSeen = false;
   resetArmed = true;
   event = new QContextMenuEvent(QContextMenuEvent::Mouse, QPoint(1, 1),
         target->mapToGlobal(QPoint(1, 1)));
   QApplication::sendEvent(target, event);
   delete event;
   result = resetMenuSeen && (!edit || resetEditMenuSeen);
   resetArmed = false;
   resetAction = NULL;
   return result;
}

bool QApplication::notify(QObject *receiver, QEvent *event)
{
   typedef bool (*notify_t)(QApplication *, QObject *, QEvent *);
   static notify_t next = reinterpret_cast<notify_t>(
         dlsym(RTLD_NEXT, "_ZN12QApplication6notifyEP7QObjectP6QEvent"));
   const char *path = getenv("RETROARCH_QT_CYCLE_TEST_EVENTS");

   if (resetArmed && event->type() == QEvent::Show)
   {
      QMenu *menu = qobject_cast<QMenu*>(receiver);
      if (menu && (resetAction = menu->findChild<QAction*>("resetToDefaultAction")))
      {
         resetArmed    = false;
         resetMenuSeen = true;
         resetEditMenuSeen = menu->actions().size() > 2;
         QTimer::singleShot(0, resetAction, SLOT(trigger()));
         QTimer::singleShot(20, menu, SLOT(close()));
      }
   }

   if (path && event->type() == QEvent::KeyPress)
   {
      QKeyEvent *key = static_cast<QKeyEvent*>(event);
      if (key->key() == Qt::Key_F9)
      {
         QWidgetList widgets = QApplication::allWidgets();
         QCheckBox *check = NULL;
         QDoubleSpinBox *volume = NULL;
         QDoubleSpinBox *opacity = NULL;
         QLineEdit *username = NULL;
         QLineEdit *directory = NULL;
         QPushButton *directoryButton = NULL;
         QPushButton *menuToggle = NULL;
         QComboBox *videoDriver = NULL;
         QSpinBox *delay = NULL;
         int i;
         bool ok;
         bool checkOk = false, volumeOk = false, usernameOk = false, opacityOk = false;
         bool delayOk = false;
         bool directoryOk = false, driverOk = false, bindOk = false;
         for (i = 0; i < widgets.size(); i++)
         {
            QString name = setting_name(widgets[i]);
            if (name == "menu_scroll_quick" && qobject_cast<QCheckBox*>(widgets[i]))
               check = qobject_cast<QCheckBox*>(widgets[i]);
            else if (name == "audio_volume" && qobject_cast<QDoubleSpinBox*>(widgets[i]))
               volume = qobject_cast<QDoubleSpinBox*>(widgets[i]);
            else if (name == "netplay_nickname" && qobject_cast<QLineEdit*>(widgets[i]))
               username = qobject_cast<QLineEdit*>(widgets[i]);
            else if (name == "menu_scroll_delay" && qobject_cast<QSpinBox*>(widgets[i]))
               delay = qobject_cast<QSpinBox*>(widgets[i]);
            else if (name == "system_directory")
            {
               if (qobject_cast<QLineEdit*>(widgets[i]))
                  directory = qobject_cast<QLineEdit*>(widgets[i]);
               else if (qobject_cast<QPushButton*>(widgets[i]))
                  directoryButton = qobject_cast<QPushButton*>(widgets[i]);
            }
            else if (name == "video_driver" && qobject_cast<QComboBox*>(widgets[i]))
               videoDriver = qobject_cast<QComboBox*>(widgets[i]);
            else if (name == "menu_toggle" && qobject_cast<QPushButton*>(widgets[i]))
               menuToggle = qobject_cast<QPushButton*>(widgets[i]);
            if (widgets[i]->objectName() == "quickMenuOpacitySpinBox")
               opacity = qobject_cast<QDoubleSpinBox*>(widgets[i]);
         }
         ok = check && volume && username && opacity && delay && directory
               && directoryButton && videoDriver && videoDriver->count() > 1 && menuToggle;
         if (ok)
         {
            QString defaultDirectory = directory->text();
            QString defaultBind = menuToggle->text();
            check->setChecked(false);
            volume->setValue(-12.0);
            delay->setValue(12);
            username->setText("test-reset-name");
            QMetaObject::invokeMethod(username, "editingFinished");
            checkOk = exercise_reset(check, false) && check->isChecked();
            volumeOk = exercise_reset(volume, true) && volume->value() == 0.0;
            usernameOk = exercise_reset(username, true) && username->text().isEmpty();
            opacityOk = exercise_reset(opacity, true) && opacity->value() == 1.0;
            delayOk = exercise_reset(delay, true) && delay->value() == 256;
            directory->setText("/tmp/reset-test");
            QMetaObject::invokeMethod(directory, "editingFinished");
            directory->setText("/tmp/unsaved-draft");
            directory->setModified(true);
            directoryOk = exercise_reset(directoryButton, false)
                  && directory->text() == defaultDirectory && !directory->isModified();
            videoDriver->setCurrentIndex(videoDriver->findText("gl") == 0 ? 1 : 0);
            driverOk = exercise_reset(videoDriver, false)
                  && videoDriver->currentText() == "gl";
            QMetaObject::invokeMethod(menuToggle, "clear");
            bindOk = menuToggle->text() != defaultBind
                  && exercise_reset(menuToggle, false) && menuToggle->text() == defaultBind;
            ok = checkOk && volumeOk && usernameOk && opacityOk && delayOk
                  && directoryOk && driverOk && bindOk;
         }
         FILE *file = fopen(path, "a");
         if (file)
         {
            fprintf(file, "settings reset %s check=%d/%d volume=%d/%d username=%d/%d opacity=%d/%d delay=%d/%d directory=%d/%d/%d driver=%d/%d bind=%d/%d\n",
                  ok ? "ok" : "failed", check != NULL, checkOk, volume != NULL,
                  volumeOk, username != NULL, usernameOk, opacity != NULL, opacityOk,
                  delay != NULL, delayOk, directory != NULL, directoryButton != NULL,
                  directoryOk, videoDriver != NULL, driverOk, menuToggle != NULL, bindOk);
            fclose(file);
         }
         return true;
      }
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
