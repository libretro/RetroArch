#include <QAction>
#include <QApplication>
#include <QBitmap>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QColor>
#include <QContextMenuEvent>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QTableWidget>
#include <QHash>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLayout>
#include <QListWidget>
#include <QListWidgetItem>
#include <QTabWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPaintEvent>
#include <QProgressDialog>
#include <QResizeEvent>
#include <QMoveEvent>
#include <QShowEvent>
#include <QScreen>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QStackedLayout>
#include <QAbstractItemView>
#include <QStyle>
#include <QStyleOption>
#include <QMouseEvent>
#include <QTimer>
#include <QWhatsThis>
#include <QWindow>

#include "ui_qt_widgets.h"
#include "ui_qt.h"
#include "ui_qt_float_sync.h"

/* RetroArch-internal headers are included here, OUTSIDE the extern "C"
 * block below.  They self-guard their C declarations with
 * RETRO_BEGIN_DECLS / RETRO_END_DECLS, and several of them transitively
 * include libretro-common/include/retro_atomic.h, which in C++ mode
 * pulls in the C++ <atomic> header.  Templates inside extern "C" are a
 * hard error, so these must live outside the extern "C" block. */
#include "../../config.def.h"
#include "../../command.h"
#include "../../driver.h"
#include "../../core_info.h"
#include "../../file_path_special.h"
#include "../../msg_hash.h"
#include "../../paths.h"
#include "../../tasks/tasks_internal.h"
#include "../../gfx/gfx_thumbnail_results.h"
#include "../../verbosity.h"
#include "../../version.h"
#include "../../version_git.h"
#include "../../gfx/video_display_server.h"
#include "../../gfx/video_driver.h"
#include "../../input/input_driver.h"
#include "../../input/input_remapping.h"
#include "../../network/netplay/netplay.h"
#include "../../playlist.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include "../../menu/menu_entries.h"
#include "../../menu/menu_displaylist.h"
#include "../../menu/menu_cbs.h"
#include "../../menu/menu_setting.h"
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#include "../../menu/menu_shader.h"
#endif
#endif

#ifndef CXX_BUILD
extern "C" {
#endif

#include <math.h>

#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#include <file/archive_file.h>
#include <compat/strl.h>

#ifndef CXX_BUILD
}
#endif

/* Utility window geometry, the shared desktop_menu_*_window rows;
 * honoured when Remember Window Geometry is on. */
static bool qt_dialog_restore_geometry(QDialog *dialog, enum companion_window id)
{
   settings_t *settings = config_get_ptr();
   companion_rect_t r;
   size_t len;
   const char *row = companion_window_row(settings, id, &len);
   if (     !settings->bools.desktop_menu_save_geometry
         || !companion_window_row_parse(row, &r))
      return false;
   dialog->setGeometry(VIDEO_POS_X(r.pos), VIDEO_POS_Y(r.pos),
         (int)VIDEO_SCALE_W(r.dims), (int)VIDEO_SCALE_H(r.dims));
   return true;
}

static void qt_dialog_persist_geometry(QDialog *dialog, enum companion_window id)
{
   settings_t *settings = config_get_ptr();
   companion_rect_t r;
   QRect g;
   size_t len;
   char *row;
   if (     !settings->bools.desktop_menu_save_geometry
         || !dialog->isVisible() || dialog->isMinimized()
         || !(row = companion_window_row(settings, id, &len)))
      return;
   g = dialog->geometry();
   if (g.width() <= 0 || g.height() <= 0)
      return;
   r.pos  = VIDEO_POS_PACK(g.x(), g.y());
   r.dims = VIDEO_SCALE_PACK(g.width(), g.height());
   companion_window_row_format(row, len, &r);
}

/* Replace characters unsafe in URLs / file names with '_' */

/* The hidden-playlist list (desktop_menu_hidden_playlists in
 * retroarch.cfg) is parsed and written by the shared core, in C: Qt's
 * own split() takes its empty-parts flag from Qt::SkipEmptyParts on
 * 5.14+ and QString::SkipEmptyParts before that, and the delimiter iterator
 * drops empty parts on every Qt back to 4. The natives use the same
 * two calls. */
static bool qt_playlist_hidden(const QString &path)
{
   return companion_core_playlist_is_hidden(ui_companion_qt_core(),
         path.toUtf8().constData());
}

static void qt_set_playlist_hidden(const QString &path, bool hidden)
{
   companion_core_playlist_set_hidden(ui_companion_qt_core(),
         path.toUtf8().constData(), hidden);
}

#ifdef HAVE_MENU
static const QRegularExpression decimalsRegex("%.(\\d)f");
static int qt_spinbox_shown(const QSpinBox *box, double value);

/* One per settings widget, and all it keeps is what to reset: the
 * Reset to Default action is made when a menu opens, not per widget
 * (hundreds of them in the settings window), and goes with the menu. */
SettingResetMenu::SettingResetMenu(QWidget *widget, rarch_setting_t *setting,
      rarch_setting_t *second, rarch_setting_t *third) :
   QObject(widget)
   ,m_setting(setting)
   ,m_second(second)
   ,m_third(third)
   ,m_desktopOption(-1)
{
   watch(widget);
}

SettingResetMenu::SettingResetMenu(QWidget *widget,
      enum companion_desktop_option option) :
   QObject(widget)
   ,m_setting(NULL)
   ,m_second(NULL)
   ,m_third(NULL)
   ,m_desktopOption((int)option)
{
   watch(widget);
}

QString SettingResetMenu::settingName() const
{
   return (m_setting && m_setting->name)
      ? QString::fromUtf8(m_setting->name) : QString();
}

void SettingResetMenu::watch(QWidget *target)
{
   QAbstractSpinBox *spin = qobject_cast<QAbstractSpinBox*>(target);
   target->installEventFilter(this);
   if (spin)
   {
      QLineEdit *edit = spin->findChild<QLineEdit*>();
      if (edit)
         edit->installEventFilter(this);
   }
}

bool SettingResetMenu::eventFilter(QObject *watched, QEvent *event)
{
   QContextMenuEvent *context;
   QLineEdit *edit;
   QMenu *menu;
   QAction *action;
   if (event->type() != QEvent::ContextMenu)
      return QObject::eventFilter(watched, event);
   context = static_cast<QContextMenuEvent*>(event);
   edit = qobject_cast<QLineEdit*>(watched);
   menu = edit ? edit->createStandardContextMenu() : new QMenu(widget());
   if (!edit)
      menu->addActions(widget()->actions());
   if (!menu->actions().isEmpty())
      menu->addSeparator();
   /* the menu's child: deleted with it */
   action = menu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET_TO_DEFAULT));
   action->setObjectName("resetToDefaultAction");
   connect(action, SIGNAL(triggered()), this, SLOT(reset()));
   menu->exec(context->globalPos());
   delete menu;
   return true;
}

void SettingResetMenu::reset()
{
   QLineEdit *edit = qobject_cast<QLineEdit*>(widget());
   QAbstractSpinBox *spin = qobject_cast<QAbstractSpinBox*>(widget());
   bool ok;
   if (m_desktopOption >= 0)
   {
      ok = companion_core_desktop_option_reset(
            (enum companion_desktop_option)m_desktopOption);
      if (ok)
         emit desktopReset(m_desktopOption);
   }
   else
   {
      ok = companion_core_setting_reset(m_setting);
      if (m_second)
         ok = companion_core_setting_reset(m_second) && ok;
      if (m_third)
         ok = companion_core_setting_reset(m_third) && ok;
   }
   if (!ok)
   {
      RARCH_WARN("[Companion] Failed to reset setting to default.\n");
      return;
   }
   if (m_desktopOption >= 0)
      return;
   if (spin)
      edit = spin->findChild<QLineEdit*>();
   if (edit)
      edit->setModified(false);
   {
      bool blocked = widget()->blockSignals(true);
      if (QAbstractButton *button = qobject_cast<QAbstractButton*>(widget()))
      {
         if (m_setting->type == ST_BOOL)
            button->setChecked(*m_setting->value.target.boolean);
      }
      if (QGroupBox *group = qobject_cast<QGroupBox*>(widget()))
      {
         if (m_setting->type == ST_BOOL && group->isCheckable())
            group->setChecked(*m_setting->value.target.boolean);
      }
      if (QSpinBox *box = qobject_cast<QSpinBox*>(widget()))
      {
         if (SizeSpinBox *size = qobject_cast<SizeSpinBox*>(box))
            size->syncValue();
         else if (m_setting->type == ST_UINT)
            box->setValue(qt_spinbox_shown(box, setting_uint_get(m_setting)));
         else if (m_setting->type == ST_INT)
            box->setValue(qt_spinbox_shown(box, setting_int_get(m_setting)));
      }
      if (FloatSpinBox *box = qobject_cast<FloatSpinBox*>(widget()))
         box->syncValue();
      if (FloatSlider *slider = qobject_cast<FloatSlider*>(widget()))
         slider->syncValue();
      if (QComboBox *combo = qobject_cast<QComboBox*>(widget()))
      {
         int index = -1;
         if (m_setting->type == ST_UINT)
            index = combo->findData(setting_uint_get(m_setting));
         else if (m_setting->type == ST_STRING || m_setting->type == ST_STRING_OPTIONS)
            index = combo->findText(QString::fromUtf8(m_setting->value.target.string));
         if (index >= 0)
            combo->setCurrentIndex(index);
      }
      widget()->blockSignals(blocked);
   }
   if (m_setting->type == ST_STRING || m_setting->type == ST_STRING_OPTIONS
         || m_setting->type == ST_PATH || m_setting->type == ST_DIR)
   {
      if (edit)
         edit->setText(QString::fromUtf8(m_setting->value.target.string));
   }
   if (BindButton *bind = qobject_cast<BindButton*>(widget()))
      bind->refresh();
   if (RefreshRateControl *rate = qobject_cast<RefreshRateControl*>(widget()))
      rate->resetValue();
   if (UIntRadioButtons *radios = qobject_cast<UIntRadioButtons*>(widget()))
   {
      QButtonGroup *group = radios->findChild<QButtonGroup*>();
      if (group && group->button((int)setting_uint_get(m_setting)))
         group->button((int)setting_uint_get(m_setting))->setChecked(true);
   }
   if (widget()->property("packedSettingColor").toBool())
   {
      QPushButton *button = qobject_cast<QPushButton*>(widget());
      unsigned color = setting_uint_get(m_setting) & 0xFFFFFF;
      if (button)
      {
         button->setText(QString("#%1").arg(color, 6, 16, QChar('0')).toUpper());
         button->setStyleSheet(QString("background-color: #%1;").arg(color, 6, 16, QChar('0')));
      }
   }
   if (m_setting->type == ST_UINT)
      emit integerReset((int)setting_uint_get(m_setting));
   else if (m_setting->type == ST_INT)
      emit integerReset(setting_int_get(m_setting));
   emit settingReset();
   widget()->update();
}

/* Qt shows a plain-text tooltip on one line however long it is - a
 * sublabel paragraph ran the width of a 2560 px desktop. It wraps
 * rich text to a sane width, so tips go in as escaped rich text. */
static inline QString wrapped_tooltip(const char *text)
{
   return QStringLiteral("<qt>") + QString::fromUtf8(text).toHtmlEscaped()
        + QStringLiteral("</qt>");
}

static inline void add_sublabel_and_whats_this(
      QWidget *widget, rarch_setting_t *setting)
{
   char tmp[512];
   tmp[0] = '\0';
   new SettingResetMenu(widget, setting);

   if (menu_cbs_sublabel_for_enum((enum msg_hash_enums)setting->enum_idx,
            (unsigned)setting->type, setting->size, tmp, sizeof(tmp)))
      widget->setToolTip(wrapped_tooltip(tmp));

   msg_hash_get_help_enum((enum msg_hash_enums)setting->enum_idx,
      tmp, sizeof(tmp));

   if (!string_is_equal(tmp, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_INFORMATION_AVAILABLE)))
   {
      QAction *whatsThisAction;
      widget->setWhatsThis(tmp);
      /* text fields keep their own edit menu; Shift+F1 still works */
      if (     qobject_cast<QLineEdit*>(widget)
            || qobject_cast<QAbstractSpinBox*>(widget))
         return;
      whatsThisAction = new QAction(
      msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_WHATS_THIS), widget);

      QObject::connect(whatsThisAction, &QAction::triggered,
            widget, [widget]()
            {
               QWhatsThis::enterWhatsThisMode();
            });

      widget->addAction(whatsThisAction);
      widget->setContextMenuPolicy(Qt::ActionsContextMenu);
   }
}

/* A setting's range is stored as float; converting a float outside
 * int range to int is undefined, and on x86 it produces INT_MIN, which
 * collapses a spin box's range to a single unreachable value. Bounds are
 * therefore clamped in double, where every int is exact, and an
 * unenforced or NaN bound takes the widget's own default. */
static int qt_setting_bound(const rarch_setting_t *setting,
      unsigned flag, double value, int fallback)
{
   if (!(setting->flags & flag) || value != value)
      return fallback;
   if (value >= (double)INT_MAX)
      return INT_MAX;
   if (value <= (double)INT_MIN)
      return INT_MIN;
   return (int)value;
}

/* The most choices a radio-button group lays out. */
#define QT_RADIO_BUTTONS_MAX 256

/* The value a spin box can show for a stored value: the stored value
 * clamped to the box's range. The paint-time resync compares against
 * this, so an out-of-range stored value is shown at the nearest bound
 * once instead of being re-set (and repainted) on every paint. */
static int qt_spinbox_shown(const QSpinBox *box, double value)
{
   if (value >= (double)box->maximum())
      return box->maximum();
   if (value <= (double)box->minimum())
      return box->minimum();
   return (int)value;
}

static inline QString sanitize_ampersand(QString input)
{
   return input.replace("&", "&&");
}

static inline QString form_label(rarch_setting_t *setting)
{
   return QString(sanitize_ampersand(setting->short_description)) + ":";
}

FormLayout::FormLayout(QWidget *parent) : QFormLayout(parent) { }

void FormLayout::addRow(const QString &label, QWidget *field)
{
   SettingResetMenu *menu = field->findChild<SettingResetMenu*>();
   QFormLayout::addRow(label, field);
   if (menu && labelForField(field))
      menu->watch(labelForField(field));
}

void FormLayout::addRow(const QString &label, QLayout *field)
{
   SettingResetMenu *menu = NULL;
   int i;
   for (i = 0; i < field->count() && !menu; i++)
   {
      QWidget *widget = field->itemAt(i)->widget();
      if (widget)
         menu = widget->findChild<SettingResetMenu*>();
   }
   QFormLayout::addRow(label, field);
   if (menu && labelForField(field))
      menu->watch(labelForField(field));
}

void FormLayout::addCheckBox(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(new CheckBox(setting));
}

void FormLayout::addUIntRadioButtons(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(new UIntRadioButtons(setting));
}

void FormLayout::addUIntComboBox(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new UIntComboBox(setting));
}

void FormLayout::addStringComboBox(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new StringComboBox(setting));
}

void FormLayout::addStringLineEdit(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new StringLineEdit(setting));
}

void FormLayout::addPasswordLineEdit(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new PasswordLineEdit(setting));
}

void FormLayout::addUIntSpinBox(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
   {
      /* Small, discrete integer settings with a representation callback
       * are enumerations, not numeric quantities. Use the same labels as
       * RetroArch's menu instead of exposing their internal integer values. */
      if (setting->actions && setting->actions->repr
            && setting->data.number.step == 1.0f
            && (setting->flags & SD_FLAG_ENFORCE_MINRANGE)
            && (setting->flags & SD_FLAG_ENFORCE_MAXRANGE)
            && setting->aux.range.max >= setting->aux.range.min
            && (setting->aux.range.max - setting->aux.range.min) <= 32.0f)
         addRow(form_label(setting), new UIntComboBox(setting,
                  setting->aux.range.min, setting->aux.range.max));
      else
      {
         UIntSpinBox *spinBox = new UIntSpinBox(setting);
         if (setting->enum_idx == MENU_ENUM_LABEL_MENU_SCROLL_DELAY)
            spinBox->setMaximumWidth(150);
         addRow(form_label(setting), spinBox);
      }
   }
}

void FormLayout::addSizeSpinBox(rarch_setting_t *setting, unsigned scale)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new SizeSpinBox(setting, scale));
}

void FormLayout::addFloatSpinBox(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new FloatSpinBox(setting));
}

void FormLayout::addRefreshRateControl(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new RefreshRateControl(setting));
}

void FormLayout::addDirectorySelector(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new DirectorySelector(setting));
}

void FormLayout::addFileSelector(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new FileSelector(setting));
}

void FormLayout::addFloatSliderAndSpinBox(rarch_setting_t *setting)
{
   if (setting && setting->short_description)
      addRow(form_label(setting), new FloatSliderAndSpinBox(setting));
}

void FormLayout::addUIntColorButton(const QString &title,
	msg_hash_enums r, msg_hash_enums g, msg_hash_enums b)
{
   rarch_setting_t   *red = menu_setting_find_enum(r);
   rarch_setting_t *green = menu_setting_find_enum(g);
   rarch_setting_t  *blue = menu_setting_find_enum(b);

   if (red && green && blue)
      addRow(title, new UIntColorButton(red, green, blue));
}

bool FormLayout::addBindButton(rarch_setting_t *setting)
{
   if (!setting || !setting->short_description)
      return false;

   {
      QWidget       *row = new QWidget();
      QHBoxLayout   *box = new QHBoxLayout(row);
      BindButton   *bind = new BindButton(setting);
      QPushButton *reset = new QPushButton(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_BIND_DEFAULT));
      QPushButton *clear = new QPushButton(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CLEAR_SETTING));
      box->setContentsMargins(0, 0, 0, 0);
      box->addWidget(bind, 1);
      box->addWidget(reset);
      box->addWidget(clear);
      reset->setAutoDefault(false);
      clear->setAutoDefault(false);
      connect(reset, SIGNAL(clicked()), bind, SLOT(setDefault()));
      connect(clear, SIGNAL(clicked()), bind, SLOT(clear()));
      addRow(QString(setting->short_description), row);
   }

   return true;
}

SettingsGroup::SettingsGroup(const QString &title, QWidget *parent) :
   QGroupBox(title, parent)
   ,m_layout(new FormLayout(this)) { }

SettingsGroup::SettingsGroup(QWidget *parent) :
   QGroupBox(parent)
   ,m_layout(new FormLayout(this)) { }

void SettingsGroup::addWidget(QWidget *widget) { m_layout->addWidget(widget); }

void SettingsGroup::addRow(QString label, QWidget *widget)
{
   m_layout->addRow(label, widget);
}

void SettingsGroup::addRow(QWidget *widget) { m_layout->addRow(widget); }
void SettingsGroup::addRow(QLayout *layout) { m_layout->addRow(layout); }

void SettingsGroup::addRow(QString label, QLayout *layout)
{
   m_layout->addRow(label, layout);
}

/* Add a path setting as a compact horizontal row. This avoids the wide label
 * column reserved by QFormLayout and gives the editable path more room. */
static void qt_settings_group_add_compact_path(SettingsGroup *group,
      enum msg_hash_enums enum_idx, bool isDirectory)
{
   rarch_setting_t *setting = menu_setting_find_enum(enum_idx);
   QHBoxLayout *row;
   QLabel *textLabel;

   if (!group || !setting || !setting->short_description)
      return;

   /* The setting's own (translated) label, as every other row uses. */
   row       = new QHBoxLayout;
   textLabel = new QLabel(form_label(setting));
   textLabel->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
   row->addWidget(textLabel);
   if (isDirectory)
   {
      DirectorySelector *selector = new DirectorySelector(setting);
      SettingResetMenu *menu = selector->itemAt(0)->widget()->findChild<SettingResetMenu*>();
      menu->watch(textLabel);
      row->addLayout(selector);
   }
   else
   {
      StringLineEdit *edit = new StringLineEdit(setting);
      edit->findChild<SettingResetMenu*>()->watch(textLabel);
      row->addWidget(edit);
   }
   group->addRow(row);
}

void SettingsGroup::addCheckBox(rarch_setting_t *setting)
{
   m_layout->addCheckBox(setting);
}

void SettingsGroup::addDirectorySelector(rarch_setting_t *setting)
{
   m_layout->addDirectorySelector(setting);
}

void SettingsGroup::addFileSelector(rarch_setting_t *setting)
{
   m_layout->addFileSelector(setting);
}

void SettingsGroup::addStringLineEdit(rarch_setting_t *setting)
{
   m_layout->addStringLineEdit(setting);
}

void SettingsGroup::addPasswordLineEdit(rarch_setting_t *setting)
{
   m_layout->addPasswordLineEdit(setting);
}

void SettingsGroup::addStringComboBox(rarch_setting_t *setting)
{
   m_layout->addStringComboBox(setting);
}

void SettingsGroup::addUIntComboBox(rarch_setting_t *setting)
{
   m_layout->addUIntComboBox(setting);
}

void SettingsGroup::addUIntRadioButtons(rarch_setting_t *setting)
{
   m_layout->addUIntRadioButtons(setting);
}

void SettingsGroup::addUIntSpinBox(rarch_setting_t *setting)
{
   m_layout->addUIntSpinBox(setting);
}

void SettingsGroup::addFloatSpinBox(rarch_setting_t *setting)
{
   m_layout->addFloatSpinBox(setting);
}

void SettingsGroup::addRefreshRateControl(rarch_setting_t *setting)
{
   m_layout->addRefreshRateControl(setting);
}

void SettingsGroup::addFloatSliderAndSpinBox(rarch_setting_t *setting)
{
   m_layout->addFloatSliderAndSpinBox(setting);
}

void SettingsGroup::addUIntColorButton(const QString &title,
	msg_hash_enums r, msg_hash_enums g, msg_hash_enums b)
{
   m_layout->addUIntColorButton(title, r, g, b);
}

void SettingsGroup::addBindButton(rarch_setting_t *setting)
{
   m_layout->addBindButton(setting);
}

CheckBox::CheckBox(rarch_setting_t *setting, QWidget *parent) :
   QCheckBox(sanitize_ampersand(setting->short_description), parent)
   ,m_setting(setting)
   ,m_value(setting->value.target.boolean)
{
   QAbstractButton::setChecked(*m_value);

   /* TODO/FIXME only one of these should be necessary */
   connect(this, SIGNAL(toggled(bool)), this, SLOT(onClicked(bool)));
   connect(this, SIGNAL(clicked(bool)), this, SLOT(onClicked(bool)));

   add_sublabel_and_whats_this(this, m_setting);
}

CheckBox::CheckBox(msg_hash_enums enum_idx, QWidget *parent) :
   CheckBox(menu_setting_find_enum(enum_idx), parent)
{
}

void CheckBox::onClicked(bool checked)
{
   *m_value = checked;

   setting_generic_handle_change(m_setting);
}

void CheckBox::paintEvent(QPaintEvent *event)
{
   if (*m_value != QAbstractButton::isChecked())
   {
      blockSignals(true);

      QAbstractButton::setChecked(*m_value);

      blockSignals(false);
   }

   QCheckBox::paintEvent(event);
}

CheckableSettingsGroup::CheckableSettingsGroup(rarch_setting_t *setting, QWidget *parent) :
   SettingsGroup(parent)
   ,m_setting(NULL)
   ,m_value(NULL)
{
   if (setting && setting->short_description)
   {
      m_setting = setting;
      m_value   = setting->value.target.boolean;

      setTitle(setting->short_description);

      setCheckable(true);
      setChecked(*m_value);

      connect(this, SIGNAL(clicked(bool)), this, SLOT(onClicked(bool)));

      add_sublabel_and_whats_this(this, m_setting);
   }
}

CheckableSettingsGroup::CheckableSettingsGroup(msg_hash_enums enum_idx, QWidget *parent) :
   CheckableSettingsGroup(menu_setting_find_enum(enum_idx), parent) { }

void CheckableSettingsGroup::onClicked(bool checked)
{
   if (!m_value)
      return;
   *m_value = checked;

   setting_generic_handle_change(m_setting);
}

void CheckableSettingsGroup::paintEvent(QPaintEvent *event)
{
   if (m_value && *m_value != isChecked())
   {
      blockSignals(true);

      setChecked(*m_value);

      blockSignals(false);
   }

   QGroupBox::paintEvent(event);
}

CheckableIcon::CheckableIcon(msg_hash_enums enum_idx, const QIcon &icon, QWidget *parent) :
   CheckableIcon(menu_setting_find_enum(enum_idx), icon, parent) { }

CheckableIcon::CheckableIcon(rarch_setting_t *setting, const QIcon &icon, QWidget *parent) :
   QToolButton(parent)
   ,m_setting(setting)
   ,m_value(setting->value.target.boolean)
{
   setIcon(icon);

   setCheckable(true);

   QAbstractButton::setChecked(*m_value);

   connect(this, SIGNAL(toggled(bool)), this, SLOT(onToggled(bool)));

   add_sublabel_and_whats_this(this, m_setting);
}

void CheckableIcon::onToggled(bool checked)
{
   *m_value = QAbstractButton::isChecked();

   setting_generic_handle_change(m_setting);

   QAbstractButton::setChecked(checked);
}

void CheckableIcon::paintEvent(QPaintEvent *event)
{
   if (QAbstractButton::isChecked() != *m_value)
   {
      blockSignals(true);

      QAbstractButton::setChecked(*m_value);

      blockSignals(false);
   }
   QToolButton::paintEvent(event);
}

StringLineEdit::StringLineEdit(rarch_setting_t *setting, QWidget *parent) :
   QLineEdit(setting->value.target.string)
   ,m_setting(setting)
   ,m_value(setting->value.target.string)
{
   connect(this, SIGNAL(editingFinished()), this, SLOT(onEditingFinished()));

   add_sublabel_and_whats_this(this, m_setting);
}

void StringLineEdit::onEditingFinished()
{
   strlcpy(m_value, text().toUtf8().data(), m_setting->size);

   setting_generic_handle_change(m_setting);

   setModified(false);
}

void StringLineEdit::syncValue()
{
   setText(QString::fromUtf8(m_value));
   setModified(false);
}

void StringLineEdit::paintEvent(QPaintEvent *event)
{
   if (!isModified() && m_value != text())
   {
      setText(m_value);
      setModified(false);
   }

   QLineEdit::paintEvent(event);
}

PasswordLineEdit::PasswordLineEdit(rarch_setting_t *setting, QWidget *parent) :
   StringLineEdit(setting)
{
   setEchoMode(QLineEdit::Password);
}

StringComboBox::StringComboBox(rarch_setting_t *setting, QWidget *parent) :
   QComboBox(parent)
   ,m_setting(setting)
   ,m_value(setting->value.target.string)
{
   addItems(QString(setting->aux.values).split('|'));

   connect(this, SIGNAL(currentTextChanged(const QString&)), this,
		 SLOT(onCurrentTextChanged(const QString&)));

   add_sublabel_and_whats_this(this, m_setting);
}

void StringComboBox::onCurrentTextChanged(const QString &text)
{
   strlcpy(m_value, text.toUtf8().data(), m_setting->size);

   setting_generic_handle_change(m_setting);
}

void StringComboBox::paintEvent(QPaintEvent *event)
{
   setCurrentText(m_value);
   QComboBox::paintEvent(event);
}

UIntComboBox::UIntComboBox(rarch_setting_t *setting, QWidget *parent) :
   QComboBox(parent)
   ,m_setting(setting)
{
   float min = (setting->flags & SD_FLAG_ENFORCE_MINRANGE) ? setting->aux.range.min : 0.00f;
   float max = (setting->flags & SD_FLAG_ENFORCE_MAXRANGE) ? setting->aux.range.max : 999.00f;

   populate(min, max);

   connect(this, SIGNAL(currentIndexChanged(int)), this, SLOT(onCurrentIndexChanged(int)));

   add_sublabel_and_whats_this(this, m_setting);
}

UIntComboBox::UIntComboBox(rarch_setting_t *setting, double min, double max, QWidget *parent) :
    QComboBox(parent)
   ,m_setting(setting)
{
   populate(min, max);

   connect(this, SIGNAL(currentIndexChanged(int)), this, SLOT(onCurrentIndexChanged(int)));

   add_sublabel_and_whats_this(this, m_setting);
}

void UIntComboBox::populate(double min, double max)
{
   float i;
   unsigned orig_value = setting_uint_get(m_setting);
   float          step = m_setting->data.number.step;
   bool  checked_found = false;
   unsigned      count = 0;

   if (m_setting->actions->repr)
   {
      for (i = min; i <= max; i += step)
      {
         char val_s[NAME_MAX_LENGTH];
         unsigned val = (unsigned)i;
         if (m_setting->enum_idx == MENU_ENUM_LABEL_VIDEO_HW_DECODE
               && !video_driver_hw_decode_offered(val))
            continue;

         setting_uint_set(m_setting, val);

         m_setting->actions->repr(m_setting, val_s, sizeof(val_s));

         m_hash[i] = QString(val_s);

         addItem(m_hash[i], i);

         if (!checked_found && val == orig_value)
         {
            setCurrentIndex(count);
            checked_found = true;
         }
         count++;
      }

      setting_uint_set(m_setting, orig_value);
   }
}

UIntComboBox::UIntComboBox(msg_hash_enums enum_idx, QWidget *parent) :
   UIntComboBox(menu_setting_find_enum(enum_idx), parent)
{
}

UIntComboBox::UIntComboBox(msg_hash_enums enum_idx, double min, double max, QWidget *parent) :
   UIntComboBox(menu_setting_find_enum(enum_idx), min, max, parent) { }

void UIntComboBox::onCurrentIndexChanged(int index)
{
   (void)(index);

   setting_uint_set(m_setting, currentData().toUInt());

   setting_generic_handle_change(m_setting);
}

void UIntComboBox::paintEvent(QPaintEvent *event)
{
   setCurrentText(m_hash.value(setting_uint_get(m_setting)));
   QComboBox::paintEvent(event);
}

UIntSpinBox::UIntSpinBox(rarch_setting_t *setting, QWidget *parent) :
   QSpinBox(parent)
   ,m_setting(setting)
{
   setRange(
         qt_setting_bound(setting, SD_FLAG_ENFORCE_MINRANGE, setting->aux.range.min, 0),
         qt_setting_bound(setting, SD_FLAG_ENFORCE_MAXRANGE, setting->aux.range.max, INT_MAX));

   setSingleStep(setting->data.number.step);
   /* a setting that runs its command on change takes the typed number
    * once it is finished, not each digit on the way */
   setKeyboardTracking(!(setting->flags & SD_FLAG_CMD_APPLY_AUTO));

   connect(this, SIGNAL(valueChanged(int)), this, SLOT(onValueChanged(int)));

   add_sublabel_and_whats_this(this, m_setting);
}

UIntSpinBox::UIntSpinBox(msg_hash_enums enum_idx, QWidget *parent) :
    UIntSpinBox(menu_setting_find_enum(enum_idx), parent) { }

void UIntSpinBox::onValueChanged(int value)
{
   setting_uint_set(m_setting, (unsigned)value);
   setting_generic_handle_change(m_setting);
}

void UIntSpinBox::paintEvent(QPaintEvent *event)
{
   int shown = qt_spinbox_shown(this, (double)setting_uint_get(m_setting));

   if (value() != shown)
   {
      blockSignals(true);

      setValue(shown);

      blockSignals(false);
   }

   QSpinBox::paintEvent(event);
}

SizeSpinBox::SizeSpinBox(rarch_setting_t *setting, unsigned scale, QWidget *parent) :
   QSpinBox(parent)
   ,m_setting(setting)
   ,m_value(setting->value.target.sizet)
   ,m_scale(scale)
{
   setRange(
         qt_setting_bound(setting, SD_FLAG_ENFORCE_MINRANGE,
            (double)setting->aux.range.min / m_scale, 0),
         qt_setting_bound(setting, SD_FLAG_ENFORCE_MAXRANGE,
            (double)setting->aux.range.max / m_scale, INT_MAX));

   setSingleStep(setting->data.number.step / m_scale);

   setValue(*m_value / m_scale);

   connect(this, SIGNAL(valueChanged(int)), this, SLOT(onValueChanged(int)));

   add_sublabel_and_whats_this(this, m_setting);
}

SizeSpinBox::SizeSpinBox(msg_hash_enums enum_idx, unsigned scale, QWidget *parent) :
   SizeSpinBox(menu_setting_find_enum(enum_idx), scale, parent) { }

void SizeSpinBox::syncValue()
{
   setValue(qt_spinbox_shown(this, (double)(*m_value / m_scale)));
}

void SizeSpinBox::onValueChanged(int value)
{
   *m_value = value * m_scale;
   setting_generic_handle_change(m_setting);
}

void SizeSpinBox::paintEvent(QPaintEvent *event)
{
   int shown = qt_spinbox_shown(this, (double)(*m_value / m_scale));

   if (value() != shown)
   {
      blockSignals(true);

      setValue(shown);

      blockSignals(false);
   }

   QSpinBox::paintEvent(event);
}

UIntRadioButton::UIntRadioButton(msg_hash_enums enum_idx, unsigned value, QWidget *parent) :
   QRadioButton(parent)
   ,m_setting(menu_setting_find_enum(enum_idx))
   ,m_value(value)
{
   char val_s[NAME_MAX_LENGTH];
   unsigned orig_value = setting_uint_get(m_setting);

   setting_uint_set(m_setting, value);

   m_setting->actions->repr(m_setting, val_s, sizeof(val_s));

   setting_uint_set(m_setting, orig_value);

   setText(val_s);

   if (m_value == orig_value)
      setChecked(true);

   connect(this, SIGNAL(clicked(bool)), this, SLOT(onClicked(bool)));
   new SettingResetMenu(this, m_setting);
}

UIntRadioButton::UIntRadioButton(const QString &text,
	rarch_setting_t *setting, unsigned value, QWidget *parent) :
   QRadioButton(text, parent)
   ,m_setting(setting)
   ,m_value(value)
{
   connect(this, SIGNAL(clicked(bool)), this, SLOT(onClicked(bool)));
   new SettingResetMenu(this, m_setting);
}

void UIntRadioButton::onClicked(bool)
{
   setting_uint_set(m_setting, m_value);
   setting_generic_handle_change(m_setting);
}

void UIntRadioButton::paintEvent(QPaintEvent *event)
{
   if (setting_uint_get(m_setting) == m_value)
      setChecked(true);
   else
      setChecked(false);

   QRadioButton::paintEvent(event);
}

UIntRadioButtons::UIntRadioButtons(rarch_setting_t *setting, QWidget *parent) :
   QGroupBox(setting->short_description, parent)
   ,m_setting(setting)
   ,m_buttonGroup(new QButtonGroup(this))
{
   QVBoxLayout *layout = new QVBoxLayout(this);
   /* The choices are enumerated in unsigned integers: a float counter
    * stops advancing past 2^24, and a missing or non-positive step
    * would never reach the end. The button id is an int, so the range
    * is bounded to [0, INT_MAX], and at most QT_RADIO_BUTTONS_MAX
    * buttons are made, which also bounds a row with no enforced
    * maximum. */
   unsigned orig_value = setting_uint_get(setting);
   unsigned        min = (unsigned)qt_setting_bound(setting,
         SD_FLAG_ENFORCE_MINRANGE, setting->aux.range.min < 0.0f ? 0.0 : setting->aux.range.min, 0);
   unsigned        max = (unsigned)qt_setting_bound(setting,
         SD_FLAG_ENFORCE_MAXRANGE, setting->aux.range.max < 0.0f ? 0.0 : setting->aux.range.max,
         INT_MAX);
   unsigned       step = 1;
   bool  checked_found = false;

   if (setting->data.number.step >= (float)INT_MAX)
      step = INT_MAX;
   else if (setting->data.number.step >= 1.0f)
      step = (unsigned)setting->data.number.step;

   if (setting->actions->repr && min <= max)
   {
      unsigned i     = min;
      unsigned count = 0;

      for (;;)
      {
         char val_s[NAME_MAX_LENGTH];
         QRadioButton *button = NULL;

         setting_uint_set(setting, i);

         setting->actions->repr(setting, val_s, sizeof(val_s));

         button = new QRadioButton(QString(val_s), this);

         m_buttonGroup->addButton(button, (int)i);

         layout->addWidget(button);

         if (!checked_found && i == orig_value)
         {
            button->setChecked(true);
            checked_found = true;
         }

         if (++count >= QT_RADIO_BUTTONS_MAX || max - i < step)
            break;
         i += step;
      }

      setting_uint_set(setting, orig_value);
   }
   add_sublabel_and_whats_this(this, m_setting);
   {
      SettingResetMenu *menu = findChild<SettingResetMenu*>();
      QList<QAbstractButton*> buttons = m_buttonGroup->buttons();
      int i;
      for (i = 0; i < buttons.size(); i++)
         menu->watch(buttons[i]);
   }
#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
   connect(m_buttonGroup, &QButtonGroup::idClicked, this, &UIntRadioButtons::onButtonClicked);
#else
   connect(m_buttonGroup, SIGNAL(buttonClicked(int)), this, SLOT(onButtonClicked(int)));
#endif
}

UIntRadioButtons::UIntRadioButtons(msg_hash_enums enum_idx, QWidget *parent) :
    UIntRadioButtons(menu_setting_find_enum(enum_idx), parent) { }

void UIntRadioButtons::onButtonClicked(int id)
{
   setting_uint_set(m_setting, (unsigned)id);

   setting_generic_handle_change(m_setting);
}

IntSpinBox::IntSpinBox(rarch_setting_t *setting, QWidget *parent) :
   QSpinBox(parent)
   ,m_setting(setting)
{
   setRange(
         qt_setting_bound(setting, SD_FLAG_ENFORCE_MINRANGE, setting->aux.range.min, INT_MIN),
         qt_setting_bound(setting, SD_FLAG_ENFORCE_MAXRANGE, setting->aux.range.max, INT_MAX));

   setSingleStep(setting->data.number.step);
   setKeyboardTracking(!(setting->flags & SD_FLAG_CMD_APPLY_AUTO));

   connect(this, SIGNAL(valueChanged(int)), this, SLOT(onValueChanged(int)));

   add_sublabel_and_whats_this(this, m_setting);
}

void IntSpinBox::onValueChanged(int value)
{
   setting_int_set(m_setting, value);
   setting_generic_handle_change(m_setting);
}

void IntSpinBox::paintEvent(QPaintEvent *event)
{
   int shown = qt_spinbox_shown(this, (double)setting_int_get(m_setting));

   if (value() != shown)
   {
      blockSignals(true);
      setValue(shown);
      blockSignals(false);
   }

   QSpinBox::paintEvent(event);
}

RefreshRateControl::RefreshRateControl(rarch_setting_t *setting, QWidget *parent) :
   QWidget(parent)
   ,m_setting(setting)
   ,m_slider(new QSlider(Qt::Horizontal, this))
   ,m_spinBox(new QDoubleSpinBox(this))
   ,m_scale(1)
   ,m_synced(*setting->value.target.fraction)
   ,m_dirty(false)
{
   setObjectName("refreshRateControl");
   int i;
   m_slider->setObjectName("refreshRateSlider");
   QPushButton *setButton = new QPushButton(QObject::tr("Set"), this);
   const char *fmt        = setting_float_format(setting);
   /* "%.Nf" - read N directly instead of compiling a regex per widget. */
   int decimals           = (fmt && fmt[0] == '%' && fmt[1] == '.'
         && fmt[2] >= '0' && fmt[2] <= '9' && fmt[3] == 'f')
      ? fmt[2] - '0' : 3;

   for (i = 0; i < decimals; i++)
      m_scale *= 10;
   m_spinBox->setDecimals(decimals);
   m_spinBox->setRange(
         (setting->flags & SD_FLAG_ENFORCE_MINRANGE) ? setting->aux.range.min : 0.0,
         (setting->flags & SD_FLAG_ENFORCE_MAXRANGE) ? setting->aux.range.max : 999.0);
   m_spinBox->setSingleStep(setting->data.number.step > 0.0f ? setting->data.number.step : 0.001f);
   m_spinBox->setValue(*setting->value.target.fraction);

   m_slider->setRange(
         (int)(m_spinBox->minimum() * m_scale),
         (int)(m_spinBox->maximum() * m_scale));
   m_slider->setSingleStep(qMax(1, (int)(m_spinBox->singleStep() * m_scale)));
   m_slider->setPageStep(qMax(1, m_scale / 10));
   m_slider->setValue((int)(m_spinBox->value() * m_scale));

   setButton->setAutoDefault(false);
   QHBoxLayout *layout = new QHBoxLayout(this);
   layout->setContentsMargins(0, 0, 0, 0);
   layout->addWidget(m_slider, 1);
   layout->addWidget(m_spinBox);
   layout->addWidget(setButton);

   connect(m_slider, &QSlider::valueChanged, this, [this](int value)
   {
      m_dirty = true;
      m_spinBox->setValue((double)value / m_scale);
   });
   /* QOverload needs Qt 5.7; the cast resolves the overload on every Qt. */
   connect(m_spinBox,
         static_cast<void (QDoubleSpinBox::*)(double)>(
            &QDoubleSpinBox::valueChanged),
         this, [this](double value)
   {
      m_dirty = true;
      m_slider->setValue((int)(value * m_scale + 0.5));
   });
   connect(setButton, &QPushButton::clicked, this, [this]()
   {
      float refresh_rate = (float)m_spinBox->value();

      /* Use the same driver path as the display-reported action. This also
       * updates settings->floats.video_refresh_rate and emits RetroArch's
       * standard refresh-rate OSD notification. */
      driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, &refresh_rate);
      command_event(CMD_EVENT_VIDEO_SET_BLOCKING_STATE, NULL);
      m_dirty = false;
      if (ui_qt_float_resync(&m_synced,
               *m_setting->value.target.fraction))
         syncValue();
   });

   add_sublabel_and_whats_this(this, setting);
   m_spinBox->setToolTip(toolTip());
   m_slider->setToolTip(toolTip());
   {
      SettingResetMenu *menu = findChild<SettingResetMenu*>();
      menu->watch(m_spinBox);
      menu->watch(m_slider);
   }
}

void RefreshRateControl::resetValue()
{
   m_dirty = false;
   m_synced = *m_setting->value.target.fraction;
   syncValue();
}

void RefreshRateControl::syncValue()
{
   float value = *m_setting->value.target.fraction;

   bool sliderBlocked = m_slider->blockSignals(true);
   bool spinBlocked   = m_spinBox->blockSignals(true);
   m_spinBox->setValue(value);
   m_slider->setValue((int)(value * m_scale + 0.5));
   m_spinBox->blockSignals(spinBlocked);
   m_slider->blockSignals(sliderBlocked);
}

void RefreshRateControl::paintEvent(QPaintEvent *event)
{
   QWidget::paintEvent(event);

   /* The display-reported action updates the same RetroArch setting through
    * the driver. Refresh this staged editor when that happens externally,
    * but never overwrite an uncommitted value being edited here. */
   if (!m_dirty && ui_qt_float_resync(&m_synced,
            *m_setting->value.target.fraction))
      syncValue();
}

FloatSpinBox::FloatSpinBox(msg_hash_enums enum_idx, QWidget *parent) :
    FloatSpinBox(menu_setting_find_enum(enum_idx), parent)
{
}

const QRegularExpression FloatSpinBox::DECIMALS_REGEX = QRegularExpression("%.(\\d)f");

FloatSpinBox::FloatSpinBox(rarch_setting_t *setting, QWidget *parent) :
   QDoubleSpinBox(parent)
   ,m_setting(setting)
   ,m_value(setting->value.target.fraction)
{
   QRegularExpressionMatch match = DECIMALS_REGEX.match(setting_float_format(setting));

   if (match.hasMatch())
      setDecimals(match.captured(1).toInt());

   setMinimum((setting->flags & SD_FLAG_ENFORCE_MINRANGE) ? setting->aux.range.min : 0.00f);
   setMaximum((setting->flags & SD_FLAG_ENFORCE_MAXRANGE) ? setting->aux.range.max :
         999.00f);

   setValue(*m_value);
   m_synced = *m_value;
   setSingleStep(setting->data.number.step);
   /* Commit typed values when the user presses Return or leaves the
    * field: with keyboard tracking off, QAbstractSpinBox emits
    * valueChanged() exactly once at that point (and only if the value
    * changed), instead of once per keystroke. */
   setKeyboardTracking(false);

   connect(this, SIGNAL(valueChanged(double)), this, SLOT(onValueChanged(double)));
   add_sublabel_and_whats_this(this, m_setting);
}

void FloatSpinBox::onValueChanged(double value)
{
   *m_value = (float)value;
   m_synced = *m_value;

   /* Match the internal menu's ordinary float-setting path: update the
    * setting value, then let its generic change handler mark the settings
    * modified and run any descriptor-specific change callback. In
    * particular, do not invoke the separate display-reported refresh-rate
    * action when editing VIDEO_REFRESH_RATE. */
   setting_generic_handle_change(m_setting);
}

void FloatSpinBox::syncValue()
{
   bool blocked = blockSignals(true);
   m_synced = *m_value;
   setValue(*m_value);
   blockSignals(blocked);
}

void FloatSpinBox::paintEvent(QPaintEvent *event)
{
   if (ui_qt_float_resync(&m_synced, *m_value))
   {
      blockSignals(true);

      if (*m_value < minimum() || *m_value > maximum())
      {
         *m_value = m_setting->data.number.initial.fraction;
         m_synced = *m_value;
      }

      setValue(*m_value);

      blockSignals(false);
   }

   QDoubleSpinBox::paintEvent(event);
}

PathButton::PathButton(rarch_setting_t *setting, QWidget *parent) :
   QPushButton("Browse...", parent)
   ,m_setting(setting)
   ,m_value(setting->value.target.string)
   ,m_dir(setting->data.string)
{
   connect(this, SIGNAL(clicked(bool)), this, SLOT(onClicked(bool)));

   add_sublabel_and_whats_this(this, m_setting);
}

QString PathButton::currentPath()
{
   QString current(m_setting->value.target.string);
   if (current.isEmpty())
      current = m_setting->data.string;
   return current;
}

void DirectoryButton::onClicked(bool)
{
   QString dir = QFileDialog::getExistingDirectory(
      this,
      "Choose " + QString(m_setting->short_description) + " Directory",
      currentPath());

   if (!dir.isNull())
   {
      strlcpy(m_setting->value.target.string, QDir::toNativeSeparators(dir).toUtf8().data(), m_setting->size);

      setting_generic_handle_change(m_setting);
   }

   emit changed();
}

void FileButton::onClicked(bool)
{
   QString file = QFileDialog::getOpenFileName(
      this,
      "Choose File",
      currentPath(),
      QString(m_setting->short_description) + " (*." + QString(m_setting->aux.values) + ")");

   if (!file.isNull())
   {
      strlcpy(m_setting->value.target.string, QDir::toNativeSeparators(file).toUtf8().data(), m_setting->size);

      setting_generic_handle_change(m_setting);
   }

   emit changed();
}

DirectorySelector::DirectorySelector(rarch_setting_t *setting, QWidget *parent) :
   QHBoxLayout(parent)
   ,m_lineEdit(new StringLineEdit(setting))
   ,m_button(new DirectoryButton(setting))
{
   addWidget(m_lineEdit);
   addWidget(m_button);

   connect(m_button, SIGNAL(changed()), m_lineEdit, SLOT(update()));
   connect(m_button->findChild<SettingResetMenu*>(), SIGNAL(settingReset()),
         m_lineEdit, SLOT(syncValue()));
}

FileSelector::FileSelector(rarch_setting_t *setting, QWidget *parent) :
   QHBoxLayout(parent)
   ,m_lineEdit(new StringLineEdit(setting))
   ,m_button(new FileButton(setting))

{
   addWidget(m_lineEdit);
   addWidget(m_button);

   connect(m_button, SIGNAL(changed()), m_lineEdit, SLOT(update()));
   connect(m_button->findChild<SettingResetMenu*>(), SIGNAL(settingReset()),
         m_lineEdit, SLOT(syncValue()));
}

FloatSlider::FloatSlider(rarch_setting_t *setting, QWidget *parent) :
   QSlider(Qt::Horizontal, parent)
   ,m_setting(setting)
   ,m_value(setting->value.target.fraction)
   ,m_decimalsRegEx("%.(\\d)f")
{
   QRegularExpressionMatch match = m_decimalsRegEx.match(setting_float_format(setting));

   if (match.hasMatch())
      m_precision = pow(10, match.captured(1).toInt());
   else
      m_precision = 10 * 10 * 10;

   setMinimum((setting->flags & SD_FLAG_ENFORCE_MINRANGE) ? setting->aux.range.min *
         m_precision : 0.00f * m_precision);
   setMaximum((setting->flags & SD_FLAG_ENFORCE_MAXRANGE) ? setting->aux.range.max *
         m_precision : 999.00f * m_precision);

   setSingleStep(setting->data.number.step * m_precision);

   setValue(*m_value * m_precision);
   m_synced = *m_value;

   connect(this, SIGNAL(valueChanged(int)), this, SLOT(onValueChanged(int)));

   add_sublabel_and_whats_this(this, m_setting);
}

void FloatSlider::onValueChanged(int value)
{
   *m_value = (float)value / m_precision;
   m_synced = *m_value;

   setting_generic_handle_change(m_setting);
}

void FloatSlider::syncValue()
{
   bool blocked = blockSignals(true);
   m_synced = *m_value;
   setValue(*m_value * m_precision);
   blockSignals(blocked);
}

void FloatSlider::paintEvent(QPaintEvent *event)
{
   if (ui_qt_float_resync(&m_synced, *m_value))
   {
      blockSignals(true);

      setValue(*m_value * m_precision);

      blockSignals(false);
   }

   QSlider::paintEvent(event);
}

FloatSliderAndSpinBox::FloatSliderAndSpinBox(msg_hash_enums enum_idx, QWidget *parent) :
   FloatSliderAndSpinBox(menu_setting_find_enum(enum_idx), parent)
{
}

FloatSliderAndSpinBox::FloatSliderAndSpinBox(rarch_setting_t *setting, QWidget *parent) :
   QHBoxLayout(parent)
   ,m_slider(new FloatSlider(setting))
   ,m_spinBox(new FloatSpinBox(setting))
{
   addWidget(m_slider);
   addWidget(m_spinBox);

   connect(m_slider, SIGNAL(valueChanged(int)), this, SLOT(onSliderValueChanged(int)));
   connect(m_spinBox, SIGNAL(valueChanged(double)), this, SLOT(onSpinBoxValueChanged(double)));
   connect(m_slider->findChild<SettingResetMenu*>(), SIGNAL(settingReset()),
         m_spinBox, SLOT(syncValue()));
   connect(m_spinBox->findChild<SettingResetMenu*>(), SIGNAL(settingReset()),
         m_slider, SLOT(syncValue()));
}

void FloatSliderAndSpinBox::onSliderValueChanged(int value)
{
   (void)(value);

   m_spinBox->update();
}

void FloatSliderAndSpinBox::onSpinBoxValueChanged(double value)
{
   (void)(value);

   m_slider->update();
}
#endif

/* Qt's keys and RetroArch's, the keypad's apart; shifted symbols go
 * to the key they are on (a US layout's). */
struct bind_qt_key
{
   int qt;
   unsigned rk;
};

static const struct bind_qt_key bind_qt_keys[] = {
   { Qt::Key_Backspace,    RETROK_BACKSPACE },
   { Qt::Key_Tab,          RETROK_TAB },
   { Qt::Key_Backtab,      RETROK_TAB },
   { Qt::Key_Clear,        RETROK_CLEAR },
   { Qt::Key_Return,       RETROK_RETURN },
   { Qt::Key_Enter,        RETROK_RETURN },
   { Qt::Key_Pause,        RETROK_PAUSE },
   { Qt::Key_Escape,       RETROK_ESCAPE },
   { Qt::Key_Space,        RETROK_SPACE },
   { Qt::Key_Exclam,       RETROK_1 },
   { Qt::Key_QuoteDbl,     RETROK_QUOTE },
   { Qt::Key_NumberSign,   RETROK_3 },
   { Qt::Key_Dollar,       RETROK_4 },
   { Qt::Key_Percent,      RETROK_5 },
   { Qt::Key_Ampersand,    RETROK_7 },
   { Qt::Key_Apostrophe,   RETROK_QUOTE },
   { Qt::Key_ParenLeft,    RETROK_9 },
   { Qt::Key_ParenRight,   RETROK_0 },
   { Qt::Key_Asterisk,     RETROK_8 },
   { Qt::Key_Plus,         RETROK_EQUALS },
   { Qt::Key_Comma,        RETROK_COMMA },
   { Qt::Key_Minus,        RETROK_MINUS },
   { Qt::Key_Period,       RETROK_PERIOD },
   { Qt::Key_Slash,        RETROK_SLASH },
   { Qt::Key_Colon,        RETROK_SEMICOLON },
   { Qt::Key_Semicolon,    RETROK_SEMICOLON },
   { Qt::Key_Less,         RETROK_COMMA },
   { Qt::Key_Equal,        RETROK_EQUALS },
   { Qt::Key_Greater,      RETROK_PERIOD },
   { Qt::Key_Question,     RETROK_SLASH },
   { Qt::Key_At,           RETROK_2 },
   { Qt::Key_BracketLeft,  RETROK_LEFTBRACKET },
   { Qt::Key_Backslash,    RETROK_BACKSLASH },
   { Qt::Key_BracketRight, RETROK_RIGHTBRACKET },
   { Qt::Key_AsciiCircum,  RETROK_6 },
   { Qt::Key_Underscore,   RETROK_MINUS },
   { Qt::Key_QuoteLeft,    RETROK_BACKQUOTE },
   { Qt::Key_BraceLeft,    RETROK_LEFTBRACKET },
   { Qt::Key_Bar,          RETROK_BACKSLASH },
   { Qt::Key_BraceRight,   RETROK_RIGHTBRACKET },
   { Qt::Key_AsciiTilde,   RETROK_BACKQUOTE },
   { Qt::Key_Delete,       RETROK_DELETE },
   { Qt::Key_Up,           RETROK_UP },
   { Qt::Key_Down,         RETROK_DOWN },
   { Qt::Key_Right,        RETROK_RIGHT },
   { Qt::Key_Left,         RETROK_LEFT },
   { Qt::Key_Insert,       RETROK_INSERT },
   { Qt::Key_Home,         RETROK_HOME },
   { Qt::Key_End,          RETROK_END },
   { Qt::Key_PageUp,       RETROK_PAGEUP },
   { Qt::Key_PageDown,     RETROK_PAGEDOWN },
   { Qt::Key_NumLock,      RETROK_NUMLOCK },
   { Qt::Key_CapsLock,     RETROK_CAPSLOCK },
   { Qt::Key_ScrollLock,   RETROK_SCROLLOCK },
   { Qt::Key_Shift,        RETROK_LSHIFT },
   { Qt::Key_Control,      RETROK_LCTRL },
   { Qt::Key_Alt,          RETROK_LALT },
   { Qt::Key_AltGr,        RETROK_RALT },
   { Qt::Key_Meta,         RETROK_LSUPER },
   { Qt::Key_Super_L,      RETROK_LSUPER },
   { Qt::Key_Super_R,      RETROK_RSUPER },
   { Qt::Key_Mode_switch,  RETROK_MODE },
   { Qt::Key_Multi_key,    RETROK_COMPOSE },
   { Qt::Key_Help,         RETROK_HELP },
   { Qt::Key_Print,        RETROK_PRINT },
   { Qt::Key_SysReq,       RETROK_SYSREQ },
   { Qt::Key_Menu,         RETROK_MENU },
   { Qt::Key_PowerOff,     RETROK_POWER },
   /* Qt::Key_Undo, by value: older Qt has no name for it */
   { 0x01000123,           RETROK_UNDO }
};

/* the keypad's, numbers or what they do with Num Lock off */
static const struct bind_qt_key bind_qt_keypad[] = {
   { Qt::Key_0,        RETROK_KP0 },
   { Qt::Key_Insert,   RETROK_KP0 },
   { Qt::Key_1,        RETROK_KP1 },
   { Qt::Key_End,      RETROK_KP1 },
   { Qt::Key_2,        RETROK_KP2 },
   { Qt::Key_Down,     RETROK_KP2 },
   { Qt::Key_3,        RETROK_KP3 },
   { Qt::Key_PageDown, RETROK_KP3 },
   { Qt::Key_4,        RETROK_KP4 },
   { Qt::Key_Left,     RETROK_KP4 },
   { Qt::Key_5,        RETROK_KP5 },
   { Qt::Key_Clear,    RETROK_KP5 },
   { Qt::Key_6,        RETROK_KP6 },
   { Qt::Key_Right,    RETROK_KP6 },
   { Qt::Key_7,        RETROK_KP7 },
   { Qt::Key_Home,     RETROK_KP7 },
   { Qt::Key_8,        RETROK_KP8 },
   { Qt::Key_Up,       RETROK_KP8 },
   { Qt::Key_9,        RETROK_KP9 },
   { Qt::Key_PageUp,   RETROK_KP9 },
   { Qt::Key_Period,   RETROK_KP_PERIOD },
   { Qt::Key_Comma,    RETROK_KP_PERIOD },
   { Qt::Key_Delete,   RETROK_KP_PERIOD },
   { Qt::Key_Slash,    RETROK_KP_DIVIDE },
   { Qt::Key_Asterisk, RETROK_KP_MULTIPLY },
   { Qt::Key_Minus,    RETROK_KP_MINUS },
   { Qt::Key_Plus,     RETROK_KP_PLUS },
   { Qt::Key_Enter,    RETROK_KP_ENTER },
   { Qt::Key_Return,   RETROK_KP_ENTER },
   { Qt::Key_Equal,    RETROK_KP_EQUALS }
};

/* A modifier's side, which only the platform's own code tells:
 * macOS' virtual key, a Windows scan code (0x100 extended), an X11 or
 * Wayland key code (evdev's plus 8). */
static unsigned bind_qt_modifier_side(const QKeyEvent *ev)
{
#if defined(__APPLE__)
   switch (ev->nativeVirtualKey())
   {
      case 56: return RETROK_LSHIFT;
      case 60: return RETROK_RSHIFT;
      case 59: return RETROK_LCTRL;
      case 62: return RETROK_RCTRL;
      case 58: return RETROK_LALT;
      case 61: return RETROK_RALT;
      case 55: return RETROK_LMETA;
      case 54: return RETROK_RMETA;
      case 57: return RETROK_CAPSLOCK;
   }
#elif defined(_WIN32)
   switch (ev->nativeScanCode())
   {
      case 0x02A: return RETROK_LSHIFT;
      case 0x036: return RETROK_RSHIFT;
      case 0x01D: return RETROK_LCTRL;
      case 0x11D: return RETROK_RCTRL;
      case 0x038: return RETROK_LALT;
      case 0x138: return RETROK_RALT;
      case 0x15B: return RETROK_LSUPER;
      case 0x15C: return RETROK_RSUPER;
   }
#else
   switch (ev->nativeScanCode())
   {
      case 50:  return RETROK_LSHIFT;
      case 62:  return RETROK_RSHIFT;
      case 37:  return RETROK_LCTRL;
      case 105: return RETROK_RCTRL;
      case 64:  return RETROK_LALT;
      case 108: return RETROK_RALT;
      case 133: return RETROK_LSUPER;
      case 134: return RETROK_RSUPER;
   }
#endif
   return RETROK_UNKNOWN;
}

unsigned qt_bind_key_to_retrok(const QKeyEvent *ev)
{
   size_t i;
   int key = ev->key();
   unsigned rk;

   if ((rk = bind_qt_modifier_side(ev)) != RETROK_UNKNOWN)
      return rk;
   if (ev->modifiers() & Qt::KeypadModifier)
      for (i = 0; i < ARRAY_SIZE(bind_qt_keypad); i++)
         if (bind_qt_keypad[i].qt == key)
            return bind_qt_keypad[i].rk;
   if (key >= Qt::Key_A && key <= Qt::Key_Z)
      return RETROK_a + (key - Qt::Key_A);
   if (key >= Qt::Key_0 && key <= Qt::Key_9)
      return RETROK_0 + (key - Qt::Key_0);
   if (key >= Qt::Key_F1 && key <= Qt::Key_F15)
      return RETROK_F1 + (key - Qt::Key_F1);
   for (i = 0; i < ARRAY_SIZE(bind_qt_keys); i++)
      if (bind_qt_keys[i].qt == key)
         return bind_qt_keys[i].rk;
   return RETROK_UNKNOWN;
}

#ifdef HAVE_MENU
BindButton *BindButton::s_capture     = NULL;
unsigned    BindButton::s_captureWait = 0;
bool        BindButton::s_captureSeen = false;
bool        BindButton::s_captureMenu = false;

BindButton::BindButton(rarch_setting_t *setting, QWidget *parent) :
   QPushButton(parent)
   ,m_setting(setting)
{
   refresh();
   setAutoDefault(false);
   new SettingResetMenu(this, setting);

   connect(this, SIGNAL(clicked(bool)), this, SLOT(onClicked(bool)));
}

BindButton::BindButton(msg_hash_enums enum_idx, QWidget *parent) :
   BindButton(menu_setting_find_enum(enum_idx), parent)
{
}

/* gone mid-capture (the window torn down): nothing more is handed on */
BindButton::~BindButton()
{
   if (s_capture == this)
   {
      s_capture = NULL;
      input_driver_companion_keys_clear();
   }
}

void BindButton::refresh(void)
{
   char val_s[NAME_MAX_LENGTH];
   m_setting->actions->repr(m_setting, val_s, sizeof(val_s));
   setText(val_s);
}

void BindButton::onClicked(bool checked)
{
   (void)(checked);

   if (s_capture)
      return;
   /* The menu runs the capture, so it is shown for it, and hidden
    * again after. */
   s_captureMenu = !(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE);
   if (s_captureMenu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (m_setting->actions->ok(m_setting, 0, false) != 0)
      return;
   s_capture     = this;
   s_captureWait = 0;
   s_captureSeen = false;
   input_driver_companion_keys_clear();
   setText(msg_hash_to_str(MSG_INPUT_BIND_PRESS));
   grabKeyboard();
}

void BindButton::captureEnd(void)
{
   s_capture = NULL;
   releaseKeyboard();
   input_driver_companion_keys_clear();
   if (     s_captureMenu
         && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   refresh();
}

/* The menu's capture is under way on every frame it sets the flag:
 * from the frame after the click, up to its end. One never started
 * (the menu not running) is let go a few frames on. */
void BindButton::captureIterate(void)
{
   if (!s_capture)
      return;
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_IS_BINDING)
      s_captureSeen = true;
   else if (s_captureSeen || ++s_captureWait > 4)
      s_capture->captureEnd();
}

/* While capturing, every key here goes to the capture rather than to
 * the window: no shortcut, focus move or click by keyboard. */
bool BindButton::event(QEvent *event)
{
   if (s_capture == this)
   {
      switch (event->type())
      {
         case QEvent::ShortcutOverride:
            event->accept();
            return true;
         case QEvent::KeyPress:
         case QEvent::KeyRelease:
            {
               QKeyEvent *ev = static_cast<QKeyEvent*>(event);
               if (!ev->isAutoRepeat())
                  input_driver_companion_key(qt_bind_key_to_retrok(ev),
                        event->type() == QEvent::KeyPress);
            }
            return true;
         default:
            break;
      }
   }
   /* a bind set in RetroArch's own menu meanwhile */
   else if (event->type() == QEvent::ActivationChange && isActiveWindow())
      refresh();
   return QPushButton::event(event);
}

void BindButton::setDefault(void)
{
   if (s_capture)
      return;
   m_setting->actions->start(m_setting);
   refresh();
}

void BindButton::clear(void)
{
   if (s_capture)
      return;
   menu_setting_bind_clear(m_setting);
   refresh();
}


ColorButton::ColorButton(rarch_setting_t *red, rarch_setting_t *green, rarch_setting_t *blue, QWidget *parent) :
   QToolButton(parent)
   ,m_red(red)
   ,m_green(green)
   ,m_blue(blue)
   ,m_dialog(new QColorDialog(this))
{
   setMinimumSize(64, 0);
   if (red && green && blue)
   {
      SettingResetMenu *reset = new SettingResetMenu(this, red, green, blue);
      connect(reset, SIGNAL(settingReset()), this, SLOT(syncColor()));
   }

   m_dialog->setOptions(QColorDialog::NoButtons);

   connect(this, SIGNAL(clicked()), m_dialog, SLOT(open()));
   connect(m_dialog, SIGNAL(currentColorChanged(const QColor&)), this, SLOT(onColorChanged(const QColor&)));
}

ColorButton::ColorButton(msg_hash_enums red, msg_hash_enums green, msg_hash_enums blue, QWidget *parent) :
   ColorButton(menu_setting_find_enum(red), menu_setting_find_enum(green), menu_setting_find_enum(blue), parent)
{
}

void ColorButton::syncColor()
{
   bool blocked = m_dialog->blockSignals(true);
   m_dialog->setCurrentColor(color());
   m_dialog->blockSignals(blocked);
}

/* Stolen from Qt Creator's QtColorButton */
void ColorButton::paintEvent(QPaintEvent *event)
{
   const int pixSize = 10;
   const int    corr = 5;
   const QColor frameColor1(0, 0, 0, 26);
   const QColor frameColor2(0, 0, 0, 51);

   QToolButton::paintEvent(event);
   if (!isEnabled())
      return;

   QBrush br(color());

   QPainter p(this);
   QRect r = rect().adjusted(corr, corr, -corr, -corr);
   p.setBrushOrigin((r.width() % pixSize + pixSize) / 2 + corr, (r.height() % pixSize + pixSize) / 2 + corr);
   p.fillRect(r, br);

   p.setPen(frameColor1);
   p.drawRect(r.adjusted(1, 1, -2, -2));
   p.setPen(frameColor2);
   p.drawRect(r.adjusted(0, 0, -1, -1));
}

UIntColorButton::UIntColorButton(msg_hash_enums red,
   msg_hash_enums green, msg_hash_enums blue, QWidget *parent) :
   ColorButton(red, green, blue, parent) { }

UIntColorButton::UIntColorButton(rarch_setting_t *red,
   rarch_setting_t *green, rarch_setting_t *blue, QWidget *parent) :
   ColorButton(red, green, blue, parent) { }

void UIntColorButton::onColorChanged(const QColor &color)
{
   if (color.isValid())
   {
      *m_red->value.target.unsigned_integer   = color.red();
      *m_green->value.target.unsigned_integer = color.green();
      *m_blue->value.target.unsigned_integer  = color.blue();
   }
}

QColor UIntColorButton::color()
{
   return QColor(
      *m_red->value.target.unsigned_integer,
      *m_green->value.target.unsigned_integer,
      *m_blue->value.target.unsigned_integer);
}

FloatColorButton::FloatColorButton(msg_hash_enums red,
   msg_hash_enums green, msg_hash_enums blue, QWidget *parent) :
   ColorButton(red, green, blue, parent) { }

void FloatColorButton::onColorChanged(const QColor &color)
{
   if (color.isValid())
   {
      *m_red->value.target.fraction   = color.red() / 255.0f;
      *m_green->value.target.fraction = color.green() / 255.0f;
      *m_blue->value.target.fraction  = color.blue() / 255.0f;
   }
}

QColor FloatColorButton::color()
{
   return QColor(
      *m_red->value.target.fraction   * 255,
      *m_green->value.target.fraction * 255,
      *m_blue->value.target.fraction  * 255);
}
#endif

FileDropWidget::FileDropWidget(QWidget *parent) :
   QStackedWidget(parent)
{
   setAcceptDrops(true);
}

void FileDropWidget::paintEvent(QPaintEvent *event)
{
   QStyleOption o;
   QPainter p;
   o.initFrom(this);
   p.begin(this);
   style()->drawPrimitive(
      QStyle::PE_Widget, &o, &p, this);
   p.end();

   QWidget::paintEvent(event);
}

void FileDropWidget::keyPressEvent(QKeyEvent *event)
{
   int key = event->key();
   if (   key == Qt::Key_Return
       || key == Qt::Key_Enter)
   {
      event->accept();
      emit enterPressed();
   }
   else if (key == Qt::Key_Delete)
   {
      event->accept();
      emit deletePressed();
   }
   else
      QWidget::keyPressEvent(event);
}

void FileDropWidget::dragEnterEvent(QDragEnterEvent *event)
{
   const QMimeData *data = event->mimeData();

   if (data->hasUrls())
      event->acceptProposedAction();
}

/* Workaround for QTBUG-72844. Without it, you can't drop on this if you
 * first drag over another widget that doesn't accept drops. */
void FileDropWidget::dragMoveEvent(QDragMoveEvent *event)
{
   event->acceptProposedAction();
}

void FileDropWidget::dropEvent(QDropEvent *event)
{
   const QMimeData *data = event->mimeData();

   if (data->hasUrls())
   {
      int i;
      QStringList files;
      QList<QUrl> urls = data->urls();

      for (i = 0; i < urls.count(); i++)
      {
         QString path(urls.at(i).toLocalFile());

         files.append(path);
      }

      emit filesDropped(files);
   }
}

void MainWindow::onFileDropWidgetContextMenuRequested(const QPoint &pos)
{
   QScopedPointer<QMenu> menu;
   QScopedPointer<QAction> downloadThumbnailAction;
   QScopedPointer<QAction> addEntryAction;
   QScopedPointer<QAction> addFilesAction;
   QScopedPointer<QAction> addFolderAction;
   QScopedPointer<QAction> editAction;
   QScopedPointer<QAction> deleteAction;
   QPointer<QAction> selectedAction;
   QPoint                    cursorPos = QCursor::pos();
   PlaylistEntry         currentEntry = getCurrentContentEntry();
   bool                specialPlaylist = currentPlaylistIsSpecial();
   bool                    allPlaylist = currentPlaylistIsAll();
   bool                   actionsAdded = false;

   menu.reset(new QMenu(this));

   if (!specialPlaylist)
   {
      downloadThumbnailAction.reset(new QAction(
               QString(msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_QT_DOWNLOAD_THUMBNAIL)), this));
      menu->addAction(downloadThumbnailAction.data());
   }

   if (!allPlaylist)
   {
      addEntryAction.reset(new QAction(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ADD_ENTRY)), this));
      menu->addAction(addEntryAction.data());

      addFilesAction.reset(new QAction(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ADD_FILES)), this));
      menu->addAction(addFilesAction.data());

      addFolderAction.reset(new QAction(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ADD_FOLDER)), this));
      menu->addAction(addFolderAction.data());

      editAction.reset(new QAction(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_EDIT)), this));
      deleteAction.reset(new QAction(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE)), this));

      if (!currentEntry.path.isEmpty())
      {
         menu->addAction(editAction.data());
         menu->addAction(deleteAction.data());
      }

      actionsAdded = true;
   }

   if (actionsAdded)
      selectedAction = menu->exec(cursorPos);

   if (!selectedAction)
      return;

   if (!specialPlaylist)
   {
      if (selectedAction == downloadThumbnailAction.data())
      {
         PlaylistEntry entry = getCurrentContentEntry();
         QString system = entry.thumbnailSystem;
         QString title  = entry.label;

         if (!title.isEmpty())
         {
            if (m_pendingThumbnailDownloadTypes.isEmpty())
            {
               m_pendingThumbnailDownloadTypes.append(THUMBNAIL_BOXART);
               m_pendingThumbnailDownloadTypes.append(THUMBNAIL_SCREENSHOT);
               m_pendingThumbnailDownloadTypes.append(THUMBNAIL_TITLE);
               m_pendingThumbnailDownloadTypes.append(THUMBNAIL_LOGO);
               m_pendingThumbnailDownloadPath = entry.path;
               downloadThumbnail(system, title);
            }
            else
            {
               showMessageBox(msg_hash_to_str(
			MENU_ENUM_LABEL_VALUE_QT_DOWNLOAD_ALREADY_IN_PROGRESS),
			       MainWindow::MSGBOX_TYPE_ERROR,
			       Qt::ApplicationModal, false);
            }
         }
      }
   }

   if (!allPlaylist)
   {
      if (selectedAction == addFilesAction.data())
      {
         QStringList filePaths = QFileDialog::getOpenFileNames(
               this,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SELECT_FILES));

         if (!filePaths.isEmpty())
            addFilesToPlaylist(filePaths);
      }
      else if (selectedAction == addEntryAction.data())
         addFilesToPlaylist(QStringList());
      else if (selectedAction == addFolderAction.data())
      {
         QString dirPath = QFileDialog::getExistingDirectory(this,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SELECT_FOLDER),
               QString(), QFileDialog::ShowDirsOnly);

         if (!dirPath.isEmpty())
            addFilesToPlaylist(QStringList() << dirPath);
      }
      else if (selectedAction == editAction.data())
      {
         QString selectedDatabase;
         QString selectedName;
         QString selectedPath;
         QHash<QString, QString> selectedCore;
         PlaylistEntryDialog *playlistDialog = playlistEntryDialog();
         QString         currentPlaylistPath = getCurrentPlaylistPath();

         if (!playlistDialog->showDialog(currentEntry))
            return;

         selectedName     = m_playlistEntryDialog->getSelectedName();
         selectedPath     = m_playlistEntryDialog->getSelectedPath();
         selectedCore     = m_playlistEntryDialog->getSelectedCore();
         selectedDatabase = m_playlistEntryDialog->getSelectedDatabase();

         if (selectedCore.isEmpty())
         {
            selectedCore["core_name"] = "DETECT";
            selectedCore["core_path"] = "DETECT";
         }

         if (selectedDatabase.isEmpty())
            selectedDatabase = QFileInfo(currentPlaylistPath).fileName().remove(".lpl");

         currentEntry.label    = selectedName;
         currentEntry.path     = selectedPath;
         currentEntry.coreName = selectedCore.value("core_name");
         currentEntry.corePath = selectedCore.value("core_path");
         currentEntry.dbName   = selectedDatabase;

         if (!updateCurrentPlaylistEntry(currentEntry))
         {
            showMessageBox(msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_QT_COULD_NOT_UPDATE_PLAYLIST_ENTRY),
                  MainWindow::MSGBOX_TYPE_ERROR, Qt::ApplicationModal, false);
            return;
         }
      }
      else if (selectedAction == deleteAction.data())
         deleteCurrentPlaylistItem();
   }
}

/* http://www.informit.com/articles/article.aspx?p=1613548 */

ThumbnailDelegate::ThumbnailDelegate(const GridItem &gridItem, QObject* parent) :
   QStyledItemDelegate(parent), m_style(gridItem) { }

void ThumbnailDelegate::paint(QPainter* painter,
      const QStyleOptionViewItem &option, const QModelIndex& index) const
{
   QStyleOptionViewItem opt = option;
   const QWidget    *widget = opt.widget;
   QStyle            *style = widget->style();
   int              padding = m_style.padding;
   int      text_top_margin = 4; /* Qt seemingly reports -4 the actual line height. */
   int          text_height = painter->fontMetrics().height() + padding + padding;
   QRect               rect = opt.rect;
   QRect           adjusted = rect.adjusted(padding, padding, -padding,
         -text_height + text_top_margin);
   QPixmap           pixmap = index.data(
         PlaylistModel::THUMBNAIL).value<QPixmap>();

   painter->save();

   initStyleOption(&opt, index);

   /* draw the background */
   style->drawPrimitive(QStyle::PE_PanelItemViewItem, &opt, painter, widget);

   /* draw the image */
   if (!pixmap.isNull())
   {
      QPixmap pixmapScaled = pixmap.scaled(adjusted.size(),
            Qt::KeepAspectRatio, Qt::SmoothTransformation);
      style->drawItemPixmap(painter, adjusted,
            Qt::AlignHCenter | m_style.thumbnailVerticalAlignmentFlag,
            pixmapScaled);
   }

   /* draw the text */
   if (!opt.text.isEmpty())
   {
      QPalette::ColorGroup cg = opt.state & QStyle::State_Enabled
         ? QPalette::Normal : QPalette::Disabled;
      QRect textRect          = QRect(rect.x() + padding,
            rect.y() + adjusted.height() - text_top_margin + padding,
            rect.width() - 2 * padding, text_height);
      QString elidedText      = painter->fontMetrics().elidedText(opt.text,
            opt.textElideMode, textRect.width(), Qt::TextShowMnemonic);

      if (cg == QPalette::Normal && !(opt.state & QStyle::State_Active))
         cg = QPalette::Inactive;

      if (opt.state & QStyle::State_Selected)
         painter->setPen(opt.palette.color(cg, QPalette::HighlightedText));
      else
         painter->setPen(opt.palette.color(cg, QPalette::Text));

      painter->setFont(opt.font);
      painter->drawText(textRect, Qt::AlignCenter, elidedText);
   }

   painter->restore();
}

GridView::GridView(QWidget *parent) :
   QAbstractItemView(parent), m_idealHeight(0), m_hashIsDirty(false)
{
   setFocusPolicy(Qt::WheelFocus);
   horizontalScrollBar()->setRange(0, 0);
   verticalScrollBar()->setRange(0, 0);
}

void GridView::setModel(QAbstractItemModel *newModel)
{
   if (model())
      disconnect(model(), SIGNAL(rowsRemoved(QModelIndex, int, int)),
            this, SLOT(rowsRemoved(QModelIndex, int, int)));

   QAbstractItemView::setModel(newModel);

   connect(newModel, SIGNAL(rowsRemoved(QModelIndex, int, int)),
         this, SLOT(rowsRemoved(QModelIndex, int, int)));

   m_hashIsDirty = true;
}

void GridView::setviewMode(ViewMode mode)
{
   m_viewMode = mode;
}

void GridView::calculateRectsIfNecessary() const
{
   int x, y;
   int row, nextX;
   if (!m_hashIsDirty)
      return;

   x                  = m_spacing;
   y                  = m_spacing;
   const int maxWidth = viewport()->width();

   if (m_size + m_spacing * 2 > maxWidth)
   {
      m_rectForRow[0] = QRectF(x, y, m_size, m_size);

      for (row = 1; row < model()->rowCount(); ++row)
      {
         y                 += m_size + m_spacing;
         m_rectForRow[row]  = QRectF(x, y, m_size, m_size);
      }
   }
   else
   {
      switch (m_viewMode)
      {
         case Anchored:
         {
            int columns = (maxWidth - m_spacing) / (m_size + m_spacing);
            if (columns > 0)
            {
               const int actualSpacing = (maxWidth - m_spacing -
                     m_size - (columns - 1) * m_size) / columns;
               for (row = 0; row < model()->rowCount(); ++row)
               {
                  nextX = x + m_size + actualSpacing;
                  if (nextX > maxWidth)
                  {
                     x = m_spacing;
                     y += m_size + m_spacing;
                     nextX = x + m_size + actualSpacing;
                  }
                  m_rectForRow[row] = QRectF(x, y, m_size, m_size);
                  x = nextX;
               }
            }
            break;
         }
         case Centered:
         {
            int columns = (maxWidth - m_spacing) / (m_size + m_spacing);
            if (columns > 0)
            {
               const int actualSpacing = (maxWidth - columns * m_size)
                  / (columns + 1);
               x                       = actualSpacing;

               for (row = 0; row < model()->rowCount(); ++row)
               {
                  nextX = x + m_size + actualSpacing;
                  if (nextX > maxWidth)
                  {
                     x = actualSpacing;
                     y += m_size + m_spacing;
                     nextX = x + m_size + actualSpacing;
                  }
                  m_rectForRow[row] = QRectF(x, y, m_size, m_size);
                  x = nextX;
               }
            }
            break;
         }
         case Simple:
            for (row = 0; row < model()->rowCount(); ++row)
            {
               nextX = x + m_size + m_spacing;
               if (nextX > maxWidth)
               {
                  x = m_spacing;
                  y += m_size + m_spacing;
                  nextX = x + m_size + m_spacing;
               }
               m_rectForRow[row] = QRectF(x, y, m_size, m_size);
               x = nextX;
            }
            break;
         }
   }

   m_idealHeight = y + m_size + m_spacing;
   m_hashIsDirty = false;
   viewport()->update();
}

QRect GridView::visualRect(const QModelIndex &index) const
{
   QRect rect;
   if (index.isValid())
      rect = viewportRectForRow(index.row()).toRect();
   return rect;
}

QRectF GridView::viewportRectForRow(int row) const
{
   QRectF rect;
   calculateRectsIfNecessary();
   rect = m_rectForRow.value(row).toRect();
   if (!rect.isValid())
      return rect;
   return QRectF(
         rect.x() - horizontalScrollBar()->value(),
         rect.y() - verticalScrollBar()->value(),
         rect.width(),
         rect.height());
}

void GridView::scrollTo(const QModelIndex &index, QAbstractItemView::ScrollHint)
{
   QRect viewRect = viewport()->rect();
   QRect itemRect = visualRect(index);

   if (itemRect.left() < viewRect.left())
      horizontalScrollBar()->setValue(horizontalScrollBar()->value()
            + itemRect.left() - viewRect.left());
   else if (itemRect.right() > viewRect.right())
      horizontalScrollBar()->setValue(horizontalScrollBar()->value()
            + ((itemRect.right() - viewRect.right()) < (itemRect.left() - viewRect.left()) ? (itemRect.right() - viewRect.right()) : (itemRect.left() - viewRect.left())));
   if (itemRect.top() < viewRect.top())
      verticalScrollBar()->setValue(verticalScrollBar()->value()
            + itemRect.top() - viewRect.top());
   else if (itemRect.bottom() > viewRect.bottom())
      verticalScrollBar()->setValue(verticalScrollBar()->value()
            + ((itemRect.bottom() - viewRect.bottom()) < (itemRect.top() - viewRect.top()) ? (itemRect.bottom() - viewRect.bottom()) : (itemRect.top() - viewRect.top())));
   viewport()->update();
}

/* TODO: Make this more efficient by changing m_rectForRow for
 * another data structure. Look at how Qt's own views do it. */
QModelIndex GridView::indexAt(const QPoint &point_) const
{
   QPoint point(point_);
   QHash<int, QRectF>::const_iterator i;
   point.rx() += horizontalScrollBar()->value();
   point.ry() += verticalScrollBar()->value();

   calculateRectsIfNecessary();

   i = m_rectForRow.constBegin();

   while (i != m_rectForRow.constEnd())
   {
      if (i.value().contains(point))
         return model()->index(i.key(), 0, rootIndex());
      i++;
   }
   return QModelIndex();
}

void GridView::dataChanged(const QModelIndex &topLeft,
      const QModelIndex &bottomRight, const QVector<int> &roles)
{
   m_hashIsDirty = true;
   QAbstractItemView::dataChanged(topLeft, bottomRight);
}

void GridView::refresh()
{
   m_hashIsDirty = true;
   calculateRectsIfNecessary();
   updateGeometries();
}

void GridView::rowsInserted(const QModelIndex &parent, int start, int end)
{
   QAbstractItemView::rowsInserted(parent, start, end);
   refresh();
}

void GridView::rowsRemoved(const QModelIndex &parent, int start, int end)
{
   refresh();
}

void GridView::setGridSize(const int newSize)
{
   if (newSize != m_size)
   {
      m_size = newSize;
      refresh();
   }
}

/* The item rectangles are cached and only recomputed when the hash is
 * marked dirty. resizeEvent() does that, but a hidden widget receives
 * no resize events: the desktop menu is hidden while content runs, and
 * anything that changes the viewport width in the meantime - window
 * geometry, dock layout, a scroll bar appearing - leaves the cached
 * rectangles describing a width the viewport no longer has. They are
 * then reused on the next paint, and the grid stays misaligned until
 * something else happens to call refresh().
 *
 * Recompute whenever the view becomes visible again, so the layout is
 * always derived from the viewport it is actually being drawn into. */
void GridView::showEvent(QShowEvent *event)
{
   QAbstractItemView::showEvent(event);
   refresh();
}

void GridView::resizeEvent(QResizeEvent*)
{
   refresh();
}

void GridView::reset()
{
   m_visibleIndexes.clear();
   QAbstractItemView::reset();
   refresh();
}

QModelIndex GridView::moveCursor(QAbstractItemView::CursorAction cursorAction,
      Qt::KeyboardModifiers)
{
   QModelIndex index = currentIndex();
   if (index.isValid())
   {
      if (     (cursorAction == MoveLeft  && index.row() > 0)
            || (cursorAction == MoveRight && index.row() + 1 < model()->rowCount()))
      {
         const int offset = (cursorAction == MoveLeft ? -1 : 1);
         index = model()->index(index.row() + offset, index.column(), index.parent());
      }
      else if ((cursorAction == MoveUp   && index.row() > 0)
            || (cursorAction == MoveDown && index.row() + 1 < model()->rowCount()))
      {
         const int offset = ((m_size + m_spacing) * (cursorAction == MoveUp ? -1 : 1));
         QRect rect = viewportRectForRow(index.row()).toRect();
         QPoint point(rect.center().x(), rect.center().y() + offset);
         index = indexAt(point);
      }
   }
   return index;
}

int GridView::horizontalOffset() const
{
   return horizontalScrollBar()->value();
}

int GridView::verticalOffset() const
{
   return verticalScrollBar()->value();
}

void GridView::scrollContentsBy(int dx, int dy)
{
   scrollDirtyRegion(dx, dy);
   viewport()->scroll(dx, dy);
   emit(visibleItemsChangedMaybe());
}

/* TODO: Maybe add a way to get the previous/next visible indexes. */
QVector<QModelIndex> GridView::visibleIndexes() const {
   return m_visibleIndexes;
}

void GridView::setSelection(const QRect &rect,
      QFlags<QItemSelectionModel::SelectionFlag> flags)
{
   QRect rectangle;
   QHash<int, QRectF>::const_iterator i;
   int firstRow = model()->rowCount();
   int lastRow  = -1;

   calculateRectsIfNecessary();

   rectangle    = rect.translated(horizontalScrollBar()->value(),
         verticalScrollBar()->value()).normalized();

   i = m_rectForRow.constBegin();

   while (i != m_rectForRow.constEnd())
   {
      if (i.value().intersects(rectangle))
      {
         firstRow = firstRow < i.key() ? firstRow : i.key();
         lastRow = lastRow > i.key() ? lastRow : i.key();
      }
      i++;
   }
   if (firstRow != model()->rowCount() && lastRow != -1)
   {
      QItemSelection selection(model()->index(
               firstRow, 0, rootIndex()),
            model()->index(lastRow, 0, rootIndex()));
      selectionModel()->select(selection, flags);
   }
   else
   {
      QModelIndex invalid;
      QItemSelection selection(invalid, invalid);
      selectionModel()->select(selection, flags);
   }
}

QRegion GridView::visualRegionForSelection(const QItemSelection &selection) const
{
   int i;
   QRegion region;
   QItemSelectionRange range;

   for (i = 0; i < selection.size(); i++)
   {
      range = selection.at(i);
      int row;
      for (row = range.top(); row <= range.bottom(); row++)
      {
         int column;
         for (column = range.left(); column < range.right(); column++)
         {
            QModelIndex index = model()->index(row, column, rootIndex());
            region += visualRect(index);
         }
      }
   }

   return region;
}

void GridView::paintEvent(QPaintEvent*)
{
   QPainter painter(viewport());
   int row;

   painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
   m_visibleIndexes.clear();

   for (row = 0; row < model()->rowCount(rootIndex()); ++row)
   {
      QModelIndex index = model()->index(row, 0, rootIndex());
      QRectF rect = viewportRectForRow(row);
#if (QT_VERSION > QT_VERSION_CHECK(6, 0, 0))
      QStyleOptionViewItem option;
      initViewItemOption(&option);
#else
      QStyleOptionViewItem option = viewOptions();
#endif

      if (    !rect.isValid()
            || rect.bottom() < 0
            || rect.y() > viewport()->height())
         continue;

      m_visibleIndexes.append(index);
      option.rect = rect.toRect();

      if (selectionModel()->isSelected(index))
         option.state |= QStyle::State_Selected;

      if (currentIndex() == index)
         option.state |= QStyle::State_HasFocus;

      itemDelegate()->paint(&painter, option, index);
   }
}

void GridView::updateGeometries()
{
   const int RowHeight = m_size + m_spacing;

   QAbstractItemView::updateGeometries();

   verticalScrollBar()->setSingleStep(RowHeight);
   verticalScrollBar()->setPageStep(viewport()->height());
   verticalScrollBar()->setRange(0, ((0) > (m_idealHeight - viewport()->height()) ? (0) : (m_idealHeight - viewport()->height())));

   horizontalScrollBar()->setPageStep(viewport()->width());
   horizontalScrollBar()->setRange(0, ((0) > (RowHeight - viewport()->width()) ? (0) : (RowHeight - viewport()->width())));

   emit(visibleItemsChangedMaybe());
}

QString GridView::getLayout() const
{
   switch (m_viewMode)
   {
      case Simple:
         return QString("simple");
      case Anchored:
         return QString("anchored");
      case Centered:
      default:
         break;
   }

   return QString("centered");
}

void GridView::setLayout(QString layout)
{
   if (layout == QLatin1String("anchored"))
      m_viewMode = Anchored;
   else if (layout == QLatin1String("centered"))
      m_viewMode = Centered;
   else if (layout == QLatin1String("fixed"))
      m_viewMode = Simple;
}

int GridView::getSpacing() const
{
   return m_spacing;
}

void GridView::setSpacing(const int spacing) { m_spacing = spacing; }

GridItem::GridItem(QWidget* parent) : QWidget(parent)
, thumbnailVerticalAlignmentFlag(Qt::AlignBottom)
, padding(11) { }

int GridItem::getPadding() const { return padding; }
void GridItem::setPadding(const int value) { padding = value; }

QString GridItem::getThumbnailVerticalAlign() const
{
   switch (thumbnailVerticalAlignmentFlag)
   {
      case Qt::AlignTop:
         return QString("top");
      case Qt::AlignVCenter:
         return QString("center");
      case Qt::AlignBottom:
      default:
         break;
   }

   return QString("bottom");
}

void GridItem::setThumbnailVerticalAlign(const QString valign)
{
   if (valign == QLatin1String("top"))
      thumbnailVerticalAlignmentFlag = Qt::AlignTop;
   else if (valign == QLatin1String("center"))
      thumbnailVerticalAlignmentFlag = Qt::AlignVCenter;
   else if (valign == QLatin1String("bottom"))
      thumbnailVerticalAlignmentFlag = Qt::AlignBottom;
}

#if defined(_MSC_VER) && !defined(_XBOX) && (_MSC_VER >= 1500 && _MSC_VER < 1900)
/* https://support.microsoft.com/en-us/kb/980263 */
#pragma execution_character_set("utf-8")
#endif

static inline bool comp_string_lower(const QString &lhs, const QString &rhs)
{
   return lhs.toLower() < rhs.toLower();
}

static inline bool comp_hash_ui_display_name_key_lower(const QHash<QString,
		QString> &lhs, const QHash<QString, QString> &rhs)
{
   return    lhs.value("ui_display_name").toLower()
	   < rhs.value("ui_display_name").toLower();
}

PlaylistEntryDialog::PlaylistEntryDialog(MainWindow *mainwindow, QWidget *parent) :
   QDialog(parent)
   ,m_mainwindow(mainwindow)
   ,m_nameLineEdit(new QLineEdit(this))
   ,m_pathLineEdit(new QLineEdit(this))
   ,m_extensionsLineEdit(new QLineEdit(this))
   ,m_coreComboBox(new QComboBox(this))
   ,m_databaseComboBox(new QComboBox(this))
   ,m_extensionArchiveCheckBox(new QCheckBox(
            msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_PLAYLIST_ENTRY_FILTER_INSIDE_ARCHIVES),
            this))
{
   QFormLayout *form                = new QFormLayout();
   QDialogButtonBox *buttonBox      = new QDialogButtonBox(
         QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
   QVBoxLayout *databaseVBoxLayout  = new QVBoxLayout();
   QHBoxLayout *pathHBoxLayout      = new QHBoxLayout();
   QHBoxLayout *extensionHBoxLayout = new QHBoxLayout();
   QLabel *databaseLabel            = new QLabel(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_FOR_THUMBNAILS), this);
   QToolButton *pathPushButton      = new QToolButton(this);

   pathPushButton->setText(QString("..."));

   pathHBoxLayout->addWidget(m_pathLineEdit);
   pathHBoxLayout->addWidget(pathPushButton);

   databaseVBoxLayout->addWidget(m_databaseComboBox);
   databaseVBoxLayout->addWidget(databaseLabel);

   extensionHBoxLayout->addWidget(m_extensionsLineEdit);
   extensionHBoxLayout->addWidget(m_extensionArchiveCheckBox);

   m_extensionsLineEdit->setPlaceholderText(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_PLAYLIST_ENTRY_EXTENSIONS_PLACEHOLDER));

   /* Ensure placeholder text is completely visible. */
   m_extensionsLineEdit->setMinimumWidth(QFontMetrics(
            m_extensionsLineEdit->font()).boundingRect(
            m_extensionsLineEdit->placeholderText()).width()
          + m_extensionsLineEdit->frameSize().width());

   setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_PLAYLIST_ENTRY));

   form->setFormAlignment(Qt::AlignCenter);
   form->setLabelAlignment(Qt::AlignCenter);

   setLayout(new QVBoxLayout(this));

   connect(buttonBox, SIGNAL(accepted()), this, SLOT(accept()));
   connect(buttonBox, SIGNAL(rejected()), this, SLOT(reject()));

   connect(this, SIGNAL(accepted()), this, SLOT(onAccepted()));
   connect(this, SIGNAL(rejected()), this, SLOT(onRejected()));

   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_PLAYLIST_ENTRY_NAME), m_nameLineEdit);
   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_PLAYLIST_ENTRY_PATH), pathHBoxLayout);
   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_PLAYLIST_ENTRY_CORE), m_coreComboBox);
   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_PLAYLIST_ENTRY_DATABASE), databaseVBoxLayout);
   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_PLAYLIST_ENTRY_EXTENSIONS), extensionHBoxLayout);

   qobject_cast<QVBoxLayout*>(layout())->addLayout(form);
   layout()->addItem(new QSpacerItem(20, 20, QSizePolicy::Minimum, QSizePolicy::Expanding));
   layout()->addWidget(buttonBox);

   connect(pathPushButton, SIGNAL(clicked()), this, SLOT(onPathClicked()));
}

bool PlaylistEntryDialog::filterInArchive()
{
   return m_extensionArchiveCheckBox->isChecked();
}

void PlaylistEntryDialog::onPathClicked()
{
   QString filePath = QFileDialog::getOpenFileName(this);

   if (filePath.isEmpty())
      return;

   m_pathLineEdit->setText(filePath);
}

void PlaylistEntryDialog::loadPlaylistOptions()
{
   unsigned i, j;
   core_info_list_t *core_info_list = NULL;

   m_nameLineEdit->clear();
   m_pathLineEdit->clear();
   m_coreComboBox->clear();
   m_databaseComboBox->clear();

   m_coreComboBox->addItem(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_SELECTION_ASK));
   m_databaseComboBox->addItem(
           QString("<")
         + msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE)
         + ">",
         QFileInfo(m_mainwindow->getCurrentPlaylistPath()).fileName().remove(".lpl"));

   core_info_get_list(&core_info_list);

   if (core_info_list && core_info_list->count > 0)
   {
      QVector<QHash<QString, QString> > allCores;
      QStringList allDatabases;

      for (i = 0; i < core_info_list->count; i++)
      {
         QString ui_display_name;
         QHash<QString, QString> hash;
         const core_info_t *core = &core_info_list->list[i];
         QStringList databases   = QString(core->databases).split('|');

         hash["core_name"]         = core->core_name;
         hash["core_display_name"] = core->display_name;
         hash["core_path"]         = core->path;
         hash["core_databases"]    = core->databases;

         ui_display_name           = hash.value("core_name");

         if (ui_display_name.isEmpty())
            ui_display_name        = hash.value("core_display_name");
         if (ui_display_name.isEmpty())
            ui_display_name        = QFileInfo(
                  hash.value("core_path")).fileName();

         if (ui_display_name.isEmpty())
            continue;

         hash["ui_display_name"] = ui_display_name;

         for (j = 0; static_cast<int>(j) < databases.count(); j++)
         {
            QString database = databases.at(static_cast<int>(j));

            if (database.isEmpty())
               continue;

            if (!allDatabases.contains(database))
               allDatabases.append(database);
         }

         if (!allCores.contains(hash))
            allCores.append(hash);
      }

      std::sort(allCores.begin(), allCores.end(), comp_hash_ui_display_name_key_lower);
      std::sort(allDatabases.begin(), allDatabases.end(), comp_string_lower);

      for (j = 0; static_cast<int>(j) < allCores.count(); j++)
      {
         const QHash<QString, QString> &hash = allCores.at(static_cast<int>(j));

         m_coreComboBox->addItem(hash.value("ui_display_name"), QVariant::fromValue(hash));
      }

      for (j = 0; static_cast<int>(j) < allDatabases.count(); j++)
      {
         QString database = allDatabases.at(static_cast<int>(j));
         m_databaseComboBox->addItem(database, database);
      }
   }
}

bool PlaylistEntryDialog::nameFieldEnabled()
{
   return m_nameLineEdit->isEnabled();
}

void PlaylistEntryDialog::setEntryValues(
      const PlaylistEntry &entry)
{
   QString db;
   const QString &coreName = entry.coreName;
   int foundDB = 0;
   int i       = 0;

   loadPlaylistOptions();

   if (entry.path.isEmpty())
   {
      m_nameLineEdit->setText(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FIELD_MULTIPLE));
      m_pathLineEdit->setText(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FIELD_MULTIPLE));
      m_nameLineEdit->setEnabled(false);
      m_pathLineEdit->setEnabled(false);
   }
   else
   {
      m_nameLineEdit->setText(entry.label);
      m_pathLineEdit->setText(entry.path);
      m_nameLineEdit->setEnabled(true);
      m_pathLineEdit->setEnabled(true);
   }

   for (i = 0; i < m_coreComboBox->count(); i++)
   {
      const QHash<QString, QString> hash =
         m_coreComboBox->itemData(i,
               Qt::UserRole).value<QHash<QString, QString> >();

      if (hash.isEmpty() || coreName.isEmpty())
         continue;

      if (hash.value("core_name") == coreName)
      {
         m_coreComboBox->setCurrentIndex(i);
         break;
      }
   }

   db = entry.dbName;

   if (!db.isEmpty())
   {
      foundDB = m_databaseComboBox->findText(db);

      if (foundDB >= 0)
         m_databaseComboBox->setCurrentIndex(foundDB);
   }
}

const QHash<QString, QString> PlaylistEntryDialog::getSelectedCore()
{
   return m_coreComboBox->currentData(
         Qt::UserRole).value<QHash<QString, QString> >();
}

const QString PlaylistEntryDialog::getSelectedName()
{
   return m_nameLineEdit->text();
}

const QString PlaylistEntryDialog::getSelectedPath()
{
   return m_pathLineEdit->text();
}

const QString PlaylistEntryDialog::getSelectedDatabase()
{
   return m_databaseComboBox->currentData(Qt::UserRole).toString();
}

const QStringList PlaylistEntryDialog::getSelectedExtensions()
{
   QStringList list;
   QString text = m_extensionsLineEdit->text();

   /* Otherwise it would create a QStringList with a single blank entry... */
   if (!text.isEmpty())
      list   = text.split(' ');
   return list;
}

void PlaylistEntryDialog::onAccepted() { }
void PlaylistEntryDialog::onRejected() { }
void PlaylistEntryDialog::hideDialog() { reject(); }

bool PlaylistEntryDialog::showDialog(const PlaylistEntry &entry)
{
   loadPlaylistOptions();
   setEntryValues(entry);
   return (exec() == QDialog::Accepted);
}

ShortcutsDialog::ShortcutsDialog(QWidget *parent) :
   QDialog(parent)
   ,m_table(new QTableWidget(0, 2, this))
   ,m_help(new QLabel(this))
   ,m_edit(new QLineEdit(this))
{
   QHBoxLayout *row     = new QHBoxLayout();
   QPushButton *apply   = new QPushButton("Apply", this);
   QPushButton *close   = new QPushButton("Close", this);
   QVBoxLayout *layout  = new QVBoxLayout();
   QStringList headers;

   setWindowTitle(QString(msg_hash_to_str(
         MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CONTROLLER_SHORTCUTS)).remove('&'));
   headers << "Shortcut" << "As written";
   m_table->setHorizontalHeaderLabels(headers);
   m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
   m_table->setSelectionMode(QAbstractItemView::SingleSelection);
   m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
   m_table->horizontalHeader()->setStretchLastSection(true);
   m_table->verticalHeader()->hide();
   m_help->setWordWrap(true);
   apply->setDefault(true);

   row->addWidget(m_edit, 1);
   row->addWidget(apply);
   row->addWidget(close);
   layout->addWidget(m_table, 1);
   layout->addWidget(m_help);
   layout->addLayout(row);
   setLayout(layout);
   resize(640, 420);

   connect(m_table, SIGNAL(itemSelectionChanged()), this, SLOT(onRowChanged()));
   connect(m_edit, SIGNAL(returnPressed()), this, SLOT(onApply()));
   connect(apply, SIGNAL(clicked()), this, SLOT(onApply()));
   connect(close, SIGNAL(clicked()), this, SLOT(hide()));
}

void ShortcutsDialog::fill(int keep)
{
   companion_core_t *core = ui_companion_qt_core();
   size_t i, n            = companion_core_shortcut_count(core);
   char label[64], text[512];

   m_table->blockSignals(true);
   m_table->setRowCount((int)n);
   for (i = 0; i < n; i++)
   {
      m_table->setItem((int)i, 0, new QTableWidgetItem(QString::fromUtf8(
                  companion_core_shortcut_label(core, i, label, sizeof(label)))));
      m_table->setItem((int)i, 1, new QTableWidgetItem(QString::fromUtf8(
                  companion_core_shortcut_get(core, i, text, sizeof(text)))));
   }
   m_table->blockSignals(false);
   if (keep >= 0 && keep < (int)n)
      m_table->selectRow(keep);
   onRowChanged();
}

void ShortcutsDialog::onRowChanged()
{
   companion_core_t *core = ui_companion_qt_core();
   int row                = m_table->currentRow();
   char text[512], help[2048];
   if (row < 0)
      return;
   m_edit->setText(QString::fromUtf8(companion_core_shortcut_get(core,
               (size_t)row, text, sizeof(text))));
   m_help->setText(QString::fromUtf8(companion_core_shortcut_help(core,
               companion_core_shortcut_is_macro(core, (size_t)row),
               help, sizeof(help))));
}

void ShortcutsDialog::onApply()
{
   int row       = m_table->currentRow();
   QByteArray in = m_edit->text().toUtf8();
   if (row < 0 || !companion_core_shortcut_set(ui_companion_qt_core(),
            (size_t)row, in.constData()))
   {
      QApplication::beep();
      return;
   }
   fill(row);
}

void ShortcutsDialog::showDialog()
{
   fill(0);
   show();
   raise();
   activateWindow();
}

CoreInfoDialog::CoreInfoDialog(MainWindow *mainwindow, QWidget *parent) :
   QDialog(parent)
   ,m_formLayout(new QFormLayout())
   ,m_mainwindow(mainwindow)
{
   QDialogButtonBox *buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok);

   connect(buttonBox, SIGNAL(accepted()), this, SLOT(accept()));
   connect(buttonBox, SIGNAL(rejected()), this, SLOT(reject()));

   setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFORMATION));

   m_formLayout->setFormAlignment(Qt::AlignCenter);
   m_formLayout->setLabelAlignment(Qt::AlignCenter);

   setLayout(new QVBoxLayout());

   qobject_cast<QVBoxLayout*>(layout())->addLayout(m_formLayout);
   layout()->addItem(new QSpacerItem(20, 20, QSizePolicy::Minimum, QSizePolicy::Expanding));
   layout()->addWidget(buttonBox);
}

void CoreInfoDialog::showCoreInfo()
{
   int i, row;
   int row_count = m_formLayout->rowCount();
   QVector<QHash<QString, QString> > info_list
                 = m_mainwindow->getCoreInfo();

   if (row_count > 0)
   {
      for (row = 0; row < row_count; row++)
      {
#if (QT_VERSION >= QT_VERSION_CHECK(5, 8, 0))
         /* removeRow() and takeRow() was only added in 5.8! */
         m_formLayout->removeRow(0);
#else
         /* something is buggy here...
          * sometimes items appear duplicated, and other times not */
         QLayoutItem *item = m_formLayout->itemAt(0);
         QWidget        *w = NULL;

         if (item)
         {
            w = item->widget();

            if (w)
            {
               QWidget *label = m_formLayout->labelForField(w);

               if (label)
                  delete label;

               m_formLayout->removeWidget(w);

               delete w;
            }
         }
#endif
      }
   }

   if (info_list.count() == 0)
      return;

   for (i = 0; i < info_list.count(); i++)
   {
      const QHash<QString, QString> &line = info_list.at(i);
      QLabel                       *label = new QLabel(line.value("key"));
      CoreInfoLabel                *value = new CoreInfoLabel(line.value("value"));
      QString                  labelStyle = line.value("label_style");
      QString                  valueStyle = line.value("value_style");

      if (!labelStyle.isEmpty())
         label->setStyleSheet(labelStyle);

      if (!valueStyle.isEmpty())
         value->setStyleSheet(valueStyle);

      m_formLayout->addRow(label, value);
   }

   show();
}

QIcon qt_settings_category_icon(const QString &iconName)
{
   settings_t *settings = config_get_ptr();
   return qt_monochrome_icon(QString(settings->paths.directory_assets)
         + "/xmb/monochrome/png/" + iconName + ".png");
}

QIcon qt_monochrome_icon(const QString &path)
{
   QPixmap pixmap       = QPixmap(path);
   QLabel dummyColor;
   QColor color;

   if (pixmap.isNull())
      return QIcon();

   QRect source = pixmap.rect();
   if (source.width() > 48 && source.height() > 48)
      source.adjust(24, 24, -24, -24);

   dummyColor.setObjectName("iconColor");
   dummyColor.ensurePolished();
   color = dummyColor.palette().color(QPalette::WindowText);

   {
      QPixmap colored(source.size());
      colored.fill(Qt::transparent);
      QPainter painter(&colored);
      painter.drawPixmap(QPoint(0, 0), pixmap, source);
      painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
      painter.fillRect(colored.rect(), color);
      painter.end();
      return QIcon(colored);
   }
}

#ifdef HAVE_MENU

/* stolen from Qt Creator */
class SmartScrollArea : public QScrollArea
{
public:
   explicit SmartScrollArea(QWidget *parent) :
      QScrollArea(parent)
   {
      setFrameStyle(QFrame::NoFrame | QFrame::Plain);
      viewport()->setAutoFillBackground(false);
      setWidgetResizable(true);
   }
private:
   void resizeEvent(QResizeEvent *event) final
   {
      QWidget *inner = widget();

      if (inner)
      {
         int              fw = frameWidth() * 2;
         QSize     innerSize = event->size() - QSize(fw, fw);
         QSize innerSizeHint = inner->minimumSizeHint();

         /* Widget wants to be bigger than available space */
         if (innerSizeHint.height() > innerSize.height())
         {
            innerSize.setWidth(innerSize.width() - scrollBarWidth());
            innerSize.setHeight(innerSizeHint.height());
         }
         inner->resize(innerSize);
      }
      QScrollArea::resizeEvent(event);
   }

   QSize minimumSizeHint() const final
   {
      static const int max_min_width  = 250;
      static const int max_min_height = 250;
      QWidget *inner                  = widget();

      if (inner)
      {
         int        fw                = frameWidth() * 2;
         QSize minSize                = inner->minimumSizeHint();

         minSize                     += QSize(fw, fw);
         minSize                     += QSize(scrollBarWidth(), 0);
         minSize.setWidth(((minSize.width()) < (max_min_width) ? (minSize.width()) : (max_min_width)));
         minSize.setHeight(((minSize.height()) < (max_min_height) ? (minSize.height()) : (max_min_height)));
         return minSize;
      }
      return QSize(0, 0);
   }

   bool event(QEvent *event) final
   {
      if (event->type() == QEvent::LayoutRequest)
         updateGeometry();
      return QScrollArea::event(event);
   }

   int scrollBarWidth() const
   {
      SmartScrollArea *that = const_cast<SmartScrollArea *>(this);
      QWidgetList list = that->scrollBarWidgets(Qt::AlignRight);
      if (list.isEmpty())
         return 0;
      return list.first()->sizeHint().width();
   }
};

class QtDisplayListCategory : public OptionsCategory
{
public:
   QtDisplayListCategory(msg_hash_enums title, const QString &icon,
         enum menu_displaylist_ctl_state state, QObject *parent = nullptr)
      : OptionsCategory(parent), m_state(state)
   {
      setDisplayName(title);
      setCategoryIcon(icon);
   }

   QVector<OptionsPage*> pages()
   {
      QVector<OptionsPage*> result;
      result << new SimplePage(m_state, this);
      return result;
   }

private:
   enum menu_displaylist_ctl_state m_state;
};

ViewOptionsDialog::ViewOptionsDialog(MainWindow *mainwindow,
      QWidget *parent) :
   QDialog(mainwindow)
   ,m_optionsList(new QListWidget(this))
   ,m_optionsStack(new QStackedLayout)
   ,m_categoryPagesWidget(new QWidget(this))
   ,m_headerLabel(new QLabel(m_categoryPagesWidget))
   ,m_currentCategoryIndex(-1)
{
   QGridLayout        *layout = new QGridLayout(this);
   /* Header label with large font and a bit of spacing
    * (align with group boxes) */
   QFont      headerLabelFont = m_headerLabel->font();
   const int        pointSize = headerLabelFont.pointSize();
   QHBoxLayout *headerHLayout = new QHBoxLayout;
   const int       leftMargin = QApplication::style()->pixelMetric(
         QStyle::PM_LayoutLeftMargin);

#if (QT_VERSION > QT_VERSION_CHECK(6, 0, 0))
   m_optionsStack->setContentsMargins(0, 0, 0, 0);
#else
   m_optionsStack->setMargin(0);
#endif

   headerLabelFont.setBold(true);

   /* Paranoia: Should a font be set in pixels... */
   if (pointSize > 0)
      headerLabelFont.setPointSize(pointSize + 2);

   m_headerLabel->setFont(headerLabelFont);

   headerHLayout->addSpacerItem(new QSpacerItem(leftMargin, 0,
            QSizePolicy::Fixed, QSizePolicy::Ignored));
   headerHLayout->addWidget(m_headerLabel);

   addCategory(new DriversCategory(this));
   addCategory(new VideoCategory(this));
   addCategory(new AudioCategory(this));
   addCategory(new InputCategory(this));
   addCategory(new LatencyCategory(this));
   addCategory(new QtDisplayListCategory(
         MENU_ENUM_LABEL_VALUE_ACCESSIBILITY_SETTINGS, "menu_accessibility",
         DISPLAYLIST_ACCESSIBILITY_SETTINGS_LIST, this));
   addCategory(new QtDisplayListCategory(
         MENU_ENUM_LABEL_VALUE_POWER_MANAGEMENT_SETTINGS, "menu_power",
         DISPLAYLIST_POWER_MANAGEMENT_SETTINGS_LIST, this));
   addCategory(new CoreCategory(this));
   addCategory(new ConfigurationCategory(this));
   addCategory(new SavingCategory(this));
   addCategory(new LoggingCategory(this));
   addCategory(new FrameThrottleCategory(this));
   addCategory(new RecordingCategory(this));
   addCategory(new OnscreenDisplayCategory(this));
   addCategory(new UserInterfaceCategory(mainwindow, this));
   addCategory(new AIServiceCategory(this));
#ifdef HAVE_CHEEVOS
   addCategory(new AchievementsCategory(this));
#endif
#if defined(HAVE_NETWORKING) && defined(HAVE_WIFI)
   addCategory(new QtDisplayListCategory(
         MENU_ENUM_LABEL_VALUE_WIFI_SETTINGS, "menu_network",
         DISPLAYLIST_WIFI_SETTINGS_LIST, this));
#endif
#ifdef HAVE_NETWORKING
   /* Netplay and updater settings do not exist in a build without
    * networking; NetplayPage constructs CheckBoxes straight from the
    * setting lookups, which are NULL then (crashed the offscreen
    * companion test's --disable-networking build at startup). */
   addCategory(new NetworkCategory(this));
#endif
#ifdef HAVE_MIST
   addCategory(new QtDisplayListCategory(
         MENU_ENUM_LABEL_VALUE_STEAM_SETTINGS, "menu_steam",
         DISPLAYLIST_STEAM_SETTINGS_LIST, this));
#endif
   addCategory(new PlaylistsCategory(this));
   addCategory(new UserCategory(this));
   addCategory(new DirectoryCategory(this));
   addCategory(new InformationCategory(this));

   /* The category list is also embedded in the Content Browser dock.
    * Let it use the available width there instead of sizing it only to
    * the longest category label. */
   m_optionsList->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);

   setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_TITLE));

   QVBoxLayout *categoryPagesLayout = new QVBoxLayout(m_categoryPagesWidget);
   categoryPagesLayout->setContentsMargins(0, 0, 0, 0);
   categoryPagesLayout->addLayout(headerHLayout);
   categoryPagesLayout->addLayout(m_optionsStack);

   layout->addWidget(m_optionsList, 0, 0);
   layout->addWidget(m_categoryPagesWidget, 0, 1);

   connect(m_optionsList, SIGNAL(currentRowChanged(int)),
         this, SLOT(loadCategory(int)));
   connect(m_optionsList, SIGNAL(currentTextChanged(const QString&)),
         m_headerLabel, SLOT(setText(const QString&)));
   m_optionsList->setContextMenuPolicy(Qt::CustomContextMenu);
   connect(m_optionsList, SIGNAL(customContextMenuRequested(QPoint)), this,
         SLOT(onCategoryContextMenuRequested(QPoint)));

   connect(this, SIGNAL(rejected()), this, SLOT(onRejected()));
   if (m_optionsList->count() > 0)
      m_optionsList->setCurrentRow(0);
}

#ifdef HAVE_MENU
QListWidget *ViewOptionsDialog::categoryListWidget() const
{
   return m_optionsList;
}

QWidget *ViewOptionsDialog::categoryPagesWidget() const
{
   return m_categoryPagesWidget;
}

void ViewOptionsDialog::loadCategory(int index)
{
   if (index < 0 || index >= m_categoryList.size())
      return;
   if (m_currentCategoryIndex >= 0
         && m_currentCategoryIndex < m_categoryList.size())
      m_categoryList.at(m_currentCategoryIndex)->apply();
   m_currentCategoryIndex = index;
   m_optionsStack->setCurrentIndex(index);
   m_categoryList.at(index)->load();
}

void ViewOptionsDialog::applyCurrentCategory()
{
   if (m_currentCategoryIndex >= 0
         && m_currentCategoryIndex < m_categoryList.size())
      m_categoryList.at(m_currentCategoryIndex)->apply();
}

QString ViewOptionsDialog::shortcutId(int categoryIndex, int pageIndex) const
{
   QString iconName;
   int duplicate = 0;
   int i;

   if (categoryIndex < 0 || categoryIndex >= m_categoryList.size())
      return QString();

   iconName = m_categoryList.at(categoryIndex)->categoryIconName();
   for (i = 0; i < categoryIndex; i++)
      if (m_categoryList.at(i)->categoryIconName() == iconName)
         duplicate++;

   if (pageIndex < 0 || pageIndex >= m_categoryList.at(categoryIndex)->pages().size())
      pageIndex = 0;

   return iconName + QLatin1Char('.') + QString::number(duplicate)
      + QLatin1Char('.') + QString::number(pageIndex);
}

static bool qt_settings_shortcut_parse_id(const QString &id,
      QString *iconName, int *duplicate, int *pageIndex)
{
   QStringList parts = id.split(QLatin1Char('.'));
   bool okDuplicate = false;
   bool okPage = false;

   if (parts.size() != 3)
      return false;

   *duplicate = parts.at(1).toInt(&okDuplicate);
   *pageIndex = parts.at(2).toInt(&okPage);
   *iconName = parts.at(0);
   return okDuplicate && okPage && !iconName->isEmpty()
      && *duplicate >= 0 && *pageIndex >= 0;
}

static int qt_settings_shortcut_category_index(
      const QVector<OptionsCategory*> &categories, const QString &iconName,
      int duplicate)
{
   int seen = 0;
   int i;
   for (i = 0; i < categories.size(); i++)
      if (categories.at(i)->categoryIconName() == iconName)
      {
         if (seen == duplicate)
            return i;
         seen++;
      }
   return -1;
}

QString ViewOptionsDialog::shortcutLabel(const QString &id) const
{
   QString iconName;
   int duplicate;
   int pageIndex;
   int categoryIndex;
   OptionsCategory *category;
   QVector<OptionsPage*> pages;

   if (!qt_settings_shortcut_parse_id(id, &iconName, &duplicate, &pageIndex))
      return QString();
   categoryIndex = qt_settings_shortcut_category_index(
         m_categoryList, iconName, duplicate);
   if (categoryIndex < 0)
      return QString();
   category = m_categoryList.at(categoryIndex);
   pages = category->pages();
   if (pageIndex >= pages.size())
      return QString();
   if (pages.size() > 1)
      return category->displayName() + QStringLiteral(": ")
         + pages.at(pageIndex)->displayName();
   return category->displayName();
}

QIcon ViewOptionsDialog::shortcutIcon(const QString &id) const
{
   QString iconName;
   int duplicate;
   int pageIndex;
   int categoryIndex;
   if (!qt_settings_shortcut_parse_id(id, &iconName, &duplicate, &pageIndex))
      return QIcon();
   categoryIndex = qt_settings_shortcut_category_index(
         m_categoryList, iconName, duplicate);
   if (categoryIndex < 0 || !m_optionsList->item(categoryIndex))
      return QIcon();
   {
      QIcon source = m_optionsList->item(categoryIndex)->icon();
      QPixmap pixmap = source.pixmap(QSize(32, 32));
      return pixmap.isNull() ? source : QIcon(pixmap);
   }
}

void ViewOptionsDialog::activateShortcut(const QString &id)
{
   QString iconName;
   int duplicate;
   int pageIndex;
   int categoryIndex;
   QTabWidget *tabs;

   if (!qt_settings_shortcut_parse_id(id, &iconName, &duplicate, &pageIndex))
      return;
   categoryIndex = qt_settings_shortcut_category_index(
         m_categoryList, iconName, duplicate);
   if (categoryIndex < 0)
      return;

   if (m_optionsList->currentRow() != categoryIndex)
      m_optionsList->setCurrentRow(categoryIndex);
   else
      loadCategory(categoryIndex);
   tabs = qobject_cast<QTabWidget*>(m_optionsStack->widget(categoryIndex));
   if (tabs && pageIndex < tabs->count())
      tabs->setCurrentIndex(pageIndex);
}

void ViewOptionsDialog::onCategoryContextMenuRequested(const QPoint &pos)
{
   QListWidgetItem *item = m_optionsList->itemAt(pos);
   int row;
   QTabWidget *tabs;
   int pageIndex = 0;
   QMenu menu(this);
   QAction *pinAction;

   if (!item)
      return;
   row = m_optionsList->row(item);
   m_optionsList->setCurrentRow(row);
   tabs = qobject_cast<QTabWidget*>(m_optionsStack->widget(row));
   if (tabs)
      pageIndex = tabs->currentIndex();

   pinAction = menu.addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS_PIN));
   if (menu.exec(m_optionsList->mapToGlobal(pos)) == pinAction)
      emit pinShortcutRequested(shortcutId(row, pageIndex));
}
#endif

QIcon getIcon(OptionsCategory *category)
{
   return qt_settings_category_icon(category->categoryIconName());
}

void ViewOptionsDialog::addCategory(OptionsCategory *category)
{
   QTabWidget *tabWidget = new QTabWidget();

   m_categoryList.append(category);

   for (OptionsPage* page : category->pages())
   {
      SmartScrollArea *scrollArea = new SmartScrollArea(this);
      QWidget             *widget = page->widget();

      scrollArea->setWidget(widget);
      widget->setAutoFillBackground(false);
      tabWidget->addTab(scrollArea, page->displayName());
   }

#if (QT_VERSION >= QT_VERSION_CHECK(5, 4, 0))
   tabWidget->setTabBarAutoHide(true);
#else
   /* TODO remove the tabBar's space */
   if (tabWidget->count() < 2)
      tabWidget->tabBar()->hide();
#endif
   m_optionsList->addItem(
         new QListWidgetItem(getIcon(category),
            category->displayName()));
   m_optionsStack->addWidget(tabWidget);
}

void ViewOptionsDialog::repaintIcons()
{
   unsigned i;
   size_t list_size = (size_t)m_categoryList.size();

   for (i = 0; i < list_size; i++)
      m_optionsList->item(i)->setIcon(getIcon(m_categoryList.at(i)));
}
#else
ViewOptionsDialog::ViewOptionsDialog(MainWindow *mainwindow, QWidget *parent) :
   QDialog(mainwindow)
   , m_viewOptionsWidget(new ViewOptionsWidget(mainwindow))
{
   QVBoxLayout         *layout = new QVBoxLayout;
   QDialogButtonBox *buttonBox = new QDialogButtonBox(
         QDialogButtonBox::Ok | QDialogButtonBox::Cancel);

   connect(buttonBox, SIGNAL(accepted()), this, SLOT(accept()));
   connect(buttonBox, SIGNAL(rejected()), this, SLOT(reject()));

   connect(this, SIGNAL(accepted()), m_viewOptionsWidget, SLOT(onAccepted()));
   connect(this, SIGNAL(rejected()), m_viewOptionsWidget, SLOT(onRejected()));

   setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_TITLE));

   layout->setContentsMargins(0, 0, 0, 0);

   layout->addWidget(m_viewOptionsWidget);
   layout->addWidget(buttonBox);

   setLayout(layout);
}
#endif

void ViewOptionsDialog::showDialog()
{
#ifdef HAVE_MENU
   loadCategory(m_optionsList->currentRow());
#else
   m_viewOptionsWidget->loadViewOptions();
#endif
   if (!isVisible())
      restoreGeometry();
   show();
   activateWindow();
}

void ViewOptionsDialog::persistGeometry()
{
   settings_t *settings = config_get_ptr();
   QRect g;
   if (!settings->bools.desktop_menu_save_geometry || !isVisible() || isMinimized())
      return;
   g = geometry();
   if (g.width() <= 0 || g.height() <= 0)
      return;
   snprintf(settings->arrays.desktop_menu_options_window,
         sizeof(settings->arrays.desktop_menu_options_window), "%d,%d,%d,%d",
         g.x() < 0 ? 0 : g.x(), g.y() < 0 ? 0 : g.y(), g.width(), g.height());
}

void ViewOptionsDialog::restoreGeometry()
{
   settings_t *settings = config_get_ptr();
   int x = 0, y = 0, w = 0, h = 0;
   if (!settings->bools.desktop_menu_save_geometry)
      return;
   if (sscanf(settings->arrays.desktop_menu_options_window, "%d,%d,%d,%d",
            &x, &y, &w, &h) != 4)
      return;
   if (w <= 0 || h <= 0 || w > 32767 || h > 32767 || x < 0 || y < 0)
      return;
   setGeometry(x, y, w, h);
}

void ViewOptionsDialog::resizeEvent(QResizeEvent *event)
{
   QDialog::resizeEvent(event);
   persistGeometry();
}

void ViewOptionsDialog::moveEvent(QMoveEvent *event)
{
   QDialog::moveEvent(event);
   persistGeometry();
}

void ViewOptionsDialog::hideDialog() { reject(); }

void ViewOptionsDialog::onRejected()
{
#ifdef HAVE_MENU
   unsigned i;
   size_t list_size = (size_t)m_categoryList.size();
   for (i = 0; i < list_size; i++)
      m_categoryList.at(i)->apply();
#endif
}

ViewOptionsWidget::ViewOptionsWidget(MainWindow *mainwindow, QWidget *parent) :
   QWidget(parent)
   ,m_mainwindow(mainwindow)
   ,m_saveGeometryCheckBox(new QCheckBox(this))
   ,m_saveLastTabCheckBox(new QCheckBox(this))
   ,m_toggleCycleCheckBox(new QCheckBox(this))
   ,m_quickMenuOpacitySlider(new QSlider(Qt::Horizontal, this))
   ,m_quickMenuOpacitySpinBox(new QDoubleSpinBox(this))
   ,m_saveDockPositionsCheckBox(new QCheckBox(this))
   ,m_showHiddenFilesCheckBox(new QCheckBox(this))
   ,m_themeComboBox(new QComboBox(this))
   ,m_thumbnailCacheSpinBox(new QSpinBox(this))
   ,m_thumbnailDropSizeSpinBox(new QSpinBox(this))
   ,m_startupPlaylistComboBox(new QComboBox(this))
   ,m_highlightColorPushButton(new QPushButton(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHOOSE), this))
   ,m_highlightColor()
   ,m_highlightColorDefault(true)
   ,m_highlightColorLabel(new QLabel(
            msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_HIGHLIGHT_COLOR), this))
   ,m_customThemePath()
   ,m_suggestLoadedCoreFirstCheckBox(new QCheckBox(this))
   /* ,m_allPlaylistsListMaxCountSpinBox(new QSpinBox(this)) */
   /* ,m_allPlaylistsGridMaxCountSpinBox(new QSpinBox(this)) */
{
   QVBoxLayout *layout = new QVBoxLayout;
   QFormLayout *form   = new QFormLayout;
   QWidget *opacityControl = new QWidget(this);
   QHBoxLayout *opacityLayout = new QHBoxLayout(opacityControl);

   opacityControl->setObjectName("quickMenuOpacityControl");
   m_quickMenuOpacitySlider->setObjectName("quickMenuOpacitySlider");
   m_quickMenuOpacitySpinBox->setObjectName("quickMenuOpacitySpinBox");
   opacityLayout->setContentsMargins(0, 0, 0, 0);
   m_quickMenuOpacitySlider->setRange(20, 100);
   m_quickMenuOpacitySpinBox->setRange(0.2, 1.0);
   m_quickMenuOpacitySpinBox->setDecimals(2);
   m_quickMenuOpacitySpinBox->setSingleStep(0.01);
   m_quickMenuOpacitySpinBox->setKeyboardTracking(false);
   opacityLayout->addWidget(m_quickMenuOpacitySlider);
   opacityLayout->addWidget(m_quickMenuOpacitySpinBox);

   m_themeComboBox->addItem(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_THEME_SYSTEM_DEFAULT),
         MainWindow::THEME_SYSTEM_DEFAULT);
   m_themeComboBox->addItem(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_THEME_DARK),
         MainWindow::THEME_DARK);
   m_themeComboBox->addItem(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_THEME_CUSTOM),
         MainWindow::THEME_CUSTOM);

   m_thumbnailCacheSpinBox->setSuffix(" MB");
   m_thumbnailCacheSpinBox->setRange(0, 99999);

   m_thumbnailDropSizeSpinBox->setSuffix(" px");
   m_thumbnailDropSizeSpinBox->setRange(0, 99999);

   /* m_allPlaylistsListMaxCountSpinBox->setRange(0, 99999); */
   /* m_allPlaylistsGridMaxCountSpinBox->setRange(0, 99999); */

   form->setFormAlignment(Qt::AlignCenter);
   form->setLabelAlignment(Qt::AlignCenter);

   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_SAVE_GEOMETRY),
         m_saveGeometryCheckBox);
   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_SAVE_DOCK_POSITIONS),
         m_saveDockPositionsCheckBox);
   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_SAVE_LAST_TAB), m_saveLastTabCheckBox);
   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_TOGGLE_CYCLE), m_toggleCycleCheckBox);
   form->addRow(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_QUICK_MENU_OPACITY), opacityControl);
   form->addRow(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_SHOW_HIDDEN_FILES), m_showHiddenFilesCheckBox);
   form->addRow(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_SUGGEST_LOADED_CORE_FIRST), m_suggestLoadedCoreFirstCheckBox);
   form->addRow(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_STARTUP_PLAYLIST), m_startupPlaylistComboBox);
   form->addRow(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_THUMBNAIL_CACHE_LIMIT), m_thumbnailCacheSpinBox);
   form->addRow(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_THUMBNAIL_DROP_SIZE_LIMIT), m_thumbnailDropSizeSpinBox);
   form->addRow(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_THEME), m_themeComboBox);
   form->addRow(m_highlightColorLabel, m_highlightColorPushButton);

   /* The same one-line help the Win32 and Cocoa companions show for
    * these rows, on both the label and the control. The text is the
    * menu's, and so is wrapped_tooltip() - a build without the menu
    * has neither. */
#ifdef HAVE_MENU
   {
      struct { QWidget *w; enum msg_hash_enums help; } tips[] = {
         { m_saveGeometryCheckBox,         MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SAVE_GEOMETRY },
         { m_saveLastTabCheckBox,          MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SAVE_LAST_TAB },
         { m_toggleCycleCheckBox,           MENU_ENUM_SUBLABEL_DESKTOP_MENU_TOGGLE_CYCLE },
         { opacityControl,                 MENU_ENUM_SUBLABEL_DESKTOP_MENU_QUICK_MENU_OPACITY },
         { m_quickMenuOpacitySlider,       MENU_ENUM_SUBLABEL_DESKTOP_MENU_QUICK_MENU_OPACITY },
         { m_quickMenuOpacitySpinBox,      MENU_ENUM_SUBLABEL_DESKTOP_MENU_QUICK_MENU_OPACITY },
         { m_showHiddenFilesCheckBox,      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SHOW_HIDDEN_FILES },
         { m_suggestLoadedCoreFirstCheckBox, MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SUGGEST_LOADED_CORE_FIRST },
         { m_startupPlaylistComboBox,      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_STARTUP_PLAYLIST },
         { m_thumbnailCacheSpinBox,        MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_THUMBNAIL_CACHE_LIMIT },
         { m_thumbnailDropSizeSpinBox,     MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_THUMBNAIL_DROP_SIZE_LIMIT },
         { m_themeComboBox,                MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_THEME },
         { m_highlightColorPushButton,     MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_HIGHLIGHT_COLOR },
         { m_highlightColorLabel,          MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_HIGHLIGHT_COLOR },
      };
      for (size_t i = 0; i < sizeof(tips) / sizeof(tips[0]); i++)
      {
         QString tip = wrapped_tooltip(msg_hash_to_str(tips[i].help));
         tips[i].w->setToolTip(tip);
         if (QWidget *label = form->labelForField(tips[i].w))
            label->setToolTip(tip);
      }
   }
   {
      struct { QWidget *widget; enum companion_desktop_option option; } rows[] = {
         { m_saveGeometryCheckBox, COMPANION_DESKTOP_SAVE_GEOMETRY },
         { m_saveDockPositionsCheckBox, COMPANION_DESKTOP_SAVE_DOCK_POSITIONS },
         { m_saveLastTabCheckBox, COMPANION_DESKTOP_SAVE_LAST_TAB },
         { m_toggleCycleCheckBox, COMPANION_DESKTOP_TOGGLE_CYCLE },
         { opacityControl, COMPANION_DESKTOP_QUICK_MENU_OPACITY },
         { m_quickMenuOpacitySlider, COMPANION_DESKTOP_QUICK_MENU_OPACITY },
         { m_quickMenuOpacitySpinBox, COMPANION_DESKTOP_QUICK_MENU_OPACITY },
         { m_showHiddenFilesCheckBox, COMPANION_DESKTOP_SHOW_HIDDEN_FILES },
         { m_suggestLoadedCoreFirstCheckBox, COMPANION_DESKTOP_SUGGEST_CORE },
         { m_startupPlaylistComboBox, COMPANION_DESKTOP_INITIAL_PLAYLIST },
         { m_thumbnailCacheSpinBox, COMPANION_DESKTOP_THUMBNAIL_CACHE },
         { m_thumbnailDropSizeSpinBox, COMPANION_DESKTOP_THUMBNAIL_SIZE },
         { m_themeComboBox, COMPANION_DESKTOP_THEME },
         { m_highlightColorPushButton, COMPANION_DESKTOP_HIGHLIGHT_COLOR }
      };
      size_t i;
      for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
      {
         QWidget *label = form->labelForField(rows[i].widget);
         SettingResetMenu *menu = new SettingResetMenu(rows[i].widget, rows[i].option);
         connect(menu, SIGNAL(desktopReset(int)), this, SLOT(onDesktopSettingReset(int)));
         if (label)
         {
            menu = new SettingResetMenu(label, rows[i].option);
            connect(menu, SIGNAL(desktopReset(int)), this, SLOT(onDesktopSettingReset(int)));
         }
      }
   }
#endif

   layout->addLayout(form);

   layout->addItem(new QSpacerItem(20, 20, QSizePolicy::Minimum, QSizePolicy::Expanding));

   setLayout(layout);

   loadViewOptions();

   connect(m_themeComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(onThemeComboBoxIndexChanged(int)));
   connect(m_highlightColorPushButton, SIGNAL(clicked()), this, SLOT(onHighlightColorChoose()));
   connect(m_quickMenuOpacitySlider, SIGNAL(valueChanged(int)), this, SLOT(onQuickMenuOpacitySliderChanged(int)));
   connect(m_quickMenuOpacitySpinBox, SIGNAL(valueChanged(double)), this, SLOT(onQuickMenuOpacityChanged(double)));
#ifdef HAVE_MENU
   connect(m_toggleCycleCheckBox, SIGNAL(clicked(bool)), this, SLOT(onToggleCycleChanged(bool)));
#endif
}

void ViewOptionsWidget::onQuickMenuOpacitySliderChanged(int value)
{
   m_quickMenuOpacitySpinBox->setValue((double)value / 100.0);
}

void ViewOptionsWidget::onQuickMenuOpacityChanged(double value)
{
   m_quickMenuOpacitySlider->setValue((int)(value * 100.0 + 0.5));
   config_get_ptr()->floats.desktop_menu_quick_menu_opacity = (float)value;
   m_mainwindow->updateQuickMenuOpacity();
}

#ifdef HAVE_MENU
void ViewOptionsWidget::onDesktopSettingReset(int option)
{
   settings_t *settings = config_get_ptr();
   switch ((enum companion_desktop_option)option)
   {
      case COMPANION_DESKTOP_SAVE_GEOMETRY:
         m_saveGeometryCheckBox->setChecked(settings->bools.desktop_menu_save_geometry);
         break;
      case COMPANION_DESKTOP_SAVE_DOCK_POSITIONS:
         m_saveDockPositionsCheckBox->setChecked(settings->bools.desktop_menu_save_dock_positions);
         break;
      case COMPANION_DESKTOP_SAVE_LAST_TAB:
         m_saveLastTabCheckBox->setChecked(settings->bools.desktop_menu_save_last_tab);
         break;
      case COMPANION_DESKTOP_TOGGLE_CYCLE:
         m_toggleCycleCheckBox->setChecked(settings->bools.desktop_menu_toggle_cycle);
         break;
      case COMPANION_DESKTOP_QUICK_MENU_OPACITY:
         m_quickMenuOpacitySpinBox->setValue(settings->floats.desktop_menu_quick_menu_opacity);
         m_mainwindow->updateQuickMenuOpacity();
         break;
      case COMPANION_DESKTOP_SHOW_HIDDEN_FILES:
         m_showHiddenFilesCheckBox->setChecked(settings->bools.show_hidden_files);
         break;
      case COMPANION_DESKTOP_SUGGEST_CORE:
         m_suggestLoadedCoreFirstCheckBox->setChecked(settings->bools.desktop_menu_suggest_loaded_core_first);
         break;
      case COMPANION_DESKTOP_INITIAL_PLAYLIST:
         m_startupPlaylistComboBox->setCurrentIndex(
               m_startupPlaylistComboBox->findData(QString(ALL_PLAYLISTS_TOKEN)));
         break;
      case COMPANION_DESKTOP_THUMBNAIL_CACHE:
         m_thumbnailCacheSpinBox->setValue(settings->uints.desktop_menu_thumbnail_cache_limit);
         m_mainwindow->setThumbnailCacheLimit(m_thumbnailCacheSpinBox->value());
         break;
      case COMPANION_DESKTOP_THUMBNAIL_SIZE:
         m_thumbnailDropSizeSpinBox->setValue(settings->uints.desktop_menu_thumbnail_max_size);
         break;
      case COMPANION_DESKTOP_THEME:
         m_themeComboBox->setCurrentIndex(
               m_themeComboBox->findData(settings->uints.desktop_menu_theme));
         break;
      case COMPANION_DESKTOP_HIGHLIGHT_COLOR:
         {
            QPixmap pixmap(m_highlightColorPushButton->iconSize());
            m_highlightColorDefault = true;
            m_highlightColor = QApplication::palette().highlight().color();
            pixmap.fill(m_highlightColor);
            m_highlightColorPushButton->setIcon(pixmap);
            m_mainwindow->setTheme((MainWindow::Theme)m_themeComboBox->currentData().toInt());
         }
         break;
   }
}

void ViewOptionsWidget::onToggleCycleChanged(bool checked)
{
   config_get_ptr()->bools.desktop_menu_toggle_cycle = checked;
}
#endif

void ViewOptionsWidget::onThemeComboBoxIndexChanged(int)
{
   MainWindow::Theme theme = static_cast<MainWindow::Theme>(m_themeComboBox->currentData(Qt::UserRole).toInt());

   if (theme == MainWindow::THEME_CUSTOM)
   {
      QString filePath = QFileDialog::getOpenFileName(this, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SELECT_THEME));

      if (filePath.isEmpty())
      {
         int oldThemeIndex = m_themeComboBox->findData((int)config_get_ptr()->uints.desktop_menu_theme);

         if (m_themeComboBox->count() > oldThemeIndex)
         {
            disconnect(m_themeComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(onThemeComboBoxIndexChanged(int)));
            m_themeComboBox->setCurrentIndex(oldThemeIndex);
            connect(m_themeComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(onThemeComboBoxIndexChanged(int)));
         }
      }
      else
      {
         m_customThemePath = filePath;

         if (m_mainwindow->setCustomThemeFile(filePath))
            m_mainwindow->setTheme(theme);
      }
   }
   else
      m_mainwindow->setTheme(theme);

   showOrHideHighlightColor();
}

void ViewOptionsWidget::onHighlightColorChoose()
{
   QPixmap highlightPixmap(m_highlightColorPushButton->iconSize());
   QColor currentHighlightColor =
      string_is_empty(config_get_ptr()->arrays.desktop_menu_highlight_color)
      ? QApplication::palette().highlight().color()
      : QColor(QString::fromUtf8(config_get_ptr()->arrays.desktop_menu_highlight_color));
   QColor newHighlightColor     = QColorDialog::getColor(
         currentHighlightColor, this,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SELECT_COLOR));

   if (newHighlightColor.isValid())
   {
      MainWindow::Theme theme = static_cast<MainWindow::Theme>(
            m_themeComboBox->currentData(Qt::UserRole).toInt());

      m_highlightColor = newHighlightColor;
      m_highlightColorDefault = false;
      strlcpy(config_get_ptr()->arrays.desktop_menu_highlight_color,
            m_highlightColor.name().toUtf8().constData(),
            sizeof(config_get_ptr()->arrays.desktop_menu_highlight_color));
      highlightPixmap.fill(m_highlightColor);
      m_highlightColorPushButton->setIcon(highlightPixmap);
      m_mainwindow->setTheme(theme);
   }
}

void ViewOptionsWidget::loadViewOptions()
{
   int i;
   int themeIndex    = 0;
   int playlistIndex = 0;
   settings_t *settings                        = config_get_ptr();
   QColor highlightColor                       =
      string_is_empty(settings->arrays.desktop_menu_highlight_color)
      ? QApplication::palette().highlight().color()
      : QColor(QString::fromUtf8(settings->arrays.desktop_menu_highlight_color));
   m_highlightColorDefault = string_is_empty(settings->arrays.desktop_menu_highlight_color);
   QPixmap highlightPixmap(m_highlightColorPushButton->iconSize());
   QVector<QPair<QString, QString> > playlists = m_mainwindow->getPlaylists();
   QString initialPlaylist =
      string_is_empty(settings->paths.desktop_menu_initial_playlist)
      ? QString(ALL_PLAYLISTS_TOKEN)
      : QString::fromUtf8(settings->paths.desktop_menu_initial_playlist);

   m_saveGeometryCheckBox->setChecked(settings->bools.desktop_menu_save_geometry);
   m_saveLastTabCheckBox->setChecked(settings->bools.desktop_menu_save_last_tab);
   m_toggleCycleCheckBox->setChecked(settings->bools.desktop_menu_toggle_cycle);
   m_quickMenuOpacitySpinBox->setValue(companion_core_quick_menu_opacity());
   m_quickMenuOpacitySlider->setValue((int)(companion_core_quick_menu_opacity() * 100.0f + 0.5f));
   m_saveDockPositionsCheckBox->setChecked(settings->bools.desktop_menu_save_dock_positions);
   m_showHiddenFilesCheckBox->setChecked(settings->bools.show_hidden_files);
   m_suggestLoadedCoreFirstCheckBox->setChecked(settings->bools.desktop_menu_suggest_loaded_core_first);
   m_thumbnailCacheSpinBox->setValue((int)settings->uints.desktop_menu_thumbnail_cache_limit);
   m_thumbnailDropSizeSpinBox->setValue((int)settings->uints.desktop_menu_thumbnail_max_size);

   themeIndex = m_themeComboBox->findData((int)settings->uints.desktop_menu_theme);

   if (m_themeComboBox->count() > themeIndex)
      m_themeComboBox->setCurrentIndex(themeIndex);

   if (highlightColor.isValid())
   {
      m_highlightColor = highlightColor;
      highlightPixmap.fill(m_highlightColor);
      m_highlightColorPushButton->setIcon(highlightPixmap);
   }

   showOrHideHighlightColor();

   m_startupPlaylistComboBox->clear();

   for (i = 0; i < playlists.count(); i++)
   {
      const QPair<QString, QString> &pair = playlists.at(i);

      m_startupPlaylistComboBox->addItem(pair.first, pair.second);
   }

   playlistIndex = m_startupPlaylistComboBox->findData(
         initialPlaylist, Qt::UserRole, Qt::MatchFixedString);

   if (playlistIndex >= 0)
      m_startupPlaylistComboBox->setCurrentIndex(playlistIndex);
}

void ViewOptionsWidget::showOrHideHighlightColor()
{
   if (m_mainwindow->isDarkTheme())
   {
      m_highlightColorLabel->show();
      m_highlightColorPushButton->show();
   }
   else
   {
      m_highlightColorLabel->hide();
      m_highlightColorPushButton->hide();
   }
}

void ViewOptionsWidget::saveViewOptions()
{
   /* Into retroarch.cfg's settings_t, shared with the native companions;
    * RetroArch writes the file on exit. */
   settings_t *settings = config_get_ptr();
   QByteArray initial   = m_startupPlaylistComboBox->currentData(Qt::UserRole).toString().toUtf8();
   QByteArray color     = m_highlightColor.name().toUtf8();
   QByteArray theme     = m_customThemePath.toUtf8();

   settings->bools.desktop_menu_save_geometry             = m_saveGeometryCheckBox->isChecked();
   settings->bools.desktop_menu_save_last_tab             = m_saveLastTabCheckBox->isChecked();
   settings->bools.desktop_menu_toggle_cycle             = m_toggleCycleCheckBox->isChecked();
   settings->bools.desktop_menu_save_dock_positions       = m_saveDockPositionsCheckBox->isChecked();
   settings->uints.desktop_menu_theme                     =
      (unsigned)m_themeComboBox->currentData(Qt::UserRole).toInt();
   settings->bools.show_hidden_files                      = m_showHiddenFilesCheckBox->isChecked();
   strlcpy(settings->arrays.desktop_menu_highlight_color,
         m_highlightColorDefault ? "" : color.constData(),
         sizeof(settings->arrays.desktop_menu_highlight_color));
   settings->bools.desktop_menu_suggest_loaded_core_first = m_suggestLoadedCoreFirstCheckBox->isChecked();
   strlcpy(settings->paths.desktop_menu_initial_playlist,
         initial == ALL_PLAYLISTS_TOKEN ? "" : initial.constData(),
         sizeof(settings->paths.desktop_menu_initial_playlist));
   settings->uints.desktop_menu_thumbnail_cache_limit     = (unsigned)m_thumbnailCacheSpinBox->value();
   settings->uints.desktop_menu_thumbnail_max_size        = (unsigned)m_thumbnailDropSizeSpinBox->value();

   if (!m_mainwindow->customThemeString().isEmpty())
      strlcpy(settings->paths.desktop_menu_custom_theme, theme.constData(),
            sizeof(settings->paths.desktop_menu_custom_theme));

   m_mainwindow->setThumbnailCacheLimit(m_thumbnailCacheSpinBox->value());
}

void ViewOptionsWidget::onAccepted() { saveViewOptions(); }
void ViewOptionsWidget::onRejected() { loadViewOptions(); }

static QString qt_companion_tip(const char *text)
{
#ifdef HAVE_MENU
   return wrapped_tooltip(text);
#else
   return QString::fromUtf8(text);
#endif
}

/* A menu action list behind a button: filled from the companion each
 * time it opens, so it shows what the menu would at that moment. */
static QPushButton *qt_companion_actions_button(QWidget *owner,
      enum companion_action_list which, const char *text)
{
   QPushButton *button = new QPushButton(QString::fromUtf8(text), owner);
   QMenu *menu         = new QMenu(button);
   menu->setProperty("actionList", (int)which);
   button->setMenu(menu);
   QObject::connect(menu, SIGNAL(aboutToShow()),
         owner, SLOT(onActionsAboutToShow()));
   QObject::connect(menu, SIGNAL(triggered(QAction*)),
         owner, SLOT(onActionTriggered(QAction*)));
   return button;
}

static void qt_companion_actions_fill(QMenu *menu)
{
   size_t i, n;
   companion_core_t *core = ui_companion_qt_core();
   if (!menu)
      return;
   menu->clear();
   n = companion_core_actions_build(core,
         (enum companion_action_list)menu->property("actionList").toInt());
   for (i = 0; i < n; i++)
   {
      enum companion_action_kind kind;
      QAction *action;
      const char *label = companion_core_action(core, i, &kind, NULL, 0);
      if (!label || kind == COMPANION_ACTION_INFO)
         continue;
      action = menu->addAction(kind == COMPANION_ACTION_RUN
            ? QString::fromUtf8(label)
            : QString::fromUtf8(label) + QLatin1String("..."));
      action->setData((uint)i);
      action->setProperty("label", QByteArray(label));
   }
   if (menu->isEmpty())
      menu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_ITEMS))
         ->setEnabled(false);
}

/* The entry is still the one picked: the list can be built again
 * while the menu or a file dialog is up */
static bool qt_companion_action_current(QAction *action,
      enum companion_action_list which, size_t i,
      enum companion_action_kind *kind)
{
   companion_core_t *core = ui_companion_qt_core();
   const char *label;
   companion_core_actions_build(core, which);
   label = companion_core_action(core, i, kind, NULL, 0);
   return label && action->property("label").toByteArray() == label;
}

/* Runs @action, asking for the file or name its entry needs. */
static bool qt_companion_action_run(QWidget *parent, QAction *action)
{
   QString arg;
   QByteArray argData;
   enum companion_action_kind kind;
   companion_core_t *core = ui_companion_qt_core();
   QMenu *menu            = action ? qobject_cast<QMenu*>(action->parent()) : NULL;
   enum companion_action_list which;
   size_t i;

   if (!menu || !action->property("label").isValid())
      return false;
   which = (enum companion_action_list)menu->property("actionList").toInt();
   i     = action->data().toUInt();
   if (!qt_companion_action_current(action, which, i, &kind))
      return false;

   if (kind == COMPANION_ACTION_OPEN_FILE)
   {
      char dir[PATH_MAX_LENGTH];
      const char *ext = companion_core_action_browse(core, i, dir, sizeof(dir));
      arg = QFileDialog::getOpenFileName(parent, action->text(),
            QString::fromUtf8(dir),
            QLatin1String("*.") + QLatin1String(ext ? ext : "*"));
   }
   else if (kind == COMPANION_ACTION_NAME)
      arg = QInputDialog::getText(parent, action->text(), action->text());

   if (kind != COMPANION_ACTION_RUN)
   {
      if (arg.isEmpty() || !qt_companion_action_current(action, which, i, &kind))
         return false;
      argData = arg.toUtf8();
   }
   return companion_core_action_run(core, i,
         argData.isEmpty() ? NULL : argData.constData());
}

/* "<the list's in-use entry>: <file>" and the list's button */
/* A list's row: its file in effect (@n entries, @label and @path from
 * companion_core_actions_file) and the button that opens the list */
static QHBoxLayout *qt_companion_actions_row(QWidget *owner,
      enum companion_action_list which, const char *text, size_t n,
      const char *label, const char *path, QLabel **file)
{
   QHBoxLayout *row = NULL;
   *file            = NULL;
   if (!n)
      return NULL;
   row = new QHBoxLayout();
   if (label && path)
   {
      *file = new QLabel(QString::fromUtf8(path), owner);
      row->addWidget(new QLabel(QString::fromUtf8(label)
               + QLatin1String(":"), owner));
      row->addWidget(*file);
   }
   row->addStretch(1);
   row->addWidget(qt_companion_actions_button(owner, which, text));
   return row;
}

static void qt_companion_actions_refresh(QLabel *file, const char *path)
{
   if (file && path)
      file->setText(QString::fromUtf8(path));
}

/* --- Cheats ------------------------------------------------------------ */

#ifdef HAVE_CHEATS
#define QT_CHEAT_ROW_MIME "application/x-retroarch-cheat-row"

CheatsModel::CheatsModel(bool matches, QObject *parent) :
   QAbstractTableModel(parent)
   ,m_matches(matches)
{
}

int CheatsModel::rowCount(const QModelIndex &parent) const
{
   companion_cheats_status_t st;
   if (parent.isValid())
      return 0;
   companion_cheats_status(&st);
   return (int)(m_matches ? st.matches : st.rows);
}

int CheatsModel::columnCount(const QModelIndex &parent) const
{
   return parent.isValid() ? 0 : (m_matches ? 3 : 2);
}

QVariant CheatsModel::data(const QModelIndex &index, int role) const
{
   char buf[32];
   companion_cheats_row_t row;
   if (!index.isValid())
      return QVariant();
   if (m_matches)
   {
      if (role != Qt::DisplayRole)
         return QVariant();
      companion_cheats_match_text((size_t)index.row(), (unsigned)index.column(),
            buf, sizeof(buf));
      return QString::fromLatin1(buf);
   }
   if (!companion_cheats_row(companion_cheats_view_cheat((size_t)index.row()), &row))
      return QVariant();
   if (role == Qt::CheckStateRole && index.column() == 0)
      return row.enabled ? Qt::Checked : Qt::Unchecked;
   if (role == Qt::DisplayRole)
      return QString::fromUtf8(index.column() == 0 ? row.desc : row.location);
   if (role == Qt::ToolTipRole)
   {
      /* rich text, so a long description wraps */
      QString tip = QString::fromUtf8(row.desc);
      if (*row.code)
         tip += QLatin1Char('\n') + QString::fromUtf8(row.code);
      tip.replace(QLatin1Char('&'), QLatin1String("&amp;"));
      tip.replace(QLatin1Char('<'), QLatin1String("&lt;"));
      tip.replace(QLatin1Char('>'), QLatin1String("&gt;"));
      tip.replace(QLatin1Char('\n'), QLatin1String("<br>"));
      return QLatin1String("<p>") + tip + QLatin1String("</p>");
   }
   return QVariant();
}

QVariant CheatsModel::headerData(int section, Qt::Orientation o, int role) const
{
   static const enum msg_hash_enums list[]  = {
      MENU_ENUM_LABEL_VALUE_CHEAT_DESC, MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADDRESS };
   static const enum msg_hash_enums found[] = {
      MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADDRESS,
      MENU_ENUM_LABEL_VALUE_QT_CHEATS_CURR_VALUE,
      MENU_ENUM_LABEL_VALUE_QT_CHEATS_PREV_VALUE };
   if (o != Qt::Horizontal || role != Qt::DisplayRole
         || section < 0 || section >= columnCount())
      return QVariant();
   return QString::fromUtf8(msg_hash_to_str(m_matches ? found[section] : list[section]));
}

bool CheatsModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
   companion_cheats_row_t row;
   size_t cheat;
   if (m_matches || role != Qt::CheckStateRole || index.column() != 0)
      return false;
   cheat = companion_cheats_view_cheat((size_t)index.row());
   if (     !companion_cheats_row(cheat, &row)
         || row.enabled == (value.toInt() == Qt::Checked)
         || !companion_cheats_action(COMPANION_CHEATS_TOGGLE, cheat, NULL))
      return false;
   emit dataChanged(index, index);
   return true;
}

Qt::ItemFlags CheatsModel::flags(const QModelIndex &index) const
{
   companion_cheats_status_t st;
   Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
   if (m_matches)
      return f;
   if (!index.isValid())
      return Qt::ItemIsDropEnabled;
   if (index.column() == 0)
      f |= Qt::ItemIsUserCheckable;
   companion_cheats_status(&st);
   if (st.flags & COMPANION_CHEATS_F_MOVABLE)
      f |= Qt::ItemIsDragEnabled;
   return f;
}

Qt::DropActions CheatsModel::supportedDropActions() const
{
   return Qt::MoveAction;
}

QStringList CheatsModel::mimeTypes() const
{
   return QStringList() << QLatin1String(QT_CHEAT_ROW_MIME);
}

QMimeData *CheatsModel::mimeData(const QModelIndexList &indexes) const
{
   QMimeData *m = new QMimeData();
   if (!indexes.isEmpty())
      m->setData(QLatin1String(QT_CHEAT_ROW_MIME),
            QByteArray::number(indexes.first().row()));
   return m;
}

/* The move is the shared code's: the view is told nothing was
 * dropped, or it would take the source row out as well */
bool CheatsModel::dropMimeData(const QMimeData *data, Qt::DropAction action,
      int row, int column, const QModelIndex &parent)
{
   int from;
   (void)action;
   (void)column;
   if (!data || !data->hasFormat(QLatin1String(QT_CHEAT_ROW_MIME)))
      return false;
   from = data->data(QLatin1String(QT_CHEAT_ROW_MIME)).toInt();
   if (row < 0)
      row = parent.isValid() ? parent.row() : rowCount() - 1;
   else if (row > from)
      row--;
   if (row >= 0 && row != from && companion_cheats_move((size_t)from, (size_t)row))
      QMetaObject::invokeMethod(QObject::parent(), "refresh", Qt::QueuedConnection);
   return false;
}

void CheatsModel::reload()
{
   beginResetModel();
   endResetModel();
}

#if (QT_VERSION >= QT_VERSION_CHECK(5, 0, 0))
typedef QStyleOptionViewItem qt_cheat_item_opt;
#else
typedef QStyleOptionViewItemV4 qt_cheat_item_opt;
#endif

/* The cheat list's rows on the window's colour with their switches
 * drawn as the theme draws a checkbox (a hidden one lends its style),
 * and the row a drag can start from outlined in the highlight colour */
class CheatsDelegate : public QStyledItemDelegate
{
public:
   CheatsDelegate(QTableView *view) :
      QStyledItemDelegate(view)
      ,m_view(view)
      ,m_box(new QCheckBox(view))
      ,m_hover(-1)
   {
      m_box->hide();
   }

   QRect checkRect(const QModelIndex &index) const
   {
      qt_cheat_item_opt opt;
      opt.initFrom(m_view->viewport());
      opt.rect = m_view->visualRect(index);
      initStyleOption(&opt, index);
      return m_view->style()->subElementRect(
            QStyle::SE_ItemViewItemCheckIndicator, &opt, m_view);
   }

   void setHover(int row)
   {
      if (row == m_hover)
         return;
      m_hover = row;
      m_view->viewport()->update();
   }

   void paint(QPainter *p, const QStyleOptionViewItem &option,
         const QModelIndex &index) const
   {
      QVariant check = index.data(Qt::CheckStateRole);
      qt_cheat_item_opt opt(option);
      initStyleOption(&opt, index);
      /* rows on the window's colour, as the theme's checkboxes expect */
      opt.backgroundBrush = m_view->window()->palette().color(QPalette::Window);
      m_view->style()->drawControl(QStyle::CE_ItemViewItem, &opt, p, m_view);
      if (index.column() == 0 && check.isValid())
      {
         QStyleOptionButton cb;
         QRect r = checkRect(index);
         int w   = m_box->style()->pixelMetric(QStyle::PM_IndicatorWidth, 0, m_box);
         int h   = m_box->style()->pixelMetric(QStyle::PM_IndicatorHeight, 0, m_box);
         cb.initFrom(m_box);
         cb.rect  = QRect(r.center().x() - w / 2, r.center().y() - h / 2, w, h);
         cb.state = QStyle::State_Enabled
            | (check.toInt() == Qt::Checked ? QStyle::State_On : QStyle::State_Off);
         m_box->style()->drawPrimitive(QStyle::PE_IndicatorCheckBox, &cb, p, m_box);
      }
      if (index.row() == m_hover)
      {
         QRect r = option.rect.adjusted(0, 0, -1, -1);
         p->save();
         p->setPen(QPen(option.palette.color(QPalette::Highlight), 1));
         p->drawLine(r.topLeft(), r.topRight());
         p->drawLine(r.bottomLeft(), r.bottomRight());
         if (index.column() == 0)
            p->drawLine(r.topLeft(), r.bottomLeft());
         if (index.column() == index.model()->columnCount() - 1)
            p->drawLine(r.topRight(), r.bottomRight());
         p->restore();
      }
   }

private:
   QTableView *m_view;
   QCheckBox *m_box;
   int m_hover;
};

static QTableView *qt_cheat_table(QWidget *parent, CheatsModel *model,
      bool multi)
{
   QTableView *t = new QTableView(parent);
   t->setModel(model);
   t->setSelectionBehavior(QAbstractItemView::SelectRows);
   t->setSelectionMode(multi ? QAbstractItemView::ExtendedSelection
         : QAbstractItemView::SingleSelection);
   t->setContextMenuPolicy(Qt::CustomContextMenu);
   t->verticalHeader()->hide();
   t->horizontalHeader()->setStretchLastSection(true);
   t->setShowGrid(false);
   /* one line each, the rest of a long description in its tooltip */
   t->setWordWrap(false);
   return t;
}

static QPushButton *qt_cheat_button(QWidget *parent, const char *label,
      QObject *target, const char *slot)
{
   QPushButton *b = new QPushButton(QString::fromUtf8(label), parent);
   QObject::connect(b, SIGNAL(clicked()), target, slot);
   return b;
}

CheatsDialog::CheatsDialog(QWidget *parent) :
   QDialog(parent)
   ,m_list(new CheatsModel(false, this))
   ,m_delegate(NULL)
   ,m_matches(new CheatsModel(true, this))
   ,m_editing(0)
{
   static const unsigned flags[4] = {
      COMPANION_CHEATS_F_APPLY_AFTER_LOAD, COMPANION_CHEATS_F_APPLY_AFTER_TOGGLE,
      COMPANION_CHEATS_F_BIG_ENDIAN, COMPANION_CHEATS_F_HEX };
   static const enum msg_hash_enums flag_labels[4] = {
      MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_AFTER_LOAD,
      MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_AFTER_TOGGLE,
      MENU_ENUM_LABEL_VALUE_CHEAT_BIG_ENDIAN, MENU_ENUM_LABEL_VALUE_QT_CHEATS_HEX };
   static const int button_actions[4] = { -1, COMPANION_CHEATS_RESET,
      COMPANION_CHEATS_MOVE_UP, COMPANION_CHEATS_MOVE_DOWN };
   int i;
   QVBoxLayout *layout  = new QVBoxLayout(this);
   QHBoxLayout *top     = new QHBoxLayout();
   QWidget *listPage    = new QWidget();
   QVBoxLayout *list    = new QVBoxLayout(listPage);
   QHBoxLayout *search  = new QHBoxLayout();
   QHBoxLayout *bottom  = new QHBoxLayout();
   QWidget *findPage    = new QWidget();
   QHBoxLayout *find    = new QHBoxLayout(findPage);
   QVBoxLayout *left    = new QVBoxLayout();
   QVBoxLayout *right   = new QVBoxLayout();
   QGroupBox *sizeBox   = new QGroupBox(QString::fromUtf8(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_DATA_SIZE)), findPage);
   QGroupBox *cmpBox    = new QGroupBox(QString::fromUtf8(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_COMPARISON)), findPage);
   QVBoxLayout *sizes   = new QVBoxLayout(sizeBox);
   QVBoxLayout *cmps    = new QVBoxLayout(cmpBox);
   QHBoxLayout *value   = new QHBoxLayout();
   QPushButton *manage  = new QPushButton(QString::fromUtf8(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MANAGE)), this);
   QMenu *menu          = new QMenu(manage);

   setWindowTitle(QString::fromUtf8(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_CHEAT_OPTIONS)));
   setObjectName("cheatsDialog");
   resize(760, 560);

   for (i = 0; i <= COMPANION_CHEATS_MANAGE_LAST; i++)
      menu->addAction(QString::fromUtf8(companion_cheats_action_label(
                  (enum companion_cheats_action)i))
            + (i <= COMPANION_CHEATS_SAVE_AS ? QLatin1String("...") : QString()))->setData(i);
   manage->setMenu(menu);
   connect(menu, SIGNAL(triggered(QAction*)), this, SLOT(onManage(QAction*)));
   top->addWidget(manage);
   top->addWidget(qt_cheat_button(this, companion_cheats_action_label(COMPANION_CHEATS_APPLY),
            this, SLOT(onButton())));
   m_file = new QLabel(this);
   m_file->setTextInteractionFlags(Qt::TextSelectableByMouse);
   top->addWidget(m_file, 1);
   m_searchButton = qt_cheat_button(this,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_START_OR_CONT), this, SLOT(onSearchToggled()));
   top->addWidget(m_searchButton);
   layout->addLayout(top);

   for (i = 0; i < 4; i++)
   {
      m_flags[i] = new QCheckBox(QString::fromUtf8(msg_hash_to_str(flag_labels[i])), this);
      m_flags[i]->setProperty("flag", flags[i]);
      connect(m_flags[i], SIGNAL(clicked(bool)), this, SLOT(onFlag(bool)));
   }
   list->addWidget(m_flags[0]);
   list->addWidget(m_flags[1]);
   m_filter = new QLineEdit(listPage);
   connect(m_filter, SIGNAL(textChanged(QString)), this, SLOT(onFilterChanged()));
   search->addWidget(new QLabel(QString::fromUtf8(
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH)), listPage));
   search->addWidget(m_filter, 1);
   search->addWidget(qt_cheat_button(listPage,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_SEARCH_CLEAR), m_filter, SLOT(clear())));
   list->addLayout(search);
   m_listView = qt_cheat_table(listPage, m_list, false);
   m_listView->setDragEnabled(true);
   m_listView->setAcceptDrops(true);
   m_listView->setDropIndicatorShown(true);
   m_listView->setDragDropMode(QAbstractItemView::DragDrop);
   /* the description takes what the address does not need */
   m_listView->horizontalHeader()->setStretchLastSection(false);
#if (QT_VERSION >= QT_VERSION_CHECK(5, 0, 0))
   m_listView->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
   m_listView->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
#else
   m_listView->horizontalHeader()->setResizeMode(0, QHeaderView::Stretch);
   m_listView->horizontalHeader()->setResizeMode(1, QHeaderView::ResizeToContents);
#endif
   m_delegate = new CheatsDelegate(m_listView);
   m_listView->setItemDelegate(m_delegate);
   m_listView->setMouseTracking(true);
   m_listView->viewport()->installEventFilter(this);
   connect(m_listView, SIGNAL(customContextMenuRequested(QPoint)), this, SLOT(onRowMenu(QPoint)));
   connect(m_listView, SIGNAL(doubleClicked(QModelIndex)), this, SLOT(onButton()));
   connect(m_listView->selectionModel(),
         SIGNAL(selectionChanged(QItemSelection,QItemSelection)), this, SLOT(onSelection()));
   list->addWidget(m_listView, 1);
   for (i = 0; i < 4; i++)
   {
      m_buttons[i] = qt_cheat_button(listPage, i == 0
            ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_EDIT)
            : companion_cheats_action_label((enum companion_cheats_action)button_actions[i]),
            this, SLOT(onButton()));
      m_buttons[i]->setProperty("action", button_actions[i]);
      bottom->addWidget(m_buttons[i]);
   }
   bottom->addStretch(1);
   list->addLayout(bottom);

   /* the search page */
   m_matchView = qt_cheat_table(findPage, m_matches, true);
   connect(m_matchView, SIGNAL(customContextMenuRequested(QPoint)), this, SLOT(onMatchesMenu(QPoint)));
   connect(m_matchView->selectionModel(),
         SIGNAL(selectionChanged(QItemSelection,QItemSelection)), this, SLOT(onSearchLabels()));
   m_count = new QLabel(findPage);
   left->addWidget(m_matchView, 1);
   left->addWidget(m_count);
   m_run = qt_cheat_button(findPage, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH),
         this, SLOT(onSearchRun()));
   m_add = qt_cheat_button(findPage, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADD),
         this, SLOT(onSearchRun()));
   right->addWidget(m_run);
   right->addWidget(m_add);
   right->addWidget(qt_cheat_button(findPage, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET),
            this, SLOT(onSearchReset())));
   m_sizes = new QButtonGroup(this);
   for (i = 0; i <= 5; i++)
   {
      QRadioButton *r = new QRadioButton(QString::fromUtf8(companion_cheats_field_choice(
                  COMPANION_CHEAT_SEARCH_SIZE, (unsigned)i)), sizeBox);
      m_sizes->addButton(r, i);
      sizes->addWidget(r);
   }
#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
   connect(m_sizes, SIGNAL(idClicked(int)), this, SLOT(onSearchSize(int)));
#else
   connect(m_sizes, SIGNAL(buttonClicked(int)), this, SLOT(onSearchSize(int)));
#endif
   sizes->addWidget(m_flags[2]);
   sizes->addWidget(m_flags[3]);
   right->addWidget(sizeBox);
   m_compare = new QButtonGroup(this);
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
   {
      QRadioButton *r = new QRadioButton(cmpBox);
      m_compare->addButton(r, i);
      cmps->addWidget(r);
   }
   m_compare->button(COMPANION_CHEATS_SEARCH_EQ)->setChecked(true);
#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
   connect(m_compare, SIGNAL(idClicked(int)), this, SLOT(onSearchLabels()));
#else
   connect(m_compare, SIGNAL(buttonClicked(int)), this, SLOT(onSearchLabels()));
#endif
   right->addWidget(cmpBox);
   m_value = new QLineEdit(findPage);
   connect(m_value, SIGNAL(textChanged(QString)), this, SLOT(onSearchLabels()));
   connect(m_value, SIGNAL(returnPressed()), this, SLOT(onSearchRun()));
   value->addWidget(new QLabel(QString::fromUtf8(
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ENTER_VALUE)), findPage));
   value->addWidget(m_value, 1);
   right->addLayout(value);
   right->addStretch(1);
   find->addLayout(left, 1);
   find->addLayout(right, 1);

   m_pages = new QStackedWidget(this);
   m_pages->addWidget(listPage);
   m_pages->addWidget(findPage);
   layout->addWidget(m_pages, 1);
}

/* Over a row, not its switch, in an unfiltered list: the open hand and
 * the outline say it drags */
bool CheatsDialog::eventFilter(QObject *obj, QEvent *event)
{
   if (     m_listView && obj == m_listView->viewport()
         && (event->type() == QEvent::MouseMove || event->type() == QEvent::Leave))
   {
      int row = -1;
      if (event->type() == QEvent::MouseMove)
      {
         QMouseEvent *e = static_cast<QMouseEvent*>(event);
         QModelIndex at = m_listView->indexAt(e->pos());
         companion_cheats_status_t st;
         if (e->buttons() != Qt::NoButton)
            return QDialog::eventFilter(obj, event);
         companion_cheats_status(&st);
         if (     at.isValid() && (st.flags & COMPANION_CHEATS_F_MOVABLE)
               && !m_delegate->checkRect(m_list->index(at.row(), 0)).contains(e->pos()))
            row = at.row();
      }
      m_listView->viewport()->setCursor(row < 0 ? Qt::ArrowCursor : Qt::OpenHandCursor);
      m_delegate->setHover(row);
   }
   return QDialog::eventFilter(obj, event);
}

void CheatsDialog::showEvent(QShowEvent *event)
{
   qt_dialog_restore_geometry(this, COMPANION_WINDOW_CHEATS);
   QDialog::showEvent(event);
}

void CheatsDialog::moveEvent(QMoveEvent *event)
{
   QDialog::moveEvent(event);
   qt_dialog_persist_geometry(this, COMPANION_WINDOW_CHEATS);
}

void CheatsDialog::resizeEvent(QResizeEvent *event)
{
   QDialog::resizeEvent(event);
   qt_dialog_persist_geometry(this, COMPANION_WINDOW_CHEATS);
}

void CheatsDialog::closeEvent(QCloseEvent *event)
{
   QDialog::closeEvent(event);
   emit closed();
}

/* The view again: the rows, the switches, the current cheat */
void CheatsDialog::refresh()
{
   int i;
   char text[NAME_MAX_LENGTH * 2];
   companion_cheats_status_t st;
   companion_cheats_view(m_filter->text().toUtf8().constData());
   m_delegate->setHover(-1);
   m_list->reload();
   companion_cheats_text(COMPANION_CHEATS_TEXT_FILE, text, sizeof(text));
   m_file->setText(QString::fromUtf8(text));
   companion_cheats_status(&st);
   for (i = 0; i < 4; i++)
      m_flags[i]->setChecked((st.flags & m_flags[i]->property("flag").toUInt()) != 0);
   if (m_pages->currentIndex() == 1)
      fillMatches();
   onSelection();
}

/* Changed elsewhere: what is shown follows */
void CheatsDialog::cheatsChanged(unsigned what)
{
   if (!isVisible())
      return;
   if (what & COMPANION_CHEATS_CHANGED_LIST)
   {
      if (m_editor)
         m_editor->hide();
      refresh();
   }
   else if (what & COMPANION_CHEATS_CHANGED_MATCHES)
      fillMatches();
}

int CheatsDialog::selectedCheat() const
{
   QModelIndexList rows = m_listView->selectionModel()->selectedRows();
   size_t cheat;
   if (rows.isEmpty())
      return -1;
   cheat = companion_cheats_view_cheat((size_t)rows.first().row());
   return cheat == (size_t)-1 ? -1 : (int)cheat;
}

void CheatsDialog::onFilterChanged()
{
   refresh();
}

/* The buttons that act on the selected cheat */
void CheatsDialog::onSelection()
{
   companion_cheats_row_t row;
   companion_cheats_status_t st;
   int cheat = selectedCheat();
   bool any  = cheat >= 0 && companion_cheats_row((size_t)cheat, &row);
   companion_cheats_status(&st);
   m_buttons[0]->setEnabled(any);
   m_buttons[1]->setEnabled(any && row.can_reset);
   m_buttons[2]->setEnabled(any && (st.flags & COMPANION_CHEATS_F_MOVABLE));
   m_buttons[3]->setEnabled(any && (st.flags & COMPANION_CHEATS_F_MOVABLE));
}

void CheatsDialog::act(int what, int cheat)
{
   if (cheat < 0 || !companion_cheats_action((enum companion_cheats_action)what,
            (size_t)cheat, NULL))
      return;
   if (what != COMPANION_CHEATS_TOGGLE && what != COMPANION_CHEATS_RESET && m_editor)
      m_editor->hide();
   refresh();
   if (what == COMPANION_CHEATS_MOVE_UP || what == COMPANION_CHEATS_MOVE_DOWN)
      m_listView->selectRow(what == COMPANION_CHEATS_MOVE_UP ? cheat - 1 : cheat + 1);
   else if (what == COMPANION_CHEATS_RESET && m_editor && m_editor->isVisible())
      buildEditor();
}

/* Apply, Edit (the button or a double click) and the selected cheat's */
void CheatsDialog::onButton()
{
   QVariant action = sender() ? sender()->property("action") : QVariant();
   if (!action.isValid() && sender() != m_listView)
   {
      companion_cheats_action(COMPANION_CHEATS_APPLY, 0, NULL);
      return;
   }
   if (!action.isValid() || action.toInt() < 0)
      editCheat(selectedCheat());
   else
      act(action.toInt(), selectedCheat());
}

void CheatsDialog::onManage(QAction *action)
{
   char dir[DIR_MAX_LENGTH];
   int what = action->data().toInt();
   QString path;
   if (what <= COMPANION_CHEATS_SAVE_AS)
   {
      QString title = QString::fromUtf8(companion_cheats_action_label(
               (enum companion_cheats_action)what));
      QString filter = QLatin1String("*.cht");
      companion_cheats_browse_dir(dir, sizeof(dir));
      path = what == COMPANION_CHEATS_SAVE_AS
         ? QFileDialog::getSaveFileName(this, title, QString::fromUtf8(dir), filter)
         : QFileDialog::getOpenFileName(this, title, QString::fromUtf8(dir), filter);
      if (path.isEmpty())
         return;
   }
   if (m_editor)
      m_editor->hide();
   companion_cheats_action((enum companion_cheats_action)what, 0,
         path.isEmpty() ? NULL : path.toUtf8().constData());
   refresh();
}

void CheatsDialog::onRowMenu(const QPoint &pos)
{
   int i;
   QMenu menu(this);
   QModelIndex index = m_listView->indexAt(pos);
   if (!index.isValid())
      return;
   m_listView->selectRow(index.row());
   for (i = COMPANION_CHEATS_ROW_FIRST; i <= COMPANION_CHEATS_ROW_LAST; i++)
      menu.addAction(QString::fromUtf8(companion_cheats_action_label(
                  (enum companion_cheats_action)i)))->setData(i);
   connect(&menu, SIGNAL(triggered(QAction*)), this, SLOT(onRowAction(QAction*)));
   menu.exec(m_listView->viewport()->mapToGlobal(pos));
}

void CheatsDialog::onRowAction(QAction *action)
{
   act(action->data().toInt(), selectedCheat());
}

void CheatsDialog::onFlag(bool on)
{
   companion_cheats_set_flag(sender()->property("flag").toUInt(), on);
   if (sender() == m_flags[2] || sender() == m_flags[3])
   {
      m_matches->reload();
      onSearchLabels();
   }
}

/* --- One cheat's fields: a window of their own, as Win32 and Cocoa --- */

void CheatsDialog::editCheat(int cheat)
{
   if (cheat < 0)
      return;
   if (!m_editor)
   {
      m_editor = new QDialog(this);
      new QFormLayout(m_editor);
   }
   m_editing = (size_t)cheat;
   buildEditor();
   m_editor->show();
   m_editor->raise();
}

void CheatsDialog::buildEditor()
{
   unsigned f, v;
   char text[64];
   companion_cheats_row_t row;
   QFormLayout *form = qobject_cast<QFormLayout*>(m_editor->layout());
   QPushButton *close;
   while (form->count())
   {
      QLayoutItem *item = form->takeAt(0);
      if (item->widget())
         item->widget()->deleteLater();
      delete item;
   }
   for (f = 0; f < COMPANION_CHEAT_FIELD_COUNT; f++)
   {
      companion_cheat_field_info_t info;
      QWidget *control;
      enum companion_cheat_field field = (enum companion_cheat_field)f;
      if (!companion_cheats_field(m_editing, field, &info))
         continue;
      if (info.kind == COMPANION_CHEAT_KIND_CHOICE)
      {
         QComboBox *c = new QComboBox(m_editor);
         for (v = info.min; v <= info.max; v++)
            c->addItem(QString::fromUtf8(companion_cheats_field_choice(field, v)));
         c->setCurrentIndex((int)(companion_cheats_field_value(m_editing, field) - info.min));
         connect(c, SIGNAL(currentIndexChanged(int)), this, SLOT(onFieldChoice(int)));
         control = c;
      }
      else if (info.kind == COMPANION_CHEAT_KIND_BOOL)
      {
         QCheckBox *c = new QCheckBox(m_editor);
         c->setChecked(companion_cheats_field_value(m_editing, field) != 0);
         connect(c, SIGNAL(toggled(bool)), this, SLOT(onFieldBool(bool)));
         control = c;
      }
      else
      {
         QLineEdit *e = new QLineEdit(QString::fromUtf8(companion_cheats_field_text(
                     m_editing, field, text, sizeof(text))), m_editor);
         connect(e, SIGNAL(editingFinished()), this, SLOT(onFieldText()));
         control = e;
      }
      control->setProperty("field", f);
      control->setMinimumWidth(300);
      form->addRow(QString::fromUtf8(msg_hash_to_str((enum msg_hash_enums)info.label)), control);
   }
   close = new QPushButton(QLatin1String("Close"), m_editor);
   connect(close, SIGNAL(clicked()), m_editor, SLOT(hide()));
   form->addRow(QString(), close);
   if (companion_cheats_row(m_editing, &row))
      m_editor->setWindowTitle(QString::fromUtf8(row.desc));
   m_editor->adjustSize();
}

/* A field was written: what the row shows, and other fields after a
 * change of the ones that decide which apply */
void CheatsDialog::fieldDone(QObject *control)
{
   companion_cheat_field_info_t info;
   if (     companion_cheats_field(m_editing, (enum companion_cheat_field)
               control->property("field").toUInt(), &info)
         && (info.flags & COMPANION_CHEAT_FIELD_RELAYOUT))
      QMetaObject::invokeMethod(this, "buildEditor", Qt::QueuedConnection);
   m_list->reload();
   onSelection();
}

void CheatsDialog::onFieldText()
{
   char text[64];
   QLineEdit *e = qobject_cast<QLineEdit*>(sender());
   enum companion_cheat_field f;
   if (!e)
      return;
   f = (enum companion_cheat_field)e->property("field").toUInt();
   companion_cheats_field_set_text(m_editing, f, e->text().toUtf8().constData());
   e->setText(QString::fromUtf8(companion_cheats_field_text(m_editing, f, text, sizeof(text))));
   fieldDone(e);
}

void CheatsDialog::onFieldChoice(int index)
{
   companion_cheat_field_info_t info;
   enum companion_cheat_field f = (enum companion_cheat_field)
      sender()->property("field").toUInt();
   if (index >= 0 && companion_cheats_field(m_editing, f, &info))
      companion_cheats_field_set_value(m_editing, f, info.min + (unsigned)index);
   fieldDone(sender());
}

void CheatsDialog::onFieldBool(bool on)
{
   companion_cheats_field_set_value(m_editing,
         (enum companion_cheat_field)sender()->property("field").toUInt(), on ? 1 : 0);
   fieldDone(sender());
}

/* --- The search page --------------------------------------------------- */

void CheatsDialog::onSearchToggled()
{
   bool on = m_pages->currentIndex() == 0;
   m_pages->setCurrentIndex(on ? 1 : 0);
   m_searchButton->setText(QString::fromUtf8(msg_hash_to_str(on
               ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK
               : MENU_ENUM_LABEL_VALUE_CHEAT_START_OR_CONT)));
   if (on)
   {
      companion_cheats_status_t st;
      companion_cheats_status(&st);
      if (!(st.flags & COMPANION_CHEATS_F_SEARCHING))
         companion_cheats_search_start();
      fillMatches();
   }
   else
      refresh();
}

/* The search's state: its size, the matches, the count */
void CheatsDialog::fillMatches()
{
   char text[96];
   companion_cheats_status_t st;
   companion_cheats_status(&st);
   if (m_sizes->button((int)st.search_size))
      m_sizes->button((int)st.search_size)->setChecked(true);
   m_matches->reload();
   companion_cheats_text(COMPANION_CHEATS_TEXT_MATCHES, text, sizeof(text));
   m_count->setText(QString::fromUtf8(text));
   onSearchLabels();
}

/* The comparisons' wording with the value in it, and what may run */
void CheatsDialog::onSearchLabels()
{
   int i;
   char text[160];
   QByteArray value                  = m_value->text().toUtf8();
   enum companion_cheats_search kind = (enum companion_cheats_search)m_compare->checkedId();
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
   {
      companion_cheats_search_label((enum companion_cheats_search)i,
            value.constData(), text, sizeof(text));
      m_compare->button(i)->setText(QString::fromUtf8(text));
   }
   m_value->setEnabled(companion_cheats_search_uses_value(kind));
   m_run->setEnabled(companion_cheats_search_ready(kind, value.constData()));
   m_add->setEnabled(m_matchView->selectionModel()->hasSelection());
}

/* Search, or Add: the two buttons of the page that act on the matches */
void CheatsDialog::onSearchRun()
{
   if (sender() == m_add)
   {
      matchesEach(true);
      return;
   }
   if (companion_cheats_search_run((enum companion_cheats_search)m_compare->checkedId(),
            m_value->text().toUtf8().constData()))
      fillMatches();
}

void CheatsDialog::onSearchReset()
{
   companion_cheats_search_start();
   fillMatches();
}

/* A new size starts the search over */
void CheatsDialog::onSearchSize(int size)
{
   companion_cheats_search_set_size((unsigned)size);
   fillMatches();
}

/* Each selected match, in order: a cheat on it, or out of the matches */
void CheatsDialog::matchesEach(bool add)
{
   int i;
   size_t removed       = 0;
   QModelIndexList rows = m_matchView->selectionModel()->selectedRows();
   std::sort(rows.begin(), rows.end());
   for (i = 0; i < rows.size(); i++)
   {
      if (add)
         companion_cheats_match_add((size_t)rows[i].row());
      else if (companion_cheats_match_remove((size_t)rows[i].row() - removed))
         removed++;
   }
   if (!add)
   {
      m_matchView->clearSelection();
      fillMatches();
   }
}

void CheatsDialog::onMatchesMenu(const QPoint &pos)
{
   char text[96];
   QMenu menu(this);
   QAction *add, *remove, *all, *chosen;
   add    = menu.addAction(QString::fromUtf8(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADD)));
   remove = menu.addAction(QString::fromUtf8(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_REMOVE_MATCH)));
   companion_cheats_text(COMPANION_CHEATS_TEXT_ADD_ALL, text, sizeof(text));
   all    = menu.addAction(QString::fromUtf8(text));
   chosen = menu.exec(m_matchView->viewport()->mapToGlobal(pos));
   if (chosen == add || chosen == remove)
      matchesEach(chosen == add);
   else if (chosen == all)
      companion_cheats_match_add_all();
}
#endif

/* the window whose capture of a controller button is under way */
ControlsDialog *ControlsDialog::s_detect = NULL;

ControlsDialog::ControlsDialog(QWidget *parent) :
   QDialog(parent)
   ,m_scrollArea(new QScrollArea(this))
   ,m_remapLabel()
   ,m_detectButton()
   ,m_sized(false)
{
   companion_controls_init(&m_controls);
   QVBoxLayout *dialogLayout = new QVBoxLayout(this);

   setWindowTitle(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_CORE_INPUT_REMAPPING_OPTIONS));
   setObjectName("controlsDialog");
   resize(760, 560);
   m_scrollArea->setWidgetResizable(true);
   dialogLayout->addWidget(m_scrollArea);
   buildLayout();
}

ControlsDialog::~ControlsDialog()
{
   if (s_detect == this)
      s_detect = NULL;
}

void ControlsDialog::hideEvent(QHideEvent *event)
{
   stopDetection();
   QDialog::hideEvent(event);
}

void ControlsDialog::showEvent(QShowEvent *event)
{
   if (qt_dialog_restore_geometry(this, COMPANION_WINDOW_CONTROLS))
      m_sized = true;
   QDialog::showEvent(event);
}

void ControlsDialog::resizeEvent(QResizeEvent *event)
{
   QDialog::resizeEvent(event);
   qt_dialog_persist_geometry(this, COMPANION_WINDOW_CONTROLS);
}

void ControlsDialog::moveEvent(QMoveEvent *event)
{
   QDialog::moveEvent(event);
   qt_dialog_persist_geometry(this, COMPANION_WINDOW_CONTROLS);
}

/* Coming back from RetroArch's own menu, which may have changed them,
 * shows the remaps as they are, in place: the click that brings the
 * window back lands on the row it was aimed at. */
void ControlsDialog::changeEvent(QEvent *event)
{
   if (     event->type() == QEvent::ActivationChange
         && isActiveWindow()
         && isVisible()
         && s_detect != this)
      refreshRows();
   QDialog::changeEvent(event);
}

/* The first time it is opened it is made as big as what it shows,
 * within the screen it is on. */
void ControlsDialog::reload()
{
   buildLayout();
   if (!m_sized && isVisible() && m_scrollArea->widget())
   {
      QScreen *screen = windowHandle() ? windowHandle()->screen()
         : QGuiApplication::primaryScreen();
      QSize want      = m_scrollArea->widget()->sizeHint()
         + (size() - m_scrollArea->viewport()->size());
      m_sized         = true;
      if (screen)
      {
         QRect room = screen->availableGeometry();
         want       = want.boundedTo(QSize(room.width()  * 9 / 10,
                  room.height() * 9 / 10));
      }
      resize(want.expandedTo(size()));
   }
}

void ControlsDialog::stopDetection()
{
   if (s_detect == this)
      s_detect = NULL;
   if (m_detectButton)
      m_detectButton->setText(m_detectButton->property("idle").toString());
   m_detectButton     = NULL;
   companion_controls_detect_stop(&m_controls);
}

/* Once a frame: the capture of a controller button under way. */
void ControlsDialog::detectIterate(void)
{
   ControlsDialog *dialog = s_detect;

   if (dialog && companion_controls_detect_iterate(&dialog->m_controls))
   {
      dialog->stopDetection();
      dialog->refreshRows();
   }
}

void ControlsDialog::onPortChanged(int index)
{
   if (index < 0 || index >= MAX_USERS)
      return;
   m_controls.user = (unsigned)index;
   buildLayout();
}

void ControlsDialog::onMappedPortChanged(int index)
{
   QComboBox *combo = qobject_cast<QComboBox*>(sender());

   if (!combo || index < 0)
      return;
   companion_controls_set_remap_port(&m_controls,
         combo->itemData(index).toUInt());
   buildLayout();
}

void ControlsDialog::onDeviceChanged(int index)
{
   QComboBox *combo = qobject_cast<QComboBox*>(sender());

   if (!combo || index < 0)
      return;
   companion_controls_set_device(&m_controls,
         combo->itemData(index).toUInt());
   buildLayout();
}

void ControlsDialog::onDetectClicked()
{
   QPushButton *button = qobject_cast<QPushButton*>(sender());

   if (!button)
      return;
   stopDetection();
   m_detectButton = button;
   companion_controls_detect_start(&m_controls,
         button->property("descriptor").toUInt(),
         button->property("keyboard").toBool());
   s_detect       = this;
   button->setText(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CONTROLS_DETECT));
}

/* no controller button gives the core input (or a keyboard device's
 * key) */
void ControlsDialog::onClearClicked()
{
   QPushButton *button = qobject_cast<QPushButton*>(sender());

   if (!button)
      return;
   companion_controls_clear(&m_controls,
         button->property("descriptor").toUInt(),
         button->property("keyboard").toBool());
   refreshRows();
}

/* the RetroPad's own input of the same number gives it, and no other */
void ControlsDialog::onDefaultClicked()
{
   QPushButton *button = qobject_cast<QPushButton*>(sender());

   if (!button)
      return;
   companion_controls_set_default(&m_controls,
         button->property("descriptor").toUInt());
   refreshRows();
}

void ControlsDialog::onSettingsClicked()
{
   m_controls.settings_page = !m_controls.settings_page;
   buildLayout();
}

void ControlsDialog::onActionsAboutToShow()
{
   qt_companion_actions_fill(qobject_cast<QMenu*>(sender()));
}

void ControlsDialog::onActionTriggered(QAction *action)
{
   if (qt_companion_action_run(this, action))
      QTimer::singleShot(0, this, SLOT(reload()));
}

void ControlsDialog::buildSettingsPage(QVBoxLayout *outer)
{
#ifdef HAVE_MENU
   QHBoxLayout *columns = new QHBoxLayout;
   QVBoxLayout *left = new QVBoxLayout;
   QVBoxLayout *right = new QVBoxLayout;
   SettingsGroup *turboGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_TURBO_FIRE_SETTINGS));
   SettingsGroup *hapticGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_HAPTIC_FEEDBACK_SETTINGS));
   SettingsGroup *analogGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CONTROLS_ANALOG));
   SettingsGroup *groups[3];
   unsigned g;

   groups[COMPANION_CONTROLS_GROUP_TURBO]  = turboGroup;
   groups[COMPANION_CONTROLS_GROUP_HAPTIC] = hapticGroup;
   groups[COMPANION_CONTROLS_GROUP_ANALOG] = analogGroup;
   for (g = 0; g < 3; g++)
   {
      rarch_setting_t *list[COMPANION_CONTROLS_SETTINGS_MAX];
      size_t i, n = companion_controls_settings(
            (enum companion_controls_group)g, m_controls.user, list, ARRAY_SIZE(list));
      for (i = 0; i < n; i++)
         groups[g]->add(list[i]);
   }

   left->addWidget(turboGroup);
   left->addWidget(hapticGroup);
   right->addWidget(analogGroup);
   left->addStretch();
   right->addStretch();
   columns->addLayout(left, 1);
   columns->addLayout(right, 1);
   outer->addLayout(columns);
#else
   outer->addWidget(new QLabel(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_ITEMS)));
#endif
   outer->addStretch();
}

#ifdef HAVE_MENU
/* A list as wide as its widest entry, rather than cut to its box's. */
static void controls_combo_fit(QComboBox *combo)
{
   QAbstractItemView *view = combo->view();
   combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
   view->setTextElideMode(Qt::ElideNone);
   view->setMinimumWidth(view->sizeHintForColumn(0)
         + 2 * view->frameWidth()
         + combo->style()->pixelMetric(QStyle::PM_ScrollBarExtent));
}

/* The port's row: which port it is, the core port it is mapped to,
 * that port's device type and the analog to digital mode, all as the
 * menu's Port Controls has them. */
static void controls_port_row(ControlsDialog *dialog, QVBoxLayout *outer,
      QWidget *contents, const companion_controls_t *c)
{
   char s[NAME_MAX_LENGTH];
   unsigned i;
   QHBoxLayout *row         = new QHBoxLayout();
   QComboBox *portCombo     = new QComboBox(contents);
   QComboBox *mappedCombo   = new QComboBox(contents);
   QComboBox *deviceCombo   = new QComboBox(contents);
   rarch_setting_t *adc     = companion_controls_adc_setting(c);
   unsigned mapped_port     = companion_controls_mapped_port(c);
   size_t types             = companion_controls_device_count(c);
   QFont font               = portCombo->font();

   mappedCombo->addItem(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE),
         (uint)MAX_USERS);
   for (i = 0; i < MAX_USERS; i++)
   {
      QString port;
      companion_controls_port_label(i, s, sizeof(s));
      port = QString::fromUtf8(s);
      portCombo->addItem(port);
      mappedCombo->addItem(port, (uint)i);
   }
   portCombo->setCurrentIndex((int)c->user);
   font.setBold(true);
   portCombo->setFont(font);
   mappedCombo->setCurrentIndex(mappedCombo->findData(
            (uint)companion_controls_remap_port(c)));
   snprintf(s, sizeof(s), msg_hash_to_str(MENU_ENUM_SUBLABEL_INPUT_REMAP_PORT),
         c->user + 1);
   mappedCombo->setToolTip(QString::fromUtf8(s));

   if (mapped_port < MAX_USERS)
   {
      for (i = 0; i < types; i++)
      {
         unsigned device;
         bool current;
         char name[NAME_MAX_LENGTH];
         if (!companion_controls_device(c, i, &device, name, sizeof(name),
                  &current))
            break;
         deviceCombo->addItem(QString::fromUtf8(name), (uint)device);
         if (current)
            deviceCombo->setCurrentIndex((int)i);
      }
   }
   else
   {
      deviceCombo->addItem(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE));
      deviceCombo->setEnabled(false);
   }
   deviceCombo->setToolTip(msg_hash_to_str(
            MENU_ENUM_SUBLABEL_INPUT_DEVICE_TYPE));

   controls_combo_fit(portCombo);
   controls_combo_fit(mappedCombo);
   controls_combo_fit(deviceCombo);
   row->addWidget(portCombo);
   row->addWidget(new QLabel(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_INPUT_REMAP_PORT), contents));
   row->addWidget(mappedCombo);
   row->addWidget(new QLabel(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_INPUT_DEVICE_TYPE), contents));
   row->addWidget(deviceCombo);
   if (adc)
   {
      row->addWidget(new QLabel(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_INPUT_ADC_TYPE), contents));
      UIntComboBox *adcCombo = new UIntComboBox(adc, contents);
      controls_combo_fit(adcCombo);
      row->addWidget(adcCombo);
   }
   row->addStretch();
   outer->addLayout(row);

   QObject::connect(portCombo, SIGNAL(currentIndexChanged(int)),
         dialog, SLOT(onPortChanged(int)));
   QObject::connect(mappedCombo, SIGNAL(currentIndexChanged(int)),
         dialog, SLOT(onMappedPortChanged(int)));
   QObject::connect(deviceCombo, SIGNAL(currentIndexChanged(int)),
         dialog, SLOT(onDeviceChanged(int)));
}

/* the core's name and the controller the port's input comes from */
static void controls_title_row(QFormLayout *form, QWidget *contents,
      const companion_controls_t *c)
{
   char core[NAME_MAX_LENGTH];
   char s[NAME_MAX_LENGTH + 64];
   QWidget *titleWidget   = new QWidget(contents);
   QHBoxLayout *title     = new QHBoxLayout(titleWidget);
   QLabel *coreTitle;
   QLabel *controller;
   QFont font;

   companion_controls_title(c, core, sizeof(core), s, sizeof(s));
   coreTitle  = new QLabel(QString::fromUtf8(core), contents);
   controller = new QLabel(QString::fromUtf8(s), titleWidget);
   font       = coreTitle->font();
   font.setBold(true);
   controller->setFont(font);
   controller->setAlignment(Qt::AlignCenter);
   font.setPointSize(font.pointSize() + 1);
   coreTitle->setFont(font);
   title->setContentsMargins(0, 0, 0, 0);
   title->addWidget(controller, 1);
   /* centred over the input buttons, the Clear and Default columns
    * aside */
   title->addSpacing(180);
   form->addRow(coreTitle, titleWidget);
}

/* A row per input: the controller buttons that give it, set by
 * pressing one; the input's Clear and, where it has one, Default. */
static bool controls_rows(ControlsDialog *dialog, QFormLayout *form,
      QWidget *contents, const companion_controls_t *c)
{
   size_t cursor = 0;
   companion_controls_row_t r;
   bool any = false;

   while (companion_controls_row_next(c, &cursor, &r, true))
   {
      QString mapped       = QString::fromUtf8(r.mapped);
      QHBoxLayout *row     = new QHBoxLayout();
      QPushButton *button  = new QPushButton(mapped, contents);
      QPushButton *clear   = new QPushButton(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_CLEAR_SETTING), contents);

      any = true;
      button->setProperty("descriptor", r.descriptor);
      button->setProperty("keyboard", r.keyboard);
      button->setProperty("idle", mapped);
      button->setToolTip(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_CONTROLS_DETECT_TIP));
      clear->setProperty("descriptor", r.descriptor);
      QObject::connect(button, SIGNAL(clicked()), dialog,
            SLOT(onDetectClicked()));
      QObject::connect(clear, SIGNAL(clicked()), dialog,
            SLOT(onClearClicked()));
      clear->setProperty("keyboard", r.keyboard);
      row->addWidget(button, 1);
      row->addWidget(clear);
      if (r.has_default)
      {
         QPushButton *reset = new QPushButton(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_BIND_DEFAULT), contents);
         reset->setProperty("descriptor", r.descriptor);
         QObject::connect(reset, SIGNAL(clicked()), dialog,
               SLOT(onDefaultClicked()));
         row->addWidget(reset);
      }
      form->addRow(QString::fromUtf8(r.label), row);
   }
   return any;
}
#endif

void ControlsDialog::buildLayout()
{
   QWidget *contents           = new QWidget();
   QVBoxLayout *outer          = new QVBoxLayout(contents);
   QHBoxLayout *top            = new QHBoxLayout();
   QPushButton *settingsButton = new QPushButton(msg_hash_to_str(
            m_controls.settings_page
            ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK
            : MENU_ENUM_LABEL_VALUE_SETTINGS_TAB), contents);

   stopDetection();
   if (m_controls.user >= MAX_USERS)
      m_controls.user = 0;
   settingsButton->setAutoDefault(false);
   connect(settingsButton, SIGNAL(clicked()), this, SLOT(onSettingsClicked()));

   if (m_controls.settings_page)
   {
      top->addStretch();
      top->addWidget(settingsButton);
      outer->addLayout(top);
      buildSettingsPage(outer);
   }
   else
   {
#ifdef HAVE_MENU
      QFormLayout *form           = new QFormLayout();
      QLabel *file                = NULL;
      const char *label, *path;
      size_t remaps               = companion_core_actions_file(
            ui_companion_qt_core(), COMPANION_ACTIONS_REMAPS, &label, &path);
      QHBoxLayout *manage         = qt_companion_actions_row(this,
            COMPANION_ACTIONS_REMAPS,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_REMAP_FILE_MANAGER_LIST),
            remaps, label, path, &file);

      m_remapLabel = file;
      if (manage)
         top->addLayout(manage, 1);
      top->addWidget(settingsButton);
      outer->addLayout(top);

      controls_port_row(this, outer, contents, &m_controls);

      companion_controls_mark_built(&m_controls);
      if (companion_controls_mapped_port(&m_controls) < MAX_USERS)
         controls_title_row(form, contents, &m_controls);
      if (!controls_rows(this, form, contents, &m_controls))
         form->addRow(new QLabel(msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_QT_CONTROLS_NO_MAPPING), contents));
      outer->addLayout(form);
#else
      top->addStretch();
      top->addWidget(settingsButton);
      outer->addLayout(top);
      outer->addWidget(new QLabel(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_NO_ITEMS), contents));
#endif
      outer->addStretch();
   }

   /* in the same place in the list as before */
   {
      int x = m_scrollArea->horizontalScrollBar()->value();
      int y = m_scrollArea->verticalScrollBar()->value();
      if (m_scrollArea->widget())
         m_scrollArea->takeWidget()->deleteLater();
      m_scrollArea->setWidget(contents);
      m_scrollArea->horizontalScrollBar()->setValue(x);
      m_scrollArea->verticalScrollBar()->setValue(y);
   }
}

/* On show: the first time sized to fit (reload), after that the rows
 * kept when they are still the same rows */
void ControlsDialog::refresh()
{
   if (!m_sized || !m_scrollArea->widget())
      reload();
   else
      refreshRows();
}

/* The rows' controller inputs and the active remap file as they are
 * now, without building the rows again; built again only for another
 * core, mapped port or device type. */
void ControlsDialog::refreshRows()
{
#ifdef HAVE_MENU
   int i;
   QList<QPushButton*> buttons;

   if (     m_controls.settings_page
         || !m_scrollArea->widget()
         || companion_controls_stale(&m_controls))
   {
      buildLayout();
      return;
   }
   if (m_remapLabel)
   {
      const char *label, *path;
      companion_core_actions_file(ui_companion_qt_core(),
            COMPANION_ACTIONS_REMAPS, &label, &path);
      qt_companion_actions_refresh(m_remapLabel, path);
   }
   buttons = m_scrollArea->widget()->findChildren<QPushButton*>();
   for (i = 0; i < buttons.size(); i++)
   {
      QPushButton *button = buttons.at(i);
      char mapped[COMPANION_CONTROLS_BIND_LEN];
      QString text;
      if (!button->property("idle").isValid() || button == m_detectButton)
         continue;
      companion_controls_mapped_text(&m_controls,
            button->property("descriptor").toUInt(),
            button->property("keyboard").toBool(),
            mapped, sizeof(mapped));
      text = QString::fromUtf8(mapped);
      button->setProperty("idle", text);
      button->setText(text);
   }
#else
   buildLayout();
#endif
}

CoreOptionsDialog::CoreOptionsDialog(QWidget *parent) :
   QDialog(parent)
   ,m_layout()
   ,m_scrollArea()
   ,m_optionsFile()
   ,m_overrideFile()
   ,m_serial(0)
   ,m_buildExtrasHash(0)
   ,m_layoutBuilt(false)
{
   setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_OPTIONS));
   setObjectName("coreOptionsDialog");

   resize(720, 480);

   QTimer::singleShot(0, this, SLOT(clearLayout()));
}

CoreOptionsDialog::~CoreOptionsDialog() { }

void CoreOptionsDialog::showEvent(QShowEvent *event)
{
   qt_dialog_restore_geometry(this, COMPANION_WINDOW_CORE_OPTIONS);
   QDialog::showEvent(event);
}

void CoreOptionsDialog::moveEvent(QMoveEvent *event)
{
   QDialog::moveEvent(event);
   qt_dialog_persist_geometry(this, COMPANION_WINDOW_CORE_OPTIONS);
}

void CoreOptionsDialog::resizeEvent(QResizeEvent *event)
{
   QDialog::resizeEvent(event);

   qt_dialog_persist_geometry(this, COMPANION_WINDOW_CORE_OPTIONS);

   if (!m_scrollArea)
      return;

   m_scrollArea->resize(event->size());

   emit resized(event->size());
}

void CoreOptionsDialog::closeEvent(QCloseEvent *event)
{
   QDialog::closeEvent(event);

   emit closed();
}

void CoreOptionsDialog::paintEvent(QPaintEvent *event)
{
   QStyleOption o;
   QPainter p;
   o.initFrom(this);
   p.begin(this);
   style()->drawPrimitive(
      QStyle::PE_Widget, &o, &p, this);
   p.end();

   QDialog::paintEvent(event);
}

void CoreOptionsDialog::clearLayout()
{
   QWidget *widget = NULL;
   m_layoutBuilt   = false;

   if (m_scrollArea)
   {
      int i;
      QList<QObject*> children = this->children();
      for (i = 0; i < children.size(); i++)
         children[i]->deleteLater();
   }

   m_layout = new QVBoxLayout();

   widget = new QWidget();
   widget->setLayout(m_layout);
   widget->setObjectName("coreOptionsWidget");

   m_scrollArea = new QScrollArea();

   m_scrollArea->setParent(this);
   m_scrollArea->setWidgetResizable(true);
   m_scrollArea->setWidget(widget);
   m_scrollArea->setObjectName("coreOptionsScrollArea");
   m_scrollArea->show();
}

void CoreOptionsDialog::reload()
{
   buildLayout();
}

/* RetroArch says the options changed: values move in place, anything
 * else lays the dialog out again */
void CoreOptionsDialog::refresh()
{
   companion_core_t *core = ui_companion_qt_core();
   unsigned serial;
   companion_option_extras_t ex;
   uint32_t extras;
   companion_core_option_rows(core, &serial);
   /* the Manage and Overrides lists built once, for both paths */
   extras = companion_core_option_extras(core, &ex);
   if (     !m_layoutBuilt
         || serial != m_serial
         || extras != m_buildExtrasHash)
      buildLayoutWith(&ex, extras);
   else
   {
      companion_core_option_take_changed(core);
      syncOptionsWith(&ex, extras);
   }
}

void CoreOptionsDialog::syncOptions()
{
   companion_option_extras_t ex;
   uint32_t extras;
   if (!isVisible())
      return;
   extras = companion_core_option_extras(ui_companion_qt_core(), &ex);
   syncOptionsWith(&ex, extras);
}

void CoreOptionsDialog::syncOptionsWith(const companion_option_extras_t *ex,
      uint32_t extras)
{
   int i;
   unsigned serial;
   QList<QComboBox*> combos;
   companion_core_t *core = ui_companion_qt_core();

   if (!isVisible())
      return;
   companion_core_option_rows(core, &serial);
   if (serial != m_serial)
   {
      buildLayoutWith(ex, extras);
      return;
   }
   combos = findChildren<QComboBox*>(QLatin1String("coreOptionComboBox"));
   for (i = 0; i < combos.size(); i++)
   {
      int current = (int)companion_core_option_current(core,
            combos[i]->property("option").toUInt());
      if (combos[i]->currentIndex() != current)
      {
         combos[i]->blockSignals(true);
         combos[i]->setCurrentIndex(current);
         combos[i]->blockSignals(false);
      }
   }
   qt_companion_actions_refresh(m_optionsFile, ex->options_file);
   qt_companion_actions_refresh(m_overrideFile, ex->overrides_file);
}

void CoreOptionsDialog::onCoreOptionComboBoxCurrentIndexChanged(int index)
{
   QComboBox *combo_box = qobject_cast<QComboBox*>(sender());
   if (combo_box && index >= 0)
      companion_core_option_set(ui_companion_qt_core(),
            combo_box->property("option").toUInt(), (size_t)index);
}

void CoreOptionsDialog::onCoreOptionResetClicked()
{
   QToolButton *button  = qobject_cast<QToolButton*>(sender());
   QComboBox *combo_box = button
      ? button->property("comboBox").value<QComboBox*>() : NULL;
   if (!combo_box)
      return;
   companion_core_option_reset(ui_companion_qt_core(),
         combo_box->property("option").toUInt());
   syncOptions();
}

void CoreOptionsDialog::onCategoryToggled(bool on)
{
   companion_core_option_category_set_open(ui_companion_qt_core(),
         sender()->property("categoryKey").toString().toUtf8().constData(),
         on);
}

void CoreOptionsDialog::onActionsAboutToShow()
{
   qt_companion_actions_fill(qobject_cast<QMenu*>(sender()));
}

void CoreOptionsDialog::onActionTriggered(QAction *action)
{
   if (qt_companion_action_run(this, action))
      QTimer::singleShot(0, this, SLOT(reload()));
}

void CoreOptionsDialog::addOptionRow(QFormLayout *form,
      const companion_option_row_t *row)
{
   size_t v, n;
   companion_core_t *core   = ui_companion_qt_core();
   QHBoxLayout *comboLayout = new QHBoxLayout();
   QLabel *descLabel        = new QLabel(QString::fromUtf8(row->desc), this);
   QComboBox *combo_box     = new QComboBox(this);
   QToolButton *resetButton = new QToolButton(this);

   combo_box->setObjectName("coreOptionComboBox");
   combo_box->setProperty("option", (uint)row->option);
   n = companion_core_option_value_count(core, row->option);
   for (v = 0; v < n; v++)
      combo_box->addItem(QString::fromUtf8(
               companion_core_option_value_label(core, row->option, v)));
   combo_box->setCurrentIndex(
         (int)companion_core_option_current(core, row->option));
   if (*row->info)
   {
      descLabel->setToolTip(qt_companion_tip(row->info));
      combo_box->setToolTip(descLabel->toolTip());
   }
   connect(combo_box, SIGNAL(currentIndexChanged(int)),
         this, SLOT(onCoreOptionComboBoxCurrentIndexChanged(int)));

   resetButton->setObjectName("resetButton");
   resetButton->setDefaultAction(new QAction(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET), this));
   resetButton->setProperty("comboBox", QVariant::fromValue(combo_box));
   connect(resetButton, SIGNAL(clicked()),
         this, SLOT(onCoreOptionResetClicked()));

   comboLayout->addWidget(combo_box);
   comboLayout->addWidget(resetButton);
   form->addRow(descLabel, comboLayout);
}

void CoreOptionsDialog::buildLayout()
{
   companion_option_extras_t ex;
   uint32_t extras = companion_core_option_extras(ui_companion_qt_core(), &ex);
   buildLayoutWith(&ex, extras);
}

void CoreOptionsDialog::buildLayoutWith(const companion_option_extras_t *ex,
      uint32_t extras)
{
   size_t r, n;
   companion_option_row_t row;
   QFormLayout *form      = NULL;
   QFormLayout *catForm   = NULL;
   QHBoxLayout *header    = NULL;
   QLabel *file           = NULL;
   companion_core_t *core = ui_companion_qt_core();

   clearLayout();
   companion_core_option_take_changed(core);

   if ((header = qt_companion_actions_row(this, COMPANION_ACTIONS_CORE_OPTIONS,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_OPTION_OVERRIDE_LIST),
               ex->options, ex->options_label, ex->options_file, &file)))
      m_layout->addLayout(header);
   m_optionsFile = file;

   n = companion_core_option_rows(core, &m_serial);
   for (r = 0; r < n; r++)
   {
      if (!companion_core_option_row(core, r, &row))
         break;
      if (row.kind == COMPANION_OPTION_ROW_CATEGORY)
      {
         QPushButton *button = new QPushButton(
               QString::fromUtf8(row.desc), this);
         QWidget *members    = new QWidget(this);
         QVBoxLayout *inner  = new QVBoxLayout(members);
         QString key         = QString::fromUtf8(row.key);
         bool open           = companion_core_option_category_open(core,
               row.key);

         button->setCheckable(true);
         button->setChecked(open);
         button->setProperty("categoryKey", key);
         if (*row.info)
            button->setToolTip(qt_companion_tip(row.info));
         inner->setContentsMargins(12, 4, 0, 4);
         catForm = new QFormLayout();
         inner->addLayout(catForm);
         members->setVisible(open);
         connect(button, SIGNAL(toggled(bool)), members, SLOT(setVisible(bool)));
         connect(button, SIGNAL(toggled(bool)), this, SLOT(onCategoryToggled(bool)));
         m_layout->addWidget(button);
         m_layout->addWidget(members);
         form = NULL;
      }
      else if (row.heading != (size_t)-1 && catForm)
         addOptionRow(catForm, &row);
      else
      {
         /* top-level options after a category start a form of their own */
         if (!form)
         {
            form = new QFormLayout();
            m_layout->addLayout(form);
         }
         addOptionRow(form, &row);
      }
   }

   if (!n)
   {
      QLabel *noParamsLabel = new QLabel(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_NO_CORE_OPTIONS_AVAILABLE), this);
      noParamsLabel->setAlignment(Qt::AlignCenter);
      m_layout->addWidget(noParamsLabel);
   }

   if ((header = qt_companion_actions_row(this, COMPANION_ACTIONS_OVERRIDES,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QUICK_MENU_OVERRIDE_OPTIONS),
               ex->overrides, ex->overrides_label, ex->overrides_file, &file)))
   {
      size_t i, len;
      const char *layer;
      QFrame *line = new QFrame(this);
      line->setFrameShape(QFrame::HLine);
      line->setFrameShadow(QFrame::Sunken);
      m_layout->addWidget(line);
      m_layout->addLayout(header);
      /* each file in effect, in the order applied; a link opens it */
      for (i = 0; (len = companion_core_override_layer(core, i, &layer)); i++)
      {
         QString path = QString::fromUtf8(layer, (int)len);
         QLabel *file = new QLabel(QLatin1String("<a href=\"")
               + QUrl::fromLocalFile(path).toString()
               + QLatin1String("\">") + path + QLatin1String("</a>"), this);
         file->setTextFormat(Qt::RichText);
         file->setOpenExternalLinks(true);
         m_layout->addWidget(file);
      }
   }

   m_overrideFile = file;
   m_buildExtrasHash = extras;
   m_layoutBuilt     = true;

   m_layout->addItem(new QSpacerItem(20, 20,
            QSizePolicy::Minimum, QSizePolicy::Expanding));

   resize(width() + 1, height());
   show();
   resize(width() - 1, height());
}

#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
/* Parameter @id's index in the menu shader, where the companion edits
 * it; the live shader is reached from there */
static int qt_shader_param_index(const QByteArray &id)
{
   unsigned i;
   struct video_shader *shader = menu_shader_get();
   for (i = 0; shader && i < shader->num_parameters; i++)
      if (string_is_equal(shader->parameters[i].id, id.constData()))
         return (int)i;
   return -1;
}

ShaderParamsDialog::ShaderParamsDialog(QWidget *parent) :
   QDialog(parent)
   ,m_layout()
   ,m_scrollArea()
   ,m_simResWidth()
   ,m_simResHeight()
   ,m_reloadDue(false)
   ,m_layoutBuilt(false)
   ,m_builtStructure(0)
{
   setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS));
   setObjectName("shaderParamsDialog");

   resize(720, 480);

   QTimer::singleShot(0, this, SLOT(clearLayout()));
}

ShaderParamsDialog::~ShaderParamsDialog()
{
}

void ShaderParamsDialog::showEvent(QShowEvent *event)
{
   qt_dialog_restore_geometry(this, COMPANION_WINDOW_SHADER_PARAMS);
   QDialog::showEvent(event);
}

void ShaderParamsDialog::moveEvent(QMoveEvent *event)
{
   QDialog::moveEvent(event);
   qt_dialog_persist_geometry(this, COMPANION_WINDOW_SHADER_PARAMS);
}

void ShaderParamsDialog::resizeEvent(QResizeEvent *event)
{
   QDialog::resizeEvent(event);

   qt_dialog_persist_geometry(this, COMPANION_WINDOW_SHADER_PARAMS);

   if (!m_scrollArea)
      return;

   m_scrollArea->resize(event->size());

   emit resized(event->size());
}

void ShaderParamsDialog::closeEvent(QCloseEvent *event)
{
   QDialog::closeEvent(event);

   emit closed();
}

void ShaderParamsDialog::paintEvent(QPaintEvent *event)
{
   QStyleOption o;
   QPainter p;
   o.initFrom(this);
   p.begin(this);
   style()->drawPrimitive(
      QStyle::PE_Widget, &o, &p, this);
   p.end();

   QDialog::paintEvent(event);
}

void ShaderParamsDialog::clearLayout()
{
   QWidget *widget = NULL;
   m_layoutBuilt   = false;

   if (m_scrollArea)
   {
      {
         QList<QObject*> _children = children();
         for (int _i = 0; _i < _children.size(); _i++)
            delete _children[_i];
      }
   }

   m_layout = new QVBoxLayout();

   widget   = new QWidget();
   widget->setLayout(m_layout);
   widget->setObjectName("shaderParamsWidget");

   m_scrollArea = new QScrollArea();

   m_scrollArea->setParent(this);
   m_scrollArea->setWidgetResizable(true);
   m_scrollArea->setWidget(widget);
   m_scrollArea->setObjectName("shaderParamsScrollArea");
   m_scrollArea->show();
}

void ShaderParamsDialog::getShaders(struct video_shader **menu_shader, struct video_shader **video_shader)
{
   video_shader_ctx_t shader_info = {0};
   struct video_shader    *shader = menu_shader_get();

   if (menu_shader)
   {
      if (shader)
         *menu_shader = shader;
      else
         *menu_shader = NULL;
   }

   if (video_shader)
   {
      if (shader)
         *video_shader = shader_info.data;
      else
         *video_shader = NULL;
   }

   if (video_shader)
   {
      if (!video_shader_driver_get_current_shader(&shader_info))
      {
         *video_shader = NULL;
         return;
      }

      if (!shader_info.data || shader_info.data->num_parameters > GFX_MAX_PARAMETERS)
      {
         *video_shader = NULL;
         return;
      }

      if (shader_info.data)
         *video_shader = shader_info.data;
      else
         *video_shader = NULL;
   }
}

void ShaderParamsDialog::onFilterComboBoxIndexChanged(int)
{
   companion_shader_pass_t pass;
   companion_core_t *core = ui_companion_qt_core();
   QComboBox *comboBox    = qobject_cast<QComboBox*>(sender());
   size_t i               = comboBox ? comboBox->property("pass").toUInt() : 0;
   if (comboBox && companion_core_shader_pass(core, i, &pass))
      companion_core_shader_pass_set(core, i,
            comboBox->currentData().toUInt(), pass.scale);
}

void ShaderParamsDialog::onScaleComboBoxIndexChanged(int)
{
   companion_shader_pass_t pass;
   companion_core_t *core = ui_companion_qt_core();
   QComboBox *comboBox    = qobject_cast<QComboBox*>(sender());
   size_t i               = comboBox ? comboBox->property("pass").toUInt() : 0;
   if (comboBox && companion_core_shader_pass(core, i, &pass))
      companion_core_shader_pass_set(core, i, pass.filter,
            comboBox->currentData().toUInt());
}

/* The pass a parameter belongs to follows from the order the sources
 * sit in, so a swap is settled by resolving again rather than by
 * moving indices by hand: a parameter both of the swapped passes
 * declare belongs to whichever ends up first, which an index shift
 * cannot work out.  A resolve returns every parameter to its initial
 * value, so the values in hand are carried across by id. */
void ShaderParamsDialog::onShaderPassMoveDownClicked()
{
   QToolButton *button = qobject_cast<QToolButton*>(sender());
   if (button && companion_core_shader_pass_move(ui_companion_qt_core(),
            button->property("pass").toUInt(), false))
      reload();
}

void ShaderParamsDialog::onShaderPassMoveUpClicked()
{
   QToolButton *button = qobject_cast<QToolButton*>(sender());
   if (button && companion_core_shader_pass_move(ui_companion_qt_core(),
            button->property("pass").toUInt(), true))
      reload();
}

void ShaderParamsDialog::onShaderResetPass(int pass)
{
   /* pass < 0: every pass */
   companion_core_shader_param_reset_pass(ui_companion_qt_core(), pass);
   reload();
}

void ShaderParamsDialog::onShaderResetAllPasses()
{
   onShaderResetPass(-1);
}

void ShaderParamsDialog::onShaderAddPassClicked()
{
   QString path;
   char dir[PATH_MAX_LENGTH];
   char exts[32];
   companion_core_t *core = ui_companion_qt_core();

   companion_core_shader_preset_browse(core, true, dir, sizeof(dir),
         exts, sizeof(exts));
   path = QFileDialog::getOpenFileName(this,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHADER_ADD_PASS),
         QString::fromUtf8(dir),
         QLatin1String("Shader (*.") + QString::fromUtf8(exts).replace(
            QLatin1Char(' '), QLatin1String(" *.")) + QLatin1String(")"));
   /* the core takes native separators, as video_shader_resolve_parameters
    * reads the path */
   if (!path.isEmpty())
      companion_core_shader_pass_add(core,
            QDir::toNativeSeparators(path).toUtf8().constData());
}

/** save or remove shader preset */
void ShaderParamsDialog::onShaderRemoveAllPassesClicked()
{
   companion_core_shader_pass_remove(ui_companion_qt_core(), (size_t)-1);
}

void ShaderParamsDialog::onShaderRemovePassClicked()
{
   QVariant passVariant;
   QAction                   *action = qobject_cast<QAction*>(sender());
   int pass                          = 0;
   bool ok                           = false;

   if (!action)
      return;
   passVariant = action->data();

   if (!passVariant.isValid())
      return;

   pass = passVariant.toInt(&ok);

   if (!ok)
      return;

   onShaderRemovePass(pass);
}

void ShaderParamsDialog::onShaderRemovePass(int pass)
{
   if (pass >= 0)
      companion_core_shader_pass_remove(ui_companion_qt_core(), (size_t)pass);
}

void ShaderParamsDialog::onShaderApplyClicked()
{
   command_event(CMD_EVENT_SHADERS_APPLY_CHANGES, NULL);
}

void ShaderParamsDialog::onShaderLoadPresetTriggered(QAction *action)
{
   QString path;
   char dir[PATH_MAX_LENGTH];
   char exts[32];
   companion_core_t *core = ui_companion_qt_core();

   if (!action || !action->data().isValid())
      return;
   companion_core_shader_preset_browse(core, false, dir, sizeof(dir),
         exts, sizeof(exts));
   path = QFileDialog::getOpenFileName(this, action->text(),
         QString::fromUtf8(dir),
         QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET))
         + QLatin1String(" (*.") + QString::fromUtf8(exts).replace(
            QLatin1Char(' '), QLatin1String(" *.")) + QLatin1String(")"));
   if (!path.isEmpty())
      companion_core_shader_preset_load(core,
            QDir::toNativeSeparators(path).toUtf8().constData(),
            (enum companion_shader_load)action->data().toInt());
}

void ShaderParamsDialog::onActionsAboutToShow()
{
   qt_companion_actions_fill(qobject_cast<QMenu*>(sender()));
}

void ShaderParamsDialog::onActionTriggered(QAction *action)
{
   qt_companion_action_run(this, action);
}

/* The rebuild deletes every child, so it never runs inside one's own
 * signal (a spin box's valueChanged, a button's clicked): it is due on
 * the next pass of the event loop, once however often it is asked for. */
void ShaderParamsDialog::reload()
{
   if (m_reloadDue)
      return;
   m_reloadDue = true;
   QTimer::singleShot(0, this, SLOT(onReloadDue()));
}

static uint32_t qt_fnv_bytes(uint32_t hash, const void *data, size_t len)
{
   const uint8_t *b = (const uint8_t*)data;
   size_t i;
   for (i = 0; i < len; i++)
      hash = (hash ^ b[i]) * 16777619u;
   return hash;
}

/* What buildLayout lays out, values aside: the companion core's
 * structure, and which shaders it is reading (the driver's live one
 * can come and go). Values are synced in place (syncValues). */
uint32_t ShaderParamsDialog::structureHash()
{
   uint32_t hash                     = companion_core_shader_structure(
         ui_companion_qt_core());
   struct video_shader *menu_shader  = NULL;
   struct video_shader *video_shader = NULL;
   struct video_shader *avail;
   getShaders(&menu_shader, &video_shader);
   avail = video_shader ? video_shader : menu_shader;
   hash  = qt_fnv_bytes(hash, &avail, sizeof(avail));
   hash  = qt_fnv_bytes(hash, &menu_shader, sizeof(menu_shader));
   return hash;
}

/* The values buildLayout would set, set on the widgets there are */
void ShaderParamsDialog::syncValues()
{
   int i;
   unsigned j;
   QList<QSlider*> sliders;
   QList<QCheckBox*> checks;
   QList<QComboBox*> combos;
   struct video_shader *menu_shader  = NULL;
   struct video_shader *video_shader = NULL;
   struct video_shader *avail;
   getShaders(&menu_shader, &video_shader);
   if (!(avail = video_shader ? video_shader : menu_shader))
      return;

   sliders = findChildren<QSlider*>();
   for (i = 0; i < sliders.size(); i++)
   {
      QSlider *slider = sliders.at(i);
      QByteArray id   = slider->property("param").toByteArray();
      for (j = 0; !id.isEmpty() && j < avail->num_parameters; j++)
      {
         struct video_shader_parameter *param = &avail->parameters[j];
         QSpinBox *spin;
         QDoubleSpinBox *dspin;
         float value;
         bool blocked;
         if (!string_is_equal(param->id, id.constData()))
            continue;
         value   = video_shader_param_get(param);
         blocked = slider->blockSignals(true);
         slider->setValue((int)companion_core_shader_param_slider(
                  ui_companion_qt_core(),
                  (size_t)qt_shader_param_index(id)));
         slider->blockSignals(blocked);
         if ((spin = slider->property("spinBox").value<QSpinBox*>()))
         {
            blocked = spin->blockSignals(true);
            spin->setValue(value);
            spin->blockSignals(blocked);
         }
         if ((dspin = slider->property("doubleSpinBox").value<QDoubleSpinBox*>()))
         {
            blocked = dspin->blockSignals(true);
            dspin->setValue(value);
            dspin->blockSignals(blocked);
         }
         break;
      }
   }

   checks = findChildren<QCheckBox*>();
   for (i = 0; i < checks.size(); i++)
   {
      QCheckBox *check = checks.at(i);
      QByteArray id    = check->property("param").toByteArray();
      for (j = 0; !id.isEmpty() && j < avail->num_parameters; j++)
      {
         struct video_shader_parameter *param = &avail->parameters[j];
         bool blocked;
         if (!string_is_equal(param->id, id.constData()))
            continue;
         blocked = check->blockSignals(true);
         check->setChecked(video_shader_param_get(param) == param->maximum);
         check->blockSignals(blocked);
         break;
      }
   }

   combos = findChildren<QComboBox*>();
   for (i = 0; i < combos.size(); i++)
   {
      QComboBox *combo = combos.at(i);
      unsigned pass    = combo->property("pass").toUInt();
      int index        = -1;
      bool blocked;
      if (!combo->property("pass").isValid() || pass >= avail->passes)
         continue;
      if (combo->objectName() == QLatin1String("shaderFilterComboBox"))
         index = (int)avail->pass[pass].filter;
      else if (combo->objectName() == QLatin1String("shaderScaleComboBox"))
         index = (int)avail->pass[pass].fbo.scale_x;
      if (index < 0 || index == combo->currentIndex())
         continue;
      blocked = combo->blockSignals(true);
      combo->setCurrentIndex(index);
      combo->blockSignals(blocked);
   }

#if defined(HAVE_SLANG)
   if (m_simResWidth && m_simResHeight)
   {
      unsigned dims = companion_core_shader_sim_res(ui_companion_qt_core(),
            COMPANION_SIM_RES_CURRENT);
      m_simResWidth->setValue(VIDEO_SCALE_W(dims));
      m_simResHeight->setValue(VIDEO_SCALE_H(dims));
   }
#endif
}

void ShaderParamsDialog::refresh()
{
   if (m_reloadDue)
      return;                     /* a rebuild is on its way already */
   if (m_layoutBuilt && structureHash() == m_builtStructure)
      syncValues();
   else
      reload();
}

void ShaderParamsDialog::onReloadDue()
{
   m_reloadDue = false;
   buildLayout();
}

void ShaderParamsDialog::buildLayout()
{
   unsigned i;
   bool hasPasses                           = false;
#if defined(HAVE_MENU)
   CheckableSettingsGroup *topSettingsGroup = NULL;
#if defined(HAVE_SLANG)
   CheckableSettingsGroup *simulatedResolutionGroup = NULL;
#endif
   QHBoxLayout *shaderSettingsLayout        = NULL;
#endif
   QPushButton *loadButton                  = NULL;
   QPushButton *saveButton                  = NULL;
   QPushButton *removePassButton            = NULL;
   QPushButton *applyButton                 = NULL;
   QHBoxLayout *topButtonLayout             = NULL;
   QMenu *loadMenu                          = NULL;
   QMenu *removePassMenu                    = NULL;
   struct video_shader *menu_shader         = NULL;
   struct video_shader *video_shader        = NULL;
   struct video_shader *avail_shader        = NULL;

   getShaders(&menu_shader, &video_shader);

   /* menu_shader_get() returns the menu-side copy, while
    * video_shader_driver_get_current_shader() returns the live driver
    * shader. Keep parameter values in sync in both copies: the live
    * parameter value is atomic and may be updated while threaded video
    * is running. Do not edit live pass metadata here; structural changes
    * are made to the menu copy and committed through
    * CMD_EVENT_SHADERS_APPLY_CHANGES, which performs the driver's
    * synchronized shader update.
    *
    * During a context reset, video_shader may be NULL while menu_shader
    * remains available, so do not bail out just because the live shader
    * is temporarily unavailable.
    */

   if (video_shader)
   {
      avail_shader = video_shader;

      if (video_shader->passes == 0)
         setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS));
   }
   /* Normally we'd only use video_shader,
    * but the Vulkan driver returns a NULL shader when there
    * are zero passes, so just fall back to menu_shader.
    */
   else if (menu_shader)
   {
      avail_shader = menu_shader;

      if (menu_shader->passes == 0)
         setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS));
   }
   else
   {
      setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS));

      /* no shader is available yet, just keep retrying until it is */
      QTimer::singleShot(0, this, SLOT(buildLayout()));
      return;
   }

   clearLayout();

   {
      char title[PATH_MAX_LENGTH];
      companion_core_shader_title(ui_companion_qt_core(), title, sizeof(title));
      setWindowTitle(QString::fromUtf8(title));
   }

   loadButton       = new QPushButton(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD), this);
   saveButton       = qt_companion_actions_button(this,
         COMPANION_ACTIONS_SHADER_PRESETS,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SAVE));
   removePassButton = new QPushButton(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_REMOVE_PASSES), this);
   applyButton      = new QPushButton(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_APPLY), this);

   loadMenu         = new QMenu(loadButton);
   {
      static const enum msg_hash_enums loads[] = {
         MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET,
         MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET_PREPEND,
         MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET_APPEND
      };
      static const enum companion_shader_load modes[] = {
         COMPANION_SHADER_LOAD,
         COMPANION_SHADER_PREPEND,
         COMPANION_SHADER_APPEND
      };
      for (i = 0; i < ARRAY_SIZE(loads); i++)
         loadMenu->addAction(QString(msg_hash_to_str(loads[i]))
               + QLatin1String("..."))->setData((int)modes[i]);
   }
   connect(loadMenu, SIGNAL(triggered(QAction*)),
         this, SLOT(onShaderLoadPresetTriggered(QAction*)));
   loadMenu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHADER_ADD_PASS), this, SLOT(onShaderAddPassClicked()));

   loadButton->setMenu(loadMenu);

   removePassMenu = new QMenu(removePassButton);

   /* When there are no passes, at least on first startup, it seems video_shader erroneously shows 1 pass, with an empty source file.
    * So we use menu_shader instead for that.
    */
   if (menu_shader)
   {
      for (i = 0; i < menu_shader->passes; i++)
      {
         QFileInfo fileInfo(menu_shader->pass[i].source.path);
         QString shaderBasename = fileInfo.completeBaseName();
         QAction        *action = removePassMenu->addAction(shaderBasename, this, SLOT(onShaderRemovePassClicked()));

         action->setData(i);
      }
   }

   removePassMenu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHADER_CLEAR_ALL_PASSES), this, SLOT(onShaderRemoveAllPassesClicked()));

   removePassButton->setMenu(removePassMenu);

   connect(applyButton, SIGNAL(clicked()), this, SLOT(onShaderApplyClicked()));

#if defined(HAVE_MENU)
   topSettingsGroup = new CheckableSettingsGroup(MENU_ENUM_LABEL_VIDEO_SHADERS_ENABLE);
   topSettingsGroup->add(MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_REFERENCE);
   topSettingsGroup->add(MENU_ENUM_LABEL_SHADER_WATCH_FOR_CHANGES);
   topSettingsGroup->add(MENU_ENUM_LABEL_VIDEO_SHADER_REMEMBER_LAST_DIR);

#if defined(HAVE_SLANG)
   simulatedResolutionGroup = new CheckableSettingsGroup(
         MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES);
   {
      /* Both apply together on Set, once: each value applied as it is
       * typed would apply the shader on every keystroke */
      companion_core_t *core   = ui_companion_qt_core();
      unsigned dims            = companion_core_shader_sim_res(core,
            COMPANION_SIM_RES_CURRENT);
      unsigned lo              = companion_core_shader_sim_res(core,
            COMPANION_SIM_RES_MIN);
      unsigned hi              = companion_core_shader_sim_res(core,
            COMPANION_SIM_RES_MAX);
      rarch_setting_t *wset    = menu_setting_find_enum(
            MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_WIDTH);
      rarch_setting_t *hset    = menu_setting_find_enum(
            MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_HEIGHT);
      QHBoxLayout *widthRow    = new QHBoxLayout();
      QHBoxLayout *heightRow   = new QHBoxLayout();
      QPushButton *resetButton = new QPushButton(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET));
      QPushButton *setButton   = new QPushButton(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SET));

      m_simResWidth  = new QSpinBox();
      m_simResHeight = new QSpinBox();
      m_simResWidth->setRange(VIDEO_SCALE_W(lo), VIDEO_SCALE_W(hi));
      m_simResHeight->setRange(VIDEO_SCALE_H(lo), VIDEO_SCALE_H(hi));
      m_simResWidth->setValue(VIDEO_SCALE_W(dims));
      m_simResHeight->setValue(VIDEO_SCALE_H(dims));
      resetButton->setAutoDefault(false);
      setButton->setAutoDefault(false);
      resetButton->setProperty("compact", true);
      setButton->setProperty("compact", true);
      connect(resetButton, SIGNAL(clicked()), this, SLOT(onSimResResetClicked()));
      connect(setButton, SIGNAL(clicked()), this, SLOT(onSimResSetClicked()));

      widthRow->addWidget(m_simResWidth, 1);
      widthRow->addWidget(resetButton);
      heightRow->addWidget(m_simResHeight, 1);
      heightRow->addWidget(setButton);
      if (wset && hset)
      {
         simulatedResolutionGroup->addRow(form_label(wset), widthRow);
         simulatedResolutionGroup->addRow(form_label(hset), heightRow);
      }
   }
#endif
   shaderSettingsLayout = new QHBoxLayout();
   shaderSettingsLayout->addWidget(topSettingsGroup, 1);
#if defined(HAVE_SLANG)
   shaderSettingsLayout->addWidget(simulatedResolutionGroup, 1);
#endif
#endif

   topButtonLayout = new QHBoxLayout();
   topButtonLayout->addWidget(loadButton);
   topButtonLayout->addWidget(saveButton);
   topButtonLayout->addWidget(removePassButton);
   topButtonLayout->addWidget(applyButton);

#if defined(HAVE_MENU)
   m_layout->addLayout(shaderSettingsLayout);
#endif
   m_layout->addLayout(topButtonLayout);

   /* NOTE: We assume that parameters are always grouped in order by the pass number, e.g., all parameters for pass 0 come first, then params for pass 1, etc. */
   for (i = 0; avail_shader && i < avail_shader->passes; i++)
   {
      QFormLayout                  *form = NULL;
      QGroupBox                *groupBox = NULL;
      QFileInfo fileInfo(avail_shader->pass[i].source.path);
      QString             shaderBasename = fileInfo.completeBaseName();
      QHBoxLayout *filterScaleHBoxLayout = NULL;
      QComboBox          *filterComboBox = new QComboBox(this);
      QComboBox           *scaleComboBox = new QComboBox(this);
      QToolButton        *moveDownButton = NULL;
      QToolButton          *moveUpButton = NULL;
      unsigned                         j = 0;

      /* Sometimes video_shader shows 1 pass with no source file, when there are really 0 passes. */
      if (shaderBasename.isEmpty())
         continue;

      hasPasses                          = true;

      filterComboBox->setObjectName("shaderFilterComboBox");
      scaleComboBox->setObjectName("shaderScaleComboBox");
      filterComboBox->setProperty("pass", i);
      scaleComboBox->setProperty("pass", i);

      moveDownButton                     = new QToolButton(this);
      moveDownButton->setText("↓");
      moveDownButton->setProperty("pass", i);

      moveUpButton                       = new QToolButton(this);
      moveUpButton->setText("↑");
      moveUpButton->setProperty("pass", i);

      /* Can't move down if we're already at the bottom. */
      if (i < avail_shader->passes - 1)
         connect(moveDownButton, SIGNAL(clicked()),
               this, SLOT(onShaderPassMoveDownClicked()));
      else
         moveDownButton->setDisabled(true);

      /* Can't move up if we're already at the top. */
      if (i > 0)
         connect(moveUpButton, SIGNAL(clicked()),
               this, SLOT(onShaderPassMoveUpClicked()));
      else
         moveUpButton->setDisabled(true);

      for (j = 0; companion_core_shader_filter_label(j); j++)
         filterComboBox->addItem(QString::fromUtf8(
                  companion_core_shader_filter_label(j)), j);

      for (j = 0; j <= COMPANION_SHADER_SCALE_MAX; j++)
      {
         QString label;

         if (j == 0)
            label = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DONT_CARE);
         else
            label = QString::number(j) + "x";

         scaleComboBox->addItem(label, j);
      }

      filterComboBox->setCurrentIndex(static_cast<int>(avail_shader->pass[i].filter));
      scaleComboBox->setCurrentIndex(static_cast<int>(avail_shader->pass[i].fbo.scale_x));

      /* connect the signals only after the initial index is set */
      connect(filterComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(onFilterComboBoxIndexChanged(int)));
      connect(scaleComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(onScaleComboBoxIndexChanged(int)));

      form     = new QFormLayout();
      groupBox = new QGroupBox(shaderBasename);
      groupBox->setLayout(form);
      groupBox->setProperty("pass", i);
      groupBox->setContextMenuPolicy(Qt::CustomContextMenu);

      connect(groupBox, SIGNAL(customContextMenuRequested(const QPoint&)), this, SLOT(onGroupBoxContextMenuRequested(const QPoint&)));

      m_layout->addWidget(groupBox);

      filterScaleHBoxLayout = new QHBoxLayout();
      filterScaleHBoxLayout->addSpacerItem(new QSpacerItem(0, 0, QSizePolicy::Expanding, QSizePolicy::Preferred));
      filterScaleHBoxLayout->addWidget(new QLabel(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FILTER)) + ":", this));
      filterScaleHBoxLayout->addWidget(filterComboBox);
      filterScaleHBoxLayout->addWidget(new QLabel(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SCALE)) + ":", this));
      filterScaleHBoxLayout->addWidget(scaleComboBox);
      filterScaleHBoxLayout->addSpacerItem(new QSpacerItem(20, 0, QSizePolicy::Preferred, QSizePolicy::Preferred));

      if (moveUpButton)
         filterScaleHBoxLayout->addWidget(moveUpButton);

      if (moveDownButton)
         filterScaleHBoxLayout->addWidget(moveDownButton);

      form->addRow("", filterScaleHBoxLayout);

      for (j = 0; j < avail_shader->num_parameters; j++)
      {
         struct video_shader_parameter *param = &avail_shader->parameters[j];

         if (param->pass != static_cast<int>(i))
            continue;

         addShaderParam(param, form);
      }
   }

   if (!hasPasses)
   {
      QLabel *noParamsLabel = new QLabel(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHADER_NO_PASSES), this);
      noParamsLabel->setAlignment(Qt::AlignCenter);

      m_layout->addWidget(noParamsLabel);
   }

   m_layout->addItem(new QSpacerItem(20, 20, QSizePolicy::Minimum, QSizePolicy::Expanding));

   m_builtStructure = structureHash();
   m_layoutBuilt    = true;

   /* Why is this required?? The layout is corrupt without both resizes. */
   resize(width() + 1, height());
   show();
   resize(width() - 1, height());
}

void ShaderParamsDialog::onGroupBoxContextMenuRequested(const QPoint&)
{
   QPointer<QAction> action;
   QList<QAction*> actions;
   QScopedPointer<QAction> resetPassAction;
   QScopedPointer<QAction> resetAllPassesAction;
   QVariant passVariant;
   int pass            = 0;
   bool ok             = false;
   QGroupBox *groupBox = qobject_cast<QGroupBox*>(sender());

   if (!groupBox)
      return;

   passVariant         = groupBox->property("pass");

   if (!passVariant.isValid())
      return;

   pass = passVariant.toInt(&ok);

   if (!ok)
      return;

   resetPassAction.reset(new QAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET_PASS), 0));
   resetAllPassesAction.reset(new QAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET_ALL_PASSES), 0));

   actions.append(resetPassAction.data());
   actions.append(resetAllPassesAction.data());

   action              = QMenu::exec(actions, QCursor::pos(), NULL, groupBox);

   if (!action)
      return;

   if (action == resetPassAction.data())
      onShaderResetPass(pass);
   else if (action == resetAllPassesAction.data())
      onShaderResetAllPasses();
}

void ShaderParamsDialog::addShaderParam(struct video_shader_parameter *param, QFormLayout *form)
{
   QString      desc = param->desc;
   QByteArray parameter(param->id);
   QLabel     *label = new QLabel(desc);
   QPushButton *resetButton;

   label->setProperty("parameter", QString::fromUtf8(param->id));

   /* an empty range is a section heading (see companion_core.h) */
   if (param->minimum == param->maximum)
   {
      QWidget *titleWidget     = new QWidget(this);
      QHBoxLayout *titleLayout = new QHBoxLayout(titleWidget);
      QFrame *line             = new QFrame(titleWidget);
      QFont bold               = label->font();

      bold.setBold(true);
      label->setFont(bold);
      line->setFrameShape(QFrame::HLine);
      line->setFrameShadow(QFrame::Sunken);
      titleLayout->setContentsMargins(0, 0, 0, 0);
      titleLayout->addWidget(label);
      titleLayout->addWidget(line, 1);
      form->addRow(titleWidget);
      return;
   }

   /* Every row ends in its own Reset */
   resetButton = new QPushButton(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET), this);
   resetButton->setAutoDefault(false);
   /* only as wide as its label (see the themes) */
   resetButton->setProperty("compact", true);
   resetButton->setProperty("param", parameter);
   connect(resetButton, SIGNAL(clicked()),
         this, SLOT(onShaderParamResetClicked()));

   if (companion_core_shader_param_kind(ui_companion_qt_core(),
            (size_t)qt_shader_param_index(parameter))
         == COMPANION_SHADER_PARAM_CHECK)
   {
      /* option is basically a bool, so use a checkbox */
      QHBoxLayout *box    = new QHBoxLayout();
      QCheckBox *checkBox = new QCheckBox(this);
      checkBox->setChecked(video_shader_param_get(param) == param->maximum ? true : false);
      checkBox->setProperty("param", parameter);
      resetButton->setProperty("checkBox", QVariant::fromValue(checkBox));

      connect(checkBox, SIGNAL(clicked()), this, SLOT(onShaderParamCheckBoxClicked()));

      box->addWidget(checkBox);
      box->addStretch(1);
      box->addWidget(resetButton);
      form->addRow(label, box);
   }
   else
   {
      QDoubleSpinBox *doubleSpinBox = NULL;
      QSpinBox *spinBox             = NULL;
      QHBoxLayout *box              = new QHBoxLayout();
      QSlider *slider               = new QSlider(Qt::Horizontal, this);
      int value                     = (int)companion_core_shader_param_slider(
            ui_companion_qt_core(), (size_t)qt_shader_param_index(parameter));
      bool stepIsFractional         = companion_core_shader_param_kind(
            ui_companion_qt_core(), (size_t)qt_shader_param_index(parameter))
         == COMPANION_SHADER_PARAM_FLOAT;

      slider->setRange(0, COMPANION_SHADER_SLIDER_MAX);
      slider->setSingleStep(1);
      slider->setValue(value);
      slider->setProperty("param", parameter);
      resetButton->setProperty("slider", QVariant::fromValue(slider));

      connect(slider, SIGNAL(valueChanged(int)),
            this, SLOT(onShaderParamSliderValueChanged(int)));

      box->addWidget(slider);

      if (stepIsFractional)
      {
         doubleSpinBox = new QDoubleSpinBox(this);
         doubleSpinBox->setRange(param->minimum, param->maximum);
         doubleSpinBox->setSingleStep(param->step);
         doubleSpinBox->setValue(video_shader_param_get(param));
         doubleSpinBox->setProperty("slider", QVariant::fromValue(slider));
         slider->setProperty("doubleSpinBox", QVariant::fromValue(doubleSpinBox));

         connect(doubleSpinBox, SIGNAL(valueChanged(double)), this, SLOT(onShaderParamDoubleSpinBoxValueChanged(double)));

         box->addWidget(doubleSpinBox);
      }
      else
      {
         spinBox = new QSpinBox(this);
         spinBox->setRange(param->minimum, param->maximum);
         spinBox->setSingleStep(param->step);
         spinBox->setValue(video_shader_param_get(param));
         spinBox->setProperty("slider", QVariant::fromValue(slider));
         slider->setProperty("spinBox", QVariant::fromValue(spinBox));

         connect(spinBox, SIGNAL(valueChanged(int)), this, SLOT(onShaderParamSpinBoxValueChanged(int)));

         box->addWidget(spinBox);
      }

      box->addWidget(resetButton);
      form->addRow(label, box);
   }
}

/* The boxes to their defaults; like a typed value, applied on Set */
void ShaderParamsDialog::onSimResResetClicked()
{
#if defined(HAVE_SLANG)
   unsigned dims = companion_core_shader_sim_res(ui_companion_qt_core(),
         COMPANION_SIM_RES_DEFAULT);
   if (m_simResWidth && m_simResHeight)
   {
      m_simResWidth->setValue(VIDEO_SCALE_W(dims));
      m_simResHeight->setValue(VIDEO_SCALE_H(dims));
   }
#endif
}

void ShaderParamsDialog::onSimResSetClicked()
{
#if defined(HAVE_SLANG)
   if (m_simResWidth && m_simResHeight)
      companion_core_shader_sim_res_set(ui_companion_qt_core(),
            VIDEO_SCALE_PACK(m_simResWidth->value(),
               m_simResHeight->value()));
#endif
}

/* A row's Reset: the parameter back to its default, shown in that row */
void ShaderParamsDialog::onShaderParamResetClicked()
{
   float min, max;
   double value;
   QCheckBox *checkBox;
   QSlider *slider;
   QSpinBox *spinBox;
   QDoubleSpinBox *doubleSpinBox;
   companion_core_t *core = ui_companion_qt_core();
   QPushButton *button    = qobject_cast<QPushButton*>(sender());
   int idx                = button ? qt_shader_param_index(
         button->property("param").toByteArray()) : -1;

   if (idx < 0 || !companion_core_shader_param_range(core, (size_t)idx,
            &min, &max, NULL, NULL))
      return;
   companion_core_shader_param_reset(core, (size_t)idx);
   value = companion_core_shader_param_current(core, (size_t)idx);

   if ((checkBox = button->property("checkBox").value<QCheckBox*>()))
      checkBox->setChecked(value == max);
   else if ((slider = button->property("slider").value<QSlider*>()))
   {
      slider->blockSignals(true);
      slider->setValue((int)companion_core_shader_param_slider(core,
               (size_t)idx));
      slider->blockSignals(false);
      if ((spinBox = slider->property("spinBox").value<QSpinBox*>()))
      {
         spinBox->blockSignals(true);
         spinBox->setValue((int)value);
         spinBox->blockSignals(false);
      }
      else if ((doubleSpinBox = slider->property("doubleSpinBox").value<QDoubleSpinBox*>()))
      {
         doubleSpinBox->blockSignals(true);
         doubleSpinBox->setValue(value);
         doubleSpinBox->blockSignals(false);
      }
   }
}

void ShaderParamsDialog::onShaderParamCheckBoxClicked()
{
   float min, max;
   companion_core_t *core = ui_companion_qt_core();
   QCheckBox *checkBox    = qobject_cast<QCheckBox*>(sender());
   int idx                = checkBox ? qt_shader_param_index(
         checkBox->property("param").toByteArray()) : -1;

   if (idx >= 0 && companion_core_shader_param_range(core, (size_t)idx,
            &min, &max, NULL, NULL))
      companion_core_shader_param_set(core, (size_t)idx,
            checkBox->isChecked() ? max : min);
}

void ShaderParamsDialog::onShaderParamSliderValueChanged(int)
{
   double value;
   companion_core_t *core = ui_companion_qt_core();
   QSlider *slider        = qobject_cast<QSlider*>(sender());
   int idx                = slider ? qt_shader_param_index(
         slider->property("param").toByteArray()) : -1;
   QSpinBox *spinBox;
   QDoubleSpinBox *doubleSpinBox;

   if (idx < 0)
      return;
   companion_core_shader_param_set_slider(core, (size_t)idx,
         (unsigned)slider->value());
   value = companion_core_shader_param_current(core, (size_t)idx);

   if ((spinBox = slider->property("spinBox").value<QSpinBox*>()))
   {
      spinBox->blockSignals(true);
      spinBox->setValue((int)value);
      spinBox->blockSignals(false);
   }
   else if ((doubleSpinBox = slider->property("doubleSpinBox").value<QDoubleSpinBox*>()))
   {
      doubleSpinBox->blockSignals(true);
      doubleSpinBox->setValue(value);
      doubleSpinBox->blockSignals(false);
   }
}

/* A spin box's value to its parameter, and the slider beside it */
static void qt_shader_param_from_spin(QWidget *spin, double value)
{
   float min, max;
   companion_core_t *core = ui_companion_qt_core();
   QSlider *slider        = spin
      ? spin->property("slider").value<QSlider*>() : NULL;
   int idx                = slider ? qt_shader_param_index(
         slider->property("param").toByteArray()) : -1;

   if (idx < 0 || !companion_core_shader_param_range(core, (size_t)idx,
            &min, &max, NULL, NULL))
      return;
   companion_core_shader_param_set(core, (size_t)idx, (float)value);
   slider->blockSignals(true);
   slider->setValue((int)companion_core_shader_param_slider(core,
            (size_t)idx));
   slider->blockSignals(false);
}

void ShaderParamsDialog::onShaderParamSpinBoxValueChanged(int value)
{
   qt_shader_param_from_spin(qobject_cast<QWidget*>(sender()), value);
}

void ShaderParamsDialog::onShaderParamDoubleSpinBoxValueChanged(double value)
{
   qt_shader_param_from_spin(qobject_cast<QWidget*>(sender()), value);
}
#endif
#endif

/* Thumbnail downloads. URLs and the file replacement rules are the
 * companion core's
 * (companion_core_thumbnail_download); Qt keeps the queues, counters
 * and progress dialogs. Results arrive through the driver's callback
 * table as onCoreThumbnailDownloaded. */

/* ---- Single Thumbnail Download ---- */

void MainWindow::onThumbnailDownloadCanceled()
{
   companion_core_download_cancel(ui_companion_qt_core());
   m_pendingThumbnailDownloadTypes.clear();
}

void MainWindow::onDownloadThumbnail(QString system, QString title)
{
   downloadThumbnail(system, title);
}

/* companion core: a thumbnail transfer ended. */
void MainWindow::onCoreThumbnailDownloaded(QString system, QString title,
      QString path, bool success)
{
   if (m_downloadingPlaylistThumbnails)
      onPlaylistThumbnailDownloadFinishedInternal(path, success);
   else
      onSingleThumbnailDownloadFinishedInternal(system, title, path, success);
}

void MainWindow::onSingleThumbnailDownloadFinishedInternal(
      QString system, QString title, QString path, bool success)
{
   if (success && !path.isEmpty())
   {
      /* Force reload of current item's thumbnail */
      QModelIndex index = getCurrentContentIndex();
      if (index.isValid())
      {
         m_playlistModel->reloadThumbnail(index);
         onCurrentItemChanged(index);
      }

      updateVisibleItems();
   }

   if (!m_pendingThumbnailDownloadTypes.isEmpty())
   {
      /* Defer next download to let Qt event loop process */
      QMetaObject::invokeMethod(this, "onDownloadThumbnail",
            Qt::QueuedConnection,
            Q_ARG(QString, system),
            Q_ARG(QString, title));
   }
   else
      m_thumbnailDownloadProgressDialog->cancel();
}

void MainWindow::downloadThumbnail(QString system, QString title, QUrl url)
{
   QString downloadType;
   QByteArray systemArray, titleArray, pathArray, typeArray;

   (void)url;

   if (m_pendingThumbnailDownloadTypes.isEmpty())
      return;

   downloadType = m_pendingThumbnailDownloadTypes.takeFirst();
   systemArray  = system.toUtf8();
   titleArray   = title.toUtf8();
   pathArray    = m_pendingThumbnailDownloadPath.toUtf8();
   typeArray    = downloadType.toUtf8();

   m_downloadingPlaylistThumbnails = false;

   if (!companion_core_thumbnail_download(ui_companion_qt_core(),
            systemArray.constData(), titleArray.constData(),
            pathArray.constData(), typeArray.constData()))
   {
      RARCH_ERR("[Qt] Failed to start thumbnail download.\n");
      m_pendingThumbnailDownloadTypes.clear();
      m_thumbnailDownloadProgressDialog->cancel();
      return;
   }

   m_thumbnailDownloadProgressDialog->setWindowModality(Qt::NonModal);
   m_thumbnailDownloadProgressDialog->setMinimumDuration(0);
   m_thumbnailDownloadProgressDialog->setRange(0, 100);
   m_thumbnailDownloadProgressDialog->setAutoClose(true);
   m_thumbnailDownloadProgressDialog->setAutoReset(true);
   m_thumbnailDownloadProgressDialog->setValue(0);
   m_thumbnailDownloadProgressDialog->setLabelText(
         QString(msg_hash_to_str(MSG_DOWNLOADING)) + "...");
   m_thumbnailDownloadProgressDialog->setCancelButtonText(tr("Cancel"));
   m_thumbnailDownloadProgressDialog->show();
}

/* ---- Playlist Thumbnail Download ---- */

void MainWindow::onPlaylistThumbnailDownloadCanceled()
{
   m_playlistThumbnailDownloadWasCanceled = true;
   m_downloadingPlaylistThumbnails        = false;
   companion_core_download_cancel(ui_companion_qt_core());
   m_pendingPlaylistThumbnails.clear();
}

void MainWindow::onPlaylistThumbnailDownloadFinishedInternal(
      QString path, bool success)
{
   if (success)
   {
      m_downloadedThumbnails++;
      if (!path.isEmpty())
         m_playlistModel->reloadThumbnailPath(path);
   }
   else
      m_failedThumbnails++;

   if (m_playlistThumbnailDownloadWasCanceled)
      return;

   if (m_pendingPlaylistThumbnails.count() > 0)
   {
      QHash<QString, QString> nextThumbnail = m_pendingPlaylistThumbnails.takeAt(0);

      m_playlistThumbnailDownloadProgressDialog->setValue(
              m_playlistThumbnailDownloadProgressDialog->maximum()
            - m_pendingPlaylistThumbnails.count());
      {
         QString labelText = QString(msg_hash_to_str(MSG_DOWNLOADING))
            + "...\n"
            + QString(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_DOWNLOAD_PLAYLIST_THUMBNAIL_PROGRESS)).arg(
                  m_downloadedThumbnails).arg(m_failedThumbnails);
         m_playlistThumbnailDownloadProgressDialog->setLabelText(labelText);
      }

      downloadNextPlaylistThumbnail(
            nextThumbnail.value("db_name"),
            nextThumbnail.value("label_noext"),
            nextThumbnail.value("path"),
            nextThumbnail.value("type"));
   }
   else
   {
      m_downloadingPlaylistThumbnails = false;
      m_playlistThumbnailDownloadProgressDialog->cancel();
      /* Force reload of current item's thumbnail */
      QModelIndex index = getCurrentContentIndex();
      if (index.isValid())
      {
         m_playlistModel->reloadThumbnail(index);
         onCurrentItemChanged(index);
      }
      updateVisibleItems();
   }
}

void MainWindow::downloadNextPlaylistThumbnail(
      QString system, QString title, QString path, QString type, QUrl url)
{
   QByteArray systemArray = system.toUtf8();
   QByteArray titleArray  = title.toUtf8();
   QByteArray pathArray   = path.toUtf8();
   QByteArray typeArray   = type.toUtf8();

   (void)url;

   /* Skip transfers that cannot start and move on down the queue; the
    * core reports every one it does start. */
   while (!companion_core_thumbnail_download(ui_companion_qt_core(),
            systemArray.constData(), titleArray.constData(),
            pathArray.constData(), typeArray.constData()))
   {
      m_failedThumbnails++;

      if (m_pendingPlaylistThumbnails.count() == 0)
      {
         m_downloadingPlaylistThumbnails = false;
         m_playlistThumbnailDownloadProgressDialog->cancel();
         return;
      }

      {
         QHash<QString, QString> next = m_pendingPlaylistThumbnails.takeAt(0);
         systemArray = next.value("db_name").toUtf8();
         titleArray  = next.value("label_noext").toUtf8();
         pathArray   = next.value("path").toUtf8();
         typeArray   = next.value("type").toUtf8();
      }
   }
}

void MainWindow::downloadPlaylistThumbnails(QString playlistPath)
{
   int i, count;
   QFile playlistFile(playlistPath);

   if (!playlistFile.exists())
      return;

   m_pendingPlaylistThumbnails.clear();
   m_downloadedThumbnails                 = 0;
   m_failedThumbnails                     = 0;
   m_playlistThumbnailDownloadWasCanceled = false;

   count = m_playlistModel->rowCount();

   if (count == 0)
      return;

   for (i = 0; i < count; i++)
   {
      QHash<QString, QString> hash;
      QHash<QString, QString> hash2;
      QHash<QString, QString> hash3;
      QHash<QString, QString> hash4;
      const PlaylistEntry itemEntry =
         m_playlistModel->index(i, 0).data(
               PlaylistModel::ENTRY).value<PlaylistEntry>();

      hash["db_name"]     = itemEntry.thumbnailSystem;
      hash["label_noext"] = itemEntry.labelNoExt;
      hash["path"]        = itemEntry.path;
      hash["type"]        = THUMBNAIL_BOXART;

      hash2               = hash;
      hash3               = hash;
      hash4               = hash;

      hash2["type"]       = THUMBNAIL_SCREENSHOT;
      hash3["type"]       = THUMBNAIL_TITLE;
      hash4["type"]       = THUMBNAIL_LOGO;

      m_pendingPlaylistThumbnails.append(hash);
      m_pendingPlaylistThumbnails.append(hash2);
      m_pendingPlaylistThumbnails.append(hash3);
      m_pendingPlaylistThumbnails.append(hash4);
   }

   m_playlistThumbnailDownloadProgressDialog->setWindowModality(Qt::NonModal);
   m_playlistThumbnailDownloadProgressDialog->setMinimumDuration(0);
   m_playlistThumbnailDownloadProgressDialog->setRange(0,
         m_pendingPlaylistThumbnails.count());
   m_playlistThumbnailDownloadProgressDialog->setAutoClose(true);
   m_playlistThumbnailDownloadProgressDialog->setAutoReset(true);
   m_playlistThumbnailDownloadProgressDialog->setValue(0);
   m_playlistThumbnailDownloadProgressDialog->setLabelText(
         QString(msg_hash_to_str(MSG_DOWNLOADING)) + "...");
   m_playlistThumbnailDownloadProgressDialog->setCancelButtonText(tr("Cancel"));
   m_playlistThumbnailDownloadProgressDialog->show();

   m_downloadingPlaylistThumbnails = true;
   {
      QHash<QString, QString> firstThumbnail =
         m_pendingPlaylistThumbnails.takeAt(0);
      downloadNextPlaylistThumbnail(
            firstThumbnail.value("db_name"),
            firstThumbnail.value("label_noext"),
            firstThumbnail.value("path"),
            firstThumbnail.value("type"));
   }
}

/* All of the OptionsCategory/OptionsPage implementations below
 * build trees of the menu settings widgets (FormLayout,
 * SettingsGroup, CheckBox, etc.) and call into the menu code
 * (menu_displaylist_build_list, menu_setting_find_enum). Their
 * declarations are gated in ui_qt_widgets.h; the implementations
 * are gated to match. */
#ifdef HAVE_MENU

AchievementsCategory::AchievementsCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_RETRO_ACHIEVEMENTS_SETTINGS);
   setCategoryIcon("menu_achievements");
}

QVector<OptionsPage*> AchievementsCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new AchievementsPage(this);
   return pages;
}

AchievementsPage::AchievementsPage(QObject *parent) :
   OptionsPage(parent)
{
}

QWidget *AchievementsPage::widget()
{
   unsigned i;
   QWidget             *widget = new QWidget;
   QVBoxLayout         *layout = new QVBoxLayout;
   QHBoxLayout *columnsLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn = new QVBoxLayout;
   QVBoxLayout *rightColumn = new QVBoxLayout;
   settings_t*        settings = config_get_ptr();
   CheckBox   *enabledCheckBox = new CheckBox(MENU_ENUM_LABEL_CHEEVOS_ENABLE);
   menu_rows_t    *generalList = (menu_rows_t*)calloc(1, sizeof(*generalList));
   menu_rows_t *appearanceList = (menu_rows_t*)calloc(1, sizeof(*appearanceList));
   menu_rows_t *visibilityList = (menu_rows_t*)calloc(1, sizeof(*visibilityList));

   m_generalGroup              = new SettingsGroup("General");
   m_appearanceGroup           = new SettingsGroup(msg_hash_to_str(
      MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_SETTINGS));
   m_visibilityGroup           = new SettingsGroup(msg_hash_to_str(
      MENU_ENUM_LABEL_VALUE_CHEEVOS_VISIBILITY_SETTINGS));

   menu_displaylist_build_list(generalList, settings,
      DISPLAYLIST_RETRO_ACHIEVEMENTS_SETTINGS_LIST, true);

   for (i = 0; i < generalList->size; i++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
         menu_rows_get_actiondata_at_offset(generalList, i);

      if (cbs->enum_idx == MENU_ENUM_LABEL_CHEEVOS_ENABLE)
         continue;

      m_generalGroup->add(static_cast<msg_hash_enums>(cbs->enum_idx));
   }
   menu_rows_free(generalList);

   menu_displaylist_build_list(appearanceList, settings,
      DISPLAYLIST_CHEEVOS_APPEARANCE_SETTINGS_LIST, true);

   for (i = 0; i < appearanceList->size; i++)
   {
      menu_file_list_cbs_t* cbs = (menu_file_list_cbs_t*)
         menu_rows_get_actiondata_at_offset(appearanceList, i);

      m_appearanceGroup->add(static_cast<msg_hash_enums>(cbs->enum_idx));
   }
   menu_rows_free(appearanceList);

   menu_displaylist_build_list(visibilityList, settings,
      DISPLAYLIST_CHEEVOS_VISIBILITY_SETTINGS_LIST, true);

   for (i = 0; i < visibilityList->size; i++)
   {
      menu_file_list_cbs_t* cbs = (menu_file_list_cbs_t*)
         menu_rows_get_actiondata_at_offset(visibilityList, i);

      m_visibilityGroup->add(static_cast<msg_hash_enums>(cbs->enum_idx));
   }
   menu_rows_free(visibilityList);

   connect(enabledCheckBox, SIGNAL(stateChanged(int)),
           this,            SLOT(onAchievementEnabledChanged(int)));

   onAchievementEnabledChanged(enabledCheckBox->checkState());

   layout->addWidget(enabledCheckBox);
   leftColumn->addWidget(m_generalGroup);
   leftColumn->addWidget(m_appearanceGroup);
   rightColumn->addWidget(m_visibilityGroup);
   leftColumn->addStretch();
   rightColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   layout->addLayout(columnsLayout);
   layout->addStretch();

   widget->setLayout(layout);

   return widget;
}

void AchievementsPage::onAchievementEnabledChanged(int state)
{
   m_generalGroup->setDisabled(state == Qt::Unchecked);
   m_appearanceGroup->setDisabled(state == Qt::Unchecked);
   m_visibilityGroup->setDisabled(state == Qt::Unchecked);
}

static menu_rows_t *qt_displaylist_build(
      enum menu_displaylist_ctl_state state);
QPixmap getInvader(void);
/* The desktop Information page presents the same live display lists as
 * the internal menu. Rebuild them whenever the category is selected so
 * display, input and network changes are reflected without restarting. */
static void qt_information_clear_group(QWidget *group)
{
   QLayout *layout = group ? group->layout() : NULL;
   QLayoutItem *item = NULL;

   if (!layout)
      return;

   while ((item = layout->takeAt(0)) != NULL)
   {
      if (item->widget())
         delete item->widget();
      delete item;
   }
}

static void qt_information_populate_group(QWidget *group,
      enum menu_displaylist_ctl_state state)
{
   menu_rows_t *list;
   QVBoxLayout *layout;
   size_t i;

   if (!group)
      return;

   qt_information_clear_group(group);
   layout = qobject_cast<QVBoxLayout*>(group->layout());
   if (!layout)
      return;

   list = qt_displaylist_build(state);
   if (list)
   {
      for (i = 0; i < list->size; i++)
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
            menu_rows_get_actiondata_at_offset(list, i);
         const char *entry = list->list[i].path;
         QString text = entry ? QString::fromUtf8(entry).trimmed() : QString();
         QLabel *label;

#ifdef HAVE_MODELINE
         if (state == DISPLAYLIST_DISPLAY_INFO
               && cbs
               && cbs->enum_idx == MENU_ENUM_LABEL_DISPLAY_EDID_INFORMATION)
         {
            QPushButton *button = new QPushButton(
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISPLAY_EDID_INFORMATION),
                  group);
            QWidget *details = new QWidget(group);
            QVBoxLayout *detailsLayout = new QVBoxLayout(details);
            detailsLayout->setContentsMargins(12, 4, 0, 4);
            details->setVisible(false);
            button->setCheckable(true);
            layout->addWidget(button);
            layout->addWidget(details);
            QObject::connect(button, &QPushButton::toggled,
                  [button, details](bool checked)
            {
               if (checked && details->layout()->count() == 0)
                  qt_information_populate_group(details,
                        DISPLAYLIST_DISPLAY_EDID_INFO);
               details->setVisible(checked);
            });
            continue;
         }
#endif

         if (text.isEmpty())
            continue;

         label = new QLabel(text, group);
         label->setTextFormat(Qt::PlainText);
         label->setWordWrap(true);
         label->setTextInteractionFlags(Qt::TextSelectableByMouse);
         label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
         layout->addWidget(label);
      }
      menu_rows_free(list);
   }

   if (layout->count() == 0)
   {
      QLabel *label = new QLabel(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), group);
      label->setTextFormat(Qt::PlainText);
      label->setWordWrap(true);
      label->setTextInteractionFlags(Qt::TextSelectableByMouse);
      layout->addWidget(label);
   }
   layout->addStretch();
}

InformationCategory::InformationCategory(QWidget *parent)
   : OptionsCategory(parent)
   , m_page(NULL)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_INFORMATION);
   setCategoryIcon("menu_info");
}

QVector<OptionsPage*> InformationCategory::pages()
{
   QVector<OptionsPage*> pages;
   m_page = new InformationPage(this);
   pages << m_page;
   return pages;
}

void InformationCategory::load()
{
   if (m_page)
      m_page->load();
}

InformationPage::InformationPage(QObject *parent)
   : OptionsPage(parent)
   , m_widget(NULL)
   , m_systemGroup(NULL)
   , m_aboutGroup(NULL)
   , m_displayGroup(NULL)
   , m_inputGroup(NULL)
   , m_networkGroup(NULL)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_INFORMATION);
}

QWidget *InformationPage::widget()
{
   QHBoxLayout *columns;
   QVBoxLayout *left;
   QVBoxLayout *right;

   if (m_widget)
      return m_widget;

   m_widget = new QWidget;
   columns = new QHBoxLayout(m_widget);
   left = new QVBoxLayout;
   right = new QVBoxLayout;

   m_systemGroup = new QGroupBox(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SYSTEM_INFORMATION), m_widget);
   m_aboutGroup = new QGroupBox(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_HELP_ABOUT), m_widget);
   m_displayGroup = new QGroupBox(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISPLAY_INFORMATION), m_widget);
   m_inputGroup = new QGroupBox(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_INFORMATION), m_widget);
   m_networkGroup = new QGroupBox(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETWORK_INFORMATION), m_widget);

   m_systemGroup->setLayout(new QVBoxLayout);
   m_aboutGroup->setLayout(new QVBoxLayout);
   m_displayGroup->setLayout(new QVBoxLayout);
   m_inputGroup->setLayout(new QVBoxLayout);
   m_networkGroup->setLayout(new QVBoxLayout);

   left->addWidget(m_systemGroup);
   left->addStretch();
   right->addWidget(m_aboutGroup);
   right->addWidget(m_displayGroup);
   right->addWidget(m_inputGroup);
   right->addWidget(m_networkGroup);
   right->addStretch();

   columns->addLayout(left, 1);
   columns->addLayout(right, 1);
   columns->setAlignment(Qt::AlignTop);

   load();
   return m_widget;
}

void InformationPage::load()
{
   if (!m_widget)
      return;

   qt_information_populate_group(m_systemGroup, DISPLAYLIST_SYSTEM_INFO);
   qt_information_clear_group(m_aboutGroup);
   {
      QLabel *pixLabel = new QLabel(m_aboutGroup);
      QLabel *aboutLabel = new QLabel(m_aboutGroup);
      QString text = QString("RetroArch ")
         + QString(PACKAGE_VERSION)
         + QString("<br><br>")
         + "<a href=\"https://www.libretro.com/\">www.libretro.com</a>"
            "<br><br>"
         + "<a href=\"https://www.retroarch.com/\">www.retroarch.com</a>"
#ifdef HAVE_GIT_VERSION
            "<br><br>"
         + msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SYSTEM_INFO_GIT_VERSION)
         + QString(": ")
         + retroarch_git_version
#endif
         + QString("<br>")
         + msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SYSTEM_INFO_BUILD_DATE)
         + QString(": ")
         + __DATE__;
      QPixmap pix = getInvader();
      pixLabel->setAlignment(Qt::AlignCenter);
      pixLabel->setPixmap(pix);
      aboutLabel->setText(text);
      aboutLabel->setTextFormat(Qt::RichText);
      aboutLabel->setAlignment(Qt::AlignCenter);
      aboutLabel->setTextInteractionFlags(Qt::TextBrowserInteraction);
      aboutLabel->setOpenExternalLinks(true);
      m_aboutGroup->layout()->addWidget(pixLabel);
      m_aboutGroup->layout()->addWidget(aboutLabel);
   }
   qt_information_populate_group(m_displayGroup, DISPLAYLIST_DISPLAY_INFO);
   qt_information_populate_group(m_inputGroup, DISPLAYLIST_INPUT_INFO);
   qt_information_populate_group(m_networkGroup, DISPLAYLIST_NETWORK_INFO);
}

static bool qt_list_has_entry(const menu_rows_t *list,
      enum msg_hash_enums entry);
static void qt_settings_group_add_list(SettingsGroup *group,
      const menu_rows_t *list,
      const enum msg_hash_enums *skip_entries, size_t skip_count,
      const enum msg_hash_enums *only_entries, size_t only_count);
static void qt_settings_group_add_displaylist(SettingsGroup *group,
      enum menu_displaylist_ctl_state state,
      const enum msg_hash_enums *skip_entries, size_t skip_count,
      const enum msg_hash_enums *only_entries, size_t only_count);

AudioCategory::AudioCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_AUDIO_SETTINGS);
   setCategoryIcon("menu_audio");
}

QVector<OptionsPage*> AudioCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new AudioPage(this);

   return pages;
}

AudioPage::AudioPage(QObject *parent) :
   OptionsPage(parent)
{
}

QWidget *AudioPage::widget()
{
   QWidget *widget             = new QWidget;
   QVBoxLayout *layout         = new QVBoxLayout;
   QHBoxLayout *columnsLayout  = new QHBoxLayout;
   QVBoxLayout *leftColumn     = new QVBoxLayout;
   QVBoxLayout *rightColumn    = new QVBoxLayout;
   SettingsGroup *generalGroup = new SettingsGroup("General");
   SettingsGroup *outputGroup  = new SettingsGroup("Output");
   SettingsGroup *syncGroup    = new SettingsGroup(msg_hash_to_str(
         MENU_ENUM_LABEL_VALUE_AUDIO_SYNC));
   SettingsGroup *resamplerGroup = new SettingsGroup("Resampler");
   SettingsGroup *volumeGroup  = new SettingsGroup("Volume");
   SettingsGroup *menuSoundsGroup = new SettingsGroup(msg_hash_to_str(
         MENU_ENUM_LABEL_VALUE_MENU_SOUNDS));
   SettingsGroup *midiGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MIDI_SETTINGS));
   QGridLayout *volumeLayout   = new QGridLayout;
   static const enum msg_hash_enums generalSkip[] = {
      MENU_ENUM_LABEL_AUDIO_VOLUME,
      MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME,
      MENU_ENUM_LABEL_AUDIO_MUTE,
      MENU_ENUM_LABEL_AUDIO_MIXER_MUTE
   };
   static const enum msg_hash_enums outputSkip[] = {
      MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE,
      MENU_ENUM_LABEL_AUDIO_RESAMPLER_DRIVER,
      MENU_ENUM_LABEL_AUDIO_RESAMPLER_QUALITY,
      MENU_ENUM_LABEL_AUDIO_RESAMPLER_HQ_OVERSAMPLING,
      MENU_ENUM_LABEL_AUDIO_FASTPATH_S16,
      MENU_ENUM_LABEL_AUDIO_FORMAT_NEGOTIATION
   };
   static const enum msg_hash_enums midiVolumeSkip[] = {
      MENU_ENUM_LABEL_MIDI_VOLUME
   };
   static const enum msg_hash_enums resamplerEntries[] = {
      MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE,
      MENU_ENUM_LABEL_AUDIO_RESAMPLER_DRIVER,
      MENU_ENUM_LABEL_AUDIO_RESAMPLER_QUALITY,
      MENU_ENUM_LABEL_AUDIO_RESAMPLER_HQ_OVERSAMPLING,
      MENU_ENUM_LABEL_AUDIO_FASTPATH_S16,
      MENU_ENUM_LABEL_AUDIO_FORMAT_NEGOTIATION
   };

   /* Build the ordinary controls from the same lists used by the menu.
    * Action entries are ignored by the SettingsGroup helper. */
   qt_settings_group_add_displaylist(generalGroup,
         DISPLAYLIST_AUDIO_SETTINGS_LIST,
         generalSkip, ARRAY_SIZE(generalSkip), NULL, 0);
   {
      menu_rows_t *outputList = qt_displaylist_build(
            DISPLAYLIST_AUDIO_OUTPUT_SETTINGS_LIST);
      qt_settings_group_add_list(outputGroup, outputList,
            outputSkip, ARRAY_SIZE(outputSkip), NULL, 0);
      qt_settings_group_add_list(resamplerGroup, outputList, NULL, 0,
            resamplerEntries, ARRAY_SIZE(resamplerEntries));
      if (outputList)
         menu_rows_free(outputList);
   }
   qt_settings_group_add_displaylist(syncGroup,
         DISPLAYLIST_AUDIO_SYNCHRONIZATION_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(menuSoundsGroup,
         DISPLAYLIST_MENU_SOUNDS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(midiGroup,
         DISPLAYLIST_MIDI_SETTINGS_LIST,
         midiVolumeSkip, ARRAY_SIZE(midiVolumeSkip), NULL, 0);
   {
      rarch_setting_t *midiVolume = menu_setting_find_enum(
            MENU_ENUM_LABEL_MIDI_VOLUME);
      if (midiVolume && midiVolume->value.target.unsigned_integer)
      {
         QHBoxLayout *midiVolumeLayout = new QHBoxLayout;
         QSlider *slider = new QSlider(Qt::Horizontal);
         QSpinBox *spinBox = new QSpinBox;
         slider->setRange((int)midiVolume->aux.range.min, (int)midiVolume->aux.range.max);
         spinBox->setRange((int)midiVolume->aux.range.min, (int)midiVolume->aux.range.max);
         slider->setValue((int)*midiVolume->value.target.unsigned_integer);
         spinBox->setValue((int)*midiVolume->value.target.unsigned_integer);
         {
            SettingResetMenu *reset = new SettingResetMenu(spinBox, midiVolume);
            reset->watch(slider);
            QObject::connect(reset, SIGNAL(integerReset(int)), slider, SLOT(setValue(int)));
         }
         /* The spin box is the single writer: the slider only feeds
          * it, so each edit runs the change handler once (it ran twice
          * when both widgets wrote the setting and echoed each other). */
         QObject::connect(slider, &QSlider::valueChanged,
               spinBox, &QSpinBox::setValue);
         QObject::connect(spinBox,
               static_cast<void (QSpinBox::*)(int)>(&QSpinBox::valueChanged),
               [midiVolume, slider](int value)
               {
                  bool blocked = slider->blockSignals(true);
                  *midiVolume->value.target.unsigned_integer = (unsigned)value;
                  setting_generic_handle_change(midiVolume);
                  slider->setValue(value);
                  slider->blockSignals(blocked);
               });
         midiVolumeLayout->addWidget(slider, 1);
         midiVolumeLayout->addWidget(spinBox);
         midiGroup->addRow(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MIDI_VOLUME),
               midiVolumeLayout);
      }
   }
#ifdef HAVE_MICROPHONE
   {
      SettingsGroup *microphoneGroup = new SettingsGroup(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MICROPHONE_SETTINGS));
      qt_settings_group_add_displaylist(microphoneGroup,
            DISPLAYLIST_MICROPHONE_SETTINGS_LIST, NULL, 0, NULL, 0);
      rightColumn->addWidget(microphoneGroup);
   }
#endif
   /* Keep the two volume sliders and their mute buttons together. */
   volumeLayout->addWidget(new QLabel(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUDIO_VOLUME), widget),
         0, 0);
   volumeLayout->addWidget(new CheckableIcon(
            MENU_ENUM_LABEL_AUDIO_MUTE,
            qApp->style()->standardIcon(QStyle::SP_MediaVolumeMuted)), 0, 1);
   volumeLayout->addLayout(new FloatSliderAndSpinBox(
            MENU_ENUM_LABEL_AUDIO_VOLUME), 0, 2);
   volumeLayout->addWidget(new QLabel(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUDIO_MIXER_VOLUME), widget),
         1, 0);
   volumeLayout->addWidget(new CheckableIcon(
            MENU_ENUM_LABEL_AUDIO_MIXER_MUTE,
            qApp->style()->standardIcon(QStyle::SP_MediaVolumeMuted)), 1, 1);
   volumeLayout->addLayout(new FloatSliderAndSpinBox(
            MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME), 1, 2);
   volumeGroup->addRow(volumeLayout);

   leftColumn->addWidget(outputGroup);
   leftColumn->addWidget(syncGroup);
   leftColumn->addWidget(volumeGroup);
   leftColumn->addWidget(generalGroup);

   rightColumn->addWidget(resamplerGroup);
   rightColumn->addWidget(menuSoundsGroup);
   rightColumn->addWidget(midiGroup);
   leftColumn->addStretch();
   rightColumn->addStretch();

   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   layout->addLayout(columnsLayout);
   layout->addStretch();
   widget->setLayout(layout);
   return widget;
}

InputCategory::InputCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_INPUT_SETTINGS);
   setCategoryIcon("core-input-remapping-options");
}

QVector<OptionsPage*> InputCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new InputPage(this);
   pages << new HotkeyBindsPage(this);

   return pages;
}

InputPage::InputPage(QObject *parent) :
   OptionsPage(parent) { }

QWidget *InputPage::widget()
{
   QWidget *widget             = new QWidget;
   QVBoxLayout *layout         = new QVBoxLayout;
   QHBoxLayout *columnsLayout  = new QHBoxLayout;
   QVBoxLayout *leftColumn    = new QVBoxLayout;
   QVBoxLayout *rightColumn   = new QVBoxLayout;
   SettingsGroup *generalGroup = new SettingsGroup("General");
   SettingsGroup *menuGroup    = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_MENU_SETTINGS));
   SettingsGroup *turboGroup   = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_TURBO_FIRE_SETTINGS));
   SettingsGroup *sensorGroup  = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_SENSOR_SETTINGS));
   SettingsGroup *hapticGroup  = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_HAPTIC_FEEDBACK_SETTINGS));

   qt_settings_group_add_displaylist(generalGroup,
         DISPLAYLIST_INPUT_PORT_SETUP_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(generalGroup,
         DISPLAYLIST_INPUT_MAPPING_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(generalGroup,
         DISPLAYLIST_INPUT_PERIPHERAL_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(generalGroup,
         DISPLAYLIST_INPUT_BEHAVIOR_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(menuGroup,
         DISPLAYLIST_INPUT_MENU_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(turboGroup,
         DISPLAYLIST_INPUT_TURBO_FIRE_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(sensorGroup,
         DISPLAYLIST_INPUT_SENSOR_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(hapticGroup,
         DISPLAYLIST_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST, NULL, 0, NULL, 0);

   leftColumn->addWidget(generalGroup);
   rightColumn->addWidget(menuGroup);
   rightColumn->addWidget(turboGroup);
   rightColumn->addWidget(sensorGroup);
   rightColumn->addWidget(hapticGroup);
   leftColumn->addStretch();
   rightColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   layout->addLayout(columnsLayout);
   layout->addStretch();
   widget->setLayout(layout);
   return widget;
}

HotkeyBindsPage::HotkeyBindsPage(QObject *parent) :
   OptionsPage(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_INPUT_HOTKEY_BINDS);
}

QWidget *HotkeyBindsPage::widget()
{
   unsigned i;
   QWidget *widget         = new QWidget;
   QHBoxLayout *layout     = new QHBoxLayout;
   FormLayout *mainLayout  = new FormLayout;
   settings_t *settings    = config_get_ptr();
   menu_rows_t *list       = (menu_rows_t*)calloc(1, sizeof(*list));

   menu_displaylist_build_list(list, settings,
         DISPLAYLIST_INPUT_HOTKEY_BINDS_LIST, true);

   for (i = 0; i < list->size; i++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
         menu_rows_get_actiondata_at_offset(list, i);

      mainLayout->add(menu_setting_find_enum(static_cast<msg_hash_enums>(cbs->enum_idx)));
   }

   menu_rows_free(list);

   layout->addLayout(mainLayout);

   widget->setLayout(layout);

   return widget;
}

UserBindsPage::UserBindsPage(QObject *parent) :
   OptionsPage(parent) { setDisplayName("User Binds"); }

QWidget *UserBindsPage::widget()
{
   unsigned p, retro_id;
   settings_t *settings      = config_get_ptr();
   unsigned max_users    = settings->uints.input_max_users;
   QWidget *widget       = new QWidget;
   QGridLayout *layout   = new QGridLayout;
   QComboBox *userCombo  = new QComboBox;
   QStackedWidget *stack = new QStackedWidget;

   for (p = 0; p < max_users; p++)
   {
      userCombo->addItem(QString::number(p));

      QWidget *uWidget = new QWidget();
      FormLayout *form = new FormLayout();

      for (retro_id = 0; retro_id < RARCH_FIRST_CUSTOM_BIND + 20; retro_id++)
      {
         char descriptor[300];
         const struct retro_keybind *keybind   =
            input_config_bind(p, retro_id);
         const struct retro_keybind *auto_bind =
            (const struct retro_keybind*)
            input_config_get_bind_auto(p, retro_id);

         input_config_get_bind_string(settings, descriptor,
            keybind, auto_bind,
            input_config_bind_names(p, retro_id),
            input_autoconf_bind_names(p, retro_id),
            true, sizeof(descriptor));

         QString label = msg_hash_to_str(input_config_bind_label(retro_id));

         form->addRow(QString(msg_hash_to_str(input_config_bind_label(retro_id))),
               new QPushButton(QString(descriptor)));
      }

      uWidget->setLayout(form);

      stack->addWidget(uWidget);
   }

   connect(userCombo, SIGNAL(activated(int)),
         stack, SLOT(setCurrentIndex(int)));

   layout->addWidget(userCombo, 0, 0);
   layout->addWidget(stack, 1, 0);

   widget->setLayout(layout);

   return widget;
}

LatencyCategory::LatencyCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_LATENCY_SETTINGS);
   setCategoryIcon("menu_latency");
}

QVector<OptionsPage*> LatencyCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new LatencyPage(this);
   return pages;
}

LatencyPage::LatencyPage(QObject *parent) :
   OptionsPage(parent) { }

QWidget *LatencyPage::widget()
{
   QWidget *widget            = new QWidget;
   QVBoxLayout *layout        = new QVBoxLayout;
   QHBoxLayout *contentLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn    = new QVBoxLayout;
   SettingsGroup *latencyGroup = new SettingsGroup("Latency");
   SettingsGroup *runAheadGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RUNAHEAD_MODE));
   rarch_setting_t *hardSyncSetting = menu_setting_find_enum(
         MENU_ENUM_LABEL_VIDEO_HARD_SYNC);
   static const enum msg_hash_enums latencySkip[] = {
      MENU_ENUM_LABEL_RUNAHEAD_MODE,
      MENU_ENUM_LABEL_RUN_AHEAD_FRAMES,
      MENU_ENUM_LABEL_PREEMPT_FRAMES,
      MENU_ENUM_LABEL_RUN_AHEAD_HIDE_WARNINGS,
      MENU_ENUM_LABEL_VIDEO_HARD_SYNC,
      MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES
   };
   static const enum msg_hash_enums runAheadEntries[] = {
      MENU_ENUM_LABEL_RUNAHEAD_MODE,
      MENU_ENUM_LABEL_RUN_AHEAD_FRAMES,
      MENU_ENUM_LABEL_PREEMPT_FRAMES,
      MENU_ENUM_LABEL_RUN_AHEAD_HIDE_WARNINGS
   };

   {
      menu_rows_t *latencyList = qt_displaylist_build(
            DISPLAYLIST_LATENCY_SETTINGS_LIST);
      qt_settings_group_add_list(latencyGroup, latencyList,
            latencySkip, ARRAY_SIZE(latencySkip), NULL, 0);
      latencyGroup->add(MENU_ENUM_LABEL_INPUT_POLL_TYPE_BEHAVIOR);
      qt_settings_group_add_list(runAheadGroup, latencyList, NULL, 0,
            runAheadEntries, ARRAY_SIZE(runAheadEntries));
      if (latencyList)
         menu_rows_free(latencyList);
   }

   leftColumn->addWidget(latencyGroup);
   if (hardSyncSetting)
   {
      CheckableSettingsGroup *hardSyncGroup =
         new CheckableSettingsGroup(hardSyncSetting);
      hardSyncGroup->add(MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES);
      leftColumn->addWidget(hardSyncGroup);
   }
   leftColumn->addWidget(runAheadGroup);
   leftColumn->addStretch();
   contentLayout->addLayout(leftColumn, 1);
   contentLayout->addStretch(1);
   layout->addLayout(contentLayout);
   layout->addStretch();
   widget->setLayout(layout);
   return widget;
}

NetworkCategory::NetworkCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_NETWORK_SETTINGS);
   setCategoryIcon("menu_network");
}

QVector<OptionsPage*> NetworkCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new NetplayPage(this);

   return pages;
}

NetplayPage::NetplayPage(QObject *parent) :
   OptionsPage(parent)
   ,m_mitmButtons(NULL)
{
   setDisplayName("General");
}

QWidget *NetplayPage::widget()
{
   QWidget *widget            = new QWidget;
   QVBoxLayout *mainLayout    = new QVBoxLayout;
   QHBoxLayout *columnsLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn    = new QVBoxLayout;
   QVBoxLayout *rightColumn   = new QVBoxLayout;
   SettingsGroup *netplayGroup = new SettingsGroup("Netplay");
   SettingsGroup *updaterGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UPDATER_SETTINGS));
   QGridLayout *layout        = new QGridLayout;
   FormLayout *checksLayout   = new FormLayout;
   SettingsGroup *serverGroup  = new SettingsGroup("Server");
   SettingsGroup *syncGroup   = new SettingsGroup("Synchronization");
   SettingsGroup *slaveGroup  = new SettingsGroup("Slave-Mode");
   SettingsGroup *inputGroup  = new SettingsGroup("Input Sharing");
   SettingsGroup *deviceGroup = new SettingsGroup("Device Request");
   SettingsGroup *networkGroup = new SettingsGroup("Network Services");
#ifdef HAVE_SMBCLIENT
   SettingsGroup *smbGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SMB_CLIENT_SETTINGS));
#endif
#ifdef HAVE_NFSCLIENT
   SettingsGroup *nfsGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NFS_CLIENT_SETTINGS));
#endif
   FormLayout *serverForm     = new FormLayout;
   QGridLayout *requestGrid   = new QGridLayout;
   unsigned i                 = 0;
   unsigned row               = 0;
   unsigned column            = 0;
   static const enum msg_hash_enums networkSkip[] = {
      MENU_ENUM_LABEL_NETPLAY_PUBLIC_ANNOUNCE,
      MENU_ENUM_LABEL_NETPLAY_USE_MITM_SERVER,
      MENU_ENUM_LABEL_NETPLAY_MITM_SERVER,
      MENU_ENUM_LABEL_NETPLAY_CUSTOM_MITM_SERVER,
      MENU_ENUM_LABEL_NETPLAY_IP_ADDRESS,
      MENU_ENUM_LABEL_NETPLAY_TCP_UDP_PORT,
      MENU_ENUM_LABEL_NETPLAY_MAX_CONNECTIONS,
      MENU_ENUM_LABEL_NETPLAY_MAX_PING,
      MENU_ENUM_LABEL_NETPLAY_PASSWORD,
      MENU_ENUM_LABEL_NETPLAY_SPECTATE_PASSWORD,
      MENU_ENUM_LABEL_NETPLAY_START_AS_SPECTATOR,
      MENU_ENUM_LABEL_NETPLAY_FADE_CHAT,
      MENU_ENUM_LABEL_NETPLAY_CHAT_COLOR_NAME,
      MENU_ENUM_LABEL_NETPLAY_CHAT_COLOR_MSG,
      MENU_ENUM_LABEL_NETPLAY_ALLOW_PAUSING,
      MENU_ENUM_LABEL_NETPLAY_ALLOW_SLAVES,
      MENU_ENUM_LABEL_NETPLAY_REQUIRE_SLAVES,
      MENU_ENUM_LABEL_NETPLAY_CHECK_FRAMES,
      MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_MIN,
      MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_RANGE,
      MENU_ENUM_LABEL_NETPLAY_NAT_TRAVERSAL,
      MENU_ENUM_LABEL_NETPLAY_SHARE_DIGITAL,
      MENU_ENUM_LABEL_NETPLAY_SHARE_ANALOG,
      MENU_ENUM_LABEL_NETWORK_ON_DEMAND_THUMBNAILS,
      MENU_ENUM_LABEL_NETPLAY_ANALOG_JOYPADS,
      MENU_ENUM_LABEL_NETPLAY_LOCKSTEP,
      MENU_ENUM_LABEL_NETPLAY_LINK,
      MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICES,
#ifdef HAVE_SMBCLIENT
      MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS,
#endif
#ifdef HAVE_NFSCLIENT
      MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS,
#endif
   };

   checksLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_PUBLIC_ANNOUNCE));
   checksLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_START_AS_SPECTATOR));
   checksLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_FADE_CHAT));
   checksLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_ALLOW_PAUSING));
   checksLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_ANALOG_JOYPADS));
   checksLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_LOCKSTEP));
   checksLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_LINK));
   checksLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETWORK_ON_DEMAND_THUMBNAILS));
   {
      const enum msg_hash_enums colorSettings[] = {
         MENU_ENUM_LABEL_NETPLAY_CHAT_COLOR_NAME,
         MENU_ENUM_LABEL_NETPLAY_CHAT_COLOR_MSG
      };
      unsigned c;
      for (c = 0; c < ARRAY_SIZE(colorSettings); c++)
      {
         rarch_setting_t *colorSetting = menu_setting_find_enum(colorSettings[c]);
         if (colorSetting && colorSetting->value.target.unsigned_integer)
         {
            QPushButton *colorButton = new QPushButton;
            colorButton->setProperty("packedSettingColor", true);
            new SettingResetMenu(colorButton, colorSetting);
            const auto updateColorButton = [colorSetting, colorButton]()
            {
               const unsigned color = *colorSetting->value.target.unsigned_integer & 0xFFFFFF;
               colorButton->setText(QString("#%1").arg(color, 6, 16, QChar('0')).toUpper());
               colorButton->setStyleSheet(QString("background-color: #%1;").arg(color, 6, 16, QChar('0')));
            };
            updateColorButton();
            QObject::connect(colorButton, &QPushButton::clicked,
                  [colorSetting, updateColorButton]()
                  {
                     const QColor initial((int)((*colorSetting->value.target.unsigned_integer >> 16) & 0xFF),
                           (int)((*colorSetting->value.target.unsigned_integer >> 8) & 0xFF),
                           (int)(*colorSetting->value.target.unsigned_integer & 0xFF));
                     const QColor chosen = QColorDialog::getColor(initial, nullptr);
                     if (chosen.isValid())
                     {
                        *colorSetting->value.target.unsigned_integer =
                           (unsigned)((chosen.red() << 16) | (chosen.green() << 8) | chosen.blue());
                        setting_generic_handle_change(colorSetting);
                        updateColorButton();
                     }
                  });
            checksLayout->addRow(colorSetting->short_description
                  ? colorSetting->short_description : "Chat Color", colorButton);
         }
      }
   }

   serverForm->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_IP_ADDRESS));
   serverForm->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_TCP_UDP_PORT));
   serverForm->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_MAX_CONNECTIONS));
   serverForm->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_MAX_PING));
   serverForm->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_PASSWORD));
   serverForm->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_SPECTATE_PASSWORD));
   serverForm->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_NAT_TRAVERSAL));

   {
      QGroupBox *mitmGroup = createMitmServerGroup();
      if (mitmGroup)
         serverGroup->addRow(mitmGroup);
   }
   /* Keep address/password fields at full width beneath the relay
    * selection controls; placing the two forms side-by-side squeezed
    * the editable fields into a narrow column. */
   serverGroup->addRow(serverForm);

   slaveGroup->add(MENU_ENUM_LABEL_NETPLAY_ALLOW_SLAVES);
   slaveGroup->add(MENU_ENUM_LABEL_NETPLAY_REQUIRE_SLAVES);

   syncGroup->add(MENU_ENUM_LABEL_NETPLAY_CHECK_FRAMES);
   syncGroup->add(MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_MIN);
   syncGroup->add(MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_RANGE);

   inputGroup->add(MENU_ENUM_LABEL_NETPLAY_SHARE_DIGITAL);
   inputGroup->add(MENU_ENUM_LABEL_NETPLAY_SHARE_ANALOG);

   for (i = 0; i < MAX_USERS; i++)
   {
      if (column % 4 == 0)
      {
         column = 0;
         row++;
      }
      requestGrid->addWidget(new CheckBox((enum msg_hash_enums)(
                  MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICE_1 + i)), row, column);
      column++;
   }

   deviceGroup->addRow(requestGrid);

   layout->addLayout(checksLayout, 0, 0, 1, 2);
   layout->addWidget(serverGroup, 1, 0, 1, 2);
   layout->addWidget(slaveGroup, 2, 0, 1, 1);
   layout->addWidget(syncGroup, 2, 1, 2, 1);
   layout->addWidget(inputGroup, 3, 0, 1, 1);
   layout->addWidget(deviceGroup, 4, 0, 1, 2);

   netplayGroup->addRow(layout);

   /* Keep the Network category in sync with the internal menu list.
    * The entries already represented by the custom Netplay controls above
    * are excluded; all remaining ordinary settings are added here. */
   qt_settings_group_add_displaylist(networkGroup,
         DISPLAYLIST_NETWORK_SETTINGS_LIST, networkSkip,
         ARRAY_SIZE(networkSkip), NULL, 0);
#ifdef HAVE_SMBCLIENT
   qt_settings_group_add_displaylist(smbGroup,
         DISPLAYLIST_SMB_CLIENT_SETTINGS_LIST, NULL, 0, NULL, 0);
   networkGroup->addRow(smbGroup);
#endif
#ifdef HAVE_NFSCLIENT
   qt_settings_group_add_displaylist(nfsGroup,
         DISPLAYLIST_NFS_CLIENT_SETTINGS_LIST, NULL, 0, NULL, 0);
   networkGroup->addRow(nfsGroup);
#endif

   {
      static const enum msg_hash_enums updaterPathSkip[] = {
         MENU_ENUM_LABEL_CORE_UPDATER_BUILDBOT_URL,
         MENU_ENUM_LABEL_BUILDBOT_ASSETS_URL
      };
      qt_settings_group_add_displaylist(updaterGroup,
            DISPLAYLIST_UPDATER_SETTINGS_LIST, updaterPathSkip,
            ARRAY_SIZE(updaterPathSkip), NULL, 0);
      qt_settings_group_add_compact_path(updaterGroup,
            MENU_ENUM_LABEL_CORE_UPDATER_BUILDBOT_URL, false);
      qt_settings_group_add_compact_path(updaterGroup,
            MENU_ENUM_LABEL_BUILDBOT_ASSETS_URL, false);
   }

   leftColumn->addWidget(netplayGroup);
   rightColumn->addWidget(networkGroup);
   rightColumn->addWidget(updaterGroup);
   leftColumn->addStretch();
   rightColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   mainLayout->addLayout(columnsLayout);
   widget->setLayout(mainLayout);

   return widget;
}

QGroupBox *NetplayPage::createMitmServerGroup()
{
#ifdef HAVE_NETWORKING
   size_t i;
   const char *netplay_mitm_server;
   CheckableSettingsGroup *groupBox = new CheckableSettingsGroup(
      MENU_ENUM_LABEL_NETPLAY_USE_MITM_SERVER);
   QButtonGroup *buttonGroup        = new QButtonGroup(this);
   rarch_setting_t *setting         = menu_setting_find_enum(
      MENU_ENUM_LABEL_NETPLAY_MITM_SERVER);

   if (!setting)
      return nullptr;

   m_mitmButtons = buttonGroup;
   netplay_mitm_server = setting->value.target.string;

   for (i = 0; i < ARRAY_SIZE(netplay_mitm_server_list); i++)
   {
      const mitm_server_t *server      = &netplay_mitm_server_list[i];
      QRadioButton        *radioButton = new QRadioButton(
         msg_hash_to_str(server->description));
      SettingResetMenu *reset = new SettingResetMenu(radioButton, setting);
      connect(reset, SIGNAL(settingReset()), this, SLOT(onMitmReset()));

      if (string_is_equal(server->name, netplay_mitm_server))
         radioButton->setChecked(true);

      buttonGroup->addButton(radioButton, i);
      groupBox->addRow(radioButton);
   }

   groupBox->add(MENU_ENUM_LABEL_NETPLAY_CUSTOM_MITM_SERVER);

#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
   connect(buttonGroup, &QButtonGroup::idClicked, this,
         &NetplayPage::onRadioButtonClicked);
#else
   connect(buttonGroup, SIGNAL(buttonClicked(int)), this,
      SLOT(onRadioButtonClicked(int)));
#endif

   return groupBox;
#else
   return nullptr;
#endif
}

void NetplayPage::onMitmReset()
{
#ifdef HAVE_NETWORKING
   size_t i;
   rarch_setting_t *setting = menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_MITM_SERVER);
   if (!setting || !m_mitmButtons)
      return;
   for (i = 0; i < ARRAY_SIZE(netplay_mitm_server_list); i++)
      if (string_is_equal(netplay_mitm_server_list[i].name,
               setting->value.target.string) && m_mitmButtons->button((int)i))
      {
         m_mitmButtons->button((int)i)->setChecked(true);
         break;
      }
#endif
}

void NetplayPage::onRadioButtonClicked(int id)
{
#ifdef HAVE_NETWORKING
   rarch_setting_t *setting =
      menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_MITM_SERVER);

   if (!setting)
      return;

   strlcpy(setting->value.target.string,
         netplay_mitm_server_list[id].name, setting->size);
#else
   (void)id;
#endif
}

OnscreenDisplayCategory::OnscreenDisplayCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_ONSCREEN_DISPLAY_SETTINGS);
   setCategoryIcon("menu_osd");
}

QVector<OptionsPage*> OnscreenDisplayCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new OverlayPage(this);

   return pages;
}

NotificationsPage::NotificationsPage(QObject *parent) :
   OptionsPage(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_ONSCREEN_NOTIFICATIONS_SETTINGS);
}

QWidget *NotificationsPage::widget()
{
   QWidget                            *widget = new QWidget;
   QVBoxLayout                        *layout = new QVBoxLayout;
   CheckableSettingsGroup *notificationsGroup = new CheckableSettingsGroup(
         MENU_ENUM_LABEL_VIDEO_FONT_ENABLE);
   CheckableSettingsGroup            *bgGroup = new CheckableSettingsGroup(
         MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_ENABLE);

   notificationsGroup->add(MENU_ENUM_LABEL_FPS_SHOW);
   notificationsGroup->add(MENU_ENUM_LABEL_FPS_UPDATE_INTERVAL);
   notificationsGroup->add(MENU_ENUM_LABEL_FRAMECOUNT_SHOW);
   notificationsGroup->add(MENU_ENUM_LABEL_MEMORY_SHOW);
   notificationsGroup->add(MENU_ENUM_LABEL_MEMORY_UPDATE_INTERVAL);
   notificationsGroup->add(MENU_ENUM_LABEL_TIME_SHOW);
   notificationsGroup->add(MENU_ENUM_LABEL_STATISTICS_SHOW);
   notificationsGroup->add(MENU_ENUM_LABEL_NETPLAY_PING_SHOW);
   notificationsGroup->add(MENU_ENUM_LABEL_VIDEO_FONT_PATH);
   notificationsGroup->add(MENU_ENUM_LABEL_VIDEO_FONT_SIZE);
   notificationsGroup->add(MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_X);
   notificationsGroup->add(MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_Y);
   /* TODO/FIXME - localize */
   notificationsGroup->addRow("Notification Color: ", new FloatColorButton(
      MENU_ENUM_LABEL_VIDEO_MESSAGE_COLOR_RED,
      MENU_ENUM_LABEL_VIDEO_MESSAGE_COLOR_GREEN,
      MENU_ENUM_LABEL_VIDEO_MESSAGE_COLOR_BLUE));
   /* TODO/FIXME - localize */
   bgGroup->addRow("Notification Background Color: ", new UIntColorButton(
      MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_RED,
      MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_GREEN,
      MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_BLUE));
   bgGroup->add(MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_OPACITY);

   notificationsGroup->addRow(bgGroup);

   notificationsGroup->add(MENU_ENUM_LABEL_MENU_WIDGETS_ENABLE);
   notificationsGroup->add(MENU_ENUM_LABEL_MENU_WIDGET_SCALE_AUTO);
   notificationsGroup->add(MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR);
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
   notificationsGroup->add(MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR_WINDOWED);
#endif
   notificationsGroup->add(MENU_ENUM_LABEL_MENU_SHOW_LOAD_CONTENT_ANIMATION);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_AUTOCONFIG);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_AUTOCONFIG_FAILS);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_REMAP_LOAD);
#ifdef HAVE_CORE_SIGNING_TEST_KEY
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_CORE_SIGNING_TEST_KEY);
#endif
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_CONFIG_OVERRIDE_LOAD);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_SET_INITIAL_DISK);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_SAVE_STATE);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_FAST_FORWARD);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_CHEATS_APPLIED);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_DURATION);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_FLASH);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_REFRESH_RATE);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_NETPLAY_EXTRA);
   notificationsGroup->add(MENU_ENUM_LABEL_NOTIFICATION_SHOW_WHEN_MENU_IS_ALIVE);
   {
      SettingsGroup *notificationViewsGroup = new SettingsGroup("Additional Notification Options");
      static const enum msg_hash_enums notificationViewsEntries[] = {
         MENU_ENUM_LABEL_STATISTICS_HIDE_IN_MENU,
         MENU_ENUM_LABEL_NOTIFICATION_SHOW_PATCH_APPLIED,
         MENU_ENUM_LABEL_NOTIFICATION_SHOW_DISK_CONTROL
      };
      qt_settings_group_add_displaylist(notificationViewsGroup,
            DISPLAYLIST_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST,
            NULL, 0, notificationViewsEntries,
            ARRAY_SIZE(notificationViewsEntries));
      notificationsGroup->addRow(notificationViewsGroup);
   }

   layout->addWidget(notificationsGroup);

   layout->addStretch();

   widget->setLayout(layout);

   return widget;
}

OverlayPage::OverlayPage(QObject *parent) :
   OptionsPage(parent)
{
   setDisplayName("General");
}

QWidget *OverlayPage::widget()
{
   QWidget *widget = new QWidget;
   QVBoxLayout *layout = new QVBoxLayout;
   QHBoxLayout *columnsLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn = new QVBoxLayout;
   QVBoxLayout *rightColumn = new QVBoxLayout;

#if defined(HAVE_OVERLAY)
   {
      CheckableSettingsGroup *overlayGroup = new CheckableSettingsGroup(
            MENU_ENUM_LABEL_INPUT_OVERLAY_ENABLE);

      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_AUTOLOAD_PREFERRED);
      overlayGroup->add(MENU_ENUM_LABEL_INPUT_OVERLAY_AUTO_ROTATE);
      overlayGroup->add(MENU_ENUM_LABEL_INPUT_OVERLAY_HIDE_IN_MENU);
      overlayGroup->add(MENU_ENUM_LABEL_INPUT_OVERLAY_HIDE_WHEN_GAMEPAD_CONNECTED);
      overlayGroup->add(MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_MOUSE_CURSOR);
      overlayGroup->add(MENU_ENUM_LABEL_INPUT_OVERLAY_ALLOW_ANIMATED_IMAGES);
      overlayGroup->add(MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS);
      overlayGroup->add(MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS_PORT);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_PRESET);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_OPACITY);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_SCALE_LANDSCAPE);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_LANDSCAPE);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_X_SEPARATION_LANDSCAPE);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_LANDSCAPE);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_X_OFFSET_LANDSCAPE);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_LANDSCAPE);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_SCALE_PORTRAIT);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_PORTRAIT);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_X_SEPARATION_PORTRAIT);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_X_OFFSET_PORTRAIT);
      overlayGroup->add(MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_PORTRAIT);
      {
         static const enum msg_hash_enums overlayExtraEntries[] = {
            MENU_ENUM_LABEL_INPUT_OVERLAY_BEHIND_MENU,
            MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_DIAGONAL_SENSITIVITY,
            MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_DIAGONAL_SENSITIVITY,
            MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_METHOD,
            MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_METHOD,
            MENU_ENUM_LABEL_INPUT_OVERLAY_CONTACT_SCALE,
            MENU_ENUM_LABEL_INPUT_OVERLAY_ANALOG_RECENTER_ZONE,
            MENU_ENUM_LABEL_INPUT_OVERLAY_AUTO_SCALE,
            MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_PORTRAIT,
            MENU_ENUM_LABEL_INPUT_OVERLAY_POINTER_ENABLE
         };
         qt_settings_group_add_displaylist(overlayGroup,
               DISPLAYLIST_ONSCREEN_OVERLAY_SETTINGS_LIST,
               NULL, 0, overlayExtraEntries,
               ARRAY_SIZE(overlayExtraEntries));
      }
      {
         SettingsGroup *lightgunGroup = new SettingsGroup(
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OVERLAY_LIGHTGUN_SETTINGS));
         SettingsGroup *mouseGroup = new SettingsGroup(
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OVERLAY_MOUSE_SETTINGS));
         SettingsGroup *oskGroup = new SettingsGroup(
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OSK_OVERLAY_SETTINGS));
         qt_settings_group_add_displaylist(lightgunGroup,
               DISPLAYLIST_OVERLAY_LIGHTGUN_SETTINGS_LIST, NULL, 0, NULL, 0);
         qt_settings_group_add_displaylist(mouseGroup,
               DISPLAYLIST_OVERLAY_MOUSE_SETTINGS_LIST, NULL, 0, NULL, 0);
         qt_settings_group_add_displaylist(oskGroup,
               DISPLAYLIST_OSK_OVERLAY_SETTINGS_LIST, NULL, 0, NULL, 0);
         overlayGroup->addRow(lightgunGroup);
         overlayGroup->addRow(mouseGroup);
         overlayGroup->addRow(oskGroup);
      }

      rightColumn->addWidget(overlayGroup);
   }
#endif

   {
      NotificationsPage *notificationsPage = new NotificationsPage(this);
      leftColumn->addWidget(notificationsPage->widget());
   }

   leftColumn->addStretch();
   rightColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   layout->addLayout(columnsLayout);
   widget->setLayout(layout);
   return widget;
}

PlaylistsCategory::PlaylistsCategory(QWidget *parent) : OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_PLAYLIST_SETTINGS);
   setCategoryIcon("menu_playlist");
}

QVector<OptionsPage*> PlaylistsCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new PlaylistsPage(this);

   return pages;
}

PlaylistsPage::PlaylistsPage(QObject *parent) :
   OptionsPage(parent)
{
}

QWidget *PlaylistsPage::widget()
{
   QWidget *widget = new QWidget;
   QVBoxLayout *layout = new QVBoxLayout;
   QHBoxLayout *contentLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn = new QVBoxLayout;
   CheckableSettingsGroup *historyGroup = new CheckableSettingsGroup(
         MENU_ENUM_LABEL_HISTORY_LIST_ENABLE);
   SettingsGroup *playlistGroup = new SettingsGroup("Playlist");
   SettingsGroup *scanningGroup = new SettingsGroup("Scanning");
   SettingsGroup *additionalGroup = new SettingsGroup("Additional Settings");
   static const enum msg_hash_enums playlistSkip[] = {
      MENU_ENUM_LABEL_HISTORY_LIST_ENABLE,
      MENU_ENUM_LABEL_CONTENT_HISTORY_SIZE,
      MENU_ENUM_LABEL_PLAYLIST_ENTRY_RENAME,
      MENU_ENUM_LABEL_PLAYLIST_SORT_ALPHABETICAL,
      MENU_ENUM_LABEL_PLAYLIST_USE_OLD_FORMAT,
      MENU_ENUM_LABEL_PLAYLIST_COMPRESSION,
      MENU_ENUM_LABEL_PLAYLIST_SHOW_SUBLABELS,
      MENU_ENUM_LABEL_PLAYLIST_FUZZY_ARCHIVE_MATCH,
      MENU_ENUM_LABEL_SCAN_WITHOUT_CORE_MATCH
   };

   historyGroup->add(MENU_ENUM_LABEL_CONTENT_HISTORY_SIZE);

   playlistGroup->add(MENU_ENUM_LABEL_PLAYLIST_ENTRY_RENAME);
   playlistGroup->add(MENU_ENUM_LABEL_PLAYLIST_SORT_ALPHABETICAL);
   playlistGroup->add(MENU_ENUM_LABEL_PLAYLIST_USE_OLD_FORMAT);
   playlistGroup->add(MENU_ENUM_LABEL_PLAYLIST_COMPRESSION);
   playlistGroup->add(MENU_ENUM_LABEL_PLAYLIST_SHOW_SUBLABELS);
   playlistGroup->add(MENU_ENUM_LABEL_PLAYLIST_FUZZY_ARCHIVE_MATCH);
   scanningGroup->add(MENU_ENUM_LABEL_SCAN_WITHOUT_CORE_MATCH);
   qt_settings_group_add_displaylist(additionalGroup,
         DISPLAYLIST_PLAYLIST_SETTINGS_LIST,
         playlistSkip, ARRAY_SIZE(playlistSkip), NULL, 0);

   leftColumn->addWidget(historyGroup);
   leftColumn->addWidget(playlistGroup);
   leftColumn->addWidget(scanningGroup);
   leftColumn->addWidget(additionalGroup);
   leftColumn->addStretch();
   contentLayout->addLayout(leftColumn, 1);
   contentLayout->addStretch(1);
   layout->addLayout(contentLayout);
   layout->addStretch();
   widget->setLayout(layout);
   return widget;
}

RecordingCategory::RecordingCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_RECORDING_SETTINGS);
   setCategoryIcon("menu_record");
}

QVector<OptionsPage*> RecordingCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new RecordingPage(this);

   return pages;
}

RecordingPage::RecordingPage(QObject *parent) :
   OptionsPage(parent)
{
}

QWidget *RecordingPage::widget()
{
   QWidget *widget             = new QWidget;
   QVBoxLayout *layout         = new QVBoxLayout;
   QHBoxLayout *columnsLayout  = new QHBoxLayout;
   QVBoxLayout *leftColumn     = new QVBoxLayout;
   SettingsGroup *recordingGroup = new SettingsGroup("Recording");
   SettingsGroup *streamingGroup = new SettingsGroup("Streaming");
   QHBoxLayout *streamingModeLayout = new QHBoxLayout;
   static const enum msg_hash_enums recordingSkip[] = {
      MENU_ENUM_LABEL_STREAMING_MODE,
      MENU_ENUM_LABEL_VIDEO_STREAM_QUALITY,
      MENU_ENUM_LABEL_STREAM_CONFIG,
      MENU_ENUM_LABEL_STREAMING_TITLE,
      MENU_ENUM_LABEL_STREAMING_URL,
      MENU_ENUM_LABEL_UDP_STREAM_PORT,
      MENU_ENUM_LABEL_RECORDING_OUTPUT_DIRECTORY
   };
   static const enum msg_hash_enums streamingEntries[] = {
      MENU_ENUM_LABEL_STREAM_CONFIG,
      MENU_ENUM_LABEL_STREAMING_TITLE,
      MENU_ENUM_LABEL_STREAMING_URL,
      MENU_ENUM_LABEL_UDP_STREAM_PORT
   };

   menu_rows_t *recordingList  = qt_displaylist_build(
         DISPLAYLIST_RECORDING_SETTINGS_LIST);

   qt_settings_group_add_list(recordingGroup, recordingList,
         recordingSkip, ARRAY_SIZE(recordingSkip), NULL, 0);
   qt_settings_group_add_compact_path(recordingGroup,
         MENU_ENUM_LABEL_RECORDING_OUTPUT_DIRECTORY, true);

   /* These compact radio controls are retained from the original page. */
   streamingModeLayout->addWidget(
         new UIntRadioButtons(MENU_ENUM_LABEL_STREAMING_MODE));
   streamingModeLayout->addWidget(
         new UIntRadioButtons(MENU_ENUM_LABEL_VIDEO_STREAM_QUALITY));
   streamingGroup->addRow(streamingModeLayout);
   qt_settings_group_add_list(streamingGroup, recordingList, NULL, 0,
         streamingEntries, ARRAY_SIZE(streamingEntries));
   if (recordingList)
      menu_rows_free(recordingList);

   leftColumn->addWidget(recordingGroup);
   leftColumn->addWidget(streamingGroup);
   leftColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addStretch(1);
   layout->addLayout(columnsLayout);
   layout->addStretch();
   widget->setLayout(layout);
   return widget;
}

SavingCategory::SavingCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_SAVING_SETTINGS);
   setCategoryIcon("menu_saving");
}

QVector<OptionsPage*> SavingCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new SavingPage(this);

   return pages;
}

SavingPage::SavingPage(QObject *parent) :
   OptionsPage(parent)
{
}

QWidget *SavingPage::widget()
{
   QWidget *widget             = new QWidget;
   QVBoxLayout *layout         = new QVBoxLayout;
   QHBoxLayout *columnsLayout  = new QHBoxLayout;
   QVBoxLayout *leftColumn     = new QVBoxLayout;
   QVBoxLayout *rightColumn    = new QVBoxLayout;
   SettingsGroup *savesGroup   = new SettingsGroup("Save Files");
   SettingsGroup *saveRamGroup = new SettingsGroup("SaveRAM");
   SettingsGroup *systemFilesDirGroup = new SettingsGroup("System Files");
   SettingsGroup *screenshotsDirGroup = new SettingsGroup("Screenshots");
   SettingsGroup *savestatesGroup = new SettingsGroup("Savestates");
   SettingsGroup *replayGroup  = new SettingsGroup("Replays");
   SettingsGroup *runtimeLogGroup = new SettingsGroup("Runtime Log");
   static const enum msg_hash_enums savesEntries[] = {
      MENU_ENUM_LABEL_SORT_SAVEFILES_ENABLE,
      MENU_ENUM_LABEL_SORT_SAVEFILES_BY_CONTENT_ENABLE,
      MENU_ENUM_LABEL_SAVEFILES_IN_CONTENT_DIR_ENABLE,
      MENU_ENUM_LABEL_SAVE_FILE_COMPRESSION,
      MENU_ENUM_LABEL_SAVE_COMPRESSION_CODEC
   };
   static const enum msg_hash_enums saveRamEntries[] = {
      MENU_ENUM_LABEL_BLOCK_SRAM_OVERWRITE,
      MENU_ENUM_LABEL_AUTOSAVE_INTERVAL
   };
   static const enum msg_hash_enums screenshotEntries[] = {
      MENU_ENUM_LABEL_VIDEO_GPU_SCREENSHOT,
      MENU_ENUM_LABEL_SORT_SCREENSHOTS_BY_CONTENT_ENABLE,
      MENU_ENUM_LABEL_SCREENSHOTS_IN_CONTENT_DIR_ENABLE
   };
   static const enum msg_hash_enums savestateEntries[] = {
      MENU_ENUM_LABEL_SORT_SAVESTATES_ENABLE,
      MENU_ENUM_LABEL_SORT_SAVESTATES_BY_CONTENT_ENABLE,
      MENU_ENUM_LABEL_SAVESTATES_IN_CONTENT_DIR_ENABLE,
      MENU_ENUM_LABEL_SAVESTATE_AUTO_SAVE,
      MENU_ENUM_LABEL_SAVESTATE_AUTO_LOAD,
      MENU_ENUM_LABEL_SAVESTATE_THUMBNAIL_ENABLE,
      MENU_ENUM_LABEL_SAVESTATE_FILE_COMPRESSION,
      MENU_ENUM_LABEL_SAVESTATE_AUTOMATIC_INTERVAL,
      MENU_ENUM_LABEL_SAVESTATE_AUTO_INDEX,
      MENU_ENUM_LABEL_SAVESTATE_MAX_KEEP
   };
   static const enum msg_hash_enums replayEntries[] = {
      MENU_ENUM_LABEL_REPLAY_AUTO_INDEX,
      MENU_ENUM_LABEL_REPLAY_MAX_KEEP,
      MENU_ENUM_LABEL_REPLAY_CHECKPOINT_INTERVAL,
      MENU_ENUM_LABEL_REPLAY_CHECKPOINT_DESERIALIZE
   };
   static const enum msg_hash_enums runtimeEntries[] = {
      MENU_ENUM_LABEL_CONTENT_RUNTIME_LOG,
      MENU_ENUM_LABEL_CONTENT_RUNTIME_LOG_AGGREGATE
   };

   menu_rows_t *savingList = qt_displaylist_build(
         DISPLAYLIST_SAVING_SETTINGS_LIST);

   qt_settings_group_add_list(savesGroup,
         savingList, NULL, 0,
         savesEntries, ARRAY_SIZE(savesEntries));
   qt_settings_group_add_list(saveRamGroup,
         savingList, NULL, 0,
         saveRamEntries, ARRAY_SIZE(saveRamEntries));
   systemFilesDirGroup->add(MENU_ENUM_LABEL_SYSTEMFILES_IN_CONTENT_DIR_ENABLE);
   qt_settings_group_add_list(screenshotsDirGroup,
         savingList, NULL, 0,
         screenshotEntries, ARRAY_SIZE(screenshotEntries));
   qt_settings_group_add_list(savestatesGroup,
         savingList, NULL, 0,
         savestateEntries, ARRAY_SIZE(savestateEntries));
   qt_settings_group_add_list(replayGroup,
         savingList, NULL, 0,
         replayEntries, ARRAY_SIZE(replayEntries));
   qt_settings_group_add_list(runtimeLogGroup,
         savingList, NULL, 0,
         runtimeEntries, ARRAY_SIZE(runtimeEntries));
   if (savingList)
      menu_rows_free(savingList);

   leftColumn->addWidget(savesGroup);
   leftColumn->addWidget(saveRamGroup);
   leftColumn->addWidget(systemFilesDirGroup);
   leftColumn->addWidget(screenshotsDirGroup);
   leftColumn->addWidget(replayGroup);

   rightColumn->addWidget(savestatesGroup);
   rightColumn->addWidget(runtimeLogGroup);
#ifdef HAVE_CLOUDSYNC
   {
      SettingsGroup *cloudSyncGroup = new SettingsGroup(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CLOUD_SYNC_SETTINGS));
      qt_settings_group_add_displaylist(cloudSyncGroup,
            DISPLAYLIST_CLOUD_SYNC_SETTINGS_LIST, NULL, 0, NULL, 0);
      rightColumn->addWidget(cloudSyncGroup);
   }
#endif

   leftColumn->addStretch();
   rightColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   layout->addLayout(columnsLayout);
   layout->addStretch();
   widget->setLayout(layout);
   return widget;
}

UserInterfaceCategory::UserInterfaceCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_USER_INTERFACE_SETTINGS);
   setCategoryIcon("menu_ui");
}

UserInterfaceCategory::UserInterfaceCategory(MainWindow *mainwindow, QWidget *parent) :
   OptionsCategory(parent)
   ,m_mainwindow(mainwindow)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_USER_INTERFACE_SETTINGS);
   setCategoryIcon("menu_ui");

   m_pages << new UserInterfacePage(this);
   m_pages << new ViewsPage(this);
   m_pages << new AppearancePage(this);
   m_pages << new DesktopMenuPage(m_mainwindow, this);
}

QVector<OptionsPage*> UserInterfaceCategory::pages()
{
   return m_pages;
}

UserInterfacePage::UserInterfacePage(QObject *parent) :
   OptionsPage(parent)
{
}

QWidget *UserInterfacePage::widget()
{
   QWidget *widget = new QWidget;
   QVBoxLayout *layout = new QVBoxLayout;
   QHBoxLayout *columnsLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn = new QVBoxLayout;
   QVBoxLayout *rightColumn = new QVBoxLayout;
   SettingsGroup *menuGroup = new SettingsGroup("Menu");
   SettingsGroup *inputGroup = new SettingsGroup("Input");
   SettingsGroup *miscGroup = new SettingsGroup("Miscellaneous");
   SettingsGroup *behaviorGroup = new SettingsGroup("Behavior");
   SettingsGroup *fileBrowserGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_SETTINGS));
   SettingsGroup *mediaPlayerGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MEDIA_PLAYER_SETTINGS));
   CheckableSettingsGroup *desktopGroup = new CheckableSettingsGroup(
         MENU_ENUM_LABEL_DESKTOP_MENU_ENABLE);
   static const enum msg_hash_enums uiGeneralEntries[] = {
      MENU_ENUM_LABEL_PAUSE_ON_DISCONNECT,
      MENU_ENUM_LABEL_MENU_SAVESTATE_RESUME,
      MENU_ENUM_LABEL_MENU_INSERT_DISK_RESUME,
      MENU_ENUM_LABEL_QUIT_ON_CLOSE_CONTENT,
      MENU_ENUM_LABEL_MENU_REMEMBER_SELECTION,
      MENU_ENUM_LABEL_MENU_STARTUP_PAGE,
      MENU_ENUM_LABEL_CONFIRM_QUIT,
      MENU_ENUM_LABEL_CONFIRM_CLOSE,
      MENU_ENUM_LABEL_CONFIRM_RESET,
      MENU_ENUM_LABEL_THREAD_PREFER_FAST_CORES,
      MENU_ENUM_LABEL_VIDEO_THREAD_PRIORITY,
      MENU_ENUM_LABEL_MAIN_THREAD_PRIORITY,
      MENU_ENUM_LABEL_MENU_SCREENSAVER_TIMEOUT,
      MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION,
      MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION_SPEED,
      MENU_ENUM_LABEL_APPICON_SETTINGS
   };
   rarch_setting_t *kioskMode = menu_setting_find_enum(
         MENU_ENUM_LABEL_MENU_ENABLE_KIOSK_MODE);

   menuGroup->add(MENU_ENUM_LABEL_SHOW_ADVANCED_SETTINGS);

   /* only on XMB and Ozone */
   if (kioskMode)
   {
      CheckableSettingsGroup *kioskGroup = new CheckableSettingsGroup(kioskMode, widget);
      kioskGroup->add(MENU_ENUM_LABEL_MENU_KIOSK_MODE_PASSWORD);
      menuGroup->addRow(kioskGroup);
   }

   menuGroup->add(MENU_ENUM_LABEL_NAVIGATION_WRAPAROUND);
   menuGroup->add(MENU_ENUM_LABEL_PAUSE_LIBRETRO);
   menuGroup->add(MENU_ENUM_LABEL_THREADED_DATA_RUNLOOP_ENABLE);
   menuGroup->add(MENU_ENUM_LABEL_UI_COMPANION_ENABLE);
   menuGroup->add(MENU_ENUM_LABEL_UI_COMPANION_START_ON_BOOT);
   menuGroup->add(MENU_ENUM_LABEL_UI_MENUBAR_ENABLE);
   menuGroup->add(MENU_ENUM_LABEL_MENU_SCROLL_FAST);

   inputGroup->add(MENU_ENUM_LABEL_MOUSE_ENABLE);
   inputGroup->add(MENU_ENUM_LABEL_POINTER_ENABLE);
   menuGroup->addRow(inputGroup);

   miscGroup->add(MENU_ENUM_LABEL_PAUSE_NONACTIVE);
   miscGroup->add(MENU_ENUM_LABEL_VIDEO_DISABLE_COMPOSITION);
   desktopGroup->add(MENU_ENUM_LABEL_UI_COMPANION_TOGGLE);

   qt_settings_group_add_displaylist(behaviorGroup,
         DISPLAYLIST_USER_INTERFACE_SETTINGS_LIST,
         NULL, 0, uiGeneralEntries, ARRAY_SIZE(uiGeneralEntries));
   qt_settings_group_add_displaylist(fileBrowserGroup,
         DISPLAYLIST_MENU_FILE_BROWSER_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(mediaPlayerGroup,
         DISPLAYLIST_MEDIA_PLAYER_SETTINGS_LIST, NULL, 0, NULL, 0);

   leftColumn->addWidget(menuGroup);
   leftColumn->addWidget(behaviorGroup);

   rightColumn->addWidget(fileBrowserGroup);
   rightColumn->addWidget(mediaPlayerGroup);
   rightColumn->addWidget(miscGroup);
   rightColumn->addWidget(desktopGroup);

   leftColumn->addStretch();
   rightColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   layout->addLayout(columnsLayout);
   widget->setLayout(layout);
   return widget;
}

ViewsPage::ViewsPage(QObject *parent) :
   OptionsPage(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_MENU_VIEWS_SETTINGS);
}

QWidget *ViewsPage::widget()
{
   unsigned i;
   QWidget           * widget = new QWidget();
   QHBoxLayout *mainLayout    = new QHBoxLayout;
   FormLayout *leftLayout     = new FormLayout;
   QVBoxLayout *rightLayout   = new QVBoxLayout;
   SettingsGroup *quickMenu   = new SettingsGroup("Quick Menu");
   OptionsPage *quickPage     = new SimplePage(
         DISPLAYLIST_QUICK_MENU_VIEWS_SETTINGS_LIST,
         MENU_ENUM_LABEL_VALUE_QUICK_MENU_VIEWS_SETTINGS, this);
   QWidget *quickPageWidget;
   SettingsGroup *mainMenu    = new SettingsGroup("Main Menu");
   SettingsGroup *settings    = new SettingsGroup("Settings");
   SettingsGroup *tabs        = new SettingsGroup("Tabs");
   SettingsGroup *status      = new SettingsGroup("Status");
   SettingsGroup *startScreen = new SettingsGroup("StartScreen");
   settings_t *_settings      = config_get_ptr();
   unsigned tabs_begin        = 0;
   unsigned status_begin      = 0;
   menu_rows_t *list          = (menu_rows_t*)calloc(1, sizeof(*list));

   {
      rarch_setting_t *kiosk_mode = NULL;
      menu_displaylist_build_list(list, _settings,
            DISPLAYLIST_MENU_VIEWS_SETTINGS_LIST, true);
      kiosk_mode                  = menu_setting_find_enum(
            MENU_ENUM_LABEL_MENU_ENABLE_KIOSK_MODE);

      for (i = 0; i < list->size; i++)
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
            menu_rows_get_actiondata_at_offset(list, i);

         if (cbs->enum_idx == (kiosk_mode
                  ? MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS
                  : MENU_ENUM_LABEL_CONTENT_SHOW_EXPLORE))
         {
            tabs_begin = i;
            break;
         }

         mainMenu->add(static_cast<msg_hash_enums>(cbs->enum_idx));
      }

      for (i = tabs_begin; i < list->size; i++)
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
            menu_rows_get_actiondata_at_offset(list, i);

         if (cbs->enum_idx == MENU_ENUM_LABEL_TIMEDATE_ENABLE)
         {
            status_begin = i;
            break;
         }

         tabs->add(static_cast<msg_hash_enums>(cbs->enum_idx));
      }

      for (i = status_begin; i < list->size; i++)
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
            menu_rows_get_actiondata_at_offset(list, i);

         if (cbs->enum_idx == MENU_ENUM_LABEL_MENU_SHOW_SUBLABELS)
            break;

         status->add(static_cast<msg_hash_enums>(cbs->enum_idx));
      }

      menu_rows_free(list);
   }

   {
      unsigned i;
      menu_rows_t *list = (menu_rows_t*)calloc(1, sizeof(*list));
      menu_displaylist_build_list(list, _settings,
            DISPLAYLIST_SETTINGS_VIEWS_SETTINGS_LIST, true);

      for (i = 0; i < list->size; i++)
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
            menu_rows_get_actiondata_at_offset(list, i);

         settings->add(static_cast<msg_hash_enums>(cbs->enum_idx));
      }

      menu_rows_free(list);
   }

   startScreen->add(MENU_ENUM_LABEL_RGUI_SHOW_START_SCREEN);

   quickMenu->layout()->setContentsMargins(0, 0, 0, 0);
   quickPageWidget = quickPage->widget();
   quickPageWidget->setObjectName("quickMenuPage");
   quickMenu->addRow(quickPageWidget);

   leftLayout->addRow(mainMenu);
   leftLayout->addRow(settings);
   leftLayout->addRow(startScreen);
   leftLayout->add(menu_setting_find_enum(MENU_ENUM_LABEL_MENU_SHOW_SUBLABELS));

   rightLayout->addWidget(tabs);
   rightLayout->addWidget(quickMenu);
   rightLayout->addWidget(status);
   rightLayout->addStretch();

   mainLayout->addLayout(leftLayout, 1);
   mainLayout->addLayout(rightLayout, 1);

   widget->setLayout(mainLayout);

   return widget;
}

AppearancePage::AppearancePage(QObject *parent) :
   OptionsPage(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_MENU_SETTINGS);
}

static bool qt_setting_list_contains(enum msg_hash_enums setting,
      const enum msg_hash_enums *entries, size_t count);

QWidget *AppearancePage::widget()
{
   unsigned i;
   QWidget *widget = new QWidget;
   QVBoxLayout *layout = new QVBoxLayout;
   QHBoxLayout *columnsLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn = new QVBoxLayout;
   QVBoxLayout *rightColumn = new QVBoxLayout;
   SettingsGroup *appearanceGroup = new SettingsGroup("Appearance");
   SettingsGroup *tickerGroup = new SettingsGroup("Ticker");
   SettingsGroup *thumbnailGroup = new SettingsGroup("Thumbnails");
   menu_rows_t *list = (menu_rows_t*)calloc(1, sizeof(*list));
   settings_t *settings = config_get_ptr();
   static const enum msg_hash_enums tickerEntries[] = {
      MENU_ENUM_LABEL_MENU_TICKER_TYPE,
      MENU_ENUM_LABEL_MENU_TICKER_SPEED,
      MENU_ENUM_LABEL_MENU_TICKER_SMOOTH
   };
   static const enum msg_hash_enums thumbnailEntries[] = {
      MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_PORTRAIT,
      MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_LANDSCAPE,
      MENU_ENUM_LABEL_MATERIALUI_DUAL_THUMBNAIL_LIST_VIEW_ENABLE,
      MENU_ENUM_LABEL_MATERIALUI_THUMBNAIL_BACKGROUND_ENABLE,
      MENU_ENUM_LABEL_MENU_RGUI_INLINE_THUMBNAILS,
      MENU_ENUM_LABEL_THUMBNAILS,
      MENU_ENUM_LABEL_LEFT_THUMBNAILS,
      MENU_ENUM_LABEL_ICON_THUMBNAILS,
      MENU_ENUM_LABEL_XMB_VERTICAL_THUMBNAILS,
      MENU_ENUM_LABEL_MENU_XMB_THUMBNAIL_SCALE_FACTOR,
      MENU_ENUM_LABEL_OZONE_THUMBNAIL_SCALE_FACTOR,
      MENU_ENUM_LABEL_MENU_THUMBNAIL_UPSCALE_THRESHOLD,
      MENU_ENUM_LABEL_MENU_RGUI_SWAP_THUMBNAILS,
      MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DOWNSCALER,
      MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DITHER,
      MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DELAY,
      MENU_ENUM_LABEL_MENU_THUMBNAIL_BACKGROUND_ENABLE,
      MENU_ENUM_LABEL_MENU_THUMBNAIL_PREVIEW_AUDIO,
      MENU_ENUM_LABEL_MENU_THUMBNAIL_PREVIEW_THREADS
   };

   menu_displaylist_build_list(list, settings,
         DISPLAYLIST_MENU_SETTINGS_LIST, true);

   for (i = 0; i < list->size; i++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
         menu_rows_get_actiondata_at_offset(list, i);
      enum msg_hash_enums entry = static_cast<msg_hash_enums>(cbs->enum_idx);

      if (qt_setting_list_contains(entry, tickerEntries,
               ARRAY_SIZE(tickerEntries)))
         tickerGroup->add(entry);
      else if (qt_setting_list_contains(entry, thumbnailEntries,
               ARRAY_SIZE(thumbnailEntries)))
         thumbnailGroup->add(entry);
      else
      {
         switch (entry)
         {
            case MENU_ENUM_LABEL_MENU_FONT_COLOR_RED:
               appearanceGroup->addUIntColorButton("Menu Font Color: ",
                     MENU_ENUM_LABEL_MENU_FONT_COLOR_RED,
                     MENU_ENUM_LABEL_MENU_FONT_COLOR_GREEN,
                     MENU_ENUM_LABEL_MENU_FONT_COLOR_BLUE);
               break;
            case MENU_ENUM_LABEL_MENU_FONT_COLOR_GREEN:
            case MENU_ENUM_LABEL_MENU_FONT_COLOR_BLUE:
               break;
            default:
               appearanceGroup->add(entry);
               break;
         }
      }
   }

   menu_rows_free(list);

   leftColumn->addWidget(appearanceGroup);
   leftColumn->addWidget(tickerGroup);
   rightColumn->addWidget(thumbnailGroup);
   leftColumn->addStretch();
   rightColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   layout->addLayout(columnsLayout);
   widget->setLayout(layout);
   return widget;
}

DesktopMenuPage::DesktopMenuPage(MainWindow *mainwindow, QObject *parent) :
   OptionsPage(parent)
   ,m_widget(new ViewOptionsWidget(mainwindow))
{
   setDisplayName("Desktop Menu");
}

void DesktopMenuPage::apply()
{
   m_widget->saveViewOptions();
}

void DesktopMenuPage::load()
{
   m_widget->loadViewOptions();
}

QWidget *DesktopMenuPage::widget()
{
   QWidget *page       = new QWidget;
   QGridLayout *layout = new QGridLayout;
   /* m_widget in the top-left cell; the stretch factors keep it at half
    * width and top-aligned, without nested column layouts. */
   layout->addWidget(m_widget, 0, 0);
   layout->setColumnStretch(0, 1);
   layout->setColumnStretch(1, 1);
   layout->setRowStretch(1, 1);
   page->setLayout(layout);
   return page;
}

UserCategory::UserCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_USER_SETTINGS);
   setCategoryIcon("menu_user");
}

QVector<OptionsPage*> UserCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new UserPage(this);

   return pages;
}

UserPage::UserPage(QObject *parent) :
   OptionsPage(parent)
{
}

QWidget *UserPage::widget()
{
   QWidget *widget    = new QWidget;
   FormLayout *layout = new FormLayout;

   layout->add(menu_setting_find_enum(MENU_ENUM_LABEL_NETPLAY_NICKNAME));
   layout->add(menu_setting_find_enum(MENU_ENUM_LABEL_USER_LANGUAGE));
   layout->add(menu_setting_find_enum(MENU_ENUM_LABEL_KEYCHAIN_PASSPHRASE));
   {
      SettingsGroup *privacyGroup = new SettingsGroup(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRIVACY_SETTINGS));
      qt_settings_group_add_displaylist(privacyGroup,
            DISPLAYLIST_PRIVACY_SETTINGS_LIST, NULL, 0, NULL, 0);
      layout->addRow(privacyGroup);
   }
   {
      SettingsGroup *accountsGroup = new SettingsGroup(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ACCOUNTS_LIST));
      AccountsPage *accountsPage = new AccountsPage(this);
      accountsGroup->addRow(accountsPage->widget());
      layout->addRow(accountsGroup);
   }

   widget->setLayout(layout);

   return widget;
}

AccountsPage::AccountsPage(QObject *parent) :
   OptionsPage(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_ACCOUNTS_LIST);
}

QWidget *AccountsPage::widget()
{
   QWidget *widget              = new QWidget;
   QVBoxLayout *layout          = new QVBoxLayout;
   SettingsGroup *youtubeGroup  = new SettingsGroup(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ACCOUNTS_YOUTUBE));
   SettingsGroup *twitchGroup   = new SettingsGroup(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ACCOUNTS_TWITCH));
   SettingsGroup *facebookGroup = new SettingsGroup(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ACCOUNTS_FACEBOOK));
   SettingsGroup *kickGroup     = new SettingsGroup(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ACCOUNTS_KICK));
#ifdef HAVE_CHEEVOS
   SettingsGroup *cheevosGroup  = new SettingsGroup(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ACCOUNTS_RETRO_ACHIEVEMENTS));

   cheevosGroup->add(MENU_ENUM_LABEL_CHEEVOS_USERNAME);
   cheevosGroup->add(MENU_ENUM_LABEL_CHEEVOS_PASSWORD);

   layout->addWidget(cheevosGroup);
#endif

   youtubeGroup->add(MENU_ENUM_LABEL_YOUTUBE_STREAM_KEY);

   layout->addWidget(youtubeGroup);

   twitchGroup->add(MENU_ENUM_LABEL_TWITCH_STREAM_KEY);

   layout->addWidget(twitchGroup);

   facebookGroup->add(MENU_ENUM_LABEL_FACEBOOK_STREAM_KEY);

   layout->addWidget(facebookGroup);

   kickGroup->add(MENU_ENUM_LABEL_KICK_STREAM_KEY);

   layout->addWidget(kickGroup);

   layout->addStretch();

   widget->setAttribute(Qt::WA_TranslucentBackground);
   widget->setAutoFillBackground(false);
   widget->setLayout(layout);

   return widget;
}

/* Populate a Qt SettingsGroup from an existing RetroArch menu display list.
 * This keeps the menu's conditional/platform-specific settings as the source
 * of truth while allowing the desktop UI to arrange them into groups. */
static bool qt_setting_list_contains(enum msg_hash_enums setting,
      const enum msg_hash_enums *entries, size_t count)
{
   size_t i;

   for (i = 0; i < count; i++)
      if (entries[i] == setting)
         return true;

   return false;
}

/* Build a menu display list once; a page that splits one list into
 * several groups walks the same build for each group instead of
 * rebuilding (and re-copying every label of) the whole list per group. */
static menu_rows_t *qt_displaylist_build(
      enum menu_displaylist_ctl_state state)
{
   menu_rows_t *list = (menu_rows_t*)calloc(1, sizeof(*list));
   if (list)
      menu_displaylist_build_list(list, config_get_ptr(), state, true);
   return list;
}

static bool qt_list_has_entry(const menu_rows_t *list,
      enum msg_hash_enums entry)
{
   size_t i;

   if (!list)
      return false;

   for (i = 0; i < list->size; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
         list->list[i].actiondata;
      if (cbs && cbs->enum_idx == entry)
         return true;
   }

   return false;
}

static void qt_settings_group_add_list(SettingsGroup *group,
      const menu_rows_t *list,
      const enum msg_hash_enums *skip_entries, size_t skip_count,
      const enum msg_hash_enums *only_entries, size_t only_count)
{
   size_t i;

   if (!list)
      return;

   for (i = 0; i < list->size; i++)
   {
      rarch_setting_t *setting;
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
         list->list[i].actiondata;

      if (!cbs)
         continue;

      if (only_count && !qt_setting_list_contains(static_cast<msg_hash_enums>(cbs->enum_idx),
               only_entries, only_count))
         continue;

      if (qt_setting_list_contains(static_cast<msg_hash_enums>(cbs->enum_idx),
               skip_entries, skip_count))
         continue;

      if ((setting = menu_setting_find_enum(static_cast<msg_hash_enums>(cbs->enum_idx))))
         group->add(setting);
   }
}

/* Its parent has the frame */
class RowsGroup : public SettingsGroup
{
public:
   RowsGroup(QWidget *parent) : SettingsGroup(parent)
   {
      setFlat(true);
      setContentsMargins(0, 0, 0, 0);
      layout()->setContentsMargins(0, 0, 0, 0);
   }
protected:
   void paintEvent(QPaintEvent *event) { (void)event; }
};

QList<LiveRows*> LiveRows::s_live;

LiveRows::LiveRows(enum menu_displaylist_ctl_state list,
      const enum msg_hash_enums *skip, size_t skip_count,
      const enum msg_hash_enums *only, size_t only_count,
      QWidget *parent) :
   QWidget(parent)
   ,m_list(list)
   ,m_generation(0)
   ,m_stamp(0)
   ,m_rows(NULL)
{
   size_t i;
   QVBoxLayout *layout = new QVBoxLayout(this);
   layout->setContentsMargins(0, 0, 0, 0);
   for (i = 0; i < skip_count; i++)
      m_skip.append(skip[i]);
   for (i = 0; i < only_count; i++)
      m_only.append(only[i]);
   load();
   s_live.append(this);
}

LiveRows::~LiveRows() { s_live.removeAll(this); }

bool LiveRows::empty(void) const { return !m_rows->layout()->count(); }

void LiveRows::load(void)
{
   uint32_t stamp;
   menu_rows_t *list;
   uint32_t generation = companion_lists_generation();

   if (m_rows && generation == m_generation)
      return;
   if (m_rows)
   {
      /* Not under an open list or menu, or a value being entered */
      QWidget *focus = QApplication::focusWidget();
      if (     QApplication::activePopupWidget()
            || (focus && m_rows->isAncestorOf(focus)
               && (  qobject_cast<QAbstractSpinBox*>(focus)
                  || qobject_cast<QLineEdit*>(focus))))
         return;
   }
   if (!(list = qt_displaylist_build(m_list)) && m_rows)
      return;
   m_generation = generation;
   stamp        = list ? companion_list_stamp(list) : 0;
   if (!m_rows || stamp != m_stamp)
   {
      delete m_rows;
      m_stamp = stamp;
      m_rows  = new RowsGroup(this);
      qt_settings_group_add_list(m_rows, list,
            m_skip.constData(), (size_t)m_skip.size(),
            m_only.constData(), (size_t)m_only.size());
      layout()->addWidget(m_rows);
   }
   if (list)
      menu_rows_free(list);
}

void LiveRows::iterate(void)
{
   int i;
   for (i = 0; i < s_live.size(); i++)
   {
      LiveRows *rows = s_live.at(i);
      QWidget *group = rows->parentWidget();
      bool shown;
      if (     !group || !group->parentWidget()
            || !group->parentWidget()->isVisible())
         continue;
      rows->load();
      /* A group is only there with something in it */
      shown = !rows->empty() || group->layout()->count() > 1;
      if (group->isHidden() == shown)
         group->setVisible(shown);
   }
}

static void qt_settings_group_add_displaylist(SettingsGroup *group,
      enum menu_displaylist_ctl_state state,
      const enum msg_hash_enums *skip_entries, size_t skip_count,
      const enum msg_hash_enums *only_entries, size_t only_count)
{
   LiveRows *rows = new LiveRows(state, skip_entries, skip_count,
         only_entries, only_count);
   group->addRow(rows);
   if (rows->empty())
      group->hide();
}

DisplayPageGroup *DisplayPageGroup::s_groups[COMPANION_DISPLAYS_PAGES];
GameLayoutsButton *GameLayoutsButton::s_button = NULL;

DisplayPageGroup::DisplayPageGroup(const QString &title,
      enum companion_displays_page page, QWidget *parent) :
   SettingsGroup(title, parent)
   ,m_page(page)
   ,m_display(new QComboBox(this))
   ,m_rows(new SettingsGroup(this))
   ,m_clear(NULL)
{
   size_t i, count;
   const enum msg_hash_enums *rows = companion_displays_rows(page, &count);

   memset(&m_displays, 0, sizeof(m_displays));
   addRow(QString("Display:"), m_display);
   m_rows->setFlat(true);
   for (i = 0; i < count; i++)
      m_rows->add(rows[i]);
   if (page == COMPANION_DISPLAYS_LAYOUT)
   {
      rarch_setting_t *clear = companion_msetting_find(
            MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_CLEAR);
      if (clear)
      {
         m_clear = new QPushButton(
               QString::fromUtf8(clear->short_description), this);
         connect(m_clear, SIGNAL(clicked()), this, SLOT(onClear()));
         m_rows->addRow(m_clear);
      }
   }
   addRow(m_rows);
   /* A number is taken once it is finished: some of its first digits
    * would be Default */
   {
      QList<QSpinBox*> numbers = m_rows->findChildren<QSpinBox*>();
      int n;
      for (n = 0; n < numbers.size(); n++)
      {
         numbers.at(n)->setKeyboardTracking(false);
         /* 0, HDR's only */
         numbers.at(n)->setSpecialValueText(QString::fromUtf8(
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_VIDEO_HDR_DISPLAY_DEFAULT)));
      }
   }
   connect(m_display, SIGNAL(activated(int)),
         this, SLOT(onDisplayPicked(int)));
   companion_displays_refresh(&m_displays, m_page);
   load();
   s_groups[page] = this;
}

DisplayPageGroup::~DisplayPageGroup()
{
   if (s_groups[m_page] == this)
      s_groups[m_page] = NULL;
}

void DisplayPageGroup::load(void)
{
   unsigned i;
   m_display->clear();
   for (i = 0; i < m_displays.count; i++)
      m_display->addItem(QString::fromUtf8(m_displays.name[i]));
   m_display->setCurrentIndex(m_displays.selected);
   m_rows->setEnabled(m_displays.selected >= 0);
   if (m_clear)
      m_clear->setEnabled(m_displays.own);
   /* Shown before it has a parent, it would be a window */
   if (!m_displays.count || parentWidget())
      setVisible(m_displays.count > 0);
   /* The widgets take their values as they paint */
   update();
}

void DisplayPageGroup::onDisplayPicked(int index)
{
   if (index >= 0)
      companion_displays_select(&m_displays, m_page, (unsigned)index);
   load();
}

void DisplayPageGroup::onClear(void)
{
   rarch_setting_t *clear = companion_msetting_find(
         MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_CLEAR);
   if (clear && clear->actions && clear->actions->ok)
      clear->actions->ok(clear, 0, false);
}

void DisplayPageGroup::iterate(void)
{
   unsigned i;
   for (i = 0; i < COMPANION_DISPLAYS_PAGES; i++)
   {
      DisplayPageGroup *group = s_groups[i];
      if (     group && group->parentWidget()
            && group->parentWidget()->isVisible()
            && companion_displays_refresh(&group->m_displays, group->m_page))
         group->load();
   }
   if (     GameLayoutsButton::s_button
         && GameLayoutsButton::s_button->parentWidget()
         && GameLayoutsButton::s_button->parentWidget()->isVisible())
      GameLayoutsButton::s_button->load();
}

GameLayoutsButton::GameLayoutsButton(QWidget *parent) :
   QPushButton(parent)
   ,m_label(MSG_UNKNOWN)
{
   setVisible(false);
   connect(this, SIGNAL(clicked()), this, SLOT(onClicked()));
   s_button = this;
}

GameLayoutsButton::~GameLayoutsButton()
{
   if (s_button == this)
      s_button = NULL;
}

void GameLayoutsButton::load(void)
{
   enum msg_hash_enums label = companion_game_layouts_label();
   if (label == m_label)
      return;
   m_label = label;
   if (label != MSG_UNKNOWN)
      setText(QString::fromUtf8(msg_hash_to_str(label)));
   setVisible(label != MSG_UNKNOWN);
}

void GameLayoutsButton::onClicked(void)
{
   companion_game_layouts_run();
   load();
}

VideoCategory::VideoCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_VIDEO_SETTINGS);
   setCategoryIcon("menu_video");
}

QVector<OptionsPage*> VideoCategory::pages()
{
   QVector<OptionsPage*> pages;

   pages << new VideoPage(this);

   return pages;
}

VideoPage::VideoPage(QObject *parent) :
   OptionsPage(parent)
   ,m_resolutionCombo(new QComboBox())
   ,m_crtSuperResolutionCombo(NULL)
{
}

QWidget *VideoPage::widget()
{
   QWidget *widget = new QWidget;
   QVBoxLayout *layout = new QVBoxLayout;
   QHBoxLayout *columnsLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn = new QVBoxLayout;
   QVBoxLayout *rightColumn = new QVBoxLayout;

   SettingsGroup *outputGroup = new SettingsGroup("Output");
   SettingsGroup *threadingGroup = new SettingsGroup("Threading");
   SettingsGroup *aspectGroup = new SettingsGroup("Scaling");
   SettingsGroup *fullscreenGroup = new SettingsGroup("Fullscreen Mode");
   SettingsGroup *windowedGroup = new SettingsGroup("Windowed Mode");
   SettingsGroup *syncGroup = new SettingsGroup("Synchronization");
   SettingsGroup *miscGroup = new SettingsGroup("Miscellaneous");
   SettingsGroup *stereo3dGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_STEREO_SETTINGS));
   SettingsGroup *hdrGroup = new SettingsGroup("HDR");
   SettingsGroup *gameScreensGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_GAME_SCREENS_SETTINGS));
   SettingsGroup *layoutNextGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_LAYOUT_NEXT_SETTINGS));
#ifdef HAVE_OPENXR
   SettingsGroup *headsetGroup = new SettingsGroup(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HEADSET_SETTINGS));
#endif
   CheckableSettingsGroup *vSyncGroup =
      new CheckableSettingsGroup(MENU_ENUM_LABEL_VIDEO_VSYNC);
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   CheckableSettingsGroup *windowCustomSizeGroup =
      new CheckableSettingsGroup(MENU_ENUM_LABEL_VIDEO_WINDOW_SAVE_POSITION);
#else
   CheckableSettingsGroup *windowCustomSizeGroup =
      new CheckableSettingsGroup(MENU_ENUM_LABEL_VIDEO_WINDOW_CUSTOM_SIZE_ENABLE);
#endif
   CheckableSettingsGroup *windowFitDisplayGroup =
      new CheckableSettingsGroup(MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_DISPLAY);
   FormLayout *windowFitDisplayForm = new FormLayout;
   QHBoxLayout *fullscreenSizeLayout = new QHBoxLayout;
   FormLayout *leftFullscreenSizeForm = new FormLayout;
   FormLayout *rightFullscreenSizeForm = new FormLayout;
   QHBoxLayout *windowedSizeLayout = new QHBoxLayout;
   FormLayout *leftWindowedSizeForm = new FormLayout;
   FormLayout *rightWindowedSizeForm = new FormLayout;
   QHBoxLayout *windowedCustomSizeLayout = new QHBoxLayout;
   FormLayout *leftWindowedCustomSizeForm = new FormLayout;
   FormLayout *rightWindowedCustomSizeForm = new FormLayout;
   unsigned i, size = 0;
   bool hasCrtSwitchres;
   /* One build of the top-level video list serves the CRT probe and the
    * Miscellaneous / Video Filter split (it was built three times). */
   menu_rows_t *videoList = qt_displaylist_build(
         DISPLAYLIST_VIDEO_SETTINGS_LIST);
   struct video_display_config *resolutionList =
      (struct video_display_config*)video_display_server_get_resolution_list(&size);

   static const enum msg_hash_enums outputSkip[] = {
      MENU_ENUM_LABEL_SCREEN_RESOLUTION,
      MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_AUTO,
      MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_POLLED
   };
   static const enum msg_hash_enums scalingSkip[] = {
      MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX,
      MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO,
      MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_X,
      MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_Y,
      MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH,
      MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT
   };
   static const enum msg_hash_enums fullscreenSkip[] = {
      MENU_ENUM_LABEL_VIDEO_FULLSCREEN_X,
      MENU_ENUM_LABEL_VIDEO_FULLSCREEN_Y
   };
   static const enum msg_hash_enums windowedSkip[] = {
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
      MENU_ENUM_LABEL_VIDEO_WINDOW_SAVE_POSITION,
#else
      MENU_ENUM_LABEL_VIDEO_WINDOW_CUSTOM_SIZE_ENABLE,
#endif
      MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_DISPLAY,
      MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_ASPECT_RATIO_INDEX,
      MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_MARGIN,
      MENU_ENUM_LABEL_VIDEO_SCALE,
      MENU_ENUM_LABEL_VIDEO_WINDOW_WIDTH,
      MENU_ENUM_LABEL_VIDEO_WINDOW_HEIGHT,
      MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_WIDTH_MAX,
      MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_HEIGHT_MAX,
      MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY
   };
   static const enum msg_hash_enums syncSkip[] = {
      MENU_ENUM_LABEL_VIDEO_VSYNC,
      MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL,
      MENU_ENUM_LABEL_VIDEO_SHADER_SUBFRAMES,
      MENU_ENUM_LABEL_VIDEO_SCAN_SUBFRAMES,
      MENU_ENUM_LABEL_VIDEO_BLACK_FRAME_INSERTION,
      MENU_ENUM_LABEL_VIDEO_BFI_DARK_FRAMES,
      MENU_ENUM_LABEL_VIDEO_ADAPTIVE_VSYNC,
      MENU_ENUM_LABEL_VIDEO_HARD_SYNC,
      MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES,
      MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO,
      MENU_ENUM_LABEL_VIDEO_FRAME_DELAY
   };
   static const enum msg_hash_enums crtSwitchresSkip[] = {
      MENU_ENUM_LABEL_CRT_SWITCH_RESOLUTION_SUPER
   };
   static const enum msg_hash_enums filterEntries[] = {
      MENU_ENUM_LABEL_VIDEO_FILTER_ENABLE,
      MENU_ENUM_LABEL_VIDEO_FILTER_THREADS,
      MENU_ENUM_LABEL_VIDEO_FILTER,
#if defined(DINGUX)
      MENU_ENUM_LABEL_VIDEO_DINGUX_IPU_FILTER_TYPE,
#if defined(RS90) || defined(MIYOO)
      MENU_ENUM_LABEL_VIDEO_DINGUX_RS90_SOFTFILTER_TYPE,
#endif
#endif
   };

   hasCrtSwitchres = qt_list_has_entry(videoList,
         MENU_ENUM_LABEL_CRT_SWITCHRES_SETTINGS);
#ifdef HAVE_TEMPORAL_UPSCALER
   SettingsGroup *dlssNrGroup = new SettingsGroup("DLSS Noise Reduction", widget);
   /* Do not gate this group on the runtime-dependent display list. The
    * menu list is rebuilt only after a full restart when the DLSS runtime
    * becomes available, while Qt can expose the settings immediately. */
   dlssNrGroup->add(MENU_ENUM_LABEL_VIDEO_DLSS_NR_ENABLE);
   dlssNrGroup->add(MENU_ENUM_LABEL_VIDEO_DLSS_NR_PRESET);
   dlssNrGroup->add(MENU_ENUM_LABEL_VIDEO_DLSS_NR_STYLE);
   dlssNrGroup->add(MENU_ENUM_LABEL_VIDEO_DLSS_NR_INTENSITY);
   dlssNrGroup->add(MENU_ENUM_LABEL_VIDEO_DLSS_NR_LOCAL_STRUCTURE);
   dlssNrGroup->add(MENU_ENUM_LABEL_VIDEO_DLSS_NR_LOCAL_TONE);
   {
      rarch_setting_t *skinStructure = menu_setting_find_enum(
            MENU_ENUM_LABEL_VIDEO_DLSS_NR_SKIN_STRUCTURE);
      if (skinStructure)
         dlssNrGroup->addRow(form_label(skinStructure),
               new IntSpinBox(skinStructure));
   }
   dlssNrGroup->add(MENU_ENUM_LABEL_VIDEO_DLSS_NR_AUTO_MASK);
#endif

   qt_settings_group_add_displaylist(outputGroup,
         DISPLAYLIST_VIDEO_OUTPUT_SETTINGS_LIST,
         outputSkip, ARRAY_SIZE(outputSkip), NULL, 0);

   if (resolutionList)
   {
      for (i = 0; i < size; i++)
      {
         /* Format straight into the QString the combo keeps, instead of
          * a stack buffer that addItem() then copies and converts. */
         m_resolutionCombo->addItem(QString("%1x%2 (%3 Hz)")
               .arg((int)VIDEO_SCALE_W(resolutionList[i].dims))
               .arg((int)VIDEO_SCALE_H(resolutionList[i].dims))
               .arg((int)resolutionList[i].refreshrate));
         if (resolutionList[i].current)
            m_resolutionCombo->setCurrentIndex((int)i);
      }
      free(resolutionList);
   }

   if (m_resolutionCombo->count() > 0)
      outputGroup->addRow(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SCREEN_RESOLUTION),
            m_resolutionCombo);
   {
      rarch_setting_t *refreshAction = menu_setting_find_enum(
            MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_POLLED);
      if (refreshAction)
      {
         char refreshText[64] = {0};
         QPushButton *refreshButton = new QPushButton;
         if (refreshAction->actions && refreshAction->actions->repr)
            refreshAction->actions->repr(refreshAction, refreshText,
                  sizeof(refreshText));
         refreshButton->setText(QString::fromUtf8(refreshText));
         QObject::connect(refreshButton, &QPushButton::clicked,
               [refreshAction, refreshButton]()
               {
                  if (refreshAction->actions && refreshAction->actions->ok)
                     refreshAction->actions->ok(refreshAction, 0, false);
                  char value[64] = {0};
                  if (refreshAction->actions && refreshAction->actions->repr)
                     refreshAction->actions->repr(refreshAction, value,
                           sizeof(value));
                  refreshButton->setText(QString::fromUtf8(value));
               });
         outputGroup->addRow(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_VIDEO_REFRESH_RATE_POLLED),
               refreshButton);
      }
   }

   qt_settings_group_add_displaylist(threadingGroup,
         DISPLAYLIST_VIDEO_THREADING_SETTINGS_LIST, NULL, 0, NULL, 0);

   qt_settings_group_add_displaylist(aspectGroup,
         DISPLAYLIST_VIDEO_SCALING_SETTINGS_LIST,
         scalingSkip, ARRAY_SIZE(scalingSkip), NULL, 0);
   aspectGroup->addRow(new AspectRatioGroup("Aspect Ratio"));

   qt_settings_group_add_displaylist(fullscreenGroup,
         DISPLAYLIST_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST,
         fullscreenSkip, ARRAY_SIZE(fullscreenSkip), NULL, 0);
   leftFullscreenSizeForm->addRow("Width:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_FULLSCREEN_X));
   rightFullscreenSizeForm->addRow("Height:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_FULLSCREEN_Y));
   fullscreenSizeLayout->addLayout(leftFullscreenSizeForm);
   fullscreenSizeLayout->addLayout(rightFullscreenSizeForm);
   fullscreenGroup->addRow(fullscreenSizeLayout);

   qt_settings_group_add_displaylist(windowedGroup,
         DISPLAYLIST_VIDEO_WINDOWED_MODE_SETTINGS_LIST,
         windowedSkip, ARRAY_SIZE(windowedSkip), NULL, 0);
   leftWindowedSizeForm->addRow("Scale:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_SCALE));
   leftWindowedSizeForm->addRow("Max Width:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_WIDTH_MAX));
   rightWindowedSizeForm->addRow("Opacity:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY));
   rightWindowedSizeForm->addRow("Max Height:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_HEIGHT_MAX));
   windowedSizeLayout->addLayout(leftWindowedSizeForm);
   windowedSizeLayout->addLayout(rightWindowedSizeForm);
   windowedGroup->addRow(windowedSizeLayout);
   leftWindowedCustomSizeForm->addRow("Width:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_WINDOW_WIDTH));
   rightWindowedCustomSizeForm->addRow("Height:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_WINDOW_HEIGHT));
   windowedCustomSizeLayout->addLayout(leftWindowedCustomSizeForm);
   windowedCustomSizeLayout->addLayout(rightWindowedCustomSizeForm);
   windowCustomSizeGroup->addRow(windowedCustomSizeLayout);
   windowedGroup->addRow(windowCustomSizeGroup);
   windowFitDisplayGroup->add(MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_ASPECT_RATIO_INDEX);
   windowFitDisplayForm->addRow("Margin:",
         new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_MARGIN));
   windowFitDisplayGroup->addRow(windowFitDisplayForm);
   windowedGroup->addRow(windowFitDisplayGroup);

   /* Keep the dependent VSync and hard-sync controls grouped with their
    * master switches. The remaining synchronization settings come from the
    * live menu display list. */
   vSyncGroup->add(MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL);
   vSyncGroup->add(MENU_ENUM_LABEL_VIDEO_SHADER_SUBFRAMES);
   vSyncGroup->add(MENU_ENUM_LABEL_VIDEO_SCAN_SUBFRAMES);
   vSyncGroup->add(MENU_ENUM_LABEL_VIDEO_BLACK_FRAME_INSERTION);
   vSyncGroup->add(MENU_ENUM_LABEL_VIDEO_BFI_DARK_FRAMES);
   vSyncGroup->add(MENU_ENUM_LABEL_VIDEO_ADAPTIVE_VSYNC);
   vSyncGroup->add(MENU_ENUM_LABEL_VIDEO_FRAME_DELAY);
   vSyncGroup->add(MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO);
   syncGroup->addRow(vSyncGroup);
   {
      rarch_setting_t *hardSyncSetting =
         menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_HARD_SYNC);
      if (hardSyncSetting)
      {
         CheckableSettingsGroup *hardSyncGroup =
            new CheckableSettingsGroup(hardSyncSetting);
         hardSyncGroup->add(MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES);
         syncGroup->addRow(hardSyncGroup);
      }
   }
   qt_settings_group_add_displaylist(syncGroup,
         DISPLAYLIST_VIDEO_SYNCHRONIZATION_SETTINGS_LIST,
         syncSkip, ARRAY_SIZE(syncSkip), NULL, 0);

   qt_settings_group_add_displaylist(stereo3dGroup,
         DISPLAYLIST_VIDEO_STEREO_SETTINGS_LIST, NULL, 0, NULL, 0);
   qt_settings_group_add_displaylist(layoutNextGroup,
         DISPLAYLIST_VIDEO_LAYOUT_NEXT_SETTINGS_LIST, NULL, 0, NULL, 0);
#ifdef HAVE_OPENXR
   qt_settings_group_add_displaylist(headsetGroup,
         DISPLAYLIST_VIDEO_HEADSET_SETTINGS_LIST, NULL, 0, NULL, 0);
#endif
   qt_settings_group_add_list(miscGroup, videoList,
         filterEntries, ARRAY_SIZE(filterEntries), NULL, 0);

   leftColumn->addWidget(outputGroup);
   leftColumn->addWidget(threadingGroup);
   leftColumn->addWidget(windowedGroup);
   leftColumn->addWidget(fullscreenGroup);
   leftColumn->addWidget(syncGroup);

   rightColumn->addWidget(aspectGroup);
#ifdef HAVE_TEMPORAL_UPSCALER
   if (dlssNrGroup->layout()->count() > 0)
      rightColumn->addWidget(dlssNrGroup);
   else
   {
      dlssNrGroup->hide();
      dlssNrGroup->deleteLater();
   }
#endif
   qt_settings_group_add_displaylist(hdrGroup,
         DISPLAYLIST_VIDEO_HDR_SETTINGS_LIST, NULL, 0, NULL, 0);
   rightColumn->addWidget(hdrGroup);
   rightColumn->addWidget(new DisplayPageGroup("HDR by Display",
            COMPANION_DISPLAYS_HDR));
   if (hasCrtSwitchres)
   {
      SettingsGroup *crtSwitchresGroup = new SettingsGroup(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CRT_SWITCHRES_SETTINGS));
      m_crtSuperResolutionCombo = new QComboBox;
      qt_settings_group_add_displaylist(crtSwitchresGroup,
            DISPLAYLIST_CRT_SWITCHRES_SETTINGS_LIST,
            crtSwitchresSkip, ARRAY_SIZE(crtSwitchresSkip), NULL, 0);
      m_crtSuperResolutionCombo->addItem(msg_hash_to_str(MSG_NATIVE), 0);
      m_crtSuperResolutionCombo->addItem("1920", 1920);
      m_crtSuperResolutionCombo->addItem("2560", 2560);
      m_crtSuperResolutionCombo->addItem("3840", 3840);
      {
         rarch_setting_t *superResolution = menu_setting_find_enum(
               MENU_ENUM_LABEL_CRT_SWITCH_RESOLUTION_SUPER);
         if (superResolution)
            new SettingResetMenu(m_crtSuperResolutionCombo, superResolution);
      }
      crtSwitchresGroup->addRow(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CRT_SWITCH_RESOLUTION_SUPER),
            m_crtSuperResolutionCombo);
#if (QT_VERSION > QT_VERSION_CHECK(6, 0, 0))
      connect(m_crtSuperResolutionCombo, &QComboBox::currentIndexChanged,
            this, &VideoPage::onCrtSuperResolutionComboIndexChanged);
#else
      connect(m_crtSuperResolutionCombo, SIGNAL(currentIndexChanged(int)),
            this, SLOT(onCrtSuperResolutionComboIndexChanged(int)));
#endif
      rightColumn->addWidget(crtSwitchresGroup);
   }
   rightColumn->addWidget(miscGroup);
#if defined(HAVE_VIDEO_FILTER) || defined(DINGUX)
   {
      SettingsGroup *filterGroup = new SettingsGroup("Video Filter");
      qt_settings_group_add_list(filterGroup, videoList, NULL, 0,
            filterEntries, ARRAY_SIZE(filterEntries));
      rightColumn->addWidget(filterGroup);
   }
#endif
   rightColumn->addWidget(stereo3dGroup);
   qt_settings_group_add_displaylist(gameScreensGroup,
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, NULL, 0, NULL, 0);
   gameScreensGroup->addRow(new GameLayoutsButton);
   rightColumn->addWidget(gameScreensGroup);
   rightColumn->addWidget(new DisplayPageGroup("Screen Layout by Display",
            COMPANION_DISPLAYS_LAYOUT));
   rightColumn->addWidget(layoutNextGroup);
#ifdef HAVE_OPENXR
   rightColumn->addWidget(headsetGroup);
#endif
   if (videoList)
      menu_rows_free(videoList);

   leftColumn->addStretch();
   rightColumn->addStretch();
   columnsLayout->addLayout(leftColumn, 1);
   columnsLayout->addLayout(rightColumn, 1);
   layout->addLayout(columnsLayout);
   layout->addStretch();

#if (QT_VERSION > QT_VERSION_CHECK(6, 0, 0))
   void (VideoPage::*cb)(int) = &VideoPage::onResolutionComboIndexChanged;
   connect(m_resolutionCombo, &QComboBox::currentIndexChanged, this, cb);
#else
   connect(m_resolutionCombo, SIGNAL(currentIndexChanged(const QString&)), this,
         SLOT(onResolutionComboIndexChanged(const QString&)));
#endif

   widget->setLayout(layout);
   return widget;
}

AspectRatioGroup::AspectRatioGroup(const QString &title, QWidget *parent) :
   SettingsGroup(title, parent)
   ,m_radioButton(new AspectRatioRadioButton(ASPECT_RATIO_4_3, ASPECT_RATIO_32_9))
   ,m_comboBox(new UIntComboBox(MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX, ASPECT_RATIO_4_3, ASPECT_RATIO_32_9))
{
   QHBoxLayout *aspectLayout   = new QHBoxLayout;
   QHBoxLayout *preset         = new QHBoxLayout;
   QHBoxLayout *custom         = new QHBoxLayout;
   QVBoxLayout *customRadio    = new QVBoxLayout;
   QHBoxLayout *config         = new QHBoxLayout;
   QHBoxLayout *full           = new QHBoxLayout;
   QHBoxLayout *aspectL        = new QHBoxLayout;
   FormLayout *leftAspectForm  = new FormLayout;
   FormLayout *rightAspectForm = new FormLayout;
   FormLayout *leftAspect      = new FormLayout;
   FormLayout *rightAspect     = new FormLayout;

   leftAspectForm->addRow("X Pos.:", new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_X));
   leftAspectForm->addRow("Width:", new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH));
   rightAspectForm->addRow("Y Pos.:", new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_Y));
   rightAspectForm->addRow("Height:", new UIntSpinBox(MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT));

   aspectLayout->addLayout(leftAspectForm);
   aspectLayout->addLayout(rightAspectForm);

   preset->addWidget(m_radioButton);
   preset->addWidget(m_comboBox);
   preset->setStretch(1, 1);

   customRadio->addWidget(new UIntRadioButton(MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX, ASPECT_RATIO_CUSTOM), Qt::AlignTop);
   customRadio->addStretch();

   custom->addLayout(customRadio);
   custom->addLayout(aspectLayout);
   custom->addStretch();

   config->addWidget(new UIntRadioButton(MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX, ASPECT_RATIO_CONFIG));
   config->addWidget(new FloatSpinBox(MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO));
   config->setStretch(1, 1);
   config->setSizeConstraint(QLayout::SetMinimumSize);

   full->addWidget(new UIntRadioButton(MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX, ASPECT_RATIO_FULL));

   leftAspect->addRow(new UIntRadioButton(MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX, ASPECT_RATIO_CORE));
   leftAspect->addRow(preset);

   rightAspect->addRow(config);
   rightAspect->addRow(new UIntRadioButton(MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX, ASPECT_RATIO_SQUARE));

   aspectL->addLayout(leftAspect);
   aspectL->addStretch();
   aspectL->addSpacing(30);
   aspectL->addLayout(rightAspect);

   addRow(aspectL);
   addRow(full);
   addRow(custom);

   connect(m_radioButton, SIGNAL(clicked(bool)), this, SLOT(onAspectRadioClicked(bool)));
   m_comboBox->findChild<SettingResetMenu*>()->watch(m_radioButton);
}

void AspectRatioGroup::paintEvent(QPaintEvent *event)
{
   settings_t *settings = config_get_ptr();
   unsigned       value = settings->uints.video_aspect_ratio_idx;

   if (ASPECT_RATIO_4_3 >= value || value <= ASPECT_RATIO_32_9)
   {
      m_comboBox->blockSignals(false);
      m_radioButton->setChecked(true);
   }
   else
      m_comboBox->blockSignals(true);

   SettingsGroup::paintEvent(event);
}

void AspectRatioGroup::onAspectRadioToggled(bool checked)
{
   if (checked)
      m_comboBox->currentIndexChanged(m_comboBox->currentIndex());
   else
      m_comboBox->blockSignals(true);
}

void AspectRatioGroup::onAspectRadioClicked(bool checked)
{
   m_comboBox->blockSignals(false);
   m_comboBox->currentIndexChanged(m_comboBox->currentIndex());
   setChecked(true);
}


void VideoPage::onCrtSuperResolutionComboIndexChanged(int index)
{
   settings_t *settings = config_get_ptr();
   (void)(index);

   if (m_crtSuperResolutionCombo)
      settings->uints.crt_switch_resolution_super =
         m_crtSuperResolutionCombo->currentData().value<unsigned>();
}

void VideoPage::onResolutionComboIndexChanged(const QString &text)
{
   const char *path     = text.toUtf8().constData();
   action_cb_push_dropdown_item_resolution(path,
         NULL, 0, 0, 0);
}

void VideoPage::onResolutionComboIndexChanged(int index)
{
   const QString& text  = m_resolutionCombo->itemText(index);
   const char *path     = text.toUtf8().constData();
   action_cb_push_dropdown_item_resolution(path,
         NULL, 0, 0, 0);
}

AspectRatioRadioButton::AspectRatioRadioButton(unsigned min, unsigned max, QWidget *parent) :
   QRadioButton(parent)
   ,m_min(min)
   ,m_max(max)
{
}

/* DRIVERS */

DriversPage::DriversPage(QObject *parent) :
   OptionsPage(parent)
{
}

QWidget *DriversPage::widget()
{
   QWidget *widget = new QWidget;
   QVBoxLayout *layout = new QVBoxLayout;
   QHBoxLayout *contentLayout = new QHBoxLayout;
   QVBoxLayout *leftColumn = new QVBoxLayout;
   SettingsGroup *graphicsGroup = new SettingsGroup("Graphics & Menu");
   SettingsGroup *inputGroup = new SettingsGroup("Input");
   SettingsGroup *audioGroup = new SettingsGroup("Audio");
   SettingsGroup *otherGroup = new SettingsGroup("Other Devices");
   static const enum msg_hash_enums graphicsEntries[] = {
      MENU_ENUM_LABEL_MENU_DRIVER,
      MENU_ENUM_LABEL_VIDEO_DRIVER,
#if defined(HAVE_RSLC) && defined(HAVE_GLSLANG)
      MENU_ENUM_LABEL_VIDEO_SHADER_COMPILER
#endif
   };
   static const enum msg_hash_enums inputEntries[] = {
      MENU_ENUM_LABEL_INPUT_DRIVER,
      MENU_ENUM_LABEL_JOYPAD_DRIVER
   };
   static const enum msg_hash_enums audioEntries[] = {
      MENU_ENUM_LABEL_AUDIO_DRIVER,
#ifdef HAVE_MICROPHONE
      MENU_ENUM_LABEL_MICROPHONE_DRIVER,
#endif
      MENU_ENUM_LABEL_MIDI_DRIVER
   };
   static const enum msg_hash_enums otherEntries[] = {
      MENU_ENUM_LABEL_RECORD_DRIVER,
#ifdef HAVE_COMPANION_WIMP
      MENU_ENUM_LABEL_UI_COMPANION_DRIVER,
#endif
#ifdef HAVE_BLUETOOTH
      MENU_ENUM_LABEL_BLUETOOTH_DRIVER,
#endif
#if defined(HAVE_LAKKA) || defined(HAVE_WIFI)
      MENU_ENUM_LABEL_WIFI_DRIVER,
#endif
      MENU_ENUM_LABEL_CAMERA_DRIVER,
      MENU_ENUM_LABEL_LOCATION_DRIVER
   };

   menu_rows_t *driverList = qt_displaylist_build(
         DISPLAYLIST_DRIVER_SETTINGS_LIST);

   qt_settings_group_add_list(graphicsGroup,
         driverList, NULL, 0,
         graphicsEntries, ARRAY_SIZE(graphicsEntries));
   qt_settings_group_add_list(inputGroup,
         driverList, NULL, 0,
         inputEntries, ARRAY_SIZE(inputEntries));
   qt_settings_group_add_list(audioGroup,
         driverList, NULL, 0,
         audioEntries, ARRAY_SIZE(audioEntries));
   qt_settings_group_add_list(otherGroup,
         driverList, NULL, 0,
         otherEntries, ARRAY_SIZE(otherEntries));
   if (driverList)
      menu_rows_free(driverList);

   leftColumn->addWidget(graphicsGroup);
   leftColumn->addWidget(inputGroup);
   leftColumn->addWidget(audioGroup);
   leftColumn->addWidget(otherGroup);
   leftColumn->addStretch();
   contentLayout->addLayout(leftColumn, 1);
   contentLayout->addStretch(1);
   layout->addLayout(contentLayout);
   layout->addStretch();
   widget->setLayout(layout);
   return widget;
}

DriversCategory::DriversCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_DRIVER_SETTINGS);
   setCategoryIcon("menu_drivers");
}

QVector<OptionsPage*> DriversCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new DriversPage(this);
   return pages;
}

/* DIRECTORY */

DirectoryCategory::DirectoryCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_DIRECTORY_SETTINGS);
   setCategoryIcon("folder");
}

QVector<OptionsPage*> DirectoryCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new SimplePage(DISPLAYLIST_DIRECTORY_SETTINGS_LIST, this);
   return pages;
}

/* CONFIGURATION */

ConfigurationCategory::ConfigurationCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_CONFIGURATION_SETTINGS);
   setCategoryIcon("setting");
}

QVector<OptionsPage*> ConfigurationCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new SimplePage(DISPLAYLIST_CONFIGURATION_SETTINGS_LIST, this);
   return pages;
}

/* CORE */

CoreCategory::CoreCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_CORE_SETTINGS);
   setCategoryIcon("core-options");
}

QVector<OptionsPage*> CoreCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new SimplePage(DISPLAYLIST_CORE_SETTINGS_LIST, this);
   return pages;
}

/* LOGGING */

class QtDisplayListGroupPage : public OptionsPage
{
public:
   QtDisplayListGroupPage(enum menu_displaylist_ctl_state state,
         const QString &title, QObject *parent = 0,
         enum menu_displaylist_ctl_state secondState = DISPLAYLIST_NONE,
         const QString &secondTitle = QString(),
         enum menu_displaylist_ctl_state thirdState = DISPLAYLIST_NONE,
         const QString &thirdTitle = QString())
      : OptionsPage(parent), m_state(state), m_title(title),
        m_secondState(secondState), m_secondTitle(secondTitle),
        m_thirdState(thirdState), m_thirdTitle(thirdTitle)
   {
      setDisplayName(title);
   }

   QWidget *widget()
   {
      QWidget *page = new QWidget;
      QHBoxLayout *columns = new QHBoxLayout;
      QVBoxLayout *left = new QVBoxLayout;
      SettingsGroup *first = new SettingsGroup(m_title);
      qt_settings_group_add_displaylist(first, m_state, NULL, 0, NULL, 0);
      left->addWidget(first);
      if (m_secondState != DISPLAYLIST_NONE)
      {
         SettingsGroup *second = new SettingsGroup(m_secondTitle);
         qt_settings_group_add_displaylist(second, m_secondState, NULL, 0, NULL, 0);
         left->addWidget(second);
      }
      if (m_thirdState != DISPLAYLIST_NONE)
      {
         SettingsGroup *third = new SettingsGroup(m_thirdTitle);
         qt_settings_group_add_displaylist(third, m_thirdState, NULL, 0, NULL, 0);
         left->addWidget(third);
      }
      left->addStretch();
      columns->addLayout(left, 1);
      columns->addStretch(1);
      page->setLayout(columns);
      return page;
   }

private:
   enum menu_displaylist_ctl_state m_state;
   QString m_title;
   enum menu_displaylist_ctl_state m_secondState;
   QString m_secondTitle;
   enum menu_displaylist_ctl_state m_thirdState;
   QString m_thirdTitle;
};

LoggingCategory::LoggingCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_LOGGING_SETTINGS);
   setCategoryIcon("menu_log");
}

QVector<OptionsPage*> LoggingCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new QtDisplayListGroupPage(DISPLAYLIST_LOGGING_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LOGGING_SETTINGS), this);
   return pages;
}

/* AI SERVICE */

AIServiceCategory::AIServiceCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_AI_SERVICE_SETTINGS);
   setCategoryIcon("menu_drivers");
}

QVector<OptionsPage*> AIServiceCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new SimplePage(DISPLAYLIST_AI_SERVICE_SETTINGS_LIST,
         MENU_ENUM_LABEL_VALUE_AI_SERVICE_SETTINGS, this);
   return pages;
}

/* FRAME THROTTLE */

FrameThrottleCategory::FrameThrottleCategory(QWidget *parent) :
   OptionsCategory(parent)
{
   setDisplayName(MENU_ENUM_LABEL_VALUE_FRAME_THROTTLE_SETTINGS);
   setCategoryIcon("menu_frameskip");
}

QVector<OptionsPage*> FrameThrottleCategory::pages()
{
   QVector<OptionsPage*> pages;
   pages << new QtDisplayListGroupPage(DISPLAYLIST_FRAME_THROTTLE_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FRAME_THROTTLE_SETTINGS), this,
         DISPLAYLIST_REWIND_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_REWIND_SETTINGS),
         DISPLAYLIST_FRAME_TIME_COUNTER_SETTINGS_LIST,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FRAME_TIME_COUNTER_SETTINGS));
   return pages;
}

#endif /* HAVE_MENU - OptionsCategory/OptionsPage implementations */

PlaylistModel::PlaylistModel(QObject *parent)
   : QAbstractListModel(parent)
{
   /* The shared companion thumbnail engine: threads sized to the
    * machine, cache budget from the view options. */
   m_engine = companion_thumbs_new(0, 0);
   setThumbnailCacheLimit(500);
   /* Finished decodes are collected on the UI thread from a timer that
    * only runs while something is pending. */
   m_pollTimer.setInterval(16);
   connect(&m_pollTimer, SIGNAL(timeout()), this, SLOT(pollThumbnails()));
}

PlaylistModel::~PlaylistModel()
{
   if (m_engine)
      companion_thumbs_free(m_engine); /* joins the decode threads */
}

int PlaylistModel::rowCount(const QModelIndex & /* parent */) const
{
   return m_contents.count();
}

int PlaylistModel::columnCount(const QModelIndex & /* parent */) const
{
   return 1;
}

QVariant PlaylistModel::data(const QModelIndex &index, int role) const
{
   if (index.column() == 0)
   {
      if (!index.isValid() || index.row() >= m_contents.size() || index.row() < 0)
         return QVariant();

      switch (role)
      {
         case Qt::DisplayRole:
         case Qt::EditRole:
         case Qt::ToolTipRole:
            return m_contents.at(index.row()).labelNoExt;
         case ENTRY:
            return QVariant::fromValue(m_contents.at(index.row()));
         case THUMBNAIL:
            {
               /* The engine's pixels for this row at the grid's size,
                * converted to a QPixmap once and kept in m_cache. */
               QPixmap *pm = pixmapFor(getCurrentTypeThumbnailPath(index),
                     VIDEO_SCALE_PACK(m_thumbSize, m_thumbSize));
               if (pm)
                  return *pm;
            }
            break;
      }
   }
   return QVariant();
}

Qt::ItemFlags PlaylistModel::flags(const QModelIndex &index) const
{
   if (!index.isValid())
      return Qt::ItemIsEnabled;

   return QAbstractListModel::flags(index) | Qt::ItemIsEditable;
}

bool PlaylistModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
   if (index.isValid() && role == Qt::EditRole)
   {
      PlaylistEntry rowEntry = m_contents.at(index.row());

      rowEntry.label      = value.toString();
      rowEntry.labelNoExt = QFileInfo(value.toString()).completeBaseName();

      m_contents.replace(index.row(), rowEntry);
      m_thumbnailPaths.remove(index.row());
      emit dataChanged(index, index, { role });
      return true;
   }
   return false;
}

QVariant PlaylistModel::headerData(int section,
      Qt::Orientation orientation, int role) const
{
   if (role != Qt::DisplayRole)
      return QVariant();

   if (orientation == Qt::Horizontal)
      return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NAME);
   return section + 1;
}

void PlaylistModel::setThumbnailType(const ThumbnailType type)
{
   m_thumbnailType = type;
   m_thumbnailPaths.clear();
}

void PlaylistModel::clearThumbnailPaths()
{
   m_thumbnailPaths.clear();
}

void PlaylistModel::setThumbnailCacheLimit(int limit)
{
   /* The setting is in MB: the engine holds the decoded pixels under
    * that budget; the QPixmap conversion cache mirrors it in KB. */
   if (m_engine)
      companion_thumbs_set_budget(m_engine,
            (size_t)(limit > 0 ? limit : 64) * 1024 * 1024);
   m_cache.setMaxCost(limit * 1024);
}

void PlaylistModel::setThumbnailSize(int size)
{
   if (size < 16)
      size = 16;
   if (size == m_thumbSize)
      return;
   m_thumbSize = size;
   /* Pixmaps at the old size are keyed by it and simply age out; what
    * was queued at the old size is dropped. */
   if (m_engine)
      companion_thumbs_cancel(m_engine);
   m_pendingRows.clear();
}

/* Thumbnail layout, name sanitising and extension probing live in the
 * companion core; these are the Qt string wrappers. */
QString PlaylistModel::getPlaylistThumbnailsDir(
      const QString playlistName, const QString type) const
{
   char dir[PATH_MAX_LENGTH];
   QByteArray dbArray   = playlistName.toUtf8();
   QByteArray typeArray = type.toUtf8();

   companion_core_thumbnail_dir(ui_companion_qt_core(),
         dbArray.constData(), typeArray.constData(), dir, sizeof(dir));
   return QString::fromUtf8(dir);
}

bool PlaylistModel::isSupportedImage(const QString path) const
{
   QByteArray pathArray = path.toUtf8();
   return image_texture_get_type(pathArray.constData()) != IMAGE_TYPE_NONE;
}

QString PlaylistModel::getThumbnailSavePath(const PlaylistEntry &entry,
      const QString type) const
{
   char path[PATH_MAX_LENGTH];
   QByteArray dbArray    = entry.thumbnailSystem.toUtf8();
   QByteArray typeArray  = type.toUtf8();
   QByteArray labelArray = entry.labelNoExt.toUtf8();
   QByteArray pathArray  = entry.path.toUtf8();

   companion_core_thumbnail_save_path(ui_companion_qt_core(),
         dbArray.constData(), typeArray.constData(), labelArray.constData(),
         pathArray.constData(), path, sizeof(path));
   return QString::fromUtf8(path);
}

void PlaylistModel::getThumbnailPaths(const PlaylistEntry &entry,
      const char *const *types, QString *paths, size_t count) const
{
   const QByteArray db = entry.thumbnailSystem.toUtf8();
   const QByteArray label = entry.labelNoExt.toUtf8();
   const QByteArray content = entry.path.toUtf8();
   for (size_t i = 0; i < count; i++)
   {
      char path[PATH_MAX_LENGTH];
      companion_core_thumbnail_path(ui_companion_qt_core(), db.constData(),
            types[i], label.constData(), content.constData(), path, sizeof(path));
      paths[i] = QString::fromUtf8(path);
   }
}

QString PlaylistModel::getCurrentTypeThumbnailPath(const QModelIndex &index) const
{
   QString path;
   const char *type = NULL;
   QHash<int, QString>::const_iterator it =
      m_thumbnailPaths.constFind(index.row());

   if (it != m_thumbnailPaths.constEnd())
      return it.value();

   switch (m_thumbnailType)
   {
      case THUMBNAIL_TYPE_BOXART:
         type = THUMBNAIL_BOXART;
         break;
      case THUMBNAIL_TYPE_SCREENSHOT:
         type = THUMBNAIL_SCREENSHOT;
         break;
      case THUMBNAIL_TYPE_TITLE_SCREEN:
         type = THUMBNAIL_TITLE;
         break;
      case THUMBNAIL_TYPE_LOGO:
         type = THUMBNAIL_LOGO;
         break;
      default:
         break;
   }

   if (type)
      getThumbnailPaths(m_contents.at(index.row()), &type, &path, 1);
   m_thumbnailPaths.insert(index.row(), path);
   return path;
}

void PlaylistModel::reloadThumbnail(const QModelIndex &index)
{
   if (index.isValid())
   {
      reloadThumbnailPath(getCurrentTypeThumbnailPath(index));
      loadThumbnail(index);
   }
}

void PlaylistModel::reloadSystemThumbnails(const QString system)
{
   int i = 0;
   settings_t *settings            = config_get_ptr();
   const char *path_dir_thumbnails = settings->paths.directory_thumbnails;
   QString           path          = QDir::cleanPath(QString(path_dir_thumbnails))
	   + QString("/") + system;
   const QList<ThumbnailKey> keys  = m_cache.keys();

   m_thumbnailPaths.clear();
   for (i = 0; i < keys.size(); i++)
   {
      const ThumbnailKey &key = keys.at(i);
      if (key.first.startsWith(path))
      {
         m_cache.remove(key);
         if (m_engine)
            companion_thumbs_forget(m_engine,
                  key.first.toUtf8().constData());
      }
   }
}

void PlaylistModel::reloadThumbnailPath(const QString path)
{
   const QList<ThumbnailKey> keys = m_cache.keys();
   int i;
   m_thumbnailPaths.clear();
   for (i = 0; i < keys.size(); i++)
      if (keys.at(i).first == path)
         m_cache.remove(keys.at(i));
   if (m_engine)
      companion_thumbs_forget(m_engine, path.toUtf8().constData());
   m_pendingRows.remove(path);
}

void PlaylistModel::loadThumbnail(const QModelIndex &index)
{
   QString path = getCurrentTypeThumbnailPath(index);
   if (!m_engine || path.isEmpty() || m_pendingRows.contains(path))
      return;
   const QByteArray encodedPath = path.toUtf8();
   const unsigned dims = VIDEO_SCALE_PACK(m_thumbSize, m_thumbSize);
   if (companion_thumbs_get(m_engine, encodedPath.constData(), dims))
      return;                         /* data() serves it from the cache */
   m_pendingRows.insert(path, QPersistentModelIndex(index));
   companion_thumbs_request(m_engine, encodedPath.constData(), dims, 0,
         true, 0x00000000u);
   if (!m_pollTimer.isActive())
      m_pollTimer.start();
}

#define QT_TAG_ANIM_FRAME ((uintptr_t)1 << (sizeof(uintptr_t) * 8 - 1))

void PlaylistModel::onEngineDone(void *ud, const char *path, unsigned dims,
      uintptr_t tag, const uint32_t *bits)
{
   PlaylistModel *self = static_cast<PlaylistModel*>(ud);
   if (tag & QT_TAG_ANIM_FRAME)
   {
      /* An animation frame: not cached, shown at once. fromImage()
       * copies into the pixmap, so wrap the engine's buffer directly
       * rather than copying it once more first. */
      if (bits)
      {
         int w = (int)VIDEO_SCALE_W(dims);
         QImage img((const uchar*)bits, w, (int)VIDEO_SCALE_H(dims), w * 4,
               QImage::Format_ARGB32);
         emit self->frameReady(QString::fromUtf8(path), QPixmap::fromImage(img));
      }
      return;
   }
   self->thumbnailArrived(QString::fromUtf8(path));
}

void PlaylistModel::animateImage(const QString &path, unsigned dims)
{
   if (     !m_engine || path.isEmpty()
         || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return;
   companion_thumbs_animate(m_engine, path.toUtf8().constData(), dims,
         QT_TAG_ANIM_FRAME, 0x00000000u);
   if (!m_pollTimer.isActive())
      m_pollTimer.start();
}

void PlaylistModel::stopAnimation()
{
   if (m_engine)
      companion_thumbs_animate_stop(m_engine);
}

QPixmap *PlaylistModel::pixmapFor(const QString &path, unsigned dims) const
{
   int w       = (int)VIDEO_SCALE_W(dims);
   int h       = (int)VIDEO_SCALE_H(dims);
   const ThumbnailKey key(path, dims);
   QPixmap *pm = m_cache.object(key);
   const uint32_t *bits;
   if (pm)
      return pm;
   if (!m_engine || path.isEmpty())
      return NULL;
   bits = companion_thumbs_get(m_engine, path.toUtf8().constData(), dims);
   if (!bits)
      return NULL;
   {
      /* Paint while the engine pixels are borrowed. The cache owns the result. */
      QImage img((const uchar*)bits, w, h, w * 4, QImage::Format_ARGB32);
      int cost;
      pm = new QPixmap(w, h);
      pm->fill(Qt::transparent);
      {
         QPainter painter(pm);
         painter.setCompositionMode(QPainter::CompositionMode_Source);
         painter.drawImage(0, 0, img);
      }
      cost = pm->width() * pm->height() * pm->depth() / (8 * 1024);
      if (m_cache.maxCost() > 0 && cost > m_cache.maxCost())
         cost = m_cache.maxCost();
      m_cache.insert(key, pm, cost);
   }
   return pm;
}

bool PlaylistModel::imageAt(const QString &path, unsigned dims, QPixmap *out) const
{
   QPixmap *pm = pixmapFor(path, dims);
   if (!pm)
      return false;
   if (out)
      *out = *pm;
   return true;
}

void PlaylistModel::abandonPending()
{
   if (m_engine)
      companion_thumbs_cancel(m_engine);
   m_pendingRows.clear();
}

void PlaylistModel::requestImage(const QString &path, unsigned dims)
{
   if (     !m_engine || path.isEmpty()
         || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return;
   companion_thumbs_request(m_engine, path.toUtf8().constData(), dims, 0,
         true, 0x00000000u);
   if (!m_pollTimer.isActive())
      m_pollTimer.start();
}

void PlaylistModel::thumbnailArrived(const QString &path)
{
   QPersistentModelIndex index = m_pendingRows.take(path);
   emit thumbnailReady(path);
   /* index is persistent: it tracks the row across insertions / moves
    * and is invalid if that row was removed or the model reset while
    * the decode was in flight, so a stale row is never signalled. */
   if (index.isValid())
   {
      const QModelIndex modelIndex(index);
      emit dataChanged(modelIndex, modelIndex, { THUMBNAIL });
   }
}

void PlaylistModel::pollThumbnails()
{
   if (!m_engine)
      return;
   companion_thumbs_poll(m_engine, onEngineDone, this, 0, 4000);
   if (!companion_thumbs_pending(m_engine) && !companion_thumbs_animating(m_engine))
      m_pollTimer.stop();
}


static inline bool comp_hash_name_key_lower(const QHash<QString,
		QString> &lhs, const QHash<QString, QString> &rhs)
{
   return lhs.value("name").toLower() < rhs.value("name").toLower();
}

struct PlaylistArchiveFilter
{
   const QStringList *extensions;
   const char *outerPath;
   bool filterInside;
   bool seen;
   bool accepted;
};

static void playlistArchiveCheckMember(const char *name, void *ctx)
{
   PlaylistArchiveFilter *filter = static_cast<PlaylistArchiveFilter*>(ctx);
   if (filter->seen)
   {
      filter->accepted = false;
      return;
   }
   filter->seen = true;
   if (filter->filterInside)
   {
      /* Match the virtual archive path, including any dots or hashes
       * in its internal directories. */
      QByteArray path(filter->outerPath);
      path.append('#').append(name);
      filter->accepted = filter->extensions->contains(
            QString::fromUtf8(path_get_extension(path.constData())));
   }
   else
      filter->accepted = filter->extensions->contains(
            QString::fromUtf8(path_get_extension(filter->outerPath)));
}

bool MainWindow::addDirectoryFilesToList(QProgressDialog *dialog,
      QStringList &list, QDir &dir, QStringList &extensions)
{
   int i;
   PlaylistEntryDialog *playlistDialog = playlistEntryDialog();
   QStringList                 dirList = dir.entryList(QStringList(),
		     QDir::Dirs   | QDir::Files | QDir::NoDotAndDotDot
		   | QDir::Hidden | QDir::System,
		   QDir::Name);

   for (i = 0; i < dirList.count(); i++)
   {
      QString path(dir.path() + QString("/") + dirList.at(i));
      QByteArray pathArray = path.toUtf8();
      QFileInfo fileInfo(path);
      const char *pathData = pathArray.constData();

      if (dialog->wasCanceled())
         return false;

      /* Needed to update progress dialog while doing
       * a lot of stuff on the main thread. */
      if (i % 25 == 0)
         qApp->processEvents();

      if (fileInfo.isDir())
      {
         QDir fileInfoDir(path);
         if (!addDirectoryFilesToList(
               dialog, list, fileInfoDir, extensions))
            return false;
         continue;
      }

      if (fileInfo.isFile())
      {
         bool add = false;

         if (extensions.isEmpty())
            add = true;
         else
         {
            if (extensions.contains(fileInfo.suffix()))
               add = true;
            else if (path_is_compressed_file(pathData))
            {
               PlaylistArchiveFilter filter = {
                  &extensions, pathData, playlistDialog->filterInArchive(), false, false
               };
               add = file_archive_visit_names(pathData, playlistArchiveCheckMember, &filter)
                     && filter.accepted;
            }
         }

         if (add)
            list.append(fileInfo.absoluteFilePath());
      }
   }

   return true;
}

void MainWindow::onPlaylistFilesDropped(QStringList files)
{
   addFilesToPlaylist(files);
}

/* Takes a list of files and folders and adds them to the
 * currently selected playlist. Folders will have their
 * contents added recursively. */
void MainWindow::addFilesToPlaylist(QStringList files)
{
   int i;
   QStringList list;
   QString currentPlaylistPath;
   QByteArray currentPlaylistArray;
   QScopedPointer<QProgressDialog> dialog(NULL);
   QHash<QString, QString> selectedCore;
   PlaylistEntry itemToAdd;
   QString selectedDatabase;
   QString selectedName;
   QString selectedPath;
   QStringList selectedExtensions;
   QListWidgetItem        *currentItem = m_listWidget->currentItem();
   PlaylistEntryDialog *playlistDialog = playlistEntryDialog();
   const char *currentPlaylistData     = NULL;
   playlist_t *playlist                = NULL;
   companion_core_t *core              = ui_companion_qt_core();

   /* Assume a blank list means we will manually enter in all fields. */
   if (files.isEmpty())
   {
      /* Leave fields default-empty: the dialog will offer the
       * "Multiple" placeholder when it sees an empty path. */
   }
   else if (files.count() == 1)
   {
      QString path = files.at(0);
      QFileInfo info(path);

      if (info.isFile())
      {
         itemToAdd.label = info.completeBaseName();
         itemToAdd.path  = path;
      }
   }

   if (currentItem)
   {
      currentPlaylistPath = currentItem->data(Qt::UserRole).toString();

      if (!currentPlaylistPath.isEmpty())
      {
         currentPlaylistArray = currentPlaylistPath.toUtf8();
         currentPlaylistData  = currentPlaylistArray.constData();
      }
   }

   if (currentPlaylistPath == ALL_PLAYLISTS_TOKEN)
   {
      showMessageBox(msg_hash_to_str(
		      MENU_ENUM_LABEL_VALUE_QT_CANNOT_ADD_TO_ALL_PLAYLISTS),
		      MainWindow::MSGBOX_TYPE_ERROR,
		      Qt::ApplicationModal, false);
      return;
   }

   /* a blank itemToAdd means there will be multiple */
   if (!playlistDialog->showDialog(itemToAdd))
      return;

   selectedName       = m_playlistEntryDialog->getSelectedName();
   selectedPath       = m_playlistEntryDialog->getSelectedPath();
   selectedCore       = m_playlistEntryDialog->getSelectedCore();
   selectedDatabase   = m_playlistEntryDialog->getSelectedDatabase();
   selectedExtensions = m_playlistEntryDialog->getSelectedExtensions();

   if (!selectedExtensions.isEmpty())
      selectedExtensions.replaceInStrings(QRegularExpression("^\\."), "");

   if (selectedDatabase.isEmpty())
      selectedDatabase = QFileInfo(currentPlaylistPath).fileName();
   else
      selectedDatabase.append(".lpl");

   dialog.reset(new QProgressDialog(msg_hash_to_str(
			   MENU_ENUM_LABEL_VALUE_QT_GATHERING_LIST_OF_FILES),
			   "Cancel", 0, 0, this));
   dialog->setWindowModality(Qt::ApplicationModal);
   dialog->show();

   qApp->processEvents();

   if (     selectedName.isEmpty()
         || selectedPath.isEmpty()
         || selectedDatabase.isEmpty())
   {
      showMessageBox(msg_hash_to_str(
		MENU_ENUM_LABEL_VALUE_QT_PLEASE_FILL_OUT_REQUIRED_FIELDS),
		MainWindow::MSGBOX_TYPE_ERROR, Qt::ApplicationModal, false);
      return;
   }

   if (files.isEmpty())
      files.append(selectedPath);

   for (i = 0; i < files.count(); i++)
   {
      QString path(files.at(i));
      QFileInfo fileInfo(path);

      if (dialog->wasCanceled())
         return;

      /* Needed to update progress dialog while
       * doing a lot of stuff on the main thread. */
      if (i % 25 == 0)
         qApp->processEvents();

      if (fileInfo.isDir())
      {
         QDir dir(path);
         if (!addDirectoryFilesToList(
               dialog.data(), list, dir, selectedExtensions))
            return;
         continue;
      }

      if (fileInfo.isFile())
      {
         bool add = false;

         if (selectedExtensions.isEmpty())
            add = true;
         else
         {
            QByteArray pathArray = path.toUtf8();
            const char *pathData = pathArray.constData();

            if (selectedExtensions.contains(fileInfo.suffix()))
               add = true;
            else if (playlistDialog->filterInArchive()
                  && path_is_compressed_file(pathData))
            {
               /* We'll add it here, but really just delay
                * the check until later when the archive
                * contents are iterated. */
               add = true;
            }
         }

         if (add)
            list.append(fileInfo.absoluteFilePath());
      }
      else if (files.count() == 1)
      {
         /* If adding a single file, tell user that it doesn't exist. */
         showMessageBox(msg_hash_to_str(
			MENU_ENUM_LABEL_VALUE_QT_FILE_DOES_NOT_EXIST),
			MainWindow::MSGBOX_TYPE_ERROR, Qt::ApplicationModal,
			false);
         return;
      }
   }

   dialog->setLabelText(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_ADDING_FILES_TO_PLAYLIST));
   dialog->setMaximum(list.count());

   /* Deliberately a private instance (unlike the other playlist
    * loads here): this is a bulk add whose cancel path discards
    * the half-modified playlist by freeing it unwritten, which a
    * borrowed cached instance cannot offer.  The modal progress
    * dialog pumps events, so this is not a UI-thread freeze. */
   playlist = companion_core_playlist_open_private(core, currentPlaylistData);
   if (!playlist)
      return;

   for (i = 0; i < list.count(); i++)
   {
      QFileInfo fileInfo;
      QByteArray fileBaseNameArray;
      QByteArray pathArray;
      QByteArray corePathArray;
      QByteArray coreNameArray;
      QByteArray databaseArray;
      char contentPath[PATH_MAX_LENGTH];
      QString fileName            = list.at(i);
      const char *pathData        = NULL;
      const char *fileNameNoExten = NULL;
      const char *corePathData    = NULL;
      const char *coreNameData    = NULL;
      const char *databaseData    = NULL;

      /* Cancel out of everything, the
       * current progress will not be written
       * to the playlist at all. */
      if (dialog->wasCanceled())
      {
         companion_core_playlist_release(core, playlist, true, false);
         return;
      }

      if (fileName.isEmpty())
         continue;

      /* a modal QProgressDialog calls processEvents()
       * automatically in setValue() */
      dialog->setValue(i + 1);

      fileInfo = QFileInfo(fileName);

      /* Make sure we're looking at a user-specified field
       * and not just "<multiple>"
       * in case it was a folder with one file in it */
      if (     files.count() == 1
            && list.count()  == 1
            && i == 0
            && playlistDialog->nameFieldEnabled())
      {
         fileBaseNameArray = selectedName.toUtf8();
         pathArray = QDir::toNativeSeparators(selectedPath).toUtf8();
      }
      /* Otherwise just use the file name itself (minus extension)
       * for the playlist entry title */
      else
      {
         fileBaseNameArray = fileInfo.completeBaseName().toUtf8();
         pathArray         = QDir::toNativeSeparators(fileName).toUtf8();
      }

      fileNameNoExten      = fileBaseNameArray.constData();

      pathData             = pathArray.constData();

      if (!selectedCore.isEmpty())
      {
         corePathArray = QDir::toNativeSeparators(
               selectedCore.value("core_path")).toUtf8();
         coreNameArray = selectedCore.value("core_name").toUtf8();
         corePathData  = corePathArray.constData();
         coreNameData  = coreNameArray.constData();
      }
      /* else NULL: the core substitutes "DETECT" */

      databaseArray = selectedDatabase.toUtf8();
      databaseData = databaseArray.constData();

      /* A single-file archive resolves to "archive#file". */
      companion_core_resolve_content_path(core, pathData,
            contentPath, sizeof(contentPath));

      /* If the user chose to filter extensions inside archives, and
       * the resolved file inside the archive doesn't have one of the
       * chosen extensions, skip it. */
      if (     strcmp(contentPath, pathData) != 0
            && !selectedExtensions.isEmpty()
            &&  playlistDialog->filterInArchive()
            && !selectedExtensions.contains(
                  QString::fromUtf8(path_get_extension(contentPath))))
         continue;

      companion_core_playlist_push(core, playlist, contentPath,
            fileNameNoExten, corePathData, coreNameData, databaseData);
   }

   companion_core_playlist_release(core, playlist, true, true);

   reloadPlaylists();
}

bool MainWindow::updateCurrentPlaylistEntry(
      const PlaylistEntry &contentEntry)
{
   QByteArray playlistPathArray;
   QByteArray pathArray;
   QByteArray labelArray;
   QByteArray corePathArray;
   QByteArray coreNameArray;
   QByteArray dbNameArray;
   QByteArray crc32Array;
   char contentPath[PATH_MAX_LENGTH];
   QString playlistPath         = getCurrentPlaylistPath();
   const char *playlistPathData = NULL;
   const char *pathData         = NULL;
   const char *labelData        = NULL;
   const char *corePathData     = NULL;
   const char *coreNameData     = NULL;
   const char *dbNameData       = NULL;
   const char *crc32Data        = NULL;

   if (    playlistPath.isEmpty()
        || contentEntry.path.isEmpty()
        || contentEntry.label.isEmpty()
        || contentEntry.coreName.isEmpty()
        || contentEntry.corePath.isEmpty())
      return false;

   playlistPathArray = playlistPath.toUtf8();
   pathArray         = QDir::toNativeSeparators(contentEntry.path).toUtf8();
   labelArray        = contentEntry.label.toUtf8();
   coreNameArray     = contentEntry.coreName.toUtf8();
   corePathArray     = QDir::toNativeSeparators(contentEntry.corePath).toUtf8();

   if (!contentEntry.dbName.isEmpty())
   {
      dbNameArray    = (contentEntry.dbName + ".lpl").toUtf8();
      dbNameData     = dbNameArray.constData();
   }

   playlistPathData  = playlistPathArray.constData();
   pathData          = pathArray.constData();
   labelData         = labelArray.constData();
   coreNameData      = coreNameArray.constData();
   corePathData      = corePathArray.constData();

   if (!contentEntry.crc32.isEmpty())
   {
      crc32Array     = contentEntry.crc32.toUtf8();
      crc32Data      = crc32Array.constData();
   }

   /* A single-file archive resolves to "archive#file". */
   companion_core_resolve_content_path(ui_companion_qt_core(), pathData,
         contentPath, sizeof(contentPath));
   pathData = contentPath;

   {
      struct playlist_entry entry = {0};

      /* The update function reads our entry as const,
       * so these casts are safe */
      entry.path      = const_cast<char*>(pathData);
      entry.label     = const_cast<char*>(labelData);
      entry.core_path = const_cast<char*>(corePathData);
      entry.core_name = const_cast<char*>(coreNameData);
      entry.crc32     = const_cast<char*>(crc32Data);
      entry.db_name   = const_cast<char*>(dbNameData);

      if (!companion_core_playlist_update_entry(ui_companion_qt_core(),
               playlistPathData, contentEntry.index, &entry))
         return false;
   }

   reloadPlaylists();

   return true;
}

void MainWindow::onPlaylistWidgetContextMenuRequested(const QPoint&)
{
   QString currentPlaylistDirPath;
   QString currentPlaylistPath;
   QString currentPlaylistFileName;
   QFile currentPlaylistFile;
   QFileInfo currentPlaylistFileInfo;
   QMap<QString, const core_info_t*> coreList;
   QScopedPointer<QMenu> menu;
   QScopedPointer<QMenu> associateMenu;
   QScopedPointer<QMenu> hiddenPlaylistsMenu;
   QScopedPointer<QAction> hideAction;
   QScopedPointer<QAction> newPlaylistAction;
   QScopedPointer<QAction> deletePlaylistAction;
   QScopedPointer<QAction> renamePlaylistAction;
   QScopedPointer<QAction> downloadAllThumbnailsAction;
   QPointer<QAction> selectedAction;
   QPoint cursorPos                    = QCursor::pos();
   settings_t *settings                = config_get_ptr();
   const char *path_dir_playlist       = settings->paths.directory_playlist;
   QDir playlistDir(path_dir_playlist);
   QListWidgetItem *selectedItem       = m_listWidget->itemAt(
         m_listWidget->viewport()->mapFromGlobal(cursorPos));
   QString playlistDirAbsPath          = playlistDir.absolutePath();
   core_info_list_t *core_info_list    = NULL;
   unsigned i                          = 0;
   int j                               = 0;
   bool specialPlaylist                = false;
   bool foundHiddenPlaylist            = false;

   if (selectedItem)
   {
      currentPlaylistPath     = selectedItem->data(Qt::UserRole).toString();
      currentPlaylistFile.setFileName(currentPlaylistPath);

      currentPlaylistFileInfo = QFileInfo(currentPlaylistPath);
      currentPlaylistFileName = currentPlaylistFileInfo.fileName();
      currentPlaylistDirPath  = currentPlaylistFileInfo.absoluteDir().absolutePath();
   }

   menu.reset(new QMenu(this));
   menu->setObjectName("menu");

   hiddenPlaylistsMenu.reset(new QMenu(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_HIDDEN_PLAYLISTS), this));
   newPlaylistAction.reset(new QAction(QString(
		msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NEW_PLAYLIST))
	      + QString("..."), this));

   hiddenPlaylistsMenu->setObjectName("hiddenPlaylistsMenu");

   menu->addAction(newPlaylistAction.data());

   if (currentPlaylistFile.exists())
   {
      deletePlaylistAction.reset(new QAction(
               QString(msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_QT_DELETE_PLAYLIST))
	           + QString("..."), this));
      menu->addAction(deletePlaylistAction.data());

      renamePlaylistAction.reset(new QAction(QString(
	  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RENAME_PLAYLIST))
	+ QString("..."), this));
      menu->addAction(renamePlaylistAction.data());
   }

   if (selectedItem)
   {
      hideAction.reset(new QAction(msg_hash_to_str(
	MENU_ENUM_LABEL_VALUE_QT_HIDE), this));
      menu->addAction(hideAction.data());
   }

   for (j = 0; j < m_listWidget->count(); j++)
   {
      QListWidgetItem *item = m_listWidget->item(j);

      if (item->isHidden())
      {
         QAction *action = hiddenPlaylistsMenu->addAction(item->text());
         action->setProperty("row", j);
         action->setProperty("core_path", item->data(Qt::UserRole).toString());
         foundHiddenPlaylist = true;
      }
   }

   if (!foundHiddenPlaylist)
   {
      QAction *action = hiddenPlaylistsMenu->addAction(
		msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE));
      action->setProperty("row", -1);
   }

   menu->addMenu(hiddenPlaylistsMenu.data());

   /* Don't just compare strings in case there are
    * case differences on Windows that should be ignored.
    * Special playlists like history etc. can't have an association */
   if (QDir(currentPlaylistDirPath) != QDir(playlistDirAbsPath))
      specialPlaylist = true;

   if (!specialPlaylist)
   {
      associateMenu.reset(new QMenu(msg_hash_to_str(
		MENU_ENUM_LABEL_VALUE_QT_ASSOCIATE_CORE), this));
      associateMenu->setObjectName("associateMenu");

      core_info_get_list(&core_info_list);

      for (i = 0; i < core_info_list->count && core_info_list->count > 0; i++)
      {
         const core_info_t   *core = &core_info_list->list[i];
         coreList[core->core_name] = core;
      }

      {
         QMapIterator<QString, const core_info_t*> coreListIterator(coreList);
         QVector<QHash<QString, QString> > cores;

         while (coreListIterator.hasNext())
         {
            QString key, name;
            const core_info_t *core = NULL;
            QHash<QString, QString> hash;

            coreListIterator.next();

            key = coreListIterator.key();
            core = coreList.value(key);

            if (!core->core_name || !*core->core_name)
               name = core->display_name;
            else
               name = core->core_name;

            if (name.isEmpty())
               continue;

            hash["name"] = name;
            hash["core_path"] = core->path;

            cores.append(hash);
         }

         std::sort(cores.begin(), cores.end(), comp_hash_name_key_lower);

         for (j = 0; j < cores.count(); j++)
         {
            const QHash<QString, QString> &hash = cores.at(j);
            QAction *action = associateMenu->addAction(hash.value("name"));

            action->setProperty("core_path", hash.value("core_path"));
         }
      }

      menu->addMenu(associateMenu.data());
   }

   if (!specialPlaylist)
   {
      downloadAllThumbnailsAction.reset(new QAction(msg_hash_to_str(
		MENU_ENUM_LABEL_VALUE_QT_DOWNLOAD_ALL_THUMBNAILS), this));
      menu->addAction(downloadAllThumbnailsAction.data());
   }

   selectedAction = menu->exec(cursorPos);

   if (!selectedAction)
      return;

   if (!specialPlaylist && selectedAction->parent() == associateMenu.data())
   {
      QByteArray currentPlaylistPathByteArray = currentPlaylistPath.toUtf8();
      QByteArray corePathByteArray            = selectedAction->property("core_path").toString().toUtf8();

      companion_core_playlist_set_default_core(ui_companion_qt_core(),
            currentPlaylistPathByteArray.constData(),
            corePathByteArray.constData());
   }
   else if (selectedItem && selectedAction == deletePlaylistAction.data())
   {
      if (currentPlaylistFile.exists())
      {
         if (showMessageBox(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CONFIRM_DELETE_PLAYLIST)).arg(selectedItem->text()), MainWindow::MSGBOX_TYPE_QUESTION_YESNO, Qt::ApplicationModal, false))
         {
            if (currentPlaylistFile.remove())
            {
               QByteArray pathArray = currentPlaylistFile.fileName().toUtf8();
               gfx_thumbnail_results_forget(pathArray.constData());
               reloadPlaylists();
            }
            else
               showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_COULD_NOT_DELETE_FILE), MainWindow::MSGBOX_TYPE_ERROR, Qt::ApplicationModal, false);
         }
      }
   }
   else if (selectedItem && selectedAction == renamePlaylistAction.data())
   {
      if (currentPlaylistFile.exists())
      {
         QString oldName = selectedItem->text();
         QString name = QInputDialog::getText(this, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RENAME_PLAYLIST), msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ENTER_NEW_PLAYLIST_NAME), QLineEdit::Normal, oldName);

         if (!name.isEmpty())
         {
            renamePlaylistItem(selectedItem, name);
            reloadPlaylists();
         }
      }
   }
   else if (selectedAction == newPlaylistAction.data())
   {
      QString name            = QInputDialog::getText(this,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NEW_PLAYLIST),
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ENTER_NEW_PLAYLIST_NAME));
      QString newPlaylistPath = playlistDirAbsPath + "/" + name + ".lpl";
      QFile file(newPlaylistPath);

      if (!name.isEmpty())
      {
         if (file.open(QIODevice::WriteOnly))
            file.close();

         reloadPlaylists();
      }
   }
   else if (selectedItem && selectedAction == hideAction.data())
   {
      int row = m_listWidget->row(selectedItem);

      if (row >= 0)
      {
         qt_set_playlist_hidden(currentPlaylistFileName, true);
         m_listWidget->setRowHidden(row, true);
      }
   }
   else if (selectedAction->parent() == hiddenPlaylistsMenu.data())
   {
      QVariant rowVariant = selectedAction->property("row");

      if (rowVariant.isValid())
      {
         int row = rowVariant.toInt();

         if (row >= 0)
         {
            QString playlistPath     = selectedAction->property("core_path").toString();
            QFileInfo playlistFileInfo(playlistPath);
            QString playlistFileName = playlistFileInfo.fileName();

            qt_set_playlist_hidden(playlistFileName, false);
            m_listWidget->setRowHidden(row, false);
         }
      }
   }
   else if (selectedItem && selectedAction == downloadAllThumbnailsAction.data())
      downloadPlaylistThumbnails(currentPlaylistPath);

   setCoreActions();
}

void MainWindow::deferReloadPlaylists() { emit gotReloadPlaylists(); }
void MainWindow::onGotReloadPlaylists() { reloadPlaylists(); }

void MainWindow::reloadPlaylists()
{
   int i;
   QString currentPlaylistPath;
   QListWidgetItem *allPlaylistsItem       = NULL;
   QListWidgetItem *favoritesPlaylistsItem = NULL;
   QListWidgetItem *imagePlaylistsItem     = NULL;
   QListWidgetItem *musicPlaylistsItem     = NULL;
   QListWidgetItem *videoPlaylistsItem     = NULL;
   QListWidgetItem *firstItem              = NULL;
   settings_t *settings                    = config_get_ptr();
   const char *path_dir_playlist           = settings->paths.directory_playlist;
   QDir playlistDir(path_dir_playlist);

   QListWidgetItem *currentItem            = m_listWidget->currentItem();

   if (currentItem)
      currentPlaylistPath = currentItem->data(Qt::UserRole).toString();

   getPlaylistFiles();

   m_listWidget->clear();
   m_listWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
   m_listWidget->setSelectionMode(QAbstractItemView::SingleSelection);
   m_listWidget->setEditTriggers(QAbstractItemView::SelectedClicked | QAbstractItemView::EditKeyPressed);

   allPlaylistsItem = new QListWidgetItem(m_folderIcon, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ALL_PLAYLISTS));
   allPlaylistsItem->setData(Qt::UserRole, ALL_PLAYLISTS_TOKEN);

   favoritesPlaylistsItem = new QListWidgetItem(m_folderIcon, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB));
   favoritesPlaylistsItem->setData(Qt::UserRole, QString(settings->paths.path_content_favorites));

   m_historyPlaylistsItem = new QListWidgetItem(m_folderIcon, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HISTORY_TAB));
   m_historyPlaylistsItem->setData(Qt::UserRole, QString(settings->paths.path_content_history));

   imagePlaylistsItem = new QListWidgetItem(m_folderIcon, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGES_TAB));
   imagePlaylistsItem->setData(Qt::UserRole, QString(settings->paths.path_content_image_history));

   musicPlaylistsItem = new QListWidgetItem(m_folderIcon, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MUSIC_TAB));
   musicPlaylistsItem->setData(Qt::UserRole, QString(settings->paths.path_content_music_history));

   videoPlaylistsItem = new QListWidgetItem(m_folderIcon, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_TAB));
   videoPlaylistsItem->setData(Qt::UserRole, QString(settings->paths.path_content_video_history));

   m_listWidget->addItem(allPlaylistsItem);
   m_listWidget->addItem(favoritesPlaylistsItem);
   m_listWidget->addItem(m_historyPlaylistsItem);
   m_listWidget->addItem(imagePlaylistsItem);
   m_listWidget->addItem(musicPlaylistsItem);
   m_listWidget->addItem(videoPlaylistsItem);

   if (qt_playlist_hidden(ALL_PLAYLISTS_TOKEN))
      m_listWidget->setRowHidden(m_listWidget->row(allPlaylistsItem), true);
   if (qt_playlist_hidden(QFileInfo(settings->paths.path_content_favorites).fileName()))
      m_listWidget->setRowHidden(m_listWidget->row(favoritesPlaylistsItem), true);
   if (qt_playlist_hidden(QFileInfo(settings->paths.path_content_history).fileName()))
      m_listWidget->setRowHidden(m_listWidget->row(m_historyPlaylistsItem), true);
   if (qt_playlist_hidden(QFileInfo(settings->paths.path_content_image_history).fileName()))
      m_listWidget->setRowHidden(m_listWidget->row(imagePlaylistsItem), true);
   if (qt_playlist_hidden(QFileInfo(settings->paths.path_content_music_history).fileName()))
      m_listWidget->setRowHidden(m_listWidget->row(musicPlaylistsItem), true);
   if (qt_playlist_hidden(QFileInfo(settings->paths.path_content_video_history).fileName()))
      m_listWidget->setRowHidden(m_listWidget->row(videoPlaylistsItem), true);

   for (i = 0; i < m_playlistFiles.count(); i++)
   {
      QIcon icon;
      QString iconPath;
      QListWidgetItem   *item = NULL;
      const QString     &file = m_playlistFiles.at(i);

      /* don't show view files */
      if (file.endsWith(".lvw", Qt::CaseInsensitive))
         continue;

      QString fileDisplayName = file;
      QString        fileName = file;
      bool            hasIcon = false;

      fileDisplayName.remove(".lpl");

      iconPath                = QString(
            settings->paths.directory_assets)
         + ICON_PATH
         + fileDisplayName
         + ".png";

      hasIcon                 = QFile::exists(iconPath);

      if (hasIcon)
         icon                 = QIcon(iconPath);
      else
         icon                 = m_folderIcon;

      item                    = new QListWidgetItem(icon, fileDisplayName);
      item->setFlags(item->flags() | Qt::ItemIsEditable);
      item->setData(Qt::UserRole, playlistDir.absoluteFilePath(file));

      m_listWidget->addItem(item);

      if (qt_playlist_hidden(fileName))
      {
         int row = m_listWidget->row(item);

         if (row >= 0)
            m_listWidget->setRowHidden(row, true);
      }
   }

   if (m_listWidget->count() > 0)
   {
      firstItem = m_listWidget->item(0);

      if (firstItem)
      {
         bool            foundCurrent = false;
         bool            foundInitial = false;
         QString      initialPlaylist =
            string_is_empty(config_get_ptr()->paths.desktop_menu_initial_playlist)
            ? QString(ALL_PLAYLISTS_TOKEN)
            : QString::fromUtf8(config_get_ptr()->paths.desktop_menu_initial_playlist);
         QListWidgetItem *initialItem = NULL;

         for (i = 0; i < m_listWidget->count(); i++)
         {
            QString path;
            QListWidgetItem *item = m_listWidget->item(i);

            if (item)
            {
               path = item->data(Qt::UserRole).toString();

               if (!path.isEmpty())
               {
                  /* don't break early here since we want
                   * to make sure we've found both initial
                   * and current items if they exist */
                  if (!foundInitial && path == initialPlaylist)
                  {
                     foundInitial = true;
                     initialItem  = item;
                  }
                  if (     !foundCurrent
                        && !currentPlaylistPath.isEmpty()
                        && path == currentPlaylistPath)
                  {
                     foundCurrent = true;
                     m_listWidget->setCurrentItem(item);
                  }
               }
            }
         }

         if (!foundCurrent)
         {
            if (foundInitial && initialItem)
               m_listWidget->setCurrentItem(initialItem);
            else
            {
               /* the previous playlist must be gone now,
                * just select the first one */
               m_listWidget->setCurrentItem(firstItem);
            }
         }
      }
   }
}

QString MainWindow::getCurrentPlaylistPath()
{
   QString playlistPath;
   QListWidgetItem *playlistItem = m_listWidget->currentItem();

   if (!playlistItem)
      return playlistPath;

   playlistPath = playlistItem->data(Qt::UserRole).toString();

   return playlistPath;
}

bool MainWindow::currentPlaylistIsSpecial()
{
   QFileInfo currentPlaylistFileInfo;
   QString currentPlaylistPath;
   QString currentPlaylistDirPath;
   settings_t *settings                 = config_get_ptr();
   QDir playlistDir(settings->paths.directory_playlist);
   QString playlistDirAbsPath           = playlistDir.absolutePath();
   QListWidgetItem *currentPlaylistItem = m_listWidget->currentItem();

   if (!currentPlaylistItem)
      return false;

   currentPlaylistPath     = currentPlaylistItem->data(Qt::UserRole).toString();
   currentPlaylistFileInfo = QFileInfo(currentPlaylistPath);
   currentPlaylistDirPath  = currentPlaylistFileInfo.absoluteDir().absolutePath();

   /* Don't just compare strings in case there are
    * case differences on Windows that should be ignored. */
   if (QDir(currentPlaylistDirPath) != QDir(playlistDirAbsPath))
      return true;
   return false;
}

bool MainWindow::currentPlaylistIsAll()
{
   QListWidgetItem *currentPlaylistItem = m_listWidget->currentItem();
   if (
            currentPlaylistItem
         && currentPlaylistItem->data(Qt::UserRole).toString()
         == ALL_PLAYLISTS_TOKEN)
      return true;
   return false;
}

void MainWindow::deleteCurrentPlaylistItem()
{
   QByteArray playlistArray;
   QString playlistPath                = getCurrentPlaylistPath();
   PlaylistEntry contentEntry          = getCurrentContentEntry();
   const char *playlistData            = NULL;
   bool isAllPlaylist                  = currentPlaylistIsAll();

   if (isAllPlaylist)
      return;

   if (playlistPath.isEmpty())
      return;

   if (contentEntry.path.isEmpty())
      return;

   playlistArray = playlistPath.toUtf8();
   playlistData = playlistArray.constData();

   if (!showMessageBox(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CONFIRM_DELETE_PLAYLIST_ITEM)).arg(contentEntry.label), MainWindow::MSGBOX_TYPE_QUESTION_YESNO, Qt::ApplicationModal, false))
      return;

   companion_core_playlist_delete_entry(ui_companion_qt_core(),
         playlistData, contentEntry.index);

   reloadPlaylists();
}

QString MainWindow::getPlaylistDefaultCore(QString plName)
{
   char core_path[PATH_MAX_LENGTH];
   QByteArray plNameByteArray = plName.toUtf8();

   if (companion_core_playlist_default_core(ui_companion_qt_core(),
            plNameByteArray.constData(), core_path, sizeof(core_path)))
      return QString::fromUtf8(core_path);
   return QString();
}

void MainWindow::getPlaylistFiles()
{
   int i;
   settings_t *settings = config_get_ptr();
   QDir playlistDir(settings->paths.directory_playlist);

   m_playlistFiles = playlistDir.entryList(
         QDir::NoDotAndDotDot | QDir::Readable | QDir::Files, QDir::Name);
   for (i = m_playlistFiles.count() - 1; i >= 0; i--)
      if (m_playlistFiles.at(i).endsWith(
            FILE_PATH_LPL_EXTENSION FILE_PATH_THUMBS_EXTENSION,
            Qt::CaseInsensitive))
         m_playlistFiles.removeAt(i);
}

/* Copy the companion core's currently loaded playlist into the pending
 * contents. Everything is deep-copied into QStrings, so nothing here
 * outlives the core's playlist object. */
void PlaylistModel::appendEntriesFromCore()
{
   companion_core_t *core   = ui_companion_qt_core();
   const char *path         = companion_core_selected_playlist_path(core);
   const char *playlistName = NULL;
   size_t playlistSize      = companion_core_entry_count(core);
   size_t i;

   if (path && *path)
      playlistName = path_basename(path);

   for (i = 0; i < playlistSize; i++)
   {
      PlaylistEntry rowEntry;
      char system[NAME_MAX_LENGTH];
      const struct playlist_entry *pl_row = companion_core_entry(core, i);

      if (!pl_row || !pl_row->path || !*pl_row->path)
         continue;

      rowEntry.path     = pl_row->path;
      rowEntry.index    = (unsigned)i;

      if (!pl_row->label || !*pl_row->label)
      {
         rowEntry.label       = pl_row->path;
         rowEntry.labelNoExt  = pl_row->path;
      }
      else
      {
         rowEntry.label       = pl_row->label;
         rowEntry.labelNoExt  = pl_row->label;
      }

      if (pl_row->core_path && *pl_row->core_path)
         rowEntry.corePath    = pl_row->core_path;

      if (pl_row->core_name && *pl_row->core_name)
         rowEntry.coreName    = pl_row->core_name;

      if (pl_row->crc32 && *pl_row->crc32)
         rowEntry.crc32       = pl_row->crc32;

      if (pl_row->db_name && *pl_row->db_name)
      {
         rowEntry.dbName      = pl_row->db_name;
         rowEntry.dbName.remove(".lpl");
      }

      companion_core_entry_thumbnail_system(core, i, system, sizeof(system));
      rowEntry.thumbnailSystem = system;

      if (playlistName && *playlistName)
      {
         rowEntry.plName      = playlistName;
         rowEntry.plName.remove(".lpl");
      }

      m_pendingContents.append(rowEntry);
   }
}

/* @append: the playlists loaded before keep their thumbnail matches
 * in the core, so every one of All Playlists does. */
void PlaylistModel::startNextPendingPlaylist(bool append)
{
   while (!m_pendingPaths.isEmpty())
   {
      QByteArray pathArray = m_pendingPaths.takeFirst().toUtf8();

      /* The parse is driven from the runloop by companion_core_iterate()
       * under a time budget; onCorePlaylistChanged() fires when it is
       * done. Nothing blocks here, however large the playlist. */
      if (append
            ? companion_core_append_playlist_path(ui_companion_qt_core(),
               pathArray.constData())
            : companion_core_select_playlist_path(ui_companion_qt_core(),
               pathArray.constData()))
         return;
      /* Unreadable path: skip it and try the next one. */
   }

   /* All done: commit in a single model reset. */
   beginResetModel();
   m_contents          = m_pendingContents;
   m_pendingContents.clear();
   m_thumbnailPaths.clear();
   m_loadingPlaylists  = false;
   endResetModel();

   emit playlistsLoaded();
}

void PlaylistModel::onCorePlaylistChanged()
{
   if (!m_loadingPlaylists)
      return;
   appendEntriesFromCore();
   startNextPendingPlaylist(true);
}

bool PlaylistModel::isLoadingPlaylists() const
{
   return m_loadingPlaylists;
}

void PlaylistModel::addPlaylistItems(const QStringList &paths, bool add)
{
   if (paths.isEmpty())
      return;

   /* Restarting supersedes any load still in flight: the core aborts
    * the pending parse when a new playlist is selected, and the
    * partially collected entries are dropped. */
   m_pendingPaths     = paths;
   m_pendingContents.clear();
   m_loadingPlaylists = true;

   startNextPendingPlaylist(false);
}

void PlaylistModel::addDir(QString path, QFlags<QDir::Filter> showHidden)
{
   int i;
   QDir            dir = path;
   QStringList dirList = dir.entryList(
        QDir::NoDotAndDotDot
      | QDir::Readable
      | QDir::Files
      | showHidden,
      QDir::Name);

   if (dirList.count() == 0)
      return;

   beginResetModel();

   m_contents.clear();
   m_thumbnailPaths.clear();

   for (i = 0; i < dirList.count(); i++)
   {
      PlaylistEntry rowEntry;
      QString fileName    = dirList.at(i);
      QString filePath(
            QDir::toNativeSeparators(dir.absoluteFilePath(fileName)));
      QFileInfo fileInfo(filePath);

      rowEntry.path       = filePath;
      rowEntry.label      = filePath;
      rowEntry.labelNoExt = fileInfo.completeBaseName();
      rowEntry.dbName     = fileInfo.dir().dirName();
      rowEntry.thumbnailSystem = rowEntry.dbName;

      m_contents.append(rowEntry);
   }

   endResetModel();
}

void MainWindow::setAllPlaylistsListMaxCount(int count)
{
   if (count < 1)
      count = 0;
   m_allPlaylistsListMaxCount = count;
}

void MainWindow::setAllPlaylistsGridMaxCount(int count)
{
   if (count < 1)
      count = 0;
   m_allPlaylistsGridMaxCount = count;
}
