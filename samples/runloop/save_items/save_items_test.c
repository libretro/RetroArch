/* The save item registry: negotiation, validation, deep copy, matching
 * by id, naming, earlier names, file conflicts and legacy retirement.
 * save_items.c is linked as it is; the logger is captured. */
/* The checks are asserts: keep them in every build. */
#undef NDEBUG
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "../../../save_items.h"

/* save_items_header.c, built as C89 */
unsigned header_sum_values(void);
void header_fill_frontend(struct retro_save_frontend_interface *fi);
void header_fill_item(struct retro_save_item *item,
      const struct retro_save_segment *segments, unsigned num_segments);
void header_fill_interface(struct retro_save_interface *iface,
      const struct retro_save_item *items, unsigned num_items);
void header_fill_entry(struct retro_save_entry *entry,
      struct retro_save_icon *icon);

/* Lines logged since logs_clear(), with their level: L, W or E. */
static char logs[64][1024];
static char log_levels[64];
static unsigned num_logs;

static void log_line(char level, const char *fmt, va_list ap)
{
   if (num_logs >= 64)
      return;
   vsnprintf(logs[num_logs], sizeof(logs[0]), fmt, ap);
   log_levels[num_logs++] = level;
}

void RARCH_LOG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   log_line('L', fmt, ap);
   va_end(ap);
}

void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   log_line('W', fmt, ap);
   va_end(ap);
}

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   log_line('E', fmt, ap);
   va_end(ap);
}

static void logs_clear(void)
{
   num_logs = 0;
}

/* Lines at @level since logs_clear(). */
static unsigned logs_at(char level)
{
   unsigned i, n = 0;
   for (i = 0; i < num_logs; i++)
      if (log_levels[i] == level)
         n++;
   return n;
}

/* "[SRAM] @line\n" was logged at @level since logs_clear(), once. */
static bool logged_once(char level, const char *line)
{
   unsigned i, n = 0;
   char want[1024];
   snprintf(want, sizeof(want), "[SRAM] %s\n", line);
   for (i = 0; i < num_logs; i++)
      if (log_levels[i] == level && !strcmp(logs[i], want))
         n++;
   return n == 1;
}

static unsigned char wram[64];
static unsigned char iram[128];
static struct retro_save_segment segs[2];

static bool RETRO_CALLCONV test_legacy_load(unsigned item, unsigned index,
      const char *format, const void *buf, size_t len)
{
   (void)item;
   (void)index;
   (void)format;
   (void)buf;
   (void)len;
   return true;
}

static struct save_items_paths plain_paths(void)
{
   struct save_items_paths p;
   memset(&p, 0, sizeof(p));
   p.core                = "TestCore";
   p.savefile            = "/saves/Game.v1.2.srm";
   p.savefile_dir        = "/saves";
   p.save_root           = "/saves";
   p.state_root          = "/states";
   p.system_dir          = "/bios";
   p.content             = "/roms/nes/Game.v1.2.nes";
   p.savestate           = "/states/Game.v1.2.state";
   p.replay              = "/states/Game.v1.2.replay";
   p.disk_index          = "/saves/Game.v1.2.ldci";
   p.savefile_dir_is_dir = true;
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = true;
   p.legacy_live[RETRO_MEMORY_RTC]      = true;
   return p;
}

static struct retro_save_item item_named(const char *id)
{
   struct retro_save_item it;
   header_fill_item(&it, segs, 2);
   it.id = id;
   return it;
}

/* The .srm of plain_paths(), as an earlier name. */
static const char *const legacy_srm[] = { "srm", NULL };
/* Earlier names Windows would read without their last '.' or ' '. */
static const char *const dropped_ext[] = { "sav.", NULL };
static const char *const dropped_dir[] = { "old /x.sav", NULL };

/* An item no check finds anything in. */
static struct retro_save_item clean_item(const char *id)
{
   struct retro_save_item it = item_named(id);
   it.include      = NULL;
   it.exclude      = NULL;
   it.legacy_paths = NULL;
   return it;
}

static void iface_of(struct retro_save_interface *iface,
      const struct retro_save_item *items, unsigned n)
{
   header_fill_interface(iface, items, n);
}

static const save_items_set_t *cur(void)
{
   return save_items_state_get_ptr()->current;
}

static const save_items_set_t *prev(void)
{
   return save_items_state_get_ptr()->previous;
}

static void test_negotiate(void)
{
   struct retro_save_frontend_interface fi;

   assert(save_items_get_frontend_interface(NULL,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));

   header_fill_frontend(&fi);
   fi.interface_version = 0;
   assert(!save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));

   header_fill_frontend(&fi);
   fi.interface_version = 2;
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   assert(fi.interface_version == 1);
   assert(fi.compression == RETRO_SAVE_COMPRESSION_OFF);

   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_STANDARD));
   assert(fi.compression == RETRO_SAVE_COMPRESSION_STANDARD);
   assert(fi.interface_version == 1);
   assert(fi.instance == RETRO_SAVE_INSTANCE_PRIMARY);
   assert(fi.storage_kinds == SAVE_ITEMS_STORAGE_KINDS);
   assert(fi.storage_kinds == 0x7f);
   assert(fi.item_flags == SAVE_ITEMS_ITEM_FLAGS);
   assert(fi.item_flags == 0xfff);
   assert(fi.features == SAVE_ITEMS_FEATURES);
   assert(fi.features == RETRO_SAVE_FEATURE_LEGACY_LOAD);
   assert(fi.get_path && fi.notify);

   /* The frontend only clears bits. */
   header_fill_frontend(&fi);
   fi.storage_kinds = RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_CORE_FILE);
   fi.item_flags    = 0;
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_SECONDARY, RETRO_SAVE_COMPRESSION_OFF));
   assert(fi.storage_kinds
         == RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_CORE_FILE));
   assert(fi.item_flags == 0);
   assert(fi.instance == RETRO_SAVE_INSTANCE_SECONDARY);
}

/* Refused: nothing is current, and the set that was is previous,
 * dropped, until the end of the call. */
static void expect_refused(const struct retro_save_interface *iface)
{
   struct save_items_paths p = plain_paths();
   const save_items_set_t *before = cur();
   assert(!save_items_register(iface, &p));
   assert(!cur());
   assert(prev() == before);
   assert(save_items_state_get_ptr()->dropped == (before != NULL));
   save_items_drop_previous();
   assert(!prev() && !save_items_state_get_ptr()->dropped);
}

/* Registered, with item @i left out: no file, no retirement. */
static void expect_left_out(const struct retro_save_interface *iface,
      unsigned i)
{
   struct save_items_paths p = plain_paths();
   assert(save_items_register(iface, &p));
   assert(cur()->items[i].left_out && !cur()->items[i].path);
   assert(!save_items_frontend_owned(&cur()->items[i]));
   assert(cur()->items[i].item.legacy_memory == RETRO_SAVE_NO_LEGACY_MEMORY);
   assert(!save_items_take_refusal());
   save_items_drop_previous();
}

static void test_validation(void)
{
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct retro_save_segment bad[1];
   struct save_items_paths p = plain_paths();

   /* Twice, so a refusal has a previous set to leave alone too. */
   items[0] = item_named("base");
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(save_items_register(&iface, &p));
   assert(cur() && cur()->num_items == 1);
   assert(prev() && prev()->num_items == 1);

   expect_refused(NULL);

   iface_of(&iface, items, 1);
   iface.item_size = SAVE_ITEMS_ITEM_MIN_SIZE - 1;
   expect_refused(&iface);

   iface_of(&iface, NULL, 1);
   expect_refused(&iface);

   items[0] = item_named(NULL);
   iface_of(&iface, items, 1);
   expect_refused(&iface);

   items[0] = item_named("same");
   items[1] = item_named("same");
   iface_of(&iface, items, 2);
   expect_refused(&iface);

   items[0] = item_named("buf");
   items[0].segments = NULL;
   iface_of(&iface, items, 1);
   expect_left_out(&iface, 0);

   items[0] = item_named("buf");
   items[0].num_segments = 0;
   iface_of(&iface, items, 1);
   expect_left_out(&iface, 0);

   bad[0].data = NULL;
   bad[0].size = 16;
   items[0] = item_named("buf");
   items[0].segments     = bad;
   items[0].num_segments = 1;
   iface_of(&iface, items, 1);
   expect_left_out(&iface, 0);

   items[0] = item_named("blob");
   items[0].storage = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   iface_of(&iface, items, 1);
   iface.blob_save = NULL;
   expect_left_out(&iface, 0);

   items[0] = item_named("req");
   iface_of(&iface, items, 1);
   iface.get_result = NULL;
   expect_refused(&iface);

   /* Zero items is a set; a core file needs no callbacks. */
   iface_of(&iface, NULL, 0);
   assert(save_items_register(&iface, &p));
   assert(cur()->num_items == 0);
   items[0] = item_named("card");
   items[0].storage  = RETRO_SAVE_STORAGE_CORE_FILE;
   items[0].segments = NULL;
   iface_of(&iface, items, 1);
   iface.request    = NULL;
   iface.get_result = NULL;
   iface.blob_size  = NULL;
   iface.blob_save  = NULL;
   iface.blob_load  = NULL;
   assert(save_items_register(&iface, &p));
   save_items_clear();
   assert(!cur() && !prev());
}

static char *dup_str(const char *s)
{
   char *d = (char*)malloc(strlen(s) + 1);
   assert(d);
   strcpy(d, s);
   return d;
}

static void test_deep_copy(void)
{
   struct
   {
      struct retro_save_item item;
      uint64_t newer_member;
   } wide[2];
   struct retro_save_interface iface;
   struct retro_save_segment *heap_segs;
   const char **legacy;
   char *id;
   char *label;
   const struct retro_save_item *c;
   struct save_items_paths p = plain_paths();

   heap_segs = (struct retro_save_segment*)malloc(2 * sizeof(*heap_segs));
   legacy    = (const char**)malloc(3 * sizeof(*legacy));
   assert(heap_segs && legacy);
   heap_segs[0].data = wram;
   heap_segs[0].size = sizeof(wram);
   heap_segs[1].data = iram;
   heap_segs[1].size = sizeof(iram);
   legacy[0] = dup_str("sav");
   legacy[1] = dup_str("old");
   legacy[2] = NULL;
   id        = dup_str("wram");
   label     = dup_str("Battery RAM");

   /* A core built against a newer header: a wider stride. */
   memset(wide, 0xa5, sizeof(wide));
   header_fill_item(&wide[0].item, heap_segs, 2);
   wide[0].item.flags       |= RETRO_SAVE_FLAG_EXACT_SIZE
                             | RETRO_SAVE_FLAG_UNLOAD_WRITES;
   wide[0].item.id           = id;
   wide[0].item.label        = label;
   wide[0].item.legacy_paths = legacy;
   header_fill_item(&wide[1].item, segs, 2);
   wide[1].item.id           = "rtc";
   wide[1].item.storage      = RETRO_SAVE_STORAGE_CORE_FILE;
   wide[1].item.root         = RETRO_SAVE_ROOT_SYSTEM_DIR;
   wide[1].item.path         = "clock.bin";
   wide[1].item.legacy_memory = RETRO_MEMORY_RTC;
   header_fill_interface(&iface, &wide[0].item, 2);
   iface.item_size   = sizeof(wide[0]);
   iface.legacy_load = test_legacy_load;

   assert(save_items_register(&iface, &p));

   /* Everything the core owned may go now; only segment data stays.
    * Scribbled first, so a shallow copy fails without ASan too. */
   memset((void*)legacy[0], 'X', strlen(legacy[0]));
   memset((void*)legacy[1], 'X', strlen(legacy[1]));
   memset(id, 'X', strlen(id));
   memset(label, 'X', strlen(label));
   free((void*)legacy[0]);
   free((void*)legacy[1]);
   free((void*)legacy);
   free(id);
   free(label);
   memset(heap_segs, 0, 2 * sizeof(*heap_segs));
   free(heap_segs);
   memset(wide, 0, sizeof(wide));

   assert(cur()->num_items == 2);
   assert(cur()->iface.items == NULL);
   assert(cur()->iface.entries == &cur()->entries);
   assert(cur()->entries.list != NULL);
   assert(cur()->iface.request && cur()->iface.blob_load);
   assert(cur()->iface.legacy_load == test_legacy_load);
   assert(!strcmp(cur()->items[0].legacy[0], "/saves/Game.v1.2.sav"));
   assert(!strcmp(cur()->items[0].legacy[1], "/saves/Game.v1.2.old"));
   assert(!cur()->items[0].legacy[2]);
   assert(!strcmp(cur()->items[1].legacy[0], "/bios/old"));
   assert(!strcmp(cur()->items[1].legacy[1], "/bios/older"));

   c = &cur()->items[0].item;
   assert(!strcmp(c->id, "wram"));
   assert(!strcmp(c->label, "Battery RAM"));
   assert(!strcmp(c->group, "cart"));
   assert(!strcmp(c->scope_key, "us"));
   assert(!strcmp(c->game_key, "serial:SLUS-00594"));
   assert(!strcmp(c->path, "srm"));
   assert(!strcmp(c->format, "nes:wram+n163"));
   assert(!strcmp(c->base_hash, "sha1:00"));
   assert(!strcmp(c->legacy_paths[0], "sav"));
   assert(!strcmp(c->legacy_paths[1], "old"));
   assert(c->legacy_paths[2] == NULL);
   assert(!strcmp(c->include[0], "slot1") && !c->include[1]);
   assert(!strcmp(c->exclude[0], "cache") && !c->exclude[1]);
   assert(!strcmp(c->accepts[0], "nes:wram") && !c->accepts[1]);
   assert(c->num_segments == 2);
   assert(c->segments[0].data == wram);
   assert(c->segments[0].size == sizeof(wram));
   assert(c->segments[1].data == iram);
   assert(c->storage == RETRO_SAVE_STORAGE_FRONTEND_BUFFER);
   assert(c->legacy_memory == RETRO_MEMORY_SAVE_RAM);
   assert(c->write_timing == RETRO_SAVE_WRITE_FRONTEND);
   assert(c->flags
         == (SAVE_ITEMS_ITEM_FLAGS & ~RETRO_SAVE_FLAG_CORE_ENCODES));

   c = &cur()->items[1].item;
   assert(!strcmp(c->id, "rtc"));
   assert(c->legacy_memory == RETRO_MEMORY_RTC);
   assert(!strcmp(cur()->items[1].path, "/bios/clock.bin"));

   save_items_clear();
}

static void register_ids(const char *const *ids, unsigned n)
{
   unsigned i;
   struct retro_save_interface iface;
   struct retro_save_item items[4];
   struct save_items_paths p = plain_paths();
   for (i = 0; i < n; i++)
   {
      items[i]      = item_named(ids[i]);
      items[i].path = ids[i];
   }
   iface_of(&iface, items, n);
   assert(save_items_register(&iface, &p));
}

static void test_matching(void)
{
   static const char *const a[] = { "wram", "rtc", "card" };
   static const char *const b[] = { "card", "wram" };
   static const char *const c[] = { "x", "card", "wram", "y" };

   register_ids(a, 3);
   assert(!prev());
   assert(cur()->items[0].prev == SAVE_ITEMS_NONE);

   register_ids(b, 2);
   assert(cur()->num_items == 2);
   assert(cur()->items[0].prev == 2);
   assert(cur()->items[1].prev == 0);
   assert(prev() && prev()->num_items == 3);
   assert(prev()->items[0].next == 1);
   assert(prev()->items[1].next == SAVE_ITEMS_NONE);
   assert(prev()->items[2].next == 0);
   /* The replaced set's buffers are still there to be read. */
   assert(prev()->items[1].item.segments[0].data == wram);
   save_items_drop_previous();
   assert(!prev());

   register_ids(c, 4);
   assert(cur()->items[0].prev == SAVE_ITEMS_NONE);
   assert(cur()->items[1].prev == 0);
   assert(cur()->items[2].prev == 1);
   assert(cur()->items[3].prev == SAVE_ITEMS_NONE);

   /* A set nobody dropped goes with the next registration. */
   register_ids(a, 3);
   assert(prev()->num_items == 4);
   assert(prev()->items[0].next == SAVE_ITEMS_NONE);
   assert(prev()->items[2].next == 0);

   save_items_clear();
   assert(!cur() && !prev());
}

/* RetroArch's own naming for one subsystem memory, as
 * runloop_path_init_subsystem() writes it. */
static void subsystem_oracle(char *out, size_t len, const char *content,
      const char *savefile_dir, bool dir_is_dir, const char *ext)
{
   char savename[NAME_MAX_LENGTH];
   fill_pathname(savename, content, "", sizeof(savename));
   if (dir_is_dir)
   {
      strlcpy(out, savefile_dir, len);
      fill_pathname_dir(out, savename, ext, len);
   }
   else
      fill_pathname(out, savename, ext, len);
}

static const char *path_of(unsigned root, const char *path,
      unsigned content_index, const struct save_items_paths *p)
{
   static char buf[PATH_MAX_LENGTH];
   struct retro_save_frontend_interface fi;
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   size_t need;

   items[0]               = item_named("x");
   items[0].storage       = root == RETRO_SAVE_ROOT_CONTENT_FILE
      ? RETRO_SAVE_STORAGE_IN_CONTENT : RETRO_SAVE_STORAGE_CORE_FILE;
   items[0].root          = root;
   items[0].path          = path;
   items[0].content_index = content_index;
   /* At the .rtc name an item replaces RTC, or two would write it. */
   if (path && !strcmp(path, "rtc"))
      items[0].legacy_memory = RETRO_MEMORY_RTC;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, p));
   save_items_drop_previous();

   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   need = fi.get_path(0, NULL, 0);
   if (!need)
      return NULL;
   assert(fi.get_path(0, buf, sizeof(buf)) == need);
   assert(strlen(buf) == need);
   return buf;
}

