/* A core with two frontend-owned save items, for save_ordering_test.
 * It logs what it sees at each call the frontend makes, so the harness
 * can check the order: the fill before loaded(), loaded() before the
 * first retro_run(), and the final write after retro_unload_game().
 * A content file holding "check:<path>" makes retro_load_game() log
 * the first byte of <path>. save_core_late_register() makes a later
 * retro_run() register a third item, "card", mid-game. The srm item is
 * flagged UNLOAD_WRITES, except in mode "free", where retro_unload_game()
 * frees its buffer. In mode "frozen", a SET inside retro_unload_game()
 * drops that flag and flags eep, before the power-off write, and one
 * after it drops srm from the set, before a last write to srm.
 * "snapflag" flags srm there, unflagged before, with a can_snapshot()
 * for srm; "snapleave" drops srm from the set there, after that write,
 * with that can_snapshot(). "netbuf", "netblob" and "netpack" name three
 * items cart.sav, in the system folder, beside the content and in the
 * folder abs there; netpack then sets a packet interface, netpackb
 * before that. "asksize" and "askdata" register a third item from inside
 * the first retro_get_memory_size() or _data() call for save RAM. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libretro.h>

#define WRAM_SIZE 32
#define IRAM_SIZE 16
#define EEP_SIZE  8
#define CARD_SIZE 16

static uint8_t wram[WRAM_SIZE];
/* free: the srm item's first segment, freed by retro_unload_game(). */
static uint8_t *freed;
static uint8_t iram[IRAM_SIZE];
static uint8_t eep[EEP_SIZE];
static uint8_t card[CARD_SIZE];
/* rtc: an RTC memory */
static uint8_t rtc[8];
static uint8_t state[16];
/* A replay checkpoint holds at least one 128-byte statestream block,
 * written to a buffer 1.5 times the state's size: a replay needs a
 * state this long. */
#define STATE_PAD 256
static int state_pad;
static uint32_t frame[16 * 16];
/* quad: retro_run() sends four channels through it. */
static retro_audio_sample_batch_multi_int16_t multi_cb;
static int16_t quad[16 * 4];
static char log_buf[32768];
static char card_path[512];
/* initname: the file retro_init() names, from SAVE_CORE_INIT_ITEM. */
static char init_path[512];
static struct retro_save_segment srm_segs[2];
static struct retro_save_segment eep_seg;
static struct retro_save_segment card_seg;
static struct retro_save_item items[3];
static retro_video_refresh_t video_cb;
static retro_environment_t   environ_cb;
/* retro_unserialize() calls, refused ones too */
static unsigned unserializes;
static int late_frames = -1;
static int late_run;
static int late_after_rollback;
static int late_rolled;
static int in_set;
static void (*in_ask)(void);
static int ran;
static int unloading;
/* "mode:<word>" content: the layout lanes. */
static char mode[16];
static int rereg_legacy;
static int rereg_loaded;
static int conflicting;
/* What GET_SAVE_FRONTEND_INTERFACE gave. */
static struct retro_save_frontend_interface front;
/* typechange, typewait, typelost, typeretire, tpakmove, grow: the first
 * retro_run() registered again. */
static int moved;
/* grow: item 0 covers iram too. */
static int grown;
/* dropset: two items with one id; then the full set again. */
static int dup_id;
/* depart: the srm item has left the set. */
static int departed;
/* Refused: version 0. */
static int no_version;
static int again;
/* snapshot, cap: can_snapshot() says the game is still saving; its
 * calls for item 0. */
static int busy;
static unsigned asks;
/* snap_mode(): can_snapshot() says false for srm at the next call. */
static int snap_armed;
/* frozen, snapleave: the next SET leaves srm out. */
static int srm_left;
/* snapshot: can_snapshot() said true for item 1 since the load. */
static unsigned eep_ready;
static double fps = 60.0;
static const char *library_version = "1";
/* typeboot: item 0's type at the next load. */
static int boot_type;
static unsigned runs;
/* Loaded through the "pair" subsystem */
static int special;
static const char *const legacy_names[] = { "old", "older", NULL };
static const char *const net_legacy[]   = { "old.sav", NULL };

static void register_items(unsigned n);

