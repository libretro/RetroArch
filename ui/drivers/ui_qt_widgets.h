#ifndef UI_QT_WIDGETS_H
#define UI_QT_WIDGETS_H

#include <QAbstractItemView>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QIcon>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPainter>
#include <QAbstractTableModel>
#include <QButtonGroup>
#include <QTableView>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QStyledItemDelegate>
#include <QToolButton>

#include <retro_common_api.h>

#ifndef CXX_BUILD
extern "C" {
#endif

#include "../../setting_list.h"
#include "../../menu/menu_setting.h"
#include "../../menu/menu_cbs.h"
#include "../../gfx/video_shader_parse.h"
#include "../../configuration.h"
#include "../companion/companion_core.h"
#include "../companion/companion_controls.h"
#include "../companion/companion_displays.h"
#include "../companion/companion_cheats.h"

#ifndef CXX_BUILD
}
#endif

class MainWindow;
class QCloseEvent;
class QDragEnterEvent;
class QDropEvent;
class QKeyEvent;
class QLabel;
class QLayout;
class QPaintEvent;
class QAction;
class QResizeEvent;
class QMoveEvent;
class QShowEvent;
class QVBoxLayout;
class QDoubleSpinBox;
class QButtonGroup;
/* Forward decls kept unconditional so that callers holding bare
 * pointers to these (e.g. ui_qt.h's QPointer<ShaderParamsDialog>
 * member) parse cleanly when HAVE_MENU is not defined. The full
 * declarations below are gated; all use sites in ui_qt.cpp are
 * already gated as well. */
class ShaderParamsDialog;
class CheatsDialog;

/* A monochrome XMB asset tinted to the theme's text colour, as the
 * Settings list and the Shortcuts dock draw them. */
QIcon qt_monochrome_icon(const QString &path);
QIcon qt_settings_category_icon(const QString &iconName);
unsigned qt_bind_key_to_retrok(const QKeyEvent *event);

#ifdef HAVE_MENU
class QWidget;
class OptionsCategory;
class QListWidget;
class QStackedLayout;
#endif

/* Content schema describing a single playlist row. Replaces the
 * QHash<QString,QString> previously stored in PlaylistModel and
 * passed around as the playlist row payload. The field set is the
 * same keys the QHash carried; making it a struct removes a class
 * of stringly-typed lookup bugs and a lot of toUtf8/from-key
 * round trips at call sites. */
struct PlaylistEntry
{
   QString path;
   QString label;
   QString labelNoExt;
   QString corePath;
   QString coreName;
   QString crc32;
   QString dbName;
   QString thumbnailSystem; /* thumbnails/<system> folder */
   QString plName;
   QString plPath;
   unsigned index = 0;
};
Q_DECLARE_METATYPE(PlaylistEntry)

/* All of the settings widgets below take rarch_setting_t* or
 * msg_hash_enums and call menu_* APIs in their implementations,
 * so they are only meaningful when HAVE_MENU is enabled. Gating
 * the declarations here lets moc skip generating metaobject code
 * for them in --disable-menu builds (provided $(DEFINES) is passed
 * to moc, which the top-level Makefile now does). */
#ifdef HAVE_MENU

class SettingResetMenu : public QObject
{
   Q_OBJECT
public:
   SettingResetMenu(QWidget *widget, rarch_setting_t *setting,
         rarch_setting_t *second = 0, rarch_setting_t *third = 0);
   SettingResetMenu(QWidget *widget, enum companion_desktop_option option);
   void watch(QWidget *widget);
   /* The setting's name, made only when asked (the tests find widgets
    * by it); nothing is kept per widget */
   Q_INVOKABLE QString settingName() const;
signals:
   void desktopReset(int option);
   void settingReset();
   void integerReset(int value);
protected:
   bool eventFilter(QObject *watched, QEvent *event);
private slots:
   void reset();
private:
   /* the widget is the parent: not kept twice */
   QWidget *widget() const { return static_cast<QWidget*>(parent()); }
   rarch_setting_t *m_setting;
   rarch_setting_t *m_second;
   rarch_setting_t *m_third;
   int m_desktopOption;
};

class FormLayout : public QFormLayout
{
public:
   FormLayout(QWidget *parent = 0);
   using QFormLayout::addRow;
   void addRow(const QString &label, QWidget *field);
   void addRow(const QString &label, QLayout *field);
   void addSizeSpinBox(rarch_setting_t *setting, unsigned scale = 1024 * 1024);
   void addUIntColorButton(const QString &title, msg_hash_enums r, msg_hash_enums g, msg_hash_enums b);
   void addUIntSpinBox(rarch_setting_t *setting);
   void addFloatSpinBox(rarch_setting_t *setting);
   void addRefreshRateControl(rarch_setting_t *setting);
   void addCheckBox(rarch_setting_t *setting);
   void addUIntComboBox(rarch_setting_t *setting);
   bool addBindButton(rarch_setting_t *setting);
   void addFileSelector(rarch_setting_t *setting);
   void addDirectorySelector(rarch_setting_t *setting);
   void addFloatSliderAndSpinBox(rarch_setting_t *setting);
   void addUIntRadioButtons(rarch_setting_t *setting);
   void addStringComboBox(rarch_setting_t *setting);
   void addStringLineEdit(rarch_setting_t *setting);
   void addPasswordLineEdit(rarch_setting_t *setting);

   bool add(rarch_setting_t *setting)
   {
      enum ui_setting_type ui_type = ST_UI_TYPE_NONE;

      if (!setting)
         return false;

      /* These two refresh-rate rows share a float target but have distinct
       * semantics: one stages a manual value, the other applies the
       * display-reported value through its action callback. */
      if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_REFRESH_RATE)
      {
         this->addRefreshRateControl(setting);
         return true;
      }
      if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_POLLED)
         return this->addBindButton(setting);

      ui_type = (enum ui_setting_type)setting->ui_type;

      switch (ui_type)
      {
         case ST_UI_TYPE_CHECKBOX:
            this->addCheckBox(setting);
            break;
         case ST_UI_TYPE_UINT_COLOR_BUTTON:
            /* TODO/FIXME */
            break;
         case ST_UI_TYPE_UINT_SPINBOX:
            this->addUIntSpinBox(setting);
            break;
         case ST_UI_TYPE_UINT_COMBOBOX:
            this->addUIntComboBox(setting);
            break;
         case ST_UI_TYPE_UINT_RADIO_BUTTONS:
            this->addUIntRadioButtons(setting);
            break;
         case ST_UI_TYPE_FLOAT_COLOR_BUTTON:
            /* TODO/FIXME */
            break;
         case ST_UI_TYPE_FLOAT_SPINBOX:
            this->addFloatSpinBox(setting);
            break;
         case ST_UI_TYPE_FLOAT_SLIDER_AND_SPINBOX:
            this->addFloatSliderAndSpinBox(setting);
            break;
         case ST_UI_TYPE_SIZE_SPINBOX:
            this->addSizeSpinBox(setting);
            break;
         case ST_UI_TYPE_BIND_BUTTON:
            return this->addBindButton(setting);
         case ST_UI_TYPE_DIRECTORY_SELECTOR:
            this->addDirectorySelector(setting);
            break;
         case ST_UI_TYPE_FILE_SELECTOR:
            this->addFileSelector(setting);
            break;
         case ST_UI_TYPE_STRING_COMBOBOX:
            this->addStringComboBox(setting);
            break;
         case ST_UI_TYPE_STRING_LINE_EDIT:
            this->addStringLineEdit(setting);
            break;
         case ST_UI_TYPE_PASSWORD_LINE_EDIT:
            this->addPasswordLineEdit(setting);
            break;
         case ST_UI_TYPE_NONE:
         default:
            break;
      }

      return true;
   }
};