static void test_naming(void)
{
   static char want[PATH_MAX_LENGTH];
   static char long_content[PATH_MAX_LENGTH];
   static char long_ext[NAME_MAX_LENGTH];
   char tiny[8];
   unsigned i, j;
   size_t _len;
   const char *got;
   struct retro_save_frontend_interface fi;
   struct save_items_paths p = plain_paths();
   struct subsystem_paths *subsystem;
   static const char *const exts[] = { ".srm", ".rtc", ".sav2" };

   /* Beside content 0's .srm, the way .rtc is named. */
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "srm", 0, &p),
         "/saves/Game.v1.2.srm"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "rtc", 0, &p),
         "/saves/Game.v1.2.rtc"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "srm2", 0, &p),
         "/saves/Game.v1.2.srm2"));
   assert(!path_of(RETRO_SAVE_ROOT_FRONTEND, "srm", 1, &p));
   assert(!path_of(RETRO_SAVE_ROOT_FRONTEND, NULL, 0, &p));
   /* An extension that would leave the save dir gets no name. */
   assert(!path_of(RETRO_SAVE_ROOT_FRONTEND, "srm/../../x", 0, &p));
   assert(!path_of(RETRO_SAVE_ROOT_FRONTEND, "/tmp/x", 0, &p));
   assert(!path_of(RETRO_SAVE_ROOT_FRONTEND, "srm\\x", 0, &p));
   assert(!path_of(RETRO_SAVE_ROOT_FRONTEND, "..", 0, &p));
   /* So does one too long to keep whole. */
   memset(long_ext, 'a', NAME_MAX_LENGTH - 2);
   long_ext[NAME_MAX_LENGTH - 2] = '\0';
   assert((got = path_of(RETRO_SAVE_ROOT_FRONTEND, long_ext, 0, &p)));
   assert(strlen(got) == strlen("/saves/Game.v1.2.") + NAME_MAX_LENGTH - 2);
   long_ext[NAME_MAX_LENGTH - 2] = 'a';
   long_ext[NAME_MAX_LENGTH - 1] = '\0';
   assert(!path_of(RETRO_SAVE_ROOT_FRONTEND, long_ext, 0, &p));

   /* A --save override is save RAM's name whatever it ends in. */
   p.savefile = "/elsewhere/mine.sav";
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "srm", 0, &p),
         "/elsewhere/mine.sav"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "rtc", 0, &p),
         "/elsewhere/mine.rtc"));
   p = plain_paths();

   /* Per content in a subsystem session, as save RAM is named there. */
   subsystem = NULL;
   assert(subsystem_paths_append(&subsystem, "/roms/gb/Pokemon Red.gb"));
   assert(subsystem_paths_append(&subsystem, "/roms/gb/Tetris.v1.1.gb"));
   p.subsystem = subsystem;
   for (j = 0; j < 2; j++)
   {
      p.savefile_dir_is_dir = j == 0;
      for (i = 0; i < 2; i++)
      {
         unsigned e;
         for (e = 0; e < 3; e++)
         {
            subsystem_oracle(want, sizeof(want), subsystem_path_at(subsystem, i),
                  p.savefile_dir, p.savefile_dir_is_dir, exts[e]);
            assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND,
                  exts[e] + 1, i, &p), want));
         }
      }
   }
   p.savefile_dir_is_dir = true;
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "srm", 1, &p),
         "/saves/Tetris.v1.1.srm"));
   p.savefile_dir_is_dir = false;
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "srm", 1, &p),
         "/roms/gb/Tetris.v1.srm"));
   assert(!path_of(RETRO_SAVE_ROOT_FRONTEND, "srm", 2, &p));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_CONTENT_DIR, "Tetris.sav", 1,
         &p), "/roms/gb/Tetris.sav"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_CONTENT_FILE, NULL, 1, &p),
         "/roms/gb/Tetris.v1.1.gb"));
   p.subsystem = NULL;
   free(subsystem);

   /* A long content name keeps the NAME_MAX_LENGTH stem runloop keeps. */
   _len = strlcpy(long_content, "/roms/gb/", sizeof(long_content));
   memset(long_content + _len, 'L', 2 * NAME_MAX_LENGTH);
   strlcpy(long_content + _len + 2 * NAME_MAX_LENGTH, ".gb",
         sizeof(long_content) - _len - 2 * NAME_MAX_LENGTH);
   subsystem = NULL;
   assert(subsystem_paths_append(&subsystem, long_content));
   p.subsystem           = subsystem;
   p.savefile_dir_is_dir = true;
   subsystem_oracle(want, sizeof(want), long_content, p.savefile_dir,
         true, ".srm");
   assert(strlen(want) == strlen("/saves/") + NAME_MAX_LENGTH - 1
         - strlen("/roms/gb/") + strlen(".srm"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "srm", 0, &p), want));
   p.savefile_dir_is_dir = false;
   subsystem_oracle(want, sizeof(want), long_content, p.savefile_dir,
         false, ".srm");
   assert(strlen(want) == NAME_MAX_LENGTH - 1 + strlen(".srm"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_FRONTEND, "srm", 0, &p), want));
   p.subsystem = NULL;
   free(subsystem);

   /* The other roots. */
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_SAVE_DIR, "core/card1.mcd", 0,
         &p), "/saves/core/card1.mcd"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_SYSTEM_DIR, "dc/vmu_a1.bin", 0,
         &p), "/bios/dc/vmu_a1.bin"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_SYSTEM_DIR, "/abs/vmu.bin", 0,
         &p), "/abs/vmu.bin"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_CONTENT_DIR, "Game.sav", 0, &p),
         "/roms/nes/Game.sav"));
   /* Content in a folder of an archive, or climbing out of it: the
    * archive's directory, as retro_game_info_ext::dir gives it. */
   p.content = "/roms/nes/pack.zip#sub/Game.nes";
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_CONTENT_DIR, "Game.sav", 0, &p),
         "/roms/nes/Game.sav"));
   p.content = "/roms/nes/pack.zip#a/../../../up/Game.nes";
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_CONTENT_DIR, "Game.sav", 0, &p),
         "/roms/nes/Game.sav"));
   p = plain_paths();
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_CONTENT_FILE, NULL, 0, &p),
         "/roms/nes/Game.v1.2.nes"));
   assert(!strcmp(path_of(RETRO_SAVE_ROOT_ABSOLUTE, "/ini/saves", 0, &p),
         "/ini/saves"));
   assert(!path_of(RETRO_SAVE_ROOT_ABSOLUTE, NULL, 0, &p));
   assert(!path_of(RETRO_SAVE_ROOT_CONTENT_FILE, NULL, 1, &p));
   assert(!path_of(RETRO_SAVE_ROOT_DUMMY, "x", 0, &p));
   p.system_dir = NULL;
   assert(!path_of(RETRO_SAVE_ROOT_SYSTEM_DIR, "dc/vmu_a1.bin", 0, &p));

   /* Truncated as strlcpy truncates; the length still says it all. */
   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   p = plain_paths();
   path_of(RETRO_SAVE_ROOT_SAVE_DIR, "core/card1.mcd", 0, &p);
   assert(fi.get_path(0, tiny, sizeof(tiny))
         == strlen("/saves/core/card1.mcd"));
   assert(!strcmp(tiny, "/saves/"));
   assert(fi.get_path(1, tiny, sizeof(tiny)) == 0);

   save_items_clear();
   assert(fi.get_path(0, tiny, sizeof(tiny)) == 0);
}

static void test_legacy(void)
{
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));

   items[0] = item_named("srm");
   items[1] = item_named("card");
   items[1].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].path          = "card";
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(!save_items_legacy_retired(RETRO_MEMORY_RTC));
   assert(!save_items_legacy_retired(RETRO_SAVE_NO_LEGACY_MEMORY));

   /* A subsystem memory type, and a core file retiring RTC. */
   items[0].legacy_memory = 0x101;
   items[0].path          = "s101";
   items[1].legacy_memory = RETRO_MEMORY_RTC;
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(save_items_legacy_retired(0x101));
   assert(save_items_legacy_retired(RETRO_MEMORY_RTC));

   save_items_clear();
   assert(!save_items_legacy_retired(RETRO_MEMORY_RTC));
}

static void test_legacy_load_feature(void)
{
   struct retro_save_frontend_interface fi;
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   /* Kept for the primary instance only. */
   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   assert(save_items_state_get_ptr()->features
         == RETRO_SAVE_FEATURE_LEGACY_LOAD);
   header_fill_frontend(&fi);
   fi.features = 0;
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_SECONDARY, RETRO_SAVE_COMPRESSION_OFF));
   assert(save_items_state_get_ptr()->features
         == RETRO_SAVE_FEATURE_LEGACY_LOAD);

   /* Called only with the bit negotiated and the callback set. */
   items[0] = item_named("srm");
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(!cur()->iface.legacy_load);
   assert(!save_items_can_legacy_load());
   iface.legacy_load = test_legacy_load;
   assert(save_items_register(&iface, &p));
   assert(save_items_can_legacy_load());
   header_fill_frontend(&fi);
   fi.features = 0;
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   assert(fi.features == 0);
   assert(!save_items_can_legacy_load());

   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   save_items_clear();
   assert(save_items_state_get_ptr()->features == 0);
   assert(!save_items_can_legacy_load());
}

static void test_legacy_names(void)
{
   static const char *const names[] = { "sav", "../x", "old", NULL };
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();
   const save_item_t *it;

   items[0] = item_named("srm");
   items[0].legacy_paths = names;
   items[1] = item_named("disk");
   items[1].storage      = RETRO_SAVE_STORAGE_IN_CONTENT;
   items[1].root         = RETRO_SAVE_ROOT_CONTENT_FILE;
   items[1].path         = NULL;
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));

   /* An unsafe name is left out; the content file has no earlier name. */
   it = &cur()->items[0];
   assert(!strcmp(it->legacy[0], "/saves/Game.v1.2.sav"));
   assert(!strcmp(it->legacy[1], "/saves/Game.v1.2.old"));
   assert(!it->legacy[2]);
   assert(!cur()->items[1].legacy);

   save_items_clear();
}

/* A registered set, which the refusal that follows ends. */
static void conflict_start(void)
{
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();
   save_items_clear();
   items[0] = item_named("srm");
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
}

/* Item @i alone is left out, for its file, and told once. */
static void expect_conflict(const struct retro_save_interface *iface,
      unsigned i, unsigned field)
{
   unsigned k, n = 0;
   const save_items_state_t *st = save_items_state_get_ptr();
   expect_left_out(iface, i);
   assert(!cur()->items[1 - i].left_out && cur()->items[1 - i].path);
   for (k = 0; k < st->num_issues; k++)
      if (st->issues[k].verdict == RETRO_SAVE_VERDICT_LEFT_OUT)
      {
         assert(st->issues[k].item == i && st->issues[k].field == field);
         n++;
      }
   assert(n == 1);
   assert(save_items_take_left_out());
   assert(!save_items_take_left_out());
   expect_left_out(iface, i);
   assert(!save_items_take_left_out());
}

static void test_conflict(void)
{
   static const char *const eep[]  = { "eep", NULL };
   static const char *const card[] = { "/abs/card.bin", NULL };
   static const char *const own[]  = { "/abs/a.bin", NULL };
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   /* Two frontend-owned items, one file. */
   conflict_start();
   items[0] = item_named("srm");
   items[1] = item_named("blob");
   items[1].storage = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   iface_of(&iface, items, 2);
   expect_conflict(&iface, 1, RETRO_SAVE_FIELD_PATH);

   /* The item that held the file keeps it, whatever its index. */
   conflict_start();
   items[1] = items[0];
   items[0] = item_named("blob");
   items[0].storage = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   iface_of(&iface, items, 2);
   expect_conflict(&iface, 0, RETRO_SAVE_FIELD_PATH);
   items[0] = items[1];

   /* A frontend-owned file that a core file names, in any case: the
    * core writes it. */
   conflict_start();
   items[1] = item_named("card");
   items[1].storage = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].root    = RETRO_SAVE_ROOT_SAVE_DIR;
   items[1].path    = "GAME.V1.2.SRM";
   iface_of(&iface, items, 2);
   expect_conflict(&iface, 0, RETRO_SAVE_FIELD_PATH);

   /* An item that only describes the file takes it from no other,
    * whatever its index. */
   {
      unsigned k;
      static const unsigned storage[] = { RETRO_SAVE_STORAGE_EXTERNAL,
         RETRO_SAVE_STORAGE_NOT_PERSISTED };
      for (k = 0; k < 4; k++)
      {
         unsigned d = k & 1;
         conflict_start();
         items[!d]        = item_named("srm");
         items[d]         = clean_item("told");
         items[d].storage       = storage[k >> 1];
         items[d].segments      = NULL;
         items[d].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
         iface_of(&iface, items, 2);
         expect_left_out(&iface, d);
         assert(!cur()->items[!d].left_out && cur()->items[!d].path);
         /* No save is lost, so none is told. */
         assert(!save_items_take_left_out());
      }
      items[0] = item_named("srm");
   }

   /* One file spelled two ways. */
   conflict_start();
   items[0] = item_named("a");
   items[0].root = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path = "/abs//x/./a.bin";
   items[1] = item_named("b");
   items[1].root = RETRO_SAVE_ROOT_ABSOLUTE;
   items[1].path = "/abs/x/a.bin/";
   iface_of(&iface, items, 2);
   expect_conflict(&iface, 1, RETRO_SAVE_FIELD_PATH);
   assert(!strcmp(cur()->items[0].path, "/abs/x/a.bin"));

   /* A frontend file inside a core folder. */
   conflict_start();
   items[1] = item_named("dir");
   items[1].storage = RETRO_SAVE_STORAGE_CORE_FOLDER;
   items[1].root    = RETRO_SAVE_ROOT_SAVE_DIR;
   items[1].path    = "card";
   items[1].include = NULL;
   items[1].exclude = NULL;
   items[0] = item_named("a");
   items[0].root = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path = "card/a.bin";
   iface_of(&iface, items, 2);
   expect_conflict(&iface, 0, RETRO_SAVE_FIELD_PATH);
   /* Nearest valid: a sibling folder. */
   items[0].path = "cards/a.bin";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(!cur()->items[0].left_out && cur()->items[0].path);

   /* An earlier name that is another item's file. */
   conflict_start();
   items[0] = item_named("srm");
   items[0].legacy_paths = eep;
   items[1] = item_named("eep");
   items[1].path = "eep";
   iface_of(&iface, items, 2);
   expect_conflict(&iface, 0, RETRO_SAVE_FIELD_LEGACY_PATHS);

   conflict_start();
   items[0] = item_named("a");
   items[0].root         = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path         = "/abs/a.bin";
   items[0].legacy_paths = card;
   items[1] = item_named("card");
   items[1].storage = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].root    = RETRO_SAVE_ROOT_ABSOLUTE;
   items[1].path    = "/abs/card.bin";
   iface_of(&iface, items, 2);
   expect_conflict(&iface, 0, RETRO_SAVE_FIELD_LEGACY_PATHS);

   /* Not conflicts: two descriptions of one core file, an item's own
    * file among its earlier names, a shared earlier name. */
   conflict_start();
   items[0] = item_named("card1");
   items[0].storage = RETRO_SAVE_STORAGE_CORE_FILE;
   items[0].root    = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path    = "/abs/card.bin";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   items[0] = item_named("a");
   items[0].root         = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path         = "/abs/a.bin";
   items[0].legacy_paths = own;
   items[1] = item_named("b");
   items[1].path = "b";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(!save_items_take_refusal());

   /* A refusal for another reason is reported too, once. */
   items[1].id = "a";
   iface_of(&iface, items, 2);
   expect_refused(&iface);
   assert(save_items_take_refusal());
   assert(!save_items_take_refusal());

   save_items_clear();
}

/* A refusal ends the current set; what it retired stays retired until
 * the content unloads, whatever later sets name. */
static void test_dropped(void)
{
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   save_items_clear();
   items[0] = item_named("srm");
   items[0].legacy_paths  = NULL;
   items[1] = item_named("rtc");
   items[1].path          = "rtc";
   items[1].legacy_paths  = NULL;
   items[1].legacy_memory = RETRO_MEMORY_RTC;
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();

   /* Refused for a duplicate id: the set ends, and the memories it
    * retired go back to the frontend's own saving. */
   items[1].id = "srm";
   iface_of(&iface, items, 2);
   expect_refused(&iface);
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(!save_items_legacy_retired(RETRO_MEMORY_RTC));
   assert(!save_items_legacy_retired(RETRO_SAVE_NO_LEGACY_MEMORY));
   assert(save_items_state_get_ptr()->num_retired == 0);

   /* Refused again with nothing current: nothing more to end. */
   expect_refused(&iface);
   assert(save_items_state_get_ptr()->num_retired == 0);

   /* A later set starts anew and retires only what it names. */
   items[0].legacy_memory = 0x101;
   items[0].path          = "srm2";
   items[1].id            = "eep";
   items[1].path          = "eep";
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(!prev() && !save_items_state_get_ptr()->dropped);
   assert(cur()->items[0].prev == SAVE_ITEMS_NONE);
   assert(save_items_legacy_retired(0x101));
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(!save_items_legacy_retired(RETRO_MEMORY_RTC));

   /* At the .srm name it is left out: save RAM is the frontend's again,
    * and the core reports it. */
   save_items_drop_previous();
   items[0].path = "srm";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].left_out);
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   save_items_drop_previous();

   /* What an item a later set left out kept retired goes back too. */
   save_items_clear();
   items[0] = item_named("srm");
   items[0].legacy_paths = NULL;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();
   items[0].root = 6;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();
   assert(cur()->items[0].left_out);
   assert(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(save_items_state_get_ptr()->num_retired == 1);
   items[1] = items[0];
   iface_of(&iface, items, 2);
   expect_refused(&iface);
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(save_items_state_get_ptr()->num_retired == 0);

   save_items_clear();
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(!save_items_legacy_retired(RETRO_MEMORY_RTC));
   assert(!save_items_state_get_ptr()->retired);
   assert(save_items_state_get_ptr()->num_retired == 0);
}

static save_item_t held_item(const char *id, const char *format,
      unsigned num_segments, unsigned storage)
{
   save_item_t it;
   memset(&it, 0, sizeof(it));
   it.item              = item_named(id);
   it.item.format       = format;
   it.item.num_segments = num_segments;
   it.item.storage      = storage;
   return it;
}

/* The type a file holds against the item that takes it, and what the
 * file holds after an item of the same type took it. */
static void test_held_type(void)
{
   enum
   {
      BUF  = RETRO_SAVE_STORAGE_FRONTEND_BUFFER,
      BLOB = RETRO_SAVE_STORAGE_FRONTEND_BLOB
   };
   static const struct
   {
      const char *id;
      const char *format;
      unsigned num;
      unsigned storage;
      const char *now_id;
      const char *now_format;
      unsigned now_num;
      unsigned now_storage;
      bool other;
   } cases[] = {
      /* Another storage kind */
      { "a", "core:a",      2, BUF, "a", "core:a",      2, BLOB, true  },
      /* Both tagged, neither an extension of the other */
      { "a", "core:a",      2, BUF, "a", "core:b",      2, BUF,  true  },
      { "a", "core:a",      2, BUF, "b", "core:b",      2, BUF,  true  },
      { "a", "core:a+card", 2, BUF, "a", "core:a+rtc",  2, BUF,  true  },
      /* A moved id keeping the file the same way */
      { "a", "core:a",      2, BUF, "b", "core:a",      2, BUF,  false },
      { "a", NULL,          2, BUF, "b", "core:a",      2, BUF,  false },
      { "a", "core:a",      2, BUF, "b", NULL,          2, BUF,  false },
      /* Another id, another tag or size */
      { "a", "core:a",      2, BUF, "b", "core:a+card", 2, BUF,  true  },
      { "a", "core:a",      2, BUF, "b", "core:a",      1, BUF,  true  },
      { "a", NULL,          2, BUF, "b", NULL,          1, BUF,  true  },
      /* The same id appending or cutting */
      { "a", "core:a",      1, BUF, "a", "core:a+card", 2, BUF,  false },
      { "a", "core:a+card", 2, BUF, "a", "core:a",      1, BUF,  false },
      /* The same id and tag: one layout, one size */
      { "a", "core:a",      2, BUF, "a", "core:a",      2, BUF,  false },
      { "a", "core:a",      2, BUF, "a", "core:a",      1, BUF,  true  },
      /* The same id, either untagged */
      { "a", NULL,          2, BUF, "a", NULL,          1, BUF,  false },
      { "a", "core:a",      2, BUF, "a", NULL,          1, BUF,  false },
      { "a", NULL,          2, BUF, "a", "core:a",      1, BUF,  false }
   };
   unsigned i;
   size_t one, two;
   save_item_t it;
   save_items_held_t held;

   memset(&held, 0, sizeof(held));
   it = held_item("a", "core:a", 2, BUF);
   assert(!save_items_held_other(&held, &it));

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      it = held_item(cases[i].id, cases[i].format, cases[i].num,
            cases[i].storage);
      save_items_held_set(&held, &it);
      it = held_item(cases[i].now_id, cases[i].now_format, cases[i].now_num,
            cases[i].now_storage);
      assert(save_items_held_other(&held, &it) == cases[i].other);
      save_items_held_free(&held);
   }

   it = held_item("a", NULL, 1, BUF);
   save_items_held_follow(&held, &it);
   assert(held.known && !held.format);
   one = held.size;
   save_items_held_free(&held);
   it = held_item("a", NULL, 2, BUF);
   save_items_held_set(&held, &it);
   two = held.size;
   assert(one < two);

   /* Untagged, the size follows the item */
   it = held_item("a", NULL, 1, BUF);
   save_items_held_follow(&held, &it);
   assert(!held.format && held.size == one);
   save_items_held_free(&held);

   /* An untagged item leaves the tag and its size */
   it = held_item("a", "core:a", 2, BUF);
   save_items_held_set(&held, &it);
   it = held_item("a", NULL, 1, BUF);
   save_items_held_follow(&held, &it);
   assert(!strcmp(held.format, "core:a") && held.size == two);
   save_items_held_free(&held);

   /* An append takes the longer tag and size */
   it = held_item("a", "core:a", 1, BUF);
   save_items_held_set(&held, &it);
   it = held_item("a", "core:a+card", 2, BUF);
   save_items_held_follow(&held, &it);
   assert(!strcmp(held.format, "core:a+card") && held.size == two);
   save_items_held_free(&held);

   /* The shortest cut decides what a memory appended after it loads */
   it = held_item("a", "core:a+b+c", 2, BUF);
   save_items_held_set(&held, &it);
   it = held_item("a", "core:a", 1, BUF);
   save_items_held_cut(&held, &it);
   it = held_item("a", "core:a+b", 2, BUF);
   save_items_held_cut(&held, &it);
   it = held_item("a", "core:a+rtc", 2, BUF);
   assert(save_items_held_kept(&held, &it) == one);
   it = held_item("a", "core:b+rtc", 2, BUF);
   assert(!save_items_held_kept(&held, &it));
   it = held_item("a", "core:a+b+c", 2, BUF);
   assert(!save_items_held_kept(&held, &it));
   save_items_held_free(&held);

   /* A cut leaves its bytes in the file, and so the longer tag */
   it = held_item("a", "core:a+card", 2, BUF);
   save_items_held_set(&held, &it);
   it = held_item("a", "core:a", 1, BUF);
   save_items_held_follow(&held, &it);
   assert(!strcmp(held.format, "core:a+card") && held.size == two);

   /* Unless the item gives them up */
   it.item.flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
   save_items_held_follow(&held, &it);
   assert(!strcmp(held.format, "core:a") && held.size == one);
   save_items_held_free(&held);
}