const char *save_core_log(void) { return log_buf; }
uint8_t *save_core_wram(void) { return freed ? freed : wram; }
uint8_t *save_core_card(void) { return card; }
unsigned save_core_unserializes(void) { return unserializes; }
/* dropset: register the full set on the next retro_run(). */
void save_core_register_again(void) { again = 1; }
void save_core_register_now(void) { register_items(3); }
/* Run once, inside the next ask for save RAM's size. */
void save_core_in_ask(void (*fn)(void)) { in_ask = fn; }
void save_core_set_busy(int on) { busy = on; }
unsigned save_core_asks(void) { return asks; }
unsigned save_core_eep_ready(void) { return eep_ready; }
void save_core_snap_arm(void) { snap_armed = 1; }
/* The rate the next load reports. */
void save_core_set_fps(double rate) { fps = rate; }
/* The version the next retro_get_system_info() reports. */
void save_core_set_version(const char *v) { library_version = v; }
void save_core_set_boot_type(int other) { boot_type = other; }
void save_core_set_state_pad(int on) { state_pad = on; }

/* After @frames more retro_run() calls, register "card" at @path.
 * With @after_rollback (run-ahead), "run after" waits for the next
 * retro_unserialize(): the frames run before it in the same frame are
 * run-ahead's own, rolled back. */
void save_core_late_register(unsigned frames, const char *path,
      int after_rollback)
{
   strncpy(card_path, path, sizeof(card_path) - 1);
   late_after_rollback = after_rollback;
   late_rolled         = 0;
   late_frames         = (int)frames;
}

static void log_line(const char *line)
{
   size_t len = strlen(log_buf);
   if (len + strlen(line) + 2 > sizeof(log_buf))
   {
      fprintf(stderr, "FAIL save_core.c: the log is full at \"%s\"\n", line);
      fflush(NULL);
      abort();
   }
   strcpy(log_buf + len, line);
   strcat(log_buf, "\n");
}

static unsigned sum(const uint8_t *a, size_t n, const uint8_t *b, size_t m)
{
   unsigned s = 0;
   size_t i;
   for (i = 0; i < n; i++)
      s += a[i];
   for (i = 0; i < m; i++)
      s += b[i];
   return s;
}

static void RETRO_CALLCONV item_loaded(unsigned item)
{
   char line[64];
   if (in_set)
      log_line("loaded in set");
   snprintf(line, sizeof(line), "loaded %u %u", item, item == 0
         ? sum(wram, WRAM_SIZE, iram, IRAM_SIZE)
         : item == 1 ? sum(eep, EEP_SIZE, NULL, 0)
         : sum(card, CARD_SIZE, NULL, 0));
   log_line(line);
   if (rereg_loaded)
   {
      rereg_loaded = 0;
      register_items(2);
   }
   /* grow: item 0 over its kept tail, from inside loaded(). */
   if (item == 1 && moved && !grown && !strcmp(mode, "grow"))
   {
      grown = 1;
      register_items(2);
   }
}

static int wants_legacy(void)
{
   return !strcmp(mode, "convert") || !strcmp(mode, "refuse")
      || !strcmp(mode, "refuseall") || !strcmp(mode, "reregister")
      || !strcmp(mode, "fork");
}

static int cardswap(void)
{
   return !strcmp(mode, "cardswap");
}

static int net_mode(void)
{
   return !strncmp(mode, "net", 3);
}

static uint8_t *net_memory(unsigned item, size_t *len)
{
   *len = item == 0 ? WRAM_SIZE : item == 1 ? EEP_SIZE : CARD_SIZE;
   return item == 0 ? wram : item == 1 ? eep : card;
}

static size_t RETRO_CALLCONV net_blob_size(unsigned item)
{
   size_t len;
   net_memory(item, &len);
   return len;
}

static bool RETRO_CALLCONV net_blob_save(unsigned item, void *buf,
      size_t len)
{
   size_t have;
   const uint8_t *memory = net_memory(item, &have);
   if (len != have)
      return false;
   memcpy(buf, memory, len);
   return true;
}

static bool RETRO_CALLCONV net_blob_load(unsigned item, const void *buf,
      size_t len)
{
   size_t have;
   uint8_t *memory = net_memory(item, &have);
   if (len != have)
      return false;
   memcpy(memory, buf, len);
   return true;
}

static void RETRO_CALLCONV net_start(uint16_t id,
      retro_netpacket_send_t send, retro_netpacket_poll_receive_t poll)
{
   (void)id;
   (void)send;
   (void)poll;
}