class SettingsGroup : public QGroupBox
{
   Q_OBJECT
public:
   SettingsGroup(const QString &title, QWidget *parent = 0);
   SettingsGroup(QWidget *parent = 0);
   void addWidget(QWidget *widget);
   void addRow(QString label, QWidget *widget);
   void addRow(QWidget *widget);
   void addRow(QLayout *layout);
   void addRow(QString label, QLayout *layout);
   void addUIntColorButton(const QString &title, msg_hash_enums r, msg_hash_enums g, msg_hash_enums b);

   bool add(rarch_setting_t *setting)
   {
      enum ui_setting_type ui_type = ST_UI_TYPE_NONE;

      if (!setting)
         return false;

      if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_REFRESH_RATE)
      {
         this->addRefreshRateControl(setting);
         return true;
      }
      if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_POLLED)
      {
         this->addBindButton(setting);
         return true;
      }

      ui_type = (enum ui_setting_type)setting->ui_type;

      switch (ui_type)
      {
         case ST_UI_TYPE_CHECKBOX:
            this->addCheckBox(setting);
            break;
         case ST_UI_TYPE_UINT_COLOR_BUTTON:
            /* TODO/FIXME */
            break;
         case ST_UI_TYPE_UINT_SPINBOX:
            this->addUIntSpinBox(setting);
            break;
         case ST_UI_TYPE_UINT_COMBOBOX:
            this->addUIntComboBox(setting);
            break;
         case ST_UI_TYPE_UINT_RADIO_BUTTONS:
            this->addUIntRadioButtons(setting);
            break;
         case ST_UI_TYPE_FLOAT_COLOR_BUTTON:
            /* TODO/FIXME */
            break;
         case ST_UI_TYPE_FLOAT_SPINBOX:
            this->addFloatSpinBox(setting);
            break;
         case ST_UI_TYPE_FLOAT_SLIDER_AND_SPINBOX:
            this->addFloatSliderAndSpinBox(setting);
            break;
         case ST_UI_TYPE_SIZE_SPINBOX:
            /* TODO/FIXME */
            break;
         case ST_UI_TYPE_BIND_BUTTON:
            /* TODO/FIXME - Why is the returntype void here and bool
             * for Layout? */
            this->addBindButton(setting);
            break;
         case ST_UI_TYPE_DIRECTORY_SELECTOR:
            this->addDirectorySelector(setting);
            break;
         case ST_UI_TYPE_FILE_SELECTOR:
            this->addFileSelector(setting);
            break;
         case ST_UI_TYPE_STRING_COMBOBOX:
            this->addStringComboBox(setting);
            break;
         case ST_UI_TYPE_STRING_LINE_EDIT:
            this->addStringLineEdit(setting);
            break;
         case ST_UI_TYPE_PASSWORD_LINE_EDIT:
            this->addPasswordLineEdit(setting);
            break;
         case ST_UI_TYPE_NONE:
         default:
            break;
      }

      return true;
   }

   bool add(msg_hash_enums enum_idx)
   {
      rarch_setting_t *setting     = menu_setting_find_enum(enum_idx);
      return add(setting);
   }
private:
   void addBindButton(rarch_setting_t *setting);
   void addCheckBox(rarch_setting_t *setting);
   void addUIntSpinBox(rarch_setting_t *setting);
   void addUIntComboBox(rarch_setting_t *setting);
   void addFloatSpinBox(rarch_setting_t *setting);
   void addRefreshRateControl(rarch_setting_t *setting);
   void addFileSelector(rarch_setting_t *setting);
   void addDirectorySelector(rarch_setting_t *setting);
   void addFloatSliderAndSpinBox(rarch_setting_t *setting);
   void addUIntRadioButtons(rarch_setting_t *setting);
   void addStringComboBox(rarch_setting_t *setting);
   void addStringLineEdit(rarch_setting_t *setting);
   void addPasswordLineEdit(rarch_setting_t *setting);
   FormLayout *m_layout;
};

class CheckableSettingsGroup : public SettingsGroup
{
   Q_OBJECT
public:
   CheckableSettingsGroup(rarch_setting_t *setting, QWidget *parent = 0);
   CheckableSettingsGroup(msg_hash_enums enum_idx, QWidget *parent = 0);
private slots:
   void onClicked(bool clicked);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   bool *m_value;
};

class CheckBox : public QCheckBox
{
   Q_OBJECT
public:
   CheckBox(rarch_setting_t *setting, QWidget *parent = 0);
   CheckBox(msg_hash_enums enum_idx, QWidget *parent = 0);
private slots:
   void onClicked(bool checked);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   bool *m_value;
};

class CheckableIcon : public QToolButton
{
   Q_OBJECT
public:
   CheckableIcon(rarch_setting_t *setting, const QIcon &icon, QWidget *parent = 0);
   CheckableIcon(msg_hash_enums enum_idx, const QIcon &icon, QWidget *parent = 0);
private slots:
   void onToggled(bool checked);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   bool *m_value;
};

class StringLineEdit : public QLineEdit
{
   Q_OBJECT
public:
   StringLineEdit(rarch_setting_t *setting, QWidget *parent = 0);
public slots:
   void syncValue();
private slots:
   void onEditingFinished();
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   char *m_value;
};

class PasswordLineEdit : public StringLineEdit
{
   Q_OBJECT
public:
   PasswordLineEdit(rarch_setting_t *setting, QWidget *parent = 0);
};

class StringComboBox : public QComboBox
{
   Q_OBJECT
public:
   StringComboBox(rarch_setting_t *setting, QWidget *parent = 0);
private slots:
   void onCurrentTextChanged(const QString &text);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   char *m_value;
};