/* A new id at the file of a replaced item whose id is gone, kept the
 * same way, is linked to it as a kept id is (a Transfer Pak cart moving
 * port); another tag or size at that file is not linked. */
static void test_port_move(void)
{
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   save_items_clear();
   items[0]              = item_named("tpak1");
   items[0].legacy_paths = NULL;
   items[0].root         = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path         = "/abs/cart.sav";
   items[0].format       = "gb:sram";
   items[0].port         = 1;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));

   /* The cart moves to port 2: linked. */
   items[0].id   = "tpak2";
   items[0].port = 2;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == 0 && prev()->items[0].next == 0);

   /* Another tag at that file: not linked. */
   items[0].id     = "tpak1";
   items[0].format = "gb:rtc";
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == SAVE_ITEMS_NONE);
   assert(prev()->items[0].next == SAVE_ITEMS_NONE);

   /* The same tag at another size: not linked. */
   items[0].id           = "tpak2";
   items[0].num_segments = 1;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == SAVE_ITEMS_NONE);

   /* Untagged, the same size: linked. */
   items[0].id     = "tpak1";
   items[0].format = NULL;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == 0);

   /* A new id at a new file: not linked. */
   items[0].id   = "tpak2";
   items[0].path = "/abs/other.sav";
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == SAVE_ITEMS_NONE);

   /* The id is kept at another file: a kept id wins, so the new id at
    * its old file is not linked. */
   items[1]      = items[0];
   items[0].path = "/abs/x.sav";
   items[1].id   = "tpak1";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == 0);
   assert(cur()->items[1].prev == SAVE_ITEMS_NONE);

   /* After a refusal nothing is replaced, so nothing is linked. */
   items[1].id = "tpak2";
   iface_of(&iface, items, 2);
   expect_refused(&iface);
   items[1].id = "tpak1";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == SAVE_ITEMS_NONE);
   assert(cur()->items[1].prev == SAVE_ITEMS_NONE);

   save_items_clear();
}

/* A kept id stays linked wherever it moves; at its own file a format
 * changed other than by appending or cutting is logged. */
static void test_kept_move(void)
{
   unsigned i;
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   save_items_clear();
   items[0]              = item_named("cart");
   items[0].legacy_paths = NULL;
   items[0].root         = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path         = "/abs/cart.sav";
   items[0].format       = "gb:sram";
   items[1]              = items[0];
   items[1].id           = "rtc";
   items[1].path         = "/abs/rtc.sav";
   items[1].format       = "gb:rtc";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));

   /* The cart moves onto the file of the gone rtc. */
   items[0].path = "/abs/rtc.sav";
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == 0);

   /* It moves back, to a file no item had; the rtc comes back new. */
   items[0].path = "/abs/cart.sav";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));

   /* Two kept ids swap files of different types. */
   items[0].path = "/abs/rtc.sav";
   items[1].path = "/abs/cart.sav";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == 0 && cur()->items[1].prev == 1);

   /* Kept at their own files, a format grown by "+<memory>": no
    * finding. */
   items[0].format = "gb:sram+rtc";
   items[1].format = "gb:rtc";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   for (i = 0; i < save_items_state_get_ptr()->num_issues; i++)
      assert(save_items_state_get_ptr()->issues[i].field
            != RETRO_SAVE_FIELD_FORMAT);

   /* Any other format change there is a new layout: logged. */
   items[0].format = "gb:rtc";
   items[1].format = "gb:sram";
   iface_of(&iface, items, 2);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(logged_once('W', "TestCore: save item 0 \"cart\" (\"Battery "
         "RAM\"): format = \"gb:rtc\": it was \"gb:sram+rtc\" at this file, and a layout "
         "changes only by a trailing \"+<memory>\"; a copy of the file is "
         "kept. See libretro.h, SET_SAVE_INTERFACE, \"Layout changes\". "
         "Ignored."));
   for (i = 0; i < save_items_state_get_ptr()->num_issues; i++)
      if (save_items_state_get_ptr()->issues[i].field
            == RETRO_SAVE_FIELD_FORMAT)
         break;
   assert(i < save_items_state_get_ptr()->num_issues);
   assert(save_items_state_get_ptr()->issues[i].item == 0);

   /* Swapping files kept the same way: linked. */
   items[0].path   = "/abs/cart.sav";
   items[0].format = "gb:sram";
   items[1].path   = "/abs/rtc.sav";
   items[1].format = "gb:rtc";
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(cur()->items[0].prev == 0 && cur()->items[1].prev == 1);

   save_items_clear();
}

static void test_header(void)
{
   struct retro_save_entry entry;
   struct retro_save_icon icon;
   header_fill_entry(&entry, &icon);
   assert(entry.num_files == 1 && icon.frames == 1);
   assert(header_sum_values() == 1035);
}


/* A fresh content load with @n items, checked: @ok whether it
 * registered, then exactly one finding, (@item, @field, @verdict), and
 * its line logged once at its level as "[SRAM] TestCore: @line". */
static void expect_finding(struct retro_save_interface *iface, bool ok,
      unsigned item, unsigned field, unsigned verdict, const char *line)
{
   char text[1024];
   struct save_items_paths p = plain_paths();
   const save_items_state_t *st = save_items_state_get_ptr();
   save_items_clear();
   logs_clear();
   assert(save_items_register(iface, &p) == ok);
   snprintf(text, sizeof(text), "TestCore: %s", line);
   assert(st->num_issues == 1);
   assert(st->issues[0].item == item);
   assert(st->issues[0].field == field);
   assert(st->issues[0].verdict == verdict);
   assert(!strcmp(st->issues[0].text, text));
   assert(logged_once(verdict == RETRO_SAVE_VERDICT_IGNORED ? 'W' : 'E',
         text));
   assert(logs_at('W') + logs_at('E') == 1);
   if (verdict == RETRO_SAVE_VERDICT_LEFT_OUT)
   {
      assert(cur()->items[item].left_out && !cur()->items[item].path);
      assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM)
            || item != 0);
   }
   save_items_drop_previous();
}

#define WHO "save item 0 \"x\" (\"Battery RAM\"): "
#define LEFT " Item left out; it is not saved."
#define LEFT_CORE " Item left out; the frontend makes no copies or backups " \
   "of it."

