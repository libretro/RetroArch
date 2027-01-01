/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_NAV_H
#define LIBRETRO_RDVD_NAV_H
#include <formats/rdvd_ifo.h>
#include <formats/rdvd_vm.h>
RETRO_BEGIN_DECLS

enum rdvd_nav_domain
{
   RDVD_NAV_FIRST_PLAY = 0,
   RDVD_NAV_VMGM,
   RDVD_NAV_VTS_MENU,
   RDVD_NAV_TITLE
};
enum rdvd_nav_action_kind
{
   RDVD_NAV_WAIT = 0,
   RDVD_NAV_ROUTE,
   RDVD_NAV_STILL,
   RDVD_NAV_STOP,
   RDVD_NAV_ERROR
};
enum rdvd_nav_control
{
   RDVD_NAV_TITLE_MENU = 0,
   RDVD_NAV_ROOT_MENU,
   RDVD_NAV_RESUME,
   RDVD_NAV_NEXT_CHAPTER,
   RDVD_NAV_PREV_CHAPTER,
   RDVD_NAV_NEXT_TITLE,
   RDVD_NAV_PREV_TITLE,
   RDVD_NAV_STILL_OFF,
   RDVD_NAV_AUDIO,
   RDVD_NAV_SUBPICTURE,
   RDVD_NAV_ANGLE,
   RDVD_NAV_SELECT_BUTTON,
   RDVD_NAV_ACTIVATE_BUTTON,
   RDVD_NAV_SELECT_CHAPTER
};
typedef struct rdvd_nav_location
{
   uint32_t first_sector, last_sector;
   unsigned domain, title_set, title, local_title;
   unsigned pgc, program, cell, chapter, epoch, route_id;
   bool discontinuity;
} rdvd_nav_location_t;
typedef struct rdvd_nav_action
{
   rdvd_nav_location_t location;
   uint64_t deadline;
   enum rdvd_nav_action_kind kind;
} rdvd_nav_action_t;
typedef struct rdvd_nav_config
{
   uint32_t random_seed;
   unsigned menu_language, audio_language, subpicture_language;
   unsigned region_mask, parental_country, parental_level;
   unsigned video_mode, audio_capabilities;
} rdvd_nav_config_t;
typedef struct rdvd_nav_view
{
   rdvd_nav_location_t location;
   rdvd_pgc_t pgc;
   rdvd_ifo_t ifo;
   uint32_t palette[16], prohibited;
   unsigned chapter_count;
   unsigned audio_kind, audio_index, subpicture_index, angle, button;
   bool audio_enabled, subpicture_enabled, subpicture_available;
} rdvd_nav_view_t;
#define RDVD_NAV_AUDIO_UNSUPPORTED 255u
typedef bool (*rdvd_nav_loader_t)(void *opaque, unsigned title_set,
                                  rdvd_ifo_t *view);
typedef struct rdvd_nav_session rdvd_nav_session_t;

/* Single worker owns session and loader. load(0) returns retained VMG;
 * load(1..99) returns the selected VTS, borrowing immutable management bytes.
 * Switching VTS may invalidate the previous VTS view. No clock reads/I/O
 * occur except through this explicit owning-worker loader callback. */
rdvd_nav_session_t *rdvd_nav_new(rdvd_nav_loader_t loader, void *opaque,
                                 const rdvd_nav_config_t *config);
void rdvd_nav_free(rdvd_nav_session_t *nav);
bool rdvd_nav_start(rdvd_nav_session_t *nav, uint64_t now);
/* Service uses monotonic90k session ticks, independent of stream PTS.
 * At most128 VM instructions/transitions run per call. A command-only cycle
 * yields WAIT until now changes. ROUTE is emitted once per explicit cell;
 * caller owns reading/decoding it and calls cell_end after presentation.
 * A deadline of UINT64_MAX denotes an infinite still. */
enum rdvd_nav_action_kind rdvd_nav_service(rdvd_nav_session_t *nav,
                                           uint64_t now,
                                           rdvd_nav_action_t *action);
bool rdvd_nav_cell_end(rdvd_nav_session_t *nav, uint64_t now);
/* Read-ahead fast path before flushing at a cell boundary. Advances only a
 * sequential same-PGC cell with no still/command or codec discontinuity.
 * True emits its ROUTE and permits feeding it into existing codec state;
 * false leaves navigation unchanged and requires normal cell_end handling. */
bool rdvd_nav_continue(rdvd_nav_session_t *nav, rdvd_nav_action_t *action);
bool rdvd_nav_control(rdvd_nav_session_t *nav, enum rdvd_nav_control control,
                      unsigned value, uint64_t now);
/* Activated PCI command is borrowed for this call only. This executes one
 * instruction; it never stores the PCI/command pointer. */
bool rdvd_nav_button_command(rdvd_nav_session_t *nav, const uint8_t command[8],
                             uint64_t now);
void rdvd_nav_vobu_uops(rdvd_nav_session_t *nav, uint32_t mask);
/* Caller supplies the currently presented domain-relative NAV sector;
 * a later menu call can resume there rather than restarting the cell. */
bool rdvd_nav_position(rdvd_nav_session_t *nav, uint32_t sector);
/* Worker-owned title time search: commit a validated cell/VOBU target,
 * bypassing pre/cell commands and forcing a new decoder epoch. */
bool rdvd_nav_seek(rdvd_nav_session_t *nav, unsigned cell, uint32_t sector);
/* Borrowed view/registers expire on the next mutating session operation.
 * audio_kind is enum rdvd_packet_kind (NONE means no audio). */
const rdvd_nav_view_t *rdvd_nav_view(const rdvd_nav_session_t *nav);
const rdvd_vm_t *rdvd_nav_registers(const rdvd_nav_session_t *nav);
RETRO_END_DECLS
#endif