class UIntComboBox : public QComboBox
{
   Q_OBJECT
public:
   UIntComboBox(rarch_setting_t *setting, QWidget *parent = 0);
   UIntComboBox(rarch_setting_t *setting, double min, double max, QWidget *parent = 0);
   UIntComboBox(msg_hash_enums enum_idx, QWidget *parent = 0);
   UIntComboBox(msg_hash_enums enum_idx, double min, double max, QWidget *parent = 0);
private slots:
   void onCurrentIndexChanged(int index);
   void paintEvent(QPaintEvent *event);
private:
   void populate(double min, double max);
   rarch_setting_t *m_setting;
   QHash<unsigned, QString> m_hash;
};

class UIntRadioButton : public QRadioButton
{
   Q_OBJECT
public:
   UIntRadioButton(const QString &text, rarch_setting_t *setting, unsigned value, QWidget *parent = 0);
   UIntRadioButton(msg_hash_enums enum_idx, unsigned value, QWidget *parent = 0);
private slots:
   void onClicked(bool);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   unsigned m_value;
};

class UIntRadioButtons : public QGroupBox
{
   Q_OBJECT
public:
   UIntRadioButtons(rarch_setting_t *setting, QWidget *parent = 0);
   UIntRadioButtons(msg_hash_enums enum_idx, QWidget *parent = 0);
signals:
   void currentUIntChanged(unsigned value);
private slots:
   void onButtonClicked(int id);
private:
   rarch_setting_t *m_setting;
   QButtonGroup *m_buttonGroup;
};

class UIntSpinBox : public QSpinBox
{
   Q_OBJECT
public:
   UIntSpinBox(rarch_setting_t *setting, QWidget *parent = 0);
   UIntSpinBox(msg_hash_enums enum_idx, QWidget *parent = 0);
private slots:
   void onValueChanged(int value);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
};

class SizeSpinBox : public QSpinBox
{
   Q_OBJECT
public:
   SizeSpinBox(rarch_setting_t *setting, unsigned scale = 1024*1024, QWidget *parent = 0);
   SizeSpinBox(msg_hash_enums enum_idx, unsigned scale = 1024 * 1024, QWidget *parent = 0);
   void syncValue();
private slots:
   void onValueChanged(int value);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   size_t *m_value;
   unsigned m_scale;
};

class IntSpinBox : public QSpinBox
{
   Q_OBJECT
public:
   IntSpinBox(rarch_setting_t *setting, QWidget *parent = 0);
private slots:
   void onValueChanged(int value);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
};

/* Manual refresh-rate editor. Values are staged locally and only applied
 * when the user presses Set; this keeps it independent from the polled-rate
 * action even though both settings reference the same float target. */
class RefreshRateControl : public QWidget
{
   Q_OBJECT
public:
   RefreshRateControl(rarch_setting_t *setting, QWidget *parent = 0);
   void resetValue();
protected:
   void paintEvent(QPaintEvent *event) override;
private:
   void syncValue();
   rarch_setting_t *m_setting;
   QSlider *m_slider;
   QDoubleSpinBox *m_spinBox;
   int m_scale;
   float m_synced;
   bool m_dirty;
};

class FloatSpinBox : public QDoubleSpinBox
{
   Q_OBJECT
public:
   FloatSpinBox(rarch_setting_t *setting, QWidget *parent = 0);
   FloatSpinBox(msg_hash_enums enum_idx, QWidget *parent = 0);
public slots:
   void syncValue();
private slots:
   void onValueChanged(double value);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   float *m_value;
   float m_synced;
   static const QRegularExpression DECIMALS_REGEX;
};

class PathButton : public QPushButton
{
   Q_OBJECT
public:
   PathButton(rarch_setting_t *setting, QWidget *parent = 0);
signals:
   void changed();
protected slots:
   virtual void onClicked(bool checked = false) { Q_UNUSED( checked); }
protected:
   QString m_filter;
   rarch_setting_t *m_setting;
   char *m_value;
   const char *m_dir;
   QString currentPath();
};

class DirectoryButton : public PathButton
{
   Q_OBJECT
public:
   DirectoryButton(rarch_setting_t *setting, QWidget *parent = 0) :
      PathButton(setting, parent) {}
private:
   void onClicked(bool checked = false);
};

class FileButton : public PathButton
{
   Q_OBJECT
public:
   FileButton(rarch_setting_t *setting, QWidget *parent = 0) :
      PathButton(setting, parent) {}
private:
   void onClicked(bool checked = false);
};

class DirectorySelector : public QHBoxLayout
{
   Q_OBJECT
public:
   DirectorySelector(rarch_setting_t *setting, QWidget *parent = 0);
private:
   StringLineEdit *m_lineEdit;
   DirectoryButton *m_button;
};

class FileSelector : public QHBoxLayout
{
   Q_OBJECT
public:
   FileSelector(rarch_setting_t *setting, QWidget *parent = 0);
private:
   StringLineEdit *m_lineEdit;
   FileButton *m_button;
};

class FloatSlider : public QSlider
{
   Q_OBJECT
public:
   FloatSlider(rarch_setting_t *setting, QWidget *parent = 0);
public slots:
   void syncValue();
private slots:
   void onValueChanged(int value);
   void paintEvent(QPaintEvent *event);
private:
   rarch_setting_t *m_setting;
   float *m_value;
   QRegularExpression m_decimalsRegEx;
   unsigned int m_precision;
   float m_synced;
};

class FloatSliderAndSpinBox : public QHBoxLayout
{
   Q_OBJECT
public:
   FloatSliderAndSpinBox(rarch_setting_t *setting, QWidget *parent = 0);
   FloatSliderAndSpinBox(msg_hash_enums enum_idx, QWidget *parent = 0);
private slots:
   void onSliderValueChanged(int value);
   void onSpinBoxValueChanged(double value);
private:
   FloatSlider *m_slider;
   FloatSpinBox *m_spinBox;
};

/* A bind: clicked, the menu captures it, and the keys pressed here
 * meanwhile are handed to that capture. */
class BindButton : public QPushButton
{
   Q_OBJECT
public:
   BindButton(rarch_setting_t *setting, QWidget *parent = 0);
   BindButton(msg_hash_enums enum_idx, QWidget *parent = 0);
   ~BindButton();
   /* Once a frame: ends the capture under way once the menu has. */
   static void captureIterate(void);
   static bool captureActive(void) { return s_capture != NULL; }
public slots:
   void setDefault(void);
   void clear(void);
   void refresh(void);
protected:
   bool event(QEvent *event);
private slots:
   void onClicked(bool checked);
private:
   void captureEnd(void);
   rarch_setting_t *m_setting;
   /* the button capturing, frames waited for the menu to start it,
    * whether it has, and whether the click opened the menu for it */
   static BindButton *s_capture;
   static unsigned s_captureWait;
   static bool s_captureSeen;
   static bool s_captureMenu;
};