/* One case per rule, the nearest valid case first. */
static void test_rules(void)
{
   char line[512];
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct retro_save_segment bad[1];
   struct retro_save_segment zero_segs[2];
   struct save_items_paths p = plain_paths();

   items[0] = clean_item("x");
   iface_of(&iface, items, 1);
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   assert(logs_at('W') == 0 && logs_at('E') == 0);
   assert(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));

   /* Refused. */
   iface_of(&iface, items, 1);
   iface.interface_version = 0;
   expect_finding(&iface, false, RETRO_SAVE_ISSUE_NO_ITEM,
         RETRO_SAVE_FIELD_INTERFACE_VERSION, RETRO_SAVE_VERDICT_REFUSED,
         "save registration: interface_version = 0: it is the version the "
         "core was built for, 1 or more. See libretro.h, "
         "retro_save_interface::interface_version. Registration refused.");
   iface_of(&iface, items, 1);
   iface.num_items = SAVE_ITEMS_MAX_ITEMS + 1;
   expect_finding(&iface, false, RETRO_SAVE_ISSUE_NO_ITEM,
         RETRO_SAVE_FIELD_NUM_ITEMS, RETRO_SAVE_VERDICT_REFUSED,
         "save registration: num_items = 4097: more than 4096 items is "
         "taken as garbage. See libretro.h, retro_save_interface::"
         "num_items. Registration refused.");
   iface_of(&iface, items, 1);
   iface.item_size = SAVE_ITEMS_ITEM_MAX_SIZE + 1;
   snprintf(line, sizeof(line), "save registration: item_size = 4097: it "
         "is sizeof(struct retro_save_item) in the core's build, %lu or "
         "more and at most 4096. See libretro.h, retro_save_interface::"
         "item_size. Registration refused.",
         (unsigned long)SAVE_ITEMS_ITEM_MIN_SIZE);
   expect_finding(&iface, false, RETRO_SAVE_ISSUE_NO_ITEM,
         RETRO_SAVE_FIELD_ITEM_SIZE, RETRO_SAVE_VERDICT_REFUSED, line);
   iface_of(&iface, items, 1);
   iface.get_result = NULL;
   expect_finding(&iface, false, RETRO_SAVE_ISSUE_NO_ITEM,
         RETRO_SAVE_FIELD_GET_RESULT, RETRO_SAVE_VERDICT_REFUSED,
         "save registration: get_result = NULL: it is required with "
         "request. See libretro.h, retro_save_interface::get_result. "
         "Registration refused.");
   items[1] = clean_item("x");
   items[1].path          = "sav";
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 2);
   expect_finding(&iface, false, 1, RETRO_SAVE_FIELD_ID,
         RETRO_SAVE_VERDICT_REFUSED, "save item 1 \"x\" (\"Battery RAM\"): "
         "id = \"x\": item 0 has it too, and a frontend matches items by "
         "id. See libretro.h, retro_save_item::id. Registration refused.");

   /* Left out. */
   items[0].storage = 7;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_STORAGE,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "storage = 7: not an enum "
         "retro_save_storage value. See libretro.h, retro_save_item::"
         "storage." LEFT);
   items[0] = clean_item("x");
   items[0].segments = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_SEGMENTS,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "segments = NULL: a "
         "FRONTEND_BUFFER item needs at least one segment. See libretro.h, "
         "retro_save_item::segments." LEFT);
   bad[0].data = NULL;
   bad[0].size = 16;
   items[0] = clean_item("x");
   items[0].segments     = bad;
   items[0].num_segments = 1;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_SEGMENTS,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "segments = segment 0 data "
         "NULL: a segment of 16 bytes needs its memory. See libretro.h, "
         "retro_save_item::segments." LEFT);
   zero_segs[0].data = NULL;
   zero_segs[0].size = 0;
   zero_segs[1].data = NULL;
   zero_segs[1].size = 0;
   items[0] = clean_item("x");
   items[0].segments     = zero_segs;
   items[0].num_segments = 2;
   iface_of(&iface, items, 1);
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   assert(logs_at('W') == 0 && logs_at('E') == 0);
   assert(!cur()->items[0].left_out);
   assert(!strcmp(cur()->items[0].path, "/saves/Game.v1.2.srm"));
   assert(save_items_frontend_owned(&cur()->items[0]));
   assert(cur()->items[0].item.num_segments == 2);
   assert(save_items_size(cur(), 0) == 0);
   items[0] = clean_item("x");
   items[0].storage  = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   items[0].segments = NULL;
   iface_of(&iface, items, 1);
   iface.blob_save = NULL;
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_BLOB_SAVE,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "blob_save = NULL: a "
         "FRONTEND_BLOB item needs blob_size, blob_save and blob_load. See "
         "libretro.h, struct retro_save_interface." LEFT);
   items[0] = clean_item("x");
   items[0].root = 6;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = 6: not an enum "
         "retro_save_root value. See libretro.h, retro_save_item::root."
         LEFT);
   items[0] = clean_item("x");
   items[0].path = ".srm";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \".srm\": under "
         "ROOT_FRONTEND it is the extension without a dot (\"srm\"). See "
         "libretro.h, retro_save_item::path." LEFT);
   /* "Game.srm." would be the .srm on Windows. */
   items[0].path = "srm.";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"srm.\": under "
         "ROOT_FRONTEND it is an extension that does not end in '.', which "
         "Windows drops. See libretro.h, retro_save_item::path." LEFT);
   items[0].path = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = NULL: under "
         "ROOT_FRONTEND it is the extension. See libretro.h, "
         "retro_save_item::path." LEFT);
   items[0].path = "../x";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"../x\": under "
         "ROOT_FRONTEND it is an extension of letters, digits, '_', '-' "
         "and '.'. See libretro.h, retro_save_item::path." LEFT);
   /* Windows drops a part's last '.' or ' ', so "slot1 " would be
    * "slot1" there; the frontend's own folders may end in one. */
   items[0] = clean_item("x");
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = "./slot1/../x.sav";
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 1);
   save_items_clear();
   p.savefile_dir = "/Games Inc./saves";
   p.save_root    = "/Games Inc./saves";
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   assert(!strcmp(cur()->items[0].path, "/Games Inc./saves/x.sav"));
   p = plain_paths();
   items[0].root = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path = "/Games Inc./x.sav";
   iface_of(&iface, items, 1);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   /* A device, as a console's core names one */
   items[0].path = "sd:/saves/x.sav";
   iface_of(&iface, items, 1);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   /* Relative: under whatever folder RetroArch was started in */
   items[0].path = "saves/x.sav";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"saves/x.sav\": under "
         "ROOT_ABSOLUTE it is an absolute path. See libretro.h, "
         "retro_save_item::path." LEFT);
   items[0].path = "x.sav";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"x.sav\": under "
         "ROOT_ABSOLUTE it is an absolute path. See libretro.h, "
         "retro_save_item::path." LEFT);
   items[0].path = "/Games Inc./x.sav";
   items[0].root = RETRO_SAVE_ROOT_SYSTEM_DIR;
   iface_of(&iface, items, 1);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   items[0].root = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path = "slot1 /x.sav";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"slot1 /x.sav\": no part "
         "of it ends in '.' or ' ', which Windows drops. See libretro.h, "
         "retro_save_item::path." LEFT);
   items[0].root = RETRO_SAVE_ROOT_SYSTEM_DIR;
   items[0].path = "card.";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"card.\": no part of it "
         "ends in '.' or ' ', which Windows drops. See libretro.h, "
         "retro_save_item::path." LEFT);
   items[0].path = "dc/.../vmu.bin";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"dc/.../vmu.bin\": no "
         "part of it ends in '.' or ' ', which Windows drops. See "
         "libretro.h, retro_save_item::path." LEFT);
   items[0].root = RETRO_SAVE_ROOT_CONTENT_DIR;
   items[0].path = "Data .\\x.sav";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"Data .\\x.sav\": no "
         "part of it ends in '.' or ' ', which Windows drops. See "
         "libretro.h, retro_save_item::path." LEFT);
   items[0] = clean_item("x");
   items[0].legacy_paths = dropped_ext;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_LEGACY_PATHS,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "legacy_paths = \"sav.\": no "
         "part of it ends in '.' or ' ', which Windows drops. See "
         "libretro.h, retro_save_item::legacy_paths." LEFT);
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = "x.sav";
   items[0].legacy_paths  = dropped_dir;
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_LEGACY_PATHS,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "legacy_paths = \"old /x.sav\": "
         "no part of it ends in '.' or ' ', which Windows drops. See "
         "libretro.h, retro_save_item::legacy_paths." LEFT);
   items[0] = clean_item("x");
   items[0].root = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = NULL: this root needs a "
         "path. See libretro.h, retro_save_item::path." LEFT);
   items[0] = clean_item("x");
   items[0].content_index = 1;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_CONTENT_INDEX,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "content_index = 1: no content "
         "is loaded at that index. See libretro.h, retro_save_item::"
         "content_index." LEFT);

   /* The game file: never a frontend-owned item's. */
   items[0] = clean_item("x");
   items[0].root = RETRO_SAVE_ROOT_CONTENT_FILE;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = ROOT_CONTENT_FILE: a "
         "frontend-owned item there would be written over the content "
         "file. See libretro.h, retro_save_item::root." LEFT);
   items[0].storage  = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   items[0].segments = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = ROOT_CONTENT_FILE: a "
         "frontend-owned item there would be written over the content "
         "file. See libretro.h, retro_save_item::root." LEFT);
   items[0] = clean_item("x");
   items[0].root = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path = "/roms/nes/Game.v1.2.nes";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"/roms/nes/Game.v1.2."
         "nes\": it is the content file, which a frontend never writes. "
         "See libretro.h, SET_SAVE_INTERFACE, \"In content\"." LEFT);
   /* Nearest valid: in content, described only. */
   items[0] = clean_item("x");
   items[0].storage       = RETRO_SAVE_STORAGE_IN_CONTENT;
   items[0].root          = RETRO_SAVE_ROOT_CONTENT_FILE;
   items[0].segments      = NULL;
   items[0].flags         = 0;
   items[0].base_hash     = NULL;
   items[0].write_timing  = RETRO_SAVE_WRITE_UNKNOWN;
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 1);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   assert(!strcmp(cur()->items[0].path, "/roms/nes/Game.v1.2.nes"));
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = "x.srm";
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = 1: an IN_CONTENT item "
         "uses ROOT_CONTENT_FILE. See libretro.h, SET_SAVE_INTERFACE, "
         "\"In content\"." LEFT_CORE);
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = 1: an IN_CONTENT item "
         "uses ROOT_CONTENT_FILE. See libretro.h, SET_SAVE_INTERFACE, "
         "\"In content\"." LEFT_CORE);
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = "backups/x.srm";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = 1: an IN_CONTENT item "
         "uses ROOT_CONTENT_FILE. See libretro.h, SET_SAVE_INTERFACE, "
         "\"In content\"." LEFT_CORE);
   items[0].root          = RETRO_SAVE_ROOT_FRONTEND;
   items[0].path          = "srm";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = 0: an IN_CONTENT item "
         "uses ROOT_CONTENT_FILE. See libretro.h, SET_SAVE_INTERFACE, "
         "\"In content\"." LEFT_CORE);
   items[0].root          = 6;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = 6: not an enum "
         "retro_save_root value. See libretro.h, retro_save_item::root."
         LEFT_CORE);
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = "Game.v1.2.srm";
   items[1]               = clean_item("y");
   iface_of(&iface, items, 2);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 1);
   assert(save_items_state_get_ptr()->issues[0].item == 0);
   assert(save_items_state_get_ptr()->issues[0].field
         == RETRO_SAVE_FIELD_ROOT);
   assert(save_items_state_get_ptr()->issues[0].verdict
         == RETRO_SAVE_VERDICT_LEFT_OUT);
   assert(cur()->items[0].left_out && !cur()->items[0].path);
   assert(!cur()->items[1].left_out);
   assert(!strcmp(cur()->items[1].path, "/saves/Game.v1.2.srm"));
   items[0].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
   items[0].root          = RETRO_SAVE_ROOT_CONTENT_FILE;
   items[0].path          = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = ROOT_CONTENT_FILE: it is "
         "for RETRO_SAVE_STORAGE_IN_CONTENT only. See libretro.h, "
         "retro_save_item::root." LEFT_CORE);
   items[0].storage       = RETRO_SAVE_STORAGE_CORE_FOLDER;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = ROOT_CONTENT_FILE: it is "
         "for RETRO_SAVE_STORAGE_IN_CONTENT only. See libretro.h, "
         "retro_save_item::root." LEFT_CORE);

   /* Ignored. */
   items[0] = clean_item("x");
   items[0].label = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_LABEL,
         RETRO_SAVE_VERDICT_IGNORED, "save item 0 \"x\": label = NULL: it "
         "is the name the user sees. See libretro.h, retro_save_item::"
         "label. Ignored.");
   items[0] = clean_item("x");
   items[0].scope = 9;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_SCOPE,
         RETRO_SAVE_VERDICT_IGNORED, WHO "scope = 9: not an enum "
         "retro_save_scope value; read as UNKNOWN. See libretro.h, "
         "retro_save_item::scope. Ignored.");
   assert(cur()->items[0].item.scope == RETRO_SAVE_SCOPE_UNKNOWN);
   /* Without FOREIGN, another game's save would be named as this
    * content's. */
   items[0] = clean_item("x");
   items[0].scope = RETRO_SAVE_SCOPE_OTHER_CONTENT;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_SCOPE,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "scope = 6: OTHER_CONTENT needs "
         "RETRO_SAVE_FEATURE_FOREIGN negotiated. See libretro.h, "
         "RETRO_SAVE_FEATURE_FOREIGN." LEFT);
   items[0] = clean_item("x");
   items[0].role = 9;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROLE,
         RETRO_SAVE_VERDICT_IGNORED, WHO "role = 9: not an enum "
         "retro_save_role value; read as UNKNOWN. See libretro.h, "
         "retro_save_item::role. Ignored.");
   assert(cur()->items[0].item.role == RETRO_SAVE_ROLE_UNKNOWN);
   assert(!cur()->items[0].left_out);
   assert(!strcmp(cur()->items[0].path, "/saves/Game.v1.2.srm"));
   assert(save_items_frontend_owned(&cur()->items[0]));
   items[0] = clean_item("x");
   items[0].state_relation = 9;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_STATE_RELATION,
         RETRO_SAVE_VERDICT_IGNORED, WHO "state_relation = 9: not an enum "
         "retro_save_state_relation value; read as UNKNOWN. See libretro.h, "
         "retro_save_item::state_relation. Ignored.");
   assert(cur()->items[0].item.state_relation == RETRO_SAVE_STATE_UNKNOWN);
   assert(!cur()->items[0].left_out);
   assert(!strcmp(cur()->items[0].path, "/saves/Game.v1.2.srm"));
   assert(save_items_frontend_owned(&cur()->items[0]));
   items[0] = clean_item("x");
   items[0].state_relation = RETRO_SAVE_STATE_LOAD_WRITES_FILE;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_STATE_RELATION,
         RETRO_SAVE_VERDICT_IGNORED, WHO "state_relation = LOAD_WRITES_FILE: "
         "only a core-written item writes its file when a state loads. "
         "See libretro.h, retro_save_item::state_relation. Ignored.");
   assert(!cur()->items[0].left_out);
   assert(!strcmp(cur()->items[0].path, "/saves/Game.v1.2.srm"));
   assert(save_items_frontend_owned(&cur()->items[0]));
   items[0] = clean_item("x");
   items[0].write_timing = 9;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_WRITE_TIMING,
         RETRO_SAVE_VERDICT_IGNORED, WHO "write_timing = 9: not an enum "
         "retro_save_write_timing value; read as UNKNOWN. See libretro.h, "
         "retro_save_item::write_timing. Ignored.");
   assert(cur()->items[0].item.write_timing == RETRO_SAVE_WRITE_UNKNOWN);
   assert(!cur()->items[0].left_out);
   assert(!strcmp(cur()->items[0].path, "/saves/Game.v1.2.srm"));
   assert(save_items_frontend_owned(&cur()->items[0]));
   items[0] = clean_item("x");
   items[0].write_timing = RETRO_SAVE_WRITE_THROUGH;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_WRITE_TIMING,
         RETRO_SAVE_VERDICT_IGNORED, WHO "write_timing = 1: a "
         "frontend-owned item's is FRONTEND. See libretro.h, "
         "retro_save_item::write_timing. Ignored.");
   items[0] = clean_item("x");
   items[0].storage      = RETRO_SAVE_STORAGE_CORE_FILE;
   items[0].segments     = NULL;
   items[0].flags       &= ~(uint64_t)RETRO_SAVE_FLAG_RAW_ONLY;
   items[0].write_timing = RETRO_SAVE_WRITE_FRONTEND;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_WRITE_TIMING,
         RETRO_SAVE_VERDICT_IGNORED, WHO "write_timing = FRONTEND: only a "
         "frontend-owned item's is FRONTEND. See libretro.h, "
         "retro_save_item::write_timing. Ignored.");
   assert(!cur()->items[0].left_out);
   assert(!strcmp(cur()->items[0].path, "/saves/Game.v1.2.srm"));
   assert(!save_items_frontend_owned(&cur()->items[0]));
   assert(cur()->items[0].item.storage == RETRO_SAVE_STORAGE_CORE_FILE);
   items[0] = clean_item("x");
   items[0].flags |= (uint64_t)1 << 40;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_FLAGS,
         RETRO_SAVE_VERDICT_IGNORED, WHO "flags = 0x0000010000000000: bits "
         "this frontend does not know are dropped. See libretro.h, "
         "retro_save_item::flags. Ignored.");
   assert(!(cur()->items[0].item.flags & ((uint64_t)1 << 40)));
   items[0] = clean_item("x");
   items[0].storage  = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   items[0].segments = NULL;
   items[0].path     = "sav";
   items[0].legacy_paths = legacy_srm;
   items[0].flags   |= RETRO_SAVE_FLAG_EXACT_SIZE;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_FLAGS,
         RETRO_SAVE_VERDICT_IGNORED, WHO "flags = EXACT_SIZE: it applies "
         "only to FRONTEND_BUFFER items. See libretro.h, "
         "RETRO_SAVE_FLAG_EXACT_SIZE. Ignored.");
   items[0] = clean_item("x");
   items[0].flags |= RETRO_SAVE_FLAG_CORE_ENCODES;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_FLAGS,
         RETRO_SAVE_VERDICT_IGNORED, WHO "flags = CORE_ENCODES: it applies "
         "only to FRONTEND_BLOB items. See libretro.h, "
         "RETRO_SAVE_FLAG_CORE_ENCODES. Ignored.");
   items[0] = clean_item("x");
   items[0].storage  = RETRO_SAVE_STORAGE_CORE_FILE;
   items[0].segments     = NULL;
   items[0].write_timing = RETRO_SAVE_WRITE_THROUGH;
   items[0].flags       |= RETRO_SAVE_FLAG_RAW_ONLY;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_FLAGS,
         RETRO_SAVE_VERDICT_IGNORED, WHO "flags = RAW_ONLY: it applies "
         "only to frontend-owned items. See libretro.h, "
         "RETRO_SAVE_FLAG_RAW_ONLY. Ignored.");
   items[0] = clean_item("x");
   items[0].base_hash = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_BASE_HASH,
         RETRO_SAVE_VERDICT_IGNORED, WHO "base_hash = NULL: a "
         "DIFF_OF_CONTENT item names the content it applies to. See "
         "libretro.h, retro_save_item::base_hash. Ignored.");

   /* Legacy memory: 0 is SAVE_RAM. */
   items[0] = clean_item("x");
   items[1] = clean_item("y");
   items[1].path = "sav";
   iface_of(&iface, items, 2);
   expect_finding(&iface, true, 1, RETRO_SAVE_FIELD_LEGACY_MEMORY,
         RETRO_SAVE_VERDICT_IGNORED, "save item 1 \"y\" (\"Battery RAM\"): "
         "legacy_memory = 0: item 0 \"x\" replaces it too, and one item "
         "replaces each memory; 0 is RETRO_MEMORY_SAVE_RAM. See libretro.h, "
         "retro_save_item::legacy_memory. Ignored.");
   items[0] = clean_item("x");
   items[0].storage   = RETRO_SAVE_STORAGE_NOT_PERSISTED;
   items[0].segments  = NULL;
   items[0].flags     = 0;
   items[0].base_hash = NULL;
   items[0].write_timing = RETRO_SAVE_WRITE_UNKNOWN;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_LEGACY_MEMORY,
         RETRO_SAVE_VERDICT_IGNORED, WHO "legacy_memory = 0: this item "
         "keeps no file, so that memory is no longer saved; 0 is "
         "RETRO_MEMORY_SAVE_RAM. See libretro.h, retro_save_item::"
         "legacy_memory. Ignored.");
   items[0] = clean_item("x");
   items[0].legacy_memory = 2;
   items[0].path          = "sav";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_LEGACY_MEMORY,
         RETRO_SAVE_VERDICT_IGNORED, WHO "legacy_memory = 2: not "
         "RETRO_MEMORY_SAVE_RAM, RETRO_MEMORY_RTC or a subsystem memory "
         "type. See libretro.h, retro_save_item::legacy_memory. Ignored.");

   /* At the .srm or .rtc name of a memory the core reports, an item
    * replaces that memory, unless another item does: the legacy writer
    * would write the file too. */
   items[0] = clean_item("x");
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_LEGACY_MEMORY,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "legacy_memory = "
         "RETRO_SAVE_NO_LEGACY_MEMORY: the file \"/saves/Game.v1.2.srm\" is "
         "where the frontend writes RETRO_MEMORY_SAVE_RAM, which the core "
         "reports and no item replaces, and a file has one writer. See "
         "libretro.h, SET_SAVE_INTERFACE, \"Ownership\"." LEFT);
   items[0].path = "rtc";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_LEGACY_MEMORY,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "legacy_memory = "
         "RETRO_SAVE_NO_LEGACY_MEMORY: the file \"/saves/Game.v1.2.rtc\" is "
         "where the frontend writes RETRO_MEMORY_RTC, which the core reports "
         "and no item replaces, and a file has one writer. See libretro.h, "
         "SET_SAVE_INTERFACE, \"Ownership\"." LEFT);
   /* Nearest valid: the core reports no RTC, so the frontend writes no
    * file there. */
   p.legacy_live[RETRO_MEMORY_RTC] = false;
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   assert(!cur()->items[0].left_out && cur()->items[0].path);
   assert(logs_at('W') + logs_at('E') == 0);
   p.legacy_live[RETRO_MEMORY_RTC] = true;
   /* A blob at the raw .srm. */
   items[0] = clean_item("x");
   items[0].storage  = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   items[0].segments  = NULL;
   items[0].flags     = 0;
   items[0].base_hash = NULL;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_IGNORED, WHO "path = \"/saves/Game.v1.2.srm\": "
         "the frontend writes RETRO_MEMORY_SAVE_RAM raw there, and a core "
         "never moves an existing raw file to a blob. See libretro.h, "
         "SET_SAVE_INTERFACE, \"Cross-core compatibility\". Ignored.");
   /* An item replacing save RAM elsewhere lists the .srm. */
   items[0] = clean_item("x");
   items[0].path = "sav";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_LEGACY_PATHS,
         RETRO_SAVE_VERDICT_IGNORED, WHO "legacy_paths = NULL: "
         "\"/saves/Game.v1.2.srm\", where the frontend saved this memory "
         "before, is not among them, so a save there is not loaded; 0 is "
         "RETRO_MEMORY_SAVE_RAM. See libretro.h, SET_SAVE_INTERFACE, "
         "\"Cross-core compatibility\". Ignored.");
   /* Nearest valid: it does. */
   items[0].legacy_paths = legacy_srm;
   iface_of(&iface, items, 1);
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   assert(logs_at('W') + logs_at('E') == 0);

   /* A zero-filled item retires nothing: it is left out. */
   memset(&items[0], 0, sizeof(items[0]));
   items[0].id    = "x";
   items[0].label = "Battery RAM";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = NULL: under "
         "ROOT_FRONTEND it is the extension. See libretro.h, "
         "retro_save_item::path." LEFT_CORE);
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));

   /* No save directory: logged, not the core's finding. */
   items[0] = clean_item("x");
   items[0].root = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path = "x.sav";
   iface_of(&iface, items, 1);
   p.savefile_dir = NULL;
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 1);
   assert(save_items_state_get_ptr()->issues[0].field
         == RETRO_SAVE_FIELD_LEGACY_MEMORY);
   assert(logged_once('W', "TestCore: save item 0 \"x\" has no file: its "
         "directory or content is not known. It is not saved."));
   assert(!cur()->items[0].left_out && !save_items_take_left_out());
   save_items_clear();
}

/* Every finding of a set, in item order; each line once per content
 * load; at most 32 lines a call; the list stays until the next call. */
static void test_findings(void)
{
   unsigned i, n;
   struct retro_save_interface iface;
   struct retro_save_item items[40];
   struct retro_save_frontend_interface fi;
   const struct retro_save_issue *list = NULL;
   struct save_items_paths p = plain_paths();
   static char ids[40][8];

   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   assert(fi.get_issues);
   save_items_clear();
   items[0] = clean_item("x");
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(fi.get_issues(&list) == 0);

   items[0].storage = 7;
   items[1] = clean_item("y");
   items[1].path  = ".sav";
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[2] = clean_item("z");
   items[2].path  = "zz";
   items[2].label = NULL;
   items[2].scope = 9;
   items[2].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 3);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert((n = fi.get_issues(&list)) == 4);
   assert(list[0].item == 0 && list[0].field == RETRO_SAVE_FIELD_STORAGE
         && list[0].verdict == RETRO_SAVE_VERDICT_LEFT_OUT);
   assert(list[1].item == 1 && list[1].field == RETRO_SAVE_FIELD_PATH
         && list[1].verdict == RETRO_SAVE_VERDICT_LEFT_OUT);
   assert(list[2].item == 2 && list[2].field == RETRO_SAVE_FIELD_LABEL
         && list[2].verdict == RETRO_SAVE_VERDICT_IGNORED);
   assert(list[3].item == 2 && list[3].field == RETRO_SAVE_FIELD_SCOPE
         && list[3].verdict == RETRO_SAVE_VERDICT_IGNORED);
   for (i = 0; i < n; i++)
      assert(logged_once(list[i].verdict == RETRO_SAVE_VERDICT_IGNORED
            ? 'W' : 'E', list[i].text));
   assert(logs_at('E') == 2 && logs_at('W') == 2);
   /* Told once per content load, by label, else id. */
   assert(!strcmp(save_items_take_left_out(), "Battery RAM"));
   assert(!strcmp(save_items_take_left_out(), "Battery RAM"));
   assert(!save_items_take_left_out());

   /* Again: nothing new logged, the same list. */
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(fi.get_issues(&list) == 4);
   assert(logs_at('E') == 0 && logs_at('W') == 0);
   assert(!save_items_take_left_out());
   save_items_drop_previous();

   /* A secondary instance lists none. */
   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_SECONDARY, RETRO_SAVE_COMPRESSION_OFF));
   assert(fi.get_issues(&list) == 0 && !list);

   /* A bad item_size stops at one line. */
   save_items_clear();
   iface_of(&iface, items, 3);
   iface.item_size = 1;
   logs_clear();
   assert(!save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 1);
   assert(logs_at('E') == 1);

   /* 40 findings: 32 lines, then the count. */
   save_items_clear();
   for (i = 0; i < 40; i++)
   {
      snprintf(ids[i], sizeof(ids[i]), "i%u", i);
      items[i] = clean_item(ids[i]);
      items[i].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
      items[i].scope         = 9;
      items[i].path          = ids[i];
   }
   iface_of(&iface, items, 40);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 40);
   assert(logs_at('W') == 33 && logs_at('E') == 0);
   assert(logged_once('W', "TestCore: and 8 more save item findings."));
   save_items_clear();
   assert(save_items_state_get_ptr()->num_issues == 0);
}

/* A SET before GET_SAVE_FRONTEND_INTERFACE, or off the core's thread,
 * is logged once per content load. */
static void test_caller(void)
{
   struct retro_save_frontend_interface fi;
   save_items_clear();
   logs_clear();
   save_items_check_caller("TestCore", false);
   save_items_check_caller("TestCore", false);
   assert(logged_once('W', "TestCore: SET_SAVE_INTERFACE came before "
         "GET_SAVE_FRONTEND_INTERFACE, which a core calls first to learn "
         "what this frontend takes. See libretro.h, "
         "GET_SAVE_FRONTEND_INTERFACE."));
   save_items_check_caller("TestCore", true);
   save_items_check_caller("TestCore", true);
   assert(logged_once('W', "TestCore: SET_SAVE_INTERFACE came from a "
         "thread other than the core's. See libretro.h, SET_SAVE_INTERFACE, "
         "\"Threads\"."));
   assert(num_logs == 2);

   /* Nearest valid: GET first, on the core's thread. */
   save_items_clear();
   logs_clear();
   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   save_items_check_caller("TestCore", false);
   assert(num_logs == 0);
   save_items_clear();
}

/* What registered is logged for new and changed items only. */
static void test_summary(void)
{
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   save_items_clear();
   items[0] = clean_item("x");
   items[1] = clean_item("y");
   items[1].path          = "rtc";
   items[1].legacy_memory = RETRO_MEMORY_RTC;
   iface_of(&iface, items, 2);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(logs_at('L') == 2);
   assert(logged_once('L', "TestCore: save item 0 \"x\" (\"Battery RAM\"): "
         "buffer, 192 bytes in 2 segments, file \"/saves/Game.v1.2.srm\", "
         "replaces SAVE_RAM."));
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(logs_at('L') == 0);
   items[1].path = "rtc2";
   iface_of(&iface, items, 2);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(logs_at('L') == 1);
   assert(logged_once('L', "TestCore: save item 1 \"y\" (\"Battery RAM\"): "
         "buffer, 192 bytes in 2 segments, file "
         "\"/saves/Game.v1.2.rtc2\", replaces RTC."));
   items[1].num_segments = 1;
   iface_of(&iface, items, 2);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(logs_at('L') == 1);
   assert(logged_once('L', "TestCore: save item 1 \"y\" (\"Battery RAM\"): "
         "buffer, 64 bytes in 1 segment, file "
         "\"/saves/Game.v1.2.rtc2\", replaces RTC."));

   /* Only an item that writes while unloading is read after it, said
    * once even when nothing else changed. */
   items[0].flags |= RETRO_SAVE_FLAG_UNLOAD_WRITES;
   iface_of(&iface, items, 2);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(logs_at('L') == 1);
   assert(logged_once('L', "TestCore: items flagged UNLOAD_WRITES are read "
         "after retro_unload_game returns, so a core keeps them until "
         "retro_deinit. See libretro.h, SET_SAVE_INTERFACE, \"Ordering at "
         "unload\"."));
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(logs_at('L') == 0);

   /* A core-written item's flag asks nothing of the frontend: no line,
    * and nothing ignored. */
   items[0]               = clean_item("c");
   items[0].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
   items[0].segments      = NULL;
   items[0].num_segments  = 0;
   items[0].flags         = RETRO_SAVE_FLAG_DIFF_OF_CONTENT
                          | RETRO_SAVE_FLAG_UNLOAD_WRITES;
   items[0].write_timing  = RETRO_SAVE_WRITE_UNKNOWN;
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = "c.bin";
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 1);
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   assert(logs_at('L') == 1 && logs_at('W') + logs_at('E') == 0);
   assert(logged_once('L', "TestCore: save item 0 \"c\" (\"Battery RAM\"): "
         "core file, file \"/saves/c.bin\"."));
   save_items_clear();
}

/* The save directory's backups and records folders hold the frontend's
 * copies and records: an item there is left out. */