static void RETRO_CALLCONV net_receive(const void *buf, size_t len,
      uint16_t id)
{
   (void)buf;
   (void)len;
   (void)id;
}

static void net_packets(void)
{
   struct retro_netpacket_callback cb;
   memset(&cb, 0, sizeof(cb));
   cb.start   = net_start;
   cb.receive = net_receive;
   environ_cb(RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE, &cb);
}

static int snap_mode(void)
{
   return !strcmp(mode, "snapflag") || !strcmp(mode, "snapleave");
}

/* Converts by filling wram with 0x33; "refuse" refuses the first
 * name, "refuseall" every one. */
static bool RETRO_CALLCONV item_legacy_load(unsigned item, unsigned index,
      const char *format, const void *buf, size_t len)
{
   char line[64];
   int take = strcmp(mode, "refuseall")
      && (strcmp(mode, "refuse") || index > 0);
   (void)item;
   (void)format;
   (void)buf;
   snprintf(line, sizeof(line), "legacy %u %u %s", index, (unsigned)len,
         take ? "taken" : "refused");
   log_line(line);
   if (!take)
      return false;
   memset(wram, 0x33, sizeof(wram));
   if (rereg_legacy)
   {
      rereg_legacy = 0;
      register_items(2);
   }
   return true;
}

static bool RETRO_CALLCONV item_can_snapshot(unsigned item)
{
   /* snap_mode(): a write on the core's thread, done by the call after;
    * after the unload, the power-off write still running on it */
   if (snap_mode() && !item)
   {
      bool ready = !unloading && !snap_armed;
      snap_armed = 0;
      log_line(ready ? "snap 1" : "snap 0");
      return ready;
   }
   if (!item)
      asks++;
   else if (item == 1 && !busy)
      eep_ready++;
   return !busy;
}