/* A display's own settings: which display, then companion_displays_rows() */
class DisplayPageGroup : public SettingsGroup
{
   Q_OBJECT
public:
   DisplayPageGroup(const QString &title, enum companion_displays_page page,
         QWidget *parent = 0);
   ~DisplayPageGroup();
   /* Once a frame, for the groups and the button on screen */
   static void iterate(void);
private slots:
   void onDisplayPicked(int index);
   void onClear(void);
private:
   void load(void);
   enum companion_displays_page m_page;
   companion_displays_t m_displays;
   QComboBox *m_display;
   SettingsGroup *m_rows;
   QPushButton *m_clear; /* NULL where the menu's page has none */
   static DisplayPageGroup *s_groups[COMPANION_DISPLAYS_PAGES];
};

/* Saves or removes the running game's own layouts, as it stands */
class GameLayoutsButton : public QPushButton
{
   Q_OBJECT
public:
   GameLayoutsButton(QWidget *parent = 0);
   ~GameLayoutsButton();
   void load(void);
   static GameLayoutsButton *s_button;
private slots:
   void onClicked(void);
private:
   enum msg_hash_enums m_label;
};

/* The rows of a menu list, built again when the list has others */
class LiveRows : public QWidget
{
public:
   LiveRows(enum menu_displaylist_ctl_state list,
         const enum msg_hash_enums *skip, size_t skip_count,
         const enum msg_hash_enums *only, size_t only_count,
         QWidget *parent = 0);
   ~LiveRows();
   bool empty(void) const;
   /* Once a frame, for the rows on screen */
   static void iterate(void);
private:
   void load(void);
   enum menu_displaylist_ctl_state m_list;
   QVector<enum msg_hash_enums> m_skip;
   QVector<enum msg_hash_enums> m_only;
   uint32_t m_generation;
   uint32_t m_stamp;
   SettingsGroup *m_rows;
   static QList<LiveRows*> s_live;
};

class ColorButton : public QToolButton
{
   Q_OBJECT
public:
   ColorButton(rarch_setting_t *red, rarch_setting_t *green, rarch_setting_t *blue, QWidget *parent = 0);
   ColorButton(msg_hash_enums red, msg_hash_enums green, msg_hash_enums blue, QWidget *parent = 0);
public slots:
   void syncColor();
protected slots:
   virtual void onColorChanged(const QColor& color) { (void)(color); }
protected:
   virtual QColor color() { return QColor(); }
   void paintEvent(QPaintEvent *event);

   rarch_setting_t *m_red, *m_green, *m_blue;
   QColorDialog *m_dialog;
};

class UIntColorButton : public ColorButton
{
   Q_OBJECT
public:
   UIntColorButton(msg_hash_enums red, msg_hash_enums green, msg_hash_enums blue, QWidget *parent = 0);
   UIntColorButton(rarch_setting_t *red, rarch_setting_t *green, rarch_setting_t *blue, QWidget *parent = 0);
protected slots:
   void onColorChanged(const QColor& color);
protected:
   QColor color();
};

class FloatColorButton : public ColorButton
{
   Q_OBJECT
public:
   explicit FloatColorButton(msg_hash_enums red, msg_hash_enums green, msg_hash_enums blue, QWidget *parent = 0);
protected slots:
   void onColorChanged(const QColor& color);
protected:
   QColor color();
};

#endif /* HAVE_MENU - settings widgets block */

class FileDropWidget : public QStackedWidget
{
   Q_OBJECT
public:
   FileDropWidget(QWidget *parent = 0);
signals:
   void filesDropped(QStringList files);
   void enterPressed();
   void deletePressed();
protected:
   void dragEnterEvent(QDragEnterEvent *event);
   void dragMoveEvent(QDragMoveEvent *event);
   void dropEvent(QDropEvent *event);
   void keyPressEvent(QKeyEvent *event);
   void paintEvent(QPaintEvent *event);
};

#define DEFAULT_GRID_ITEM_MARGIN 11
#define DEFAULT_GRID_ITEM_THUMBNAIL_ALIGNMENT "bottom"
#define DEFAULT_GRID_SPACING 7
#define DEFAULT_GRID_LAYOUT "centered"

class GridItem;

class ThumbnailDelegate : public QStyledItemDelegate
{
   Q_OBJECT

public:
   ThumbnailDelegate(const GridItem &gridItem, QObject* parent = 0);
   void paint(QPainter* painter, const QStyleOptionViewItem &option, const QModelIndex& index) const;

private:
   const GridItem &m_style;
};

class GridView : public QAbstractItemView
{
   Q_OBJECT

   Q_PROPERTY(QString layout READ getLayout WRITE setLayout DESIGNABLE true SCRIPTABLE true)
   Q_PROPERTY(int spacing READ getSpacing WRITE setSpacing DESIGNABLE true SCRIPTABLE true)

public:
   enum ViewMode
   {
      Simple,
      Centered,
      Anchored
   };

   GridView(QWidget *parent = 0);
   ~GridView() {}

   QModelIndex indexAt(const QPoint &point_) const;
   QVector<QModelIndex> visibleIndexes() const;
   QRect visualRect(const QModelIndex &index) const;
   void setModel(QAbstractItemModel *model);
   void scrollTo(const QModelIndex &index, QAbstractItemView::ScrollHint);
   void setGridSize(const int newSize);
   void setviewMode(ViewMode mode);
   QString getLayout() const;
   void setLayout(QString layout);
   int getSpacing() const;
   void setSpacing(const int spacing);

signals:
   void visibleItemsChangedMaybe() const;

protected slots:
   void dataChanged(const QModelIndex &topLeft, const QModelIndex &bottomRight, const QVector<int> &roles = QVector<int>());
   void rowsInserted(const QModelIndex &parent, int start, int end);
   void rowsRemoved(const QModelIndex &parent, int start, int end);
   void updateGeometries();
   void reset();

protected:
   QModelIndex moveCursor(QAbstractItemView::CursorAction cursorAction, Qt::KeyboardModifiers modifiers);
   QRegion visualRegionForSelection(const QItemSelection &selection) const;
   bool isIndexHidden(const QModelIndex&) const { return false; }
   int horizontalOffset() const;
   int verticalOffset() const;
   void scrollContentsBy(int dx, int dy);
   void setSelection(const QRect &rect, QFlags<QItemSelectionModel::SelectionFlag> flags);
   void paintEvent(QPaintEvent*);
   void resizeEvent(QResizeEvent*);
   void showEvent(QShowEvent*);

private:
   QRectF viewportRectForRow(int row) const;
   void calculateRectsIfNecessary() const;
   void refresh();