static void test_reserved_folders(void)
{
   static const char *const reserved[] = { "backups/x.sav",
      "Records/x.sav", "./backups/x.sav", "backups", "records//sub/x.sav",
      "system/x.sav", "Cloud-Sync/x.sav", "/saves/backups/x.sav",
      "/saves/./Records/y.sav", "/saves//system/z.sav" };
   static const char *const folder[]   = { "backups", "records",
      "backups", "backups", "records", "system", "cloud-sync", "backups",
      "records", "system" };
   static const char *const kept[]     = { "backupsx/x.sav",
      "cards/backups/x.sav", "records.sav", "/saves/backupsx/z.sav",
      "/other/backups/x.sav", "/saves/x.sav" };
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();
   unsigned k;

   for (k = 0; k < ARRAY_SIZE(reserved); k++)
   {
      char line[512];
      items[0] = clean_item("x");
      items[0].root          = reserved[k][0] == '/'
         ? RETRO_SAVE_ROOT_ABSOLUTE : RETRO_SAVE_ROOT_SAVE_DIR;
      items[0].path          = reserved[k];
      items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
      iface_of(&iface, items, 1);
      snprintf(line, sizeof(line), WHO "path = \"%s\": the save "
            "directory's \"%s\" folder is kept for the frontend's own "
            "files. See libretro.h, SET_SAVE_INTERFACE, \"Frontend-owned "
            "files\"." LEFT, reserved[k], folder[k]);
      expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
            RETRO_SAVE_VERDICT_LEFT_OUT, line);
   }

   /* Only the save directory's own folders: elsewhere the names are
    * free, and so are other names there. */
   for (k = 0; k < ARRAY_SIZE(kept); k++)
   {
      items[0] = clean_item("x");
      items[0].root          = kept[k][0] == '/'
         ? RETRO_SAVE_ROOT_ABSOLUTE : RETRO_SAVE_ROOT_SAVE_DIR;
      items[0].path          = kept[k];
      items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
      iface_of(&iface, items, 1);
      save_items_clear();
      assert(save_items_register(&iface, &p));
      assert(save_items_state_get_ptr()->num_issues == 0);
      assert(!cur()->items[0].left_out);
   }
   items[0] = clean_item("x");
   items[0].root          = RETRO_SAVE_ROOT_SYSTEM_DIR;
   items[0].path          = "backups/x.sav";
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 1);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 0);
   assert(!cur()->items[0].left_out);
   save_items_clear();
}

/* A folder item that holds the save directory leaves out the folders
 * the frontend keeps there, as cloud sync's walk does. */
static void test_reserved_walk(void)
{
   static const char *const walk_all[] = { "*", NULL };
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;
   save_items_clear();
   items[0] = clean_item("all");
   items[0].storage       = RETRO_SAVE_STORAGE_CORE_FOLDER;
   items[0].segments      = NULL;
   items[0].num_segments  = 0;
   items[0].flags         = 0;
   items[0].base_hash     = NULL;
   items[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path          = "/saves";
   items[0].include       = walk_all;
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(!cur()->items[0].left_out);
   assert(save_items_path_is_live("/saves/Game.v1.2.srm"));
   assert(save_items_path_is_live("/saves/cards/a.sav"));
   assert(save_items_path_is_live("/saves/backupsx/a.sav"));
   assert(!save_items_path_is_live("/saves/backups/Game.v1.2.srm"));
   assert(!save_items_path_is_live("/saves/Records/x.json"));
   assert(!save_items_path_is_live("/saves/system/a.sav"));
   assert(!save_items_path_is_live("/saves/cloud-sync/a.sav"));
   /* Nor does a memory's file there stay with it. */
   assert(save_items_check_memory(0x101, "/saves/backups/a.sav")
         == SAVE_ITEMS_NONE);
   assert(save_items_check_memory(0x101, "/saves/a.sav") == 0);
   save_items_clear();
}

/* A legacy memory that first reports a size after the set: an item at
 * the file the frontend resolved for it keeps that file, and the memory
 * is retired, so the frontend's own saving never writes it too. */
static void test_memory_late(void)
{
   static const char *const sav[] = { "*.sav", NULL };
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   /* The core does not report save RAM at the call. */
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;

   /* No set: nothing keeps any file. */
   save_items_clear();
   assert(save_items_check_memory(RETRO_MEMORY_SAVE_RAM,
         "/saves/Game.v1.2.srm") == SAVE_ITEMS_NONE);

   /* A frontend-owned item at the .srm name, naming no memory. */
   items[0] = clean_item("x");
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[1] = clean_item("y");
   items[1].path          = "eep";
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(save_items_check_memory(RETRO_MEMORY_RTC,
         "/saves/Game.v1.2.rtc") == SAVE_ITEMS_NONE);
   assert(!save_items_legacy_retired(RETRO_MEMORY_RTC));
   assert(save_items_check_memory(RETRO_MEMORY_SAVE_RAM, "")
         == SAVE_ITEMS_NONE);
   assert(save_items_check_memory(RETRO_MEMORY_SAVE_RAM,
         "/saves/./Game.v1.2.srm") == 0);
   assert(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(cur()->items[0].path && !cur()->items[0].left_out);
   /* Retired already: nothing more to do. */
   assert(save_items_check_memory(RETRO_MEMORY_SAVE_RAM,
         "/saves/Game.v1.2.srm") == SAVE_ITEMS_NONE);

   /* A subsystem memory, by the name its session resolved, inside a
    * core folder whose patterns take it. */
   save_items_clear();
   items[0] = clean_item("cards");
   items[0].storage       = RETRO_SAVE_STORAGE_CORE_FOLDER;
   items[0].segments      = NULL;
   items[0].num_segments  = 0;
   items[0].flags         = 0;
   items[0].base_hash     = NULL;
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = "cards";
   items[0].include       = sav;
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(save_items_check_memory(0x101, "/saves/cards/Side B.mcd")
         == SAVE_ITEMS_NONE);
   assert(save_items_check_memory(0x101, "/saves/Side B.sav")
         == SAVE_ITEMS_NONE);
   assert(!save_items_legacy_retired(0x101));
   assert(save_items_check_memory(0x101, "/saves/cards/Side B.sav") == 0);
   assert(save_items_legacy_retired(0x101));

   /* A left-out item keeps nothing. */
   items[0].root = 6;
   iface_of(&iface, items, 1);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_check_memory(0x102, "/saves/cards/Side A.sav")
         == SAVE_ITEMS_NONE);
   save_items_clear();
}

/* A kept item that turns bad is closed as one that left; what it
 * retired stays retired, and the rest keep their records. */
static void test_left_out_reregister(void)
{
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   save_items_clear();
   items[0] = clean_item("x");
   items[1] = clean_item("y");
   items[1].path          = "rtc";
   items[1].legacy_memory = RETRO_MEMORY_RTC;
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();
   items[0].root = 6;
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   assert(!save_items_take_refusal());
   assert(cur()->items[0].left_out && cur()->items[0].prev == SAVE_ITEMS_NONE);
   assert(prev()->items[0].next == SAVE_ITEMS_NONE);
   assert(cur()->items[1].prev == 1 && prev()->items[1].next == 1);
   save_items_drop_previous();
   assert(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(save_items_legacy_retired(RETRO_MEMORY_RTC));
   assert(!strcmp(save_items_take_left_out(), "Battery RAM"));
   assert(!save_items_take_left_out());

   /* A new content load tells it again. */
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_take_left_out());
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   save_items_clear();
}

/* Past the room for told ids and logged lines, nothing is told or
 * logged again, and the told items run out. */
static void test_left_out_many(void)
{
   unsigned i, n = 0;
   struct retro_save_interface iface;
   static struct retro_save_item items[300];
   static char ids[300][8];
   struct save_items_paths p = plain_paths();

   save_items_clear();
   for (i = 0; i < 300; i++)
   {
      snprintf(ids[i], sizeof(ids[i]), "i%u", i);
      items[i] = clean_item(ids[i]);
      items[i].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
      items[i].path          = ".sav";
   }
   iface_of(&iface, items, 300);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(save_items_state_get_ptr()->num_issues == 300);
   assert(logs_at('E') == 33);
   while (n < 1000 && save_items_take_left_out())
      n++;
   assert(n > 0 && n <= 300);
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(logs_at('W') + logs_at('E') == 0);
   assert(!save_items_take_left_out());
   save_items_clear();
}

/* Who is told, the order of the list, and what is left out or kept. */
static void test_left_out_cases(void)
{
   const struct retro_save_issue *list;
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();
   static const char *const earlier[] = { "sav2", NULL };
   static const char *const dotted[]  = { "./b.sav", NULL };
   static const char *const cards[]   = { "*.mcd", NULL };

   /* A core-written item the core goes on writing: no notice. */
   items[0] = clean_item("x");
   items[0].storage       = RETRO_SAVE_STORAGE_CORE_FOLDER;
   items[0].segments      = NULL;
   items[0].flags         = 0;
   items[0].base_hash     = NULL;
   items[0].write_timing  = RETRO_SAVE_WRITE_UNKNOWN;
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[0].root          = 6;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_ROOT,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "root = 6: not an enum "
         "retro_save_root value. See libretro.h, retro_save_item::root."
         LEFT_CORE);
   assert(!save_items_take_left_out());

   /* A folder may be the save directory itself, naming its files. */
   items[0].root    = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path    = "";
   items[0].include = cards;
   iface_of(&iface, items, 1);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(st->num_issues == 0);
   assert(cur()->items[0].path
         && !strcmp(cur()->items[0].path, "/saves"));

   /* A file inside a folder its patterns leave out. */
   items[0].path    = "cards";
   items[1] = clean_item("y");
   items[1].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[1].path          = "cards/y.sav";
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 2);
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, &p));
   assert(st->num_issues == 0 && !cur()->items[1].left_out);
   assert(logs_at('W') + logs_at('E') == 0);

   /* The list is in item order, though item 0's finding is made after
    * the paths resolve. */
   items[0] = clean_item("x");
   items[0].legacy_paths = earlier;
   items[1] = clean_item("y");
   items[1].path          = "sav2";
   items[1].label         = NULL;
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 2);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   list = st->issues;
   assert(st->num_issues == 2);
   assert(list[0].item == 0 && list[0].field == RETRO_SAVE_FIELD_LEGACY_PATHS);
   assert(list[1].item == 1 && list[1].field == RETRO_SAVE_FIELD_LABEL);

   /* An earlier name has one spelling too. */
   items[0] = clean_item("a");
   items[0].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path          = "a.sav";
   items[0].legacy_paths  = dotted;
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[1] = clean_item("b");
   items[1].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[1].path          = "b.sav";
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 2);
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(st->num_issues == 1 && cur()->items[0].left_out);

   /* A NULL id is never printed. */
   items[0] = clean_item("x");
   items[0].id = NULL;
   items[1] = clean_item("y");
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   iface_of(&iface, items, 2);
   save_items_clear();
   assert(!save_items_register(&iface, &p));
   assert(st->num_issues == 2 && st->issues[1].item == 1);
   assert(strstr(st->issues[1].text, "the file of item 0 \"\", "));
   save_items_clear();
}

/* A CORE_FOLDER item at @path under @root. */
static struct retro_save_item folder_item(const char *id, unsigned root,
      const char *path)
{
   struct retro_save_item it = clean_item(id);
   it.storage       = RETRO_SAVE_STORAGE_CORE_FOLDER;
   it.segments      = NULL;
   it.flags         = 0;
   it.base_hash     = NULL;
   it.write_timing  = RETRO_SAVE_WRITE_UNKNOWN;
   it.legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   it.root          = root;
   it.path          = path;
   return it;
}

/* A fresh content load of @n items with @p: registered, with
 * @findings findings and @lines warnings or errors logged. */
static void register_counted(const struct retro_save_item *items,
      unsigned n, const struct save_items_paths *p, unsigned findings,
      unsigned lines)
{
   struct retro_save_interface iface;
   iface_of(&iface, items, n);
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, p));
   assert(save_items_state_get_ptr()->num_issues == findings);
   assert(logs_at('W') + logs_at('E') == lines);
}

#define WHO_Y "save item 1 \"y\" (\"Battery RAM\"): "
#define OWNERSHIP "See libretro.h, SET_SAVE_INTERFACE, \"Ownership\"."

/* A frontend-owned file inside a folder: kept only when the folder's
 * patterns leave it out. */
static void test_folder_patterns(void)
{
   static const char *const sav[]    = { "*.SAV", NULL };
   static const char *const temps[]  = { "*.SAV*", NULL };
   static const char *const sub[]    = { "sub/*.sav", NULL };
   static const char *const mcd[]    = { "*.mcd", NULL };
   static const char *const none[]   = { NULL };
   static const char *const listed[] = { "[xy].sa?", NULL };
   static const char *const tmp[]    = { "*.TMP", NULL };
   static const char *const autos[]  = { "*.auto.tmp", NULL };
   static const char *const escape[] = { "[\\]x]y.sav", NULL };
   static const char *const star[]   = { "\\*.sav", NULL };
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   items[0] = folder_item("x", RETRO_SAVE_ROOT_SAVE_DIR, "cards");
   items[1] = clean_item("y");
   items[1].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[1].path          = "cards/y.sav";
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;

   /* Matched, case aside: left out, told once. */
   items[0].include = sav;
   register_counted(items, 2, &p, 1, 1);
   assert(st->issues[0].item == 1);
   assert(st->issues[0].field == RETRO_SAVE_FIELD_PATH);
   assert(st->issues[0].verdict == RETRO_SAVE_VERDICT_LEFT_OUT);
   assert(!strcmp(st->issues[0].text, "TestCore: " WHO_Y
         "path = \"/saves/cards/y.sav\": inside the folder and patterns "
         "of item 0 \"x\", and a file has one writer. " OWNERSHIP LEFT));
   assert(logged_once('E', st->issues[0].text));
   assert(cur()->items[1].left_out && !cur()->items[1].path);
   assert(!strcmp(save_items_take_left_out(), "Battery RAM"));
   assert(!save_items_take_left_out());

   /* One of the listed characters, then any one. */
   items[0].include = listed;
   register_counted(items, 2, &p, 1, 1);
   assert(cur()->items[1].left_out);

   /* A subfolder, '\\' read as '/'. */
   items[0].include = sub;
   items[1].path    = "cards\\sub\\y.sav";
   register_counted(items, 2, &p, 1, 1);
   assert(cur()->items[1].left_out);
   items[1].path    = "cards/y.sav";
   register_counted(items, 2, &p, 0, 0);
   assert(!cur()->items[1].left_out);

   /* Not included, or excluded with its write temps: accepted, nothing
    * said. */
   items[0].include = mcd;
   register_counted(items, 2, &p, 0, 0);
   assert(!cur()->items[1].left_out && cur()->items[1].path);
   assert(!save_items_take_left_out());
   items[0].include = NULL;
   items[0].exclude = temps;
   register_counted(items, 2, &p, 0, 0);
   assert(!cur()->items[1].left_out && cur()->items[1].path);

   /* NULL or an empty include is everything. */
   items[0].exclude = NULL;
   register_counted(items, 2, &p, 1, 1);
   assert(!strcmp(st->issues[0].text, "TestCore: " WHO_Y
         "path = \"/saves/cards/y.sav\": inside the folder of item 0 "
         "\"x\", and a file has one writer. " OWNERSHIP LEFT));
   assert(cur()->items[1].left_out);
   items[0].include = none;
   items[0].exclude = mcd;
   register_counted(items, 2, &p, 1, 1);
   assert(cur()->items[1].left_out);

   /* Its write temps are its files too. */
   items[0].include = tmp;
   items[0].exclude = NULL;
   register_counted(items, 2, &p, 1, 1);
   assert(st->issues[0].item == 1);
   assert(st->issues[0].field == RETRO_SAVE_FIELD_PATH);
   assert(st->issues[0].verdict == RETRO_SAVE_VERDICT_LEFT_OUT);
   assert(!strcmp(st->issues[0].text, "TestCore: " WHO_Y
         "path = \"/saves/cards/y.sav\": the frontend writes it through "
         "\"/saves/cards/y.sav.tmp\", inside the folder and patterns of "
         "item 0 \"x\", and a file has one writer. " OWNERSHIP LEFT));
   assert(logged_once('E', st->issues[0].text));
   assert(cur()->items[1].left_out && !cur()->items[1].path);
   assert(!strcmp(save_items_take_left_out(), "Battery RAM"));
   assert(!save_items_take_left_out());
   items[0].include = autos;
   register_counted(items, 2, &p, 1, 1);
   assert(strstr(st->issues[0].text,
         "through \"/saves/cards/y.sav.auto.tmp\""));
   assert(!strcmp(save_items_take_left_out(), "Battery RAM"));

   /* A backslash makes the next character literal, in a list too. */
   items[0].include = escape;
   items[1].path    = "cards/xy.sav";
   register_counted(items, 2, &p, 1, 1);
   assert(cur()->items[1].left_out);
   items[1].path    = "cards/]y.sav";
   register_counted(items, 2, &p, 1, 1);
   assert(cur()->items[1].left_out);
   items[0].include = star;
   items[1].path    = "cards/xy.sav";
   register_counted(items, 2, &p, 0, 0);
   assert(!cur()->items[1].left_out);
   save_items_clear();
}

/* Patterns of many '*' that fail late: the answer comes in time
 * proportional to pattern length times name length. */
static void test_folder_match_cost(void)
{
   static char path[1600];
   static char miss[128];
   static char hit[128];
   const char *miss_list[2];
   const char *hit_list[2];
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();
   time_t start                 = time(NULL);
   size_t n                     = strlcpy(path, "cards/", sizeof(path));
   unsigned k;

   memset(path + n, 'a', 1500);
   strlcpy(path + n + 1500, ".sav", sizeof(path) - n - 1500);
   miss[0] = hit[0] = '\0';
   for (k = 0; k < 40; k++)
   {
      strlcat(miss, "*a", sizeof(miss));
      strlcat(hit, "*a", sizeof(hit));
   }
   strlcat(miss, "*b", sizeof(miss));
   strlcat(hit, "*.sav", sizeof(hit));
   miss_list[0] = miss;
   hit_list[0]  = hit;
   miss_list[1] = hit_list[1] = NULL;

   items[0] = folder_item("x", RETRO_SAVE_ROOT_SAVE_DIR, "cards");
   items[1] = clean_item("y");
   items[1].root          = RETRO_SAVE_ROOT_SAVE_DIR;
   items[1].path          = path;
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[0].include       = miss_list;
   register_counted(items, 2, &p, 0, 0);
   assert(!cur()->items[1].left_out && cur()->items[1].path);
   items[0].include       = hit_list;
   register_counted(items, 2, &p, 1, 1);
   assert(cur()->items[1].left_out);
   assert(!strcmp(save_items_take_left_out(), "Battery RAM"));
   /* Seconds, so a loaded machine passes too. */
   assert(difftime(time(NULL), start) < 20);
   save_items_clear();
}

/* A folder at the root directory itself names its own files. */
static void test_folder_root(void)
{
   static const char *const sav[]  = { "*.sav", NULL };
   static const char *const all[]  = { "*.mcd", "**", NULL };
   static const char *const none[] = { NULL };
   const save_items_state_t *st = save_items_state_get_ptr();
   const struct retro_save_issue *list;
   struct retro_save_frontend_interface fi;
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   /* No include: left out, and no notice, as the core writes it. */
   items[0] = folder_item("x", RETRO_SAVE_ROOT_SAVE_DIR, "");
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_INCLUDE,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "include = NULL: a folder at the "
         "root directory itself names its own files, as that directory "
         "also holds files the core does not write. See libretro.h, "
         "retro_save_item::include." LEFT_CORE);
   assert(!save_items_take_left_out());
   save_items_clear();
   assert(save_items_register(&iface, &p));
   header_fill_frontend(&fi);
   assert(save_items_get_frontend_interface(&fi,
         RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   assert(fi.get_issues(&list) == 1 && list == st->issues);
   assert(list[0].item == 0 && list[0].field == RETRO_SAVE_FIELD_INCLUDE
         && list[0].verdict == RETRO_SAVE_VERDICT_LEFT_OUT);
   assert(fi.get_path(0, NULL, 0) == 0);

   /* An empty list, under the other roots, and "." for "". */
   items[0].include = none;
   items[0].root    = RETRO_SAVE_ROOT_CONTENT_DIR;
   items[0].path    = ".";
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_INCLUDE,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "include = { NULL }: a folder at "
         "the root directory itself names its own files, as that directory "
         "also holds files the core does not write. See libretro.h, "
         "retro_save_item::include." LEFT_CORE);
   items[0].root    = RETRO_SAVE_ROOT_SYSTEM_DIR;
   items[0].path    = "./";
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);

   /* Its own files: accepted. */
   items[0].include = sav;
   items[0].root    = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path    = "";
   register_counted(items, 1, &p, 0, 0);
   assert(!cur()->items[0].left_out
         && !strcmp(cur()->items[0].path, "/saves"));

   /* Every file: accepted, and warned. */
   items[0].include = all;
   items[0].root    = RETRO_SAVE_ROOT_SYSTEM_DIR;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_INCLUDE,
         RETRO_SAVE_VERDICT_IGNORED, WHO "include = \"**\": it selects every "
         "file of the root directory itself, which also holds files the "
         "core does not write. See libretro.h, retro_save_item::include. "
         "Ignored.");
   register_counted(items, 1, &p, 1, 1);
   assert(!cur()->items[0].left_out
         && !strcmp(cur()->items[0].path, "/bios"));
   save_items_clear();
}

