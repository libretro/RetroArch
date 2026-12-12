/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* The Win32 companion's control and menu ids. Private to the driver,
 * shared with its regression harness (ui/companion/test/
 * companion_win32_test.c) so the harness sends exactly the commands the
 * widgets send. */

#ifndef __UI_WIN32_COMPANION_IDS_H
#define __UI_WIN32_COMPANION_IDS_H

/* Option row r of the Core Options window: its category button or
 * drop-down is IDC_CW_OPTS_ROW_FIRST + 2 * r, its Reset one more. Below
 * the other ids, in a window of their own, so they are free. */
#define IDC_CW_OPTS_ROW_FIRST 1000
/* Controls window: input row r has its button at IDC_CW_CTL_ROW_FIRST +
 * 3 * r, Clear and Default after it; a settings entry has 4 ids. */
#define IDC_CW_CTL_ROW_FIRST  1000
/* and the others of that window, below the rows */
#define IDC_CW_CTL_FILE       900  /* the remap file in use */
#define IDC_CW_CTL_MANAGE     901  /* its Manage Remap Files list */
#define IDC_CW_CTL_PAGE       902  /* Settings / Back */
#define IDC_CW_CTL_PORT       903
#define IDC_CW_CTL_MAPPED     904
#define IDC_CW_CTL_DEVICE     905
#define IDC_CW_CTL_ADC        906
#define IDC_CW_CTL_LABEL      907  /* text, not a control to use */

/* Shader Options window: the shader settings from IDC_CW_SHP_TOP_FIRST,
 * the others below, pass n's filter, scale, Up and Down from
 * IDC_CW_SHP_PASS_FIRST + 4 * n, and parameter n's control, Reset and
 * value field from IDC_CW_SHP_PARAM_FIRST + 4 * n. */
#define IDC_CW_SHP_PARAM_FIRST 1000
#define IDC_CW_SHP_PASS_FIRST  30000
#define IDC_CW_SHP_TOP_FIRST   910  /* 5 settings */
#define IDC_CW_SHP_SIM_W       915
#define IDC_CW_SHP_SIM_H       916
#define IDC_CW_SHP_SIM_RESET   917
#define IDC_CW_SHP_SIM_SET     918
#define IDC_CW_SHP_LOAD        919
#define IDC_CW_SHP_SAVE        920
#define IDC_CW_SHP_REMOVE      921
#define IDC_CW_SHP_APPLY       922
#define IDC_CW_SHP_LABEL       923  /* text, not a control to use */