   int m_size = 255;
public:
   int gridSize() const { return m_size; }
private:
   int m_spacing = DEFAULT_GRID_SPACING;
   QVector<QModelIndex> m_visibleIndexes;
   ViewMode m_viewMode = Centered;
   mutable int m_idealHeight;
   mutable QHash<int, QRectF> m_rectForRow;
   mutable bool m_hashIsDirty;
};

class CoreInfoDialog : public QDialog
{
   Q_OBJECT
public:
   CoreInfoDialog(MainWindow *mainwindow, QWidget *parent = 0);
public slots:
   void showCoreInfo();
private:
   QFormLayout *m_formLayout;
   MainWindow *m_mainwindow;
};

/* Controller Shortcuts: the hotkeys list's combinations and macros as
 * rows of text, from the shared companion core
 * (companion_core_shortcut_*). */
class QTableWidget;
class QLineEdit;
class QLabel;
class ShortcutsDialog : public QDialog
{
   Q_OBJECT
public:
   ShortcutsDialog(QWidget *parent = 0);
public slots:
   void showDialog();
private slots:
   void onRowChanged();
   void onApply();
private:
   void fill(int keep);
   QTableWidget *m_table;
   QLabel *m_help;
   QLineEdit *m_edit;
};

/* The loaded core's controls, as the Quick Menu's Port Controls has
 * them: a port's mapped port, device type and analog to digital mode,
 * then the inputs, each set by pressing the controller button for it
 * (a keyboard device's by picking its key), and the remap files. */
class ControlsDialog : public QDialog
{
   Q_OBJECT
public:
   ControlsDialog(QWidget *parent = 0);
   ~ControlsDialog();
   /* Once a frame: the capture of a controller button under way. */
   static void detectIterate(void);
   static bool detectActive(void) { return s_detect != NULL; }
public slots:
   void reload();
   /* On show: the rows kept and their binds brought up to date when the
    * core, port, device and descriptions are as built; rebuilt if not */
   void refresh();
   void onPortChanged(int index);
   void onMappedPortChanged(int index);
   void onDeviceChanged(int index);
   void onDetectClicked();
   void onClearClicked();
   void onDefaultClicked();
   void onSettingsClicked();
   void onActionsAboutToShow();
   void onActionTriggered(QAction *action);
protected:
   void hideEvent(QHideEvent *event);
   void changeEvent(QEvent *event);
   void showEvent(QShowEvent *event);
   void resizeEvent(QResizeEvent *event);
   void moveEvent(QMoveEvent *event);
private:
   void buildLayout();
   void refreshRows();
   void buildSettingsPage(QVBoxLayout *layout);
   void stopDetection();
   static ControlsDialog *s_detect;
   QScrollArea *m_scrollArea;
   /* the shared logic's state: the port, the page, the input being
    * set and what the rows were built for */
   companion_controls_t m_controls;
   /* the active remap file's line, and the button waiting for a press */
   QPointer<QLabel> m_remapLabel;
   QPointer<QPushButton> m_detectButton;
   /* sized to what it shows once, the first time it is opened */
   bool m_sized;
};

class CoreOptionsDialog : public QDialog
{
   Q_OBJECT
public:
   CoreOptionsDialog(QWidget *parent = 0);
   ~CoreOptionsDialog();
signals:
   void closed();
   void resized(QSize size);
public slots:
   void reload();
   void syncOptions();
   /* On show: the widgets kept and brought up to date when what they
    * show is the same (same option layout, same override files);
    * rebuilt only when it is not */
   void refresh();
private slots:
   void clearLayout();
   void buildLayout();
   void onCoreOptionComboBoxCurrentIndexChanged(int index);
   void onCoreOptionResetClicked();
   void onCategoryToggled(bool on);
   void onActionsAboutToShow();
   void onActionTriggered(QAction *action);
private:
   void addOptionRow(QFormLayout *form, const companion_option_row_t *row);
   void buildLayoutWith(const companion_option_extras_t *ex, uint32_t extras);
   void syncOptionsWith(const companion_option_extras_t *ex, uint32_t extras);
   QPointer<QVBoxLayout> m_layout;
   QPointer<QScrollArea> m_scrollArea;
   QPointer<QLabel> m_optionsFile;
   QPointer<QLabel> m_overrideFile;
   unsigned m_serial;
   /* what the last build showed beyond the options: the action rows'
    * presence and the override files in effect, hashed */
   uint32_t m_buildExtrasHash;
   bool m_layoutBuilt;
protected:
   void closeEvent(QCloseEvent *event);
   void showEvent(QShowEvent *event);
   void moveEvent(QMoveEvent *event);
   void resizeEvent(QResizeEvent *event);
   void paintEvent(QPaintEvent *event);
};

/* Shader-preset editor. Implementation lives behind both HAVE_MENU
 * and HAVE_CG/GLSL/SLANG/HLSL in the .cpp; gate the declarations to
 * match so moc does not emit metaobject code for a class that has
 * no defined methods. Forward declarations above keep external
 * pointer-typed members valid.
 *
 * The shader-preset editor also needs a shader stack: its definitions
 * in ui_qt_widgets.cpp are under the same test, and so must this
 * declaration be, or moc emits metaobject code that references methods
 * no translation unit defines (a Qt build with no OpenGL/Vulkan dev
 * packages - the CI Qt companion job - failed to link this way). */
#if defined(HAVE_MENU) && (defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL))

class ShaderParamsDialog : public QDialog
{
   Q_OBJECT
public:
   ShaderParamsDialog(QWidget *parent = 0);
   ~ShaderParamsDialog();
signals:
   void closed();
   void resized(QSize size);
public slots:
   void reload();
   /* On show: the widgets kept and their values brought up to date when
    * the shader's structure is as built; rebuilt only when it is not */
   void refresh();
private slots:
   void onShaderParamCheckBoxClicked();
   void onShaderParamSliderValueChanged(int value);
   void onShaderParamSpinBoxValueChanged(int value);
   void onShaderParamDoubleSpinBoxValueChanged(double value);
   void onFilterComboBoxIndexChanged(int index);
   void onGroupBoxContextMenuRequested(const QPoint &pos);
   void onShaderParamResetClicked();
   void onScaleComboBoxIndexChanged(int index);
   void onShaderPassMoveDownClicked();
   void onShaderPassMoveUpClicked();
   void onShaderResetPass(int pass);
   void onShaderResetAllPasses();
   void onShaderRemovePass(int pass);
   void onShaderRemoveAllPassesClicked();
   void onShaderRemovePassClicked();
   void onSimResResetClicked();
   void onSimResSetClicked();
   void onShaderLoadPresetTriggered(QAction *action);
   void onShaderAddPassClicked();
   void onShaderApplyClicked();
   void onActionsAboutToShow();
   void onActionTriggered(QAction *action);
   void clearLayout();
   void buildLayout();
   void onReloadDue();
private:
   void addShaderParam(struct video_shader_parameter *param, QFormLayout *form);
   void getShaders(struct video_shader **menu_shader, struct video_shader **video_shader);