/* A folder that holds one of the frontend's savestates. */
static void test_folder_states(void)
{
   static const char *const slot[]  = { "*.state12", NULL };
   static const char *const autos[] = { "*.auto", NULL };
   static const char *const thumb[] = { "*.png", NULL };
   static const char *const state[] = { "*.state*", "*.replay*", NULL };
   static const char *const temp[]  = { "*.TMP", NULL };
   static const char *const slot_temp[] = { "*.state7.tmp", NULL };
   static const char *const auto_temp[] = { "*.auto.tmp", NULL };
   static const char *const entry[]     = { "*.entry", NULL };
   static const char *const replay[]    = { "*.replay", NULL };
   static const char *const replay9[]   = { "*.replay9", NULL };
   static const char *const disk[]      = { "*.ldci", NULL };
   static const char *const disk_temp[] = { "*.LDCI.tmp", NULL };
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   items[0] = folder_item("x", RETRO_SAVE_ROOT_ABSOLUTE, "/states");
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"/states\": the folder "
         "holds \"/states/Game.v1.2.state\", which the frontend writes "
         "for savestates, and a file has one writer; exclude it. " OWNERSHIP
         LEFT_CORE);
   assert(!save_items_take_left_out());

   items[0].include = slot;
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   assert(strstr(st->issues[0].text, "\"/states/Game.v1.2.state12\""));
   items[0].include = autos;
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   assert(strstr(st->issues[0].text, "\"/states/Game.v1.2.state.auto\""));
   items[0].include = thumb;
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   assert(strstr(st->issues[0].text, "\"/states/Game.v1.2.state.png\""));

   /* The write temps of each. */
   items[0].include = temp;
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   assert(strstr(st->issues[0].text, "\"/states/Game.v1.2.state.tmp\""));
   items[0].include = slot_temp;
   register_counted(items, 1, &p, 1, 1);
   assert(strstr(st->issues[0].text, "\"/states/Game.v1.2.state7.tmp\""));
   items[0].include = auto_temp;
   register_counted(items, 1, &p, 1, 1);
   assert(strstr(st->issues[0].text,
         "\"/states/Game.v1.2.state.auto.tmp\""));

   /* Entry states and replays, beside the savestates. */
   items[0].include = entry;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"/states\": the folder "
         "holds \"/states/Game.v1.2.state0.entry\", which the frontend "
         "loads as an entry state, and a file has one writer; exclude it. "
         OWNERSHIP LEFT_CORE);
   items[0].include = replay;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"/states\": the folder "
         "holds \"/states/Game.v1.2.replay\", which the frontend writes "
         "for replays, and a file has one writer; exclude it. " OWNERSHIP
         LEFT_CORE);
   items[0].include = replay9;
   register_counted(items, 1, &p, 1, 1);
   assert(strstr(st->issues[0].text, "\"/states/Game.v1.2.replay9\""));

   /* The disk index and its temp, in the save directory. */
   items[0] = folder_item("x", RETRO_SAVE_ROOT_SAVE_DIR, "");
   items[0].include = disk;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"\": the folder holds "
         "\"/saves/Game.v1.2.ldci\", which the frontend writes for the "
         "disk index, and a file has one writer; exclude it. " OWNERSHIP
         LEFT_CORE);
   assert(!save_items_take_left_out());
   items[0].include = disk_temp;
   register_counted(items, 1, &p, 1, 1);
   assert(strstr(st->issues[0].text, "\"/saves/Game.v1.2.ldci.tmp\""));
   p.disk_index     = NULL;
   register_counted(items, 1, &p, 0, 0);
   assert(!cur()->items[0].left_out);

   /* Excluded, elsewhere, or no name. */
   items[0] = folder_item("x", RETRO_SAVE_ROOT_ABSOLUTE, "/states");
   items[0].exclude = state;
   register_counted(items, 1, &p, 0, 0);
   assert(!cur()->items[0].left_out);
   items[0].exclude = NULL;
   items[0].path    = "/states/other";
   register_counted(items, 1, &p, 0, 0);
   items[0].path    = "/states";
   p.savestate      = NULL;
   register_counted(items, 1, &p, 1, 1);
   assert(strstr(st->issues[0].text, "\"/states/Game.v1.2.replay\""));
   p.replay         = NULL;
   register_counted(items, 1, &p, 0, 0);
   assert(!cur()->items[0].left_out);
   save_items_clear();
}

/* A folder that holds the frontend's live .srm or .rtc. */
static void test_folder_legacy_files(void)
{
   static const char *const srm[]     = { "*.srm", NULL };
   static const char *const rtc[]     = { "*.RTC", NULL };
   static const char *const old_srm[] = { "Game.v1.2.srm", NULL };
   static const char *const srm_tmp[] = { "*.srm.TMP", NULL };
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   items[0] = folder_item("x", RETRO_SAVE_ROOT_SAVE_DIR, "");
   items[0].include = srm;
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"\": the folder holds "
         "\"/saves/Game.v1.2.srm\", where the frontend writes "
         "RETRO_MEMORY_SAVE_RAM, which the core reports and no item "
         "replaces, and a file has one writer; exclude it, or name that "
         "memory in legacy_memory. " OWNERSHIP LEFT_CORE);
   assert(!save_items_take_left_out());

   items[0].include = rtc;
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   assert(strstr(st->issues[0].text, "\"/saves/Game.v1.2.rtc\", where the "
         "frontend writes RETRO_MEMORY_RTC"));
   items[0].include = srm_tmp;
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   assert(strstr(st->issues[0].text, "holds \"/saves/Game.v1.2.srm.tmp\", "
         "where the frontend writes RETRO_MEMORY_SAVE_RAM"));

   /* Retired by an item: the frontend writes no .srm. */
   items[0].include = srm;
   items[1] = clean_item("y");
   items[1].root         = RETRO_SAVE_ROOT_SAVE_DIR;
   items[1].path         = "game.sav";
   items[1].legacy_paths = old_srm;
   register_counted(items, 2, &p, 0, 0);
   assert(!cur()->items[0].left_out && !cur()->items[1].left_out);
   assert(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));

   /* The core reports no save RAM. */
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   register_counted(items, 1, &p, 0, 0);
   assert(!cur()->items[0].left_out);
   save_items_clear();
}

/* Save RAM or RTC the core reports only after the call: checked again,
 * once, with the finding the call would have made. */
static void test_legacy_reported_late(void)
{
   static const char *const srm[] = { "*.srm", NULL };
   static const char *const rtc[] = { "*.RTC", NULL };
   static const char *const rtc_tmp[] = { "*.rtc.tmp", NULL };
   static const bool ram[2]       = { true, false };
   static const bool clock[2]     = { false, true };
   static const bool none[2]      = { false, false };
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_frontend_interface fi;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();
   char text[1024];

   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   memset(&fi, 0, sizeof(fi));
   fi.interface_version = 1;
   assert(save_items_get_frontend_interface(&fi,
            RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));

   /* At the .srm, after a finding of item 1's: listed after it. */
   items[0] = clean_item("x");
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[1] = clean_item("y");
   items[1].path          = "y.sav";
   items[1].legacy_memory = 2;
   register_counted(items, 2, &p, 1, 1);
   assert(cur()->items[0].path && fi.get_path(0, NULL, 0));
   logs_clear();
   assert(save_items_check_reported(0, ram));
   snprintf(text, sizeof(text), "TestCore: " WHO "legacy_memory = "
         "RETRO_SAVE_NO_LEGACY_MEMORY: the file \"/saves/Game.v1.2.srm\" is "
         "where the frontend writes RETRO_MEMORY_SAVE_RAM, which the core "
         "reports and no item replaces, and a file has one writer. See "
         "libretro.h, SET_SAVE_INTERFACE, \"Ownership\"." LEFT);
   assert(st->num_issues == 2 && st->issues[1].item == 0);
   assert(st->issues[1].field == RETRO_SAVE_FIELD_LEGACY_MEMORY);
   assert(st->issues[1].verdict == RETRO_SAVE_VERDICT_LEFT_OUT);
   assert(!strcmp(st->issues[1].text, text) && st->issues[0].item == 1);
   assert(logged_once('E', text) && logs_at('W') + logs_at('E') == 1);
   assert(cur()->items[0].left_out && !fi.get_path(0, NULL, 0));
   assert(cur()->items[0].item.legacy_memory
         == RETRO_SAVE_NO_LEGACY_MEMORY);
   assert(!strcmp(save_items_take_left_out(), "Battery RAM"));
   assert(!save_items_take_left_out());
   /* Once. */
   assert(!save_items_check_reported(0, ram));
   assert(st->num_issues == 2 && logs_at('W') + logs_at('E') == 1);

   /* Not reported at the fill either: kept, and not checked again. */
   register_counted(items, 1, &p, 0, 0);
   assert(!save_items_check_reported(0, none));
   assert(!save_items_check_reported(0, ram));
   assert(st->num_issues == 0 && logs_at('W') + logs_at('E') == 0);
   assert(!cur()->items[0].left_out && fi.get_path(0, NULL, 0));

   /* A folder holding the .rtc: left out, with no notice. */
   items[0] = folder_item("x", RETRO_SAVE_ROOT_SAVE_DIR, "");
   items[0].include = rtc;
   register_counted(items, 1, &p, 0, 0);
   assert(!save_items_check_reported(0, ram));
   register_counted(items, 1, &p, 0, 0);
   assert(save_items_check_reported(0, clock));
   snprintf(text, sizeof(text), "TestCore: " WHO "path = \"\": the folder "
         "holds \"/saves/Game.v1.2.rtc\", where the frontend writes "
         "RETRO_MEMORY_RTC, which the core reports and no item replaces, "
         "and a file has one writer; exclude it, or name that memory in "
         "legacy_memory. " OWNERSHIP LEFT_CORE);
   assert(st->num_issues == 1 && st->issues[0].field == RETRO_SAVE_FIELD_PATH);
   assert(!strcmp(st->issues[0].text, text));
   assert(logged_once('E', text) && logs_at('W') + logs_at('E') == 1);
   assert(!fi.get_path(0, NULL, 0) && !save_items_take_left_out());

   /* Only its write temp: named. */
   items[0].include = rtc_tmp;
   register_counted(items, 1, &p, 0, 0);
   assert(save_items_check_reported(0, clock));
   assert(st->num_issues == 1 && strstr(st->issues[0].text,
         "holds \"/saves/Game.v1.2.rtc.tmp\", where the frontend writes "
         "RETRO_MEMORY_RTC"));

   /* Retired by another item at the call: never checked. */
   items[0].include       = srm;
   items[1]               = clean_item("y");
   items[1].path          = "game.sav";
   items[1].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   items[1].legacy_paths  = legacy_srm;
   register_counted(items, 2, &p, 0, 0);
   assert(!cur()->items[0].legacy_unreported);
   assert(!save_items_check_reported(0, ram));
   assert(st->num_issues == 0 && logs_at('W') + logs_at('E') == 0);
   save_items_clear();
}

/* The first fill's findings take room kept at the call: the list
 * does not move, and only the count grows. */
static void test_issues_late_room(void)
{
   static const char *const rtc[] = { "*.rtc", NULL };
   static const bool ram[2]       = { true, false };
   static const bool both[2]      = { true, true };
   struct retro_save_frontend_interface fi;
   const struct retro_save_issue *before = NULL;
   const struct retro_save_issue *after  = NULL;
   struct retro_save_issue was;
   struct retro_save_item items[3];
   struct save_items_paths p = plain_paths();
   char text[1024];

   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   memset(&fi, 0, sizeof(fi));
   fi.interface_version = 1;
   assert(save_items_get_frontend_interface(&fi,
            RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF));
   items[0] = clean_item("x");
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[1] = clean_item("y");
   items[1].path          = "y.sav";
   items[1].legacy_memory = 2;
   items[2] = folder_item("z", RETRO_SAVE_ROOT_SAVE_DIR, "");
   items[2].include       = rtc;
   register_counted(items, 3, &p, 1, 1);
   assert(fi.get_issues(&before) == 1 && before);
   was = before[0];
   strlcpy(text, before[0].text, sizeof(text));

   assert(save_items_check_reported(0, ram));
   assert(before[0].item == was.item && before[0].field == was.field);
   assert(before[0].verdict == was.verdict && before[0].text == was.text);
   assert(!strcmp(before[0].text, text));
   assert(fi.get_issues(&after) == 2 && after == before);
   assert(after[1].item == 0);
   assert(after[1].verdict == RETRO_SAVE_VERDICT_LEFT_OUT);
   assert(after[1].field == RETRO_SAVE_FIELD_LEGACY_MEMORY);

   assert(save_items_check_reported(2, both));
   assert(fi.get_issues(&after) == 3 && after == before);
   assert(after[2].item == 2 && after[2].field == RETRO_SAVE_FIELD_PATH);
   assert(!strcmp(before[0].text, text) && before[1].item == 0);
   assert(strstr(before[1].text, "\"/saves/Game.v1.2.srm\""));
   assert(logs_at('W') + logs_at('E') == 3);
   save_items_clear();
}

/* A buffer at @path under @root that replaces no memory. */
static const char *const folder_all[] = { "*", NULL };

static struct retro_save_item buffer_at(const char *id, unsigned root,
      const char *path)
{
   struct retro_save_item it = clean_item(id);
   it.root          = root;
   it.path          = path;
   it.legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   return it;
}

/* A fresh content load of @n items with @p, registered. */
static void register_fresh(const struct retro_save_item *items, unsigned n,
      const struct save_items_paths *p)
{
   struct retro_save_interface iface;
   iface_of(&iface, items, n);
   save_items_clear();
   logs_clear();
   assert(save_items_register(&iface, p));
}

/* A file item at one of the frontend's own files of the content. */
static void test_file_states(void)
{
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   items[0] = buffer_at("x", RETRO_SAVE_ROOT_ABSOLUTE,
         "/states/Game.v1.2.state");
   iface_of(&iface, items, 1);
   expect_finding(&iface, true, 0, RETRO_SAVE_FIELD_PATH,
         RETRO_SAVE_VERDICT_LEFT_OUT, WHO "path = \"/states/Game.v1.2.state\": "
         "\"/states/Game.v1.2.state\" is a file the frontend writes for "
         "savestates, and a file has one writer. " OWNERSHIP LEFT);

   /* Saves and states in one folder. */
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_FRONTEND, "state");
   p.savestate = "/saves/Game.v1.2.state";
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   assert(strstr(st->issues[0].text, "\"/saves/Game.v1.2.state\" is a file"));
   p = plain_paths();

   /* A core's own file, the auto state, a thumbnail, an entry state,
    * a replay, the disk index and a write temp. */
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_ABSOLUTE,
         "/states/Game.v1.2.state.auto");
   items[0].storage      = RETRO_SAVE_STORAGE_CORE_FILE;
   items[0].segments     = NULL;
   items[0].flags        = 0;
   items[0].base_hash    = NULL;
   items[0].write_timing = RETRO_SAVE_WRITE_UNKNOWN;
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   items[0].path = "/states/Game.v1.2.state3.png";
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);
   items[0].path = "/states/Game.v1.2.state0.entry";
   register_counted(items, 1, &p, 1, 1);
   assert(strstr(st->issues[0].text, "loads as an entry state"));
   items[0].path = "/states/Game.v1.2.replay";
   register_counted(items, 1, &p, 1, 1);
   assert(strstr(st->issues[0].text, "writes for replays"));
   items[0].root = RETRO_SAVE_ROOT_FRONTEND;
   items[0].path = "LDCI";
   register_counted(items, 1, &p, 1, 1);
   assert(strstr(st->issues[0].text, "writes for the disk index"));
   items[0].root = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].path = "/states/Game.v1.2.state7.tmp";
   register_counted(items, 1, &p, 1, 1);
   assert(cur()->items[0].left_out);

   /* Another name, or none to collide with. */
   items[0].path = "/states/Game.v1.2.sav";
   register_counted(items, 1, &p, 0, 0);
   assert(!cur()->items[0].left_out);
   items[0].path = "/states/Game.v1.2.state";
   p.savestate   = NULL;
   register_counted(items, 1, &p, 0, 0);
   assert(!cur()->items[0].left_out);
   save_items_clear();
}

/* Another spelling of an item's file, as the frontend may give it. */
static void test_live_spellings(void)
{
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/saves/core");
   items[1] = buffer_at("b", RETRO_SAVE_ROOT_ABSOLUTE, "/saves/Game.v1.2.sav");
   register_fresh(items, 2, &p);
   assert(save_items_core_written_live("/saves/core/card.bin"));
   assert(save_items_core_written_live("/saves//core/./card.bin"));
   assert(save_items_core_written_file("/saves/x/../core/card.bin"));
   assert(save_items_path_is_live("/saves/Game.v1.2.sav"));
   assert(save_items_path_is_live("/saves/./Game.v1.2.sav"));
   assert(save_items_path_is_live("/saves//Game.v1.2.sav"));
   assert(!save_items_core_written_live("/saves//Game.v1.2.sav"));
   save_items_clear();
}

/* A finding of the last registration for item @i, with @verdict, whose
 * text has @part. */
static bool found(unsigned i, unsigned verdict, const char *part)
{
   unsigned k;
   const save_items_state_t *st = save_items_state_get_ptr();
   for (k = 0; k < st->num_issues; k++)
      if (     st->issues[k].item == i && st->issues[k].verdict == verdict
            && strstr(st->issues[k].text, part))
         return true;
   return false;
}

/* An item that resolved no file has no file to carry a tail or cut
 * bytes over, nor has one left out for a segment without memory. */
static void test_no_file_reregister(void)
{
   struct retro_save_segment bad[1];
   struct retro_save_segment half[1];
   struct retro_save_interface iface;
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   p.savefile = NULL;
   p.content  = NULL;
   bad[0].data  = NULL;
   bad[0].size  = 64;
   half[0].data = wram;
   half[0].size = 32;
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_FRONTEND, "srm");
   items[0].segments     = bad;
   items[0].num_segments = 1;
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   items[0].segments = half;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(!cur()->items[0].left_out && !cur()->items[0].path);
   assert(!cur()->items[0].tail && !cur()->items[0].tail_size);
   save_items_drop_previous();

   /* Kept without a file, then cut. */
   items[0].segments = segs;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out && !cur()->items[0].path);
   items[0].segments = half;
   iface_of(&iface, items, 1);
   assert(save_items_register(&iface, &p));
   assert(!cur()->items[0].tail && !cur()->items[0].tail_size);
   save_items_clear();
}

/* A save folder on a share or in Android's storage: "scheme://" is the
 * path's root, its two slashes kept and nothing above it. */