static void register_items(unsigned n)
{
   struct retro_save_interface iface;
   srm_segs[0].data = freed ? freed : wram;
   srm_segs[0].size = WRAM_SIZE;
   srm_segs[1].data = iram;
   srm_segs[1].size = IRAM_SIZE;
   eep_seg.data     = eep;
   eep_seg.size     = EEP_SIZE;
   card_seg.data    = card;
   card_seg.size    = CARD_SIZE;
   memset(items, 0, sizeof(items));
   items[0].id            = "srm";
   items[0].path          = "srm";
   items[0].storage       = RETRO_SAVE_STORAGE_FRONTEND_BUFFER;
   items[0].root          = RETRO_SAVE_ROOT_FRONTEND;
   items[0].segments      = srm_segs;
   items[0].num_segments  = 2;
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   items[0].flags         = freed ? 0 : RETRO_SAVE_FLAG_UNLOAD_WRITES;
   if (!strcmp(mode, "frozen"))
      items[0].flags       = unloading ? 0 : RETRO_SAVE_FLAG_UNLOAD_WRITES;
   if (!strcmp(mode, "snapflag"))
      items[0].flags       = unloading ? RETRO_SAVE_FLAG_UNLOAD_WRITES : 0;
   items[1]               = items[0];
   items[1].id            = "eep";
   items[1].path          = "eep";
   items[1].segments      = &eep_seg;
   items[1].num_segments  = 1;
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[1].flags         = !strcmp(mode, "frozen") && unloading
      ? RETRO_SAVE_FLAG_UNLOAD_WRITES : 0;
   /* steep<g|s>: eep, per-game or shared, is kept in states; steepsf
    * and steepgf have can_snapshot, steepsr registers again in
    * retro_unserialize() */
   if (!strncmp(mode, "steep", 5))
   {
      items[1].scope          = mode[5] == 's'
         ? RETRO_SAVE_SCOPE_SHARED : RETRO_SAVE_SCOPE_GAME;
      items[1].state_relation = RETRO_SAVE_STATE_LOAD_OVERWRITES;
   }
   if (wants_legacy())
      items[0].legacy_paths = legacy_names;
   if (!strcmp(mode, "exact"))
      items[0].flags       |= RETRO_SAVE_FLAG_EXACT_SIZE;
   /* Two writers for one file: the newcomer is left out. */
   if (conflicting)
      items[1].path         = "srm";
   /* Refused: two items with one id. */
   if (dup_id)
      items[1].id           = "srm";
   /* Another id at item 0's file: another tag, or a cart moving port. */
   if (     !strcmp(mode, "typechange") || !strcmp(mode, "typewait")
         || !strncmp(mode, "typelost", 8) || !strcmp(mode, "typeretire")
         || !strcmp(mode, "roots") || !strcmp(mode, "initname")
         || !strcmp(mode, "typeboot") || !strcmp(mode, "typelate"))
   {
      items[0].format       = moved ? "save_core:b" : "save_core:a";
      items[0].id           = moved ? "srm2" : "srm";
   }
   if (!strcmp(mode, "initname"))
   {
      items[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
      items[0].path          = init_path;
      items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   }
   /* roots: the item beside the content. */
   if (!strcmp(mode, "roots"))
   {
      items[0].root          = RETRO_SAVE_ROOT_CONTENT_DIR;
      items[0].path          = "roots.sav";
      items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   }
   if (!strcmp(mode, "tpakmove"))
   {
      items[0].format       = "gb:sram";
      items[0].id           = moved ? "tpak2" : "tpak1";
      items[0].port         = moved ? 2 : 1;
   }
   if (!strcmp(mode, "grow"))
   {
      items[0].num_segments = grown ? 2 : 1;
      items[1].path         = moved ? "eep2" : "eep";
   }
   /* dotitem: the eep's name has a dot; fixeditem: the core names it */
   if (!strcmp(mode, "dotitem"))
      items[1].path         = "pak1.mpk";
   if (!strcmp(mode, "fixeditem"))
   {
      items[1].root         = RETRO_SAVE_ROOT_SAVE_DIR;
      items[1].path         = "memcards/shared.mcd";
   }
   items[2]               = items[1];
   if (departed)
      items[0]            = items[1];
   items[2].id            = "card";
   items[2].path          = card_path;
   items[2].root          = RETRO_SAVE_ROOT_ABSOLUTE;
   items[2].segments      = &card_seg;
   if (cardswap())
      items[2].state_relation = RETRO_SAVE_STATE_LOAD_OVERWRITES;
   memset(&iface, 0, sizeof(iface));
   if (net_mode())
   {
      unsigned i;
      items[0].root          = RETRO_SAVE_ROOT_SYSTEM_DIR;
      items[0].path          = "cart.sav";
      items[0].num_segments  = 1;
      items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
      items[0].legacy_paths  = net_legacy;
      items[1].root          = RETRO_SAVE_ROOT_CONTENT_DIR;
      items[1].path          = "cart.sav";
      for (i = 0; !strcmp(mode, "netblob") && i < 3; i++)
      {
         items[i].storage      = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
         items[i].segments     = NULL;
         items[i].num_segments = 0;
      }
      iface.blob_size = net_blob_size;
      iface.blob_save = net_blob_save;
      iface.blob_load = net_blob_load;
   }
   iface.interface_version = no_version ? 0 : 1;
   iface.num_items         = srm_left ? n - 1 : n;
   iface.item_size         = sizeof(items[0]);
   iface.items             = srm_left ? items + 1 : items;
   iface.loaded            = item_loaded;
   iface.can_snapshot      = strcmp(mode, "snapshot") && strcmp(mode, "cap")
      && strcmp(mode, "steepsf") && strcmp(mode, "steepgf") && !snap_mode()
      ? NULL : item_can_snapshot;
   iface.legacy_load       = wants_legacy() ? item_legacy_load : NULL;
   /* issues: an item with no file, left out; the core reads why. */
   if (!strcmp(mode, "issues"))
      items[1].path        = NULL;
   in_set                  = 1;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_SAVE_INTERFACE, &iface))
      log_line("registration refused");
   in_set                  = 0;
   if (     (!strcmp(mode, "issues") || !strncmp(mode, "ask", 3))
         && front.get_issues)
   {
      const struct retro_save_issue *issues = NULL;
      unsigned i, count = front.get_issues(&issues);
      for (i = 0; i < count; i++)
      {
         char line[64];
         snprintf(line, sizeof(line), "issue %u %u %u", issues[i].item,
               issues[i].field, issues[i].verdict);
         log_line(line);
      }
   }
}


#define PAIR_SAV 0x101
static const struct retro_subsystem_memory_info pair_memory[] = {
   { "sav", PAIR_SAV } };
static const struct retro_subsystem_rom_info pair_roms[] = {
   { "B", "bin", true, false, true, pair_memory, 1 } };