   QPointer<QVBoxLayout> m_layout;
   QPointer<QScrollArea> m_scrollArea;
   /* Simulated Input Resolution: nothing applies until Set */
   QPointer<QSpinBox> m_simResWidth;
   QPointer<QSpinBox> m_simResHeight;
   bool m_reloadDue;
   bool m_layoutBuilt;
   /* the structure the widgets show (see structureHash) */
   uint32_t m_builtStructure;
   uint32_t structureHash();
   void syncValues();
protected:
   void closeEvent(QCloseEvent *event);
   void showEvent(QShowEvent *event);
   void moveEvent(QMoveEvent *event);
   void resizeEvent(QResizeEvent *event);
   void paintEvent(QPaintEvent *event);
};

#endif /* HAVE_MENU + shader stack - shader-preset editor */

#ifdef HAVE_CHEATS
/* A table over companion_cheats.h: the rows of its view, or the
 * matches of the search, read as they are drawn */
class CheatsModel : public QAbstractTableModel
{
   Q_OBJECT
public:
   CheatsModel(bool matches, QObject *parent = 0);
   int rowCount(const QModelIndex &parent = QModelIndex()) const;
   int columnCount(const QModelIndex &parent = QModelIndex()) const;
   QVariant data(const QModelIndex &index, int role) const;
   QVariant headerData(int section, Qt::Orientation o, int role) const;
   bool setData(const QModelIndex &index, const QVariant &value, int role);
   Qt::ItemFlags flags(const QModelIndex &index) const;
   Qt::DropActions supportedDropActions() const;
   QStringList mimeTypes() const;
   QMimeData *mimeData(const QModelIndexList &indexes) const;
   bool dropMimeData(const QMimeData *data, Qt::DropAction action,
         int row, int column, const QModelIndex &parent);
   void reload();
private:
   bool m_matches;
};

class CheatsDelegate;

/* The Cheats window: companion_cheats.h drawn, as Win32 and Cocoa do */
class CheatsDialog : public QDialog
{
   Q_OBJECT
public:
   CheatsDialog(QWidget *parent = 0);
signals:
   void closed();
public slots:
   void refresh();
   void cheatsChanged(unsigned what);
private slots:
   void onFilterChanged();
   void onManage(QAction *action);
   void onRowMenu(const QPoint &pos);
   void onRowAction(QAction *action);
   void onButton();
   void onSelection();
   void onFlag(bool on);
   void onSearchToggled();
   void onFieldText();
   void onFieldChoice(int index);
   void onFieldBool(bool on);
   void buildEditor();
   void onSearchRun();
   void onSearchReset();
   void onSearchSize(int size);
   void onSearchLabels();
   void onMatchesMenu(const QPoint &pos);
private:
   int selectedCheat() const;
   void act(int what, int cheat);
   void editCheat(int cheat);
   void fillMatches();
   void matchesEach(bool add);
   void fieldDone(QObject *control);
   CheatsModel *m_list;
   CheatsDelegate *m_delegate;
   CheatsModel *m_matches;
   QPointer<QTableView> m_listView;
   QPointer<QTableView> m_matchView;
   QPointer<QStackedWidget> m_pages;
   QPointer<QDialog> m_editor;
   QPointer<QLabel> m_file;
   QPointer<QLabel> m_count;
   QPointer<QLineEdit> m_filter;
   QPointer<QLineEdit> m_value;
   QPointer<QPushButton> m_searchButton;
   QPointer<QPushButton> m_run;
   QPointer<QPushButton> m_add;
   QPointer<QButtonGroup> m_compare;
   QPointer<QButtonGroup> m_sizes;
   QPushButton *m_buttons[4]; /* edit, reset, up, down */
   QCheckBox *m_flags[4];     /* after load, after toggle, big endian, hex */
   size_t m_editing;
protected:
   bool eventFilter(QObject *obj, QEvent *event);
   void closeEvent(QCloseEvent *event);
   void showEvent(QShowEvent *event);
   void moveEvent(QMoveEvent *event);
   void resizeEvent(QResizeEvent *event);
};
#endif

class ViewOptionsWidget : public QWidget
{
   Q_OBJECT
public:
   ViewOptionsWidget(MainWindow *mainwindow, QWidget *parent = 0);
public slots:
   void onAccepted();
   void onRejected();
   void loadViewOptions();
   void saveViewOptions();
private slots:
   void onThemeComboBoxIndexChanged(int index);
   void onHighlightColorChoose();
   void onQuickMenuOpacitySliderChanged(int value);
   void onQuickMenuOpacityChanged(double value);
#ifdef HAVE_MENU
   void onToggleCycleChanged(bool checked);
   void onDesktopSettingReset(int option);
#endif
private:
   void showOrHideHighlightColor();

   MainWindow *m_mainwindow;
   QCheckBox *m_saveGeometryCheckBox;
   QCheckBox *m_saveLastTabCheckBox;
   QCheckBox *m_toggleCycleCheckBox;
   QSlider *m_quickMenuOpacitySlider;
   QDoubleSpinBox *m_quickMenuOpacitySpinBox;
   QCheckBox *m_saveDockPositionsCheckBox;
   QCheckBox *m_showHiddenFilesCheckBox;
   QComboBox *m_themeComboBox;
   QSpinBox *m_thumbnailCacheSpinBox;
   QSpinBox *m_thumbnailDropSizeSpinBox;
   QComboBox *m_startupPlaylistComboBox;
   QPushButton *m_highlightColorPushButton;
   QColor m_highlightColor;
   bool m_highlightColorDefault;
   QLabel *m_highlightColorLabel;
   QString m_customThemePath;
   QCheckBox *m_suggestLoadedCoreFirstCheckBox;
   QSpinBox *m_allPlaylistsListMaxCountSpinBox;
   QSpinBox *m_allPlaylistsGridMaxCountSpinBox;
};

