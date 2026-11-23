/* Run-ahead's second instance and the save interface: the copy is told
 * it is the secondary instance, and its SET_SAVE_INTERFACE gets the
 * primary's answer without reaching the frontend's registry. The filter
 * and the hook are cut from runahead.c; save_items.c is the real one. */
/* The checks are asserts: keep them in every build. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>

#include "../../runloop.h"
#include "../../core_instance.h"
#include "../../gfx/video_screen_images.h"
#include "../../save_items.h"

static runloop_state_t runloop_st;
static unsigned primary_calls;

runloop_state_t *runloop_state_get_ptr(void)
{
   return &runloop_st;
}

/* Whose screen images the core's calls go to */
static unsigned images_caller = VIDEO_SCREEN_IMAGES_MAIN;
void video_screen_images_set_caller(unsigned owner)
{
   images_caller = owner;
}

bool runloop_environment_inst(unsigned slot, unsigned cmd, void *data)
{
   assert(images_caller == VIDEO_SCREEN_IMAGES_SECOND);
   (void)slot;
   (void)cmd;
   (void)data;
   primary_calls++;
   return true;
}

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

static settings_t settings;

settings_t *config_get_ptr(void)
{
   return &settings;
}

/* The hook passes the setting only in a build with compression */
#define HAVE_COMPRESSION 1
#include "runahead_secondary_env_fragment.c"

static unsigned char sram[16];
static unsigned char primary_ram[16];

/* What the primary's registration left. */
static const save_items_set_t *was_current;
static const struct retro_save_issue *was_issues;
static unsigned was_num_issues;

/* The primary registers a set with one finding, which retires save
 * RAM. */
static void register_primary(void)
{
   const save_items_state_t *st = save_items_state_get_ptr();
   struct save_items_paths p;
   struct retro_save_interface iface;
   struct retro_save_item item;
   struct retro_save_segment seg;

   memset(&p, 0, sizeof(p));
   p.core                               = "Primary";
   p.savefile                           = "/saves/Game.srm";
   p.savefile_dir                       = "/saves";
   p.save_root                          = "/saves";
   p.system_dir                         = "/bios";
   p.content                            = "/roms/Game.nes";
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = true;
   p.legacy_live[RETRO_MEMORY_RTC]      = true;
   seg.data = primary_ram;
   seg.size = sizeof(primary_ram);
   memset(&item, 0, sizeof(item));
   item.id            = "srm";
   item.path          = "srm";
   item.storage       = RETRO_SAVE_STORAGE_FRONTEND_BUFFER;
   item.segments      = &seg;
   item.num_segments  = 1;
   item.legacy_memory = RETRO_MEMORY_SAVE_RAM;
   item.write_timing  = RETRO_SAVE_WRITE_FRONTEND;
   memset(&iface, 0, sizeof(iface));
   iface.interface_version = 1;
   iface.num_items         = 1;
   iface.item_size         = sizeof(item);
   iface.items             = &item;
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();
   was_current    = st->current;
   was_issues     = st->issues;
   was_num_issues = st->num_issues;
   assert(was_current && was_issues && was_num_issues == 1);
}

/* The copy's calls left the primary's registration as it was. */
static void primary_unchanged(void)
{
   const save_items_state_t *st = save_items_state_get_ptr();
   assert(st->current == was_current && !st->previous);
   assert(st->issues == was_issues && st->num_issues == was_num_issues);
   assert(!st->refused && !st->dropped);
   assert(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
}

int main(void)
{
   struct retro_save_frontend_interface fi;
   struct retro_save_interface iface;
   struct retro_save_item item;
   struct retro_save_segment seg;

   register_primary();
   memset(&fi, 0, sizeof(fi));
   fi.interface_version = 1;
   fi.storage_kinds     =
      RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_FRONTEND_BUFFER);
   settings.uints.save_file_compression = SAVE_FILE_COMPRESSION_CORE;
   assert(runloop_environment_secondary_core_hook(
         RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE, &fi));
   assert(fi.instance == RETRO_SAVE_INSTANCE_SECONDARY);
   assert(fi.compression == RETRO_SAVE_COMPRESSION_CORE);
   assert(fi.interface_version == 1 && fi.get_path && fi.notify);
   assert(fi.storage_kinds
         == RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_FRONTEND_BUFFER));

   /* A probe, a later version and version 0, answered as for the
    * primary. */
   assert(runloop_environment_secondary_core_hook(
         RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE, NULL));
   fi.interface_version = 2;
   assert(runloop_environment_secondary_core_hook(
         RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE, &fi));
   assert(fi.interface_version == 1);
   fi.interface_version = 0;
   assert(!runloop_environment_secondary_core_hook(
         RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE, &fi));
   primary_unchanged();

   /* The copy's registration is accepted and stored nowhere: the
    * primary's set stays as it is. */
   seg.data = sram;
   seg.size = sizeof(sram);
   memset(&item, 0, sizeof(item));
   item.id            = "srm";
   item.path          = "srm";
   item.storage       = RETRO_SAVE_STORAGE_FRONTEND_BUFFER;
   item.segments      = &seg;
   item.num_segments  = 1;
   item.legacy_memory = RETRO_MEMORY_SAVE_RAM;
   memset(&iface, 0, sizeof(iface));
   iface.interface_version = 1;
   iface.num_items         = 1;
   iface.item_size         = sizeof(item);
   iface.items             = &item;
   assert(runloop_environment_secondary_core_hook(
         RETRO_ENVIRONMENT_SET_SAVE_INTERFACE, &iface));
   primary_unchanged();
   assert(primary_calls == 0);

   /* A set the primary would refuse gets the same answer, and still
    * changes nothing. */
   iface.interface_version = 0;
   assert(!runloop_environment_secondary_core_hook(
         RETRO_ENVIRONMENT_SET_SAVE_INTERFACE, &iface));
   iface.interface_version = 1;
   item.id                 = NULL;
   assert(!runloop_environment_secondary_core_hook(
         RETRO_ENVIRONMENT_SET_SAVE_INTERFACE, &iface));
   primary_unchanged();
   assert(primary_calls == 0);

   /* Anything else still reaches the frontend's handler. */
   assert(runloop_environment_secondary_core_hook(
         RETRO_ENVIRONMENT_GET_CAN_DUPE, NULL));
   assert(primary_calls == 1);

   save_items_clear();
   printf("runahead_secondary_env_test: OK\n");
   return 0;
}