static const struct retro_subsystem_info pair[] = {
   { "Pair", "pair", pair_roms, 1, 1 },
   { NULL, NULL, NULL, 0, 0 } };

void retro_set_environment(retro_environment_t cb)
{
   bool no_game = false;
   environ_cb   = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
   cb(RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO, (void*)pair);
}
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }

void retro_init(void)
{
   const char *path = getenv("SAVE_CORE_INIT_ITEM");
   if (!path)
      return;
   strncpy(init_path, path, sizeof(init_path) - 1);
   strcpy(mode, "initname");
   moved = 0;
   log_line("init named");
   register_items(1);
}

/* The frontend's last write must have read the buffers already. */
void retro_deinit(void)
{
   memset(wram, 0xee, sizeof(wram));
   memset(iram, 0xee, sizeof(iram));
   memset(eep, 0xee, sizeof(eep));
   memset(card, 0xee, sizeof(card));
   log_line("deinit");
}

unsigned retro_api_version(void) { return RETRO_API_VERSION; }

/* SAVE_CORE_IN_MEMORY set: the content comes in memory.
 * SAVE_CORE_ARCHIVE set: the core takes zip archives itself. */
void retro_get_system_info(struct retro_system_info *info)
{
   bool in_memory = getenv("SAVE_CORE_IN_MEMORY") != NULL;
   bool archive   = getenv("SAVE_CORE_ARCHIVE") != NULL;
   memset(info, 0, sizeof(*info));
   info->library_name     = "save_core";
   info->library_version  = library_version;
   if (in_memory)
      info->valid_extensions = archive ? "bin|ips|zip" : "bin|ips";
   else
      info->valid_extensions = archive ? "bin|zip" : "bin";
   info->need_fullpath    = !in_memory;
   info->block_extract    = archive;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->geometry.base_width   = 16;
   info->geometry.base_height  = 16;
   info->geometry.max_width    = 16;
   info->geometry.max_height   = 16;
   info->timing.fps            = fps;
   info->timing.sample_rate    = 48000.0;
}

void retro_set_controller_port_device(unsigned port, unsigned device) { (void)port; (void)device; }
void retro_reset(void) { }

/* "run after": the next retro_run() after a mid-game registration,
 * which loaded() must come before. */
void retro_run(void)
{
   if (!ran)
      log_line("run");
   if (!ran && !strcmp(mode, "conflict"))
   {
      conflicting = 1;
      register_items(2);
      register_items(2);
      conflicting = 0;
   }
   if (!ran && (!strcmp(mode, "typechange") || !strcmp(mode, "typewait")
            || !strncmp(mode, "typelost", 8) || !strcmp(mode, "typeretire")
            || !strcmp(mode, "tpakmove") || !strcmp(mode, "grow")))
   {
      /* tpakmove, typewait, typelost, typeretire: a change the move
       * must not read over. */
      if (     !strcmp(mode, "tpakmove") || !strcmp(mode, "typewait")
            || !strncmp(mode, "typelost", 8) || !strcmp(mode, "typeretire"))
         wram[1] = 0x44;
      moved = 1;
      register_items(2);
   }
   if (!ran && !strcmp(mode, "depart"))
   {
      wram[1]  = 0x44;
      departed = 1;
      register_items(1);
   }
   if (!ran && (!strcmp(mode, "dropset") || !strcmp(mode, "dropnow")))
   {
      wram[1] = 0x44;
      dup_id  = 1;
      register_items(2);
      dup_id  = 0;
      /* dropnow: the full set again at once. */
      if (!strcmp(mode, "dropnow"))
         register_items(2);
   }
   /* typeretire, once asked: a change, then a refused set ends the
    * marked item while its worker owes the copy. */
   if (again && !strcmp(mode, "typeretire"))
   {
      again       = 0;
      wram[2]     = 0x66;
      no_version  = 1;
      register_items(2);
      no_version  = 0;
      log_line("dropped");
   }
   /* typelate, once asked: the move, the image as it is */
   if (again && !strcmp(mode, "typelate"))
   {
      again = 0;
      moved = 1;
      register_items(2);
      log_line("moved");
   }
   if (again)
   {
      again = 0;
      log_line("register again");
      register_items(net_mode() ? 3 : 2);
   }
   if (     runs++ == 1
         && (!strcmp(mode, "grow") || !strcmp(mode, "tpakmove")))
      log_line("run again");
   ran = 1;
   if (late_frames > 0 && --late_frames == 0)
   {
      late_frames = -1;
      late_run    = 1;
      log_line("register card");
      register_items(3);
      /* The new card's memory starts blank */
      if (cardswap())
         memset(card, 0, sizeof(card));
   }
   else if (late_run && (!late_after_rollback || late_rolled))
   {
      late_run = 0;
      log_line("run after");
   }
   state[0]++;
   if (multi_cb)
      multi_cb(quad, 16, 4, RETRO_AUDIO_LAYOUT_QUAD);
   video_cb(frame, 16, 16, 16 * sizeof(uint32_t));
}