class ViewOptionsDialog : public QDialog
{
   Q_OBJECT
public:
   ViewOptionsDialog(MainWindow *window, QWidget *parent = 0);
#ifdef HAVE_MENU
   void repaintIcons();
#endif
public slots:
   void showDialog();
   void hideDialog();
#ifdef HAVE_MENU
   QListWidget *categoryListWidget() const;
   QWidget *categoryPagesWidget() const;
   void loadCategory(int index);
   void applyCurrentCategory();
   QString shortcutId(int categoryIndex, int pageIndex) const;
   QString shortcutLabel(const QString &id) const;
   QIcon shortcutIcon(const QString &id) const;
   void activateShortcut(const QString &id);
signals:
   void pinShortcutRequested(const QString &id);
private slots:
   void onCategoryContextMenuRequested(const QPoint &pos);
#endif
private slots:
   void onRejected();
protected:
   /* The dialog's own geometry rides in desktop_menu_options_window
    * ("x,y,w,h"), kept live like the main window's, when Remember Window
    * Geometry is on. */
   void resizeEvent(QResizeEvent *event);
   void moveEvent(QMoveEvent *event);
private:
   void persistGeometry();
   void restoreGeometry();
#ifdef HAVE_MENU
   void addCategory(QWidget *widget, QString name, QString icon);
   void addCategory(OptionsCategory *category);
   QVector<OptionsCategory*> m_categoryList;
   QListWidget *m_optionsList;
   QStackedLayout *m_optionsStack;
   QWidget *m_categoryPagesWidget;
   QLabel *m_headerLabel;
   int m_currentCategoryIndex;
#else
   ViewOptionsWidget *m_viewOptionsWidget;
#endif
};

class PlaylistEntryDialog : public QDialog
{
   Q_OBJECT
public:
   PlaylistEntryDialog(MainWindow *mainwindow, QWidget *parent = 0);
   const QHash<QString, QString> getSelectedCore();
   const QString getSelectedDatabase();
   const QString getSelectedName();
   const QString getSelectedPath();
   const QStringList getSelectedExtensions();
   bool filterInArchive();
   bool nameFieldEnabled();
   void setEntryValues(const PlaylistEntry &entry);
public slots:
   bool showDialog(const PlaylistEntry &entry = PlaylistEntry());
   void hideDialog();
   void onAccepted();
   void onRejected();
private slots:
   void onPathClicked();
private:
   void loadPlaylistOptions();

   MainWindow *m_mainwindow;
   QLineEdit *m_nameLineEdit;
   QLineEdit *m_pathLineEdit;
   QLineEdit *m_extensionsLineEdit;
   QComboBox *m_coreComboBox;
   QComboBox *m_databaseComboBox;
   QCheckBox *m_extensionArchiveCheckBox;
};

/* Options dialog category/page hierarchy. Every widget() implementation
 * builds a tree of the settings widgets above and calls menu_*
 * functions, so this whole hierarchy is HAVE_MENU-only. */
#ifdef HAVE_MENU

class OptionsPage : public QObject
{
   Q_OBJECT

public:
   OptionsPage(QObject *parent = nullptr)
      : QObject(parent)
   {
   }

   QString displayName() const
   {
      return m_displayName;
   }

   virtual QWidget *widget() = 0;
   virtual void load() {}
   virtual void apply() {}

protected:
   void setDisplayName(msg_hash_enums name)
   {
      m_displayName = msg_hash_to_str(name);
   }

   void setDisplayName(const QString& name)
   {
      m_displayName = name;
   }

   QString m_displayName = "General";
};

/* SimplePage:
 *   Trivial OptionsPage subclass whose widget() is a one-shot
 *   create_widget(displaylist) call. Consolidates ~11 near-identical
 *   leaf Page classes that only differ in display name and displaylist
 *   enum. Use this for any page that does not need custom layout,
 *   custom slots, or its own load()/apply(). */
class SimplePage : public OptionsPage
{
   Q_OBJECT
public:
   SimplePage(enum menu_displaylist_ctl_state state,
         QObject *parent = nullptr)
      : OptionsPage(parent), m_state(state) {}
   SimplePage(enum menu_displaylist_ctl_state state,
         msg_hash_enums name,
         QObject *parent = nullptr)
      : OptionsPage(parent), m_state(state) { setDisplayName(name); }
   QWidget *widget(); /* defined inline at end of header, after create_widget() */
private:
   enum menu_displaylist_ctl_state m_state;
};

class OptionsCategory : public QObject
{
   Q_OBJECT
public:
   OptionsCategory(QObject *parent = nullptr) : QObject(parent) {}
   OptionsCategory(MainWindow *mainwindow, QObject *parent = nullptr) : QObject(parent) {}
   virtual QVector<OptionsPage*> pages() = 0;
   QString displayName() const { return m_displayName; }
   QString categoryIconName() const { return m_categoryIconName; }
   virtual void load()
   {
      size_t i;
      size_t _len = m_pages.size();
      for (i = 0; i < _len; i++)
         m_pages.at(i)->load();
   }
   virtual void apply()
   {
      size_t i;
      size_t _len = m_pages.size();
      for (i = 0; i < _len; i++)
         m_pages.at(i)->apply();
   }
protected:
   void setDisplayName(msg_hash_enums name) { m_displayName = msg_hash_to_str(name); }
   void setCategoryIcon(const QString &categoryIconName) { m_categoryIconName = categoryIconName; }
   QString m_displayName;
   QString m_categoryIconName = "setting";
   QVector<OptionsPage*> m_pages;
};

