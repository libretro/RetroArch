/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include "../d3d11_video_decode/d3d11_video_decode_test_data.h"
#include "h264_wrap_data.h"

static PFN_vkCmdDecodeVideoKHR h264_host_decode;
static VkVideoDecodeH264PictureInfoKHR h264_host_picture;

static void VKAPI_CALL h264_host_lifetime(VkCommandBuffer command,
      const VkVideoDecodeInfoKHR *info)
{
   VkVideoDecodeInfoKHR copy = *info;
   h264_host_picture = *(const VkVideoDecodeH264PictureInfoKHR*)info->pNext;
   copy.pNext = &h264_host_picture;
   h264_host_decode(command, &copy);
   h264_host_picture.pStdPictureInfo = NULL;
}

static unsigned h264_hash_capacity = 64;

static int h264_hash(rh264_video *v, uint32_t *hash, unsigned *count)
{
   unsigned plane;
   uint32_t value = UINT32_C(2166136261);
   if (*count >= h264_hash_capacity) return 0;
   for (plane = 0; plane < 3; plane++)
   {
      int stride, width, height, x, y;
      const uint8_t *data = rh264_video_plane(v, (int)plane, &stride, &width, &height);
      if (!data) return 0;
      value = (value ^ (unsigned)width) * UINT32_C(16777619);
      value = (value ^ (unsigned)height) * UINT32_C(16777619);
      for (y = 0; y < height; y++)
         for (x = 0; x < width; x++) value = (value ^ data[y * stride + x]) * UINT32_C(16777619);
   }
   hash[(*count)++] = value;
   return 1;
}

static int h264_decode_fixture(const uint8_t *data, size_t size, int hardware,
      uint32_t *hash, unsigned *count)
{
   rmp4_t *mp4 = rmp4_open_memory(data, size);
   rh264_video *v = rh264_video_open();
   rmp4_packet packet;
   int selected = -1, i, ret, ok = 0;
   unsigned tries;
   *count = 0;
   if (!mp4 || !v) goto done;
   if (hardware) rh264_video_set_hw_readback(v, 1);
   for (i = 0; i < rmp4_num_tracks(mp4); i++)
   {
      const rmp4_track *track = rmp4_get_track(mp4, i);
      if (track->codec != RMP4_CODEC_H264) continue;
      if (rh264_video_set_extradata(v, track->codec_private, track->codec_private_size)) goto done;
      selected = i; break;
   }
   if (selected < 0) goto done;
   while ((ret = rmp4_read_packet(mp4, &packet)) == 1)
   {
      if (packet.track != selected) continue;
      tries = 0;
      do
      {
         ret = rh264_video_decode(v, packet.data, packet.size);
         if (ret == 2) vkDeviceWaitIdle(vvd.device);
      } while (ret == 2 && ++tries < 1024);
      if (ret < 0 || ret == 2 || (ret == 1 && !h264_hash(v, hash, count))) goto done;
   }
   if (ret < 0) goto done;
   while ((ret = rh264_video_drain(v)) >= 0)
      if (!h264_hash(v, hash, count)) goto done;
   ok = *count && (!hardware || rh264_video_is_hw(v));
done:
   vkDeviceWaitIdle(vvd.device);
   rh264_video_close(v); rmp4_close(mp4);
   return ok;
}

static int h264_external_regression(void)
{
   const char *path = getenv("H264_CONFORMANCE_MP4");
   FILE *file;
   uint8_t *data;
   long length;
   unsigned cpu_count = 0, gpu_count = 0;
   uint32_t *cpu, *gpu;
   int ok;
   if (!path) return 1;
   file = fopen(path, "rb");
   if (!file) return 0;
   if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0
         || length > 64 * 1024 * 1024 || fseek(file, 0, SEEK_SET))
   { fclose(file); return 0; }
   data = (uint8_t*)malloc((size_t)length);
   if (!data) { fclose(file); return 0; }
   ok = fread(data, 1, (size_t)length, file) == (size_t)length;
   fclose(file);
   cpu = (uint32_t*)calloc(2048, sizeof(*cpu));
   if (!cpu) { free(data); return 0; }
   gpu = cpu + 1024;
   h264_hash_capacity = 1024;
   if (ok)
      ok = h264_decode_fixture(data, (size_t)length, 0, cpu, &cpu_count)
         && h264_decode_fixture(data, (size_t)length, 1, gpu, &gpu_count)
         && cpu_count == gpu_count && !memcmp(cpu, gpu, cpu_count * sizeof(*cpu));
   if (!ok)
   {
      unsigned i;
      printf("External frames CPU=%u GPU=%u\n", cpu_count, gpu_count);
      for (i = 0; i < cpu_count && i < gpu_count; i++)
         if (cpu[i] != gpu[i]) printf("Frame %u differs: %08x %08x\n", i, cpu[i], gpu[i]);
   }
   h264_hash_capacity = 64;
   free(cpu);
   free(data);
   printf("Vulkan H.264 external regression: %s\n", ok ? "PASS" : "FAIL");
   return ok;
}

static int h264_regression(void)
{
   static const struct { const char *name; const uint8_t *data; size_t size; } streams[] = {
#define STREAM(n) { #n, stream_##n, sizeof(stream_##n) }
      STREAM(baseline), STREAM(main_bpyr), STREAM(high_slices), STREAM(high_jvt), STREAM(high_cqm), STREAM(cropped), STREAM(frame_wrap), STREAM(main_wrap), STREAM(main_b_wrap), STREAM(high_wrap), STREAM(aac_first_bframes), STREAM(legacy_ctts)
#undef STREAM
   };
   unsigned i, cpu_count, gpu_count;
   uint32_t cpu[64], gpu[64];
   int ok = 1;
   int host_lifetime = getenv("H264_TEST_HOST_LIFETIME") != NULL;
   if (host_lifetime)
   {
      puts("Vulkan H.264 host-lifetime conformance enabled");
      fflush(stdout);
      h264_host_decode = vvd.cmd_decode;
      vvd.cmd_decode = h264_host_lifetime;
   }
   for (i = 0; i < sizeof(streams) / sizeof(streams[0]); i++)
   {
      int pass = h264_decode_fixture(streams[i].data, streams[i].size, 0, cpu, &cpu_count)
         && h264_decode_fixture(streams[i].data, streams[i].size, 1, gpu, &gpu_count)
         && cpu_count == gpu_count && !memcmp(cpu, gpu, cpu_count * sizeof(*cpu));
      if ((streams[i].data == stream_frame_wrap
               || streams[i].data == stream_main_wrap
               || streams[i].data == stream_high_wrap
               || streams[i].data == stream_aac_first_bframes
               || streams[i].data == stream_legacy_ctts) && cpu_count != 48) pass = 0;
      if (streams[i].data == stream_main_b_wrap && cpu_count != 60) pass = 0;
      printf("Vulkan H.264 regression %s: %s\n", streams[i].name, pass ? "PASS" : "FAIL");
      if (!pass) ok = 0;
   }
   if (!h264_external_regression()) ok = 0;
   if (host_lifetime) vvd.cmd_decode = h264_host_decode;
   return ok;
}