static void test_scheme_paths(void)
{
   static const char *const dirs[]  = { "smb://host/share/saves",
      "nfs://host/share/saves/", "saf://tree/saves", "smb://host//share/./saves" };
   static const char *const want[]  = { "smb://host/share/saves/",
      "nfs://host/share/saves/", "saf://tree/saves/",
      "smb://host/share/saves/" };
   /* Not a scheme: a drive, a folder further in, a server's name */
   static const char *const paths[] = { "smb://../../x.sav",
      "nfs:///host/x.sav", "saf://a/../../b//c.sav", "smb://a/./b/../c.sav",
      "C://x.sav", "/saves/a://b.sav", "//host/share/../x.sav" };
   static const char *const tidy[]  = { "smb://x.sav",
      "nfs://host/x.sav", "saf://b/c.sav", "smb://a/c.sav",
      "C:/x.sav", "/saves/a:/b.sav", "//host/x.sav" };
   char path[256];
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();
   unsigned k;

   for (k = 0; k < ARRAY_SIZE(dirs); k++)
   {
      char srm[256];
      snprintf(srm, sizeof(srm), "%s/Game.v1.2.srm", dirs[k]);
      p.savefile_dir = dirs[k];
      p.savefile     = srm;
      items[0]       = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "sub//a.sav");
      register_fresh(items, 1, &p);
      snprintf(path, sizeof(path), "%ssub/a.sav", want[k]);
      assert(!cur()->items[0].left_out);
      assert(!strcmp(cur()->items[0].path, path));
      assert(save_items_path_is_live(path));
      /* Compared with the live .srm and the kept folders alike */
      items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "Game.v1.2.srm");
      register_fresh(items, 1, &p);
      assert(cur()->items[0].left_out);
      items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "backups/x.sav");
      register_fresh(items, 1, &p);
      assert(cur()->items[0].left_out);
   }
   p = plain_paths();
   for (k = 0; k < ARRAY_SIZE(paths); k++)
   {
      items[0] = buffer_at("x", RETRO_SAVE_ROOT_ABSOLUTE, paths[k]);
      register_fresh(items, 1, &p);
      assert(!cur()->items[0].left_out);
      assert(!strcmp(cur()->items[0].path, tidy[k]));
   }
   save_items_clear();
}

/* ".." is taken back with the component before it, so each rule meets
 * one spelling of a file. */
static void test_dot_dot(void)
{
   static const char *const old[] = { "old/../Old.sav", NULL };
   static const char *const paths[] = { "a/b/../../c.sav", "../x.sav",
      "x/..y/z.sav", "a/./../b/.././c.sav", "/../x.sav",
      "/saves/x/../../y.sav", "a/b/..", "../../../y.sav",
      "../../backups/x.sav", "./../backups/x.sav" };
   static const char *const want[]  = { "/saves/c.sav", "/x.sav",
      "/saves/x/..y/z.sav", "/saves/c.sav", "/x.sav",
      "/y.sav", "/saves/a", "/y.sav", "/backups/x.sav", "/backups/x.sav" };
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();
   unsigned k;

   for (k = 0; k < ARRAY_SIZE(paths); k++)
   {
      items[0] = buffer_at("x", paths[k][0] == '/'
            ? RETRO_SAVE_ROOT_ABSOLUTE : RETRO_SAVE_ROOT_SAVE_DIR, paths[k]);
      register_fresh(items, 1, &p);
      assert(!cur()->items[0].left_out);
      assert(!strcmp(cur()->items[0].path, want[k]));
   }
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "x.sav");
   items[0].legacy_paths = old;
   register_fresh(items, 1, &p);
   assert(!strcmp(cur()->items[0].legacy[0], "/saves/Old.sav"));
   /* A drive stays, as the root does. */
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_ABSOLUTE, "C:/../x.sav");
   register_fresh(items, 1, &p);
   assert(!strcmp(cur()->items[0].path, "C:/x.sav"));

   /* Beside the live .srm. */
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "x/../Game.v1.2.srm");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT,
         "the file \"/saves/Game.v1.2.srm\" is where the frontend writes "
         "RETRO_MEMORY_SAVE_RAM"));

   /* Two items, one file. */
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "a.sav");
   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "x/../a.sav");
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && cur()->items[1].left_out);
   assert(found(1, RETRO_SAVE_VERDICT_LEFT_OUT,
         "\"/saves/a.sav\": the file of item 0 \"x\""));

   /* A folder the frontend keeps, with the save directory known or
    * not. */
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR,
         "sub/../backups/x.sav");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "\"sub/../backups/x.sav\": "
         "the save directory's \"backups\" folder is kept"));
   p.savefile_dir = NULL;
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   p.savefile_dir = "/saves";

#ifdef _WIN32
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "x\\..\\a.sav");
   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "a.sav");
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && cur()->items[1].left_out);
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "x\\a.sav");
   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "x/a.sav");
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && cur()->items[1].left_out);
#else
   /* Elsewhere '\\' is part of a name. */
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "x\\..\\a.sav");
   register_fresh(items, 1, &p);
   assert(!strcmp(cur()->items[0].path, "/saves/x\\..\\a.sav"));
#endif
   save_items_clear();
}

/* Wherever its root, an item's file is not in a folder the frontend
 * keeps, nor in one the save directory keeps for it. */
static void test_reserved_any_root(void)
{
   static const unsigned roots[] = { RETRO_SAVE_ROOT_SAVE_DIR,
      RETRO_SAVE_ROOT_SYSTEM_DIR, RETRO_SAVE_ROOT_CONTENT_DIR };
   static const char *const sorted[] = { "/saves/backups/x.sav",
      "/saves/TestCore/nes/records/x.sav" };
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();
   unsigned k;

   for (k = 0; k < ARRAY_SIZE(roots); k++)
   {
      items[0] = buffer_at("x", roots[k], "/saves/Records/x.sav");
      register_fresh(items, 1, &p);
      assert(cur()->items[0].left_out);
      assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "\"/saves/Records/x.sav\""
            ": the save directory's \"records\" folder is kept"));
   }
   /* A system directory inside the save directory. */
   p.system_dir = "/saves";
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SYSTEM_DIR, "system/x.sav");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);

   /* Sorted by core and by content: the frontend's folders stay in the
    * save root, and the core's save directory keeps its own names. */
   p = plain_paths();
   p.savefile     = "/saves/TestCore/nes/Game.v1.2.srm";
   p.savefile_dir = "/saves/TestCore/nes";
   for (k = 0; k < ARRAY_SIZE(sorted); k++)
   {
      items[0] = buffer_at("x", RETRO_SAVE_ROOT_ABSOLUTE, sorted[k]);
      register_fresh(items, 1, &p);
      assert(cur()->items[0].left_out);
   }
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "../../cloud-sync/x");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "the save directory's "
         "\"cloud-sync\" folder is kept"));
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "../backups/x.sav");
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out
         && !strcmp(cur()->items[0].path, "/saves/TestCore/backups/x.sav"));

   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;
   items[0] = folder_item("all", RETRO_SAVE_ROOT_ABSOLUTE, "/saves");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(!save_items_path_is_live("/saves/backups/a.sav"));
   assert(!save_items_path_is_live("/saves/System/a.sav"));
   assert(save_items_path_is_live("/saves/TestCore/backups/a.sav"));
   assert(save_items_check_memory(0x101, "/saves/records/a.sav")
         == SAVE_ITEMS_NONE);

   /* Saves beside the content: its directory is the root. */
   p = plain_paths();
   p.save_root = NULL;
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_CONTENT_DIR, "backups/x.sav");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   save_items_clear();
}

/* A folder item holds none of the copies the frontend keeps beside
 * saves and states: those of the save directory, the content's
 * directory and the savestate root, and those beside a file under none
 * of those. */
static void test_reserved_holding(void)
{
   static const char *const sav[] = { "*.sav", NULL };
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;

   /* Saves in the content's directory, the save root still set */
   p.savefile     = "/roms/nes/Game.v1.2.srm";
   p.savefile_dir = "/roms/nes";
   items[0] = folder_item("f", RETRO_SAVE_ROOT_CONTENT_DIR, "");
   items[0].include = sav;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(save_items_path_is_live("/roms/nes/Game.sav"));
   assert(!save_items_path_is_live("/roms/nes/backups/Game - 2026-11-16 "
         "12-00-00 - 0001-x - f - r.sav"));
   assert(!save_items_path_is_live("/roms/nes/Records/x.sav"));
   assert(save_items_check_memory(0x101, "/roms/nes/backups/a.sav")
         == SAVE_ITEMS_NONE);
   assert(save_items_check_memory(0x101, "/roms/nes/a.sav") == 0);

   /* Saves elsewhere: the content's directory keeps only "backups" */
   p = plain_paths();
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;
   items[0] = folder_item("f", RETRO_SAVE_ROOT_CONTENT_DIR, "");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!save_items_path_is_live("/roms/nes/Backups/x.sav"));
   assert(save_items_path_is_live("/roms/nes/system/x.sav"));
   assert(save_items_path_is_live("/roms/nes/cards/backups/x.sav"));

   /* The sorted save directory */
   p.savefile     = "/saves/TestCore/Game.v1.2.srm";
   p.savefile_dir = "/saves/TestCore";
   items[0] = folder_item("f", RETRO_SAVE_ROOT_SAVE_DIR, "");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(save_items_path_is_live("/saves/TestCore/cards/a.sav"));
   assert(!save_items_path_is_live("/saves/TestCore/backups/a.sav"));
   assert(!save_items_path_is_live("/saves/TestCore/records/a.json"));

   /* The savestate root */
   p = plain_paths();
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;
   p.state_root                         = "/st/states";
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/st");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/st/states/x.sav"));
   assert(!save_items_path_is_live("/st/states/backups/Game.state"));
   assert(save_items_path_is_live("/st/states/records/x.sav"));
   assert(save_items_path_is_live("/st/states/sub/backups/x.sav"));

   /* Beside a file under none of them; a folder of that name under
    * one is the core's */
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/other");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/other/x.sav"));
   assert(!save_items_path_is_live("/other/backups/x - 2026 - r.sav"));
   assert(!save_items_path_is_live("/other/sub/BACKUPS/x.sav"));
   assert(save_items_path_is_live("/other/backups/sub/x.sav"));
   assert(save_items_path_is_live("/other/backups2/x.sav"));
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/saves/cards");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/saves/cards/backups/x.sav"));
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/saves2");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!save_items_path_is_live("/saves2/backups/x - 2026 - r.sav"));
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/bios/dc");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/bios/dc/backups/x.sav"));

   /* A root holds a file only in its own case, as there */
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/Saves/cards");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/Saves/cards/x.sav"));
   assert(!save_items_path_is_live("/Saves/cards/backups/x - 2026 - r.sav"));
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/BIOS/dc");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/BIOS/dc/x.bin"));
   assert(!save_items_path_is_live("/BIOS/dc/backups/x - 2026 - r.bin"));

   /* "/" holds every file; a root in the beside folder, none beside it */
   p.state_root = "/";
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/other");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/other/backups/x - 2026 - r.sav"));
   p.state_root = "/st/states";
   p.content    = "/roms/backups/Game.nes";
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/roms");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/roms/x.sav"));
   assert(!save_items_path_is_live("/roms/backups/x - 2026 - r.sav"));

   /* The save directory is no root of the frontend's: an archive
    * member in a folder of it, with saves in the content's directory,
    * or a save file given on the command line */
   p.content      = "/roms/pack.7z#sub/Game.sfc";
   p.savefile     = "/roms/Game.srm";
   p.savefile_dir = "/roms";
   items[0] = folder_item("f", RETRO_SAVE_ROOT_SAVE_DIR, "cards");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/roms/cards/a.sav"));
   assert(!save_items_path_is_live("/roms/cards/backups/a - 2026 - r.sav"));
   p = plain_paths();
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;
   p.savefile     = "/tmp/foo/Game.srm";
   p.savefile_dir = "/tmp/foo";
   register_fresh(items, 1, &p);
   assert(!save_items_path_is_live("/tmp/foo/cards/backups/a - 2026 - r.sav"));

   /* Nor is the system directory without a save root */
   p.save_root = NULL;
   p.content   = NULL;
   items[0] = folder_item("f", RETRO_SAVE_ROOT_SYSTEM_DIR, "dc");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!save_items_path_is_live("/bios/dc/backups/vmu - 2026 - r.bin"));
   p.state_root = "/st";
   p.system_dir = "/st/bios";
   register_fresh(items, 1, &p);
   assert(!save_items_path_is_live("/st/bios/dc/backups/vmu - r.bin"));
   p.system_dir = "/st";
   register_fresh(items, 1, &p);
   assert(save_items_path_is_live("/st/dc/backups/x.bin"));

   /* Roots of "/" */
   p = plain_paths();
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;
   p.state_root                         = "/";
   items[0] = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/backups");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!save_items_path_is_live("/backups/x - 2026 - r.sav"));
   assert(!save_items_path_is_live("/backups/other/x - 2026 - r.sav"));
   p.state_root = "/states";
   p.content    = "/Game.nes";
   register_fresh(items, 1, &p);
   assert(!save_items_path_is_live("/backups/x - 2026 - r.sav"));
   p.save_root  = "/";
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   save_items_clear();
}

/* A system directory in the save directory's "system" folder: its own
 * files are not kept from items there, as their copies go where the
 * system directory's do. Every other reserved place still is. */
static void test_reserved_system_dir(void)
{
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   p.system_dir = "/saves/system";
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SYSTEM_DIR, "x.bin");
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "System/x.sav");
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SYSTEM_DIR, "../backups/x");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);

   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;
   items[0] = folder_item("f", RETRO_SAVE_ROOT_SYSTEM_DIR, "dc");
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(save_items_path_is_live("/saves/system/dc/vmu.bin"));
   items[0] = folder_item("f", RETRO_SAVE_ROOT_SYSTEM_DIR, "");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);

   /* No save root: the content's directory is it */
   p = plain_paths();
   p.save_root  = NULL;
   p.system_dir = "/roms/nes/system";
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SYSTEM_DIR, "x.bin");
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);

   /* Outside the system directory "system" stays kept */
   p = plain_paths();
   p.system_dir = "/saves/system/bios";
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "system/x.sav");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SYSTEM_DIR, "x.bin");
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   p.system_dir = "/bios";
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "system/x.sav");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "the save directory's "
         "\"system\" folder is kept"));
   p.system_dir = "/saves/cloud-sync";
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SYSTEM_DIR, "x.bin");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   p.system_dir = "/saves/backups/bios";
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   p.system_dir   = "/saves/system";
   p.savefile_dir = NULL;
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "system/x.sav");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   save_items_clear();
}

/* A frontend-owned item's write temps are no other item's file. */
static void test_write_temps(void)
{
   /* Where ".auto.tmp" still fits: 255 bytes a name, on Windows also
    * 259 a path */
#ifdef _WIN32
   static const size_t room = 260 - sizeof("/saves/.auto.tmp");
#else
   static const size_t room = 256 - sizeof(".auto.tmp");
#endif
   size_t len;
   char name[256], temp[256];
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "a.sav");
   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "A.sav.tmp");
   items[1].storage      = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].segments     = NULL;
   items[1].num_segments = 0;
   items[1].flags        = RETRO_SAVE_FLAG_DIFF_OF_CONTENT;
   items[1].write_timing = RETRO_SAVE_WRITE_UNKNOWN;
   register_fresh(items, 2, &p);
   assert(cur()->items[0].left_out && !cur()->items[1].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "\"/saves/a.sav\": the "
         "frontend writes it through \"/saves/a.sav.tmp\", the file of "
         "item 1 \"y\", and a file has one writer"));

   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "a.sav.auto.tmp");
   register_fresh(items, 2, &p);
   assert(cur()->items[0].left_out && !cur()->items[1].left_out);

   /* ".atm" is one only where a name has no room for ".auto.tmp" */
   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "a.sav.atm");
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && !cur()->items[1].left_out);
   for (len = room; len <= room + 1; len++)
   {
      memset(name, 'g', len);
      name[len] = '\0';
      strlcpy(temp, name, sizeof(temp));
      strlcat(temp, ".atm", sizeof(temp));
      items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, name);
      items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, temp);
      register_fresh(items, 2, &p);
      assert(cur()->items[0].left_out == (len > room));
      assert(!cur()->items[1].left_out);
   }
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "a.sav");

   /* Not a temp of its own. */
   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "a.sav.bak");
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && !cur()->items[1].left_out);
   save_items_clear();
}

/* An item left out after another was counted on: what it retired is
 * given back, and each item that leaned on it is checked again. */
static void test_given_back(void)
{
   struct retro_save_item items[3];
   struct save_items_paths p = plain_paths();

   p.savestate = "/saves/cards/Game.v1.2.state";
   items[0] = folder_item("cards", RETRO_SAVE_ROOT_SAVE_DIR, "cards");
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "Game.v1.2.srm");
   register_fresh(items, 2, &p);
   assert(cur()->items[0].left_out && cur()->items[1].left_out);
   assert(found(1, RETRO_SAVE_VERDICT_LEFT_OUT, "is where the frontend "
         "writes RETRO_MEMORY_SAVE_RAM"));
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));

   /* A chain: the .srm item leans on the .rtc one, which leans on the
    * folder. */
   items[0] = buffer_at("srm", RETRO_SAVE_ROOT_SAVE_DIR, "Game.v1.2.srm");
   items[1] = buffer_at("rtc", RETRO_SAVE_ROOT_SAVE_DIR, "Game.v1.2.rtc");
   items[1].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   items[2] = folder_item("cards", RETRO_SAVE_ROOT_SAVE_DIR, "cards");
   items[2].legacy_memory = RETRO_MEMORY_RTC;
   register_fresh(items, 3, &p);
   assert(cur()->items[0].left_out && cur()->items[1].left_out
         && cur()->items[2].left_out);
   assert(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM));
   assert(!save_items_legacy_retired(RETRO_MEMORY_RTC));

   /* Without the memory reported, the first fill checks it. */
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   register_fresh(items, 3, &p);
   assert(!cur()->items[0].left_out && cur()->items[1].left_out);
   assert(cur()->items[0].legacy_unreported == 1 << RETRO_MEMORY_SAVE_RAM);
   save_items_clear();
}

/* A cut earlier name is another file, as a cut name is. */
static void test_legacy_cut(void)
{
   static char name[PATH_MAX_LENGTH];
   static const char *legacy[] = { name, "old.sav", NULL };
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   memset(name, 'a', sizeof(name) - 4);
   name[sizeof(name) - 4] = '\0';
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "x.sav");
   items[0].legacy_paths = legacy;
   register_fresh(items, 1, &p);
   assert(!strcmp(cur()->items[0].legacy[0], "/saves/old.sav"));
   assert(!cur()->items[0].legacy[1]);
   save_items_clear();
}

/* num_segments past the bound is garbage: never read. */
static void test_segment_bound(void)
{
   static struct retro_save_segment many[4097];
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   many[0].data = wram;
   many[0].size = sizeof(wram);
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "x.sav");
   items[0].segments     = many;
   items[0].num_segments = 4096;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(cur()->items[0].item.num_segments == 4096);
   items[0].num_segments = 4097;
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "num_segments = 4097: more "
         "than 4096 segments is taken as garbage"));
   assert(!cur()->items[0].item.segments);
   save_items_clear();
}

/* A core built before a member was appended: its stride is version 1's
 * members, without the padding a later header may add after them. */
static void test_item_min_size(void)
{
   size_t v1 = offsetof(struct retro_save_item, num_segments)
      + sizeof(unsigned);
   static struct retro_save_item packed[2];
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   items[0] = clean_item("x");
   items[1] = buffer_at("y", RETRO_SAVE_ROOT_SAVE_DIR, "y.sav");
   memcpy(packed, &items[0], v1);
   memcpy((unsigned char*)packed + v1, &items[1], v1);
   iface_of(&iface, items, 2);
   iface.items     = packed;
   iface.item_size = v1;
   save_items_clear();
   assert(save_items_register(&iface, &p));
   assert(!strcmp(cur()->items[1].item.id, "y"));
   assert(cur()->items[1].item.num_segments == 2);
   iface.item_size = v1 - 1;
   expect_refused(&iface);
   save_items_clear();
}