/***********************************************************
   Drivers
************************************************************/
class DriversCategory : public OptionsCategory
{
public:
   DriversCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class DriversPage : public OptionsPage
{
   Q_OBJECT
public:
   DriversPage(QObject *parent = nullptr);
   QWidget *widget();
};

/***********************************************************
   AI Service
************************************************************/
class AIServiceCategory : public OptionsCategory
{
public:
   AIServiceCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

/************************************************************
   Video
************************************************************/
class VideoCategory : public OptionsCategory
{
public:
   VideoCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class AspectRatioRadioButton : public QRadioButton
{
   Q_OBJECT
public:
   AspectRatioRadioButton(unsigned min, unsigned max, QWidget *parent = 0);
private:
   unsigned m_min;
   unsigned m_max;
};

class AspectRatioGroup : public SettingsGroup
{
   Q_OBJECT
public:
   AspectRatioGroup(const QString &title, QWidget *parent = 0);
private slots:
   void paintEvent(QPaintEvent *event);
   void onAspectRadioToggled(bool checked);
   void onAspectRadioClicked(bool checked);
private:
   AspectRatioRadioButton *m_radioButton;
   UIntComboBox *m_comboBox;
};

class VideoPage : public OptionsPage
{
   Q_OBJECT
public:
   VideoPage(QObject *parent = nullptr);
   QWidget *widget();
private slots:
   void onResolutionComboIndexChanged(const QString& value);
   void onResolutionComboIndexChanged(int index);
   void onCrtSuperResolutionComboIndexChanged(int index);
private:
   QComboBox *m_resolutionCombo;
   QComboBox *m_crtSuperResolutionCombo;
};

/************************************************************
   Audio
************************************************************/
class AudioCategory : public OptionsCategory
{
public:
   AudioCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class AudioPage : public OptionsPage
{
   Q_OBJECT
public:
   AudioPage(QObject *parent = nullptr);
   QWidget *widget();
};

/************************************************************
   Input
************************************************************/
class InputCategory : public OptionsCategory
{
public:
   InputCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class InputPage : public OptionsPage
{
   Q_OBJECT
public:
   InputPage(QObject *parent = nullptr);
   QWidget *widget();
};

class HotkeyBindsPage : public OptionsPage
{
   Q_OBJECT
public:
   HotkeyBindsPage(QObject *parent = nullptr);
   QWidget *widget();
};

class UserBindsPage : public OptionsPage
{
   Q_OBJECT
public:
   UserBindsPage(QObject *parent = nullptr);
   QWidget *widget();
};

/************************************************************
   Latency
************************************************************/
class LatencyCategory : public OptionsCategory
{
public:
   LatencyCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class LatencyPage : public OptionsPage
{
   Q_OBJECT
public:
   LatencyPage(QObject *parent = nullptr);
   QWidget *widget();
};

/************************************************************
   Core
************************************************************/
class CoreCategory : public OptionsCategory
{
public:
   CoreCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

/************************************************************
   Configuration
************************************************************/
class ConfigurationCategory : public OptionsCategory
{
public:
   ConfigurationCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

/************************************************************
   Saving
************************************************************/
class SavingCategory : public OptionsCategory
{
public:
   SavingCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class SavingPage : public OptionsPage
{
   Q_OBJECT
public:
   SavingPage(QObject *parent = nullptr);
   QWidget *widget();
};

/************************************************************
   Logging
************************************************************/
class LoggingCategory : public OptionsCategory
{
public:
   LoggingCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

/************************************************************
   Frame Throttle
************************************************************/
class FrameThrottleCategory : public OptionsCategory
{
public:
   FrameThrottleCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

/************************************************************
   Recording
************************************************************/
class RecordingCategory : public OptionsCategory
{
public:
   RecordingCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class RecordingPage : public OptionsPage
{
   Q_OBJECT
public:
   RecordingPage(QObject *parent = nullptr);
   QWidget *widget();
};

/************************************************************
   User Interface
************************************************************/
class UserInterfaceCategory : public OptionsCategory
{
public:
   UserInterfaceCategory(QWidget *parent);
   UserInterfaceCategory(MainWindow *mainwindow, QWidget *parent);
   QVector<OptionsPage*> pages();
private:
   MainWindow *m_mainwindow;
};

class UserInterfacePage : public OptionsPage
{
   Q_OBJECT
public:
   UserInterfacePage(QObject *parent = nullptr);
   QWidget *widget();
};

class ViewsPage : public OptionsPage
{
   Q_OBJECT
public:
   ViewsPage(QObject *parent = nullptr);
   QWidget *widget();
};

class AppearancePage : public OptionsPage
{
   Q_OBJECT
public:
   AppearancePage(QObject *parent = nullptr);
   QWidget *widget();
};

class DesktopMenuPage : public OptionsPage
{
   Q_OBJECT
public:
   DesktopMenuPage(MainWindow *mainwindow, QObject *parent = nullptr);
   QWidget *widget();
   void load();
   void apply();
private:
   ViewOptionsWidget *m_widget;
};

/************************************************************
   Onscreen Display
************************************************************/
class OnscreenDisplayCategory : public OptionsCategory
{
public:
   OnscreenDisplayCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class OverlayPage : public OptionsPage
{
   Q_OBJECT
public:
   OverlayPage(QObject *parent = nullptr);
   QWidget *widget();
};

class NotificationsPage : public OptionsPage
{
   Q_OBJECT
public:
   NotificationsPage(QObject *parent = nullptr);
   QWidget *widget();
};

/************************************************************
   Achievements
************************************************************/
class AchievementsCategory : public OptionsCategory
{
public:
   AchievementsCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class AchievementsPage : public OptionsPage
{
   Q_OBJECT
public:
   AchievementsPage(QObject *parent = nullptr);
   QWidget *widget();
private slots:
   void onAchievementEnabledChanged(int);
private:
   SettingsGroup* m_generalGroup;
   SettingsGroup* m_appearanceGroup;
   SettingsGroup* m_visibilityGroup;
};

/************************************************************
   Network
************************************************************/
class NetworkCategory : public OptionsCategory
{
public:
   NetworkCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class NetplayPage : public OptionsPage
{
   Q_OBJECT
public:
   NetplayPage(QObject *parent = nullptr);
   QWidget *widget();
private slots:
   void onRadioButtonClicked(int);
   void onMitmReset();
private:
   QGroupBox* createMitmServerGroup();
   QButtonGroup *m_mitmButtons;
};

/************************************************************
   Playlists
************************************************************/
class PlaylistsCategory : public OptionsCategory
{
public:
   PlaylistsCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class PlaylistsPage : public OptionsPage
{
   Q_OBJECT
public:
   PlaylistsPage(QObject *parent = nullptr);
   QWidget *widget();
};

class AccountsPage : public OptionsPage
{
   Q_OBJECT
public:
   AccountsPage(QObject *parent = nullptr);
   QWidget *widget();
};

/************************************************************
   User
************************************************************/
class UserCategory : public OptionsCategory
{
public:
   UserCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

class UserPage : public OptionsPage
{
   Q_OBJECT
public:
   UserPage(QObject *parent = nullptr);
   QWidget *widget();
};

/************************************************************
   Directory
************************************************************/
class DirectoryCategory : public OptionsCategory
{
public:
   DirectoryCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
};

/************************************************************
   Information
************************************************************/
class InformationPage;

class InformationCategory : public OptionsCategory
{
public:
   InformationCategory(QWidget *parent);
   QVector<OptionsPage*> pages();
   void load();

private:
   InformationPage *m_page;
};

class InformationPage : public OptionsPage
{
public:
   InformationPage(QObject *parent = nullptr);
   QWidget *widget();
   void load();

private:
   QWidget *m_widget;
   QGroupBox *m_systemGroup;
   QGroupBox *m_aboutGroup;
   QGroupBox *m_displayGroup;
   QGroupBox *m_inputGroup;
   QGroupBox *m_networkGroup;
};

static inline QWidget *create_widget(enum menu_displaylist_ctl_state name)
{
   unsigned i;
   QWidget             *widget = new QWidget;
   FormLayout          *layout = new FormLayout;
   menu_rows_t           *list = (menu_rows_t*)calloc(1, sizeof(*list));
   settings_t *settings        = config_get_ptr();

   menu_displaylist_build_list(list, settings, name, true);

   for (i = 0; i < list->size; i++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
         menu_rows_get_actiondata_at_offset(list, i);

      layout->add(menu_setting_find_enum(static_cast<msg_hash_enums>(cbs->enum_idx)));
   }

   menu_rows_free(list);

   widget->setLayout(layout);

   return widget;
}

inline QWidget *SimplePage::widget()
{
   return create_widget(m_state);
}

#endif /* HAVE_MENU - options dialog hierarchy */

#endif
