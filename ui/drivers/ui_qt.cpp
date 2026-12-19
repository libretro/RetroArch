/* RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
 *
 * RetroArch is free software: you can redistribute it and/or modify it under the terms
 * of the GNU General Public License as published by the Free Software Found-
 * ation, either version 3 of the License, or (at your option) any later version.
 *
 * RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 * PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with RetroArch.
 * If not, see <http://www.gnu.org/licenses/>.
 */

#define WIN32_LEAN_AND_MEAN
#include <QApplication>
#include <QAbstractEventDispatcher>
#include <QtWidgets>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QMessageBox>
#include <QtCore/QString>
#include <QtGlobal>
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <QDesktopWidget>
#endif
#include <QCloseEvent>
#include <QResizeEvent>
#include <QStyle>
#include <QSettings>
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QTimer>
#include <QLabel>
#include <QFileDialog>
#include <QFileSystemModel>
#include <QListWidgetItem>
#include <QTableWidgetItem>
#include <QHash>
#include <QPushButton>
#include <QToolButton>
#include <QMenu>
#include <QDockWidget>
#include <QList>
#include <QInputDialog>
#include <QMimeData>
#include <QDrag>
#include <QProgressDialog>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QThreadPool>
#include <QRunnable>
#include <QPointer>
#include <QMetaType>
#include <QAtomicInt>
#include <QSharedPointer>
#include <algorithm>
#include <limits.h>

#include "ui_qt.h"

#ifndef CXX_BUILD
extern "C" {
#endif

#include <file/file_path.h>
#include <file/archive_file.h>
#include <streams/file_stream.h>
#include <retro_timers.h>
#include <string/stdstring.h>
#include <retro_miscellaneous.h>
#include <input/input_driver.h>

#ifdef Q_OS_UNIX
#include <locale.h>
#endif

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include "../../menu/menu_displaylist.h"
#endif

#include "../../core_info.h"
#include "../../command.h"
#include "../ui_companion_driver.h"
#include "../companion/companion_core.h"
#include "../companion/companion_dock.h"

/* The shared companion core owned by the running Qt companion (see
 * ui_companion_qt_init); MainWindow and LoadCoreWindow issue their
 * model operations through it. */
static companion_core_t *qt_companion_core = NULL;

companion_core_t *ui_companion_qt_core(void)
{
   return qt_companion_core;
}
#include "../../configuration.h"
#include "../../frontend/frontend.h"
#include "../../frontend/frontend_driver.h"
#include "../../file_path_special.h"
#include "../../paths.h"
#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../version.h"
#include "../../msg_hash.h"
#include "../../tasks/task_content.h"
#include "../../tasks/tasks_internal.h"
/* The Online Updater tab: where the menu has one */
#if defined(HAVE_MENU) && defined(HAVE_NETWORKING) && defined(HAVE_ONLINE_UPDATER)
#define QT_ONLINE_UPDATER
#endif

#ifdef QT_ONLINE_UPDATER
#include "../../tasks/task_file_transfer.h"
#include "../../core_updater_list.h"
#endif
#ifdef HAVE_CORE_LOAD_CHECK
#include "../../core_load_check.h"

#ifdef HAVE_CORE_SIGNATURES
#include "../../core_install_check.h"
#endif
#endif
#ifdef HAVE_GIT_VERSION
#include "../../version_git.h"
#endif

#ifdef HAVE_WAYLAND
#include "../../gfx/common/wayland_common.h"
#include <compat/strl.h>
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include "../../gfx/common/win32_common.h"
#endif

#ifndef CXX_BUILD
}
#endif

#define INITIAL_WIDTH 1280
#define INITIAL_HEIGHT 720

#if (QT_VERSION >= QT_VERSION_CHECK(5, 6, 0))
#define GROUPED_DRAGGING QMainWindow::GroupedDragging
#else
#define GROUPED_DRAGGING static_cast<QMainWindow::DockOption>(0)
#endif

#define TIMER_MSEC                  1000 /* periodic timer for gathering statistics */
#define STATUS_MSG_THROTTLE_MSEC    250

#define GENERIC_FOLDER_ICON         "/xmb/dot-art/png/folder.png"
#define HIRAGANA_START              0x3041U
#define HIRAGANA_END                0x3096U
#define KATAKANA_START              0x30A1U
#define KATAKANA_END                0x30F6U
#define HIRA_KATA_OFFSET            (KATAKANA_START - HIRAGANA_START)
#define DOCS_URL                    "http://docs.libretro.com/"

/* Same values as companion_launch_selection: the combo stores what the
 * companion core hands back. */
enum core_selection
{
   CORE_SELECTION_CURRENT          = COMPANION_LAUNCH_CURRENT,
   CORE_SELECTION_PLAYLIST_SAVED   = COMPANION_LAUNCH_PLAYLIST_SAVED,
   CORE_SELECTION_PLAYLIST_DEFAULT = COMPANION_LAUNCH_PLAYLIST_DEFAULT,
   CORE_SELECTION_ASK              = COMPANION_LAUNCH_ASK,
   CORE_SELECTION_LOAD_CORE        = COMPANION_LAUNCH_LOAD_CORE
};

static AppHandler *app_handler;
static ui_application_qt_t ui_application;

/* Give btn a default action whose text comes from the localization
 * tables, then size btn to fit. The action is parented to btn so
 * Qt cleans it up automatically; the explicit parent is needed
 * because QAction's default-NULL-parent overload only exists from
 * Qt 5.7 onwards. */
static void qt_button_set_action_label(QToolButton *btn,
      enum msg_hash_enums label)
{
   btn->setDefaultAction(new QAction(msg_hash_to_str(label), btn));
   btn->setFixedSize(btn->sizeHint());
}

/* Add dock to win in the area stored as the dock's "default_area"
 * dynamic property. The property is set elsewhere with a
 * Qt::DockWidgetArea value; this just unpacks and routes it.
 * Wraps a static_cast<Qt::DockWidgetArea>(... toInt()) idiom that
 * otherwise repeats verbatim at every dock-attach site. */
static void qt_dock_add_to(QMainWindow *win, QDockWidget *dock)
{
   win->addDockWidget(static_cast<Qt::DockWidgetArea>(
            dock->property("default_area").toInt()), dock);
}

/* Configure the four standard pieces of a QDockWidget in one call:
 * the QObject name (for QSettings save/restore), the default
 * docking area (read back later by qt_dock_add_to), the localized
 * menu text shown in the View menu, and the widget the dock
 * displays. Replaces a four-line setObjectName / setProperty /
 * setProperty / setWidget block that recurs at every dock site. */
static void qt_dock_configure(QDockWidget *dock,
      const char *object_name, Qt::DockWidgetArea default_area,
      enum msg_hash_enums menu_text, QWidget *widget)
{
   dock->setObjectName(object_name);
   dock->setProperty("default_area", default_area);
   dock->setProperty("menu_text", msg_hash_to_str(menu_text));
   dock->setWidget(widget);
}

/* Dock layout persistence. One plain row per dock in retroarch.cfg:
 *
 *    <area>,<shown>,<width>,<height>,<tabbed_with>,<raised>,<order>[,<x>,<y>]
 *    e.g.  right,1,320,400,boxart,0,0
 *
 * area        left | right | top | bottom | float
 * shown       1 visible, 0 hidden
 * width,      the dock's size in logical pixels; 0 = keep the default
 * height
 * tabbed_with the key of the dock this one is tabbed onto (a dock
 *             earlier in the list), or "-" when it stands alone
 * raised      1 when this is the tab on top of its group
 * order       the dock's slot on its side, from the top (left/right) or
 *             the left (top/bottom); tabs share their group's slot
 * x, y        a floating dock's screen position
 *
 * (Row format and parser: companion_dock_row_* in ui/companion; the
 * dock list and its keys are companion_dock_id / companion_dock_key.)
 * Every dock has its own row, the four thumbnail docks included, so
 * pulling Screenshots out of the thumbnail tabs into its own dock is
 * remembered. companion_dock_from_rows() and companion_dock_to_rows()
 * turn the rows into the layout and back, for every companion. This
 * replaces the QMainWindow::saveState() blob the old retroarch_qt.cfg
 * carried: readable, and survives docks being added or renamed. */
#define QT_DOCK_COUNT COMPANION_DOCK_COUNT

/* The Load Core picker never opens smaller than this (logical px);
 * the same floor the Win32 and Cocoa pickers use. */
#define LOAD_CORE_WINDOW_MIN_W 420
#define LOAD_CORE_WINDOW_MIN_H 400

/* QDockWidget::objectName() of each companion_dock_id. */
static const char * const qt_dock_object_names[QT_DOCK_COUNT] = {
   "searchDock",
   "browserAndPlaylistTabDock",
   "coreSelectionDock",
   "thumbnailDock",
   "thumbnail2Dock",
   "thumbnail3Dock",
   "thumbnail4Dock",
   "coreInfoDock",
   "logDock",
   "shortcutsDock"
};

/* settings_t row for dock @i. */
static char *qt_dock_row(settings_t *settings, int i, size_t *len)
{
   return companion_dock_row(settings, (enum companion_dock_id)i, len);
}

static Qt::DockWidgetArea qt_dock_area_from_core(enum companion_dock_area area)
{
   switch (area)
   {
      case COMPANION_DOCK_RIGHT:  return Qt::RightDockWidgetArea;
      case COMPANION_DOCK_TOP:    return Qt::TopDockWidgetArea;
      case COMPANION_DOCK_BOTTOM: return Qt::BottomDockWidgetArea;
      default:                    break;
   }
   return Qt::LeftDockWidgetArea;
}

/* Where along its side a docked dock sits: the top edge on the left and
 * right sides, the left edge on the top and bottom. */
static int qt_dock_along_side(QMainWindow *win, QDockWidget *dock)
{
   QRect g = dock->geometry();
   switch (win->dockWidgetArea(dock))
   {
      case Qt::TopDockWidgetArea:
      case Qt::BottomDockWidgetArea:
         return g.left();
      default:
         break;
   }
   return g.top();
}

/* A docked dock with a geometry of its own: shown, and either standing
 * alone or the raised tab of its group. isVisible() is true for every
 * tab of a group, but only the raised one is laid out - the others
 * keep whatever geometry they last had, which can be off-screen. */
static bool qt_dock_laid_out(QDockWidget *dock)
{
   return dock->isVisible() && !dock->isFloating()
      && !dock->visibleRegion().isEmpty();
}

#if (QT_VERSION >= QT_VERSION_CHECK(5, 6, 0))
/* The height of the tab bar of @dock's group: resizeDocks() sizes the
 * whole slot, tab bar included, while height() is the dock alone. The
 * dock tab bars are direct QTabBar children of the main window, flush
 * against the group (below by default). */
static int qt_dock_tab_bar_height(QMainWindow *win, QDockWidget *dock)
{
   int i;
   QList<QTabBar*> bars = win->findChildren<QTabBar*>();
   QRect dg             = dock->geometry();

   for (i = 0; i < bars.count(); i++)
   {
      QTabBar *tb = bars.at(i);
      QRect    tg;
      if (tb->parentWidget() != win || !tb->isVisible())
         continue;
      tg = tb->geometry();
      if (tg.left() > dg.right() || tg.right() < dg.left())
         continue;
      if (     (tg.top() >= dg.bottom() && tg.top() <= dg.bottom() + 4)
            || (tg.bottom() <= dg.top() && tg.bottom() >= dg.top() - 4))
         return tb->height();
   }
   return 0;
}
#endif

/* Add @head's slot to side @side of @l: @head and the docks tabbed with
 * it. A laid-out @head is the raised tab and gives the slot its size; a
 * hidden slot keeps the size its row already has. */
static void qt_dock_add_slot(QMainWindow *win, QDockWidget * const *docks,
      companion_dock_layout_t *l, bool *placed, int side, int head,
      bool laid_out)
{
   companion_dock_slot_t *slot = &l->slot[side][l->nslots[side]++];
   QList<QDockWidget*> tabs    = win->tabifiedDockWidgets(docks[head]);
   bool vertical               = (   side == COMPANION_DOCK_LEFT
                                  || side == COMPANION_DOCK_RIGHT);
   int along, across, i;

   slot->members[slot->n++] = (unsigned char)head;
   placed[head]             = true;
   l->area[head]            = (unsigned char)side;
   for (i = 0; i < QT_DOCK_COUNT; i++)
      if (!placed[i] && docks[i] && tabs.contains(docks[i]))
      {
         slot->members[slot->n++] = (unsigned char)i;
         placed[i]                = true;
         l->area[i]               = (unsigned char)side;
      }

   if (laid_out)
   {
      along  = vertical ? docks[head]->height() : docks[head]->width();
      across = vertical ? docks[head]->width()  : docks[head]->height();
#if (QT_VERSION >= QT_VERSION_CHECK(5, 6, 0))
      /* sizeDocks() hands a tab group's size to resizeDocks(). */
      if (slot->n > 1)
      {
         if (vertical)
            along  += qt_dock_tab_bar_height(win, docks[head]);
         else
            across += qt_dock_tab_bar_height(win, docks[head]);
      }
#endif
      slot->size = along;
      if (across > l->side_size[side])
         l->side_size[side] = across;
   }
   else
   {
      size_t len;
      companion_dock_state_t old;
      if (     companion_dock_row_parse(qt_dock_row(config_get_ptr(), head, &len), &old)
            && (int)old.area == side)
         slot->size = vertical ? (int)VIDEO_SCALE_H(old.dims)
                               : (int)VIDEO_SCALE_W(old.dims);
   }
}

/* The window's docks as the shared layout: each side's laid-out docks in
 * their order on screen with their tab groups, then the ones hidden
 * there; floating docks at their client rects (geometry(), which the
 * restore's setGeometry() takes back: pos() is the frame corner). */
static void qt_dock_read_layout(QMainWindow *win, QDockWidget * const *docks,
      companion_dock_layout_t *l)
{
   bool placed[QT_DOCK_COUNT];
   int i, j, side;

   memset(l, 0, sizeof(*l));
   for (i = 0; i < QT_DOCK_COUNT; i++)
   {
      placed[i] = !docks[i];
      if (placed[i])
         continue;
      l->shown[i] = docks[i]->isVisible();
      if (docks[i]->isFloating())
      {
         QRect g          = docks[i]->geometry();
         l->area[i]       = COMPANION_DOCK_FLOAT;
         l->floats[i].pos  = VIDEO_POS_PACK(g.x(), g.y());
         l->floats[i].dims = VIDEO_SCALE_PACK(g.width(), g.height());
         placed[i]        = true;
      }
   }
   for (side = 0; side < COMPANION_DOCK_SIDES; side++)
   {
      Qt::DockWidgetArea area = qt_dock_area_from_core(
            (enum companion_dock_area)side);
      int heads[QT_DOCK_COUNT];
      int n = 0;
      for (i = 0; i < QT_DOCK_COUNT; i++)
      {
         if (     placed[i] || win->dockWidgetArea(docks[i]) != area
               || !qt_dock_laid_out(docks[i]))
            continue;
         for (j = n; j > 0 && qt_dock_along_side(win, docks[heads[j - 1]])
               > qt_dock_along_side(win, docks[i]); j--)
            heads[j] = heads[j - 1];
         heads[j] = i;
         n++;
      }
      for (j = 0; j < n; j++)
         if (!placed[heads[j]])
            qt_dock_add_slot(win, docks, l, placed, side, heads[j], true);
      for (i = 0; i < QT_DOCK_COUNT; i++)
         if (!placed[i] && win->dockWidgetArea(docks[i]) == area)
            qt_dock_add_slot(win, docks, l, placed, side, i, false);
   }
   /* A dock in no area at all goes back hidden on the left. */
   for (i = 0; i < QT_DOCK_COUNT; i++)
      if (!placed[i])
         qt_dock_add_slot(win, docks, l, placed, COMPANION_DOCK_LEFT, i, false);
}

/* %1 is a placeholder for palette(highlight) or the equivalent chosen by the user */
static const QString qt_theme_default_stylesheet = QString(R"(
   QPushButton[flat="true"] {
      min-height:20px;
      min-width:80px;
      padding:1px 3px 1px 3px;
      background-color: transparent;
      border: 1px solid #ddd;
   }
   ThumbnailWidget#thumbnailWidget, ThumbnailLabel#thumbnailGridLabel, QLabel#thumbnailQLabel {
      background-color:white;
   }
   QLabel#dropIndicator {
      font-size: 9pt;
      color: darkgrey;
      border: 2px dashed lightgrey;
      border-radius: 5px;
      margin: 20px;
   }
   ThumbnailWidget#thumbnailWidgetSelected {
      background-color:white;
      border:3px solid %1;
   }
   QFrame#playlistWidget, QFrame#browserWidget, QFrame#updaterWidget, QListWidget#settingsWidget, QFrame#logWidget {
      padding: 8px;
   }
   QListWidget {
      icon-size: 32px;
   }
)");

static const QString qt_theme_dark_stylesheet = QString(R"(
   *{
      outline: none;
   }
   QWidget {
      color:white;
      background-color:rgb(53,53,53);
      selection-background-color:%1;
   }
   QWidget:disabled {
      color:rgb(127,127,127);
   }
   QFrame#playlistWidget, QFrame#browserWidget, QFrame#updaterWidget, QListWidget#settingsWidget, QStackedWidget#centralWidget, QFrame#logWidget {
      padding: 8px;
      background-color:rgb(66,66,66);
      border-top:1px solid rgba(255,255,255,30%);
      border-left:1px solid rgba(255,255,255,20%);
      border-right:1px solid rgba(255,255,255,20%);
      border-bottom:1px solid rgba(0,0,0,50%);
   }
   QFrame#settingsWidget {
      padding: 8px;
      background-color: rgb(66,66,66);
      border-top:1px solid rgba(255,255,255,30%);
      border-left:1px solid rgba(255,255,255,20%);
      border-right:1px solid rgba(255,255,255,20%);
      border-bottom:1px solid rgba(0,0,0,50%);
   }
   QListWidget {
      icon-size: 32px;
   }
   QLabel#dropIndicator {
      font-size: 9pt;
      color: #575757;
      border: 2px dashed #575757;
      border-radius: 5px;
      margin: 20px;
   }
   QTextEdit, LogTextEdit {
      background-color:rgb(25,25,25);
   }
   QSpinBox, QDoubleSpinBox, QCheckBox, QRadioButton {
      background-color:rgb(25,25,25);
   }
   QCheckBox:checked, QCheckBox:unchecked, QRadioButton:checked, QRadioButton:unchecked {
      background-color:transparent;
   }
   /* Groupboxes for the settings window, can be restricted later with ViewOptionsDialog QGroupBox */
   QGroupBox {
      background-color:rgba(255,255,255,5%);;
      margin-top:27px;
      border:1px solid rgba(0,0,0,30%);
      border-top-left-radius:0px;
      border-top-right-radius:4px;
   }
   QWidget#updaterHomeWidget {
      background-color:rgb(25,25,25);
   }
   QWidget#quickMenuPage {
      background-color:transparent;
   }
   QWidget#refreshRateControl {
   background-color: transparent;
   }
   QGroupBox::title {
      min-height:28px;
      subcontrol-origin:margin;
      subcontrol-position:left top;
      padding:4px 6px 5px 6px;
      margin-left:0px;
      background-color:qlineargradient(x1:0,y1:1,x2:0,y2:0,stop:0 rgb(65,65,65),stop: 0.4 rgb(70,70,70),stop:1 rgb(90,90,90));
      border:1px solid rgba(0,0,0,30%);
      border-bottom:1px solid rgb(65,65,65);
      border-top-left-radius:4px;
      border-top-right-radius:4px;
   }
   QGroupBox::indicator:checked {
      background-color:%1;
      border:4px solid rgb(45,45,45);
   }
   QGroupBox::indicator:unchecked {
      background-color:rgba(0,0,0,30%);
   }
   QGroupBox::indicator {
      width:16px;
      height:16px;
   }
   QWidget#shaderParamsWidget {
      background-color:rgb(25,25,25);
   }
   QDialog#shaderParamsDialog QGroupBox {
      background-color:rgb(53,53,53);
      border-top-left-radius:0px;
   }
   QDialog#shaderParamsDialog QGroupBox::title {
      margin-left:0px;
      min-height:28px;
      padding:4px 10px;
      background-color:qlineargradient(x1:0,y1:1,x2:0,y2:0,stop:0 rgb(53,53,53),stop:1 rgba(125,125,125,127));
      border:1px solid rgba(0,0,0,20%);
      border-top:1px solid rgba(255,255,255,30%);
      border-bottom:none transparent;
   }
   QToolTip {
      color:white;
      background-color:rgb(53,53,53);
      border:1px solid rgb(80,80,80);
      border-radius:4px;
   }
   QMenuBar {
      background-color:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
      border-bottom:2px solid rgba(0,0,0,20%);
   }
   QMenuBar::item {
      spacing:2px;
      padding:3px 4px;
      background-color:transparent;
   }
   QMenuBar::item:selected {
      background-color:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 rgba(106,106,106,255),stop:1 rgba(106,106,106,75));
      border:1px solid %1;
   }
   QMenuBar::item:pressed {
      background-color:%1;
      border-left:1px solid rgba(0,0,0,30%);
      border-right:1px solid rgba(0,0,0,30%);
   }
   QMenu {
      background-color:rgb(45,45,45);
      border:1px solid palette(shadow);
   }
   QMenu::item {
      padding:3px 25px 3px 25px;
      border:1px solid transparent;
   }
   QMenu::item:disabled {
      color:rgb(127,127,127);
   }
   QMenu::item:selected {
      border-color:rgba(200,200,200,127);
      background-color:%1;
   }
   QMenu::icon:checked {
      background-color:qlineargradient(x1:0,y1:1,x2:0,y2:0,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
      border:1px solid %1;
      border-radius:2px;
   }
   QMenu::separator {
      height:1px;
      background-color:rgb(100,100,100);
      margin-left:5px;
      margin-right:5px;
   }
   QMenu::indicator {
      width:18px;
      height:18px;
   }
   QToolBar::top {
      background-color:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
      border-bottom:3px solid qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
   }
   QToolBar::bottom {
      background-color:qlineargradient(x1:0,y1:1,x2:0,y2:0,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
      border-top:3px solid qlineargradient(x1:0,y1:1,x2:0,y2:0,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
   }
   QToolBar::left {
      background-color:qlineargradient(x1:0,y1:0,x2:1,y2:0,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
      border-right:3px solid qlineargradient(x1:0,y1:0,x2:1,y2:0,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
   }
   QToolBar::right {
      background-color:qlineargradient(x1:1,y1:0,x2:0,y2:0,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
      border-left:3px solid qlineargradient(x1:1,y1:0,x2:0,y2:0,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
   }
   QMainWindow {
      background-color:rgb(53,53,53);
   }
   QMainWindow::separator {
      width:6px;
      height:5px;
      padding:2px;
      background-color:rgba(25,25,25,50%);
   }
   QLineEdit {
      color:white;
      background-color:rgb(25,25,25);
   }
   QLineEdit::focus {
      border:1px solid %1;
      border-radius:3px;
      color:white;
      background-color:rgb(25,25,25);
   }
   QSplitter::handle:horizontal {
      width:10px;
   }
   QSplitter::handle:vertical {
      height:10px;
   }
   QMainWindow::separator:hover, QSplitter::handle:hover {
   }
   QDockWidget {
      font-family:"Segoe UI";
      font-size:9pt;
   }
   QDockWidget::title {
      padding:3px 4px;
      background-color:qlineargradient(x1:0,y1:1,x2:0,y2:0,stop:0 rgba(25,25,25,175),stop:1 rgba(53,53,53,75));
      border:1px solid rgba(0,0,0,20%);
      border-top:1px solid rgba(255,255,255,30%);
      border-bottom:1px solid rgba(0,0,0,30%);
   }
   QDockWidget::close-button, QDockWidget::float-button {
      subcontrol-position:top right;
      subcontrol-origin:margin;
      position:absolute;
      top:3px;
      bottom:0px;
      width:20px;
      height:20px;
   }
   QDockWidget::close-button:hover, QDockWidget::float-button:hover {
      border:1px solid %1;
      border-radius:4px;
   }
   QDockWidget::close-button {
      right:3px;
   }
   QDockWidget::float-button {
      right:25px;
   }
   QTabWidget::pane {
      background-color:rgba(66,66,66,50%);
   }
   QTabWidget::tab-bar {
   }
   QTabBar {
      background-color:transparent;
      qproperty-drawBase:0;
      border-bottom:1px solid rgba(25,25,25,50%);
   }
   QTabBar::tab {
      padding:4px 6px;
      background-color:rgba(0,0,0,30%);
      border:1px solid rgba(0,0,0,20%);
   }
   QTabBar::tab:selected {
      background-color:rgb(66,66,66);
      border-bottom-color:rgba(66,66,66,75%);
   }
   QTabBar::tab:!selected {
      color:rgb(175,175,175);
   }
   QComboBox {
      min-height:20px;
      padding:1px 6px 1px 6px;
   }
   QComboBox::focus {
      background:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgba(255,255,255,50), stop: 1 rgba(100,100,100,25));
      border:1px solid %1;
      border-radius:4px;
   }
   QComboBox::hover {
      background-color:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgba(255,255,255,50), stop: 1 rgba(127,127,127,50));
      border:1px solid %1;
      border-radius:4px;
   }
   QComboBox::drop-down {
      background-color:transparent;
      width:0px;
   }
   QComboBox::selected:on, QComboBox::selected:off {
      background-color:%1;
   }
   QTabBar::tab:hover {
      color:white;
      background-color:%1;
   }
   QComboBox::separator {
      background-color:rgb(100,100,100);
      height:1px;
      margin-left:4px;
      margin-right:4px;
   }
   QCheckBox::indicator {
      width:18px;
      height:18px;
   }
   QPushButton {
      min-height:20px;
      min-width:80px;
      padding:1px 3px 1px 3px;
      outline:none;
   }
   QPushButton[compact="true"] {
      min-width:0px;
      padding:1px 8px 1px 8px;
   }
   QPushButton::disabled, QToolButton::disabled {
      color:grey;
      background-color:rgb(25,25,25);
   }
   QPushButton::focus, QToolButton::focus {
      background:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgba(255,255,255,50), stop: 1 rgba(100,100,100,25));
      border:1px solid %1;
      border-radius:4px;
   }
   QPushButton::hover, QToolButton::hover {
      background-color:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgba(255,255,255,75), stop: 1 rgba(100,100,100,50));
      border:1px solid %1;
      border-radius:4px;
   }
   QPushButton::pressed, QToolButton::pressed {
      background-color:transparent;
      border:1px solid %1;
      border-radius:4px;
   }
   QPushButton[flat="true"] {
      background-color:transparent;
   }
   QPushButton[flat="true"]::menu-indicator {
      position:relative;
      bottom:4px;
      right:4px;
   }
   QRadioButton::indicator {
      width:18px;
      height:18px;
   }
   QListWidget::item:selected, QTreeView::item:selected, QTableView::item:selected {
      color:white;
      background-color:%1;
   }
   QTreeView {
      background-color:rgb(25,25,25);
      selection-background-color:%1;
   }
   QTreeView::branch:selected {
      background-color:%1;
   }
   QTreeView::item:selected:disabled, QTableView::item:selected:disabled {
      background-color:rgb(80,80,80);
   }
   QTreeView::branch:open, QTreeView::branch:closed {
      background-color:solid;
   }
   QTableView, QListWidget, QListWidget#settingsCategoryList {
      background-color:rgb(25,25,25);
   }
   QTreeView QHeaderView::section, QTableView QHeaderView::section {
      /*height:24px;*/
      background-color:qlineargradient(x1:0,y1:1,x2:0,y2:0,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
      border-style:none;
      border-bottom:1px solid rgb(65,65,65);
      padding-left:5px;
      padding-right:5px;
   }
   QTableView {
      background-color:rgb(25,25,25);
      alternate-background-color:rgb(25,25,25);
   }
   QTableView::item:alternate,
   QTableView#playlistTableView::item:alternate,
   QTableView#fileTableView::item:alternate {
      background-color:rgb(37,37,37);
   }
   /* Keep selection visible on both normal and alternating rows. The
    * object-specific selectors must override the alternate-row rules. */
   QListWidget::item:selected, QTreeView::item:selected,
   QTableView::item:selected,
   QTableView#playlistTableView::item:selected,
   QTableView#fileTableView::item:selected {
      color:white;
      background-color:%1;
   }
   ThumbnailWidget#thumbnailWidget, ThumbnailLabel#thumbnailGridLabel,
   QLabel#thumbnailQLabel {
      background-color:rgb(37,37,37);
   }
   QScrollBar {
      background-color:rgb(37,37,37);
      width: 12px;
      height: 12px;
      margin: 0px;
      border: none;
   }
   QScrollBar::handle {
      background-color:rgb(65,65,65);
      min-height:12px;
      min-width:12px;
      border-top:1px solid rgba(255,255,255,30%);
      border-left:1px solid rgba(255,255,255,30%);
      border-right:1px solid rgba(0,0,0,50%);
      border-bottom:1px solid rgba(0,0,0,50%);
   }
   QScrollBar::handle:hover {
      border:1px solid %1;
      background-color:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgba(255,255,255,75), stop: 1 rgba(127,127,127,75));
   }
   /* Remove arrow buttons completely */
   QScrollBar::add-line, QScrollBar::sub-line {
      height: 0px;
      min-height: 0px;
      max-height: 0px;
      width: 0px;
      min-width: 0px;
      max-width: 0px;
      border: none;
      padding: 0px;
      margin: 0px;
   }
   /* Make the remaining track clickable */
   QScrollBar::add-page,
   QScrollBar::sub-page {
      border: none;
   }
   QSlider {
      background:transparent;
   }
   QSlider::sub-page {
      background:%1;
   }
   QSlider::groove:vertical {
      width:3px;
      background:rgb(25,25,25);
   }
   QSlider::handle:vertical {
      background:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgb(180,180,180), stop: 1 rgb(80,80,80));
      border:1px solid rgb(35,35,35);
      border-radius:2px;
      height:16px;
      margin:0 -4px;
   }
   QSlider::handle:vertical:hover {
      background-color:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgb(180,180,180), stop: 1 rgb(80,80,80));
      border:1px solid %1;
      border-radius:2px;
      height:16px;
      margin:0 -4px;
   }
   QSlider::groove:horizontal {
      height:3px;
      background:rgb(25,25,25);
   }
   QSlider::handle:horizontal {
      background:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgb(180,180,180), stop: 1 rgb(80,80,80));
      border:1px solid rgb(35,35,35);
      border-radius:2px;
      width:16px;
      margin:-4px 0;
   }
   QSlider::handle:horizontal:hover {
      background-color:qlineargradient(x1: 0, y1: 0, x2: 0, y2: 1,stop: 0 rgb(180,180,180), stop: 1 rgb(80,80,80));
      border:1px solid %1;
      border-radius:2px;
      width:16px;
      margin:-4px 0;
   }
   QSlider#refreshRateSlider {
      background-color: transparent;
   }
   QStatusBar {
      color:white;
      background-color:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 rgba(25,25,25,127),stop:1 rgba(53,53,53,75));
   }
   QStatusBar QLabel {
      background-color:transparent;
   }
   QLabel {
      background-color:transparent;
   }
   QSizeGrip {
      background-color:solid;
   }
   GridView::item {
      background-color:rgb(37,37,37);
   }
   GridView::item:selected {
      border:3px solid %1;
   }
   GridView {
      background-color:rgb(25,25,25);
      selection-color:white;
      qproperty-layout: "fixed";
   }
   GridItem {
      qproperty-thumbnailvalign: "center";
   }
   QLabel#itemsCountLabel {
      padding-left: 5px;
   }
)");

/* ARGB 16x16 */
static const unsigned retroarch_qt_icon_data[] = {
0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,
0x00000000,0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xfff2f2f2,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0xfff2f2f2,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xfff2f2f2,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xfff2f2f2,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,
0x00000000,0x00000000,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0xff333333,0x00000000,0x00000000,0x00000000,
0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000
};

static unsigned char invader_png[] = {
  0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
  0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x7d, 0x00, 0x00, 0x00, 0x44,
  0x08, 0x06, 0x00, 0x00, 0x00, 0xac, 0xf5, 0x3a, 0x40, 0x00, 0x00, 0x00,
  0x19, 0x74, 0x45, 0x58, 0x74, 0x53, 0x6f, 0x66, 0x74, 0x77, 0x61, 0x72,
  0x65, 0x00, 0x41, 0x64, 0x6f, 0x62, 0x65, 0x20, 0x49, 0x6d, 0x61, 0x67,
  0x65, 0x52, 0x65, 0x61, 0x64, 0x79, 0x71, 0xc9, 0x65, 0x3c, 0x00, 0x00,
  0x0f, 0x4a, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0xec, 0x5d, 0x79, 0x50,
  0x95, 0xd7, 0x15, 0xbf, 0x6f, 0xe3, 0xf1, 0x58, 0xa2, 0x28, 0x8a, 0xec,
  0x82, 0x58, 0x8c, 0xc6, 0x25, 0xa8, 0xc4, 0xa5, 0x21, 0x1a, 0x97, 0xd6,
  0x50, 0x26, 0xd5, 0x6a, 0x3b, 0x6d, 0x4d, 0xeb, 0x42, 0x27, 0x13, 0xd3,
  0x24, 0xda, 0x31, 0xa6, 0x63, 0xa7, 0xda, 0x3f, 0xda, 0xce, 0x44, 0x27,
  0xc6, 0x24, 0xd3, 0x4c, 0x26, 0xea, 0x38, 0x4d, 0xc6, 0x4e, 0x4d, 0x62,
  0x27, 0x13, 0x71, 0xa3, 0x46, 0x31, 0x46, 0x4c, 0x80, 0x04, 0x0b, 0xc4,
  0x22, 0x8a, 0x82, 0x86, 0x25, 0x8a, 0x02, 0x0a, 0xc8, 0xe3, 0x6d, 0x3d,
  0x3f, 0x38, 0xcf, 0x12, 0xf3, 0xbe, 0xe5, 0xc1, 0x7b, 0xbc, 0x4f, 0x7c,
  0x67, 0xe6, 0x37, 0xe3, 0x72, 0xdf, 0xf7, 0xdd, 0xef, 0xfc, 0xee, 0x3d,
  0xf7, 0x9c, 0x73, 0x37, 0x9d, 0xcb, 0xe5, 0x12, 0x1a, 0x12, 0x3d, 0x61,
  0x24, 0x21, 0x96, 0x60, 0x50, 0x28, 0xdb, 0x45, 0xa8, 0x23, 0x5c, 0x0f,
  0x40, 0x3d, 0x43, 0x08, 0xc9, 0x84, 0x07, 0x08, 0x3a, 0x85, 0xb2, 0x6d,
  0x84, 0xcb, 0x84, 0x0e, 0xad, 0x28, 0xd9, 0x28, 0xb4, 0x25, 0xe1, 0x84,
  0x25, 0x84, 0xe5, 0x84, 0x30, 0x15, 0xca, 0x2c, 0x20, 0xec, 0x26, 0x54,
  0x0f, 0x30, 0xe1, 0x8b, 0x08, 0x2b, 0x98, 0x78, 0xbd, 0x4c, 0x59, 0xf4,
  0xa8, 0x72, 0xc2, 0x36, 0x42, 0x19, 0xc1, 0x19, 0x24, 0xfd, 0xbb, 0x82,
  0xde, 0xd0, 0xcc, 0xbd, 0x3d, 0xa5, 0xa9, 0xa9, 0x49, 0x77, 0xfb, 0xf6,
  0x6d, 0x8f, 0x05, 0x87, 0x0e, 0x1d, 0xea, 0x8a, 0x8c, 0x8c, 0x4c, 0xe5,
  0x86, 0xf2, 0x0a, 0xe1, 0xeb, 0x01, 0xd2, 0xd7, 0x42, 0xc2, 0xf3, 0x84,
  0x99, 0xf5, 0xf5, 0xf5, 0xa1, 0x0e, 0x87, 0xc3, 0x63, 0xc1, 0x51, 0xa3,
  0x46, 0x09, 0x93, 0xc9, 0xd4, 0x4e, 0x7f, 0x2c, 0x21, 0xdc, 0xd0, 0x0a,
  0xe1, 0x3d, 0x4d, 0x91, 0xcc, 0xbb, 0xc6, 0x30, 0x9c, 0xb0, 0x8d, 0x70,
  0x35, 0x3f, 0x3f, 0xdf, 0x49, 0x8a, 0x73, 0x71, 0x8f, 0xf9, 0x16, 0xe2,
  0xe3, 0xe3, 0x5d, 0xe7, 0xcf, 0x9f, 0x77, 0x50, 0xb9, 0xcb, 0x84, 0xdf,
  0x13, 0x22, 0xfc, 0x5c, 0x2f, 0x1d, 0x61, 0x21, 0xe1, 0xa8, 0xd3, 0xe9,
  0x6c, 0xdf, 0xb8, 0x71, 0xa3, 0xc7, 0x7a, 0x01, 0x4b, 0x97, 0x2e, 0x75,
  0x51, 0x19, 0x2b, 0x95, 0x3d, 0x41, 0x98, 0xc9, 0xbf, 0xd5, 0x8c, 0x8e,
  0xb5, 0x48, 0x3a, 0x30, 0x9e, 0xf0, 0x4f, 0x42, 0xeb, 0x8e, 0x1d, 0x3b,
  0x9c, 0x52, 0xca, 0x9d, 0x32, 0x65, 0x8a, 0xab, 0xb3, 0xb3, 0xd3, 0x4e,
  0xe5, 0xbe, 0x22, 0x2c, 0x27, 0x18, 0xfd, 0x58, 0xa7, 0x34, 0xae, 0x53,
  0xfb, 0x9b, 0x6f, 0xbe, 0x29, 0x59, 0xa7, 0xd1, 0xa3, 0x47, 0xbb, 0x9a,
  0x9b, 0x9b, 0x51, 0xa7, 0xb3, 0x84, 0x95, 0x04, 0x83, 0xd6, 0xf4, 0xab,
  0x55, 0xd2, 0xa1, 0xa8, 0x2c, 0xc2, 0x01, 0xc2, 0xed, 0x67, 0x9f, 0x7d,
  0x56, 0xb2, 0x57, 0xcd, 0x9f, 0x3f, 0xdf, 0xd5, 0xd6, 0xd6, 0xd6, 0xc5,
  0xbd, 0xea, 0x07, 0x7e, 0x22, 0x3e, 0x81, 0xad, 0x4f, 0xd3, 0xc1, 0x83,
  0x07, 0x9d, 0x61, 0x61, 0x61, 0x1e, 0xeb, 0x12, 0x17, 0x17, 0xe7, 0xaa,
  0xae, 0xae, 0x76, 0x52, 0xb9, 0x1a, 0xc2, 0x1f, 0xd9, 0x6a, 0x89, 0x20,
  0xe9, 0xea, 0xa1, 0x27, 0x2c, 0x25, 0x94, 0x50, 0x6f, 0xee, 0x4a, 0x4f,
  0x4f, 0x97, 0x24, 0x3e, 0x37, 0x37, 0x97, 0x8a, 0xb9, 0xda, 0x08, 0x1f,
  0x11, 0xbe, 0xef, 0xe3, 0x7a, 0x0c, 0x23, 0xfc, 0x01, 0xc3, 0x48, 0x71,
  0x71, 0xb1, 0xe4, 0x70, 0x03, 0x1c, 0x38, 0x70, 0x00, 0x84, 0xdf, 0x20,
  0xfc, 0x8d, 0x10, 0xa7, 0x55, 0xdd, 0x6a, 0x99, 0x74, 0x20, 0x92, 0xf0,
  0x5b, 0x42, 0x55, 0x49, 0x49, 0x89, 0x23, 0x22, 0x22, 0xc2, 0xa3, 0xb2,
  0x75, 0x3a, 0x9d, 0x6b, 0xf7, 0xee, 0xdd, 0x50, 0xf8, 0x4d, 0xc2, 0x5e,
  0xc2, 0x18, 0x1f, 0xbd, 0xdf, 0x42, 0x78, 0x1e, 0xa6, 0xba, 0xb1, 0xb1,
  0xd1, 0x96, 0x9a, 0x9a, 0x2a, 0x49, 0x38, 0xac, 0x11, 0xbf, 0xff, 0x1f,
  0x84, 0x87, 0xb5, 0xac, 0x57, 0xad, 0x93, 0x0e, 0x3c, 0xc0, 0x8e, 0xda,
  0xd5, 0xa2, 0xa2, 0x22, 0xd7, 0x90, 0x21, 0x43, 0x3c, 0x2a, 0x1d, 0x3d,
  0xf0, 0xdd, 0x77, 0xdf, 0x85, 0xe2, 0x9b, 0x09, 0xaf, 0x13, 0x52, 0xfb,
  0xf9, 0xde, 0x10, 0xc2, 0x2f, 0x08, 0xe7, 0x5a, 0x5b, 0x5b, 0xed, 0x99,
  0x99, 0x99, 0x92, 0x84, 0x2f, 0x5b, 0xb6, 0xcc, 0xd5, 0xd5, 0xd5, 0x65,
  0xe3, 0xe1, 0x28, 0x53, 0x6b, 0x8e, 0xdb, 0xbd, 0x48, 0xba, 0x60, 0x02,
  0x3f, 0x21, 0x38, 0x76, 0xee, 0xdc, 0x29, 0xa9, 0x7c, 0xf4, 0x78, 0x78,
  0xfc, 0x54, 0xae, 0x9e, 0xb0, 0x95, 0x10, 0xdb, 0xc7, 0xf7, 0xc1, 0x2f,
  0xc8, 0x26, 0x1c, 0xb3, 0x5a, 0xad, 0x5d, 0xb3, 0x67, 0xcf, 0x96, 0x7c,
  0xe7, 0xb4, 0x69, 0xd3, 0x5c, 0x36, 0x9b, 0xcd, 0xdd, 0xd8, 0x9e, 0xd1,
  0x3a, 0xe1, 0x80, 0x4e, 0x45, 0x46, 0x0e, 0xb1, 0x69, 0x34, 0x61, 0x98,
  0x42, 0x96, 0x0c, 0x31, 0x69, 0x23, 0xe1, 0x36, 0x2b, 0x44, 0x4a, 0x90,
  0xc5, 0x1a, 0x45, 0x30, 0x7b, 0x11, 0x59, 0xc6, 0x11, 0xfe, 0x4c, 0xc8,
  0xc0, 0x58, 0x4f, 0x3d, 0x4b, 0xec, 0xdb, 0xb7, 0x4f, 0x32, 0x3e, 0xfe,
  0xec, 0xb3, 0xcf, 0x9c, 0xc9, 0xc9, 0xc9, 0xc8, 0x82, 0xed, 0x21, 0xec,
  0xf7, 0x32, 0x1b, 0x86, 0x6f, 0x9c, 0xcc, 0xc9, 0x97, 0x4c, 0xf2, 0x17,
  0xc2, 0x76, 0xed, 0xda, 0xe5, 0xb1, 0x20, 0x59, 0x1d, 0xf1, 0xf9, 0xe7,
  0x9f, 0x0b, 0xf2, 0x37, 0xf0, 0xd7, 0x5b, 0x9c, 0x84, 0xd9, 0xcf, 0xd9,
  0x42, 0x35, 0x82, 0x28, 0xa0, 0x95, 0xf0, 0x0d, 0xc1, 0xa6, 0xc0, 0x41,
  0x0c, 0x21, 0x4a, 0x21, 0x03, 0xe8, 0xe6, 0x40, 0xf6, 0x7b, 0xd5, 0x90,
  0x8e, 0x04, 0xc8, 0x6a, 0xc2, 0x0c, 0x82, 0x49, 0xa6, 0x5c, 0x0d, 0xe1,
  0x2d, 0x42, 0x11, 0xc1, 0x2e, 0x51, 0x26, 0x94, 0xf0, 0x24, 0xe1, 0xe7,
  0xdc, 0x88, 0xd4, 0x88, 0x8e, 0x1b, 0xca, 0x18, 0x4e, 0xc4, 0x88, 0x96,
  0x96, 0x16, 0x41, 0xe1, 0x9a, 0xa8, 0xad, 0xad, 0xf5, 0xf8, 0x83, 0x47,
  0x1e, 0x79, 0x44, 0x7c, 0xfa, 0xe9, 0xa7, 0x4e, 0xa3, 0xd1, 0x88, 0xa4,
  0xc8, 0x25, 0x42, 0xa7, 0x97, 0x09, 0x18, 0xa4, 0x81, 0xe3, 0xc8, 0x4f,
  0x30, 0xad, 0x5a, 0xb5, 0x4a, 0x52, 0xc9, 0x68, 0x0c, 0xf4, 0xff, 0xee,
  0xbf, 0x3a, 0x58, 0xe1, 0x57, 0x14, 0x08, 0xbc, 0x9b, 0xf4, 0x33, 0x84,
  0xb7, 0x09, 0x67, 0x65, 0xca, 0xa1, 0x3e, 0xcf, 0x10, 0xb2, 0x14, 0x32,
  0x80, 0x48, 0x50, 0xbd, 0x43, 0x38, 0x26, 0xd7, 0xf0, 0x8c, 0x2a, 0x5a,
  0x3d, 0xc8, 0x5e, 0x56, 0x51, 0x51, 0x91, 0x52, 0x53, 0x53, 0xe3, 0x51,
  0x01, 0xd4, 0xab, 0xc4, 0xc4, 0x89, 0x13, 0x13, 0xe8, 0x8f, 0x87, 0x99,
  0x74, 0x29, 0x49, 0x02, 0xe1, 0xed, 0xed, 0xed, 0x0b, 0x8f, 0x1f, 0x3f,
  0x1e, 0xe2, 0x05, 0x11, 0xba, 0xbb, 0x3f, 0x76, 0xed, 0xda, 0xb5, 0xe2,
  0xc5, 0x17, 0x5f, 0x14, 0x76, 0xfb, 0x77, 0xdb, 0x17, 0x7a, 0xdf, 0xe2,
  0xc5, 0x8b, 0xf5, 0x4f, 0x3f, 0xfd, 0xb4, 0xdb, 0x42, 0xb9, 0xbc, 0x7c,
  0x97, 0xee, 0xda, 0xb5, 0x6b, 0xba, 0x17, 0x5e, 0x78, 0x41, 0xb2, 0x50,
  0x46, 0x46, 0x86, 0x18, 0x31, 0x62, 0x84, 0xc8, 0xcb, 0xcb, 0xeb, 0xad,
  0xab, 0x38, 0x26, 0x48, 0xd5, 0xfb, 0x62, 0x62, 0x62, 0xc4, 0xf4, 0xe9,
  0xd3, 0x53, 0x39, 0x8d, 0x0c, 0x58, 0x25, 0x8a, 0x5a, 0x08, 0x53, 0x6e,
  0xdd, 0xba, 0x35, 0xeb, 0xc4, 0x89, 0x13, 0x92, 0xa4, 0x2f, 0x58, 0xb0,
  0xa0, 0xdd, 0x6c, 0x36, 0x83, 0xec, 0xaf, 0xb8, 0xf1, 0xf5, 0x29, 0x23,
  0x07, 0xef, 0xf9, 0x2f, 0x84, 0x96, 0xac, 0xac, 0x2c, 0xc9, 0x71, 0x6d,
  0xcb, 0x96, 0x2d, 0x18, 0x47, 0xff, 0x43, 0x98, 0xab, 0xf0, 0xbc, 0x1f,
  0x11, 0x2a, 0xc9, 0x34, 0x4b, 0x26, 0x37, 0xee, 0x27, 0xa4, 0xa4, 0xa4,
  0xc0, 0x17, 0xe8, 0x20, 0xec, 0x24, 0x8c, 0x90, 0xd1, 0x5b, 0x14, 0xe1,
  0xed, 0x9b, 0x37, 0x6f, 0x5a, 0xf5, 0x7a, 0xbd, 0xe4, 0xf3, 0xc8, 0xba,
  0x21, 0x43, 0x59, 0xc2, 0x59, 0x40, 0x49, 0x1e, 0xf4, 0x0a, 0x8d, 0x11,
  0xbd, 0x64, 0x1c, 0xb5, 0x30, 0x0b, 0x8d, 0x93, 0x92, 0x85, 0x66, 0xcc,
  0x98, 0xe1, 0xe2, 0x96, 0x55, 0x2b, 0xf3, 0x2c, 0x98, 0xf6, 0x71, 0x84,
  0xe1, 0x07, 0x0f, 0x1e, 0xd4, 0x89, 0xa0, 0x88, 0x4b, 0x97, 0x2e, 0x61,
  0x88, 0x82, 0xc5, 0x4b, 0x63, 0x3f, 0x47, 0x4a, 0xe0, 0x2f, 0x9c, 0x8f,
  0x8c, 0x8c, 0xb4, 0xce, 0x9a, 0x35, 0x4b, 0xb2, 0x10, 0x71, 0xa4, 0xe7,
  0xe7, 0x8c, 0x55, 0x9a, 0xca, 0x94, 0x93, 0xd1, 0xa8, 0x10, 0xb5, 0x20,
  0x23, 0x85, 0x24, 0x1e, 0x0b, 0x50, 0x45, 0x30, 0x86, 0xe2, 0x3f, 0xff,
  0xcb, 0x0e, 0x89, 0x94, 0xc0, 0x09, 0x99, 0xe4, 0x70, 0x38, 0x22, 0x3e,
  0xfc, 0xf0, 0xc3, 0x20, 0xe3, 0x2c, 0x05, 0x05, 0x05, 0x06, 0x9e, 0xad,
  0xfb, 0x9e, 0x4c, 0x31, 0x8c, 0x61, 0x15, 0x98, 0x8c, 0x82, 0x13, 0x2b,
  0x25, 0x64, 0xfa, 0xbb, 0xe7, 0xa2, 0x08, 0x13, 0xb9, 0x93, 0xf5, 0x89,
  0x74, 0xb4, 0x98, 0x91, 0xdc, 0x82, 0x3c, 0xca, 0xdc, 0xb9, 0x73, 0x45,
  0x48, 0x48, 0x08, 0xbc, 0xc6, 0x73, 0x0a, 0x5e, 0x23, 0xbc, 0xcf, 0xd4,
  0xb3, 0x67, 0xcf, 0x9a, 0xae, 0x5f, 0xbf, 0x1e, 0x64, 0xfb, 0xff, 0xbd,
  0xd3, 0x4d, 0x54, 0xba, 0x42, 0x74, 0x04, 0x87, 0xb4, 0xf1, 0x89, 0x27,
  0x9e, 0x70, 0xca, 0x3d, 0x8b, 0xcc, 0xb7, 0x99, 0x9d, 0xde, 0xc8, 0xbe,
  0x90, 0x6e, 0xe1, 0x8a, 0x44, 0xc2, 0x31, 0x92, 0x92, 0xec, 0xec, 0x6c,
  0xc1, 0xd3, 0xa1, 0xe7, 0x15, 0x1c, 0x18, 0x98, 0xb0, 0x78, 0xaa, 0x98,
  0x21, 0x48, 0xf5, 0xb7, 0x9d, 0x4e, 0x5e, 0x3b, 0x80, 0x9e, 0x1e, 0x21,
  0x53, 0xb4, 0x09, 0xc3, 0x67, 0x5a, 0x5a, 0x9a, 0x23, 0x31, 0x31, 0xd1,
  0x63, 0x01, 0x72, 0x3e, 0x45, 0x59, 0x59, 0x99, 0xdb, 0x72, 0x8c, 0xea,
  0x0b, 0xe9, 0x68, 0x29, 0x48, 0x67, 0x9a, 0xe5, 0x48, 0xe7, 0x96, 0x57,
  0x2f, 0xeb, 0x2d, 0xf6, 0xb4, 0x60, 0x7c, 0xd4, 0x50, 0x39, 0xdf, 0xe0,
  0x7e, 0x14, 0x22, 0x49, 0x90, 0x83, 0x86, 0x28, 0x2a, 0x45, 0x21, 0x8c,
  0xbd, 0xc9, 0x1d, 0xcb, 0x8a, 0x90, 0x54, 0x4a, 0xd8, 0x5f, 0x8a, 0xe1,
  0xa1, 0xd9, 0x6b, 0xd2, 0xd1, 0x52, 0x92, 0x8b, 0x8b, 0x8b, 0x0d, 0x88,
  0x8b, 0x3d, 0xc9, 0x98, 0x31, 0x63, 0x44, 0x42, 0x42, 0x82, 0x9d, 0x4d,
  0xcf, 0x0d, 0x99, 0x67, 0x45, 0x30, 0xe9, 0x61, 0x72, 0x0d, 0xe8, 0x7e,
  0x14, 0x2c, 0xc2, 0xc8, 0xcf, 0xcf, 0xd7, 0x73, 0xb8, 0x97, 0x28, 0x53,
  0xb4, 0x8b, 0x87, 0xd0, 0x56, 0x72, 0x9c, 0xe5, 0x48, 0x77, 0x27, 0xc0,
  0xc6, 0x49, 0x85, 0xe4, 0x46, 0x05, 0x27, 0x2e, 0xe6, 0xc0, 0x81, 0x03,
  0x3a, 0x19, 0xaf, 0xdd, 0xbd, 0xda, 0xa5, 0x4a, 0xf4, 0x2c, 0x5f, 0x92,
  0x92, 0xe1, 0xbc, 0x12, 0xc6, 0x48, 0x63, 0xba, 0xac, 0x12, 0x28, 0xd6,
  0x14, 0x7b, 0xf7, 0xee, 0x15, 0x3c, 0x54, 0x38, 0x65, 0x86, 0x0c, 0x28,
  0x4a, 0xdf, 0xdc, 0xdc, 0xdc, 0xdd, 0xf8, 0x06, 0x4a, 0x96, 0x2c, 0x59,
  0x22, 0x76, 0xee, 0xdc, 0xa9, 0xba, 0x7e, 0xc7, 0x8e, 0x1d, 0x13, 0x4b,
  0x97, 0x2e, 0x95, 0x7d, 0x26, 0xe9, 0x18, 0x65, 0xa2, 0xd8, 0x87, 0xfa,
  0x44, 0xa6, 0x28, 0x7a, 0xfa, 0x37, 0xa4, 0xf7, 0x58, 0xa9, 0x0e, 0x5b,
  0x58, 0x58, 0x28, 0x28, 0xda, 0x32, 0x93, 0x83, 0x3d, 0x96, 0xad, 0x75,
  0xb3, 0x5a, 0xd2, 0x8d, 0x3c, 0x9e, 0x3f, 0xc0, 0x2d, 0x47, 0x8e, 0xf4,
  0x16, 0x26, 0xdd, 0x2e, 0x53, 0x59, 0xb4, 0xe0, 0xb8, 0xc3, 0x87, 0x0f,
  0xeb, 0x95, 0x32, 0x80, 0x26, 0x93, 0x49, 0x44, 0x45, 0x45, 0x41, 0x99,
  0xf0, 0xf6, 0xca, 0x25, 0x2c, 0x88, 0x89, 0xc7, 0xad, 0x74, 0xcc, 0x84,
  0x0d, 0x64, 0xcf, 0x24, 0xa7, 0xd5, 0xab, 0xfa, 0x91, 0xf2, 0x15, 0xeb,
  0x77, 0xe4, 0xc8, 0x11, 0xe1, 0x74, 0x3a, 0xc3, 0x29, 0x06, 0x1f, 0xc7,
  0xbe, 0xd4, 0x6d, 0x89, 0xa2, 0x18, 0x46, 0x6b, 0x32, 0x32, 0x32, 0x1e,
  0x32, 0x9b, 0xcd, 0x21, 0x56, 0xeb, 0x77, 0x73, 0x39, 0xf4, 0x1c, 0x51,
  0x54, 0x54, 0x64, 0x9c, 0x37, 0x6f, 0xde, 0x18, 0xb6, 0xd6, 0xaa, 0x49,
  0x47, 0xab, 0x9b, 0xd0, 0xd0, 0xd0, 0x10, 0xfa, 0xc5, 0x17, 0x5f, 0x48,
  0x56, 0xf6, 0xb1, 0xc7, 0x1e, 0x73, 0x70, 0x6c, 0x5e, 0xa5, 0x10, 0x16,
  0x4e, 0x20, 0x44, 0xbf, 0xff, 0xfe, 0xfb, 0x6a, 0x75, 0x8b, 0x68, 0xe0,
  0x03, 0xc2, 0x6b, 0x12, 0x4a, 0x85, 0x8f, 0x90, 0x41, 0xd8, 0x4c, 0x98,
  0xa6, 0x22, 0x0a, 0xf1, 0xb5, 0xb8, 0xeb, 0xf7, 0xba, 0xf0, 0xbc, 0x1a,
  0x17, 0xf5, 0x7b, 0x98, 0xf0, 0x27, 0xc2, 0x74, 0xa1, 0xb0, 0x62, 0x96,
  0xf4, 0x2c, 0xca, 0xcb, 0xcb, 0x43, 0x26, 0x4f, 0x9e, 0xfc, 0x20, 0x8f,
  0xc7, 0x35, 0x32, 0xce, 0x5c, 0xb9, 0xc5, 0x62, 0x79, 0x3c, 0x33, 0x33,
  0x33, 0xe4, 0xe4, 0xc9, 0x93, 0x52, 0x61, 0xa0, 0x9e, 0x48, 0x47, 0xf6,
  0x13, 0xcf, 0xab, 0xbc, 0xdb, 0x1a, 0xe9, 0x65, 0xc6, 0xf3, 0x14, 0x78,
  0xda, 0x52, 0x3d, 0x33, 0x22, 0x22, 0x42, 0x4c, 0x98, 0x30, 0xc1, 0xc6,
  0xa4, 0x5f, 0x95, 0xf9, 0x26, 0xe4, 0xcb, 0xd3, 0x6d, 0x36, 0x9b, 0xe5,
  0xe8, 0xd1, 0xa3, 0x6a, 0x95, 0xda, 0xc1, 0xa9, 0x44, 0xa4, 0x26, 0xaf,
  0x79, 0x00, 0x72, 0xdc, 0x58, 0x5d, 0xfa, 0xb5, 0x08, 0xcc, 0x82, 0x43,
  0x9f, 0xd7, 0x8f, 0x74, 0xad, 0x63, 0x8b, 0x38, 0x5a, 0xe1, 0xbd, 0x18,
  0xd7, 0x5b, 0xe4, 0x9c, 0x39, 0x76, 0x96, 0xa3, 0xd8, 0x5a, 0x87, 0xaa,
  0x71, 0xe4, 0xf4, 0x3c, 0xb6, 0xc4, 0x91, 0xd3, 0x25, 0xd9, 0x83, 0xf0,
  0x52, 0x32, 0x47, 0x3a, 0x6e, 0xd5, 0x36, 0x6e, 0xcd, 0x77, 0x03, 0xbf,
  0x9f, 0x84, 0xde, 0x78, 0xe6, 0xcc, 0x99, 0x90, 0x8e, 0x0e, 0xaf, 0x96,
  0x7e, 0x3b, 0x14, 0xfe, 0xdf, 0x25, 0x02, 0xbb, 0xc2, 0xd4, 0xa7, 0xf5,
  0x23, 0x5d, 0xeb, 0xb8, 0xb3, 0xcd, 0xe6, 0x10, 0x4e, 0x27, 0x01, 0xd8,
  0x74, 0xa7, 0x9c, 0x33, 0x57, 0x52, 0x52, 0x02, 0x07, 0x31, 0x9c, 0x7b,
  0xfa, 0x50, 0x35, 0xe6, 0x3d, 0x94, 0x5b, 0x48, 0x94, 0x5c, 0x78, 0xc5,
  0x2d, 0xcd, 0xc8, 0x66, 0xf6, 0x77, 0x1c, 0xb2, 0xdd, 0x6d, 0x16, 0x86,
  0x20, 0x7f, 0x03, 0xe2, 0xb9, 0x25, 0x07, 0x45, 0x42, 0x4e, 0x9f, 0x3e,
  0xed, 0xee, 0x9d, 0xcb, 0x98, 0x83, 0x3a, 0x09, 0x7d, 0xce, 0xc3, 0x10,
  0x20, 0x47, 0x3a, 0xa2, 0xad, 0xca, 0xca, 0x4a, 0x13, 0x59, 0xe2, 0x54,
  0x1e, 0x2e, 0x1a, 0x94, 0x48, 0xc7, 0x83, 0x1f, 0x24, 0x73, 0x1c, 0x2e,
  0x37, 0x9e, 0xf3, 0x4b, 0x0d, 0x6c, 0x15, 0x9e, 0x11, 0x9e, 0xa7, 0xf2,
  0x0c, 0xec, 0x41, 0x86, 0x04, 0x43, 0x35, 0x79, 0xa9, 0xaa, 0xaa, 0x12,
  0x14, 0x89, 0x98, 0xc8, 0x49, 0x84, 0xff, 0x93, 0xa4, 0xa4, 0xcf, 0xf8,
  0xf8, 0xf8, 0xee, 0x79, 0xfc, 0x73, 0xe7, 0xce, 0x49, 0x99, 0x78, 0x03,
  0x91, 0x1e, 0xcf, 0xd9, 0xb9, 0x33, 0x4a, 0xa4, 0xc3, 0xc4, 0xa4, 0x56,
  0x54, 0x54, 0x98, 0xda, 0xda, 0xa4, 0xa3, 0xb0, 0xe3, 0xc7, 0x8f, 0x0b,
  0x32, 0xd9, 0xee, 0x67, 0x44, 0x29, 0x7d, 0xd4, 0xc7, 0x1f, 0x7f, 0x1c,
  0x64, 0x56, 0x46, 0xe0, 0x75, 0x6f, 0xd8, 0xb0, 0x41, 0x24, 0x25, 0x25,
  0xa9, 0xd2, 0x67, 0xb7, 0xb3, 0x14, 0x1e, 0x2e, 0x3b, 0xae, 0xaf, 0x5e,
  0xbd, 0xba, 0x77, 0x7a, 0xd7, 0x21, 0x47, 0x3a, 0x5a, 0x86, 0x62, 0xba,
  0xf4, 0xd5, 0x57, 0x5f, 0xf5, 0xb7, 0x1e, 0xb4, 0x3e, 0x1c, 0xf8, 0xbc,
  0x7e, 0x1c, 0xff, 0xfb, 0x44, 0x3c, 0xa4, 0x77, 0x5b, 0xa5, 0x1c, 0x39,
  0x4c, 0xf3, 0x3d, 0x84, 0x74, 0x20, 0xcf, 0xd8, 0x04, 0x4a, 0x50, 0x8f,
  0x78, 0xf6, 0xfc, 0x8d, 0x1e, 0x60, 0xe2, 0xb1, 0x6a, 0x58, 0x00, 0xc2,
  0xb5, 0xde, 0xf5, 0x8b, 0x90, 0xa9, 0xdf, 0x48, 0xae, 0x5f, 0x40, 0x1a,
  0x2f, 0x59, 0x6a, 0x51, 0x57, 0x57, 0x67, 0xe4, 0xe1, 0x77, 0xa4, 0x9c,
  0x79, 0x0f, 0xe7, 0x42, 0xa1, 0x01, 0xce, 0x91, 0x43, 0x99, 0x39, 0xec,
  0xc8, 0x78, 0x72, 0x68, 0xcc, 0xec, 0x40, 0x4e, 0x0c, 0x90, 0x52, 0xbd,
  0xa9, 0x5f, 0x20, 0x1a, 0x65, 0xf7, 0x62, 0x89, 0x43, 0x87, 0x0e, 0xe9,
  0x73, 0x73, 0x73, 0x63, 0xd9, 0x47, 0x38, 0x2f, 0x45, 0xfa, 0x08, 0xc4,
  0x89, 0x17, 0x2f, 0x5e, 0x34, 0x5e, 0xbe, 0x7c, 0x39, 0x90, 0xa4, 0xa3,
  0xa7, 0x8c, 0xe7, 0xb8, 0xb5, 0x4b, 0x22, 0xac, 0xb4, 0xf4, 0x0a, 0x6d,
  0xb4, 0x5c, 0xbf, 0x80, 0x09, 0xb2, 0xa9, 0x44, 0xba, 0x3b, 0x5e, 0x3f,
  0xee, 0x0e, 0x21, 0xef, 0x26, 0x1d, 0x2d, 0x22, 0x96, 0x0a, 0xeb, 0x03,
  0xb5, 0x6f, 0x1d, 0xb3, 0x4e, 0x2b, 0x57, 0xae, 0x54, 0xed, 0x20, 0x7a,
  0x4a, 0x45, 0xfa, 0x53, 0x30, 0x56, 0x7a, 0x53, 0xbf, 0xfa, 0xfa, 0xfa,
  0x80, 0x91, 0x9e, 0x9f, 0x9f, 0x8f, 0x35, 0x84, 0x16, 0xa3, 0xd1, 0x38,
  0x96, 0x1b, 0x60, 0xdb, 0x1d, 0x33, 0xd0, 0x6b, 0x1b, 0xd1, 0x1a, 0xac,
  0xdf, 0x5e, 0xb4, 0x68, 0xd1, 0x7d, 0xbf, 0x7e, 0x6d, 0xb0, 0x00, 0x3b,
  0x83, 0x88, 0xd3, 0x3c, 0x42, 0x8a, 0xa7, 0x35, 0x72, 0xdd, 0xe3, 0x39,
  0xf5, 0x1c, 0x0b, 0x66, 0x86, 0x82, 0x32, 0x38, 0xa4, 0x57, 0x7a, 0x37,
  0xd9, 0x93, 0xf7, 0x8e, 0xf1, 0x7c, 0xec, 0x97, 0x5f, 0x7e, 0x69, 0x1a,
  0x68, 0x93, 0x19, 0x14, 0xbf, 0x93, 0x0e, 0x6e, 0x1f, 0x64, 0x5f, 0xe4,
  0x5b, 0xa4, 0xa3, 0x25, 0x24, 0x06, 0xd3, 0xa5, 0x83, 0x4b, 0x38, 0x5e,
  0x47, 0x16, 0x6f, 0x1c, 0x47, 0x1d, 0x77, 0x48, 0x0f, 0xe1, 0x7f, 0x1c,
  0xc1, 0x89, 0xff, 0xa0, 0x0c, 0x12, 0xb9, 0x70, 0xe1, 0x82, 0x68, 0x6a,
  0x6a, 0x32, 0x73, 0x92, 0x26, 0xba, 0x37, 0xe9, 0x58, 0x5e, 0x83, 0xd9,
  0xb0, 0x21, 0x01, 0x4e, 0xca, 0x04, 0xc5, 0x0f, 0xf1, 0x3a, 0x71, 0xea,
  0x5e, 0x83, 0x97, 0xd6, 0x3b, 0x64, 0x83, 0xcd, 0x4f, 0x6b, 0x68, 0x68,
  0x08, 0xc1, 0xa6, 0x3c, 0xc0, 0x17, 0x52, 0x5d, 0x5d, 0xed, 0x71, 0xdb,
  0x51, 0x50, 0x94, 0x25, 0x21, 0x21, 0x41, 0x36, 0xb7, 0xee, 0x8d, 0xd4,
  0xd6, 0xd6, 0xc2, 0x7a, 0x0f, 0xe7, 0xde, 0x9e, 0x6f, 0xec, 0xd5, 0xd3,
  0x43, 0x63, 0x63, 0x63, 0xad, 0x95, 0x95, 0x95, 0xb6, 0x7e, 0x3c, 0xdf,
  0xc0, 0xce, 0x82, 0xae, 0xbd, 0xbd, 0x5d, 0x0c, 0x1b, 0x36, 0x2c, 0xc8,
  0x5e, 0x1f, 0x65, 0xfd, 0xfa, 0xf5, 0xa2, 0xd7, 0x5e, 0x3a, 0x3b, 0xa3,
  0x3f, 0xc9, 0x13, 0x3b, 0x27, 0x8c, 0xc2, 0xdd, 0xa4, 0x63, 0x85, 0x07,
  0xd6, 0x32, 0x95, 0x89, 0xbe, 0xa7, 0x0d, 0xdd, 0x2b, 0x3a, 0x33, 0x61,
  0x39, 0x28, 0x0a, 0xd0, 0x49, 0xed, 0x8a, 0x09, 0x8a, 0x2a, 0xaf, 0xdb,
  0x4d, 0x3a, 0x56, 0x9e, 0x94, 0x8a, 0x9e, 0x15, 0x33, 0xfd, 0x51, 0x28,
  0x96, 0x75, 0x15, 0x20, 0x9f, 0xe5, 0x26, 0x1d, 0x93, 0xec, 0xbb, 0x84,
  0xfc, 0x56, 0x64, 0x35, 0x02, 0x2f, 0x71, 0x0b, 0x61, 0x31, 0x55, 0xda,
  0x1c, 0xa4, 0xae, 0xdf, 0x5e, 0x37, 0x04, 0x29, 0xbd, 0x97, 0x09, 0xa7,
  0x44, 0xff, 0x56, 0x0a, 0x61, 0x6a, 0x15, 0x5b, 0xb6, 0xed, 0x6e, 0xd2,
  0xf1, 0xb0, 0x76, 0x1f, 0xd4, 0x15, 0x01, 0x3e, 0x26, 0x20, 0x1c, 0xc1,
  0x4d, 0x0d, 0xfd, 0x13, 0xde, 0xdc, 0xe8, 0x4a, 0x4e, 0x4e, 0xc6, 0xca,
  0x58, 0xac, 0x68, 0xbd, 0xe1, 0xab, 0x67, 0xfb, 0x7a, 0x06, 0x08, 0xb9,
  0x68, 0xe4, 0xef, 0x4d, 0xc1, 0x95, 0x32, 0xfd, 0x17, 0xde, 0xad, 0x32,
  0x84, 0x3d, 0x6f, 0xbd, 0x56, 0x49, 0xc7, 0x9a, 0xac, 0x31, 0xa5, 0xa5,
  0xa5, 0xc6, 0xba, 0xba, 0xba, 0x20, 0x6b, 0xfd, 0x14, 0x5e, 0x32, 0x1e,
  0xc5, 0xe1, 0x74, 0xa4, 0x16, 0x49, 0x87, 0xe7, 0x8e, 0x29, 0x3c, 0xd9,
  0x5d, 0x31, 0x41, 0x51, 0x2f, 0x58, 0xd7, 0xde, 0xd1, 0xd1, 0x61, 0x66,
  0xbd, 0x0e, 0xd3, 0x22, 0xe9, 0x48, 0xf1, 0x21, 0xab, 0x27, 0xbb, 0x2b,
  0x26, 0x28, 0x5e, 0xc4, 0x58, 0x76, 0xbb, 0x28, 0x2e, 0x2e, 0x86, 0xdf,
  0xd5, 0x9d, 0x22, 0xd7, 0x22, 0xe9, 0x08, 0xfe, 0xd3, 0x5b, 0x5b, 0x5b,
  0xcd, 0x41, 0x27, 0xce, 0xa7, 0xa1, 0x9b, 0xfb, 0x0c, 0xfc, 0xb1, 0xbe,
  0x7a, 0xa6, 0x2f, 0x8f, 0xfe, 0xc6, 0x9a, 0xb1, 0xa4, 0xc6, 0xc6, 0x46,
  0xa3, 0xd2, 0x86, 0x3d, 0x35, 0x82, 0x6c, 0x1e, 0xc5, 0xfa, 0x8a, 0xe5,
  0x90, 0x00, 0x9a, 0x37, 0x6f, 0xde, 0x80, 0x91, 0xd0, 0xd4, 0xd4, 0xd4,
  0xbd, 0x12, 0x58, 0x49, 0xb0, 0xe7, 0x2d, 0x27, 0x27, 0x07, 0x1b, 0x42,
  0xfa, 0xf5, 0xbe, 0xb0, 0xb0, 0x30, 0x77, 0x28, 0x0c, 0x13, 0x6f, 0x16,
  0xd2, 0x87, 0x11, 0x05, 0x84, 0x74, 0x2c, 0xd0, 0xb7, 0xa7, 0xa7, 0xa7,
  0xb7, 0xbd, 0xf7, 0xde, 0x7b, 0xde, 0x8c, 0xe9, 0x06, 0xfe, 0x98, 0x3b,
  0xab, 0x6f, 0xb1, 0xb7, 0x0b, 0x47, 0x86, 0x29, 0x09, 0x36, 0x3b, 0xee,
  0xdf, 0xbf, 0x5f, 0xcc, 0x9a, 0x35, 0xcb, 0xce, 0xca, 0xf0, 0xe7, 0x8e,
  0x17, 0x7c, 0x93, 0x09, 0x27, 0x49, 0x2e, 0x5c, 0xb8, 0x50, 0xa7, 0xb4,
  0x45, 0x0b, 0x89, 0x29, 0xec, 0x0d, 0x40, 0x66, 0xad, 0x97, 0x38, 0x39,
  0xc1, 0xe2, 0x6d, 0x76, 0xcd, 0xca, 0xfa, 0xf5, 0x09, 0xe9, 0x3a, 0x1f,
  0x2d, 0x8b, 0x82, 0x42, 0x90, 0x8d, 0x5b, 0xc0, 0x21, 0x9b, 0x37, 0xcd,
  0x1b, 0xde, 0xe9, 0xe3, 0xa2, 0x67, 0xcd, 0x99, 0xbe, 0xb3, 0xb3, 0x53,
  0xcc, 0x9f, 0x3f, 0x5f, 0x9c, 0x3a, 0x75, 0x4a, 0xf1, 0x87, 0xdb, 0xb7,
  0x6f, 0x47, 0xd6, 0x0a, 0x4b, 0x80, 0x60, 0x12, 0x10, 0x23, 0x76, 0xf8,
  0x99, 0x74, 0xf4, 0xb6, 0x39, 0x57, 0xae, 0x5c, 0x19, 0xf1, 0xe8, 0xa3,
  0x8f, 0xea, 0xa5, 0xce, 0xb1, 0x73, 0x8b, 0xd9, 0x6c, 0xee, 0x5e, 0xb2,
  0x94, 0x95, 0x95, 0xd5, 0x3b, 0xd1, 0xf2, 0x6f, 0xd1, 0xb3, 0xff, 0xcf,
  0x1b, 0xc5, 0x77, 0xf2, 0xf7, 0x9d, 0x12, 0xfd, 0xcb, 0xca, 0xf5, 0x88,
  0x8f, 0x0f, 0xc1, 0xd7, 0xf3, 0xb1, 0xdd, 0xde, 0x20, 0x94, 0xf0, 0x32,
  0xc1, 0xea, 0x70, 0x38, 0xba, 0xcf, 0x59, 0x15, 0x2a, 0x96, 0x01, 0x6d,
  0xde, 0xbc, 0x19, 0xc7, 0x71, 0xdd, 0x22, 0xec, 0x23, 0xcc, 0xe0, 0xa3,
  0x3d, 0x0d, 0x7e, 0xc6, 0x28, 0x02, 0x5e, 0x7c, 0x91, 0x88, 0x77, 0xe0,
  0x6c, 0x77, 0xa5, 0x7a, 0xd2, 0xf0, 0xe3, 0xa2, 0x71, 0x19, 0x75, 0xc5,
  0xb2, 0xa5, 0x63, 0x7c, 0xe4, 0x69, 0x5f, 0xde, 0xad, 0x1b, 0x4c, 0x67,
  0xc3, 0x4e, 0x25, 0x1c, 0x22, 0xd8, 0xd6, 0xac, 0x59, 0xa3, 0x8a, 0x70,
  0x34, 0x0c, 0x12, 0xf7, 0x19, 0xef, 0x3f, 0xe4, 0xc6, 0x36, 0x50, 0xf5,
  0x1d, 0x49, 0x78, 0x05, 0x67, 0xbf, 0xd3, 0xd8, 0xae, 0xea, 0x3c, 0x3c,
  0x9c, 0x5e, 0x5d, 0x55, 0x55, 0x85, 0xb3, 0xf6, 0xaa, 0x09, 0xeb, 0xf8,
  0x90, 0xe3, 0xfb, 0xf6, 0x40, 0xe0, 0xc9, 0x84, 0xbf, 0x13, 0xae, 0x6f,
  0xdd, 0xba, 0x55, 0x15, 0xe1, 0xe8, 0x5d, 0x57, 0xaf, 0x5e, 0xb5, 0xf1,
  0x6d, 0x0e, 0xab, 0x70, 0x26, 0x4e, 0x00, 0xea, 0x3d, 0x91, 0xf0, 0x0e,
  0x16, 0x91, 0xbe, 0xf4, 0xd2, 0x4b, 0xaa, 0xea, 0x3d, 0x69, 0xd2, 0x24,
  0x17, 0x45, 0x36, 0x68, 0xa8, 0x15, 0x5c, 0x6f, 0xd3, 0xfd, 0x48, 0x7a,
  0x34, 0x1f, 0x86, 0x7f, 0x1d, 0xe7, 0xb8, 0xca, 0x9d, 0x84, 0x28, 0x7a,
  0x9d, 0xf2, 0x5c, 0x50, 0x50, 0xe0, 0xe4, 0x7b, 0x5b, 0x36, 0x12, 0x86,
  0x06, 0xa8, 0xee, 0x3a, 0x3e, 0x95, 0xf1, 0x90, 0xcd, 0x66, 0xb3, 0xce,
  0x99, 0x33, 0x47, 0x15, 0xf1, 0xcb, 0x97, 0x2f, 0x77, 0x5b, 0xa8, 0x4f,
  0xf8, 0xe6, 0x8a, 0xfb, 0x8a, 0x74, 0x98, 0xb7, 0xb5, 0x84, 0xda, 0x0b,
  0x17, 0x2e, 0x38, 0x93, 0x92, 0x92, 0x14, 0x15, 0x66, 0x30, 0x18, 0x5c,
  0x38, 0xf6, 0x9b, 0x8f, 0xd8, 0xde, 0x4e, 0x48, 0x0c, 0xb0, 0x95, 0x82,
  0x0f, 0xf1, 0x13, 0x58, 0x9c, 0x96, 0x96, 0x16, 0x3b, 0x7a, 0xb2, 0x1a,
  0xe2, 0x37, 0x6c, 0xd8, 0x80, 0x4b, 0x7d, 0xda, 0xe9, 0x77, 0x1f, 0x10,
  0xa6, 0x05, 0xe2, 0xa8, 0xf0, 0x40, 0x28, 0x0b, 0x8e, 0xdb, 0x6f, 0x60,
  0xe6, 0xc8, 0x4c, 0xdb, 0x13, 0x12, 0x12, 0x54, 0x29, 0xeb, 0xb9, 0xe7,
  0x9e, 0x03, 0xe1, 0xb7, 0x79, 0xfc, 0x9f, 0xa0, 0x91, 0xb3, 0xd3, 0xc3,
  0xd9, 0xb1, 0xab, 0x2b, 0x2b, 0x2b, 0xc3, 0xa9, 0xd3, 0xaa, 0xbe, 0xe5,
  0x8d, 0x37, 0xde, 0x70, 0x5f, 0xfb, 0xf1, 0x16, 0x5f, 0x08, 0x34, 0xa8,
  0x49, 0x47, 0xef, 0xf8, 0x31, 0xe1, 0x94, 0x95, 0x64, 0xee, 0xdc, 0xb9,
  0xaa, 0xc7, 0x43, 0xbe, 0x9c, 0xa7, 0x98, 0x7b, 0x97, 0x41, 0x63, 0x17,
  0x10, 0xbc, 0x0d, 0xc7, 0x6e, 0xdb, 0xb6, 0x6d, 0xaa, 0xbe, 0xc7, 0x62,
  0xb1, 0xb8, 0x0a, 0x0b, 0x0b, 0xe1, 0xcd, 0x37, 0xf0, 0x85, 0x40, 0x89,
  0x83, 0x95, 0x74, 0x5c, 0x8f, 0xf1, 0x53, 0xc2, 0x69, 0xdc, 0x59, 0xf6,
  0xd4, 0x53, 0x4f, 0xa9, 0x52, 0x10, 0xee, 0x5f, 0xbb, 0x74, 0xe9, 0x12,
  0x14, 0x74, 0x86, 0xf0, 0x2b, 0xb6, 0x14, 0x5a, 0xbb, 0x2d, 0x01, 0xbd,
  0x75, 0x07, 0x42, 0xc8, 0x4d, 0x9b, 0x36, 0xa9, 0xfa, 0xae, 0xe8, 0xe8,
  0x68, 0x57, 0x69, 0x69, 0x29, 0x7a, 0x7c, 0x23, 0x61, 0xcb, 0x40, 0x12,
  0x3f, 0x90, 0x8a, 0x99, 0x43, 0xc8, 0x87, 0x89, 0x5e, 0xbf, 0x7e, 0xbd,
  0x2a, 0xc5, 0xe0, 0x2a, 0xac, 0xf2, 0xf2, 0x72, 0x27, 0xf7, 0x08, 0xdc,
  0xe3, 0x12, 0xa6, 0xe1, 0x6b, 0x32, 0x66, 0x72, 0x08, 0xd9, 0x85, 0xcb,
  0xf8, 0xd4, 0x7c, 0x1f, 0x6e, 0x91, 0xa4, 0x06, 0x6d, 0xe7, 0x2b, 0xbd,
  0x36, 0xf1, 0x51, 0xeb, 0x83, 0x86, 0xf4, 0x87, 0x08, 0xff, 0xc2, 0x6d,
  0x46, 0x34, 0x9e, 0xa9, 0xde, 0x87, 0xc5, 0x37, 0x30, 0xb5, 0x70, 0x2f,
  0x4a, 0xd0, 0xf8, 0xdd, 0x28, 0x26, 0x0e, 0xc5, 0xbe, 0x42, 0x48, 0x39,
  0x7e, 0xfc, 0x78, 0x55, 0xdf, 0x38, 0x75, 0xea, 0x54, 0x17, 0x1c, 0x41,
  0x5c, 0x10, 0x44, 0xf8, 0x25, 0x5b, 0xc4, 0x7b, 0x9e, 0xf4, 0x18, 0x4e,
  0x66, 0xb4, 0x1c, 0x39, 0x72, 0x44, 0xb5, 0xb3, 0xb3, 0x6e, 0xdd, 0x3a,
  0xf7, 0x01, 0xf8, 0x79, 0x4a, 0x87, 0xd6, 0x6b, 0x08, 0x43, 0x39, 0x94,
  0xbc, 0x5c, 0x5f, 0x5f, 0xef, 0x80, 0x09, 0x57, 0xf3, 0xad, 0x33, 0x67,
  0xce, 0xc4, 0x4d, 0x92, 0x5d, 0x9c, 0xb1, 0xcb, 0xf6, 0xf3, 0x4d, 0x92,
  0x7e, 0x27, 0xfd, 0x4e, 0xda, 0xf2, 0xe4, 0xc9, 0x93, 0x92, 0x37, 0x17,
  0xde, 0x8d, 0x9c, 0x9c, 0x1c, 0x97, 0xdd, 0x6e, 0x87, 0x12, 0x0a, 0x09,
  0x4f, 0x06, 0x32, 0x91, 0xd1, 0x07, 0x24, 0x72, 0x48, 0x79, 0x2d, 0x2f,
  0x2f, 0x4f, 0x55, 0xfe, 0x01, 0x58, 0xb1, 0x62, 0x05, 0x1a, 0x79, 0x3b,
  0x0f, 0x81, 0x73, 0xfc, 0x19, 0xca, 0xf9, 0xf3, 0x56, 0x65, 0xac, 0xac,
  0xfd, 0x19, 0xe1, 0xd7, 0x98, 0x84, 0xa9, 0xae, 0xae, 0xd6, 0x91, 0x93,
  0xa3, 0xea, 0x87, 0xb9, 0xb9, 0xb9, 0x0e, 0x8a, 0xcb, 0x31, 0x29, 0x81,
  0x4b, 0x68, 0x0e, 0x09, 0xf5, 0x17, 0xe1, 0x68, 0x41, 0x70, 0xb4, 0xda,
  0x0e, 0xc2, 0xa8, 0xec, 0xec, 0xec, 0x45, 0x7b, 0xf6, 0xec, 0x89, 0xe4,
  0xcd, 0x06, 0x8a, 0x42, 0xd6, 0xc1, 0x12, 0x17, 0x17, 0x37, 0x53, 0xf4,
  0x5c, 0x94, 0x54, 0x23, 0xa4, 0x4f, 0x8e, 0xd4, 0xc4, 0x2c, 0x9b, 0x27,
  0xc1, 0x4a, 0x8f, 0xbf, 0x62, 0x56, 0x4a, 0x78, 0xb7, 0xb4, 0x1a, 0x15,
  0xc2, 0x89, 0x8b, 0xb8, 0x83, 0x0b, 0xb7, 0x18, 0x5d, 0xbd, 0x07, 0xd7,
  0x3e, 0x60, 0x9a, 0x18, 0xf7, 0x6e, 0xac, 0x11, 0x3d, 0x87, 0x01, 0x86,
  0x78, 0xf9, 0xfd, 0x58, 0x92, 0x8e, 0x2b, 0xc9, 0x3e, 0x12, 0xf2, 0x67,
  0xee, 0x6a, 0x8e, 0x74, 0x2c, 0x9f, 0xc2, 0xfd, 0x66, 0xd1, 0xde, 0x4e,
  0xfc, 0x89, 0x9e, 0xa3, 0x36, 0x71, 0x0c, 0xe7, 0xcd, 0x7b, 0x78, 0xd1,
  0x0b, 0xa6, 0x97, 0x47, 0x8b, 0x9e, 0xad, 0x44, 0xde, 0xee, 0x01, 0x70,
  0xdf, 0xb8, 0xe4, 0x97, 0x63, 0x50, 0xfd, 0x49, 0x7a, 0x50, 0x34, 0x2a,
  0xff, 0x13, 0x60, 0x00, 0x43, 0x56, 0xa7, 0xa6, 0x51, 0x00, 0x63, 0x17,
  0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};
static unsigned int invader_png_len = 4008;

static ui_window_qt_t ui_window = {0};

QPixmap getInvader(void)
{
   QPixmap pix;
   pix.loadFromData(invader_png, invader_png_len, "PNG");

   return pix;
}

/* companion_core on_scan_finished: the menu reset already happened in
 * the core; only the "scan finished" confirmation is Qt's. */
static void ui_companion_qt_core_on_scan_finished(void *ud)
{
   bool dont_ask = false;
   bool answer   = false;

   (void)ud;

   if (!ui_window.qtWindow)
      return;
   if (!config_get_ptr()->bools.desktop_menu_scan_finish_confirm)
      return;

   answer = ui_window.qtWindow->showMessageBox(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_SCAN_FINISHED),
         MainWindow::MSGBOX_TYPE_QUESTION_OKCANCEL, Qt::ApplicationModal, true, &dont_ask);

   if (answer && dont_ask)
      config_get_ptr()->bools.desktop_menu_scan_finish_confirm = false;
}

/* https://stackoverflow.com/questions/7246622/how-to-create-a-slider-with-a-non-linear-scale */
static double exp_scale(double input_val, double mid_val, double max_val)
{
   double    M = max_val / mid_val;
   double base = M - 1;
   double    C = log(base * base);
   double    B = max_val / (exp(C) - 1);
   double    A = -1 * B;
   double  ret = A + B * exp(C * input_val);
   return ret;
}


/* Thumbnail widgets are addressed by a flat 0..3 index. The index order
 * (boxart, title, screenshot, logo) matches the four QObject names set
 * up in ui_companion_qt_init() and is *not* the same as ThumbnailType
 * enum order (which has SCREENSHOT before TITLE_SCREEN). */
static const char * const qt_thumbnail_widget_names[4] = {
   "thumbnail", "thumbnail2", "thumbnail3", "thumbnail4"
};

static const char * const qt_thumbnail_dock_names[4] = {
   "thumbnailDock", "thumbnail2Dock",
   "thumbnail3Dock", "thumbnail4Dock"
};

static const char * const qt_thumbnail_subdirs[4] = {
   THUMBNAIL_BOXART, THUMBNAIL_TITLE, THUMBNAIL_SCREENSHOT, THUMBNAIL_LOGO
};

static int qt_thumbnail_type_to_widget_idx(ThumbnailType t)
{
   switch (t)
   {
      case THUMBNAIL_TYPE_BOXART:       return 0;
      case THUMBNAIL_TYPE_TITLE_SCREEN: return 1;
      case THUMBNAIL_TYPE_SCREENSHOT:   return 2;
      case THUMBNAIL_TYPE_LOGO:         return 3;
   }
   return 0;
}

TreeView::TreeView(QWidget *parent) : QTreeView(parent) { }

void TreeView::selectionChanged(const QItemSelection &selected, const QItemSelection &deselected)
{
   QModelIndexList list = selected.indexes();

   QTreeView::selectionChanged(selected, deselected);

   emit itemsSelected(list);
}

TableView::TableView(QWidget *parent) : QTableView(parent) { }

bool TableView::isEditorOpen()
{
   return (state() == QAbstractItemView::EditingState);
}

ListWidget::ListWidget(QWidget *parent) : QListWidget(parent) { }

void ListWidget::keyPressEvent(QKeyEvent *event)
{
   int key = event->key();
   if (     key == Qt::Key_Return
         || key == Qt::Key_Enter)
      emit enterPressed();
   else if (key == Qt::Key_Delete)
      emit deletePressed();

   QListWidget::keyPressEvent(event);
}

CoreInfoLabel::CoreInfoLabel(QString text, QWidget *parent) :
   QLabel(text, parent)
{
   setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
}

CoreInfoWidget::CoreInfoWidget(CoreInfoLabel *label, QWidget *parent) :
   QWidget(parent)
   ,m_label(label)
   ,m_scrollArea(new QScrollArea(this))
{
   m_scrollArea->setWidgetResizable(true);
   m_scrollArea->setWidget(m_label);
}

QSize CoreInfoWidget::sizeHint() const
{
   return QSize(256, 256);
}

void CoreInfoWidget::resizeEvent(QResizeEvent *event)
{
   QWidget::resizeEvent(event);
   m_scrollArea->resize(event->size());
}

LogTextEdit::LogTextEdit(QWidget *parent) : QPlainTextEdit(parent) { }

void LogTextEdit::appendMessage(const QString& text)
{
   if (text.isEmpty())
      return;

   appendPlainText(text);
   verticalScrollBar()->setValue(verticalScrollBar()->maximum());
}

/* --- BrowseTableModel: the core's listing, painted --------------------- */

int BrowseTableModel::rowCount(const QModelIndex &parent) const
{
   if (parent.isValid())
      return 0;
   return (int)m_count;
}

long BrowseTableModel::browseIndex(const QModelIndex &index) const
{
   if (!index.isValid() || index.row() < 0 || (size_t)index.row() >= m_count)
      return -1;
   return index.row();
}

QString BrowseTableModel::pathAt(const QModelIndex &index) const
{
   long bi = browseIndex(index);
   const char *p = bi >= 0 ? companion_core_browse_path(
         ui_companion_qt_core(), (size_t)bi) : NULL;
   return p ? QString::fromUtf8(p) : QString();
}

bool BrowseTableModel::isDirAt(const QModelIndex &index) const
{
   long bi = browseIndex(index);
   return bi >= 0 && companion_core_browse_is_dir(
         ui_companion_qt_core(), (size_t)bi);
}

QVariant BrowseTableModel::headerData(int section, Qt::Orientation orientation, int role) const
{
   if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
      return QVariant();
   switch (section)
   {
      case 0: return QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NAME));
      case 1: return QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FILE_SIZE));
      case 2: return QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FILE_TYPE));
      case 3: return QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FILE_DATE_MODIFIED));
      case 4: return QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FILE_PATH));
   }
   return QVariant();
}

static QString qt_browse_parent_path(const QString &fullPath)
{
   if (fullPath.isEmpty())
      return QString();

   QString path = QDir::toNativeSeparators(
         QFileInfo(fullPath).absolutePath());

   if (!path.endsWith(QDir::separator()))
      path += QDir::separator();

   return path;
}

QVariant BrowseTableModel::data(const QModelIndex &index, int role) const
{
   companion_core_t *core = ui_companion_qt_core();
   long bi = browseIndex(index);
   char buf[64];
   if (bi < 0 || !core)
      return QVariant();
   if (role == Qt::DisplayRole)
   {
      switch (index.column())
      {
         case 0: return QString::fromUtf8(companion_core_browse_name(core, (size_t)bi));
         case 1: return QString::fromUtf8(companion_core_browse_size_str(core, (size_t)bi, buf, sizeof(buf)));
         case 2: return QString::fromUtf8(companion_core_browse_type_str(core, (size_t)bi, buf, sizeof(buf)));
         case 3: return QString::fromUtf8(companion_core_browse_date_str(core, (size_t)bi, buf, sizeof(buf)));
         case 4:
            /* every row of a listing is in its folder; a search's rows
             * and the drive list are not */
            if (!m_dir.isEmpty())
               return m_dir;
            return qt_browse_parent_path(QString::fromUtf8(
                     companion_core_browse_path(core, (size_t)bi)));
      }
   }
   else if (role == Qt::DecorationRole && index.column() == 0)
   {
      /* Three stock icons, resolved once: no per-file shell lookups. */
      const char *p = companion_core_browse_path(core, (size_t)bi);
      bool is_dir   = companion_core_browse_is_dir(core, (size_t)bi);
      bool is_drive = p && strlen(p) <= 3 && p[1] == ':';
      if (is_drive)
      {
         if (m_driveIcon.isNull())
            const_cast<BrowseTableModel*>(this)->m_driveIcon = QApplication::style()->standardIcon(QStyle::SP_DriveHDIcon);
         return m_driveIcon;
      }
      if (is_dir)
      {
         if (m_folderIcon.isNull())
            const_cast<BrowseTableModel*>(this)->m_folderIcon = QApplication::style()->standardIcon(QStyle::SP_DirIcon);
         return m_folderIcon;
      }
      if (m_fileIcon.isNull())
         const_cast<BrowseTableModel*>(this)->m_fileIcon = QApplication::style()->standardIcon(QStyle::SP_FileIcon);
      return m_fileIcon;
   }
   else if (role == Qt::TextAlignmentRole && index.column() == 1)
      return QVariant(Qt::AlignRight | Qt::AlignVCenter);
   return QVariant();
}

void BrowseTableModel::reload()
{
   companion_core_t *core = ui_companion_qt_core();
   size_t n = core ? companion_core_browse_count(core) : 0;
   beginResetModel();
   m_count = n;
   m_dir.clear();
   if (     core && *companion_core_browse_dir(core)
         && !companion_core_browse_is_search(core))
   {
      m_dir = QDir::toNativeSeparators(
            QString::fromUtf8(companion_core_browse_dir(core)));
      if (!m_dir.endsWith(QDir::separator()))
         m_dir += QDir::separator();
   }
   endResetModel();
}

void BrowseTableModel::sort(int column, Qt::SortOrder order)
{
   companion_core_t *core = ui_companion_qt_core();

   int core_column = column == 4 ? 0 : column;
   enum companion_browse_column col =
      (enum companion_browse_column)(core_column < 0 ? 0 :
            core_column > 3 ? 3 : core_column);

   bool asc = (order == Qt::AscendingOrder);
   /* QTableView calls sort() again on every model reset (with the
    * header's current indicator); the core ignores an unchanged order,
    * and so do we, or reset -> sort -> changed -> reset would recurse. */
   if (companion_core_browse_sort_column(core) == col
         && companion_core_browse_sort_ascending(core) == asc)
      return;
   companion_core_browse_sort(core, col, asc);
   /* on_browse_changed -> onBrowseChanged -> reload() */
}

void PlaylistSearchProxyModel::setSearchRows(const QBitArray &rows,
      quint64 generation, bool active)
{
   if (generation < m_generation)
      return;

   /* the worker's bitmap is kept as it is: shared, not rebuilt */
   m_generation   = generation;
   m_searchActive = active;
   m_searchRows   = rows;

   invalidateFilter();
   emit searchResultsChanged();
}

bool PlaylistSearchProxyModel::filterAcceptsRow(int sourceRow,
      const QModelIndex &sourceParent) const
{
   (void)sourceParent;
   return     !m_searchActive
          || (sourceRow < m_searchRows.size() && m_searchRows.testBit(sourceRow));
}

class PlaylistSearchRunnable : public QRunnable
{
public:
   PlaylistSearchRunnable(QPointer<PlaylistSearchProxyModel> proxy,
         const QVector<PlaylistEntry> &entries,
         const QRegularExpression &expression,
         quint64 generation, const QSharedPointer<QAtomicInt> &cancel)
      : m_proxy(proxy), m_entries(entries), m_expression(expression),
        m_generation(generation), m_cancel(cancel)
   {
      setAutoDelete(true);
   }

   void run()
   {
      QBitArray matches(m_entries.size());
      int i;

      for (i = 0; i < m_entries.size(); i++)
      {
         if (m_cancel && m_cancel->loadAcquire())
            return;
         if (m_expression.match(m_entries.at(i).labelNoExt).hasMatch())
            matches.setBit(i);
      }

      if (m_cancel && m_cancel->loadAcquire())
         return;

      if (m_proxy)
         QMetaObject::invokeMethod(m_proxy.data(), "setSearchRows",
               Qt::QueuedConnection,
               Q_ARG(QBitArray, matches),
               Q_ARG(quint64, m_generation),
               Q_ARG(bool, true));
   }

private:
   QPointer<PlaylistSearchProxyModel> m_proxy;
   /* the model's entries, shared: a change there detaches the model's
    * copy, this one stays as it was searched */
   QVector<PlaylistEntry> m_entries;
   QRegularExpression m_expression;
   quint64 m_generation;
   QSharedPointer<QAtomicInt> m_cancel;
};

WindowCycleFilter::WindowCycleFilter(MainWindow *window) :
   QObject(window)
   ,m_window(window)
{
}

bool WindowCycleFilter::eventFilter(QObject *obj, QEvent *event)
{
   switch (event->type())
   {
      case QEvent::KeyPress:
      case QEvent::KeyRelease:
      case QEvent::WindowActivate:
      case QEvent::ApplicationDeactivate:
      case QEvent::Hide:
         return m_window->windowCycleEvent(obj, event);
      default:
         break;
   }
   return false;
}

MainWindow::MainWindow(QWidget *parent) :
   QMainWindow(parent)
   ,m_loadCoreWindow(new LoadCoreWindow(this))
   ,m_timer(new QTimer(this))
   ,m_currentCore()
   ,m_currentCoreVersion()
   ,m_statusLabel(new QLabel(this))
   ,m_dirTree(new TreeView(this))
   ,m_dirModel(new QFileSystemModel(m_dirTree))
   ,m_listWidget(new ListWidget(this))
   ,m_centralWidget(new QStackedWidget(this))
   ,m_tableView(new TableView(this))
   ,m_fileTableView(new QTableView(this))
   ,m_playlistViews(new FileDropWidget(this))
   ,m_searchWidget(new QWidget(this))
   ,m_searchLineEdit(new QLineEdit(this))
   ,m_searchDebounceTimer(new QTimer(this))
   ,m_searchDock(new QDockWidget(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH), this))
   ,m_shortcutsDock(new QDockWidget(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS), this))
   ,m_shortcutsWidget(new QWidget(this))
   ,m_shortcutsScrollArea(new QScrollArea(this))
   ,m_shortcutsContainer(new QWidget(this))
   ,m_shortcutsScrollLeft(new QToolButton(this))
   ,m_shortcutsScrollRight(new QToolButton(this))
   ,m_shortcutsContainerLayout(new QHBoxLayout())
   ,m_shortcutsLayout(new QGridLayout())
   ,m_shortcutButtons()
   ,m_shortcutsDefaultOneRow(false)
   ,m_shortcutDragStart()
   ,m_playlistFiles()
   ,m_launchWithComboBox(new QComboBox(this))
   ,m_startCorePushButton(new QToolButton(this))
   ,m_coreInfoPushButton(new QToolButton(this))
   ,m_runPushButton(new QToolButton(this))
   ,m_stopPushButton(new QToolButton(this))
   ,m_browserAndPlaylistTabWidget(new QTabWidget(this))
   ,m_updaterHomeWidget(new QWidget(this))
   ,m_updaterEmptyWidget(new QWidget(this))
   ,m_updaterNavigationWidget(new QWidget(this))
   ,m_updaterContentWidget(new QWidget(this))
   ,m_updaterContentPath(QStringLiteral("cores"))
   ,m_updaterViewType(0)
   ,m_coreUpdaterTable(new QTableWidget(this))
   ,m_updaterDirectoryTree(new QTreeWidget(this))
   ,m_pendingRun(false)
   ,m_viewOptionsDialog(NULL)
   ,m_coreInfoDialog(new CoreInfoDialog(this, NULL))
   ,m_defaultStyle(NULL)
   ,m_defaultPalette()
   ,m_currentTheme(THEME_SYSTEM_DEFAULT)
   ,m_coreInfoDock(new QDockWidget(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_INFO), this))
   ,m_coreInfoLabel(new CoreInfoLabel(QString(), this))
   ,m_coreInfoWidget(new CoreInfoWidget(m_coreInfoLabel, this))
   ,m_logDock(new QDockWidget(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOG), this))
   ,m_logWidget(new QFrame(this))
   ,m_logTextEdit(new LogTextEdit(m_logWidget))
   ,m_historyPlaylistsItem(NULL)
   ,m_folderIcon()
   ,m_customThemeString()
   ,m_gridView(new GridView(this))
   ,m_playlistViewsAndFooter(new QWidget(this))
   ,m_zoomSlider(NULL)
   ,m_lastZoomSliderValue(0)
   ,m_viewType(VIEW_TYPE_LIST)
   ,m_thumbnailType(THUMBNAIL_TYPE_BOXART)
   ,m_gridProgressBar(NULL)
   ,m_gridProgressWidget(NULL)
   ,m_currentGridWidget(NULL)
   ,m_allPlaylistsListMaxCount(0)
   ,m_allPlaylistsGridMaxCount(0)
   ,m_playlistEntryDialog(NULL)
   ,m_statusMessageElapsedTimer()
#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   ,m_shaderParamsDialog(new ShaderParamsDialog())
#endif
#endif
   ,m_coreOptionsDialog(new CoreOptionsDialog())
   ,m_controlsDialog(new ControlsDialog())
#ifdef HAVE_CHEATS
   ,m_cheatsDialog(new CheatsDialog())
#endif
   ,m_downloadingPlaylistThumbnails(false)
   ,m_thumbnailDownloadProgressDialog(new QProgressDialog(this))
   ,m_pendingThumbnailDownloadTypes()
   ,m_playlistThumbnailDownloadProgressDialog(new QProgressDialog(this))
   ,m_pendingPlaylistThumbnails()
   ,m_downloadedThumbnails(0)
   ,m_failedThumbnails(0)
   ,m_playlistThumbnailDownloadWasCanceled(false)
   ,m_hasBeenShown(false)
   ,m_quickMenuOpacity(-1.0f)
   ,m_windowCycleActiveQuickWindow(NULL)
   ,m_windowCycleClosedWindow(NULL)
   ,m_fileBrowserInitialized(false)
   ,m_pendingDirScrollPath()
   ,m_thumbnailTimer(new QTimer(this))
   ,m_persistTimer(new QTimer(this))
   ,m_cycleFocusTimer(new QTimer(this))
   ,m_windowCycleFilter(NULL)
   ,m_gridItem(this)
   ,m_currentBrowser(BROWSER_TYPE_PLAYLISTS)
   ,m_searchRegularExpression()
   ,m_zoomWidget(new QWidget(this))
   ,m_itemsCountLiteral(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ITEMS_COUNT))
   ,m_itemsCountLabel(new QLabel(this))
{
   settings_t                   *settings = config_get_ptr();
   const char *path_dir_assets            = settings->paths.directory_assets;

   m_searchDebounceTimer->setSingleShot(true);
   m_searchDebounceTimer->setInterval(300);
   m_cycleFocusTimer->setSingleShot(true);

   qRegisterMetaType<QPointer<ThumbnailWidget> >("ThumbnailWidget");
   qRegisterMetaType<retro_task_callback_t>("retro_task_callback_t");
   qRegisterMetaType<PlaylistEntry>("PlaylistEntry");



   /* Cancel all progress dialogs immediately since
    * they show as soon as they're constructed. */
   m_thumbnailDownloadProgressDialog->cancel();
   m_playlistThumbnailDownloadProgressDialog->cancel();

   /* m_playlistViewsAndFooter holds the playlist/grid views on top
    * and the footer toolbar (zoom, view-type, thumbnail-type) on
    * the bottom. Set up its layout, add the views, then call
    * setupPlaylistFooter() to build and attach the toolbar. */
   m_playlistViewsAndFooter->setLayout(new QVBoxLayout());

   m_gridView->setSelectionMode(QAbstractItemView::SingleSelection);
   m_gridView->setEditTriggers(QAbstractItemView::NoEditTriggers);

   m_playlistViews->addWidget(m_gridView);
   m_playlistViews->addWidget(m_tableView);
   m_centralWidget->setObjectName("centralWidget");

   m_playlistViewsAndFooter->layout()->addWidget(m_playlistViews);
   m_playlistViewsAndFooter->layout()->setAlignment(Qt::AlignCenter);
   m_playlistViewsAndFooter->layout()->setContentsMargins(0, 0, 0, 0);

   setupPlaylistFooter();

   setupModels();

   m_logWidget->setObjectName("logWidget");

   m_folderIcon     = QIcon(QString(path_dir_assets) + GENERIC_FOLDER_ICON);
   m_defaultStyle   = QApplication::style();
   m_defaultPalette = QApplication::palette();

   /* Companion settings live in retroarch.cfg (settings_t) now, shared
    * with the native companions. */
   m_viewOptionsDialog   = new ViewOptionsDialog(this, 0);
   m_shortcutsDialog     = new ShortcutsDialog(this);
   m_playlistEntryDialog = new PlaylistEntryDialog(this, 0);

   /* default NULL parameter for parent wasn't added until 5.7 */
   qt_button_set_action_label(m_startCorePushButton, MENU_ENUM_LABEL_VALUE_START_CORE);
   qt_button_set_action_label(m_runPushButton,       MENU_ENUM_LABEL_VALUE_RUN);
   qt_button_set_action_label(m_stopPushButton,      MENU_ENUM_LABEL_VALUE_QT_STOP);
   qt_button_set_action_label(m_coreInfoPushButton,  MENU_ENUM_LABEL_VALUE_QT_INFO);

   setupFileSystemBrowser();

   reloadPlaylists();

   setupDockWidgets();

   m_dirTree->setContextMenuPolicy(Qt::CustomContextMenu);
   m_listWidget->setContextMenuPolicy(Qt::CustomContextMenu);

   setupSignalConnections();

   m_timer->start(TIMER_MSEC);

   statusBar()->addPermanentWidget(m_statusLabel);

   setCurrentCoreLabel();
   setCoreActions();

   /* Qt's top-level companion windows receive keyboard input themselves.
    * A QApplication event filter sees those events regardless of which
    * companion window currently owns focus; it is its own object so the
    * per-object filters on docks and shortcut buttons do not run twice. */
   m_windowCycleFilter = new WindowCycleFilter(this);
   qApp->installEventFilter(m_windowCycleFilter);

   /* Both of these are necessary to get the folder to scroll
    * to the top of the view */
   qApp->processEvents();
   QTimer::singleShot(0, this, SLOT(onBrowserStartClicked()));

   m_searchLineEdit->setFocus();
   m_loadCoreWindow->setWindowModality(Qt::ApplicationModal);

   m_statusMessageElapsedTimer.start();

   sizeDocks(QList<QDockWidget*>() << m_searchDock,
         QList<int>() << 1, Qt::Vertical);
}

/* Build the footer toolbar - zoom slider, view-type and thumbnail-
 * type push buttons, items count label, and the always-hidden grid
 * progress widget - and attach it under the playlist views. Owns
 * all its widget locals so they don't pollute the constructor.
 * Mutates several MainWindow members (m_gridProgressWidget,
 * m_gridProgressBar, m_zoomSlider, m_lastZoomSliderValue) and
 * appends to m_playlistViewsAndFooter's layout, which the caller
 * is expected to have created. */
void MainWindow::setupPlaylistFooter()
{
   QHBoxLayout *zoomLayout              = new QHBoxLayout();
   QLabel      *zoomLabel               = new QLabel(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ZOOM), m_zoomWidget);
   QPushButton *thumbnailTypePushButton = new QPushButton(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS_THUMBNAIL_TYPE),
         m_zoomWidget);
   QMenu       *thumbnailTypeMenu       = new QMenu(thumbnailTypePushButton);
   QPushButton *viewTypePushButton      = new QPushButton(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW), m_zoomWidget);
   QMenu       *viewTypeMenu            = new QMenu(viewTypePushButton);
   QHBoxLayout *gridProgressLayout      = new QHBoxLayout();
   QHBoxLayout *gridFooterLayout        = NULL;
   QLabel      *gridProgressLabel       = NULL;

   m_gridProgressWidget = new QWidget();
   gridProgressLabel    = new QLabel(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_PROGRESS),
         m_gridProgressWidget);

   thumbnailTypePushButton->setObjectName("thumbnailTypePushButton");
   thumbnailTypePushButton->setFlat(true);

   connect(thumbnailTypeMenu->addAction(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_BOXART)),
         SIGNAL(triggered()), this, SLOT(onBoxartThumbnailClicked()));
   connect(thumbnailTypeMenu->addAction(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_SCREENSHOT)),
         SIGNAL(triggered()), this, SLOT(onScreenshotThumbnailClicked()));
   connect(thumbnailTypeMenu->addAction(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_TITLE_SCREEN)),
         SIGNAL(triggered()), this, SLOT(onTitleThumbnailClicked()));
   connect(thumbnailTypeMenu->addAction(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_LOGO)),
         SIGNAL(triggered()), this, SLOT(onLogoThumbnailClicked()));

   thumbnailTypePushButton->setMenu(thumbnailTypeMenu);

   viewTypePushButton->setObjectName("viewTypePushButton");
   viewTypePushButton->setFlat(true);

   connect(viewTypeMenu->addAction(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_ICONS)),
         SIGNAL(triggered()), this, SLOT(onIconViewClicked()));
   connect(viewTypeMenu->addAction(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_LIST)),
         SIGNAL(triggered()), this, SLOT(onListViewClicked()));

   viewTypePushButton->setMenu(viewTypeMenu);

   gridProgressLabel->setObjectName("gridProgressLabel");

   m_gridProgressBar = new QProgressBar(m_gridProgressWidget);
   m_gridProgressBar->setSizePolicy(
         QSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred));

   zoomLabel->setObjectName("zoomLabel");

   m_zoomSlider = new QSlider(Qt::Horizontal, m_zoomWidget);
   m_zoomSlider->setMinimum(0);
   m_zoomSlider->setMaximum(100);
   m_zoomSlider->setValue(50);
   m_zoomSlider->setSizePolicy(
         QSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred));

   m_lastZoomSliderValue = m_zoomSlider->value();

   m_gridProgressWidget->setLayout(gridProgressLayout);
   gridProgressLayout->setContentsMargins(0, 0, 0, 0);
   gridProgressLayout->addSpacerItem(new QSpacerItem(
            0, 0, QSizePolicy::Expanding, QSizePolicy::Preferred));
   gridProgressLayout->addWidget(gridProgressLabel);
   gridProgressLayout->addWidget(m_gridProgressBar);

   m_playlistViewsAndFooter->layout()->addWidget(m_gridProgressWidget);

   m_zoomWidget->setLayout(zoomLayout);
   zoomLayout->setContentsMargins(0, 0, 0, 0);
   zoomLayout->addWidget(zoomLabel);
   zoomLayout->addWidget(m_zoomSlider);

   m_itemsCountLabel->setObjectName("itemsCountLabel");

   gridFooterLayout = new QHBoxLayout();
   gridFooterLayout->addWidget(m_itemsCountLabel);
   gridFooterLayout->addSpacerItem(new QSpacerItem(
            0, 0, QSizePolicy::Expanding, QSizePolicy::Preferred));
   gridFooterLayout->addWidget(m_gridProgressWidget);
   gridFooterLayout->addWidget(m_zoomWidget);
   gridFooterLayout->addWidget(thumbnailTypePushButton);
   gridFooterLayout->addWidget(viewTypePushButton);

   static_cast<QVBoxLayout*>(m_playlistViewsAndFooter->layout())
      ->addLayout(gridFooterLayout);

   m_gridProgressWidget->hide();
}

/* Configure the playlist + filesystem proxy models and the table /
 * file-table / grid views that consume them. The init list creates
 * the views; this fills in their behaviour (sort, selection, etc.)
 * and hooks them up to their models. */
void MainWindow::setupModels()
{
   m_playlistModel  = new PlaylistModel(this);
   m_proxyModel     = new PlaylistSearchProxyModel(this);
   m_proxyModel->setSourceModel(m_playlistModel);
   m_proxyModel->setSortCaseSensitivity(Qt::CaseInsensitive);
   connect(m_proxyModel, SIGNAL(searchResultsChanged()), this,
         SLOT(onPlaylistSearchResultsReady()));

   m_browseModel = new BrowseTableModel(this);

   m_tableView->setAlternatingRowColors(true);
   m_tableView->setModel(m_proxyModel);
   m_tableView->setSortingEnabled(true);
   m_tableView->verticalHeader()->setVisible(false);
   m_tableView->setSelectionBehavior(QAbstractItemView::SelectRows);
   m_tableView->setSelectionMode(QAbstractItemView::SingleSelection);
   m_tableView->setEditTriggers(
         QAbstractItemView::SelectedClicked | QAbstractItemView::EditKeyPressed);
   m_tableView->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
   m_tableView->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
   m_tableView->horizontalHeader()->setStretchLastSection(true);
   m_tableView->setWordWrap(false);

   m_fileTableView->setModel(m_browseModel);
   m_fileTableView->setContextMenuPolicy(Qt::CustomContextMenu);
   /* A header click asks the core to re-order its listing (one qsort
    * over an already gathered array); the view itself never sorts. */
   m_fileTableView->setSortingEnabled(true);
   m_fileTableView->horizontalHeader()->setSortIndicatorShown(true);
   /* Same header rule as Win32 and Cocoa: a new column starts ascending,
    * the same column again flips; the indicator always shows the core's
    * order (set from onBrowseChanged whenever a listing lands). */
   m_fileTableView->horizontalHeader()->setSortIndicator(
         (int)companion_core_browse_sort_column(ui_companion_qt_core()),
         companion_core_browse_sort_ascending(ui_companion_qt_core())
         ? Qt::AscendingOrder : Qt::DescendingOrder);
   m_fileTableView->setAlternatingRowColors(true);
   m_fileTableView->verticalHeader()->setVisible(false);
   m_fileTableView->setSelectionMode(QAbstractItemView::SingleSelection);
   m_fileTableView->setSelectionBehavior(QAbstractItemView::SelectRows);
   m_fileTableView->horizontalHeader()->setStretchLastSection(true);
   m_fileTableView->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
   m_fileTableView->setWordWrap(false);

   m_gridView->setItemDelegate(new ThumbnailDelegate(m_gridItem, this));
   m_playlistModel->setThumbnailSize(m_gridView->gridSize());
   connect(m_playlistModel, SIGNAL(thumbnailReady(QString)), this,
         SLOT(onThumbnailReady(QString)));
   connect(m_playlistModel, SIGNAL(frameReady(QString,QPixmap)), this,
         SLOT(onFrameReady(QString,QPixmap)));
   m_gridView->setModel(m_proxyModel);
   m_gridView->setSelectionModel(m_tableView->selectionModel());
}

/* Configure the QFileSystemModels and the directory tree view used
 * by the file browser. Sets entry filters (respecting the user's
 * "show hidden files" preference), points both models at the root
 * of the filesystem, and hides the size/type/date columns on the
 * tree so only names are shown. */
void MainWindow::setupFileSystemBrowser()
{
   const bool show_hidden = config_get_ptr()->bools.show_hidden_files;
   const QDir::Filters hidden_filters = show_hidden
      ? (QDir::Hidden | QDir::System)
      : static_cast<QDir::Filter>(0);

   m_dirModel->setFilter(QDir::NoDotAndDotDot | QDir::AllDirs | QDir::Drives
         | hidden_filters);

   /* Two things QFileSystemModel does per directory that the browser
    * pays for on every visit: it asks the shell for each folder's own
    * icon (a disk lookup per folder - on a big or network directory the
    * pane stalls on it), and it starts a QFileSystemWatcher on every
    * directory it has ever shown. Neither is needed here: the generic
    * folder icon is fine, and the file table is rebuilt on navigation. */
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
   m_dirModel->setOption(QFileSystemModel::DontUseCustomDirectoryIcons, true);
   m_dirModel->setOption(QFileSystemModel::DontWatchForChanges, true);
#else
   /* The icon half through the model's icon provider (Qt 5.2); the
    * watcher has no switch before 5.14. */
   if (m_dirModel->iconProvider())
      m_dirModel->iconProvider()->setOptions(
            m_dirModel->iconProvider()->options()
            | QFileIconProvider::DontUseCustomDirectoryIcons);
#endif

#if defined(Q_OS_WIN)
   m_dirModel->setRootPath("");
#else
   m_dirModel->setRootPath("/");
#endif

   m_dirTree->setModel(m_dirModel);
   connect(m_dirModel, SIGNAL(directoryLoaded(const QString&)), this,
         SLOT(onFileSystemDirLoaded(const QString&)));
   m_dirTree->setSelectionMode(QAbstractItemView::SingleSelection);
   m_dirTree->header()->setVisible(false);


   if (m_dirModel->columnCount() > 3)
   {
      m_dirTree->hideColumn(1);  /* size */
      m_dirTree->hideColumn(2);  /* type */
      m_dirTree->hideColumn(3);  /* date modified */
   }
}

/* Watching is off, so a folder changed on disk is read again by hand:
 * the model re-reads a folder once it has stopped being its root, and
 * index() adds any folders made along its path. Expansion and the
 * current item are kept. */
void MainWindow::relistFileSystemFolder(const QString &path)
{
   const QString root = m_dirModel->rootPath();
   if (path.isEmpty())
      return;
   m_dirModel->setRootPath(path == root ? QDir::homePath() : path);
   m_dirModel->setRootPath(root);
   m_dirModel->fetchMore(m_dirModel->index(path));
}

/* MIME type of a Shortcuts button being dragged, so a drop of some
 * other text onto the strip is not taken for one. */
#define QT_SHORTCUT_MIME "application/x-retroarch-shortcut"

/* The token a Shortcuts button has in desktop_menu_shortcuts_order. */
static QString qt_shortcut_key(const QToolButton *button)
{
   return button->property("shortcut_key").toString();
}

static int qt_shortcut_order_index(const QString &key)
{
   int i = companion_list_index(
         config_get_ptr()->arrays.desktop_menu_shortcuts_order,
         key.toUtf8().constData());
   return i < 0 ? INT_MAX : i;
}

/* Build the search / core-info / log dock widgets and their
 * contents, register them with the main window, and hide the log
 * dock so it stays out of the way until the user opens it. Pulled
 * out of the constructor for readability. */
void MainWindow::setupDockWidgets()
{
   settings_t *settings = config_get_ptr();
   QToolButton *searchResetButton = new QToolButton(m_searchWidget);
   qt_button_set_action_label(searchResetButton,
         MENU_ENUM_LABEL_VALUE_QT_MENU_SEARCH_CLEAR);
   connect(searchResetButton, SIGNAL(clicked()), this,
         SLOT(onSearchResetClicked()));

   m_searchWidget->setLayout(new QHBoxLayout());
   m_searchWidget->layout()->addWidget(m_searchLineEdit);
   m_searchWidget->layout()->addWidget(searchResetButton);

   qt_dock_configure(m_searchDock, "searchDock", Qt::LeftDockWidgetArea,
         MENU_ENUM_LABEL_VALUE_SEARCH, m_searchWidget);
   m_searchDock->setFixedHeight(m_searchDock->minimumSizeHint().height());

   qt_dock_add_to(this, m_searchDock);

   m_coreInfoLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
   m_coreInfoLabel->setTextFormat(Qt::RichText);
   m_coreInfoLabel->setTextInteractionFlags(Qt::TextBrowserInteraction);
   m_coreInfoLabel->setOpenExternalLinks(true);

   qt_dock_configure(m_coreInfoDock, "coreInfoDock", Qt::RightDockWidgetArea,
         MENU_ENUM_LABEL_VALUE_QT_CORE_INFO, m_coreInfoWidget);

   qt_dock_add_to(this, m_coreInfoDock);

   m_logWidget->setLayout(new QVBoxLayout());
   m_logWidget->layout()->addWidget(m_logTextEdit);
   m_logWidget->layout()->setContentsMargins(0, 0, 0, 0);

   qt_dock_configure(m_logDock, "logDock", Qt::BottomDockWidgetArea,
         MENU_ENUM_LABEL_VALUE_QT_LOG, m_logWidget);

   qt_dock_add_to(this, m_logDock);

   /* Hide the log by default; qt_dock_layout_restore() shows it again
    * when the user saved their dock positions with it visible. */
   m_logDock->hide();

   /* Shortcuts shares the left dock column with Search/Core. Split it
    * vertically with Search so its contents never claim a new column
    * from the central workspace. */
   m_shortcutsDock->setObjectName("shortcutsDock");
   m_shortcutsDock->setProperty("default_area", Qt::LeftDockWidgetArea);
   m_shortcutsDock->setProperty("menu_text",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS));
   /* No vertical margins: one 36 px button row should be as compact as
    * the existing Search dock. Keep only the small horizontal inset. */
   m_shortcutsLayout->setContentsMargins(2, 2, 2, 2);
   m_shortcutsLayout->setSpacing(2);
   m_shortcutsWidget->setLayout(m_shortcutsLayout);
   m_shortcutsScrollArea->setWidget(m_shortcutsWidget);
   m_shortcutsScrollArea->setWidgetResizable(false);
   m_shortcutsScrollArea->setSizeAdjustPolicy(QAbstractScrollArea::AdjustIgnored);
   m_shortcutsScrollArea->setMinimumHeight(40);
   m_shortcutsScrollArea->setFrameShape(QFrame::NoFrame);
   m_shortcutsScrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
   m_shortcutsScrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
   m_shortcutsScrollArea->setMinimumWidth(0);
   m_shortcutsScrollArea->setSizePolicy(QSizePolicy::Ignored,
         QSizePolicy::Preferred);
   m_shortcutsScrollLeft->setArrowType(Qt::LeftArrow);
   m_shortcutsScrollRight->setArrowType(Qt::RightArrow);
   /* Match the complete one-row content height: 36 px buttons plus the
    * 2 px top and bottom layout margins. */
   m_shortcutsScrollLeft->setFixedSize(16, 40);
   m_shortcutsScrollRight->setFixedSize(16, 40);
   m_shortcutsScrollLeft->setAutoRaise(true);
   m_shortcutsScrollRight->setAutoRaise(true);
   m_shortcutsScrollLeft->setFocusPolicy(Qt::NoFocus);
   m_shortcutsScrollRight->setFocusPolicy(Qt::NoFocus);
   m_shortcutsScrollLeft->hide();
   m_shortcutsScrollRight->hide();
   m_shortcutsContainerLayout->setContentsMargins(0, 0, 0, 0);
   m_shortcutsContainerLayout->setSpacing(0);
   m_shortcutsContainerLayout->addWidget(m_shortcutsScrollLeft);
   m_shortcutsContainerLayout->addWidget(m_shortcutsScrollArea, 1);
   m_shortcutsContainerLayout->addWidget(m_shortcutsScrollRight);
   m_shortcutsContainer->setLayout(m_shortcutsContainerLayout);
   m_shortcutsContainer->setMinimumHeight(40);
   m_shortcutsDock->setMinimumWidth(0);
   m_shortcutsDock->setWidget(m_shortcutsContainer);
   /* Allow restoring removed dock shortcuts from unused space as well as
    * from an existing shortcut button. The viewport is a separate widget
    * owned by QScrollArea, so it needs its own context-menu policy. */
   m_shortcutsContainer->setContextMenuPolicy(Qt::CustomContextMenu);
   m_shortcutsScrollArea->viewport()->setContextMenuPolicy(Qt::CustomContextMenu);
   m_shortcutsWidget->setContextMenuPolicy(Qt::CustomContextMenu);
   connect(m_shortcutsContainer, SIGNAL(customContextMenuRequested(QPoint)), this,
         SLOT(onDockShortcutContextMenu(QPoint)));
   connect(m_shortcutsScrollArea->viewport(), SIGNAL(customContextMenuRequested(QPoint)), this,
         SLOT(onDockShortcutContextMenu(QPoint)));
   connect(m_shortcutsWidget, SIGNAL(customContextMenuRequested(QPoint)), this,
         SLOT(onDockShortcutContextMenu(QPoint)));
   connect(m_shortcutsScrollLeft, SIGNAL(clicked()), this, SLOT(onShortcutScrollLeft()));
   connect(m_shortcutsScrollRight, SIGNAL(clicked()), this, SLOT(onShortcutScrollRight()));
   /* A row is 36 px buttons, 2 px inter-button spacing and 2 px top/bottom
    * margins. The dock is sized after the complete dock layout is built. */
   m_shortcutsDock->setMinimumHeight(0);
   qt_dock_add_to(this, m_shortcutsDock);
   splitDockWidget(m_searchDock, m_shortcutsDock, Qt::Vertical);

   /* The built-ins come from the shared table every companion uses;
    * Qt adds its pinned Settings pages. One order row holds both. */
   {
      unsigned char order[COMPANION_SHORTCUT_COUNT];
      size_t i;
      companion_shortcuts_order(settings, order);
      for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
         addBuiltinShortcutButton(order[i]);
   }
#ifdef HAVE_MENU
   {
      QStringList pins = QString::fromUtf8(
            settings->arrays.desktop_menu_shortcuts_pins).split(QLatin1Char(','));
      int i;
      for (i = 0; i < pins.count(); i++)
         if (!pins.at(i).isEmpty())
            addPinnedShortcutButton(pins.at(i));
   }
#endif
   std::stable_sort(m_shortcutButtons.begin(), m_shortcutButtons.end(),
         [](const QToolButton *a, const QToolButton *b)
         {
            return qt_shortcut_order_index(qt_shortcut_key(a))
                 < qt_shortcut_order_index(qt_shortcut_key(b));
         });
   layoutShortcutButtons();
   refreshShortcutButtons();
}

/* A 36 px icon button on the strip, draggable to reorder; @key is its
 * token in desktop_menu_shortcuts_order. */
QToolButton *MainWindow::addShortcutButton(const QString &key,
      const QIcon &icon, const QString &tip)
{
   QToolButton *button = new QToolButton(m_shortcutsWidget);
   button->setObjectName(QStringLiteral("shortcut_") + key);
   button->setProperty("shortcut_key", key);
   button->setToolButtonStyle(Qt::ToolButtonIconOnly);
   button->setAutoRaise(true);
   button->setFocusPolicy(Qt::NoFocus);
   button->setIcon(icon);
   button->setIconSize(QSize(32, 32));
   button->setFixedSize(36, 36);
   button->setToolTip(tip);
   button->setContextMenuPolicy(Qt::CustomContextMenu);
   button->setAcceptDrops(true);
   button->installEventFilter(this);
   connect(button, SIGNAL(customContextMenuRequested(QPoint)), this,
         SLOT(onDockShortcutContextMenu(QPoint)));
   connect(button, SIGNAL(clicked()), this, SLOT(onShortcutButtonClicked()));
   m_shortcutButtons.append(button);
   return button;
}

/* Built-in shortcut @i of the shared table, unless the user removed
 * it or this build has nothing behind it. */
QToolButton *MainWindow::addBuiltinShortcutButton(size_t i)
{
   const companion_shortcut_t *sc = companion_shortcut_get(i);
   settings_t *settings           = config_get_ptr();
   char icon[PATH_MAX_LENGTH];
   QToolButton *button;
   if (!sc || companion_shortcut_removed(settings, i))
      return NULL;
#if !(defined(HAVE_MENU) && (defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)))
   /* No Shader Parameters window in this build: no button for it. */
   if (     sc->kind == COMPANION_SHORTCUT_WINDOW
         && sc->target == COMPANION_WINDOW_SHADER_PARAMS)
      return NULL;
#endif
   /* No cheats in this build: no button for them */
   if (     sc->kind == COMPANION_SHORTCUT_WINDOW
         && sc->target == COMPANION_WINDOW_CHEATS
         && !companion_cheats_available())
      return NULL;
   icon[0] = '\0';
   companion_shortcut_icon_path(settings, i, icon, sizeof(icon));
   button = addShortcutButton(QString::fromUtf8(sc->key),
         qt_monochrome_icon(QString::fromUtf8(icon)),
         msg_hash_to_str((enum msg_hash_enums)sc->label));
   button->setProperty("shortcut_index", (int)i);
   return button;
}

#ifdef HAVE_MENU
QToolButton *MainWindow::addPinnedShortcutButton(const QString &id)
{
   QString label = m_viewOptionsDialog->shortcutLabel(id);
   QToolButton *button;
   if (label.isEmpty())
      return NULL;
   button = addShortcutButton(QStringLiteral("settings:") + id,
         m_viewOptionsDialog->shortcutIcon(id), label);
   button->setProperty("settings_shortcut_id", id);
   return button;
}
#endif

/* Wire up signal/slot connections for the main window's child
 * widgets and self-emitted signals. Pulled out of the constructor
 * to keep that body readable. All connections operate on already-
 * constructed members of MainWindow; no parameters needed. */
void MainWindow::setupSignalConnections()
{
   settings_t *settings              = config_get_ptr();
   const char *path_dir_menu_content = settings->paths.directory_menu_content;

#ifdef HAVE_MENU
   connect(m_viewOptionsDialog, SIGNAL(pinShortcutRequested(QString)), this,
         SLOT(onPinSettingsShortcut(QString)));
#endif
   connect(m_searchLineEdit, SIGNAL(returnPressed()), this,
         SLOT(onSearchEnterPressed()));
   connect(m_searchLineEdit, SIGNAL(textEdited(const QString&)), this,
         SLOT(onSearchLineEditEdited(const QString&)));
   connect(m_searchDebounceTimer, SIGNAL(timeout()), this,
         SLOT(onSearchEnterPressed()));
   connect(m_timer, SIGNAL(timeout()), this, SLOT(onTimeout()));
   connect(m_cycleFocusTimer, SIGNAL(timeout()), this, SLOT(onCycleReturnFocus()));
   connect(m_loadCoreWindow, SIGNAL(coreLoaded()), this,
         SLOT(onCoreLoaded()));
   connect(m_loadCoreWindow, SIGNAL(windowClosed()), this,
         SLOT(onCoreLoadWindowClosed()));
   connect(m_listWidget, SIGNAL(currentItemChanged(QListWidgetItem*,
               QListWidgetItem*)), this,
         SLOT(onCurrentListItemChanged(QListWidgetItem*, QListWidgetItem*)));
   connect(m_startCorePushButton, SIGNAL(clicked()), this,
         SLOT(onStartCoreClicked()));
   connect(m_coreInfoPushButton, SIGNAL(clicked()), m_coreInfoDialog,
         SLOT(showCoreInfo()));
   connect(m_runPushButton, SIGNAL(clicked()), this, SLOT(onRunClicked()));
   connect(m_stopPushButton, SIGNAL(clicked()), this, SLOT(onStopClicked()));
   connect(m_dirTree, SIGNAL(itemsSelected(QModelIndexList)), this,
         SLOT(onTreeViewItemsSelected(QModelIndexList)));
   connect(m_dirTree, SIGNAL(customContextMenuRequested(const QPoint&)), this,
         SLOT(onFileBrowserTreeContextMenuRequested(const QPoint&)));
   connect(m_fileTableView, SIGNAL(customContextMenuRequested(const QPoint&)),
         this, SLOT(onFileBrowserTableContextMenuRequested(const QPoint&)));
   connect(m_listWidget, SIGNAL(customContextMenuRequested(const QPoint&)), this,
         SLOT(onPlaylistWidgetContextMenuRequested(const QPoint&)));
   connect(m_launchWithComboBox, SIGNAL(currentIndexChanged(int)), this,
         SLOT(onLaunchWithComboBoxIndexChanged(int)));
   connect(m_zoomSlider, SIGNAL(valueChanged(int)), this,
         SLOT(onZoomValueChanged(int)));
   m_dirTree->setCurrentIndex(m_dirModel->index(path_dir_menu_content));
   m_dirTree->scrollTo(m_dirTree->currentIndex(), QAbstractItemView::PositionAtTop);
   m_dirTree->expand(m_dirTree->currentIndex());

   /* must use queued connection */
   connect(this, SIGNAL(scrollToDownloads(QString)), this,
         SLOT(onDownloadScroll(QString)), Qt::QueuedConnection);
   connect(this, SIGNAL(scrollToDownloadsAgain(QString)), this,
         SLOT(onDownloadScrollAgain(QString)), Qt::QueuedConnection);

   connect(m_playlistThumbnailDownloadProgressDialog, SIGNAL(canceled()),
         m_playlistThumbnailDownloadProgressDialog, SLOT(cancel()));
   connect(m_playlistThumbnailDownloadProgressDialog, SIGNAL(canceled()),
         this, SLOT(onPlaylistThumbnailDownloadCanceled()));

   connect(m_thumbnailDownloadProgressDialog, SIGNAL(canceled()),
         m_thumbnailDownloadProgressDialog, SLOT(cancel()));
   connect(m_thumbnailDownloadProgressDialog, SIGNAL(canceled()),
         this, SLOT(onThumbnailDownloadCanceled()));

   connect(this, SIGNAL(itemChanged()), this, SLOT(onItemChanged()));

   m_thumbnailTimer->setSingleShot(true);
   connect(m_thumbnailTimer, SIGNAL(timeout()), this, SLOT(updateVisibleItems()));

   m_persistTimer->setSingleShot(true);
   m_persistTimer->setInterval(250);
   connect(m_persistTimer, SIGNAL(timeout()), this, SLOT(persistSettings()));

   /* TODO: Handle scroll and resize differently. */
   connect(m_gridView, SIGNAL(visibleItemsChangedMaybe()),
         this, SLOT(startTimer()));

   connect(m_tableView->selectionModel(),
         SIGNAL(currentChanged(const QModelIndex&, const QModelIndex&)), this,
         SLOT(onCurrentItemChanged(const QModelIndex&)));
   connect(m_fileTableView->selectionModel(),
         SIGNAL(currentChanged(const QModelIndex&, const QModelIndex&)), this,
         SLOT(onCurrentFileChanged(const QModelIndex&)));

   connect(m_gridView, SIGNAL(doubleClicked(const QModelIndex&)), this,
         SLOT(onContentItemDoubleClicked(const QModelIndex&)));
   connect(m_tableView, SIGNAL(doubleClicked(const QModelIndex&)), this,
         SLOT(onContentItemDoubleClicked(const QModelIndex&)));
   connect(m_fileTableView, SIGNAL(doubleClicked(const QModelIndex&)), this,
         SLOT(onFileDoubleClicked(const QModelIndex&)));

   connect(m_playlistModel, SIGNAL(playlistsLoaded()),
         this, SLOT(onPlaylistModelLoaded()));
   connect(m_playlistModel, SIGNAL(dataChanged(const QModelIndex&,
               const QModelIndex&, const QVector<int>&)), this,
         SLOT(onCurrentTableItemDataChanged(const QModelIndex&,
               const QModelIndex&, const QVector<int>&)));

   /* Make sure these use an auto connection so it will be queued if
    * called from a different thread (some facilities in RA log
    * messages from other threads) */
   connect(this, SIGNAL(gotLogMessage(const QString&)), this,
         SLOT(onGotLogMessage(const QString&)), Qt::AutoConnection);
   connect(this, SIGNAL(gotStatusMessage(QString,unsigned,unsigned,bool)),
         this, SLOT(onGotStatusMessage(QString,unsigned,unsigned,bool)),
         Qt::AutoConnection);
   connect(this, SIGNAL(gotReloadPlaylists()), this,
         SLOT(onGotReloadPlaylists()), Qt::AutoConnection);
#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   connect(this, SIGNAL(gotReloadShaderParams()), this,
         SLOT(onGotReloadShaderParams()), Qt::AutoConnection);
#endif
#endif

   /* These are always queued */
   connect(this, SIGNAL(showErrorMessageDeferred(QString)), this,
         SLOT(onShowErrorMessage(QString)), Qt::QueuedConnection);
   connect(this, SIGNAL(showInfoMessageDeferred(QString)), this,
         SLOT(onShowInfoMessage(QString)), Qt::QueuedConnection);
   connect(m_coreUpdaterTable, SIGNAL(customContextMenuRequested(const QPoint&)),
         this, SLOT(onCoreUpdaterTableContextMenuRequested(const QPoint&)));
   connect(m_coreUpdaterTable, SIGNAL(doubleClicked(const QModelIndex&)),
         this, SLOT(onUpdaterTableDoubleClicked(const QModelIndex&)));

}

MainWindow::~MainWindow()
{
   qApp->removeEventFilter(m_windowCycleFilter);
#ifdef HAVE_MENU
   if (m_viewOptionsDialog)
      m_viewOptionsDialog->applyCurrentCategory();
#endif
   if (m_playlistSearchCancel)
      m_playlistSearchCancel->storeRelease(1);
#ifdef QT_ONLINE_UPDATER
   file_list_free(m_updaterList);
#endif
   /* the Quick Menu windows are top-level windows of their own */
   delete m_coreOptionsDialog;
   delete m_controlsDialog;
#ifdef HAVE_CHEATS
   delete m_cheatsDialog;
#endif
#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   delete m_shaderParamsDialog;
#endif
#endif
}

void MainWindow::startTimer()
{
   if (m_thumbnailTimer->isActive())
   {
      m_thumbnailTimer->stop();
      m_thumbnailTimer->start(50);
   }
   else
      m_thumbnailTimer->start(50);
}

void MainWindow::updateVisibleItems()
{
   if (     m_currentBrowser == BROWSER_TYPE_PLAYLISTS
         && m_viewType       == VIEW_TYPE_ICONS)
   {
      size_t i;
      QVector<QModelIndex> indexes = m_gridView->visibleIndexes();
      size_t _len                  = indexes.size();
      for (i = 0; i < _len; i++)
         m_playlistModel->loadThumbnail(
               m_proxyModel->mapToSource(indexes.at(i)));
   }
}

void MainWindow::setThumbnailCacheLimit(int count)
{
   if (count < 1)
      count = 0;

   m_playlistModel->setThumbnailCacheLimit(count);
}

void MainWindow::onFileSystemDirLoaded(const QString &path)
{
   if (path.isEmpty() || m_pendingDirScrollPath.isEmpty())
      return;

   if (QDir(path) == QDir(m_pendingDirScrollPath))
   {
      m_pendingDirScrollPath = QString();

      emit scrollToDownloads(path);
   }
}

void MainWindow::onThumbnailsChanged(const QString &playlistPath)
{
   int i;
   PlaylistEntry entry;
   /* All Playlists shows rows of every playlist */
   if (     !currentPlaylistIsAll()
         && (   playlistPath.isEmpty()
             || QFileInfo(getCurrentPlaylistPath())
             != QFileInfo(playlistPath)))
      return;
   m_playlistModel->clearThumbnailPaths();
   updateVisibleItems();
   m_gridView->viewport()->update();
   if (m_currentBrowser != BROWSER_TYPE_PLAYLISTS)
      return;
   /* The selection's panes: only one whose file changed is shown
    * again, so an image already there (or playing) stays. */
   entry = getCurrentContentEntry();
   if (entry.path.isEmpty())
      return;
   for (i = 0; i < 4; i++)
   {
      QString path = m_playlistModel->getThumbnailPath(
            entry, qt_thumbnail_subdirs[i]);
      if (path != m_sidebarPending[i])
         showSidebarImage(i, path, m_sidebarAcceptDrop);
   }
}

/* workaround for columns being resized */
/* The core's listing landed (enumerated off the UI thread): show it. */
void MainWindow::onBrowseChanged()
{
   /* Re-entrancy guard: a reset must never come back in here through
    * the view (sort, selection) while the previous one is on the stack. */
   static bool in_reload = false;
   if (in_reload)
      return;
   in_reload = true;
   m_browseModel->reload();
   in_reload = false;
   {
      QHeaderView *hdr = m_fileTableView->horizontalHeader();
      companion_core_t *core = ui_companion_qt_core();
      /* Column widths saved before a navigation come back once; the
       * saved state also carries a sort indicator, which must not win
       * over the order the core is actually in (a header click lands
       * here too, and restoring the old indicator undid every click). */
      if (!m_fileTableHeaderState.isEmpty())
      {
         hdr->restoreState(m_fileTableHeaderState);
         m_fileTableHeaderState.clear();
      }
      hdr->blockSignals(true);
      hdr->setSortIndicator((int)companion_core_browse_sort_column(core),
            companion_core_browse_sort_ascending(core)
            ? Qt::AscendingOrder : Qt::DescendingOrder);
      hdr->blockSignals(false);
   }
   setCoreActions();
}

QVector<QPair<QString, QString> > MainWindow::getPlaylists()
{
   size_t i;
   QVector<QPair<QString, QString> > playlists;
   size_t _len  = m_listWidget->count();

   for (i = 0; i < _len; i++)
   {
      QString label, path;
      QPair<QString, QString> pair;
      QListWidgetItem *item = m_listWidget->item(i);

      if (!item)
         continue;

      label       = item->text();
      path        = item->data(Qt::UserRole).toString();

      pair.first  = label;
      pair.second = path;

      playlists.append(pair);
   }

   return playlists;
}

void MainWindow::onItemChanged()
{
   QModelIndex index = getCurrentContentIndex();
   m_playlistModel->reloadThumbnail(index);
   onCurrentItemChanged(index);
}

QString MainWindow::getSpecialPlaylistPath(SpecialPlaylist playlist)
{
   switch (playlist)
   {
      case SPECIAL_PLAYLIST_HISTORY:
         if (m_historyPlaylistsItem)
            return m_historyPlaylistsItem->data(Qt::UserRole).toString();
         break;
      default:
         break;
   }

   return QString();
}

void MainWindow::onIconViewClicked() { setCurrentViewType(VIEW_TYPE_ICONS); }
void MainWindow::onListViewClicked() { setCurrentViewType(VIEW_TYPE_LIST);  }

void MainWindow::onBoxartThumbnailClicked()
{
   setCurrentThumbnailType(THUMBNAIL_TYPE_BOXART);
}

void MainWindow::onScreenshotThumbnailClicked()
{
   setCurrentThumbnailType(THUMBNAIL_TYPE_SCREENSHOT);
}

void MainWindow::onTitleThumbnailClicked()
{
   setCurrentThumbnailType(THUMBNAIL_TYPE_TITLE_SCREEN);
}

void MainWindow::onLogoThumbnailClicked()
{
   setCurrentThumbnailType(THUMBNAIL_TYPE_LOGO);
}

void MainWindow::setIconViewZoom(int zoom_val)
{
   m_zoomSlider->setValue(zoom_val);
}

void MainWindow::onZoomValueChanged(int zoom_val)
{
   int new_size = 0;
   if (zoom_val < 50)
      new_size  = exp_scale(lerp(0, 49, 25, 49, zoom_val)
		/ 50.0, 102, 256);
   else
      new_size  = exp_scale(zoom_val / 100.0, 256, 1024);
   m_gridView->setGridSize(new_size);
   m_playlistModel->setThumbnailSize(new_size);
   m_lastZoomSliderValue = zoom_val;
}

void MainWindow::showWelcomeScreen()
{
   bool dont_ask             = false;
   bool answer               = false;

   if (!config_get_ptr()->bools.desktop_menu_show_welcome_screen)
      return;

   const QString welcome_txt = QString(""
      "Welcome to the RetroArch Desktop Menu!<br>\n"
      "<br>\n"
      "The Desktop Menu provides a Qt-based WIMP (windows, icons, menus, pointer) interface "
	  "that's functional for launching content and managing playlists.<br>\n"
      "<br>\n"
      "Settings can be configured via &ldquo;View -> Settings...&rdquo; in Desktop Mode window, "
	  "or &ldquo;Main Menu -> Settings&rdquo; in the 10-foot user interface (aka big picture mode) window"
	  "— both access the same settings. But many actions only function in the 10-foot UI, including "
	  "these default hotkey assignments:\n"
      "<ul>\n"
      "<li>F1  - Switches the current display between menu and content</li>\n"
      "<li>F5  - Bring the Desktop Menu back if closed</li>\n"
      "<li>F   - Switch between fullscreen and windowed display modes</li>\n"
      "<li>Esc - Exit RetroArch</li>\n"
      "</ul>\n"
      "\n"
      "For more hotkeys and their assignments, see:<br>\n"
      "View -> Settings... -> Input -> Hotkeys [tab]<br>\n"
      "<br>\n"
      "Documentation for RetroArch, libretro and cores:<br>\n"
      "<a href=\"https://docs.libretro.com/\">https://docs.libretro.com/</a>");

   answer = showMessageBox(welcome_txt,
         MainWindow::MSGBOX_TYPE_QUESTION_OKCANCEL, Qt::ApplicationModal,
         true, &dont_ask);

   if (answer && dont_ask)
      config_get_ptr()->bools.desktop_menu_show_welcome_screen = false;
}

const QString& MainWindow::customThemeString() const
{
   return m_customThemeString;
}

bool MainWindow::setCustomThemeFile(QString filePath)
{
   QByteArray pathArray;
   const char *path_data;
   void   *buf  = NULL;
   int64_t len  = 0;

   if (filePath.isEmpty())
   {
      QMessageBox::critical(this,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CUSTOM_THEME),
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FILE_PATH_IS_BLANK));
      return false;
   }

   pathArray = filePath.toUtf8();
   path_data = pathArray.constData();

   if (!filestream_exists(path_data))
   {
      QMessageBox::critical(this,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CUSTOM_THEME),
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FILE_DOES_NOT_EXIST));
      return false;
   }

   if (!filestream_read_file(path_data, &buf, &len))
   {
      QMessageBox::critical(this,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CUSTOM_THEME),
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FILE_READ_OPEN_FAILED));
      return false;
   }

   if (len <= 0)
   {
      free(buf);
      QMessageBox::critical(this,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CUSTOM_THEME),
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_FILE_IS_EMPTY));
      return false;
   }

   setCustomThemeString(QString::fromUtf8(static_cast<const char*>(buf),
            static_cast<int>(len)));
   free(buf);
   return true;
}

void MainWindow::setCustomThemeString(QString qss) { m_customThemeString = qss;}

bool MainWindow::showMessageBox(QString msg, MessageBoxType msgType,
      Qt::WindowModality modality, bool show_dont_ask, bool *dont_ask)
{
   QCheckBox *checkbox               = NULL;
   QPointer<QMessageBox> msg_box_ptr = new QMessageBox(this);
   QMessageBox             *msg_box  = msg_box_ptr.data();

   msg_box->setWindowModality(modality);
   msg_box->setTextFormat(Qt::RichText);
   msg_box->setTextInteractionFlags(Qt::TextBrowserInteraction);

   if (show_dont_ask)
   {
      checkbox = new QCheckBox(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DONT_SHOW_AGAIN), msg_box);
      /* QMessageBox::setCheckBox() is available since 5.2 */
      msg_box->setCheckBox(checkbox);
   }

   switch (msgType)
   {
      case MSGBOX_TYPE_INFO:
         msg_box->setIcon(QMessageBox::Information);
         msg_box->setWindowTitle(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_INFORMATION));
         break;
      case MSGBOX_TYPE_WARNING:
         msg_box->setIcon(QMessageBox::Warning);
         msg_box->setWindowTitle(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_WARNING));
         break;
      case MSGBOX_TYPE_ERROR:
         msg_box->setIcon(QMessageBox::Critical);
         msg_box->setWindowTitle(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_ERROR));
         break;
      case MSGBOX_TYPE_QUESTION_YESNO:
         msg_box->setIcon(QMessageBox::Question);
         msg_box->setWindowTitle(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_QUESTION));
         msg_box->setStandardButtons(QMessageBox::Yes | QMessageBox::No);
         break;
      case MSGBOX_TYPE_QUESTION_OKCANCEL:
         msg_box->setIcon(QMessageBox::Question);
         msg_box->setWindowTitle(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_QUESTION));
         msg_box->setStandardButtons(QMessageBox::Ok | QMessageBox::Cancel);
         break;
      default:
         break;
   }

   msg_box->setText(msg);
   msg_box->exec();

   if (!msg_box_ptr)
      return true;

   int key = msg_box->result();
   if (
            key != QMessageBox::Ok
         && key != QMessageBox::Yes)
      return false;

   if (checkbox && dont_ask)
         *dont_ask = checkbox->isChecked();

   return true;
}

void MainWindow::onFileBrowserTableContextMenuRequested(const QPoint &pos)
{
   QModelIndex index = m_fileTableView->indexAt(pos);
   QString targetPath;
   QString targetName;
   QFileInfo targetInfo;
   QMenu menu(m_fileTableView);
   QAction *restoreAction = NULL;
   QAction *deleteAction;
   QAction *selectedAction;
   QByteArray targetPathArray;
   bool isBackup;
   bool isDirectory;
   bool core_loaded = false;

   if (!index.isValid())
      return;

   targetPath = m_browseModel->pathAt(index);
   targetName = m_browseModel->data(index.sibling(index.row(), 0),
         Qt::DisplayRole).toString();
   /* Never offer destructive actions for the parent-directory entry or
    * a filesystem root. */
   if (targetPath.isEmpty() || targetName == QStringLiteral("..")
         || targetName == QStringLiteral("."))
      return;

   targetInfo.setFile(targetPath);
   isDirectory = m_browseModel->isDirAt(index);
   if (isDirectory && !targetInfo.isSymLink() && QDir(targetPath).isRoot())
      return;
   isBackup = !isDirectory
         && targetInfo.suffix().compare("lcbk", Qt::CaseInsensitive) == 0;

   m_fileTableView->setCurrentIndex(index);
   if (isBackup)
      restoreAction = menu.addAction(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_CORE_RESTORE_BACKUP_LIST));
   deleteAction = menu.addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE));
   selectedAction = menu.exec(m_fileTableView->viewport()->mapToGlobal(pos));

   if (!selectedAction)
      return;

   targetPathArray = QDir::toNativeSeparators(targetPath).toUtf8();
   if (selectedAction == restoreAction && restoreAction)
   {
      settings_t *settings = config_get_ptr();
      if (!task_push_core_restore(targetPathArray.constData(),
               settings->paths.directory_libretro, &core_loaded, true, NULL))
         return;
   }
   else if (selectedAction == deleteAction)
   {
      QString title = isBackup
         ? QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_DELETE_BACKUP_LIST)) : QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE));
      QString message = (isBackup
            ? QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE_BACKUP_CONFIRM))
            : (isDirectory
               ? QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE_FOLDER_CONFIRM))
               : QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE_FILE_CONFIRM)))).arg(targetName);

      if (QMessageBox::question(this, title, message,
               QMessageBox::Yes | QMessageBox::No,
               QMessageBox::No) != QMessageBox::Yes)
         return;

      /* removed off the UI thread; onBrowseDeleteFinished tells */
      if (companion_core_browse_delete(ui_companion_qt_core(),
               targetPathArray.constData()))
         m_pendingDeletes.insert(QString::fromUtf8(targetPathArray),
               (isDirectory ? 1 : 0) | (isBackup ? 2 : 0));
   }
}

void MainWindow::onBrowseDeleteFinished(QString path, bool ok)
{
   int kind         = m_pendingDeletes.take(path);
   bool isDirectory = (kind & 1) != 0;
   bool isBackup    = (kind & 2) != 0;
   QString title    = QString(msg_hash_to_str(isBackup
            ? MENU_ENUM_LABEL_VALUE_CORE_DELETE_BACKUP_LIST
            : MENU_ENUM_LABEL_VALUE_QT_DELETE));

   if (!ok)
   {
      QMessageBox::critical(this, title,
            QString(msg_hash_to_str(isDirectory
                  ? MENU_ENUM_LABEL_VALUE_QT_DELETE_FOLDER_FAILED
                  : MENU_ENUM_LABEL_VALUE_QT_DELETE_FILE_FAILED)).arg(path));
      if (isDirectory)
         relistFileSystemFolder(QFileInfo(path).absolutePath());
      return;
   }
#ifdef HAVE_CORE_SIGNATURES
   if (isBackup)
      core_install_drop_sig(path.toUtf8().constData());
#endif
   /* the folder tree lists folders only */
   if (isDirectory)
      relistFileSystemFolder(QFileInfo(path).absolutePath());
   QMessageBox::information(this, title, msg_hash_to_str(isBackup
            ? MENU_ENUM_LABEL_VALUE_QT_DELETE_BACKUP_DONE
            : isDirectory ? MENU_ENUM_LABEL_VALUE_QT_DELETE_FOLDER_DONE
                          : MENU_ENUM_LABEL_VALUE_QT_DELETE_FILE_DONE));
}

void MainWindow::onFileBrowserTreeContextMenuRequested(const QPoint&)
{
#ifdef HAVE_LIBRETRODB
   QPointer<QAction> action;
   QList<QAction*> actions;
   QScopedPointer<QAction> scanAction;
   QString currentDirString      = QDir::toNativeSeparators(
         m_dirModel->filePath(m_dirTree->currentIndex()));
   QByteArray dirArray;
   const char *fullpath          = NULL;

   if (currentDirString.isEmpty())
      return;

   dirArray = currentDirString.toUtf8();
   fullpath = dirArray.constData();

   if (!path_is_directory(fullpath))
      return;

   /* Default NULL parameter for parent wasn't added until 5.7 */
   scanAction.reset(new QAction(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SCAN_DIRECTORY), 0));

   actions.append(scanAction.data());

   if (!(action = QMenu::exec(actions, QCursor::pos(), NULL, m_dirTree)))
      return;

   companion_core_request_scan(ui_companion_qt_core(), fullpath);
#endif
}

void MainWindow::onScanDirectoryClicked()
{
   QString dir = QFileDialog::getExistingDirectory(this,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SCAN_DIRECTORY),
         QString(), QFileDialog::ShowDirsOnly);
   QByteArray dirArray;

   if (dir.isEmpty())
      return;

   dirArray = QDir::toNativeSeparators(dir).toUtf8();
   companion_core_request_scan(ui_companion_qt_core(),
         dirArray.constData());
}

void MainWindow::onQuitRetroArchClicked()
{
   companion_core_event_command(ui_companion_qt_core(), CMD_EVENT_QUIT);
}

void MainWindow::showStatusMessage(QString msg,
      unsigned priority, unsigned duration, bool flush)
{
   emit gotStatusMessage(msg, priority, duration, flush);
}

void MainWindow::onGotStatusMessage(
      QString msg, unsigned priority, unsigned duration, bool flush)
{
   QStatusBar *status = statusBar();

   if (msg.isEmpty() || !status)
      return;

   if (status->currentMessage().isEmpty() || flush)
   {
      if (m_statusMessageElapsedTimer.elapsed() >= STATUS_MSG_THROTTLE_MSEC)
      {
         qint64 msg_duration;
         int msec_duration  = 0;
         /* QScreen, and a refresh rate to ask it for, are Qt 5. Qt 4
          * has no way to ask, so it takes the second below - which is
          * also what Qt 5 takes when there is no screen to ask. */
#if QT_VERSION >= QT_VERSION_CHECK(5, 0, 0)
         {
            QScreen *screen = qApp->primaryScreen();
            if (screen)
               msec_duration = (duration / screen->refreshRate()) * 1000;
         }
#endif
         if (msec_duration <= 0)
            msec_duration   = 1000;
         msg_duration       = ((msec_duration) > (STATUS_MSG_THROTTLE_MSEC) ? (msec_duration) : (STATUS_MSG_THROTTLE_MSEC));
         m_statusMessageElapsedTimer.restart();
         status->showMessage(msg, msg_duration);
      }
   }
}

void MainWindow::deferReloadShaderParams()
{
#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   emit gotReloadShaderParams();
#endif
#endif
}

void MainWindow::onShaderParamsClicked()
{
#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   if (!m_shaderParamsDialog)
      return;
   updateQuickMenuOpacity();
   m_shaderParamsDialog->show();
   m_shaderParamsDialog->refresh();
#endif
#endif
}

void MainWindow::onGotReloadShaderParams()
{
#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   if (m_shaderParamsDialog && m_shaderParamsDialog->isVisible())
      m_shaderParamsDialog->reload();
#endif
#endif
}

/* The cycle's window, and back; NULL / INACTIVE for any other */
QWidget *MainWindow::cycleWidget(enum companion_cycle_window window)
{
   switch (window)
   {
      case COMPANION_CYCLE_MAIN:
         return this;
      case COMPANION_CYCLE_CORE_OPTIONS:
         return m_coreOptionsDialog;
      case COMPANION_CYCLE_CONTROLS:
         return m_controlsDialog;
      case COMPANION_CYCLE_SHADERS:
#if defined(HAVE_MENU) && (defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL))
         return m_shaderParamsDialog;
#else
         break;
#endif
      case COMPANION_CYCLE_CHEATS:
#ifdef HAVE_CHEATS
         return m_cheatsDialog;
#else
         break;
#endif
      default:
         break;
   }
   return NULL;
}

enum companion_cycle_window MainWindow::cycleWindowOf(const QObject *obj)
{
   unsigned i;
   if (!obj)
      return COMPANION_CYCLE_INACTIVE;
   for (i = COMPANION_CYCLE_MAIN; i <= COMPANION_CYCLE_CHEATS; i++)
      if (obj == cycleWidget((enum companion_cycle_window)i))
         return (enum companion_cycle_window)i;
   return COMPANION_CYCLE_INACTIVE;
}

/* The toggle hotkey: the shared cycle picks the window (see
 * companion_core_cycle_step), this shows it */
void MainWindow::toggleWindowCycle(bool fromRetroArch)
{
   companion_core_t *core = ui_companion_qt_core();
   enum companion_cycle_window showWindow, hideWindow;
   unsigned windows = COMPANION_CYCLE_MASK(COMPANION_CYCLE_MAIN);
   QWidget *target;
   QWidget *oldWindow;
   m_cycleFocusTimer->stop();

   if (m_coreOptionsDialog)
      windows |= COMPANION_CYCLE_MASK(COMPANION_CYCLE_CORE_OPTIONS);
   if (m_controlsDialog)
      windows |= COMPANION_CYCLE_MASK(COMPANION_CYCLE_CONTROLS);
#if defined(HAVE_MENU) && (defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL))
   if (m_shaderParamsDialog)
      windows |= COMPANION_CYCLE_MASK(COMPANION_CYCLE_SHADERS);
#endif
#ifdef HAVE_CHEATS
   if (m_cheatsDialog)
      windows |= COMPANION_CYCLE_MASK(COMPANION_CYCLE_CHEATS);
#endif

   if (!companion_core_cycle_step(core, fromRetroArch, windows, &showWindow, &hideWindow))
   {
      companion_core_prepare_show_window(core);
      activateWindow();
      raise();
      show();
      if (companion_core_video_started_fullscreen(core))
         lower();
      return;
   }

   switch (showWindow)
   {
      case COMPANION_CYCLE_CORE_OPTIONS:
         onCoreOptionsClicked();
         break;
      case COMPANION_CYCLE_CONTROLS:
         onControlsClicked();
         break;
      case COMPANION_CYCLE_SHADERS:
         onShaderParamsClicked();
         break;
      case COMPANION_CYCLE_CHEATS:
         onCheatsClicked();
         break;
      default:
         break;
   }
   target    = cycleWidget(showWindow);
   oldWindow = cycleWidget(hideWindow);
   if (target)
   {
      target->show();
      if (target != this)
         lower();
      target->raise();
      target->activateWindow();
   }
   /* Closed after the next is up: closing the focused dialog first can
    * raise the main window. */
   if (oldWindow && oldWindow != target)
      oldWindow->close();
   companion_core_cycle_step_done(core);
}

void MainWindow::onCycleReturnFocus()
{
   QWidget *active = QApplication::activeWindow();
   if (!config_get_ptr()->bools.desktop_menu_toggle_cycle || !isVisible()
         || !m_windowCycleClosedWindow || m_windowCycleClosedWindow->isVisible()
         || (active && active != this && active != m_windowCycleClosedWindow))
      return;
   companion_core_cycle_focus_video((uintptr_t)winId(),
         (uintptr_t)m_windowCycleClosedWindow->winId());
}

void MainWindow::onViewMenuAboutToShow()
{
   QAction *action = findChild<QAction*>("controlsViewAction");
   const char *core_path = path_get(RARCH_PATH_CORE);

   if (action)
      action->setEnabled(core_path && *core_path
            && retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path));
}

void MainWindow::onControlsClicked()
{
   const char *core_path = path_get(RARCH_PATH_CORE);

   if (!core_path || !*core_path
       || !retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path)
       || !m_controlsDialog)
      return;

   updateQuickMenuOpacity();
   m_controlsDialog->show();
   m_controlsDialog->refresh();
}

/* Cheats are a running core's */
void MainWindow::onCheatsClicked()
{
#ifdef HAVE_CHEATS
   companion_cheats_status_t st;
   companion_cheats_status(&st);
   if (!(st.flags & COMPANION_CHEATS_F_CORE) || !m_cheatsDialog)
      return;
   updateQuickMenuOpacity();
   m_cheatsDialog->show();
   m_cheatsDialog->refresh();
#endif
}

void MainWindow::cheatsChanged(unsigned what)
{
#ifdef HAVE_CHEATS
   if (m_cheatsDialog)
      m_cheatsDialog->cheatsChanged(what);
#else
   (void)what;
#endif
}

void MainWindow::onCoreOptionsClicked()
{
   if (!m_coreOptionsDialog)
      return;

   updateQuickMenuOpacity();
   m_coreOptionsDialog->show();
   /* Every show used to rebuild every row's widgets (each value label
    * copied into a combo box again); now only when they changed */
   m_coreOptionsDialog->refresh();
}

void MainWindow::onGotReloadCoreOptions()
{
   if (m_coreOptionsDialog && m_coreOptionsDialog->isVisible())
      m_coreOptionsDialog->reload();
}

void MainWindow::onCoreOptionsChanged()
{
   companion_core_option_take_changed(ui_companion_qt_core());
   if (m_coreOptionsDialog)
      m_coreOptionsDialog->syncOptions();
}

void MainWindow::updateQuickMenuOpacity()
{
   float opacity = companion_core_quick_menu_opacity();
   if (m_quickMenuOpacity == opacity)
      return;
   m_quickMenuOpacity = opacity;
   if (m_coreOptionsDialog)
      m_coreOptionsDialog->setWindowOpacity(opacity);
   if (m_controlsDialog)
      m_controlsDialog->setWindowOpacity(opacity);
#ifdef HAVE_CHEATS
   if (m_cheatsDialog)
      m_cheatsDialog->setWindowOpacity(opacity);
#endif
#if defined(HAVE_MENU) && (defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL))
   if (m_shaderParamsDialog)
      m_shaderParamsDialog->setWindowOpacity(opacity);
#endif
}

void MainWindow::appendLogMessage(const QString &msg)
{
   emit gotLogMessage(msg);
}

void MainWindow::onGotLogMessage(const QString &msg)
{
   QString newMsg = msg;
   if (!newMsg.isEmpty() && newMsg.at(newMsg.size() - 1) == '\n')
      newMsg.chop(1);
   m_logTextEdit->appendMessage(newMsg);
}

void MainWindow::onLaunchWithComboBoxIndexChanged(int)
{
   int i;
   QString core_info_txt;
   QVector<QHash<QString, QString> >
      infoList                  = getCoreInfo();
   QVariantMap          coreMap = m_launchWithComboBox->currentData(
         Qt::UserRole).value<QVariantMap>();
   core_selection coreSelection = static_cast<core_selection>(
         coreMap.value("core_selection").toInt());

   if (infoList.count() == 0)
      return;

   for (i = 0; i < infoList.count(); i++)
   {
      const QHash<QString, QString> &hash = infoList.at(i);
      const QString                  &key =
         hash.value("html_key", hash.value("key"));
      const QString                &value =
         hash.value("html_value", hash.value("value"));

      if (!key.isEmpty())
         core_info_txt                   += key;

      if (!value.isEmpty())
      {
         if (!key.isEmpty())
            core_info_txt                += QString(" ");

         core_info_txt                   += value;
      }

      if (i < infoList.count() - 1)
         core_info_txt                   += QString("<br>\n");
   }

   m_coreInfoLabel->setText(core_info_txt);

   if (coreSelection == CORE_SELECTION_LOAD_CORE)
      onLoadCoreClicked();
   else
      m_loadCoreWindow->setProperty("last_launch_with_index",
            m_launchWithComboBox->currentIndex());
}

MainWindow::Theme MainWindow::getThemeFromString(QString themeString)
{
   if (themeString == QLatin1String("default"))
      return THEME_SYSTEM_DEFAULT;
   else if (themeString == QLatin1String("dark"))
      return THEME_DARK;
   else if (themeString == QLatin1String("custom"))
      return THEME_CUSTOM;
   return THEME_SYSTEM_DEFAULT;
}

const char *MainWindow::getThemeString(Theme theme)
{
   switch (theme)
   {
      case THEME_DARK:
         return "dark";
      case THEME_CUSTOM:
         return "custom";
      case THEME_SYSTEM_DEFAULT:
      default:
         break;
   }
   return "default";
}

MainWindow::Theme MainWindow::theme() { return m_currentTheme; }

/* Use the Windows app-theme preference rather than Qt's often-light
 * widget palette, which does not consistently follow Windows dark mode. */
static bool qt_system_uses_dark_theme(void)
{
#ifdef Q_OS_WIN
   QSettings settings(QStringLiteral(
         "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
         QSettings::NativeFormat);
   QVariant appTheme = settings.value(QStringLiteral("AppsUseLightTheme"));
   if (!appTheme.isValid())
      appTheme = settings.value(QStringLiteral("SystemUsesLightTheme"), 1);
   return appTheme.toInt() == 0;
#else
   return QApplication::palette().color(QPalette::Window).lightness() < 128;
#endif
}

bool MainWindow::isDarkTheme() const
{
   return companion_theme_is_dark((unsigned)m_currentTheme,
         qt_system_uses_dark_theme());
}

/* Highlight colour from retroarch.cfg, or Qt's palette highlight. */
static QString qt_highlight_color(void)
{
   const char *c = config_get_ptr()->arrays.desktop_menu_highlight_color;
   return string_is_empty(c) ? QString("palette(highlight)") : QString::fromUtf8(c);
}

void MainWindow::setTheme(Theme theme)
{
   m_currentTheme = theme;

   setDefaultCustomProperties();

   switch(theme)
   {
      case THEME_SYSTEM_DEFAULT:
         if (qt_system_uses_dark_theme())
            qApp->setStyleSheet(qt_theme_dark_stylesheet.arg(
                     qt_highlight_color()));
         else
            qApp->setStyleSheet(qt_theme_default_stylesheet.arg(
                     qt_highlight_color()));
         break;
      case THEME_DARK:
         qApp->setStyleSheet(qt_theme_dark_stylesheet.arg(
                  qt_highlight_color()));
         break;
      case THEME_CUSTOM:
         qApp->setStyleSheet(m_customThemeString);
         break;
      default:
         break;
   }
#ifdef HAVE_MENU
   m_viewOptionsDialog->repaintIcons();
#endif
   repaintShortcutIcons();
}

/* The icons take the theme's text colour when built, so a theme
 * change (including the first, after the buttons exist) redoes them. */
void MainWindow::repaintShortcutIcons()
{
   settings_t *settings = config_get_ptr();
   int i;
   for (i = 0; i < m_shortcutButtons.count(); i++)
   {
      QToolButton *button = m_shortcutButtons.at(i);
      QVariant index      = button->property("shortcut_index");
#ifdef HAVE_MENU
      QString pin         = button->property("settings_shortcut_id").toString();
      if (!pin.isEmpty())
      {
         button->setIcon(m_viewOptionsDialog->shortcutIcon(pin));
         continue;
      }
#endif
      if (index.isValid())
      {
         char icon[PATH_MAX_LENGTH];
         icon[0] = '\0';
         companion_shortcut_icon_path(settings, (size_t)index.toInt(),
               icon, sizeof(icon));
         button->setIcon(qt_monochrome_icon(QString::fromUtf8(icon)));
      }
   }
}

void MainWindow::setDefaultCustomProperties()
{
   m_gridView->setLayout(QString(DEFAULT_GRID_LAYOUT));
   m_gridView->setSpacing(DEFAULT_GRID_SPACING);
   m_gridItem.setThumbnailVerticalAlign(QString(DEFAULT_GRID_ITEM_THUMBNAIL_ALIGNMENT));
   m_gridItem.setPadding(DEFAULT_GRID_ITEM_MARGIN);
}

void MainWindow::changeThumbnailType(ThumbnailType type)
{
   m_playlistModel->setThumbnailType(type);
   updateVisibleItems();
   m_gridView->viewport()->update();
}

QString MainWindow::changeThumbnail(const QImage &image, QString type)
{
   PlaylistEntry entry          = getCurrentContentEntry();
   QString dirString            = m_playlistModel->getPlaylistThumbnailsDir(
                                      entry.thumbnailSystem, type);
   QString thumbPath            = m_playlistModel->getThumbnailSavePath(
                                      entry, type);
   QByteArray   dirArray        = QDir::toNativeSeparators(dirString).toUtf8();
   const char   *dirData        = dirArray.constData();
   QByteArray thumbArray        = QDir::toNativeSeparators(thumbPath).toUtf8();
   const char *thumbData        = thumbArray.constData();
   int quality                  = -1;
   QImage scaledImage(image);

   if (thumbPath.isEmpty())
      return QString();

   if (!path_is_directory(dirData))
   {
      if (!path_mkdir(dirData))
      {
         RARCH_ERR("[Qt] Could not create directory: \"%s\".\n", dirData);
         return QString();
      }
      RARCH_LOG("[Qt] Created directory: \"%s\".\n", dirData);
   }

   {
      int size = (int)config_get_ptr()->uints.desktop_menu_thumbnail_max_size;

      if (size != 0 && (image.height() > size ||  image.width() > size))
         scaledImage = image.scaled(size, size,
               Qt::KeepAspectRatio, Qt::SmoothTransformation);
   }

   if (config_get_ptr()->uints.desktop_menu_thumbnail_quality != 0)
      quality = (int)config_get_ptr()->uints.desktop_menu_thumbnail_quality;

   if (scaledImage.save(thumbPath, "png", quality))
   {
      RARCH_LOG("[Qt] Saved image: \"%s\".\n", thumbData);
      m_playlistModel->reloadThumbnailPath(thumbPath);
      updateVisibleItems();

      return thumbPath;
   }

   RARCH_ERR("[Qt] Could not save image: \"%s\".\n", thumbData);
   return QString();
}

void MainWindow::onThumbnailDropped(const QImage &image,
      ThumbnailType thumbnailType)
{
   int idx          = qt_thumbnail_type_to_widget_idx(thumbnailType);
   QString path     = changeThumbnail(image, qt_thumbnail_subdirs[idx]);
   QPixmap *new_pix = NULL;

   if (path.isNull())
      return;

   (void)new_pix;
   /* The file changed on disk: forget it and show it again. */
   m_playlistModel->reloadThumbnailPath(path);
   showSidebarImage(idx, path, true);
}

QVector<QHash<QString, QString> > MainWindow::getCoreInfo()
{
   size_t i;
   QVector<QHash<QString, QString> > infoList;
   QByteArray currentCorePathArray     = getSelectedCorePath().toUtf8();
   const char *current_core_path_data  = currentCorePathArray.constData();
   struct string_list *keys            = string_list_new();
   struct string_list *values          = string_list_new();

   if (!keys || !values)
   {
      string_list_free(keys);
      string_list_free(values);
      return infoList;
   }

   companion_core_core_info_rows(current_core_path_data, keys, values);

   for (i = 0; i < keys->size; i++)
   {
      QHash<QString, QString> hash;
      enum companion_core_info_row_status status =
         (enum companion_core_info_row_status)values->elems[i].attr.i;

      hash["key"]   = keys->elems[i].data;
      hash["value"] = values->elems[i].data;

      if (    status == COMPANION_CORE_INFO_ROW_FIRMWARE_PRESENT
           || status == COMPANION_CORE_INFO_ROW_FIRMWARE_MISSING)
      {
         const char *css_color  = (status == COMPANION_CORE_INFO_ROW_FIRMWARE_MISSING)
            ? "#ff0000" : "#00af00";
         const char *style_rgb  = (status == COMPANION_CORE_INFO_ROW_FIRMWARE_MISSING)
            ? "color: #ff0000" : "color: rgb(0, 175, 0)";
         QString style          = QString("font-weight: bold; ") + style_rgb;

         hash["label_style"]    = style;
         hash["value_style"]    = style;
         hash["html_key"]       = QString("<b><font color=\"") + css_color
            + "\">" + hash["key"]   + "</font></b>";
         hash["html_value"]     = QString("<b><font color=\"") + css_color
            + "\">" + hash["value"] + "</font></b>";
      }

      infoList.append(hash);
   }

   string_list_free(keys);
   string_list_free(values);

   return infoList;
}

void MainWindow::onSearchResetClicked()
{
   m_searchLineEdit->clear();
   onSearchEnterPressed();
}

QToolButton* MainWindow::coreInfoPushButton() { return m_coreInfoPushButton; }

void MainWindow::onTreeViewItemsSelected(QModelIndexList selectedIndexes)
{
   QString dir;

   if (selectedIndexes.isEmpty())
      return;

   dir = m_dirModel->filePath(selectedIndexes.first());

   selectBrowserDir(dir);
}

void MainWindow::onFileDoubleClicked(const QModelIndex &index)
{
   if (m_browseModel->isDirAt(index))
   {
      /* Keep the tree in step, and open through the core (lands via
       * onBrowseChanged). ".." has no tree node: just go up. */
      QString p = m_browseModel->pathAt(index);
      long bi   = m_browseModel->browseIndex(index);
      const char *nm = bi >= 0 ? companion_core_browse_name(ui_companion_qt_core(), (size_t)bi) : NULL;
      if (nm && !strcmp(nm, ".."))
         companion_core_browse_up(ui_companion_qt_core());
      else
      {
         m_dirTree->setCurrentIndex(m_dirModel->index(p));
         companion_core_browse_open(ui_companion_qt_core(), p.toUtf8().constData());
      }
   }
   else
      loadContent(getFileContentEntry(index));
}

void MainWindow::selectBrowserDir(QString path)
{
   if (!path.isEmpty())
   {
      /* Enumerated off the UI thread by the core; the table fills in
       * from onBrowseChanged() when it lands. Nothing here blocks. */
      m_fileTableHeaderState = m_fileTableView->horizontalHeader()->saveState();
      companion_core_browse_open(ui_companion_qt_core(), path.toUtf8().constData());
      if (companion_core_browse_busy(ui_companion_qt_core()))
         m_statusLabel->setText(QStringLiteral("Loading..."));
   }
   setCoreActions();
}

QTabWidget* MainWindow::browserAndPlaylistTabWidget()
{
   return m_browserAndPlaylistTabWidget;
}

QWidget* MainWindow::updaterHomeWidget()
{
   return m_updaterHomeWidget;
}

QTableWidget* MainWindow::coreUpdaterTable()
{
   return m_coreUpdaterTable;
}

QWidget* MainWindow::updaterNavigationWidget()
{
   return m_updaterNavigationWidget;
}

QWidget* MainWindow::updaterContentWidget()
{
   return m_updaterContentWidget;
}

QTreeWidget* MainWindow::updaterDirectoryTree()
{
   return m_updaterDirectoryTree;
}

QWidget* MainWindow::updaterEmptyWidget()
{
   return m_updaterEmptyWidget;
}

void MainWindow::onDropWidgetEnterPressed()
{
#if (QT_VERSION >= QT_VERSION_CHECK(5, 10, 0))
   /* Entry is being renamed, ignore this enter press */
   if (m_tableView->isPersistentEditorOpen(m_tableView->currentIndex()))
      return;
#else
   /* We can only check if any editor at all is open */
   if (m_tableView->isEditorOpen())
      return;
#endif
   onRunClicked();
}

QModelIndex MainWindow::getCurrentContentIndex()
{
   if (m_viewType == VIEW_TYPE_LIST)
      return m_tableView->currentIndex();
   else if (m_viewType == VIEW_TYPE_ICONS)
      return m_gridView->currentIndex();
   return QModelIndex();
}

PlaylistEntry MainWindow::getCurrentContentEntry()
{
   return getCurrentContentIndex().data(PlaylistModel::ENTRY).value<PlaylistEntry>();
}

PlaylistEntry MainWindow::getFileContentEntry(const QModelIndex &index)
{
   PlaylistEntry entry;
   QString path = m_browseModel->pathAt(index);
   /* Path-string work only (no stat): the listing already knows what
    * it is. */
   QFileInfo fileInfo(path);

   entry.path          = QDir::toNativeSeparators(path);
   entry.label         = entry.path;
   entry.labelNoExt    = fileInfo.completeBaseName();
   entry.dbName        = fileInfo.dir().dirName();
   entry.thumbnailSystem = entry.dbName;

   return entry;
}

void MainWindow::onContentItemDoubleClicked(const QModelIndex &index)
{
   (void)(index);
   onRunClicked();
}

void MainWindow::onStartCoreClicked()
{
   if (!companion_core_start_core(ui_companion_qt_core()))
      QMessageBox::critical(this, msg_hash_to_str(MSG_ERROR),
            msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT));
}

/* Resolve which core path the user has currently selected, given the
 * UI's combo-box mode and the currently-highlighted content row. The
 * result is the empty string if no core can be resolved (e.g. unknown
 * mode, no current item, or no default core for the playlist). */
QString MainWindow::getSelectedCorePath()
{
   PlaylistEntry entry;
   QVariantMap coreMap          = m_launchWithComboBox->currentData(
         Qt::UserRole).value<QVariantMap>();
   core_selection coreSelection = static_cast<core_selection>(
         coreMap.value("core_selection").toInt());
   ViewType viewType            = getCurrentViewType();

   /* The content row only matters for the two playlist branches —
    * CORE_SELECTION_CURRENT just hands back whatever core is loaded.
    * Original behaviour: an "other" view type (e.g. while transitioning)
    * returned an empty entry from all three branches. */
   if (viewType == VIEW_TYPE_LIST || viewType == VIEW_TYPE_ICONS)
      entry = getCurrentContentIndex().data(PlaylistModel::ENTRY)
            .value<PlaylistEntry>();
   else
      return QString();

   switch (coreSelection)
   {
      case CORE_SELECTION_CURRENT:
         return QString::fromUtf8(
               companion_core_current_core_path(ui_companion_qt_core()));
      case CORE_SELECTION_PLAYLIST_SAVED:
         if (!entry.corePath.isEmpty())
            return entry.corePath;
         break;
      case CORE_SELECTION_PLAYLIST_DEFAULT:
         {
            QString plName;
            QString defaultCorePath;

            plName = entry.plName.isEmpty()
                  ? entry.dbName : entry.plName;

            if (plName.isEmpty())
               break;

            defaultCorePath = getPlaylistDefaultCore(plName);

            if (!defaultCorePath.isEmpty())
               return defaultCorePath;
            break;
         }
      default:
         break;
   }

   return QString();
}

/* the hash typically has the following keys:
path - absolute path to the content file
core_path - absolute path to the core, or "DETECT" to ask the user
db_name - the display name of the rdb database this content is from
label - the display name of the content, usually comes from the database
crc32 - an upper-case, 8 byte string representation of the hex CRC32 checksum
(e.g. ABCDEF12) followed by "|crc"
core_name   - The display name of the core, or "DETECT" if unknown
label_noext - The display name of the content that is guaranteed not
              to contain a file extension
*/
void MainWindow::loadContent(const PlaylistEntry &entry)
{
   QByteArray corePathArray;
   QByteArray contentPathArray;
   QByteArray contentLabelArray;
   QByteArray contentDbNameArray;
   QByteArray contentCrc32Array;
   QVariantMap coreMap          = m_launchWithComboBox->currentData(
         Qt::UserRole).value<QVariantMap>();
   core_selection coreSelection = static_cast<core_selection>(
         coreMap.value("core_selection").toInt());

   if (m_pendingRun)
      coreSelection             = CORE_SELECTION_CURRENT;
   else if (coreSelection == CORE_SELECTION_ASK)
   {
      /* The core picker filters by what can run this content; the
       * extension / archive-member matching is core_info's, via the
       * companion core. */
      m_pendingRun = true;
      onLoadCoreClicked(entry.path);

      return;
   }

   switch (coreSelection)
   {
      case CORE_SELECTION_CURRENT:
         corePathArray     = companion_core_current_core_path(qt_companion_core);
         contentPathArray  = entry.path.toUtf8();
         contentLabelArray = entry.labelNoExt.toUtf8();
         break;
      case CORE_SELECTION_PLAYLIST_SAVED:
         corePathArray     = entry.corePath.toUtf8();
         contentPathArray  = entry.path.toUtf8();
         contentLabelArray = entry.labelNoExt.toUtf8();
         break;
      case CORE_SELECTION_PLAYLIST_DEFAULT:
      {
         QString plName = entry.plName.isEmpty()
               ? entry.dbName : entry.plName;

         QString defaultCorePath = getPlaylistDefaultCore(plName);

         if (!defaultCorePath.isEmpty())
         {
            corePathArray     = defaultCorePath.toUtf8();
            contentPathArray  = entry.path.toUtf8();
            contentLabelArray = entry.labelNoExt.toUtf8();
         }

         break;
      }
      default:
         return;
   }

   contentDbNameArray         = entry.dbName.toUtf8();
   contentCrc32Array          = entry.crc32.toUtf8();

   /* Core-path sanitising, .lpl suffixing, unloading the running core
    * and pushing the load task all live in the shared companion core. */
   if (!companion_core_request_load_content(qt_companion_core,
            corePathArray.constData(),
            contentPathArray.constData(),
            contentLabelArray.constData(),
            contentDbNameArray.constData(),
            contentCrc32Array.constData()))
      QMessageBox::critical(this, msg_hash_to_str(MSG_ERROR),
            msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT));
}

void MainWindow::onRunClicked()
{
   PlaylistEntry entry;

   switch (m_currentBrowser)
   {
      case BROWSER_TYPE_FILES:
         entry = getFileContentEntry(m_fileTableView->currentIndex());
         break;
      case BROWSER_TYPE_UPDATER:
      case BROWSER_TYPE_SETTINGS:
         return;
      case BROWSER_TYPE_PLAYLISTS:
         entry = getCurrentContentEntry();
         break;
   }

   if (!entry.path.isEmpty())
      loadContent(entry);
}

PlaylistEntryDialog* MainWindow::playlistEntryDialog()
{
   return m_playlistEntryDialog;
}

ViewOptionsDialog* MainWindow::viewOptionsDialog() {return m_viewOptionsDialog;}
ShortcutsDialog* MainWindow::shortcutsDialog() {return m_shortcutsDialog;}

void MainWindow::setCoreActions()
{
   companion_launch_option_t options[8];
   size_t i, n;
   PlaylistEntry entry             = getCurrentContentEntry();
   QString currentPlaylistFileName = QString();
   QByteArray entryCorePath, entryCoreName, playlistName;
   companion_core_t *core          = ui_companion_qt_core();

   m_launchWithComboBox->clear();

   if (m_currentBrowser == BROWSER_TYPE_UPDATER
         || m_currentBrowser == BROWSER_TYPE_SETTINGS)
   {
      m_startCorePushButton->hide();
      m_runPushButton->hide();
      m_coreInfoPushButton->hide();
      return;
   }

   m_runPushButton->show();
   m_coreInfoPushButton->show();

   /* Is contentless core? */
   if (companion_core_current_core_supports_no_content(core))
      m_startCorePushButton->show();
   else
      m_startCorePushButton->hide();

   switch (m_currentBrowser)
   {
      case BROWSER_TYPE_PLAYLISTS:
         currentPlaylistFileName = entry.plName.isEmpty()
               ? entry.dbName : entry.plName;
         entryCorePath = entry.corePath.toUtf8();
         entryCoreName = entry.coreName.toUtf8();
         break;
      case BROWSER_TYPE_FILES:
         currentPlaylistFileName = QFileInfo(QString::fromUtf8(
                  companion_core_browse_dir(ui_companion_qt_core()))).fileName();
         break;
      case BROWSER_TYPE_SETTINGS:
         break;
      case BROWSER_TYPE_UPDATER:
         break;
   }
   playlistName = currentPlaylistFileName.toUtf8();

   /* Candidate cores (running / entry's own / playlist default) come
    * de-duplicated from the companion core; Qt only fills the combo. */
   n = companion_core_launch_options(core,
         entryCorePath.constData(), entryCoreName.constData(),
         playlistName.constData(),
         config_get_ptr()->bools.desktop_menu_suggest_loaded_core_first,
         options, sizeof(options) / sizeof(options[0]));

   for (i = 0; i < n; i++)
   {
      QVariantMap comboBoxMap;
      comboBoxMap["core_name"]      = QString::fromUtf8(options[i].name);
      comboBoxMap["core_path"]      = QString::fromUtf8(options[i].path);
      comboBoxMap["core_selection"] = (int)options[i].selection;
      m_launchWithComboBox->addItem(QString::fromUtf8(options[i].name),
            QVariant::fromValue(comboBoxMap));
   }

   {
      QVariantMap comboBoxMap;
      comboBoxMap["core_selection"] = CORE_SELECTION_ASK;
      m_launchWithComboBox->addItem(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_CORE_SELECTION_ASK),
            QVariant::fromValue(comboBoxMap));
      m_launchWithComboBox->insertSeparator(m_launchWithComboBox->count());
      comboBoxMap["core_selection"] = CORE_SELECTION_LOAD_CORE;
      m_launchWithComboBox->addItem(QString(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_LOAD_CORE))
                + QString("..."),
            QVariant::fromValue(comboBoxMap));
   }
}

void MainWindow::onTabWidgetIndexChanged(int index)
{
   QString str = m_browserAndPlaylistTabWidget->tabText(index);
#ifdef HAVE_MENU
   if (m_currentBrowser == BROWSER_TYPE_SETTINGS
         && str != msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS))
      m_viewOptionsDialog->applyCurrentCategory();
#endif
   if (str == msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER))
   {
      m_currentBrowser = BROWSER_TYPE_FILES;
      m_centralWidget->setCurrentWidget(m_fileTableView);
      onCurrentFileChanged(m_fileTableView->currentIndex());
      if (!m_fileBrowserInitialized)
      {
         m_fileBrowserInitialized = true;
         m_dirTree->selectionModel()->clearSelection();
         m_dirTree->setCurrentIndex(QModelIndex());
         QTimer::singleShot(0, this, SLOT(onBrowserStartClicked()));
      }
   }
   else if (str == msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_PLAYLISTS))
   {
      m_currentBrowser = BROWSER_TYPE_PLAYLISTS;
      m_centralWidget->setCurrentWidget(m_playlistViewsAndFooter);
      onCurrentItemChanged(m_tableView->currentIndex());
   }
#ifdef HAVE_MENU
   else if (str == msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS))
   {
      m_currentBrowser = BROWSER_TYPE_SETTINGS;
      m_centralWidget->setCurrentWidget(m_viewOptionsDialog->categoryPagesWidget());
      m_viewOptionsDialog->loadCategory(
            m_viewOptionsDialog->categoryListWidget()->currentRow());
   }
#endif
   else
   {
      /* The updater actions live in the Content Browser dock. The main
       * area starts empty and is populated only after an action is chosen. */
      m_currentBrowser = BROWSER_TYPE_UPDATER;
      rebuildUpdaterButtons();
      m_updaterViewType = 0;
      m_updaterHomeWidget->show();
      m_coreUpdaterTable->clearContents();
      m_coreUpdaterTable->setRowCount(0);
      m_updaterNavigationWidget->hide();
      m_updaterDirectoryTree->hide();
      m_centralWidget->setCurrentWidget(m_updaterEmptyWidget);
   }

   if (m_searchDebounceTimer->isActive())
   {
      m_searchDebounceTimer->stop();
      onSearchEnterPressed();
   }
   else
      applySearch();

   setCoreActions();
}

QToolButton* MainWindow::runPushButton()  { return m_runPushButton; }
QToolButton* MainWindow::stopPushButton() { return m_stopPushButton; }
QToolButton* MainWindow::startCorePushButton() { return m_startCorePushButton;}
QComboBox* MainWindow::launchWithComboBox() { return m_launchWithComboBox; }

static QRegularExpression qt_search_expression(const QString &text)
{
#if (QT_VERSION >= QT_VERSION_CHECK(5, 14, 0))
   QStringList terms = text.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
#else
   QStringList terms = text.split(QRegularExpression("\\s+"),
         QString::SkipEmptyParts);
#endif
   QString pattern;
   int i;

   for (i = 0; i < terms.size(); i++)
   {
      const QString &term = terms.at(i);
      /* Kana are all in the BMP: swap them unit by unit in copies of
       * the term, leaving everything else (surrogates included) as is. */
      QString hiraToKata = term;
      QString kataToHira = term;
      QStringList alternatives;
      bool foundHiragana = false;
      bool foundKatakana = false;
      int j;

      for (j = 0; j < term.size(); j++)
      {
         unsigned code = term.at(j).unicode();

         if (code >= HIRAGANA_START && code <= HIRAGANA_END)
         {
            foundHiragana = true;
            hiraToKata[j] = QChar((ushort)(code + HIRA_KATA_OFFSET));
         }
         else if (code >= KATAKANA_START && code <= KATAKANA_END)
         {
            foundKatakana = true;
            kataToHira[j] = QChar((ushort)(code - HIRA_KATA_OFFSET));
         }
      }

      alternatives.append(QRegularExpression::escape(term));
      if (foundHiragana && hiraToKata != term)
         alternatives.append(QRegularExpression::escape(hiraToKata));
      if (foundKatakana && kataToHira != term && !alternatives.contains(
               QRegularExpression::escape(kataToHira)))
         alternatives.append(QRegularExpression::escape(kataToHira));

      pattern += "(?=.*(?:" + alternatives.join("|") + "))";
   }

   if (pattern.isEmpty())
      return QRegularExpression();

   return QRegularExpression(pattern + ".*",
         QRegularExpression::CaseInsensitiveOption);
}

void MainWindow::onSearchLineEditEdited(const QString &text)
{
   (void)text;
   /* Wait until typing pauses before starting a potentially expensive
    * playlist or recursive file-browser search. */
   m_searchDebounceTimer->start();
}

void MainWindow::applySearch()
{
   switch (m_currentBrowser)
   {
      case BROWSER_TYPE_PLAYLISTS:
         {
            QRegularExpression expression;
            quint64 generation = ++m_playlistSearchGeneration;

            if (m_playlistSearchCancel)
               m_playlistSearchCancel->storeRelease(1);
            m_playlistSearchCancel.clear();

            expression = m_searchRegularExpression;
            if (expression.pattern().isEmpty())
            {
               m_proxyModel->setSearchRows(QBitArray(), generation, false);
               break;
            }

            m_playlistSearchCancel = QSharedPointer<QAtomicInt>(new QAtomicInt(0));
            QThreadPool::globalInstance()->start(new PlaylistSearchRunnable(
                     m_proxyModel, m_playlistModel->entries(),
                     expression, generation,
                     m_playlistSearchCancel));
         }
         break;
      case BROWSER_TYPE_FILES:
         /* A playlist search is no longer useful while the file browser
          * is active. Invalidate any queued result as well as stopping
          * the worker; the playlist query is restarted on tab return. */
         ++m_playlistSearchGeneration;
         if (m_playlistSearchCancel)
            m_playlistSearchCancel->storeRelease(1);
         m_playlistSearchCancel.clear();
         m_proxyModel->setSearchRows(QBitArray(),
               m_playlistSearchGeneration, false);
         /* the companion core walks the folder; asked again only when
          * the words change */
         if (m_searchLineEdit->text() != m_browseSearchText)
         {
            m_browseSearchText = m_searchLineEdit->text();
            companion_core_browse_search(ui_companion_qt_core(),
                  m_browseSearchText.toUtf8().constData());
         }
         break;
      case BROWSER_TYPE_UPDATER:
      {
         int row;
         for (row = 0; row < m_coreUpdaterTable->rowCount(); row++)
         {
            bool matches = m_searchRegularExpression.pattern().isEmpty();
            int column;
            for (column = 0; !matches && column < m_coreUpdaterTable->columnCount(); column++)
            {
               QTableWidgetItem *item = m_coreUpdaterTable->item(row, column);
               if (item && m_searchRegularExpression.match(item->text()).hasMatch())
                  matches = true;
            }
            m_coreUpdaterTable->setRowHidden(row, !matches);
         }
         break;
      }
      case BROWSER_TYPE_SETTINGS:
         break;
   }
}

void MainWindow::layoutShortcutButtons()
{
   QList<QToolButton*> buttons = m_shortcutButtons;
   const int buttonSize = 36;
   const int spacing = 2;
   const int buttonStep = buttonSize + spacing;
   const int margins = 4;
   int scrollAreaHeight = m_shortcutsScrollArea->height();
   int availableRows = m_shortcutsDefaultOneRow ? 1 : qMax(1,
         (scrollAreaHeight - margins + spacing) / buttonStep);
   int visibleCount = 0;
   int columns;
   int rows;
   int i;

   while (QLayoutItem *item = m_shortcutsLayout->takeAt(0))
      delete item;

   for (i = 0; i < buttons.count(); i++)
      if (!buttons.at(i)->isHidden())
         visibleCount++;

   /* A one-row dock keeps all buttons on that row and scrolls horizontally.
    * Additional rows are used only when the dock is tall enough for them. */
   if (availableRows == 1)
      columns = qMax(1, visibleCount);
   else
      columns = qMax(1, (m_shortcutsScrollArea->viewport()->width() - margins)
            / buttonStep);

   rows = qMax(1, qMin(availableRows,
         (visibleCount + columns - 1) / columns));

   visibleCount = 0;
   for (i = 0; i < buttons.count(); i++)
   {
      QToolButton *button = buttons.at(i);
      if (!button->isHidden())
      {
         int row = visibleCount / columns;
         int column = visibleCount % columns;
         m_shortcutsLayout->addWidget(button, row, column);
         visibleCount++;
      }
   }

   /* QGridLayout has no trailing spacing after its last item. Account for
    * that explicitly so a dock saved at the exact one-row width does not
    * acquire a spurious 2 px overflow (and therefore two scroll arrows). */
   m_shortcutsWidget->setFixedSize(
         qMax(1, qMin(columns, qMax(1, visibleCount))) * buttonSize
            + qMax(0, qMin(columns, qMax(1, visibleCount)) - 1) * spacing
            + margins,
         rows * buttonSize + qMax(0, rows - 1) * spacing + margins);

   /* Decide overflow against the full dock content width, not the scroll
    * area's current viewport. The latter changes when the arrows appear and
    * can make the decision depend on the order of startup layout events. */
   {
      bool overflow = m_shortcutsWidget->width()
         > m_shortcutsContainer->contentsRect().width();
      m_shortcutsScrollLeft->setVisible(overflow);
      m_shortcutsScrollRight->setVisible(overflow);
      m_shortcutsContainerLayout->activate();
      if (!overflow)
         m_shortcutsScrollArea->horizontalScrollBar()->setValue(0);
      m_shortcutsScrollLeft->setEnabled(
            m_shortcutsScrollArea->horizontalScrollBar()->value() > 0);
      m_shortcutsScrollRight->setEnabled(
            m_shortcutsScrollArea->horizontalScrollBar()->value()
            < m_shortcutsScrollArea->horizontalScrollBar()->maximum());
      m_shortcutsDock->setMinimumHeight(0);
   }
}

/* Sizes docks in their slots. From Qt 5.6 resizeDocks() keeps the sizes
 * in the dock layout itself, which holds them through the resizes a
 * window manager makes around the first show. Older Qt has no such
 * call: each dock's own limits are pinned to the wanted size, so the
 * dock splitter lays the slot out at it, and released on the next turn
 * of the event loop. A size below the dock's minimum size hint ends at
 * that minimum, as in a drag. */
#define QT_DOCK_SAVED_MIN_W "ra_dock_saved_min_w"
#define QT_DOCK_SAVED_MAX_W "ra_dock_saved_max_w"
#define QT_DOCK_SAVED_MIN_H "ra_dock_saved_min_h"
#define QT_DOCK_SAVED_MAX_H "ra_dock_saved_max_h"
#define QT_DOCK_WANT_W "ra_dock_want_width"
#define QT_DOCK_WANT_H "ra_dock_want_height"

void MainWindow::sizeDocks(const QList<QDockWidget*> &docks,
      const QList<int> &sizes, Qt::Orientation orientation)
{
   int i;
   bool pinned   = false;
   bool vertical = (orientation == Qt::Vertical);
#if (QT_VERSION >= QT_VERSION_CHECK(5, 6, 0))
   QList<QDockWidget*> sized;
   QList<int>          sized_to;
#endif

   for (i = 0; i < docks.count() && i < sizes.count(); i++)
   {
      QDockWidget *dock = docks.at(i);
      int size          = sizes.at(i);

      if (!dock || dock->isFloating() || size <= 0)
         continue;
      /* Before the first show the layout is not at the window's real
       * geometry: sizes given now would be fitted to the wrong window.
       * Keep them for showEvent. */
      if (!m_hasBeenShown)
      {
         dock->setProperty(vertical ? QT_DOCK_WANT_H : QT_DOCK_WANT_W, size);
         continue;
      }
#if (QT_VERSION >= QT_VERSION_CHECK(5, 6, 0))
      sized    << dock;
      sized_to << size;
      continue;
#endif
      /* Each direction keeps its own limits from before its first pin:
       * a dock sized both ways in one turn gets both back. */
      if (vertical)
      {
         if (!dock->property(QT_DOCK_SAVED_MIN_H).isValid())
         {
            dock->setProperty(QT_DOCK_SAVED_MIN_H, dock->minimumHeight());
            dock->setProperty(QT_DOCK_SAVED_MAX_H, dock->maximumHeight());
         }
         dock->setMinimumHeight(size);
         dock->setMaximumHeight(size);
      }
      else
      {
         if (!dock->property(QT_DOCK_SAVED_MIN_W).isValid())
         {
            dock->setProperty(QT_DOCK_SAVED_MIN_W, dock->minimumWidth());
            dock->setProperty(QT_DOCK_SAVED_MAX_W, dock->maximumWidth());
         }
         dock->setMinimumWidth(size);
         dock->setMaximumWidth(size);
      }
      pinned = true;
   }

#if (QT_VERSION >= QT_VERSION_CHECK(5, 6, 0))
   if (!sized.isEmpty())
      resizeDocks(sized, sized_to, orientation);
#endif
   if (pinned)
      QTimer::singleShot(0, this, SLOT(releaseDockSizes()));
}

void MainWindow::applyPendingDockSizes()
{
   int i;
   QList<QDockWidget*> docks = findChildren<QDockWidget*>();
   QList<QDockWidget*> hdocks, vdocks;
   QList<int> hsizes, vsizes;

   for (i = 0; i < docks.count(); i++)
   {
      QDockWidget *dock = docks.at(i);
      QVariant w        = dock->property(QT_DOCK_WANT_W);
      QVariant h        = dock->property(QT_DOCK_WANT_H);
      if (w.isValid())
      {
         hdocks << dock;
         hsizes << w.toInt();
         dock->setProperty(QT_DOCK_WANT_W, QVariant());
      }
      if (h.isValid())
      {
         vdocks << dock;
         vsizes << h.toInt();
         dock->setProperty(QT_DOCK_WANT_H, QVariant());
      }
   }
   if (!hdocks.isEmpty())
      sizeDocks(hdocks, hsizes, Qt::Horizontal);
   if (!vdocks.isEmpty())
      sizeDocks(vdocks, vsizes, Qt::Vertical);
}

void MainWindow::releaseDockSizes()
{
   int i;
   QList<QDockWidget*> docks = findChildren<QDockWidget*>();

   for (i = 0; i < docks.count(); i++)
   {
      QDockWidget *dock = docks.at(i);
      QVariant w        = dock->property(QT_DOCK_SAVED_MIN_W);
      QVariant h        = dock->property(QT_DOCK_SAVED_MIN_H);

      if (w.isValid())
      {
         dock->setMinimumWidth(w.toInt());
         dock->setMaximumWidth(dock->property(QT_DOCK_SAVED_MAX_W).toInt());
         dock->setProperty(QT_DOCK_SAVED_MIN_W, QVariant());
         dock->setProperty(QT_DOCK_SAVED_MAX_W, QVariant());
      }
      if (h.isValid())
      {
         dock->setMinimumHeight(h.toInt());
         dock->setMaximumHeight(dock->property(QT_DOCK_SAVED_MAX_H).toInt());
         dock->setProperty(QT_DOCK_SAVED_MIN_H, QVariant());
         dock->setProperty(QT_DOCK_SAVED_MAX_H, QVariant());
      }
   }
}

void MainWindow::snapShortcutDockHeight()
{
   int height;
   int scrollAreaHeight;
   int chromeHeight;
   int rows;
   int snapped;

   if (!m_shortcutsDock || !m_shortcutsScrollArea
         || m_shortcutsDock->isFloating())
      return;

   height = m_shortcutsDock->height();
   scrollAreaHeight = m_shortcutsScrollArea->height();
   chromeHeight = height - scrollAreaHeight;
   rows = qMax(1, qRound((scrollAreaHeight - 2) / 38.0));
   snapped = chromeHeight + rows * 38 + 2;
   /* Let QMainWindow's dock splitter perform the resize. Calling
    * QWidget::resize() here changes the dock geometry behind the splitter
    * and lets the neighbouring dock overlap its separator/margin. */
   if (qAbs(height - snapped) > 2)
      sizeDocks(QList<QDockWidget*>() << m_shortcutsDock,
            QList<int>() << snapped, Qt::Vertical);
   layoutShortcutButtons();
}

void MainWindow::resetShortcutDockSize()
{
   int targetHeight;

   if (!m_shortcutsDock || m_shortcutsDock->isFloating())
      return;

   /* restoreDockLayout() runs before the main window is shown. Wait until
    * the dock splitter has its real on-screen geometry before applying the
    * default, just as the other docks derive their default from
    * minimumSizeHint() rather than from a pre-show, splitter-assigned size. */
   if (!m_hasBeenShown)
   {
      QTimer::singleShot(0, this, SLOT(resetShortcutDockSize()));
      return;
   }

   m_shortcutsDefaultOneRow = true;
   layoutShortcutButtons();
   m_shortcutsDock->updateGeometry();
   targetHeight = m_shortcutsDock->minimumSizeHint().height();
   m_shortcutsDock->setMinimumHeight(targetHeight);
   sizeDocks(QList<QDockWidget*>() << m_shortcutsDock,
         QList<int>() << targetHeight, Qt::Vertical);
   QTimer::singleShot(0, this, SLOT(finishShortcutDockDefaultSize()));
}

void MainWindow::finishShortcutDockDefaultSize()
{
   m_shortcutsDefaultOneRow = false;
   layoutShortcutButtons();
}

void MainWindow::onShortcutScrollLeft()
{
   QScrollBar *bar = m_shortcutsScrollArea->horizontalScrollBar();
   bar->setValue(bar->value() - m_shortcutsScrollArea->viewport()->width() / 2);
   layoutShortcutButtons();
}

void MainWindow::onShortcutScrollRight()
{
   QScrollBar *bar = m_shortcutsScrollArea->horizontalScrollBar();
   bar->setValue(bar->value() + m_shortcutsScrollArea->viewport()->width() / 2);
   layoutShortcutButtons();
}

/* Rebuild the strip's geometry after a button came or went. */
void MainWindow::relayoutShortcutButtons()
{
   refreshShortcutButtons();
   m_shortcutsLayout->invalidate();
   m_shortcutsLayout->activate();
   m_shortcutsWidget->updateGeometry();
   m_shortcutsScrollArea->updateGeometry();
   m_shortcutsDock->updateGeometry();
   /* Again once Qt has placed the new button, so the scroll range and
    * the arrows are current. */
   QTimer::singleShot(0, this, SLOT(refreshShortcutButtons()));
   saveShortcutButtonOrder();
}

void MainWindow::onDockShortcutContextMenu(const QPoint &pos)
{
   settings_t *settings  = config_get_ptr();
   QToolButton *button   = qobject_cast<QToolButton*>(sender());
   QWidget *context      = qobject_cast<QWidget*>(sender());
   QMenu menu(this);
   QMenu *addMenu        = NULL;
   QAction *removeAction = NULL;
   QAction *selected;
   size_t i;

   if (!context)
      return;
   if (button && !m_shortcutButtons.contains(button))
      button = NULL;
   if (button)
      removeAction = menu.addAction(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS_REMOVE));
   for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
   {
      const companion_shortcut_t *sc = companion_shortcut_get(i);
      QAction *action;
      if (!companion_shortcut_removed(settings, i))
         continue;
      if (!addMenu)
         addMenu = menu.addMenu(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS_ADD));
      action = addMenu->addAction(msg_hash_to_str((enum msg_hash_enums)sc->label));
      action->setData((int)i);
   }
   if (menu.isEmpty())
      return;

   selected = menu.exec(context->mapToGlobal(pos));
   if (!selected)
      return;
   if (selected == removeAction)
   {
      QByteArray key = qt_shortcut_key(button).toUtf8();
#ifdef HAVE_MENU
      if (!button->property("settings_shortcut_id").toString().isEmpty())
         companion_list_remove(settings->arrays.desktop_menu_shortcuts_pins,
               button->property("settings_shortcut_id").toString().toUtf8().constData());
      else
#endif
         companion_list_add(settings->arrays.desktop_menu_shortcuts_removed,
               sizeof(settings->arrays.desktop_menu_shortcuts_removed),
               key.constData());
      m_shortcutButtons.removeAll(button);
      button->deleteLater();
      relayoutShortcutButtons();
   }
   else if (selected->data().isValid())
   {
      size_t idx = (size_t)selected->data().toInt();
      QToolButton *added;
      companion_list_remove(settings->arrays.desktop_menu_shortcuts_removed,
            companion_shortcut_get(idx)->key);
      if ((added = addBuiltinShortcutButton(idx)))
      {
         /* A new child of a shown dock stays hidden until shown. */
         added->show();
         relayoutShortcutButtons();
      }
   }
}

void MainWindow::saveShortcutButtonOrder()
{
   settings_t *settings = config_get_ptr();
   QList<QByteArray> keys;
   QVector<const char*> ptrs;
   int i;
   for (i = 0; i < m_shortcutButtons.count(); i++)
      keys.append(qt_shortcut_key(m_shortcutButtons.at(i)).toUtf8());
   for (i = 0; i < keys.count(); i++)
      ptrs.append(keys.at(i).constData());
   companion_list_merge_order(settings->arrays.desktop_menu_shortcuts_order,
         sizeof(settings->arrays.desktop_menu_shortcuts_order),
         ptrs.constData(), (size_t)ptrs.count());
   schedulePersistSettings();
}

#ifdef HAVE_MENU
void MainWindow::onPinSettingsShortcut(const QString &id)
{
   settings_t *settings = config_get_ptr();
   QByteArray utf8      = id.toUtf8();
   QToolButton *button;

   if (     id.isEmpty()
         || companion_list_index(settings->arrays.desktop_menu_shortcuts_pins,
               utf8.constData()) >= 0
         || m_viewOptionsDialog->shortcutLabel(id).isEmpty()
         || !companion_list_add(settings->arrays.desktop_menu_shortcuts_pins,
               sizeof(settings->arrays.desktop_menu_shortcuts_pins),
               utf8.constData()))
      return;
   if ((button = addPinnedShortcutButton(id)))
   {
      button->show();
      relayoutShortcutButtons();
   }
}
#endif

void MainWindow::refreshShortcutButtons()
{
   int i;
   for (i = 0; i < m_shortcutButtons.count(); i++)
   {
      QToolButton *button = m_shortcutButtons.at(i);
      QVariant index      = button->property("shortcut_index");
      const companion_shortcut_t *sc = index.isValid()
         ? companion_shortcut_get((size_t)index.toInt()) : NULL;
      QDockWidget *dock;
      bool displayed;
      /* Windows and pinned pages are always offered; a dock's button
       * only while the dock is closed. */
      if (!sc || sc->kind != COMPANION_SHORTCUT_DOCK)
         continue;
      dock      = findChild<QDockWidget*>(qt_dock_object_names[sc->target]);
      displayed = dock && !dock->isHidden();
      if (dock && !displayed)
      {
         /* Qt reports an inactive tab as invisible. Some Qt versions also
          * mark that page hidden, so check whether its tab still exists in
          * the main window's dock tab bar before offering a reopen button. */
         QList<QDockWidget*> tabified = tabifiedDockWidgets(dock);
         if (!tabified.isEmpty())
         {
            QList<QTabBar*> bars = findChildren<QTabBar*>();
            int barIndex;
            for (barIndex = 0; !displayed && barIndex < bars.count(); barIndex++)
            {
               QTabBar *bar = bars.at(barIndex);
               int tabIndex;
               if (bar->parentWidget() != this)
                  continue;
               for (tabIndex = 0; tabIndex < bar->count(); tabIndex++)
                  if (bar->tabText(tabIndex) == dock->windowTitle())
                  {
                     displayed = true;
                     break;
                  }
            }
         }
      }
      button->setVisible(dock && !displayed);
   }
   layoutShortcutButtons();
}

void MainWindow::onShortcutButtonClicked()
{
   QToolButton *button = qobject_cast<QToolButton*>(sender());
   QVariant index;
   const companion_shortcut_t *sc;

   if (!button)
      return;
#ifdef HAVE_MENU
   if (!button->property("settings_shortcut_id").toString().isEmpty())
   {
      int i;
      for (i = 0; i < m_browserAndPlaylistTabWidget->count(); i++)
         if (m_browserAndPlaylistTabWidget->tabText(i) ==
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS))
         {
            m_browserAndPlaylistTabWidget->setCurrentIndex(i);
            break;
         }
      m_viewOptionsDialog->activateShortcut(
            button->property("settings_shortcut_id").toString());
      return;
   }
#endif
   index = button->property("shortcut_index");
   if (!index.isValid() || !(sc = companion_shortcut_get((size_t)index.toInt())))
      return;
   if (sc->kind == COMPANION_SHORTCUT_WINDOW)
   {
      switch (sc->target)
      {
         case COMPANION_WINDOW_CORE_OPTIONS:  onCoreOptionsClicked();  break;
         case COMPANION_WINDOW_CONTROLS:      onControlsClicked();     break;
         case COMPANION_WINDOW_SHADER_PARAMS: onShaderParamsClicked(); break;
         case COMPANION_WINDOW_CHEATS:        onCheatsClicked();       break;
         default:                                                      break;
      }
      return;
   }
   {
      QDockWidget *dock = findChild<QDockWidget*>(qt_dock_object_names[sc->target]);
      if (dock)
      {
         qt_dock_add_to(this, dock);
         dock->setFloating(false);
         dock->show();
         dock->raise();
      }
   }
   refreshShortcutButtons();
}

void MainWindow::onViewClosedDocksAboutToShow()
{
   int i;
   QList<QDockWidget*> dockWidgets;
   QMenu         *menu = qobject_cast<QMenu*>(sender());
   bool found          = false;

   if (!menu)
      return;

   dockWidgets         = findChildren<QDockWidget*>();

   menu->clear();

   if (dockWidgets.isEmpty())
   {
      menu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE));
      return;
   }

   for (i = 0; i < dockWidgets.count(); i++)
   {
      const QDockWidget *dock = dockWidgets.at(i);

      if (!dock->isVisible())
      {
         QAction *action = menu->addAction(
               dock->property("menu_text").toString(),
               this, SLOT(onShowHiddenDockWidgetAction()));
         action->setProperty("dock_name", dock->objectName());
         found = true;
      }
   }

   if (!found)
      menu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE));
}

void MainWindow::onShowHiddenDockWidgetAction()
{
   QDockWidget *dock = NULL;
   QAction *action   = qobject_cast<QAction*>(sender());

   if (!action)
      return;

   if (!(dock = findChild<QDockWidget*>(action->property(
                  "dock_name").toString())))
      return;

   if (!dock->isVisible())
   {
      qt_dock_add_to(this, dock);
      dock->setVisible(true);
      dock->setFloating(false);
   }
}

QLineEdit* MainWindow::searchLineEdit() { return m_searchLineEdit; }
void MainWindow::onSearchEnterPressed()
{
   m_searchDebounceTimer->stop();
   m_searchRegularExpression = qt_search_expression(m_searchLineEdit->text());
   applySearch();
}

void MainWindow::onCurrentTableItemDataChanged(const QModelIndex &topLeft,
      const QModelIndex &bottomRight, const QVector<int> &roles)
{
   PlaylistEntry entry;

   if (!roles.contains(Qt::EditRole))
      return;
   if (topLeft != bottomRight)
      return;

   entry = topLeft.data(PlaylistModel::ENTRY).value<PlaylistEntry>();

   updateCurrentPlaylistEntry(entry);

   onCurrentItemChanged(topLeft);
}

void MainWindow::onCurrentListItemDataChanged(QListWidgetItem *item)
{
   renamePlaylistItem(item, item->text());
}

void MainWindow::renamePlaylistItem(QListWidgetItem *item, QString newName)
{
   char old_path[PATH_MAX_LENGTH];
   char old_name_buf[PATH_MAX_LENGTH];
   char new_path[PATH_MAX_LENGTH];
   QString oldName;

   if (!item)
      return;

   strlcpy(old_path,
         item->data(Qt::UserRole).toString().toUtf8().constData(),
         sizeof(old_path));
   /* completeBaseName(): strip directory and extension */
   fill_pathname(old_name_buf, path_basename(old_path), "",
         sizeof(old_name_buf));
   oldName = QString::fromUtf8(old_name_buf);

   /* Block this signal because setData() would trigger
    * an infinite loop here */
   disconnect(m_listWidget, SIGNAL(itemChanged(QListWidgetItem*)),
         this, SLOT(onCurrentListItemDataChanged(QListWidgetItem*)));

   /* The rules (only inside the playlists directory - special
    * playlists keep their name - never over an existing one) and the
    * move live in the core, shared with the native companions. */
   if (companion_core_playlist_rename(ui_companion_qt_core(), old_path,
            newName.toUtf8().constData(), new_path, sizeof(new_path)))
      item->setData(Qt::UserRole, QString::fromUtf8(new_path));
   else
      item->setText(oldName);

   connect(m_listWidget, SIGNAL(itemChanged(QListWidgetItem*)),
         this, SLOT(onCurrentListItemDataChanged(QListWidgetItem*)));
}

void MainWindow::onCurrentItemChanged(const QModelIndex &index)
{
   onCurrentItemChanged(index.data(
            PlaylistModel::ENTRY).value<PlaylistEntry>());
}

void MainWindow::onCurrentFileChanged(const QModelIndex &index)
{
   onCurrentItemChanged(getFileContentEntry(index));
}

void MainWindow::onCurrentItemChanged(const PlaylistEntry &entry)
{
   size_t i;
   const QString &path = entry.path;
   bool acceptDrop     = false;

   m_playlistModel->stopAnimation();     /* the old selection's, if any */
   if (m_playlistModel->isSupportedImage(path))
   {
      /* A regular image file in the file browser: every pane previews
       * it. Decoded and scaled by the engine off the UI thread (these
       * can be multi-GiB after decoding); blank until it lands, which
       * also clears the previous selection's image. A decode still
       * running for the previous selection is abandoned first, so a
       * quick run through a folder of large images never queues up. */
      m_playlistModel->abandonPending();
      for (i = 0; i < 4; i++)
         showSidebarImage((int)i, path, false);
      /* And, like RetroArch's File Browser, an animated file plays in
       * the pane: frames at the first widget's size, shown in every
       * widget waiting on this path. */
      {
         ThumbnailWidget *tw = findChild<ThumbnailWidget*>(qt_thumbnail_widget_names[0]);
         m_playlistModel->animateImage(path, VIDEO_SCALE_PACK(
               (tw && tw->width()  > 32) ? tw->width()  : 256,
               (tw && tw->height() > 32) ? tw->height() : 256));
      }
   }
   else
   {
      if (      m_currentBrowser == BROWSER_TYPE_PLAYLISTS
            && !currentPlaylistIsSpecial())
         acceptDrop = true;

      for (i = 0; i < 4; i++)
         showSidebarImage((int)i, m_playlistModel->getThumbnailPath(
               entry, qt_thumbnail_subdirs[i]), acceptDrop);
   }
   setCoreActions();
}


void MainWindow::setThumbnail(QString widgetName,
      QPixmap &pixmap, bool acceptDrop)
{
   ThumbnailWidget *thumbnail = findChild<ThumbnailWidget*>(widgetName);
   if (thumbnail)
      thumbnail->setPixmap(pixmap, acceptDrop);
}

void MainWindow::onThumbnailDockVisibilityChanged(bool visible)
{
   QDockWidget *dock;
   int i;

   if (!visible)
      return;

   dock = qobject_cast<QDockWidget*>(sender());
   if (!dock)
      return;

   for (i = 0; i < 4; i++)
      if (dock->objectName() == qt_thumbnail_dock_names[i])
         break;

   if (i >= 4)
      return;

   /* Queued, so the dock has its shown size when the image is asked
    * for at it. */
   QMetaObject::invokeMethod(this, "onThumbnailDockShown",
         Qt::QueuedConnection, Q_ARG(int, i));
}

void MainWindow::onThumbnailDockShown(int idx)
{
   if (idx >= 0 && idx < 4 && !m_sidebarPending[idx].isEmpty())
      showSidebarImage(idx, m_sidebarPending[idx], m_sidebarAcceptDrop);
}

/* Show @path in sidebar widget @idx through the model's engine: from
 * the cache at once, otherwise blank now and filled in by
 * onThumbnailReady(). Never decodes on the UI thread. */
void MainWindow::showSidebarImage(int idx, const QString &path, bool acceptDrop)
{
   ThumbnailWidget *tw = findChild<ThumbnailWidget*>(qt_thumbnail_widget_names[idx]);
   QPixmap pm;
   unsigned dims;
   m_sidebarPending[idx] = path;
   m_sidebarAcceptDrop   = acceptDrop;
   if (!tw)
      return;
   dims = VIDEO_SCALE_PACK(tw->width()  > 32 ? tw->width()  : 256,
                           tw->height() > 32 ? tw->height() : 256);
   if (path.isEmpty() || !m_playlistModel)
   {
      setThumbnail(qt_thumbnail_widget_names[idx], pm, acceptDrop);
      return;
   }
   if (m_playlistModel->imageAt(path, dims, &pm))
   {
      setThumbnail(qt_thumbnail_widget_names[idx], pm, acceptDrop);
      return;
   }
   setThumbnail(qt_thumbnail_widget_names[idx], pm, acceptDrop); /* blank */
   m_playlistModel->requestImage(path, dims);
}

void MainWindow::onFrameReady(const QString &path, const QPixmap &frame)
{
   int i;
   QPixmap pm = frame;
   for (i = 0; i < 4; i++)
      if (m_sidebarPending[i] == path)
         setThumbnail(qt_thumbnail_widget_names[i], pm, m_sidebarAcceptDrop);
}

void MainWindow::onThumbnailReady(const QString &path)
{
   int i;
   for (i = 0; i < 4; i++)
   {
      ThumbnailWidget *tw;
      QPixmap pm;
      if (m_sidebarPending[i] != path)
         continue;
      tw = findChild<ThumbnailWidget*>(qt_thumbnail_widget_names[i]);
      if (!tw)
         continue;
      if (m_playlistModel->imageAt(path, VIDEO_SCALE_PACK(
                  tw->width()  > 32 ? tw->width()  : 256,
                  tw->height() > 32 ? tw->height() : 256), &pm))
         setThumbnail(qt_thumbnail_widget_names[i], pm, m_sidebarAcceptDrop);
   }
}

void MainWindow::setCurrentViewType(ViewType viewType)
{
   m_viewType = viewType;

   switch (viewType)
   {
      case VIEW_TYPE_ICONS:
         m_playlistViews->setCurrentWidget(m_gridView);
         m_zoomWidget->show();
         break;
      case VIEW_TYPE_LIST:
      default:
         m_playlistViews->setCurrentWidget(m_tableView);
         m_zoomWidget->hide();
         break;
   }
}

void MainWindow::setCurrentThumbnailType(ThumbnailType thumbnailType)
{
   m_thumbnailType = thumbnailType;

   m_playlistModel->setThumbnailType(thumbnailType);
   updateVisibleItems();
   m_gridView->viewport()->update();
}

MainWindow::ViewType MainWindow::getCurrentViewType() { return m_viewType; }
ThumbnailType MainWindow::getCurrentThumbnailType()   { return m_thumbnailType;}

void MainWindow::onCurrentListItemChanged(
      QListWidgetItem *current, QListWidgetItem *previous)
{
   (void)(current);
   (void)(previous);

   initContentTableWidget();

   setCoreActions();
}

QTableView* MainWindow::fileTableView()       { return m_fileTableView; }
PlaylistModel* MainWindow::playlistModel()    { return m_playlistModel; }
QStackedWidget* MainWindow::centralWidget()   { return m_centralWidget; }
FileDropWidget* MainWindow::playlistViews()   { return m_playlistViews; }
QWidget* MainWindow::playlistViewsAndFooter() {return m_playlistViewsAndFooter;}

void MainWindow::onBrowserDownloadsClicked()
{
   QModelIndex index;
   QDir dir(config_get_ptr()->paths.directory_core_assets);
   QString path           = dir.absolutePath();

   m_pendingDirScrollPath = path;

   index                  = m_dirModel->index(path);

   m_dirTree->setCurrentIndex(index);

   onDownloadScroll(path);
}

void MainWindow::onDownloadScroll(QString path)
{
   QModelIndex index = m_dirModel->index(path);
   m_dirTree->scrollTo(index, QAbstractItemView::PositionAtTop);
   m_dirTree->expand(index);

   /* FIXME: Find a way to make this unnecessary */
   emit scrollToDownloadsAgain(path);
}

void MainWindow::onDownloadScrollAgain(QString path)
{
   QModelIndex index = m_dirModel->index(path);
   m_dirTree->scrollTo(index, QAbstractItemView::PositionAtTop);
   m_dirTree->expand(index);
}

void MainWindow::onBrowserUpClicked()
{
   QDir dir(m_dirModel->filePath(m_dirTree->currentIndex()));

   dir.cdUp();

   m_dirTree->setCurrentIndex(m_dirModel->index(dir.absolutePath()));
   m_dirTree->scrollTo(m_dirTree->currentIndex(),
         QAbstractItemView::EnsureVisible);
}

#ifdef QT_ONLINE_UPDATER
struct QtUpdaterListingData
{
   QPointer<MainWindow> window;
   int type;
   QString path;
};

struct QtUpdaterDownloadData
{
   QPointer<MainWindow> window;
   QString fileName;
   QByteArray outputPath; /* UTF-8, as the tasks take it */
   bool autoExtract;
   bool refreshFileBrowser;
};

static QString qt_updater_wrap_tooltip(const QString &text, int lineLength)
{
   QString wrapped;
   int lineStart = 0;
   if (lineLength < 1)
      return text;
   while (lineStart < text.size())
   {
      int lineEnd = qMin(lineStart + lineLength, text.size());
      if (lineEnd < text.size())
      {
         int breakAt = lineEnd;
         while (breakAt > lineStart && !text.at(breakAt).isSpace())
            breakAt--;
         /* Keep long words intact, even if this makes one line longer. */
         if (breakAt == lineStart)
         {
            breakAt = lineEnd;
            while (breakAt < text.size() && !text.at(breakAt).isSpace())
               breakAt++;
         }
         lineEnd = breakAt;
      }
      wrapped += text.mid(lineStart, lineEnd - lineStart).trimmed();
      lineStart = lineEnd;
      while (lineStart < text.size() && text.at(lineStart).isSpace())
         lineStart++;
      if (lineStart < text.size())
         wrapped += QLatin1Char('\n');
   }
   return wrapped;
}

static void qt_updater_listing_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   http_transfer_data_t *data = (http_transfer_data_t*)task_data;
   QtUpdaterListingData *listing = (QtUpdaterListingData*)user_data;
   QStringList entries;
   if (listing && data && !err && data->status >= 200
         && data->status < 300 && data->data && data->len)
   {
      /* Read in place from the body: only an accepted line becomes a
       * string. Buildbot .index-dirs entries may end in a slash; keep
       * relative paths, reject traversal and absolute paths. */
      const char *p   = data->data;
      const char *end = p + data->len;
      while (p < end)
      {
         const char *nl = (const char*)memchr(p, '\n', (size_t)(end - p));
         const char *b  = p;
         const char *e  = nl ? nl : end;
         const char *c;
         bool safe      = true;
         p              = nl ? nl + 1 : end;
         while (b < e && ISSPACE((unsigned char)*b))
            b++;
         while (e > b && ISSPACE((unsigned char)e[-1]))
            e--;
         while (e > b && e[-1] == '/')
            e--;
         if (     e == b || *b == '/'
               || memchr(b, '\\', (size_t)(e - b)))
            continue;
         for (c = b; ; )
         {
            const char *slash = (const char*)memchr(c, '/', (size_t)(e - c));
            size_t      n     = (size_t)((slash ? slash : e) - c);
            if (     n == 0
                  || (n == 1 && c[0] == '.')
                  || (n == 2 && c[0] == '.' && c[1] == '.'))
            {
               safe = false;
               break;
            }
            if (!slash)
               break;
            c = slash + 1;
         }
         if (safe)
            entries.append(QString::fromUtf8(b, (int)(e - b)));
      }
   }
   if (listing && listing->window)
      QMetaObject::invokeMethod(listing->window.data(), "onUpdaterListingFinished",
            Qt::QueuedConnection, Q_ARG(QStringList, entries),
            Q_ARG(int, listing->type), Q_ARG(QString, listing->path));
   delete listing;
}

static bool qt_updater_request_listing(MainWindow *window,
      const QString &relativePath, const QString &indexName, int type)
{
   settings_t *settings = config_get_ptr();
   char url[PATH_MAX_LENGTH];
   char encodedUrl[PATH_MAX_LENGTH];
   QString remotePath = relativePath;
   QtUpdaterListingData *listing = new QtUpdaterListingData;
   if (!settings || !*settings->paths.network_buildbot_assets_url)
   {
      delete listing;
      return false;
   }
   if (!remotePath.endsWith(QLatin1Char('/')))
      remotePath += QLatin1Char('/');
   remotePath += indexName;
   QByteArray pathBytes = remotePath.toUtf8();
   fill_pathname_join_special(url, settings->paths.network_buildbot_assets_url,
         pathBytes.constData(), sizeof(url));
   net_http_urlencode_full(encodedUrl, url, sizeof(encodedUrl));
   listing->window = window;
   listing->type = type;
   listing->path = relativePath;
   if (!task_push_http_transfer(encodedUrl, true, "GET",
            qt_updater_listing_callback, listing))
   {
      delete listing;
      return false;
   }
   return true;
}

/* The folder a finished download landed in, when the browser shows it. */
static QString qt_updater_download_folder(const QtUpdaterDownloadData *download)
{
   const char *path  = download->outputPath.constData();
   const char *slash = download->refreshFileBrowser
      ? find_last_slash(path) : NULL;
   return slash ? QString::fromUtf8(path, (int)(slash - path)) : QString();
}

#ifdef HAVE_COMPRESSION
static void qt_updater_decompress_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   decompress_task_data_t *dec = (decompress_task_data_t*)task_data;
   QtUpdaterDownloadData *download = (QtUpdaterDownloadData*)user_data;
   bool success = dec && !err;

   /* Match the internal menu's cb_decompressed(): remove the downloaded
    * archive after extraction has finished, then release task data. */
   if (dec)
   {
      if (dec->source_file && *dec->source_file
            && filestream_exists(dec->source_file))
         filestream_delete(dec->source_file);
      free(dec->source_file);
      free(dec);
   }

   if (download && download->window)
      QMetaObject::invokeMethod(download->window.data(),
            "onUpdaterDownloadFinished", Qt::QueuedConnection,
            Q_ARG(QString, download->fileName), Q_ARG(bool, success),
            Q_ARG(QString, qt_updater_download_folder(download)));
   delete download;
}
#endif

static void qt_updater_download_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   http_transfer_data_t *data = (http_transfer_data_t*)task_data;
   QtUpdaterDownloadData *download = (QtUpdaterDownloadData*)user_data;
   bool success = data && !err && data->status >= 200 && data->status < 300;
#ifdef HAVE_COMPRESSION
   if (success && download && download->autoExtract)
   {
      const char *outputPath = download->outputPath.constData();
      if (path_is_compressed_file(outputPath))
      {
         char dirPath[PATH_MAX_LENGTH];
         fill_pathname_basedir(dirPath, outputPath, sizeof(dirPath));
         if (task_check_decompress(outputPath)
               || !task_push_decompress(outputPath, dirPath,
                  NULL, NULL, NULL, qt_updater_decompress_callback,
                  download, NULL, false))
            success = false;
         else
            return; /* The decompression callback owns download now. */
      }
   }
#endif
   if (download && download->window)
      QMetaObject::invokeMethod(download->window.data(),
            "onUpdaterDownloadFinished", Qt::QueuedConnection,
            Q_ARG(QString, download->fileName), Q_ARG(bool, success),
            Q_ARG(QString, qt_updater_download_folder(download)));
   delete download;
}

static bool qt_updater_download_file(MainWindow *window,
      const QString &remoteRelativePath, const QString &localBaseDirectory,
      const QString &displayName, bool refreshFileBrowser)
{
   settings_t *settings = config_get_ptr();
   char url[PATH_MAX_LENGTH];
   char encodedUrl[PATH_MAX_LENGTH];
   char outputPath[PATH_MAX_LENGTH];
   char *slash;
   QByteArray remoteBytes = remoteRelativePath.toUtf8();
   QByteArray baseBytes = localBaseDirectory.toUtf8();
   /* the local path is the remote one past its top folder */
   const char *localPath  = remoteBytes.constData();
   if (!strncmp(localPath, "system/", 7))
      localPath += 7;
   else if (!strncmp(localPath, "cores/", 6))
      localPath += 6;
   QtUpdaterDownloadData *download = new QtUpdaterDownloadData;
   if (!settings || !*settings->paths.network_buildbot_assets_url
         || baseBytes.isEmpty())
   {
      delete download;
      return false;
   }
   fill_pathname_join_special(url, settings->paths.network_buildbot_assets_url,
         remoteBytes.constData(), sizeof(url));
   net_http_urlencode_full(encodedUrl, url, sizeof(encodedUrl));
   fill_pathname_join_special(outputPath, baseBytes.constData(),
         localPath, sizeof(outputPath));
   /* its folder, made from the path itself, cut and restored */
   if ((slash = find_last_slash(outputPath)))
   {
      char kept = *slash;
      bool made;
      *slash    = '\0';
      made      = path_mkdir(outputPath);
      *slash    = kept;
      if (!made)
      {
         delete download;
         return false;
      }
   }
   download->window = window;
   download->fileName = displayName;
   download->outputPath = QByteArray(outputPath);
   download->refreshFileBrowser = refreshFileBrowser;
#ifdef HAVE_COMPRESSION
   download->autoExtract = settings->bools.network_buildbot_auto_extract_archive;
#else
   download->autoExtract = false;
#endif
   if (!task_push_http_download_file(encodedUrl, outputPath, false,
            "Qt Updater download", qt_updater_download_callback, download))
   {
      delete download;
      return false;
   }
   return true;
}

static void qt_updater_request_content_listing(MainWindow *window,
      const QString &relativePath, int type)
{
   if (!qt_updater_request_listing(window, relativePath,
            type == 4 ? FILE_PATH_INDEX_DIRS_URL : FILE_PATH_INDEX_URL, type))
      window->showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_CONTENT_LIST_FAILED),
            MainWindow::MSGBOX_TYPE_ERROR);
}
#endif

#ifdef QT_ONLINE_UPDATER
/* The Online Updater entries this window has a view or an action for;
 * which of them appear, and in what order, is the menu's list. */
static const enum msg_hash_enums qt_updater_entries[] = {
   MENU_ENUM_LABEL_CORE_UPDATER_LIST,
   MENU_ENUM_LABEL_UPDATE_INSTALLED_CORES,
   MENU_ENUM_LABEL_DOWNLOAD_CORE_SYSTEM_FILES,
   MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS,
   MENU_ENUM_LABEL_UPDATE_CORE_INFO_FILES,
   MENU_ENUM_LABEL_UPDATE_ASSETS,
   MENU_ENUM_LABEL_UPDATE_AUTOCONFIG_PROFILES,
   MENU_ENUM_LABEL_UPDATE_CHEATS,
   MENU_ENUM_LABEL_UPDATE_DATABASES,
   MENU_ENUM_LABEL_UPDATE_OVERLAYS,
   MENU_ENUM_LABEL_UPDATE_CG_SHADERS,
   MENU_ENUM_LABEL_UPDATE_GLSL_SHADERS,
   MENU_ENUM_LABEL_UPDATE_SLANG_SHADERS
};

static file_list_t *qt_updater_list_build(void)
{
   settings_t *settings = config_get_ptr();
   file_list_t *list    = (file_list_t*)calloc(1, sizeof(*list));
   if (list && menu_displaylist_online_updater_shown(settings))
      menu_displaylist_parse_online_updater(list, settings);
   return list;
}

static enum msg_hash_enums qt_updater_entry_at(const file_list_t *list,
      size_t i)
{
   size_t j;
   const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
      list->list[i].actiondata;
   if (cbs)
      for (j = 0; j < ARRAY_SIZE(qt_updater_entries); j++)
         if (cbs->enum_idx == qt_updater_entries[j])
            return cbs->enum_idx;
   return MSG_UNKNOWN;
}

#endif

/* The buttons follow the menu's Online Updater list, rebuilt each time
 * the tab is shown so setting changes are picked up. */
void MainWindow::rebuildUpdaterButtons()
{
#ifdef QT_ONLINE_UPDATER
   QLayout *layout   = m_updaterHomeWidget->layout();
   QLayoutItem *item = NULL;
   size_t i;

   if (!layout)
      return;
   while ((item = layout->takeAt(0)) != NULL)
   {
      delete item->widget();
      delete item;
   }

   /* kept: a button runs its entry from this list */
   file_list_free(m_updaterList);
   if ((m_updaterList = qt_updater_list_build()))
   {
      file_list_t *list = m_updaterList;
      for (i = 0; i < list->size; i++)
      {
         enum msg_hash_enums entry = qt_updater_entry_at(list, i);
         QPushButton *button;
         QString text;
         if (entry == MSG_UNKNOWN)
            continue;
         text = QString::fromUtf8(list->list[i].path);
         if (     entry == MENU_ENUM_LABEL_CORE_UPDATER_LIST
               || entry == MENU_ENUM_LABEL_DOWNLOAD_CORE_SYSTEM_FILES
               || entry == MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS)
            text += QStringLiteral("...");
         button = new QPushButton(text, m_updaterHomeWidget);
         button->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
         button->setProperty("updater_action", (int)entry);
         button->setProperty("updater_entry", (qulonglong)i);
         layout->addWidget(button);
         connect(button, SIGNAL(clicked()), this,
               SLOT(onUpdaterActionClicked()));
      }
   }
   if (layout->count() == 0)
      layout->addWidget(new QLabel(
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_ITEMS),
               m_updaterHomeWidget));
   static_cast<QVBoxLayout*>(layout)->addStretch(1);
#endif
}

void MainWindow::onUpdaterActionClicked()
{
#ifdef QT_ONLINE_UPDATER
   QPushButton *button = qobject_cast<QPushButton*>(sender());
   settings_t *settings = config_get_ptr();
   int action;

   if (!button)
      return;

   action = button->property("updater_action").toInt();
   if (action == MENU_ENUM_LABEL_CORE_UPDATER_LIST)
   {
      core_updater_list_t *coreList = core_updater_list_get_cached();
      if (!coreList)
      {
         if (!core_updater_list_init_cached())
         {
            showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_CORE_LIST_INIT_FAILED), MSGBOX_TYPE_ERROR);
            return;
         }
         coreList = core_updater_list_get_cached();
      }
      if (!coreList)
         return;

      core_updater_list_reset(coreList);
      m_coreUpdaterTable->setRowCount(0);
      m_coreUpdaterTable->setSortingEnabled(false);
      m_updaterViewType = 1;
      m_updaterNavigationWidget->hide();
      m_updaterDirectoryTree->hide();
      m_coreUpdaterTable->setColumnCount(3);
      m_coreUpdaterTable->setHorizontalHeaderLabels(QStringList()
            << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_CORE_NAME) << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_LICENSES) << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_DATE));
      m_centralWidget->setCurrentWidget(m_updaterContentWidget);
      {
         command_event(CMD_EVENT_NETWORK_INIT, NULL);
         if (!task_push_get_core_updater_list(coreList, false, false))
         {
            showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_CORE_LIST_START_FAILED), MSGBOX_TYPE_ERROR);
            return;
         }
      }
   }
   else if (action == MENU_ENUM_LABEL_DOWNLOAD_CORE_SYSTEM_FILES)
   {
      m_updaterViewType = 2;
      m_coreUpdaterTable->clearContents();
      m_coreUpdaterTable->setRowCount(0);
      m_coreUpdaterTable->setSortingEnabled(false);
      m_coreUpdaterTable->setColumnCount(1);
      m_coreUpdaterTable->setHorizontalHeaderLabels(QStringList() << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_FILE_NAME));
      m_coreUpdaterTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
      m_updaterNavigationWidget->hide();
      m_updaterDirectoryTree->hide();
      m_centralWidget->setCurrentWidget(m_updaterContentWidget);
      if (!*settings->paths.network_buildbot_assets_url)
      {
         showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_NO_BUILDBOT_URL), MSGBOX_TYPE_ERROR);
         return;
      }
      command_event(CMD_EVENT_NETWORK_INIT, NULL);
      if (!qt_updater_request_listing(this, QStringLiteral("system"),
               FILE_PATH_INDEX_URL, 2))
         showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_SYSTEM_FILES_LIST_FAILED), MSGBOX_TYPE_ERROR);
   }
   else if (action == MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS)
   {
      m_updaterViewType = 3;
      m_updaterContentPath = QStringLiteral("cores");
      m_coreUpdaterTable->clearContents();
      m_coreUpdaterTable->setRowCount(0);
      m_coreUpdaterTable->setSortingEnabled(false);
      m_coreUpdaterTable->setColumnCount(1);
      m_coreUpdaterTable->setHorizontalHeaderLabels(QStringList() << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NAME));
      m_coreUpdaterTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
      m_updaterHomeWidget->hide();
      m_updaterNavigationWidget->show();
      m_updaterDirectoryTree->show();
      m_updaterDirectoryTree->clear();
      m_updaterDirectoryTree->setHeaderHidden(true);
      {
         QTreeWidgetItem *root = new QTreeWidgetItem(m_updaterDirectoryTree);
         root->setText(0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_CORES));
         root->setData(0, Qt::UserRole, m_updaterContentPath);
         root->setIcon(0, m_folderIcon);
         root->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
         new QTreeWidgetItem(root);
         m_updaterDirectoryTree->setCurrentItem(root);
      }
      m_centralWidget->setCurrentWidget(m_updaterContentWidget);
      command_event(CMD_EVENT_NETWORK_INIT, NULL);
      qt_updater_request_content_listing(this, m_updaterContentPath, 4);
   }
   else
   {
      /* an entry without a view here runs the menu's own OK for it */
      size_t i = (size_t)button->property("updater_entry").toULongLong();
      menu_file_list_cbs_t *cbs = (m_updaterList && i < m_updaterList->size)
         ? (menu_file_list_cbs_t*)m_updaterList->list[i].actiondata : NULL;
      if (cbs && cbs->action_ok)
         cbs->action_ok(m_updaterList->list[i].path,
               m_updaterList->list[i].label, m_updaterList->list[i].type,
               i, i);
   }
#else
   (void)sender();
#endif
}

/* The cached core list was published: shown if the core list is the
 * view, an empty one being a fetch that failed. */
void MainWindow::onCoreUpdaterListPublished()
{
#ifdef QT_ONLINE_UPDATER
   core_updater_list_t *coreList = core_updater_list_get_cached();
   size_t count = coreList ? core_updater_list_size(coreList) : 0;

   if (m_currentBrowser != BROWSER_TYPE_UPDATER || m_updaterViewType != 1)
      return;
   if (count > 0)
   {
      size_t i;
      m_coreUpdaterTable->setSortingEnabled(false);
      m_coreUpdaterTable->setRowCount((int)count);
      for (i = 0; i < count; i++)
      {
         const core_updater_list_entry_t *entry = NULL;
         QString license;
         QString date;
         int row = (int)i;
         if (!core_updater_list_get_index(coreList, i, &entry) || !entry)
            continue;
         if (entry->licenses)
            license = QString::fromUtf8(entry->licenses)
                  .replace(QChar('|'), QString(", "));
         if (entry->date.year)
            date = QStringLiteral("%1-%2-%3").arg(entry->date.year, 4, 10, QChar('0'))
                  .arg(entry->date.month, 2, 10, QChar('0'))
                  .arg(entry->date.day, 2, 10, QChar('0'));
         QTableWidgetItem *nameItem = new QTableWidgetItem(
               QString::fromUtf8(entry->display_name ? entry->display_name : entry->remote_filename));
         nameItem->setData(Qt::UserRole, QString::fromUtf8(entry->remote_filename));
         nameItem->setToolTip(qt_updater_wrap_tooltip(
               QString::fromUtf8(entry->description ? entry->description : ""), 75));
         m_coreUpdaterTable->setItem(row, 0, nameItem);
         m_coreUpdaterTable->setItem(row, 1, new QTableWidgetItem(license));
         m_coreUpdaterTable->setItem(row, 2, new QTableWidgetItem(date));
      }
      m_coreUpdaterTable->setSortingEnabled(true);
      m_coreUpdaterTable->resizeColumnsToContents();
      applySearch();
      return;
   }

   showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_CORE_LIST_FAILED), MSGBOX_TYPE_ERROR);
#endif
}

void MainWindow::onCoreUpdaterTableContextMenuRequested(const QPoint &pos)
{
#ifdef QT_ONLINE_UPDATER
   QModelIndex index = m_coreUpdaterTable->indexAt(pos);
   QTableWidgetItem *item = index.isValid()
         ? m_coreUpdaterTable->item(index.row(), 0) : NULL;
   QMenu menu(this);
   QAction *action = NULL;
   QString entryType;
   if (!item)
      return;
   m_coreUpdaterTable->selectRow(index.row());
   entryType = item->data(Qt::UserRole + 1).toString();
   if (entryType == QStringLiteral("empty"))
      return;
   action = menu.addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_DOWNLOAD));
   if (menu.exec(m_coreUpdaterTable->viewport()->mapToGlobal(pos)) != action)
      return;
   onUpdaterTableDoubleClicked(index);
#else
   (void)pos;
#endif
}

void MainWindow::onUpdaterListingFinished(QStringList entries, int type, QString path)
{
   int i;
   if (m_currentBrowser != BROWSER_TYPE_UPDATER)
      return;
   if ((type == 2 && m_updaterViewType != 2)
         || ((type == 4 || type == 5) && m_updaterViewType != 3)
         || (type == 5 && path != m_updaterContentPath))
      return;
   if (type == 2)
   {
      if (entries.isEmpty())
      {
         QTableWidgetItem *item = new QTableWidgetItem(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_NO_ENTRIES));
         item->setData(Qt::UserRole + 1, QStringLiteral("empty"));
         m_coreUpdaterTable->insertRow(0);
         m_coreUpdaterTable->setItem(0, 0, item);
      }
      for (i = 0; i < entries.size(); i++)
      {
         QTableWidgetItem *item = new QTableWidgetItem(entries.at(i));
         item->setData(Qt::UserRole + 1, QStringLiteral("system-file"));
         m_coreUpdaterTable->insertRow(m_coreUpdaterTable->rowCount());
         m_coreUpdaterTable->setItem(m_coreUpdaterTable->rowCount() - 1, 0, item);
      }
   }
   else if (type == 4)
   {
      QTreeWidgetItem *parentItem = NULL;
      QList<QTreeWidgetItem*> pending;
      pending.append(m_updaterDirectoryTree->invisibleRootItem());
      while (!pending.isEmpty() && !parentItem)
      {
         QTreeWidgetItem *candidate = pending.takeFirst();
         if (candidate->data(0, Qt::UserRole).toString() == path)
            parentItem = candidate;
         else
         {
            int child;
            for (child = 0; child < candidate->childCount(); child++)
               pending.append(candidate->child(child));
         }
      }
      if (parentItem)
      {
         parentItem->setData(0, Qt::UserRole + 1, true);
         while (parentItem->childCount() > 0)
            delete parentItem->takeChild(0);
         parentItem->setChildIndicatorPolicy(entries.isEmpty()
               ? QTreeWidgetItem::DontShowIndicatorWhenChildless
               : QTreeWidgetItem::ShowIndicator);
         for (i = 0; i < entries.size(); i++)
         {
            QString childPath = path + QLatin1Char('/') + entries.at(i);
            QTreeWidgetItem *child = new QTreeWidgetItem(parentItem);
            child->setText(0, entries.at(i));
            child->setData(0, Qt::UserRole, childPath);
            child->setIcon(0, m_folderIcon);
            child->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
            new QTreeWidgetItem(child);
         }
         parentItem->setExpanded(true);
      }
      if (path == m_updaterContentPath)
      {
#ifdef QT_ONLINE_UPDATER
         qt_updater_request_content_listing(this, path, 5);
#endif
      }
   }
   else if (type == 5)
   {
      m_coreUpdaterTable->setUpdatesEnabled(false);
      m_coreUpdaterTable->clearContents();
      m_coreUpdaterTable->setRowCount(0);
      if (entries.isEmpty())
      {
         QTableWidgetItem *item = new QTableWidgetItem(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_NO_FILES));
         item->setData(Qt::UserRole + 1, QStringLiteral("empty"));
         m_coreUpdaterTable->insertRow(0);
         m_coreUpdaterTable->setItem(0, 0, item);
      }
      for (i = 0; i < entries.size(); i++)
      {
         QTableWidgetItem *item = new QTableWidgetItem(entries.at(i));
         item->setData(Qt::UserRole + 1, QStringLiteral("content-file"));
         item->setData(Qt::UserRole, entries.at(i));
         m_coreUpdaterTable->insertRow(m_coreUpdaterTable->rowCount());
         m_coreUpdaterTable->setItem(m_coreUpdaterTable->rowCount() - 1, 0, item);
      }
      m_coreUpdaterTable->setUpdatesEnabled(true);
      m_coreUpdaterTable->viewport()->update();
   }
   applySearch();
}

void MainWindow::onUpdaterDownloadFinished(QString fileName, bool success,
      QString folder)
{
   if (success)
   {
      showStatusMessage(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_DOWNLOADED)).arg(fileName), 1, 4000, true);
      if (!folder.isEmpty())
      {
         /* the download's folder and whatever its extraction made */
         relistFileSystemFolder(folder);
         /* The table uses the companion core's own listing, not the
          * QFileSystemModel. Re-enumerate its current directory as well. */
         /* browse_open copies the folder before replacing anything */
         companion_core_t *core = ui_companion_qt_core();
         const char *browseDir = companion_core_browse_dir(core);
         if (browseDir && *browseDir)
            companion_core_browse_open(core, browseDir);
      }
   }
   else
      showMessageBox(QString(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_DOWNLOAD_FAILED)).arg(fileName), MSGBOX_TYPE_ERROR);
}

void MainWindow::onUpdaterBackClicked()
{
   m_updaterViewType = 0;
   m_updaterHomeWidget->show();
   m_updaterNavigationWidget->hide();
   m_updaterDirectoryTree->hide();
   m_centralWidget->setCurrentWidget(m_updaterEmptyWidget);
}

void MainWindow::onUpdaterUpClicked()
{
#ifdef QT_ONLINE_UPDATER
   QTreeWidgetItem *item = m_updaterDirectoryTree->currentItem();
   if (!item)
      return;
   QTreeWidgetItem *parent = item->parent();
   if (!parent)
      return;
   m_updaterDirectoryTree->setCurrentItem(parent);
   m_updaterContentPath = parent->data(0, Qt::UserRole).toString();
   qt_updater_request_content_listing(this, m_updaterContentPath, 5);
#endif
}

void MainWindow::onUpdaterTopClicked()
{
#ifdef QT_ONLINE_UPDATER
   QTreeWidgetItem *root = m_updaterDirectoryTree->topLevelItem(0);
   if (!root)
      return;
   m_updaterDirectoryTree->setCurrentItem(root);
   m_updaterContentPath = root->data(0, Qt::UserRole).toString();
   qt_updater_request_content_listing(this, m_updaterContentPath, 5);
#endif
}

void MainWindow::onUpdaterTableDoubleClicked(const QModelIndex &index)
{
#ifdef QT_ONLINE_UPDATER
   QTableWidgetItem *item = index.isValid()
         ? m_coreUpdaterTable->item(index.row(), 0) : NULL;
   QString entryType;

   if (!item)
      return;
   entryType = item->data(Qt::UserRole + 1).toString();
   if (entryType == QStringLiteral("empty"))
      return;

   if (m_updaterViewType == 1)
   {
      core_updater_list_t *coreList = core_updater_list_get_cached();
      QByteArray filename = item->data(Qt::UserRole).toString().toUtf8();
      settings_t *settings = config_get_ptr();
      if (coreList && !filename.isEmpty())
      {
            task_push_core_updater_download(coreList, filename.constData(), 0,
                  false, settings->bools.core_updater_auto_backup,
                  (size_t)settings->uints.core_updater_auto_backup_history_size,
                  settings->paths.directory_libretro,
                  settings->paths.directory_core_assets);
      }
   }
   else if (m_updaterViewType == 2)
   {
      QString fileName = item->text();
      if (!qt_updater_download_file(this,
               QStringLiteral("system/") + fileName,
               QString::fromUtf8(config_get_ptr()->paths.directory_system),
               fileName, false))
         showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_DOWNLOAD_START_FAILED), MSGBOX_TYPE_ERROR);
   }
   else if (m_updaterViewType == 3)
   {
      QString name = item->text();
      QString remotePath = m_updaterContentPath + QLatin1Char('/') + name;
      if (!qt_updater_download_file(this, remotePath,
               QString::fromUtf8(config_get_ptr()->paths.directory_core_assets),
               name, true))
         showMessageBox(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_DOWNLOAD_START_FAILED), MSGBOX_TYPE_ERROR);
   }
#else
   (void)index;
#endif
}

void MainWindow::onUpdaterDirectoryExpanded(QTreeWidgetItem *item)
{
#ifdef QT_ONLINE_UPDATER
   QString path;
   if (!item)
      return;
   path = item->data(0, Qt::UserRole).toString();
   if (path.isEmpty() || item->data(0, Qt::UserRole + 1).toBool())
      return;
   item->setData(0, Qt::UserRole + 1, true);
   qt_updater_request_content_listing(this, path, 4);
#else
   (void)item;
#endif
}

void MainWindow::onUpdaterDirectoryClicked(QTreeWidgetItem *item, int column)
{
#ifdef QT_ONLINE_UPDATER
   QString path;
   (void)column;
   if (!item)
      return;
   path = item->data(0, Qt::UserRole).toString();
   if (path.isEmpty() || path == m_updaterContentPath)
      return;
   m_updaterContentPath = path;
   qt_updater_request_content_listing(this, m_updaterContentPath, 5);
#else
   (void)item;
   (void)column;
#endif
}

void MainWindow::onBrowserStartClicked()
{
   QModelIndex index = m_dirModel->index(
         config_get_ptr()->paths.directory_menu_content);

   if (!index.isValid())
      return;

   m_dirTree->setCurrentIndex(index);
   m_dirTree->selectionModel()->select(index,
         QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
   m_dirTree->scrollTo(index, QAbstractItemView::PositionAtTop);
}

ListWidget* MainWindow::playlistListWidget() { return m_listWidget; }
TreeView* MainWindow::dirTreeView() { return m_dirTree; }

void MainWindow::onTimeout()
{
   uint8_t flags = content_get_flags();
   updateQuickMenuOpacity();

   /* Pump the task queue to process pending HTTP transfers etc. */
   task_queue_check();

   if (flags & CONTENT_ST_FLAG_IS_INITED)
   {
      if (m_runPushButton->isVisible())
         m_runPushButton->hide();
      if (!m_stopPushButton->isVisible())
         m_stopPushButton->show();
   }
   else
   {
      if (!m_runPushButton->isVisible())
         m_runPushButton->show();
      if (m_stopPushButton->isVisible())
         m_stopPushButton->hide();
   }

   setCurrentCoreLabel();
}

void MainWindow::onStopClicked()
{
   companion_core_unload_core(qt_companion_core);
   setCurrentCoreLabel();
   activateWindow();
   raise();
}

void MainWindow::setCurrentCoreLabel()
{
   bool update                       = false;
   companion_core_t *core            = ui_companion_qt_core();
   QString libraryName               = companion_core_current_core_name(core);
   const char *no_core_str           = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE);

   if (     (m_statusLabel->text().isEmpty())
         || (m_currentCore != no_core_str && libraryName.isEmpty())
      )
   {
      m_currentCore           = no_core_str;
      m_currentCoreVersion    = QLatin1String("");
      update                  = true;
   }
   else
   {
      if (      m_currentCore != libraryName
            && !libraryName.isEmpty())
      {
         m_currentCore        = libraryName;
         m_currentCoreVersion = companion_core_current_core_version(core);
         update = true;
      }
   }

   if (update)
   {
      QAction *unloadCoreAction = findChild<QAction*>("unloadCoreAction");
      QString text              = QString(PACKAGE_VERSION)
         + QString(" - ")
         + m_currentCore
         + QString(" ")
         + m_currentCoreVersion;
      m_statusLabel->setText(text);
      m_loadCoreWindow->setStatusLabel(text);
      setCoreActions();

      if (unloadCoreAction)
      {
         if (libraryName.isEmpty())
            unloadCoreAction->setEnabled(false);
         else
            unloadCoreAction->setEnabled(true);
      }
   }
}

void MainWindow::onCoreLoadWindowClosed()
{
   QVariant lastLaunchWithVariant = m_loadCoreWindow->property("last_launch_with_index");
   int lastLaunchWithIndex        = lastLaunchWithVariant.toInt();

   m_pendingRun                   = false;

   if (lastLaunchWithVariant.isValid() && lastLaunchWithIndex >= 0)
   {
      m_launchWithComboBox->setCurrentIndex(lastLaunchWithIndex);
      m_loadCoreWindow->setProperty("last_launch_with_index", -1);
   }
}

void MainWindow::onCoreLoaded()
{
   QAction *unloadAction = findChild<QAction*>("unloadCoreAction");

   activateWindow();
   raise();
   setCurrentCoreLabel();
   setCoreActions();

   if (unloadAction)
      unloadAction->setEnabled(true);

   m_loadCoreWindow->hide();

   if (m_pendingRun)
   {
      onRunClicked();
      m_pendingRun = false;
   }
}

void MainWindow::onUnloadCoreMenuAction()
{
   QAction *action            = qobject_cast<QAction*>(sender());

   if (!companion_core_unload_core(qt_companion_core))
      return;

   setCurrentCoreLabel();
   setCoreActions();

   if (!action)
      return;

   action->setEnabled(false);
   activateWindow();
   raise();
}

void MainWindow::onLoadCoreClicked(const QString &contentPath)
{
   /* Shown first so its frame is real, then sized and placed by
    * initCoreList() from the list it holds. */
   m_loadCoreWindow->show();
   m_loadCoreWindow->initCoreList(contentPath);
}

void MainWindow::initContentTableWidget()
{
   QString path;
   QListWidgetItem *item = m_listWidget->currentItem();

   if (!item)
      return;

   if (m_currentGridWidget)
   {
      m_currentGridWidget->setObjectName("thumbnailWidget");
      m_currentGridWidget->style()->unpolish(m_currentGridWidget);
      m_currentGridWidget->style()->polish(m_currentGridWidget);
   }

   m_currentGridWidget = NULL;

   path = item->data(Qt::UserRole).toString();

   if (path == ALL_PLAYLISTS_TOKEN)
   {
      size_t i;
      QStringList playlists;
      settings_t *settings = config_get_ptr();
      QDir playlistDir(settings->paths.directory_playlist);
      size_t list_size = (size_t)m_playlistFiles.count();

      for (i = 0; i < list_size; i++)
      {
         const QString &playlist = m_playlistFiles.at(i);
         playlists.append(playlistDir.absoluteFilePath(playlist));
      }

      m_playlistModel->addPlaylistItems(playlists, true);
   }
   else
      m_playlistModel->addPlaylistItems(QStringList() << path);

   /* The model fills asynchronously (the companion core parses under a
    * time budget from the runloop); sorting, counts and the initial
    * selection happen in onPlaylistModelLoaded(). */
}

void MainWindow::onPlaylistModelLoaded()
{
   QListWidgetItem *item = m_listWidget->currentItem();

   if (item && item != m_historyPlaylistsItem)
      m_tableView->sortByColumn(0, Qt::AscendingOrder);
   else
      m_proxyModel->sort(-1);

   applySearch();
   updateItemsCount();

   m_gridView->scrollToTop();
   m_gridView->setCurrentIndex(m_proxyModel->index(0, 0));

   /* The launch-with actions depend on the current entry, which did
    * not exist when the playlist was selected. */
   setCoreActions();
}

void MainWindow::updateItemsCount()
{
   m_itemsCountLabel->setText(
         m_itemsCountLiteral.arg(m_proxyModel->rowCount()));
}

void MainWindow::onPlaylistSearchResultsReady()
{
   if (m_currentBrowser == BROWSER_TYPE_PLAYLISTS)
      updateItemsCount();
}

void MainWindow::keyPressEvent(QKeyEvent *event)
{
   QMainWindow::keyPressEvent(event);
}


const char *MainWindow::getCurrentViewTypeString()
{
   if (m_viewType == VIEW_TYPE_ICONS)
      return "icons";
   return "list";
}

const char *MainWindow::getCurrentThumbnailTypeString()
{
   switch (m_thumbnailType)
   {
      case THUMBNAIL_TYPE_SCREENSHOT:
         return "screenshot";
      case THUMBNAIL_TYPE_TITLE_SCREEN:
         return "title";
      case THUMBNAIL_TYPE_LOGO:
         return "logo";
      case THUMBNAIL_TYPE_BOXART:
      default:
         break;
   }
   return "boxart";
}

ThumbnailType MainWindow::getThumbnailTypeFromString(QString thumbnailType)
{
   if (thumbnailType == QLatin1String("boxart"))
      return THUMBNAIL_TYPE_BOXART;
   else if (thumbnailType == QLatin1String("screenshot"))
      return THUMBNAIL_TYPE_SCREENSHOT;
   else if (thumbnailType == QLatin1String("title"))
      return THUMBNAIL_TYPE_TITLE_SCREEN;
   else if (thumbnailType == QLatin1String("logo"))
      return THUMBNAIL_TYPE_LOGO;

   return THUMBNAIL_TYPE_BOXART;
}

/* For tools/companion_qt_persist_test.sh: each dock's side, whether it
 * floats, and its size limits, which a restore must leave as it found
 * them. */
static void qt_dock_report(QMainWindow *win)
{
   int i;
   FILE *f;
   const char *path = getenv("RETROARCH_QT_DOCK_REPORT");

   if (!path || !*path || !(f = fopen(path, "w")))
      return;
   for (i = 0; i < QT_DOCK_COUNT; i++)
   {
      QDockWidget *d = win->findChild<QDockWidget*>(qt_dock_object_names[i]);
      if (d)
         fprintf(f, "%s area=%d float=%d w=%d..%d h=%d..%d\n",
               qt_dock_object_names[i], (int)win->dockWidgetArea(d),
               d->isFloating() ? 1 : 0,
               d->minimumWidth(), d->maximumWidth(),
               d->minimumHeight(), d->maximumHeight());
   }
   fclose(f);
}

void MainWindow::persistSettings()
{
   /* Persistent state goes into retroarch.cfg (settings_t), shared with
    * the native companions and written by RetroArch on exit. Geometry is
    * plain x/y/w/h; the former QByteArray blobs (dock positions, table
    * headers, options-dialog geometry) are not carried over. */
   settings_t *settings = config_get_ptr();

   /* A window that is minimised, or was never shown, has no geometry
    * worth keeping; the last real one is already in settings_t. A window
    * hidden with F5 still reports the geometry it had, so that is kept. */
   if (     settings->bools.desktop_menu_save_geometry
         && m_hasBeenShown
         && !isMinimized()
         && width() > 0 && height() > 0)
   {
      QRect g = geometry();
      settings->uints.desktop_menu_window_pos    = VIDEO_POS_PACK(
            (g.x() < 0 ? 0 : g.x()), (g.y() < 0 ? 0 : g.y()));
      settings->uints.desktop_menu_window_dims   = VIDEO_SCALE_PACK(
            g.width(), g.height());
   }
   if (settings->bools.desktop_menu_save_last_tab)
      settings->uints.desktop_menu_last_tab =
         (unsigned)m_browserAndPlaylistTabWidget->currentIndex();

   /* Dock rows only while the window is on screen: with the window
    * hidden every dock reports hidden, which would come back as an empty
    * window next launch. The last on-screen snapshot stays. */
   if (     settings->bools.desktop_menu_save_dock_positions
         && isVisible() && !isMinimized())
      saveDockLayout();
   qt_dock_report(this);

   settings->uints.desktop_menu_view_type      =
      (getCurrentViewType() == VIEW_TYPE_ICONS) ? 1 : 0;
   settings->uints.desktop_menu_icon_view_zoom = (unsigned)m_lastZoomSliderValue;
   switch (getCurrentThumbnailType())
   {
      case THUMBNAIL_TYPE_SCREENSHOT:   settings->uints.desktop_menu_thumbnail_type = 1; break;
      case THUMBNAIL_TYPE_TITLE_SCREEN: settings->uints.desktop_menu_thumbnail_type = 2; break;
      case THUMBNAIL_TYPE_LOGO:         settings->uints.desktop_menu_thumbnail_type = 3; break;
      default:                          settings->uints.desktop_menu_thumbnail_type = 0; break;
   }
}

/* One row per dock (companion_dock_to_rows). */
void MainWindow::saveDockLayout()
{
   companion_dock_layout_t l;
   QDockWidget *docks[QT_DOCK_COUNT];
   int i;

   for (i = 0; i < QT_DOCK_COUNT; i++)
      docks[i] = findChild<QDockWidget*>(qt_dock_object_names[i]);
   qt_dock_read_layout(this, docks, &l);
   companion_dock_to_rows(config_get_ptr(), &l);
}

/* The usable area of the screen a point falls on, for placing windows
 * and docks. QGuiApplication::screenAt is Qt 5.10 and later; older Qt
 * asks QDesktopWidget, which is deprecated from 5.10 and gone in Qt 6.
 * This is the one place the companion asks which screen a point is on,
 * so it is the one place that knows which Qt it is built against. */
static QRect ui_qt_available_geometry_at(const QPoint &p)
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
   QScreen *screen = QGuiApplication::screenAt(p);
   if (!screen)
      screen = QGuiApplication::primaryScreen();
   return screen ? screen->availableGeometry() : QRect();
#else
   QDesktopWidget *desktop = QApplication::desktop();
   if (!desktop)
      return QRect();
   return desktop->availableGeometry(p);
#endif
}

/* Applies the layout companion_dock_from_rows() makes of the rows, once
 * at startup after every dock has been built. */
void MainWindow::restoreDockLayout()
{
   settings_t *settings = config_get_ptr();
   companion_dock_layout_t l;
   companion_dock_state_t st;
   QDockWidget *docks[QT_DOCK_COUNT];
   bool row[QT_DOCK_COUNT];
   QList<QDockWidget*> hdocks, vdocks;
   QList<int>          hsizes, vsizes;
   int i, side, j, m;

   if (!companion_dock_from_rows(settings, &l))
      return;
   /* A dock without a row is already where the layout keeps it, ahead
    * of the placed ones on its side: rebuilding it would only hide and
    * re-show it. */
   for (i = 0; i < QT_DOCK_COUNT; i++)
   {
      size_t len;
      docks[i] = findChild<QDockWidget*>(qt_dock_object_names[i]);
      row[i]   = docks[i]
         && companion_dock_row_parse(qt_dock_row(settings, i, &len), &st);
   }

   /* Qt 6 can keep a dock's old tab grouping alive across a re-add, and
    * tabifying it again duplicates its tab titles: detach the docked
    * ones first. */
   for (i = 0; i < QT_DOCK_COUNT; i++)
      if (     row[i] && l.area[i] != COMPANION_DOCK_FLOAT
            && dockWidgetArea(docks[i]) != Qt::NoDockWidgetArea)
         removeDockWidget(docks[i]);

   /* addDockWidget() appends to the end of a side, so adding each side's
    * slots in order stacks them as the layout has them. */
   for (side = 0; side < COMPANION_DOCK_SIDES; side++)
   {
      Qt::DockWidgetArea area = qt_dock_area_from_core(
            (enum companion_dock_area)side);
      for (j = 0; j < l.nslots[side]; j++)
      {
         const companion_dock_slot_t *slot = &l.slot[side][j];
         for (m = 0; m < slot->n; m++)
         {
            if (!row[slot->members[m]])
               continue;
            addDockWidget(area, docks[slot->members[m]]);
            docks[slot->members[m]]->setFloating(false);
         }
      }
   }
   for (side = 0; side < COMPANION_DOCK_SIDES; side++)
      for (j = 0; j < l.nslots[side]; j++)
      {
         const companion_dock_slot_t *slot = &l.slot[side][j];
         QDockWidget *head = docks[slot->members[0]];
         for (m = 1; m < slot->n; m++)
            if (head && row[slot->members[m]])
               tabifyDockWidget(head, docks[slot->members[m]]);
      }

   for (i = 0; i < QT_DOCK_COUNT; i++)
   {
      if (!row[i] || l.area[i] != COMPANION_DOCK_FLOAT)
         continue;
      docks[i]->setFloating(true);
      /* Clamped so a position saved on a monitor that is gone stays
       * reachable. */
      if (     VIDEO_SCALE_W(l.floats[i].dims) > 0
            && VIDEO_SCALE_H(l.floats[i].dims) > 0)
      {
         QRect r(VIDEO_POS_X(l.floats[i].pos), VIDEO_POS_Y(l.floats[i].pos),
               (int)VIDEO_SCALE_W(l.floats[i].dims),
               (int)VIDEO_SCALE_H(l.floats[i].dims));
         QRect avail = ui_qt_available_geometry_at(r.topLeft());
         if (avail.isValid())
         {
            if (r.right()  > avail.right())  r.moveRight(avail.right());
            if (r.bottom() > avail.bottom()) r.moveBottom(avail.bottom());
            if (r.left()   < avail.left())   r.moveLeft(avail.left());
            if (r.top()    < avail.top())    r.moveTop(avail.top());
         }
         docks[i]->setGeometry(r);
      }
   }

   for (i = 0; i < QT_DOCK_COUNT; i++)
      if (row[i])
         docks[i]->setVisible(l.shown[i]);

   /* Each slot's size goes to the tab it shows. */
   for (side = 0; side < COMPANION_DOCK_SIDES; side++)
   {
      bool vertical = (   side == COMPANION_DOCK_LEFT
                       || side == COMPANION_DOCK_RIGHT);
      for (j = 0; j < l.nslots[side]; j++)
      {
         const companion_dock_slot_t *slot = &l.slot[side][j];
         QDockWidget *shown                = NULL;
         int w, h;
         if (slot->raised >= 0 && slot->raised < slot->n
               && l.shown[slot->members[slot->raised]])
            shown = docks[slot->members[slot->raised]];
         for (m = 0; !shown && m < slot->n; m++)
            if (l.shown[slot->members[m]])
               shown = docks[slot->members[m]];
         if (!shown)
            continue;
         w = vertical ? l.side_size[side] : slot->size;
         h = vertical ? slot->size        : l.side_size[side];
         if (w > 0)
         {
            hdocks << shown;
            hsizes << w;
         }
         if (h > 0)
         {
            vdocks << shown;
            vsizes << h;
         }
      }
   }
   if (!hdocks.isEmpty())
      sizeDocks(hdocks, hsizes, Qt::Horizontal);
   if (!vdocks.isEmpty())
      sizeDocks(vdocks, vsizes, Qt::Vertical);

   /* The saved tab of each group, last, so no later show undoes it. */
   for (side = 0; side < COMPANION_DOCK_SIDES; side++)
      for (j = 0; j < l.nslots[side]; j++)
      {
         const companion_dock_slot_t *slot = &l.slot[side][j];
         if (     slot->n > 1 && slot->raised >= 0 && slot->raised < slot->n
               && l.shown[slot->members[slot->raised]]
               && docks[slot->members[slot->raised]])
            docks[slot->members[slot->raised]]->raise();
      }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
   companion_core_cycle_reset(ui_companion_qt_core());
   persistSettings();
   QMainWindow::closeEvent(event);
}

/* Live persistence. RetroArch writes retroarch.cfg from
 * retroarch_main_quit(), which runs inside the run loop *before* the
 * companion driver is deinitialised; a persist that only happens in
 * closeEvent / deinit therefore lands after the file is written and the
 * saved values are whatever was loaded at startup ("everything is
 * reset on next launch" unless the user closed the window first). So
 * the window keeps settings_t current as it goes: every move, resize,
 * show or hide of the window or of a dock arms a short debounce that
 * re-snapshots. Nothing is snapshotted while the window is not shown
 * (that would overwrite the saved rows with the not-yet-laid-out
 * defaults before restore has been seen on screen) or while minimised. */
void MainWindow::schedulePersistSettings()
{
   if (!isVisible() || isMinimized())
      return;
   m_persistTimer->start();
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
   QMainWindow::resizeEvent(event);
   schedulePersistSettings();
}

void MainWindow::moveEvent(QMoveEvent *event)
{
   QMainWindow::moveEvent(event);
   schedulePersistSettings();
}

void MainWindow::showEvent(QShowEvent *event)
{
   QMainWindow::showEvent(event);
   m_hasBeenShown = true;
   applyPendingDockSizes();
   refreshShortcutButtons();
   schedulePersistSettings();
}

/* The window cycle's events, from the application-wide filter: only
 * the event types below reach this, so every other event the application
 * dispatches costs one switch, and the per-object filter below never sees
 * an event twice. */
bool MainWindow::windowCycleEvent(QObject *obj, QEvent *event)
{
   companion_core_t *core = ui_companion_qt_core();
   switch (event->type())
   {
      case QEvent::WindowActivate:
         if (obj->isWidgetType() && static_cast<QWidget*>(obj)->isWindow())
         {
            enum companion_cycle_window window = cycleWindowOf(obj);
            m_windowCycleActiveQuickWindow = (window > COMPANION_CYCLE_MAIN)
               ? static_cast<QWidget*>(obj) : NULL;
         }
         break;
      case QEvent::KeyPress:
      case QEvent::KeyRelease:
      {
         QKeyEvent *keyEvent = static_cast<QKeyEvent*>(event);
         if (     !config_get_ptr()->bools.desktop_menu_toggle_cycle
               || keyEvent->isAutoRepeat()
               || ControlsDialog::detectActive()
#ifdef HAVE_MENU
               || BindButton::captureActive()
#endif
               )
            break;
         if (     companion_core_cycle_key(core, qt_bind_key_to_retrok(keyEvent),
                     event->type() == QEvent::KeyPress)
               && cycleWindowOf(QApplication::activeWindow()) != COMPANION_CYCLE_INACTIVE)
         {
            toggleWindowCycle(false);
            keyEvent->accept();
            return true;
         }
         break;
      }
      case QEvent::ApplicationDeactivate:
         m_windowCycleActiveQuickWindow = NULL;
         companion_core_cycle_deactivate(core);
         break;
      case QEvent::Hide:
      {
         /* Escape hides a QDialog without a Close event; an ignored
          * Close should not reset the cycle before the dialog hides. */
         enum companion_cycle_window window = cycleWindowOf(obj);
         unsigned todo;
         bool wasActive;
         if (window <= COMPANION_CYCLE_MAIN)
            break;
         wasActive = (obj == m_windowCycleActiveQuickWindow);
         todo      = companion_core_cycle_window_hidden(core, window, wasActive);
         if (wasActive)
            m_windowCycleActiveQuickWindow = NULL;
         if (todo & COMPANION_CYCLE_RETURN_FOCUS)
         {
            m_windowCycleClosedWindow = static_cast<QWidget*>(obj);
            /* Let the window manager process the hide first */
            m_cycleFocusTimer->start(0);
         }
         if (todo & COMPANION_CYCLE_LOWER_MAIN)
            lower();
         break;
      }
      default:
         break;
   }
   return false;
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
   QToolButton *shortcutButton = qobject_cast<QToolButton*>(obj);
   if (shortcutButton && m_shortcutButtons.contains(shortcutButton))
   {
      switch (event->type())
      {
         case QEvent::MouseButtonPress:
         {
            QMouseEvent *mouseEvent = static_cast<QMouseEvent*>(event);
            if (mouseEvent->button() == Qt::LeftButton)
               m_shortcutDragStart = mouseEvent->pos();
            break;
         }
         case QEvent::MouseMove:
         {
            QMouseEvent *mouseEvent = static_cast<QMouseEvent*>(event);
            if ((mouseEvent->buttons() & Qt::LeftButton)
                  && (mouseEvent->pos() - m_shortcutDragStart).manhattanLength()
                     >= QApplication::startDragDistance())
            {
               QDrag *drag = new QDrag(shortcutButton);
               QMimeData *mime = new QMimeData();
               mime->setData(QStringLiteral(QT_SHORTCUT_MIME),
                     qt_shortcut_key(shortcutButton).toUtf8());
               drag->setMimeData(mime);
               drag->exec(Qt::MoveAction);
               /* QDrag's nested event loop can leave the source button in
                * its pressed/hover state on some platform styles. */
               shortcutButton->setDown(false);
               shortcutButton->update();
               for (int buttonIndex = 0;
                     buttonIndex < m_shortcutButtons.count(); buttonIndex++)
               {
                  QToolButton *button = m_shortcutButtons.at(buttonIndex);
                  QEvent leaveEvent(QEvent::Leave);
                  button->setDown(false);
                  QApplication::sendEvent(button, &leaveEvent);
                  button->update();
               }
               return true;
            }
            break;
         }
         case QEvent::DragEnter:
         case QEvent::DragMove:
         {
            QDropEvent *dragEvent = static_cast<QDropEvent*>(event);
            if (dragEvent->mimeData()->hasFormat(QStringLiteral(QT_SHORTCUT_MIME)))
            {
               dragEvent->acceptProposedAction();
               return true;
            }
            break;
         }
         case QEvent::Drop:
         {
            QDropEvent *dropEvent = static_cast<QDropEvent*>(event);
            QString sourceKey = QString::fromUtf8(dropEvent->mimeData()->data(
                     QStringLiteral(QT_SHORTCUT_MIME)));
            QToolButton *sourceButton = NULL;
            int sourceIndex = -1;
            int targetIndex = m_shortcutButtons.indexOf(shortcutButton);
            int dropX;
            int i;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            dropX = dropEvent->position().toPoint().x();
#else
            dropX = dropEvent->pos().x();
#endif
            for (i = 0; i < m_shortcutButtons.count(); i++)
               if (qt_shortcut_key(m_shortcutButtons.at(i)) == sourceKey)
               {
                  sourceButton = m_shortcutButtons.at(i);
                  sourceIndex = i;
                  break;
               }
            if (sourceButton && sourceButton != shortcutButton
                  && sourceIndex >= 0 && targetIndex >= 0)
            {
               m_shortcutButtons.removeAt(sourceIndex);
               if (sourceIndex < targetIndex)
                  targetIndex--;
               /* Dropping on the right half places the dragged button after
                * the target; the left half places it before the target. */
               if (dropX >= shortcutButton->width() / 2)
                  targetIndex++;
               targetIndex = qBound(0, targetIndex, m_shortcutButtons.count());
               m_shortcutButtons.insert(targetIndex, sourceButton);
               saveShortcutButtonOrder();
               refreshShortcutButtons();
               dropEvent->acceptProposedAction();
               return true;
            }
            break;
         }
         default:
            break;
      }
   }

   if (qobject_cast<QDockWidget*>(obj))
   {
      switch (event->type())
      {
         case QEvent::Resize:
            schedulePersistSettings();
            if (obj == m_shortcutsDock)
               QTimer::singleShot(0, this, SLOT(snapShortcutDockHeight()));
            break;
         case QEvent::Move:
         case QEvent::Show:
         case QEvent::Hide:
         case QEvent::ParentChange:
            schedulePersistSettings();
            break;
         default:
            break;
      }
   }
   return QMainWindow::eventFilter(obj, event);
}

void MainWindow::showDocs()
{
   QDesktopServices::openUrl(QUrl(DOCS_URL));
}

void MainWindow::onShowErrorMessage(QString msg)
{
   showMessageBox(msg, MainWindow::MSGBOX_TYPE_ERROR,
         Qt::ApplicationModal, false);
}

void MainWindow::onShowInfoMessage(QString msg)
{
   showMessageBox(msg, MainWindow::MSGBOX_TYPE_INFO,
         Qt::ApplicationModal, false);
}

static void* ui_window_qt_init(void)
{
   ui_window.qtWindow = new MainWindow();

   return &ui_window;
}

static void ui_window_qt_destroy(void *data)
{
   /* TODO/FIXME - implement? */
}

static void ui_window_qt_set_focused(void *data)
{
   /* TODO/FIXME - implement */
}

static void ui_window_qt_set_visible(void *data,
        bool set_visible)
{
   /* TODO/FIXME - implement */
}

static void ui_window_qt_set_title(void *data, const char *buf)
{
   /* TODO/FIXME - implement? */
}

static void ui_window_qt_set_droppable(void *data, bool droppable)
{
   /* TODO/FIXME - implement */
}

static bool ui_window_qt_focused(void *data)
{
   /* TODO/FIXME - implement? */
   return true;
}

static ui_window_t ui_window_qt = {
   ui_window_qt_init,
   ui_window_qt_destroy,
   ui_window_qt_set_focused,
   ui_window_qt_set_visible,
   ui_window_qt_set_title,
   ui_window_qt_set_droppable,
   ui_window_qt_focused,
   "qt"
};

static enum ui_msg_window_response ui_msg_window_qt_response(
      ui_msg_window_state *state, QMessageBox::StandardButtons response)
{
	switch (response)
   {
      case QMessageBox::Ok:
         return UI_MSG_RESPONSE_OK;
      case QMessageBox::Cancel:
         return UI_MSG_RESPONSE_CANCEL;
      case QMessageBox::Yes:
         return UI_MSG_RESPONSE_YES;
      case QMessageBox::No:
         return UI_MSG_RESPONSE_NO;
      default:
         break;
   }

	switch (state->buttons)
	{
	   case UI_MSG_WINDOW_OK:
		   return UI_MSG_RESPONSE_OK;
	   case UI_MSG_WINDOW_OKCANCEL:
		   return UI_MSG_RESPONSE_CANCEL;
	   case UI_MSG_WINDOW_YESNO:
		   return UI_MSG_RESPONSE_NO;
	   case UI_MSG_WINDOW_YESNOCANCEL:
		   return UI_MSG_RESPONSE_CANCEL;
	   default:
		   break;
	}

	return UI_MSG_RESPONSE_NA;
}

static QFlags<QMessageBox::StandardButton>
ui_msg_window_qt_buttons(ui_msg_window_state *state)
{
   switch (state->buttons)
   {
      case UI_MSG_WINDOW_OK:
         return QMessageBox::Ok;
      case UI_MSG_WINDOW_OKCANCEL:
         return QMessageBox::Cancel;
      case UI_MSG_WINDOW_YESNO:
         return (QMessageBox::Yes | QMessageBox::No);
      case UI_MSG_WINDOW_YESNOCANCEL:
         return (QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);
   }

   return QMessageBox::NoButton;
}

static enum ui_msg_window_response
ui_msg_window_qt_error(ui_msg_window_state *state)
{
   QFlags<QMessageBox::StandardButton> flags = ui_msg_window_qt_buttons(state);
   return ui_msg_window_qt_response(state, QMessageBox::critical(
            (QWidget*)state->window, state->title, state->text, flags));
}

static enum ui_msg_window_response ui_msg_window_qt_information(
      ui_msg_window_state *state)
{
   QFlags<QMessageBox::StandardButton> flags = ui_msg_window_qt_buttons(state);
   return ui_msg_window_qt_response(state, QMessageBox::information(
            (QWidget*)state->window, state->title, state->text, flags));
}

static enum ui_msg_window_response ui_msg_window_qt_question(
      ui_msg_window_state *state)
{
   QFlags<QMessageBox::StandardButton> flags = ui_msg_window_qt_buttons(state);
   return ui_msg_window_qt_response(state, QMessageBox::question(
            (QWidget*)state->window, state->title, state->text, flags));
}

static enum ui_msg_window_response ui_msg_window_qt_warning(
      ui_msg_window_state *state)
{
   QFlags<QMessageBox::StandardButton> flags = ui_msg_window_qt_buttons(state);
   return ui_msg_window_qt_response(state, QMessageBox::warning(
            (QWidget*)state->window, state->title, state->text, flags));
}

static ui_msg_window_t ui_msg_window_qt = {
   ui_msg_window_qt_error,
   ui_msg_window_qt_information,
   ui_msg_window_qt_question,
   ui_msg_window_qt_warning,
   "qt"
};

static bool ui_browser_window_qt_open(ui_browser_window_state_t *state)
{
   return true;
}

static bool ui_browser_window_qt_save(ui_browser_window_state_t *state)
{
   return false;
}

static ui_browser_window_t ui_browser_window_qt = {
   ui_browser_window_qt_open,
   ui_browser_window_qt_save,
   "qt"
};

/* Wheel policy: over a spin box, combo box or slider that sits in a
 * scroll area, the wheel scrolls the area instead of changing the
 * value. Everything else - an open combo popup, a scroll bar, a
 * control with no scroll area around it (the grid zoom slider, the
 * core combo) - takes the wheel as Qt delivers it. */
class RetroArchQtApplication : public QApplication
{
public:
   RetroArchQtApplication(int &argc, char **argv)
      : QApplication(argc, argv)
      ,m_forwardingWheel(false)
   {
   }

   bool notify(QObject *receiver, QEvent *event) override
   {
      if (event->type() == QEvent::Wheel && !m_forwardingWheel)
      {
         QWidget *viewport = qt_wheel_redirect_target(
               qobject_cast<QWidget*>(receiver));
         if (viewport)
         {
            m_forwardingWheel = true;
            QCoreApplication::sendEvent(viewport, event);
            m_forwardingWheel = false;
            return true;
         }
      }
      return QApplication::notify(receiver, event);
   }

private:
   bool m_forwardingWheel;

   /* The viewport of the scroll area a value control under @w sits in,
    * or NULL to leave the wheel to Qt. Neither walk crosses a window,
    * which is what keeps a combo's popup list (a window parented to
    * the combo) scrolling itself. */
   static QWidget *qt_wheel_redirect_target(QWidget *w)
   {
      QWidget *control = NULL;
      QWidget *p;

      for (p = w; p; p = p->parentWidget())
      {
         if (qobject_cast<QScrollBar*>(p))
            return NULL;
         if (     qobject_cast<QAbstractSpinBox*>(p)
               || qobject_cast<QComboBox*>(p)
               || qobject_cast<QAbstractSlider*>(p))
         {
            control = p;
            break;
         }
         if (p->isWindow())
            return NULL;
      }
      if (!control || control->isWindow())
         return NULL;
      for (p = control->parentWidget(); p; p = p->parentWidget())
      {
         QAbstractScrollArea *area = qobject_cast<QAbstractScrollArea*>(p);
         if (area && area->viewport())
            return area->viewport();
         if (p->isWindow())
            break;
      }
      return NULL;
   }
};

static void* ui_application_qt_initialize(void)
{
   /* These must last for the lifetime of the QApplication */
   static int app_argc     = 1;
   static char app_name[]  = "retroarch";
   static char *app_argv[] = { app_name, NULL };

   app_handler             = new AppHandler();

#if (QT_VERSION >= QT_VERSION_CHECK(5, 6, 0)) && (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
   /* HiDpi supported since Qt 5.6 */
   QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
#endif

   /* Create QApplication() before calling QApplication::setStyle()
    * to ensure that plugin path is determined correctly */
   ui_application.app = new RetroArchQtApplication(app_argc, app_argv);
   QApplication::setStyle("fusion");
   ui_application.app->setOrganizationName("libretro");
   ui_application.app->setApplicationName("RetroArch");
   ui_application.app->setApplicationVersion(PACKAGE_VERSION);

#ifdef Q_OS_UNIX
   setlocale(LC_NUMERIC, "C");
#ifdef HAVE_WAYLAND
#if (QT_VERSION >= QT_VERSION_CHECK(5, 7, 0))
   /* This needs to match the name of the .desktop file in order for
    * Windows to be correctly associated on Wayland */
   ui_application.app->setDesktopFileName(WAYLAND_APP_ID);
#endif
#endif
#endif
   {
      QPixmap iconPixmap;
      /* Can't declare the pixmap at the top, because:
       * "QPixmap: Must construct a QGuiApplication before a QPixmap" */
      QImage iconImage(16, 16, QImage::Format_ARGB32);
      int y;

      /* Copy per scanline rather than one flat memcpy: QImage may pad
       * each row to a larger bytesPerLine() than width * 4, so a single
       * 16*16*4 copy into bits() is only correct as long as there is no
       * padding. Per-row copies via scanLine() are safe regardless. */
      for (y = 0; y < 16; y++)
         memcpy(iconImage.scanLine(y),
               retroarch_qt_icon_data + (y * 16),
               16 * sizeof(unsigned));

      iconPixmap = QPixmap::fromImage(iconImage);

      ui_application.app->setWindowIcon(QIcon(iconPixmap));
   }

   return &ui_application;
}

static bool ui_application_qt_next_message(void)
{
#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
   QAbstractEventDispatcher *dispatcher = QApplication::eventDispatcher();
   if (dispatcher && dispatcher->hasPendingEvents())
#endif
   QApplication::processEvents();
   /* Qt drains a batch rather than one native message. */
   return false;
}

static void ui_application_qt_process_events(void)
{
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   if (win32_message_pump(ui_application_qt_next_message))
      return;
#endif
   ui_application_qt_next_message();
}

static void ui_application_qt_quit(void)
{
   if (app_handler)
      app_handler->exit();
}

#ifdef HAVE_MAIN
#if defined(__cplusplus) && !defined(CXX_BUILD)
extern "C"
#endif
int main(int argc, char *argv[])
{
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   return frontend_win32_main(argc, argv, rarch_main);
#else
   return rarch_main(argc, argv, NULL);
#endif
}
#endif

static ui_application_t ui_application_qt = {
   ui_application_qt_initialize,
   ui_application_qt_process_events,
   ui_application_qt_quit,
   false,
   "qt"
};


AppHandler::AppHandler(QObject *parent) :
   QObject(parent) { }
AppHandler::~AppHandler() { }

void AppHandler::exit()
{
   ui_application_qt.exiting = true;

   if (qApp)
      qApp->closeAllWindows();
}

typedef struct ui_companion_qt
{
   ui_application_qt_t *app;
   ui_window_qt_t *window;
   /* Shared, toolkit-agnostic companion core. Model operations and
    * RetroArch notifications are progressively being routed through it
    * (see ui/companion/); Qt keeps only presentation. */
   companion_core_t *core;
} ui_companion_qt_t;

/* companion_core -> Qt presentation callbacks */
static void ui_companion_qt_core_on_status_message(void *ud,
      const char *msg, unsigned prio, unsigned duration, bool flush)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)ud;
   ui_window_qt_t *win_handle = NULL;
   if (handle && (win_handle = (ui_window_qt_t*)handle->window))
      win_handle->qtWindow->showStatusMessage(msg, prio, duration, flush);
}

static void ui_companion_qt_core_on_playlist_changed(void *ud)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)ud;
   ui_window_qt_t *win_handle = NULL;
   if (handle && (win_handle = (ui_window_qt_t*)handle->window)
         && win_handle->qtWindow && win_handle->qtWindow->playlistModel())
      win_handle->qtWindow->playlistModel()->onCorePlaylistChanged();
}

static void ui_companion_qt_core_on_log_message(void *ud, const char *msg)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)ud;
   ui_window_qt_t *win_handle = NULL;
   if (handle && (win_handle = (ui_window_qt_t*)handle->window))
      win_handle->qtWindow->appendLogMessage(msg);
}

static void ui_companion_qt_core_on_thumbnail_downloaded(void *ud,
      const char *db_name, const char *label, const char *subdir,
      const char *path, bool success)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)ud;
   ui_window_qt_t *win_handle = NULL;
   (void)subdir;
   if (handle && (win_handle = (ui_window_qt_t*)handle->window)
         && win_handle->qtWindow)
      win_handle->qtWindow->onCoreThumbnailDownloaded(
            QString::fromUtf8(db_name ? db_name : ""),
            QString::fromUtf8(label ? label : ""),
            QString::fromUtf8(path ? path : ""), success);
}

static void ui_companion_qt_core_on_browse_changed(void *ud)
{
   (void)ud;
   if (ui_window.qtWindow)
      ui_window.qtWindow->onBrowseChanged();
}

static void ui_companion_qt_core_on_delete_finished(void *ud,
      const char *path, bool ok)
{
   (void)ud;
   if (ui_window.qtWindow)
      QMetaObject::invokeMethod(ui_window.qtWindow, "onBrowseDeleteFinished",
            Qt::QueuedConnection, Q_ARG(QString, QString::fromUtf8(path)),
            Q_ARG(bool, ok));
}

static void ui_companion_qt_core_on_cheats_changed(void *ud, unsigned what)
{
   (void)ud;
   if (ui_window.qtWindow)
      ui_window.qtWindow->cheatsChanged(what);
}

static const companion_callbacks_t ui_companion_qt_core_callbacks = {
   NULL, /* on_playlists_changed */
   ui_companion_qt_core_on_playlist_changed,
   ui_companion_qt_core_on_status_message,
   ui_companion_qt_core_on_log_message,
   NULL, /* on_notify_refresh */
   ui_companion_qt_core_on_scan_finished,
   ui_companion_qt_core_on_thumbnail_downloaded,
   ui_companion_qt_core_on_browse_changed,
   NULL, /* on_thumbnails_changed */
   ui_companion_qt_core_on_delete_finished,
   ui_companion_qt_core_on_cheats_changed
};

ThumbnailWidget::ThumbnailWidget(QWidget *parent) { }

ThumbnailWidget::ThumbnailWidget(ThumbnailType type, QWidget *parent) :
   QStackedWidget(parent)
   ,m_thumbnailType(type)
   ,m_thumbnailLabel(new ThumbnailLabel(this))
   ,m_dropIndicator(new QLabel(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_DROP_IMAGE_HERE), this))
{
   m_dropIndicator->setObjectName("dropIndicator");
   m_dropIndicator->setAlignment(Qt::AlignCenter);
   addWidget(m_dropIndicator);
   addWidget(m_thumbnailLabel);
}

void ThumbnailWidget::setPixmap(const QPixmap &pixmap, bool acceptDrops)
{
   m_thumbnailLabel->setPixmap(pixmap);

   if (acceptDrops && pixmap.isNull())
      setCurrentWidget(m_dropIndicator);
   else
      setCurrentWidget(m_thumbnailLabel);

   m_thumbnailLabel->update();

   QWidget::setAcceptDrops(acceptDrops);
}

void ThumbnailWidget::dragEnterEvent(QDragEnterEvent *event)
{
   const QMimeData *data = event->mimeData();

   if (data->hasUrls())
      event->acceptProposedAction();
}

/* Workaround for QTBUG-72844. Without it, you can't
 * drop on this if you first drag over another
 * widget that doesn't accept drops. */
void ThumbnailWidget::dragMoveEvent(QDragMoveEvent *event)
{
   event->acceptProposedAction();
}

void ThumbnailWidget::dropEvent(QDropEvent *event)
{
   const QMimeData *data = event->mimeData();

   if (data->hasUrls())
   {
      const QString imageString = data->urls().at(0).toLocalFile();
      const QImage image(imageString);

      if (!image.isNull())
         emit(filesDropped(image, m_thumbnailType));
      else
      {
         /* Keep the QByteArray alive for the duration of the log call:
          * calling constData() on a temporary QByteArray leaves a
          * dangling pointer once the full expression ends. */
         QByteArray stringArray = QDir::toNativeSeparators(
               imageString).toUtf8();
         RARCH_ERR("[Qt] Could not read image: \"%s\".\n",
               stringArray.constData());
      }
   }
}

ThumbnailLabel::ThumbnailLabel(QWidget *parent) :
   QWidget(parent)
   ,m_pixmap(NULL)
   ,m_pixmapWidth(0)
   ,m_pixmapHeight(0)
{
}

ThumbnailLabel::~ThumbnailLabel()
{
   if (m_pixmap)
      delete m_pixmap;
}

void ThumbnailLabel::setPixmap(const QPixmap &pixmap)
{
   m_pixmapWidth = pixmap.width();
   m_pixmapHeight = pixmap.height();

   if (m_pixmap)
      delete m_pixmap;

   m_pixmap = new QPixmap(pixmap);
}

QSize ThumbnailLabel::sizeHint() const
{
   return QSize(256, 256);
}

void ThumbnailLabel::paintEvent(QPaintEvent *event)
{
   QStyleOption o;
   QPainter p;
   int w = width();
   int h = height();

   event->accept();

   o.initFrom(this);
   p.begin(this);
   style()->drawPrimitive(
     QStyle::PE_Widget, &o, &p, this);
   p.end();

   if (    !m_pixmap
         || m_pixmap->isNull())
   {
      if (m_pixmap)
         delete m_pixmap;
      m_pixmap = new QPixmap(sizeHint());
      m_pixmap->fill(QColor(0, 0, 0, 0));
   }

   if (w > 0 && h > 0 && m_pixmap && !m_pixmap->isNull())
   {
      QPixmap pixmap;
      QPainter pScale;
      int pw               = 0;
      int ph               = 0;
      int newHeight        = (m_pixmap->height()
                           / static_cast<float>(m_pixmap->width())) * width();
      QPixmap pixmapScaled = *m_pixmap;

      if (newHeight > h)
         pixmapScaled = pixmapScaled.scaledToHeight(h, Qt::SmoothTransformation);
      else
         pixmapScaled = pixmapScaled.scaledToWidth(w,  Qt::SmoothTransformation);

      pw = pixmapScaled.width();
      ph = pixmapScaled.height();

      pixmap = QPixmap(w, h);
      pixmap.fill(QColor(0, 0, 0, 0));

      pScale.begin(&pixmap);
      pScale.drawPixmap(QRect((w - pw) / 2, (h - ph) / 2, pw, ph),
            pixmapScaled, pixmapScaled.rect());
      pScale.end();

      if (!pixmap.isNull())
      {
         p.begin(this);
         p.drawPixmap(rect(), pixmap, pixmap.rect());
         p.end();
      }
   }
   else
      QWidget::paintEvent(event);
}

static void ui_companion_qt_deinit(void *data)
{
   ui_companion_qt_t *handle = (ui_companion_qt_t*)data;

   if (!handle)
      return;

   /* Runs before main_exit() writes retroarch.cfg, so what the window
    * looked like when RetroArch quit - or when it was last hidden with
    * F5 - is what gets saved. closeEvent alone only covered the X button. */
   handle->window->qtWindow->persistSettings();

   /* why won't deleteLater() here call the destructor? */
   delete handle->window->qtWindow;

   if (qt_companion_core == handle->core)
      qt_companion_core = NULL;
   companion_core_free(handle->core);
   free(handle);
}

/* ---------------------------------------------------------------- */
/* Helpers split out of ui_companion_qt_init() for readability.      */
/* No functional changes from the original monolithic flow.          */
/* ---------------------------------------------------------------- */

static void qt_companion_build_menubar(MainWindow *mainwindow)
{
   QMenuBar *menu     = mainwindow->menuBar();
   QMenu *fileMenu    = menu->addMenu(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_FILE));
   QMenu *editMenu;
   QMenu *viewMenu;
   QMenu *viewClosedDocksMenu;
   QMenu *helpMenu;
   QAction *loadCoreAction;
   QAction *unloadCoreAction;
   QAction *exitAction;
   QAction *editSearchAction;

   loadCoreAction = fileMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_FILE_LOAD_CORE), mainwindow,
         SLOT(onLoadCoreClicked()));
   loadCoreAction->setShortcut(QKeySequence("Ctrl+L"));

   unloadCoreAction = fileMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_FILE_UNLOAD_CORE), mainwindow,
         SLOT(onUnloadCoreMenuAction()));
   unloadCoreAction->setObjectName("unloadCoreAction");
   unloadCoreAction->setEnabled(false);
   unloadCoreAction->setShortcut(QKeySequence("Ctrl+U"));

   /* Same entries the native companions carry. */
   fileMenu->addSeparator();
   fileMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_SCAN_DIRECTORY), mainwindow,
         SLOT(onScanDirectoryClicked()));
   fileMenu->addSeparator();

   exitAction = fileMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_FILE_EXIT), mainwindow,
         SLOT(close()));
   exitAction->setShortcut(QKeySequence::Quit);

   fileMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QUIT_RETROARCH), mainwindow,
         SLOT(onQuitRetroArchClicked()));

   editMenu = menu->addMenu(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_EDIT));
   editSearchAction = editMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_EDIT_SEARCH),
         mainwindow->searchLineEdit(), SLOT(setFocus()));
   editSearchAction->setShortcut(QKeySequence::Find);

   viewMenu = menu->addMenu(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW));
   QObject::connect(viewMenu, SIGNAL(aboutToShow()), mainwindow,
         SLOT(onViewMenuAboutToShow()));
   viewClosedDocksMenu = viewMenu->addMenu(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CLOSED_DOCKS));
   viewClosedDocksMenu->setObjectName("viewClosedDocksMenu");

   QObject::connect(viewClosedDocksMenu, SIGNAL(aboutToShow()), mainwindow,
         SLOT(onViewClosedDocksAboutToShow()));

   viewMenu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_OPTIONS),
         mainwindow, SLOT(onCoreOptionsClicked()));
   {
      QAction *controlsAction = viewMenu->addAction(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_CORE_INPUT_REMAPPING_OPTIONS),
            mainwindow, SLOT(onControlsClicked()));
      controlsAction->setObjectName("controlsViewAction");
      controlsAction->setEnabled(false);
   }
   if (companion_cheats_available())
      viewMenu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_CHEAT_OPTIONS),
            mainwindow, SLOT(onCheatsClicked()));
#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   viewMenu->addAction(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS),
         mainwindow, SLOT(onShaderParamsClicked()));
#endif
#endif

   viewMenu->addSeparator();
   viewMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_ICONS), mainwindow,
            SLOT(onIconViewClicked()));
   viewMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_LIST), mainwindow,
            SLOT(onListViewClicked()));
   viewMenu->addSeparator();
   viewMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CONTROLLER_SHORTCUTS),
            mainwindow->shortcutsDialog(), SLOT(showDialog()));
#ifndef HAVE_MENU
   /* without the menu there is no Settings tab: the options keep a dialog */
   viewMenu->addSeparator();
   viewMenu->addAction(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS),
            mainwindow->viewOptionsDialog(), SLOT(showDialog()));
#endif
   helpMenu = menu->addMenu(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_HELP));
   helpMenu->addAction(QString(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_MENU_HELP_DOCUMENTATION)),
               mainwindow, SLOT(showDocs()));
}

/* Build the playlist + file-browser tab dock. Returns the dock so the
 * caller can splitDockWidget() the core-selection dock against it. */
static QDockWidget *qt_companion_build_browser_dock(MainWindow *mainwindow)
{
   QFrame *playlistWidget               = new QFrame();
   QFrame *browserWidget                = new QFrame();
   QFrame *updaterWidget                = new QFrame();
   updaterWidget->setObjectName("updaterWidget");
   QPushButton *browserDownloadsButton  = new QPushButton(msg_hash_to_str(
         MENU_ENUM_LABEL_VALUE_CORE_ASSETS_DIRECTORY));
   QPushButton *browserUpButton         = new QPushButton(msg_hash_to_str(
         MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER_UP));
   QPushButton *browserStartButton      = new QPushButton(msg_hash_to_str(
         MENU_ENUM_LABEL_VALUE_FAVORITES));
   QHBoxLayout *browserButtonsHBoxLayout = new QHBoxLayout();
   QTabWidget *browserAndPlaylistTabWidget = mainwindow->browserAndPlaylistTabWidget();
   QDockWidget *browserAndPlaylistTabDock;

   playlistWidget->setLayout(new QVBoxLayout());
   playlistWidget->setObjectName("playlistWidget");
   playlistWidget->layout()->setContentsMargins(0, 0, 0, 0);
   playlistWidget->layout()->addWidget(mainwindow->playlistListWidget());

   browserWidget->setLayout(new QVBoxLayout());
   browserWidget->setObjectName("browserWidget");
   browserWidget->layout()->setContentsMargins(0, 0, 0, 0);

   QObject::connect(browserDownloadsButton, SIGNAL(clicked()), mainwindow,
         SLOT(onBrowserDownloadsClicked()));
   QObject::connect(browserUpButton, SIGNAL(clicked()), mainwindow,
         SLOT(onBrowserUpClicked()));
   QObject::connect(browserStartButton, SIGNAL(clicked()), mainwindow,
         SLOT(onBrowserStartClicked()));

   browserButtonsHBoxLayout->addWidget(browserUpButton);
   browserButtonsHBoxLayout->addWidget(browserStartButton);
   browserButtonsHBoxLayout->addWidget(browserDownloadsButton);

   qobject_cast<QVBoxLayout*>(browserWidget->layout())->addLayout(browserButtonsHBoxLayout);
   browserWidget->layout()->addWidget(mainwindow->dirTreeView());

   browserAndPlaylistTabWidget->setObjectName("browserAndPlaylistTabWidget");

   /* Several functions depend on the same tab title strings here,
    * so if you change these, make sure to change those too:
    *   setCoreActions()
    *   onTabWidgetIndexChanged()
    *   onCurrentListItemChanged() */
   browserAndPlaylistTabWidget->addTab(playlistWidget,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_PLAYLISTS));
   browserAndPlaylistTabWidget->addTab(browserWidget,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER));

#ifdef QT_ONLINE_UPDATER
   {
      QVBoxLayout *updaterLayout = new QVBoxLayout();
      updaterWidget->setLayout(new QVBoxLayout());
      updaterWidget->layout()->setContentsMargins(0, 0, 0, 0);
      updaterLayout->setContentsMargins(6, 6, 6, 6);
      updaterLayout->setSpacing(6);
      mainwindow->updaterHomeWidget()->setLayout(updaterLayout);
      mainwindow->updaterHomeWidget()->setObjectName("updaterHomeWidget");
      updaterWidget->layout()->addWidget(mainwindow->updaterHomeWidget());
      mainwindow->rebuildUpdaterButtons();
      mainwindow->updaterHomeWidget()->setSizePolicy(
         QSizePolicy::Preferred, QSizePolicy::Expanding);
   }
   mainwindow->coreUpdaterTable()->setColumnCount(3);
   mainwindow->coreUpdaterTable()->setHorizontalHeaderLabels(QStringList()
         << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_CORE_NAME) << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_LICENSES)
         << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_UPDATER_DATE));
   mainwindow->coreUpdaterTable()->verticalHeader()->hide();
   mainwindow->coreUpdaterTable()->setAlternatingRowColors(true);
   mainwindow->coreUpdaterTable()->setSelectionBehavior(QAbstractItemView::SelectRows);
   mainwindow->coreUpdaterTable()->setSelectionMode(QAbstractItemView::SingleSelection);
   mainwindow->coreUpdaterTable()->setEditTriggers(QAbstractItemView::NoEditTriggers);
   mainwindow->coreUpdaterTable()->setSortingEnabled(true);
   mainwindow->coreUpdaterTable()->setContextMenuPolicy(Qt::CustomContextMenu);
   {
      QVBoxLayout *contentLayout = new QVBoxLayout(mainwindow->updaterContentWidget());
      QHBoxLayout *navigationLayout = new QHBoxLayout(mainwindow->updaterNavigationWidget());
      QPushButton *backButton = new QPushButton(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), mainwindow->updaterNavigationWidget());
      QPushButton *upButton = new QPushButton(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER_UP), mainwindow->updaterNavigationWidget());
      QPushButton *topButton = new QPushButton(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER_TOP), mainwindow->updaterNavigationWidget());
      contentLayout->setContentsMargins(0, 0, 0, 0);
      navigationLayout->setContentsMargins(4, 4, 4, 4);
      navigationLayout->addWidget(backButton);
      navigationLayout->addWidget(upButton);
      navigationLayout->addWidget(topButton);
      contentLayout->addWidget(mainwindow->coreUpdaterTable());
      updaterWidget->layout()->addWidget(mainwindow->updaterNavigationWidget());
      updaterWidget->layout()->addWidget(mainwindow->updaterDirectoryTree());
      QObject::connect(backButton, SIGNAL(clicked()), mainwindow, SLOT(onUpdaterBackClicked()));
      QObject::connect(upButton, SIGNAL(clicked()), mainwindow, SLOT(onUpdaterUpClicked()));
      QObject::connect(topButton, SIGNAL(clicked()), mainwindow, SLOT(onUpdaterTopClicked()));
      QObject::connect(mainwindow->updaterDirectoryTree(), SIGNAL(itemExpanded(QTreeWidgetItem*)),
            mainwindow, SLOT(onUpdaterDirectoryExpanded(QTreeWidgetItem*)));
      QObject::connect(mainwindow->updaterDirectoryTree(), SIGNAL(itemClicked(QTreeWidgetItem*,int)),
            mainwindow, SLOT(onUpdaterDirectoryClicked(QTreeWidgetItem*,int)));
      mainwindow->updaterNavigationWidget()->hide();
      mainwindow->updaterDirectoryTree()->hide();
   }
   browserAndPlaylistTabWidget->addTab(updaterWidget,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ONLINE_UPDATER));
#endif
#ifdef HAVE_MENU
   QFrame *settingsFrame = new QFrame;
   settingsFrame->setObjectName("settingsWidget");

   QVBoxLayout *settingsLayout = new QVBoxLayout(settingsFrame);
   settingsLayout->setContentsMargins(0, 0, 0, 0);
   settingsLayout->addWidget(
         mainwindow->viewOptionsDialog()->categoryListWidget());

   browserAndPlaylistTabWidget->addTab(
         settingsFrame, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS));
#endif

   browserAndPlaylistTabDock = new QDockWidget(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_DOCK_CONTENT_BROWSER), mainwindow);
   qt_dock_configure(browserAndPlaylistTabDock,
         "browserAndPlaylistTabDock", Qt::LeftDockWidgetArea,
         MENU_ENUM_LABEL_VALUE_QT_MENU_DOCK_CONTENT_BROWSER,
         browserAndPlaylistTabWidget);

   qt_dock_add_to(mainwindow, browserAndPlaylistTabDock);

   browserButtonsHBoxLayout->addItem(new QSpacerItem(
            browserAndPlaylistTabWidget->tabBar()->width(),
            20, QSizePolicy::Expanding, QSizePolicy::Minimum));

   return browserAndPlaylistTabDock;
}

/* Build the four boxart/title/screenshot/logo thumbnail docks.
 * The four docks are tabbed against the first one. */
static void qt_companion_build_thumbnail_docks(MainWindow *mainwindow)
{
   /* Maps widget index -> ThumbnailType + display label hash + dock obj name. */
   static const ThumbnailType types[4] = {
      THUMBNAIL_TYPE_BOXART, THUMBNAIL_TYPE_TITLE_SCREEN,
      THUMBNAIL_TYPE_SCREENSHOT, THUMBNAIL_TYPE_LOGO
   };
   static const msg_hash_enums labels[4] = {
      MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_BOXART,
      MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_TITLE_SCREEN,
      MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_SCREENSHOT,
      MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_LOGO
   };
   QDockWidget *docks[4];
   int i;

   for (i = 0; i < 4; i++)
   {
      ThumbnailWidget *tw = new ThumbnailWidget(types[i]);
      tw->setObjectName(qt_thumbnail_widget_names[i]);

      QObject::connect(tw, SIGNAL(filesDropped(const QImage&,
                  ThumbnailType)), mainwindow,
                  SLOT(onThumbnailDropped(const QImage&, ThumbnailType)));

      docks[i] = new QDockWidget(msg_hash_to_str(labels[i]), mainwindow);
      qt_dock_configure(docks[i], qt_thumbnail_dock_names[i],
            Qt::RightDockWidgetArea, labels[i], tw);

      qt_dock_add_to(mainwindow, docks[i]);
      QObject::connect(docks[i], SIGNAL(visibilityChanged(bool)),
            mainwindow, SLOT(onThumbnailDockVisibilityChanged(bool)));
   }

   for (i = 1; i < 4; i++)
      mainwindow->tabifyDockWidget(docks[0], docks[i]);

   /* When tabifying the dock widgets, the last tab added is selected
    * by default, so we re-select the first tab here. */
   docks[0]->raise();
}

/* Build the core-selection dock (combo box + run/stop/start buttons)
 * and split it vertically against the existing browser/playlist dock. */
static void qt_companion_build_core_selection_dock(MainWindow *mainwindow,
      QDockWidget *browserAndPlaylistTabDock)
{
   QWidget *coreSelectionWidget    = new QWidget();
   QVBoxLayout *launchWithLayout   = new QVBoxLayout();
   QWidget *launchWithWidget       = new QWidget();
   QHBoxLayout *coreComboBoxLayout = new QHBoxLayout();
   QComboBox *launchWithComboBox   = mainwindow->launchWithComboBox();
   QDockWidget *coreSelectionDock;

   coreSelectionWidget->setLayout(new QVBoxLayout());
   launchWithWidget->setLayout(launchWithLayout);

   mainwindow->runPushButton()->setSizePolicy(
         QSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding));
   mainwindow->stopPushButton()->setSizePolicy(
         QSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding));
   mainwindow->startCorePushButton()->setSizePolicy(
         QSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding));

   coreComboBoxLayout->addWidget(launchWithComboBox);
   coreComboBoxLayout->addWidget(mainwindow->startCorePushButton());
   coreComboBoxLayout->addWidget(mainwindow->coreInfoPushButton());
   coreComboBoxLayout->addWidget(mainwindow->runPushButton());
   coreComboBoxLayout->addWidget(mainwindow->stopPushButton());

   mainwindow->stopPushButton()->hide();

   coreComboBoxLayout->setStretchFactor(launchWithComboBox, 1);

   launchWithLayout->addLayout(coreComboBoxLayout);

   coreSelectionWidget->layout()->addWidget(launchWithWidget);
   coreSelectionWidget->layout()->addItem(new QSpacerItem(20,
            mainwindow->browserAndPlaylistTabWidget()->height(),
            QSizePolicy::Minimum, QSizePolicy::Expanding));

   coreSelectionDock = new QDockWidget(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_CORE), mainwindow);
   qt_dock_configure(coreSelectionDock, "coreSelectionDock",
         Qt::LeftDockWidgetArea, MENU_ENUM_LABEL_VALUE_QT_CORE,
         coreSelectionWidget);
   coreSelectionDock->setFixedHeight(coreSelectionDock->minimumSizeHint().height());

   qt_dock_add_to(mainwindow, coreSelectionDock);

   mainwindow->splitDockWidget(browserAndPlaylistTabDock, coreSelectionDock, Qt::Vertical);

   mainwindow->sizeDocks(QList<QDockWidget*>() << coreSelectionDock,
         QList<int>() << 1, Qt::Vertical);
}

/* Restore persistent state (limits, geometry, theme, view type) from
 * retroarch.cfg - the same settings the native companions read. */
static void qt_companion_restore_settings(MainWindow *mainwindow)
{
   settings_t *settings = config_get_ptr();

   mainwindow->setAllPlaylistsListMaxCount(
         (int)settings->uints.desktop_menu_all_playlists_list_max_count);
   mainwindow->setAllPlaylistsGridMaxCount(
         (int)settings->uints.desktop_menu_all_playlists_grid_max_count);
   mainwindow->setThumbnailCacheLimit(
         (int)settings->uints.desktop_menu_thumbnail_cache_limit);

   if (     settings->bools.desktop_menu_save_geometry
         && VIDEO_SCALE_W(settings->uints.desktop_menu_window_dims) > 0
         && VIDEO_SCALE_H(settings->uints.desktop_menu_window_dims) > 0)
      mainwindow->setGeometry(
            VIDEO_POS_X(settings->uints.desktop_menu_window_pos),
            VIDEO_POS_Y(settings->uints.desktop_menu_window_pos),
            (int)VIDEO_SCALE_W(settings->uints.desktop_menu_window_dims),
            (int)VIDEO_SCALE_H(settings->uints.desktop_menu_window_dims));

   mainwindow->fileTableView()->horizontalHeader()->resizeSection(0, 300);

   if (settings->bools.desktop_menu_save_dock_positions)
      mainwindow->restoreDockLayout();

   {
      size_t shortcutRowLength;
      companion_dock_state_t shortcutState;
      bool haveSavedShortcutHeight = settings->bools.desktop_menu_save_dock_positions
         && companion_dock_row_parse(
               qt_dock_row(settings, COMPANION_DOCK_SHORTCUTS, &shortcutRowLength),
               &shortcutState)
         && VIDEO_SCALE_H(shortcutState.dims) > 0;

      /* This runs after all docks have been constructed and the main window
       * has had a chance to show. A resize in setupDockWidgets() is too early:
       * later docks can redistribute the left column and leave Shortcuts tall. */
      if (!haveSavedShortcutHeight)
         QTimer::singleShot(0, mainwindow, SLOT(resetShortcutDockSize()));
      QTimer::singleShot(0, mainwindow, SLOT(layoutShortcutButtons()));
   }

   {
      /* Watch every dock so a later move / resize / hide re-snapshots. */
      QList<QDockWidget*> docks = mainwindow->findChildren<QDockWidget*>();
      int i;
      for (i = 0; i < docks.count(); i++)
      {
         docks.at(i)->installEventFilter(mainwindow);
         if (docks.at(i)->objectName() != QLatin1String("shortcutsDock"))
            QObject::connect(docks.at(i), SIGNAL(visibilityChanged(bool)),
                  mainwindow, SLOT(refreshShortcutButtons()));
      }
      mainwindow->refreshShortcutButtons();
   }

   mainwindow->setIconViewZoom((int)settings->uints.desktop_menu_icon_view_zoom);

   {
      MainWindow::Theme theme = MainWindow::THEME_SYSTEM_DEFAULT;
      switch (settings->uints.desktop_menu_theme)
      {
         case 1: theme = MainWindow::THEME_DARK;   break;
         case 2: theme = MainWindow::THEME_CUSTOM; break;
         default: break;
      }
      if (theme == MainWindow::THEME_CUSTOM
            && !string_is_empty(settings->paths.desktop_menu_custom_theme))
         mainwindow->setCustomThemeFile(
               QString::fromUtf8(settings->paths.desktop_menu_custom_theme));
      mainwindow->setTheme(theme);
   }

   mainwindow->setCurrentViewType(settings->uints.desktop_menu_view_type == 1
         ? MainWindow::VIEW_TYPE_ICONS : MainWindow::VIEW_TYPE_LIST);

   switch (settings->uints.desktop_menu_thumbnail_type)
   {
      case 1:  mainwindow->setCurrentThumbnailType(THUMBNAIL_TYPE_SCREENSHOT);   break;
      case 2:  mainwindow->setCurrentThumbnailType(THUMBNAIL_TYPE_TITLE_SCREEN); break;
      case 3:  mainwindow->setCurrentThumbnailType(THUMBNAIL_TYPE_LOGO);         break;
      default: mainwindow->setCurrentThumbnailType(THUMBNAIL_TYPE_BOXART);       break;
   }
}

/* Set the initial playlist row to match the user's saved choice; if not
 * found, fall back to the first non-hidden row. */
static void qt_companion_select_initial_playlist(QListWidget *listWidget,
      const QString &initialPlaylist)
{
   int i;
   bool found = false;

   for (i = 0; i < listWidget->count(); i++)
   {
      QListWidgetItem *item = listWidget->item(i);
      QString path;

      if (!item)
         continue;

      path = item->data(Qt::UserRole).toString();

      if (path == initialPlaylist)
      {
         found = true;
         listWidget->setRowHidden(i, false);
         listWidget->setCurrentRow(i);
         break;
      }
   }

   if (found)
      return;

   /* Couldn't find the user's initial playlist, just find anything. */
   for (i = 0; i < listWidget->count(); i++)
   {
      if (!listWidget->isRowHidden(i))
      {
         listWidget->setCurrentRow(i);
         break;
      }
   }
}

static void* ui_companion_qt_init(void)
{
   QString initialPlaylist;
   QRect desktopRect;
   ui_companion_qt_t *handle               = (ui_companion_qt_t*)
      calloc(1, sizeof(*handle));
   MainWindow *mainwindow                  = NULL;
   QStackedWidget *centralWidget           = NULL;
   QStackedWidget *widget                  = NULL;
   QTabWidget *browserAndPlaylistTabWidget = NULL;
   QDockWidget *browserAndPlaylistTabDock  = NULL;
   QListWidget *listWidget                 = NULL;

   if (!handle)
      return NULL;

   handle->app     = static_cast<ui_application_qt_t*>
      (ui_application_qt.initialize());
   handle->window  = static_cast<ui_window_qt_t*>(ui_window_qt.init());
   handle->core    = companion_core_new(&ui_companion_qt_core_callbacks,
         handle);
   qt_companion_core = handle->core;

   /* The usable area of the primary screen: QScreen is Qt 5 and later,
    * QDesktopWidget is for Qt 4. */
#if QT_VERSION >= QT_VERSION_CHECK(5, 0, 0)
   {
      QScreen *screen = QGuiApplication::primaryScreen();
      if (screen)
         desktopRect  = screen->availableGeometry();
   }
#else
   {
      QDesktopWidget *desktop = QApplication::desktop();
      if (desktop)
         desktopRect  = desktop->availableGeometry();
   }
#endif

   mainwindow      = handle->window->qtWindow;

   initialPlaylist = !string_is_empty(
         config_get_ptr()->paths.desktop_menu_initial_playlist)
      ? QString::fromUtf8(config_get_ptr()->paths.desktop_menu_initial_playlist)
      : QString(ALL_PLAYLISTS_TOKEN);

   mainwindow->resize(((desktopRect.width()) < (INITIAL_WIDTH) ? (desktopRect.width()) : (INITIAL_WIDTH)),
         ((desktopRect.height()) < (INITIAL_HEIGHT) ? (desktopRect.height()) : (INITIAL_HEIGHT)));
   mainwindow->setGeometry(QStyle::alignedRect(Qt::LeftToRight,
            Qt::AlignCenter, mainwindow->size(), desktopRect));

   mainwindow->setWindowTitle("RetroArch");
   mainwindow->setDockOptions(QMainWindow::AnimatedDocks
                            | QMainWindow::AllowNestedDocks
                            | QMainWindow::AllowTabbedDocks
                            | GROUPED_DRAGGING);

   listWidget = mainwindow->playlistListWidget();
   widget     = mainwindow->playlistViews();
   widget->setContextMenuPolicy(Qt::CustomContextMenu);

   QObject::connect(widget, SIGNAL(filesDropped(QStringList)),
         mainwindow, SLOT(onPlaylistFilesDropped(QStringList)));
   QObject::connect(widget, SIGNAL(enterPressed()), mainwindow,
         SLOT(onDropWidgetEnterPressed()));
   QObject::connect(widget, SIGNAL(deletePressed()), mainwindow,
         SLOT(deleteCurrentPlaylistItem()));
   QObject::connect(widget, SIGNAL(customContextMenuRequested(const QPoint&)),
         mainwindow, SLOT(onFileDropWidgetContextMenuRequested(const QPoint&)));

   centralWidget = mainwindow->centralWidget();
   centralWidget->addWidget(mainwindow->playlistViewsAndFooter());
   centralWidget->addWidget(mainwindow->fileTableView());
   centralWidget->addWidget(mainwindow->updaterContentWidget());
   centralWidget->addWidget(mainwindow->updaterEmptyWidget());
#ifdef HAVE_MENU
   /* The settings category list and page area are reparented out of the
    * legacy dialog and embedded in the Content Browser / central stack. */
   mainwindow->viewOptionsDialog()->layout()->removeWidget(
         mainwindow->viewOptionsDialog()->categoryListWidget());
   mainwindow->viewOptionsDialog()->layout()->removeWidget(
         mainwindow->viewOptionsDialog()->categoryPagesWidget());
   mainwindow->viewOptionsDialog()->categoryListWidget()
      ->setObjectName("settingsCategoryList");
   centralWidget->addWidget(mainwindow->viewOptionsDialog()->categoryPagesWidget());
#endif
   mainwindow->setCentralWidget(centralWidget);

   qt_companion_build_menubar(mainwindow);
   browserAndPlaylistTabDock = qt_companion_build_browser_dock(mainwindow);
   qt_companion_build_thumbnail_docks(mainwindow);
   qt_companion_build_core_selection_dock(mainwindow,
         browserAndPlaylistTabDock);
   qt_companion_restore_settings(mainwindow);

   browserAndPlaylistTabWidget = mainwindow->browserAndPlaylistTabWidget();

   /* We make sure to hook up the tab widget callback only after the tabs
    * themselves have been added, but before changing to a specific one,
    * to avoid the callback firing before the view type is set. */
   QObject::connect(browserAndPlaylistTabWidget, SIGNAL(currentChanged(int)),
         mainwindow, SLOT(onTabWidgetIndexChanged(int)));

   /* Setting the last tab must come after setting the view type. */
   if (config_get_ptr()->bools.desktop_menu_save_last_tab)
   {
      int lastTabIndex = (int)config_get_ptr()->uints.desktop_menu_last_tab;

      if (     lastTabIndex >= 0
            && browserAndPlaylistTabWidget->count() > lastTabIndex)
      {
         browserAndPlaylistTabWidget->setCurrentIndex(lastTabIndex);
         mainwindow->onTabWidgetIndexChanged(lastTabIndex);
      }
   }
   else
   {
      browserAndPlaylistTabWidget->setCurrentIndex(0);
      mainwindow->onTabWidgetIndexChanged(0);
   }

   qt_companion_select_initial_playlist(listWidget, initialPlaylist);

   mainwindow->initContentTableWidget();

   return handle;
}

static void ui_companion_qt_toggle(void *data, bool force)
{
   static bool already_started = false;
   ui_companion_qt_t *handle   = (ui_companion_qt_t*)data;
   ui_window_qt_t *win_handle  = (ui_window_qt_t*)handle->window;
   settings_t *settings        = config_get_ptr();
   bool ui_companion_toggle    = settings->bools.ui_companion_toggle;

   if (ui_companion_toggle || force)
   {
      win_handle->qtWindow->toggleWindowCycle(true);
      win_handle->qtWindow->schedulePersistSettings();

      if (!already_started)
      {
         already_started = true;

         if (config_get_ptr()->bools.desktop_menu_show_welcome_screen)
            win_handle->qtWindow->showWelcomeScreen();
      }
   }
}

/* Per-frame: advance the companion core's budgeted work (playlist
 * parses). QApplication itself is pumped via application->process_events. */
static void ui_companion_qt_iterate(void *data)
{
   ui_companion_qt_t *handle = (ui_companion_qt_t*)data;
   if (handle)
      companion_core_iterate(handle->core, 2000);
#ifdef HAVE_MENU
   BindButton::captureIterate();
#endif
   ControlsDialog::detectIterate();
}

static void ui_companion_qt_event_command(void *data, enum event_command cmd)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)data;
   ui_window_qt_t *win_handle = NULL;

   if (!handle)
      return;

   win_handle = (ui_window_qt_t*)handle->window;

   switch (cmd)
   {
      /* RetroArch is about to write retroarch.cfg (quit, or "Save
       * Current Configuration"). Snapshot the live layout synchronously
       * so the write sees it - the debounce timer may not have fired
       * yet, and closeEvent/deinit run after the write. */
      case CMD_EVENT_QUIT:
      case CMD_EVENT_MENU_SAVE_CURRENT_CONFIG:
         if (win_handle && win_handle->qtWindow)
            win_handle->qtWindow->persistSettings();
         break;
      case CMD_EVENT_SHADERS_APPLY_CHANGES:
      case CMD_EVENT_SHADER_PRESET_LOADED:
#if defined(HAVE_MENU)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         RARCH_LOG("[Qt] Reloading shader parameters.\n");
         win_handle->qtWindow->deferReloadShaderParams();
#endif
#endif
         break;
      default:
         break;
   }
}

static void ui_companion_qt_notify_refresh(void *data)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)data;
   ui_window_qt_t *win_handle = (ui_window_qt_t*)handle->window;

   win_handle->qtWindow->deferReloadPlaylists();
}

static void ui_companion_qt_notify_core_options(void *data)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)data;
   ui_window_qt_t *win_handle = handle
      ? (ui_window_qt_t*)handle->window : NULL;
   /* any thread: one queued wake carries every change before it runs */
   if (     win_handle && win_handle->qtWindow
         && companion_core_option_mark_changed(handle->core))
      QMetaObject::invokeMethod(win_handle->qtWindow,
            "onCoreOptionsChanged", Qt::QueuedConnection);
}

static void ui_companion_qt_notify_core_updater_list(void *data)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)data;
   ui_window_qt_t *win_handle = handle
      ? (ui_window_qt_t*)handle->window : NULL;
   if (win_handle && win_handle->qtWindow)
      win_handle->qtWindow->onCoreUpdaterListPublished();
}

static void ui_companion_qt_notify_thumbnails(void *data,
      const char *playlist_path)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)data;
   ui_window_qt_t *win_handle = handle
      ? (ui_window_qt_t*)handle->window : NULL;
   if (win_handle && win_handle->qtWindow)
      win_handle->qtWindow->onThumbnailsChanged(
            QString::fromUtf8(playlist_path));
}

static void ui_companion_qt_log_msg(void *data, const char *msg)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)data;
   if (handle)
      companion_core_log_message(handle->core, msg);
}

static bool ui_companion_qt_is_active(void *data)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)data;
   ui_window_qt_t *win_handle = (ui_window_qt_t*)handle->window;

   return win_handle->qtWindow->isVisible();
}

void ui_companion_qt_msg_queue_push(void *data,
      const char *msg, unsigned priority, unsigned duration, bool flush)
{
   ui_companion_qt_t *handle  = (ui_companion_qt_t*)data;
   if (handle)
      companion_core_status_message(handle->core, msg, priority,
            duration, flush);
}

ui_companion_driver_t ui_companion_qt = {
   ui_companion_qt_init,
   ui_companion_qt_deinit,
   ui_companion_qt_toggle,
   ui_companion_qt_iterate,
   ui_companion_qt_event_command,
   ui_companion_qt_notify_refresh,
   ui_companion_qt_notify_thumbnails,
   ui_companion_qt_notify_core_updater_list,
   ui_companion_qt_notify_core_options,
   ui_companion_qt_msg_queue_push,
   NULL,
   NULL,
   ui_companion_qt_log_msg,
   ui_companion_qt_is_active,
   NULL, /* get_app_icons */
   NULL, /* set_app_icon */
   NULL, /* get_app_icon_texture */
   &ui_browser_window_qt,
   &ui_msg_window_qt,
   &ui_window_qt,
   &ui_application_qt,
   "qt",
};

#define CORE_NAME_COLUMN    0
#define CORE_VERSION_COLUMN 1

LoadCoreTableWidget::LoadCoreTableWidget(QWidget *parent) :
   QTableWidget(parent) { }

void LoadCoreTableWidget::keyPressEvent(QKeyEvent *event)
{
   int key = event->key();
   if (   key == Qt::Key_Return
       || key == Qt::Key_Enter)
   {
      event->accept();
      emit enterPressed();
   }
   else
      QTableWidget::keyPressEvent(event);
}

LoadCoreWindow::LoadCoreWindow(QWidget *parent) :
   QMainWindow(parent)
   ,m_layout()
   ,m_table(new LoadCoreTableWidget())
   ,m_statusLabel(new QLabel())
{
   QHBoxLayout             *hbox = new QHBoxLayout();
   QPushButton *customCoreButton = new QPushButton(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CUSTOM_CORE));

   connect(customCoreButton, SIGNAL(clicked()), this,
         SLOT(onLoadCustomCoreClicked()));
   connect(m_table, SIGNAL(enterPressed()), this, SLOT(onCoreEnterPressed()));
   connect(m_table, SIGNAL(cellDoubleClicked(int,int)), this,
         SLOT(onCellDoubleClicked(int,int)));

   setWindowTitle(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CORE));

   setCentralWidget(new QWidget());

   centralWidget()->setLayout(&m_layout);

   hbox->addWidget(customCoreButton);
   hbox->addItem(new QSpacerItem(width(),
            20, QSizePolicy::Expanding, QSizePolicy::Minimum));

   m_layout.addWidget(m_table);
   m_layout.addLayout(hbox);

   statusBar()->addPermanentWidget(m_statusLabel);
}

void LoadCoreWindow::closeEvent(QCloseEvent *event)
{
   emit windowClosed();
   QWidget::closeEvent(event);
}

void LoadCoreWindow::keyPressEvent(QKeyEvent *event)
{
   int key = event->key();
   if (key == Qt::Key_Escape)
   {
      event->accept();
      close();
   }
   else
      QMainWindow::keyPressEvent(event);
}

void LoadCoreWindow::setStatusLabel(QString label)
{
   m_statusLabel->setText(label);
}

void LoadCoreWindow::onCellDoubleClicked(int, int)
{
   onCoreEnterPressed();
}

void LoadCoreWindow::loadCore(const char *path)
{
   QProgressDialog progress(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_LOADING_CORE), QString(), 0, 0, this);
   progress.setWindowTitle(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_LOAD_CORE));
   progress.setMinimumDuration(0);
   progress.setValue(progress.minimum());
   progress.show();

   /* Because core loading will block, we need to go ahead and
    * process pending events that would allow the progress dialog
    * to fully show its contents before actually starting the
    * core loading process. Must call processEvents() twice. */
   qApp->processEvents();
   qApp->processEvents();

#ifdef HAVE_DYNAMIC
   if (!companion_core_load_core(qt_companion_core, path))
   {
#ifdef HAVE_CORE_LOAD_CHECK
      /* Held back by the load check, which says why */
      if (core_load_check_refused(path))
         return;
#endif
      QMessageBox::critical(this, msg_hash_to_str(MSG_ERROR),
            msg_hash_to_str(MSG_FAILED_TO_OPEN_LIBRETRO_CORE));
      return;
   }

   setProperty("last_launch_with_index", -1);

   emit coreLoaded();
#endif
}

void LoadCoreWindow::onCoreEnterPressed()
{
   QTableWidgetItem *selectedCoreItem =
      m_table->item(m_table->currentRow(), CORE_NAME_COLUMN);
   QVariantHash                  hash = selectedCoreItem->data(
         Qt::UserRole).toHash();
   QString                       path = hash["path"].toString();

   loadCore(path.toUtf8().constData());
}

void LoadCoreWindow::onLoadCustomCoreClicked()
{
   QString path;
   QByteArray pathArray;
   char filters[128];
   const char *pathData          = NULL;
   settings_t *settings          = config_get_ptr();
   const char *path_dir_libretro = settings->paths.directory_libretro;
   size_t _len  = strlcpy_lit(filters, "Cores (*.", sizeof(filters));
   _len += frontend_driver_get_core_extension(filters + _len, sizeof(filters) - _len);
   strlcpy_lit(filters + _len, ");;All Files (*.*)", sizeof(filters) - _len);

   path                          = QFileDialog::getOpenFileName(
         this, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CORE),
         path_dir_libretro, filters, NULL);

   if (path.isEmpty())
      return;

   pathArray.append(path.toUtf8());
   pathData                      = pathArray.constData();

   loadCore(pathData);
}

void LoadCoreWindow::initCoreList(const QString &contentPath)
{
   size_t i, count, supported;
   QStringList horizontal_header_labels;
   companion_core_t *core  = ui_companion_qt_core();
   QByteArray contentArray = contentPath.toUtf8();

   horizontal_header_labels << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NAME);
   horizontal_header_labels << msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_VERSION);

   /* Puts the cores that can run the content first and says how many;
    * the rest are hidden below. With no content every core qualifies,
    * and when none qualifies the whole list stays visible, as before. */
   supported = companion_core_installed_cores_supporting(core,
         contentArray.constData());
   count     = companion_core_installed_core_count(core);
   if (supported == 0)
      supported = count;

   m_table->clear();
   m_table->setColumnCount(0);
   m_table->setRowCount(0);
   m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
   m_table->setSelectionMode(QAbstractItemView::SingleSelection);
   m_table->setSortingEnabled(false);
   m_table->setColumnCount(2);
   m_table->setHorizontalHeaderLabels(horizontal_header_labels);
   m_table->setRowCount((int)count);

   for (i = 0; i < count; i++)
   {
      QVariantHash hash;
      QTableWidgetItem *name_item    = new QTableWidgetItem(
            QString::fromUtf8(companion_core_installed_core_name(core, i)));
      QTableWidgetItem *version_item = new QTableWidgetItem(
            QString::fromUtf8(companion_core_installed_core_version(core, i)));

      hash["path"] = QByteArray(companion_core_installed_core_path(core, i));

      name_item->setData(Qt::UserRole, hash);
      name_item->setFlags(name_item->flags() & ~Qt::ItemIsEditable);
      version_item->setFlags(version_item->flags() & ~Qt::ItemIsEditable);

      m_table->setItem((int)i, CORE_NAME_COLUMN, name_item);
      m_table->setItem((int)i, CORE_VERSION_COLUMN, version_item);

      if (i >= supported)
         m_table->setRowHidden((int)i, true);
   }

   m_table->setSortingEnabled(true);
   m_table->resizeColumnsToContents();
   m_table->sortByColumn(0, Qt::AscendingOrder);
   m_table->selectRow(0);
   m_table->setAlternatingRowColors(true);

   /* Size and place the window: big enough to show every row and both
    * columns without a scrollbar when the screen allows it, clamped to
    * the work area of the screen the companion is on otherwise, centred
    * over the companion (companion_place_window: the same rule the
    * Win32 and Cocoa pickers use). The need is measured off the table
    * (vertical header, columns, frame, a vertical scrollbar's worth in
    * case the height gets clamped) plus the button row, the status bar
    * and the window frame; the last column takes any spare width. */
   {
      QWidget *owner       = parentWidget() ? parentWidget() : this;
      QRect avail_rect     = ui_qt_available_geometry_at(
            owner->frameGeometry().center());
      QRect frame          = frameGeometry();
      QRect client         = geometry();
      int frame_w          = frame.width()  - client.width();
      int frame_h          = frame.height() - client.height();
      int frame_l          = client.x() - frame.x();
      int frame_t          = client.y() - frame.y();
      int rows_h           = 0;
      int spacing          = m_layout.spacing();
      int button_h         = m_layout.itemAt(1)
         ? m_layout.itemAt(1)->sizeHint().height() : 32;
      int table_w, table_h, need_w, need_h;
      companion_rect_t avail, ownr, out;

      if (spacing < 0)
         spacing = style()->pixelMetric(QStyle::PM_LayoutVerticalSpacing);

      for (i = 0; i < count; i++)
         if (!m_table->isRowHidden((int)i))
            rows_h += m_table->rowHeight((int)i);
      table_w = m_table->verticalHeader()->width()
         + m_table->horizontalHeader()->length()
         + 2 * m_table->frameWidth()
         + style()->pixelMetric(QStyle::PM_ScrollBarExtent);
      table_h = m_table->horizontalHeader()->height() + rows_h
         + 2 * m_table->frameWidth();
      need_w  = table_w + contentsMargins().left() + contentsMargins().right()
         + m_layout.contentsMargins().left() + m_layout.contentsMargins().right()
         + frame_w;
      need_h  = table_h + spacing + button_h
         + m_layout.contentsMargins().top() + m_layout.contentsMargins().bottom()
         + statusBar()->sizeHint().height()
         + contentsMargins().top() + contentsMargins().bottom()
         + frame_h;
      m_table->horizontalHeader()->setStretchLastSection(true);

      avail.pos  = VIDEO_POS_PACK(avail_rect.x(), avail_rect.y());
      avail.dims = VIDEO_SCALE_PACK(avail_rect.width(), avail_rect.height());
      ownr.pos   = VIDEO_POS_PACK(owner->frameGeometry().x(),
            owner->frameGeometry().y());
      ownr.dims  = VIDEO_SCALE_PACK(owner->frameGeometry().width(),
            owner->frameGeometry().height());
      companion_place_window(&avail, &ownr,
            VIDEO_SCALE_PACK(need_w, need_h),
            VIDEO_SCALE_PACK(LOAD_CORE_WINDOW_MIN_W, LOAD_CORE_WINDOW_MIN_H),
            &out);
      /* out is the frame rectangle; setGeometry() takes the client. */
      setGeometry(VIDEO_POS_X(out.pos) + frame_l,
            VIDEO_POS_Y(out.pos) + frame_t,
            (int)VIDEO_SCALE_W(out.dims) - frame_w,
            (int)VIDEO_SCALE_H(out.dims) - frame_h);
   }
}