static int steep(void) { return !strncmp(mode, "steep", 5); }

uint8_t *save_core_eep(void) { return eep; }

/* A state without the save items, for run-ahead; steep keeps eep, and
 * cardswap the card. */
size_t retro_serialize_size(void)
{
   return state_pad ? STATE_PAD : sizeof(state) + (steep() ? EEP_SIZE : 0)
      + (cardswap() ? CARD_SIZE : 0);
}

bool retro_serialize(void *data, size_t size)
{
   if (size < sizeof(state))
      return false;
   memset(data, 0, size);
   memcpy(data, state, sizeof(state));
   if (steep() && size >= sizeof(state) + EEP_SIZE)
      memcpy((uint8_t*)data + sizeof(state), eep, EEP_SIZE);
   if (cardswap() && size >= sizeof(state) + CARD_SIZE)
      memcpy((uint8_t*)data + sizeof(state), card, CARD_SIZE);
   return true;
}

bool retro_unserialize(const void *data, size_t size)
{
   unserializes++;
   if (size < sizeof(state))
      return false;
   memcpy(state, data, sizeof(state));
   if (steep() && size >= sizeof(state) + EEP_SIZE)
      memcpy(eep, (const uint8_t*)data + sizeof(state), EEP_SIZE);
   if (cardswap() && size >= sizeof(state) + CARD_SIZE)
      memcpy(card, (const uint8_t*)data + sizeof(state), CARD_SIZE);
   if (!strcmp(mode, "steepsr"))
      register_items(2);
   if (late_run)
      late_rolled = 1;
   return true;
}
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned i, bool e, const char *c) { (void)i; (void)e; (void)c; }

static void check_file(const char *content_path)
{
   char text[512];
   char line[64];
   size_t n;
   int byte;
   FILE *f = fopen(content_path, "rb");
   if (!f)
      return;
   n = fread(text, 1, sizeof(text) - 1, f);
   fclose(f);
   text[n] = '\0';
   if (!strncmp(text, "mode:", 5))
   {
      strncpy(mode, text + 5, sizeof(mode) - 1);
      rereg_legacy = rereg_loaded = !strcmp(mode, "reregister");
      return;
   }
   if (strncmp(text, "check:", 6))
      return;
   byte = -1;
   if ((f = fopen(text + 6, "rb")))
   {
      byte = fgetc(f);
      fclose(f);
   }
   snprintf(line, sizeof(line), "check %02x", byte & 0xff);
   log_line(line);
}

