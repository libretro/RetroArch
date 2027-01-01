/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Build with cc -shared -fPIC -Ilibretro-common/include transfer_core.c
 * -o transfer_libretro.so and run with a small .bin file. Drop or paste
 * files/text to select the first string, then copy or Ctrl-drag to return it. Images
 * turn the screen blue. No received path or URL is opened. */
#include <stdio.h>
#include <string.h>
#include <libretro.h>

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static unsigned short fb[64 * 48];

void retro_set_environment(retro_environment_t cb)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_RGB565;
   environ_cb = cb;
   cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
}
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }
static char selection[4096] = "Transfer sample";
static size_t binary_size;

static void RETRO_CALLCONV transfer(struct retro_transfer *event)
{
   unsigned i;
   unsigned short color = 0x001f;
   fprintf(stderr, "Transfer action=%u format=%u bytes=%lu at %d,%d\n",
         event->action, event->format, (unsigned long)event->size,
         event->x, event->y);
   if (event->action == RETRO_TRANSFER_COPY)
   {
      event->format = binary_size ? RETRO_TRANSFER_BINARY : RETRO_TRANSFER_TEXT;
      event->data = selection;
      event->size = binary_size ? binary_size : strlen(selection) + 1;
      color = 0xf800;
   }
   else
   {
      struct retro_transfer source = {0};
      if (event->format == RETRO_TRANSFER_TEXT ||
            event->format == RETRO_TRANSFER_FILES)
      {
         size_t n = strlen((const char*)event->data);
         if (n >= sizeof(selection))
            return;
         memcpy(selection, event->data, n + 1);
         binary_size = 0;
         color = 0x07e0;
         source.format = RETRO_TRANSFER_TEXT;
         source.data = selection;
         source.size = n + 1;
      }
      else if (event->format == RETRO_TRANSFER_BINARY &&
            event->size <= sizeof(selection))
      {
         binary_size = event->size;
         memcpy(selection, event->data, binary_size);
      }
      else if (event->format == RETRO_TRANSFER_IMAGE && event->size >= 8 &&
            !memcmp(event->data, "\211PNG\r\n\032\n", 8))
         source = *event;
      environ_cb(RETRO_ENVIRONMENT_SET_DRAG_SOURCE, NULL);
      if (source.data)
         environ_cb(RETRO_ENVIRONMENT_SET_DRAG_SOURCE, &source);
   }
   for (i = 0; i < sizeof(fb) / sizeof(*fb); i++)
      fb[i] = color;
}

void retro_init(void)
{
   struct retro_transfer_callback cb = {
      RETRO_TRANSFER_DROP | RETRO_TRANSFER_COPY | RETRO_TRANSFER_PASTE,
      transfer
   };
   if (!environ_cb(RETRO_ENVIRONMENT_SET_TRANSFER_CALLBACK, &cb))
      fprintf(stderr, "Transfer callback unavailable\n");
   else if (!environ_cb(RETRO_ENVIRONMENT_SET_TRANSFER_MIME,
            (void*)"application/x-libretro-sample"))
      fprintf(stderr, "Transfer MIME unavailable\n");
}
void retro_deinit(void) { }
unsigned retro_api_version(void) { return RETRO_API_VERSION; }
void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "Transfer sample";
   info->library_version  = "1";
   info->valid_extensions = "bin";
}
void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->timing.fps            = 60.0;
   info->timing.sample_rate    = 48000.0;
   info->geometry.base_width   = 64;
   info->geometry.base_height  = 48;
   info->geometry.max_width    = 64;
   info->geometry.max_height   = 48;
   info->geometry.aspect_ratio = 4.0f / 3.0f;
}
void retro_set_controller_port_device(unsigned port, unsigned device) { (void)port; (void)device; }
void retro_reset(void) { }
void retro_run(void) { if (video_cb) video_cb(fb, 64, 48, 64 * 2); }
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t size) { (void)data; (void)size; return false; }
bool retro_unserialize(const void *data, size_t size) { (void)data; (void)size; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned index, bool enabled, const char *code) { (void)index; (void)enabled; (void)code; }
bool retro_load_game(const struct retro_game_info *game) { return game != NULL; }
bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num) { (void)type; (void)info; (void)num; return false; }
void retro_unload_game(void) { }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