enum
{
   IDC_CW_PLAYLISTS  = 50001,
   IDC_CW_ENTRIES,
   IDC_CW_STATUS,
   IDC_CW_LOG,
   IDC_CW_INFO,       /* core information pane: list view */
   IDC_CW_SEARCH,     /* search box (left column, top) */
   IDC_CW_BOXART,     /* the four thumbnail panes: IDC_CW_BOXART + 0..3
                         (Boxart, Title Screen, Screenshot, Logo) */
   IDC_CW_BOXART_1,
   IDC_CW_BOXART_2,
   IDC_CW_BOXART_3,
   IDC_CW_SEARCH_LABEL,
   IDC_CW_CLEAR,      /* "Clear" next to the search box */
   IDC_CW_BROWSER_LABEL,
   IDC_CW_TABS,       /* Playlists / File Browser */
   IDC_CW_BR_UP,      /* file browser: Up / Start Directory / Downloads */
   IDC_CW_BR_START,
   IDC_CW_BR_DOWNLOADS,
   IDC_CW_CORE_LABEL,
   IDC_CW_CORE_COMBO, /* launch-with core selection */
   IDC_CW_CORE_INFO_BTN,
   IDC_CW_RUN_BTN,
   IDC_CW_STOP_BTN,
   IDC_CW_ITEMS_LABEL,/* "N items" footer */
   IDC_CW_VIEW_LABEL,
   IDC_CW_VIEW_COMBO, /* List / Icons */
   IDC_CW_ZOOM_LABEL,
   IDC_CW_ZOOM,       /* icon-view zoom trackbar */
   IDC_CW_THUMB_COMBO,/* boxart / screenshot / title / logo for the grid */
   IDC_CW_BOXART_TABS,/* the same four, for the boxart pane */
   IDC_CW_INFO_LABEL,
   IDC_CW_BOXART_LABEL,
   IDC_CW_CORES,      /* Load Core window: list view */
   IDC_CW_CORES_CUSTOM, /* its "Load Custom Core..." button */
   IDC_CW_CORES_STATUS, /* its status bar: "<version> - <core>" */
   IDC_CW_OPTS_MANAGE,    /* Core Options window: the menu's Manage Core Options list */
   IDC_CW_OPTS_OVERRIDES, /* and its Overrides list */
   IDC_CW_OPTS_FILE,      /* the options file in use */
   IDC_CW_OPTS_OVR_FILE,  /* the override file in use */
   IDC_CW_OPTS_LABEL,     /* an option's description, and what is not a control to use */
   /* an override file in effect, in the order applied: a click opens it */
   IDC_CW_OPTS_LINK_FIRST,
   IDC_CW_OPTS_LINK_LAST = IDC_CW_OPTS_LINK_FIRST + 31,
   IDC_CW_CHT_LIST,       /* Cheats window: the list page */
   IDC_CW_CHT_MANAGE,
   IDC_CW_CHT_APPLY,
   IDC_CW_CHT_SEARCH,     /* to the cheat search and back */
   IDC_CW_CHT_FILE,
   IDC_CW_CHT_AUTOLOAD,
   IDC_CW_CHT_AUTOTOGGLE,
   IDC_CW_CHT_FILTER_LABEL,
   IDC_CW_CHT_FILTER,
   IDC_CW_CHT_CLEAR,
   IDC_CW_CHT_EDIT,
   IDC_CW_CHT_RESET,
   IDC_CW_CHT_UP,
   IDC_CW_CHT_DOWN,
   IDC_CW_CHT_MATCHES,    /* the search page */
   IDC_CW_CHT_S_RUN,
   IDC_CW_CHT_S_ADD,
   IDC_CW_CHT_S_RESET,
   IDC_CW_CHT_S_COUNT,
   IDC_CW_CHT_S_CMPBOX,
   IDC_CW_CHT_S_SZBOX,
   IDC_CW_CHT_S_BIGENDIAN,
   IDC_CW_CHT_S_HEX,
   IDC_CW_CHT_S_VALUE_LABEL,
   IDC_CW_CHT_S_VALUE,
   /* one radio per comparison, and per search size */
   IDC_CW_CHT_CMP_FIRST,
   IDC_CW_CHT_CMP_LAST = IDC_CW_CHT_CMP_FIRST + 15,
   IDC_CW_CHT_SZ_FIRST,
   IDC_CW_CHT_SZ_LAST = IDC_CW_CHT_SZ_FIRST + 7,
   /* the window of a cheat's fields: field n is FIELD_FIRST + n */
   IDC_CW_CHT_ED_CLOSE,
   IDC_CW_CHT_FIELD_FIRST,
   IDC_CW_CHT_FIELD_LAST = IDC_CW_CHT_FIELD_FIRST + 31,
   IDC_CW_SET_LIST,       /* Options window */
   IDC_CW_SET_EDIT,
   IDC_CW_SET_APPLY,
   IDC_CW_SET_CLOSE,
   IDM_CW_SET_RESET,      /* its row menu: Reset to Default */
   IDC_CW_SC_LIST,        /* Controller Shortcuts window */
   IDC_CW_SC_EDIT,
   IDC_CW_SC_HELP,
   IDC_CW_SC_APPLY,
   IDC_CW_SC_CLOSE,
   /* the Shortcuts pane: IDC_CW_SCUT_FIRST + companion_shortcut index */
   IDC_CW_SCUT_FIRST,
   IDC_CW_SCUT_LAST = IDC_CW_SCUT_FIRST + 15,
   IDM_CW_LOAD_CORE  = 50101,
   IDM_CW_LOAD_CONTENT,
   IDM_CW_REFRESH,
   IDM_CW_RENAME_PLAYLIST,
   IDM_CW_ADD_FILES,
   IDM_CW_HIDE_PLAYLIST,
   IDM_CW_NEW_PLAYLIST,
   IDM_CW_DELETE_PLAYLIST,
   /* the Hidden Playlists submenu: one id per hidden row */
   IDM_CW_UNHIDE_FIRST,
   IDM_CW_UNHIDE_LAST = IDM_CW_UNHIDE_FIRST + 63,
   IDM_CW_CLOSE,
   IDM_CW_QUIT,
   IDM_CW_START_CORE,
   IDM_CW_RUN,
   IDM_CW_DELETE_ENTRY,
   IDM_CW_ASSOC_DETECT,
   IDM_CW_SCAN_DIR,
   IDM_CW_TOGGLE_LOG,
   IDM_CW_TOGGLE_INFO,
   IDM_CW_TOGGLE_BOXART,
   IDM_CW_VIEW_LIST,
   IDM_CW_VIEW_ICONS,
   IDM_CW_BROWSE_FILES,
   IDM_CW_FIND,
   IDM_CW_HELP_DOCS,
   IDM_CW_HELP_ABOUT,
   IDM_CW_CORE_OPTIONS,
   IDM_CW_CONTROLS,
   IDM_CW_SHADER_PARAMS,
   IDM_CW_CHEATS,
   IDM_CW_OPTIONS,
   IDM_CW_SHORTCUTS,
   IDM_CW_UNLOAD_CORE,
   IDM_CW_LOAD_CUSTOM_CORE,
   /* a Shortcuts button's menu: Remove, and Add to Shortcuts + index */
   IDM_CW_SCUT_REMOVE,
   IDM_CW_SCUT_ADD_FIRST,
   IDM_CW_SCUT_ADD_LAST = IDM_CW_SCUT_ADD_FIRST + 15,
   /* IDM_CW_DOCK_FIRST + companion_dock_id: View > Closed Docks shows
    * that pane again. */
   IDM_CW_DOCK_FIRST,
   IDM_CW_DOCK_LAST = IDM_CW_DOCK_FIRST + 15,
   /* entry n of a menu action list (companion_core_actions_build) */
   IDM_CW_ACTION_FIRST,
   IDM_CW_ACTION_LAST = IDM_CW_ACTION_FIRST + 31,
   /* load a shader preset as companion_shader_load + n */
   IDM_CW_PRESET_LOAD_FIRST,
   IDM_CW_PRESET_LOAD_LAST = IDM_CW_PRESET_LOAD_FIRST + 2,
   /* the Cheats window's Manage list, and the menu of a cheat */
   IDM_CW_CHT_MANAGE_FIRST,
   IDM_CW_CHT_MANAGE_LAST = IDM_CW_CHT_MANAGE_FIRST + 15,
   IDM_CW_CHT_ROW_FIRST,
   IDM_CW_CHT_ROW_LAST = IDM_CW_CHT_ROW_FIRST + 15,
   /* IDM_CW_ASSOC_BASE + i selects installed core i as the playlist's
    * default core; keep a wide gap after it. */
   IDM_CW_ASSOC_BASE = 51000,
   IDM_CW_ASSOC_MAX  = 59999,
   /* a pass to remove: IDM_CW_PASS_FIRST + n */
   IDM_CW_PASS_FIRST = 60000,
   IDM_CW_PASS_LAST  = IDM_CW_PASS_FIRST + 63,
   IDM_CW_PASS_ADD,
   IDM_CW_PASS_CLEAR,
   IDM_CW_SHP_RESET_PASS,
   IDM_CW_SHP_RESET_ALL
};

#endif