/* Other spellings of a root directory are checked as "" is. */
static void test_root_folder_spellings(void)
{
   static const char *const abs[] = { "/saves", "/Saves/", "/saves/x/.." };
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();
   unsigned k;

   for (k = 0; k < ARRAY_SIZE(abs); k++)
   {
      items[0] = folder_item("x", RETRO_SAVE_ROOT_ABSOLUTE, abs[k]);
      register_fresh(items, 1, &p);
      assert(cur()->items[0].left_out);
      assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "a folder at the root "
            "directory itself"));
   }
   items[0] = folder_item("x", RETRO_SAVE_ROOT_SAVE_DIR, "x/..");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "a folder at the root "
         "directory itself"));
   assert(save_items_state_get_ptr()->num_issues == 1);
   items[0] = folder_item("x", RETRO_SAVE_ROOT_SYSTEM_DIR, "../saves");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   /* "" is checked once. */
   p.legacy_live[RETRO_MEMORY_SAVE_RAM] = false;
   p.legacy_live[RETRO_MEMORY_RTC]      = false;
   p.disk_index                         = NULL;
   items[0] = folder_item("x", RETRO_SAVE_ROOT_SAVE_DIR, "");
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(save_items_state_get_ptr()->num_issues == 1);

   /* The sorted save directory too, and every file there: warned. */
   p.savefile     = "/saves/TestCore/Game.v1.2.srm";
   p.savefile_dir = "/saves/TestCore";
   items[0] = folder_item("x", RETRO_SAVE_ROOT_ABSOLUTE, "/saves/TestCore");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   items[0].include = folder_all;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_IGNORED, "it selects every file of "
         "the root directory itself"));
   assert(save_items_state_get_ptr()->num_issues == 1);
   save_items_clear();
}

/* The .srm and .rtc names match as other files do, case aside. */
static void test_legacy_case(void)
{
   static const char *const upper[] = { "GAME.v1.2.srm", NULL };
   struct retro_save_item items[1];
   struct save_items_paths p = plain_paths();

   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "Game.v1.2.SRM");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   items[0] = clean_item("x");
   items[0].storage   = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   items[0].segments  = NULL;
   items[0].flags     = 0;
   items[0].base_hash = NULL;
   items[0].root      = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path      = "game.V1.2.srm";
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_IGNORED, "the frontend writes "
         "RETRO_MEMORY_SAVE_RAM raw there"));
   assert(save_items_state_get_ptr()->num_issues == 1);
   items[0] = buffer_at("x", RETRO_SAVE_ROOT_SAVE_DIR, "x.sav");
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   items[0].legacy_paths  = upper;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(save_items_state_get_ptr()->num_issues == 0);
   save_items_clear();
}

#ifdef _WIN32
/* Names apart by separator and case are one file: the content's, an earlier
 * name's, the .srm's, one held before and one that waits to be written */
static void test_windows_spellings(void)
{
   static const char *const old[]   = { "x\\old.sav", NULL };
   static const char *const waits[] = { "C:\\saves\\cards\\a.sav" };
   struct retro_save_interface iface;
   struct retro_save_item items[2];
   struct save_items_paths p = plain_paths();

   p.content = "C:\\roms\\Game.v1.2.nes";
   items[0]  = buffer_at("a", RETRO_SAVE_ROOT_ABSOLUTE,
         "c:/ROMS/game.v1.2.nes");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "it is the content file"));

   p                     = plain_paths();
   items[0]              = buffer_at("a", RETRO_SAVE_ROOT_SAVE_DIR, "a.sav");
   items[0].legacy_paths = old;
   items[1]              = buffer_at("b", RETRO_SAVE_ROOT_SAVE_DIR,
         "X/OLD.sav");
   register_fresh(items, 2, &p);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT,
         "an earlier name is the file of"));

   p.savefile            = "/saves/sub/Game.v1.2.srm";
   items[0]              = clean_item("x");
   items[0].storage      = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   items[0].segments     = NULL;
   items[0].num_segments = 0;
   items[0].flags        = 0;
   items[0].base_hash    = NULL;
   items[0].root         = RETRO_SAVE_ROOT_SAVE_DIR;
   items[0].path         = "SUB\\game.v1.2.SRM";
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_fresh(items, 1, &p);
   assert(found(0, RETRO_SAVE_VERDICT_IGNORED, "the frontend writes "
         "RETRO_MEMORY_SAVE_RAM raw there"));

   p        = plain_paths();
   items[0] = buffer_at("a", RETRO_SAVE_ROOT_SAVE_DIR, "x\\cart.sav");
   register_fresh(items, 1, &p);
   items[0] = buffer_at("b", RETRO_SAVE_ROOT_SAVE_DIR, "x/cart.sav");
   items[1] = buffer_at("a", RETRO_SAVE_ROOT_SAVE_DIR, "X/CART.sav");
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();
   assert(cur()->items[0].left_out && !cur()->items[1].left_out);

   save_items_pending(waits, 1);
   assert(save_items_path_or_pending_is_live("c:/SAVES/cards/A.sav"));
   save_items_pending(NULL, 0);
   save_items_clear();
}
#endif

/* @i's file in the session's folder, for the player's file there */
static bool in_session(unsigned i, const char *dir, const char *name)
{
   const char *path = cur()->items[i].path;
   size_t len       = strlen(dir);
   return   path && !strncmp(path, dir, len)
         && !strncmp(path + len, SAVE_ITEMS_SESSION_DIR,
            strlen(SAVE_ITEMS_SESSION_DIR))
         && string_is_equal(path_basename(path), name)
         && strlen(path) == len + strlen(SAVE_ITEMS_SESSION_DIR) + 9
            + strlen(name);
}

/* In a netplay session's folder every file the frontend writes is named
 * in it, whatever its root, and never at another's name. */
static void test_session_names(void)
{
   static const char *const old[] = { "old.sav", NULL };
   struct retro_save_item items[9];
   struct save_items_paths p = plain_paths();
   char kept[3][PATH_MAX_LENGTH];
   unsigned i, j;

   p.savefile     = "/saves/.netplay/Game.v1.2.srm";
   p.savefile_dir = "/saves/.netplay";
   p.session      = true;
   items[0] = buffer_at("sys", RETRO_SAVE_ROOT_SYSTEM_DIR, "cart.sav");
   items[1] = buffer_at("rom", RETRO_SAVE_ROOT_CONTENT_DIR, "cart.sav");
   items[2] = buffer_at("abs", RETRO_SAVE_ROOT_ABSOLUTE, "/cards/cart.sav");
   items[3] = buffer_at("dir", RETRO_SAVE_ROOT_SAVE_DIR, "cart.sav");
   items[4] = buffer_at("ext", RETRO_SAVE_ROOT_FRONTEND, "sav");
   /* The .srm's and the .rtc's names, elsewhere */
   items[5] = buffer_at("srm", RETRO_SAVE_ROOT_SYSTEM_DIR,
         "Game.v1.2.srm");
   items[6] = buffer_at("rtc", RETRO_SAVE_ROOT_ABSOLUTE,
         "/saves/Game.v1.2.rtc");
   /* From GET_SAVE_DIRECTORY, so in the folder already */
   items[7] = buffer_at("got", RETRO_SAVE_ROOT_ABSOLUTE,
         "/saves/.netplay/sub/cart.sav");
   items[8] = clean_item("core");
   items[8].storage      = RETRO_SAVE_STORAGE_CORE_FILE;
   items[8].segments     = NULL;
   items[8].num_segments = 0;
   items[8].flags        = 0;
   items[8].base_hash    = NULL;
   items[8].root         = RETRO_SAVE_ROOT_SYSTEM_DIR;
   items[8].path         = "core.sav";
   items[0].legacy_paths = old;
   items[3].legacy_paths = old;
   register_fresh(items, 9, &p);
   for (i = 0; i < 9; i++)
   {
      assert(!cur()->items[i].left_out);
      for (j = 0; j < i; j++)
         assert(!string_is_equal_noncase(cur()->items[i].path,
               cur()->items[j].path));
   }
   for (i = 0; i < 3; i++)
   {
      assert(in_session(i, "/saves/.netplay", "cart.sav"));
      strlcpy(kept[i], cur()->items[i].path, sizeof(kept[i]));
   }
   assert(string_is_equal(cur()->items[3].path, "/saves/.netplay/cart.sav"));
   assert(string_is_equal(cur()->items[4].path,
         "/saves/.netplay/Game.v1.2.sav"));
   assert(in_session(5, "/saves/.netplay", "Game.v1.2.srm"));
   assert(in_session(6, "/saves/.netplay", "Game.v1.2.rtc"));
   assert(string_is_equal(cur()->items[7].path,
         "/saves/.netplay/sub/cart.sav"));
   assert(string_is_equal(cur()->items[8].path, "/bios/core.sav"));
   /* An earlier name is no way to the player's file either */
   assert(!strncmp(cur()->items[0].legacy[0], kept[0],
         strlen(kept[0]) - STRLEN_CONST("cart.sav")));
   assert(string_is_equal(path_basename(cur()->items[0].legacy[0]),
         "old.sav") && !cur()->items[0].legacy[1]);
   assert(string_is_equal(cur()->items[3].legacy[0],
         "/saves/.netplay/old.sav"));

   /* The next session, another spelling, another game's folder */
   items[0].path = "x/../cart.sav";
   items[2].path = "/cards//./cart.sav";
   register_fresh(items, 3, &p);
   for (i = 0; i < 3; i++)
      assert(string_is_equal(cur()->items[i].path, kept[i]));
   p.content = "/roms/nes/hacks/Game.v1.2.nes";
   register_fresh(items, 3, &p);
   assert(in_session(1, "/saves/.netplay", "cart.sav"));
   assert(!string_is_equal(cur()->items[1].path, kept[1]));
   p.content = "/roms/NES/Game.v1.2.nes";
   register_fresh(items, 3, &p);
#ifdef _WIN32
   assert(string_is_equal(cur()->items[1].path, kept[1]));
#else
   assert(!string_is_equal(cur()->items[1].path, kept[1]));
#endif

#ifdef _WIN32
   p.savefile     = "C:\\ra\\saves\\.netplay\\Game.v1.2.srm";
   p.savefile_dir = "C:\\ra\\saves\\.netplay";
   p.content      = "D:\\roms\\Game.v1.2.nes";
   p.system_dir   = "C:\\ra\\system";
   items[0].path  = "cart.sav";
   items[2].path  = "D:\\ra\\system\\cart.sav";
   register_fresh(items, 3, &p);
   for (i = 0; i < 3; i++)
   {
      assert(in_session(i, "C:\\ra\\saves\\.netplay", "cart.sav"));
      assert(!strchr(cur()->items[i].path + 2, ':'));
      strlcpy(kept[i], cur()->items[i].path, sizeof(kept[i]));
   }
   assert(!string_is_equal(kept[0], kept[2]));
   p.system_dir   = "c:/RA/system";
   items[2].path  = "d:/ra\\system/cart.sav";
   register_fresh(items, 3, &p);
   for (i = 0; i < 3; i++)
      assert(string_is_equal(cur()->items[i].path, kept[i]));
#endif

   /* Without one, the player's */
   p         = plain_paths();
   items[0].path = "cart.sav";
   register_fresh(items, 1, &p);
   assert(string_is_equal(cur()->items[0].path, "/bios/cart.sav"));
   save_items_clear();
}

/* The player's names decide who writes a file, in a session too. */
static void test_session_writers(void)
{
   static const char *const long_old[] = { "a much longer name.sav",
      "old.sav", NULL };
   static const char *const sav[] = { "*.sav", NULL };
   struct retro_save_interface iface;
   struct retro_save_item items[3];
   struct save_items_paths p = plain_paths();
   char dir[PATH_MAX_LENGTH];

   p.savefile     = "/saves/.netplay/Game.v1.2.srm";
   p.savefile_dir = "/saves/.netplay";
   p.session      = true;
   items[0] = buffer_at("a", RETRO_SAVE_ROOT_SYSTEM_DIR, "cart.sav");
   items[1] = buffer_at("b", RETRO_SAVE_ROOT_ABSOLUTE, "/bios/cart.sav");
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && cur()->items[1].left_out);
   assert(found(1, RETRO_SAVE_VERDICT_LEFT_OUT, "the file of"));

   /* It keeps its file when the newcomer is listed first */
   items[2] = items[0];
   items[0] = items[1];
   items[1] = items[2];
   iface_of(&iface, items, 2);
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();
   assert(cur()->items[0].left_out && !cur()->items[1].left_out);

   /* One moved there from a file of the same name did not hold it, and
    * one that stayed did, also at the third call */
   items[0] = buffer_at("a", RETRO_SAVE_ROOT_SYSTEM_DIR, "cart.sav");
   items[1] = buffer_at("b", RETRO_SAVE_ROOT_ABSOLUTE, "/cards/cart.sav");
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && !cur()->items[1].left_out);
   items[0] = buffer_at("a", RETRO_SAVE_ROOT_ABSOLUTE, "/cards/cart.sav");
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();
   assert(cur()->items[0].left_out && !cur()->items[1].left_out);
   items[0] = buffer_at("a", RETRO_SAVE_ROOT_SYSTEM_DIR, "cart.sav");
   items[1] = buffer_at("b", RETRO_SAVE_ROOT_SYSTEM_DIR, "cart.sav");
   assert(save_items_register(&iface, &p));
   save_items_drop_previous();
   assert(!cur()->items[0].left_out && cur()->items[1].left_out);

   /* The core's own file and folder, and the content */
   items[0] = buffer_at("a", RETRO_SAVE_ROOT_SYSTEM_DIR, "cart.sav");
   items[1] = buffer_at("b", RETRO_SAVE_ROOT_ABSOLUTE, "/bios/cart.sav");
   items[1].storage      = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].segments     = NULL;
   items[1].num_segments = 0;
   items[1].flags        = 0;
   items[1].base_hash    = NULL;
   register_fresh(items, 2, &p);
   assert(cur()->items[0].left_out && !cur()->items[1].left_out);
   items[1] = folder_item("b", RETRO_SAVE_ROOT_ABSOLUTE, "/bios/mc");
   items[0].path = "mc/cart.sav";
   register_fresh(items, 2, &p);
   assert(cur()->items[0].left_out && !cur()->items[1].left_out);
   items[0] = buffer_at("a", RETRO_SAVE_ROOT_CONTENT_DIR, "Game.v1.2.nes");
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out);
   /* A folder of the core's in the save directory does not hold it */
   items[0] = buffer_at("a", RETRO_SAVE_ROOT_SYSTEM_DIR, "cart.sav");
   items[1] = folder_item("b", RETRO_SAVE_ROOT_SAVE_DIR, "outside");
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && !cur()->items[1].left_out);
   /* Nor does one of the save directory, whose files it selects */
   items[1]         = folder_item("b", RETRO_SAVE_ROOT_ABSOLUTE, "/saves");
   items[1].include = sav;
   register_fresh(items, 2, &p);
   assert(!cur()->items[0].left_out && !cur()->items[1].left_out);
   assert(!save_items_core_written_live(cur()->items[0].path));
   assert(!save_items_core_path_is_live(cur()->items[0].path));
   assert(save_items_core_path_is_live("/saves/x/cart.sav"));

   /* No room for the name: not saved, never the player's file */
   memset(dir, 'd', sizeof(dir));
   dir[0]                    = '/';
   dir[sizeof(dir) - 24]     = '\0';
   p.savefile                = "/saves/.netplay/Game.v1.2.srm";
   p.savefile_dir            = dir;
   items[0].path             = "cart.sav";
   register_fresh(items, 1, &p);
   assert(cur()->items[0].left_out && !cur()->items[0].path);
   assert(found(0, RETRO_SAVE_VERDICT_LEFT_OUT, "has no room"));
   dir[sizeof(dir) - 40]     = '\0';
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   /* An earlier name without room was never written: only it is dropped */
   items[0].legacy_paths     = long_old;
   register_fresh(items, 1, &p);
   assert(!cur()->items[0].left_out);
   assert(string_is_equal(path_basename(cur()->items[0].legacy[0]),
         "old.sav") && !cur()->items[0].legacy[1]);
   save_items_clear();
}

/* A core's folder leaves out the files a netplay session keeps in the
 * save directory, and nothing else: not all of a save folder that is in
 * an earlier session's folder itself. */
static void test_session_folder_kept(void)
{
   static const char *const sav[]   = { "*.sav", NULL };
   static const char *const roots[] = { "/saves",
      "/x/.netplay/outside/0badf00d/saves" };
   struct retro_save_item items[1];
   struct save_items_paths p;
   char dir[64], path[96];
   unsigned i;

   /* The save folder (0), one in a session's folder (1), and each in a
    * session (2, 3) */
   for (i = 0; i < 4; i++)
   {
      const char *root = roots[i & 1];
      p                = plain_paths();
      snprintf(dir, sizeof(dir), "%s%s", root, i < 2 ? "" : "/.netplay");
      snprintf(path, sizeof(path), "%s/Game.v1.2.srm", dir);
      p.savefile       = path;
      p.savefile_dir   = dir;
      p.save_root      = root;
      p.session        = i >= 2;
      items[0]         = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, root);
      items[0].include = sav;
      register_fresh(items, 1, &p);
      assert(!cur()->items[0].left_out);
      snprintf(path, sizeof(path), "%s/cards/a.sav", root);
      assert(save_items_core_path_is_live(path));
      snprintf(path, sizeof(path), "%s/.netplay/outsider/a.sav", root);
      assert(save_items_core_path_is_live(path));
      snprintf(path, sizeof(path), "%s/.netplay/outside/0badf00d/a.sav",
            root);
      assert(!save_items_core_path_is_live(path));
#ifdef _WIN32
      snprintf(path, sizeof(path), "%s\\.netplay\\outside/0badf00d\\a.sav",
            root);
      assert(!save_items_core_path_is_live(path));
#endif
   }

   /* The save folder is the one a session made in the save directory */
   p                = plain_paths();
   p.savefile       = "/saves/.netplay/outside/0badf00d/Game.v1.2.srm";
   p.savefile_dir   = "/saves/.netplay/outside/0badf00d";
   items[0]         = folder_item("f", RETRO_SAVE_ROOT_ABSOLUTE, "/saves");
   items[0].include = sav;
   register_fresh(items, 1, &p);
   assert(save_items_core_path_is_live(
         "/saves/.netplay/outside/0badf00d/a.sav"));
   assert(!save_items_core_path_is_live(
         "/saves/.netplay/outside/00000001/a.sav"));
   save_items_clear();
}

int main(void)
{
   segs[0].data = wram;
   segs[0].size = sizeof(wram);
   segs[1].data = iram;
   segs[1].size = sizeof(iram);

   test_header();
   test_negotiate();
   test_validation();
   test_deep_copy();
   test_matching();
   test_naming();
   test_legacy();
   test_legacy_load_feature();
   test_legacy_names();
   test_conflict();
   test_dropped();
   test_held_type();
   test_port_move();
   test_kept_move();
   test_rules();
   test_findings();
   test_caller();
   test_summary();
   test_left_out_reregister();
   test_left_out_many();
   test_left_out_cases();
   test_folder_patterns();
   test_folder_match_cost();
   test_folder_root();
   test_folder_states();
   test_file_states();
   test_live_spellings();
   test_reserved_folders();
   test_reserved_walk();
   test_memory_late();
   test_folder_legacy_files();
   test_legacy_reported_late();
   test_issues_late_room();
   test_no_file_reregister();
   test_scheme_paths();
   test_dot_dot();
   test_reserved_any_root();
   test_reserved_holding();
   test_reserved_system_dir();
   test_write_temps();
   test_given_back();
   test_legacy_cut();
   test_segment_bound();
   test_item_min_size();
   test_root_folder_spellings();
   test_legacy_case();
#ifdef _WIN32
   test_windows_spellings();
#endif
   test_session_names();
   test_session_writers();
   test_session_folder_kept();
   printf("save_items_test: OK\n");
   return 0;
}