bool retro_load_game(const struct retro_game_info *game)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   struct retro_save_frontend_interface fi;
   const char *base;
   char line[600];

   ran         = 0;
   special     = 0;
   unloading   = 0;
   runs        = 0;
   busy        = 0;
   eep_ready   = 0;
   moved       = 0;
   grown       = 0;
   departed    = 0;
   late_frames = -1;
   late_run    = 0;
   multi_cb    = NULL;
   mode[0]     = '\0';
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   memset(eep, 0, sizeof(eep));
   memset(card, 0, sizeof(card));
   memset(rtc, 0, sizeof(rtc));
   base = game && game->path ? strrchr(game->path, '/') : NULL;
   snprintf(line, sizeof(line), "load %s", base ? base + 1 : "?");
   log_line(line);
   if (game && game->path)
      check_file(game->path);
   /* fresh: save RAM holds this before the load */
   if (!strcmp(mode, "fresh"))
   {
      memset(wram, 0x5a, sizeof(wram));
      memset(iram, 0x5a, sizeof(iram));
   }
   if (     !strcmp(mode, "free")
         && !(freed = (uint8_t*)calloc(1, WRAM_SIZE)))
      return false;

   if (!strcmp(mode, "quad"))
   {
      struct retro_audio_sample_multi_callback cb;
      memset(&cb, 0, sizeof(cb));
      if (environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_MULTI, &cb))
         multi_cb = cb.batch_int16;
   }

   memset(&fi, 0, sizeof(fi));
   fi.interface_version = 1;
   fi.storage_kinds     =
      RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_FRONTEND_BUFFER);
   fi.item_flags        = RETRO_SAVE_FLAG_EXACT_SIZE
      | RETRO_SAVE_FLAG_UNLOAD_WRITES;
   fi.features          = RETRO_SAVE_FEATURE_LEGACY_LOAD;
   memset(&front, 0, sizeof(front));
   /* nosram: no save RAM reported either */
   if (!strcmp(mode, "oldcore") || !strcmp(mode, "nosram"))
      log_line("old core");
   /* noget: a SET with no GET before it. */
   else if (!strcmp(mode, "noget"))
      register_items(2);
   else if (!environ_cb(RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE, &fi)
         || fi.instance != RETRO_SAVE_INSTANCE_PRIMARY)
      log_line("no save interface");
   else
   {
      front = fi;
      /* initname: another type than retro_init() named. */
      if (!strcmp(mode, "initname"))
         moved = 1;
      if (!strcmp(mode, "typeboot"))
         moved = boot_type;
      if (net_mode() && base)
         snprintf(card_path, sizeof(card_path), "%.*sabs/cart.sav",
               (int)(base + 1 - game->path), game->path);
      if (!strcmp(mode, "netpackb"))
         net_packets();
      register_items(net_mode() ? 3 : 2);
      if (!strcmp(mode, "netpack"))
         net_packets();
      /* roots: the type changes before the content's folders are set. */
      if (!strcmp(mode, "roots"))
      {
         moved = 1;
         register_items(2);
      }
   }
   return environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
}

/* "pair": its one rom as a game, its memory save RAM's */
bool retro_load_game_special(unsigned t, const struct retro_game_info *g, size_t n)
{
   if (t != pair[0].id || n != 1 || !retro_load_game(g))
      return false;
   special = 1;
   return true;
}

/* An emulated power-off that writes the save, and a change to the eep
 * item, whose image is taken before. */
void retro_unload_game(void)
{
   unloading = 1;
   if (!strcmp(mode, "snapflag") || !strcmp(mode, "frozen"))
      register_items(2);
   wram[0] = 0x5a;
   if (!strcmp(mode, "snapleave") || !strcmp(mode, "frozen"))
   {
      srm_left = 1;
      register_items(2);
      srm_left = 0;
   }
   if (!strcmp(mode, "frozen"))
      wram[1] = 0x6b;
   eep[0]  = 0xa5;
   if (freed)
   {
      memset(freed, 0xdd, WRAM_SIZE);
      memset(iram, 0xdd, sizeof(iram));
      free(freed);
      freed = NULL;
   }
   log_line("unload");
}

unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }

static void memory_asked(unsigned id, const char *by)
{
   /* The call that has registered: the core stays loaded across modes */
   static const char *asked;
   if (     id == RETRO_MEMORY_SAVE_RAM && !in_set && asked != by
         && !strcmp(mode, by))
   {
      asked = by;
      log_line(by);
      register_items(3);
   }
}

/* Save RAM keeps answering for the frontend's other users. */
void *retro_get_memory_data(unsigned id)
{
   memory_asked(id, "askdata");
   if (id == PAIR_SAV)
      return special ? wram : NULL;
   if (id == RETRO_MEMORY_RTC)
      return strcmp(mode, "rtc") ? NULL : rtc;
   return id == RETRO_MEMORY_SAVE_RAM && strcmp(mode, "nosram") ? wram : NULL;
}
size_t retro_get_memory_size(unsigned id)
{
   if (id == RETRO_MEMORY_SAVE_RAM && in_ask)
   {
      void (*fn)(void) = in_ask;
      in_ask           = NULL;
      fn();
   }
   memory_asked(id, "asksize");
   if (id == PAIR_SAV)
      return special ? WRAM_SIZE : 0;
   if (id == RETRO_MEMORY_RTC)
      return strcmp(mode, "rtc") ? 0 : sizeof(rtc);
   return id == RETRO_MEMORY_SAVE_RAM && strcmp(mode, "nosram")
      ? WRAM_SIZE : 0;
}
