/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
/* A compute shader of Vulkan's GLSL as a .metallib, by the compiler that
 * makes Metal's binaries of slang passes as they load
 * (libretro-common/gfx/shaders/rslc_air.c): for the kernels RetroArch
 * ships, whose binaries are committed. Needs no Mac.
 *
 *   glsl_air macos|ios <in.comp> <out.metallib>
 *
 * macos loads from macOS 10.13, ios from iOS and tvOS 11. A buffer's or a
 * texture's index in Metal is its binding; the function is main0.
 * tools/air_kernels.py builds this and runs it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gfx/shaders/rslc.h>
#include <streams/file_stream.h>
#include <features/features_cpu.h>

/* lrc_hash.c asks what the processor has, and can hash a file */
uint64_t cpu_features_get(void) { return 0; }
RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{
   (void)path; (void)mode; (void)hints;
   return NULL;
}
int64_t filestream_read(RFILE *stream, void *data, int64_t len)
{
   (void)stream; (void)data; (void)len;
   return -1;
}
int64_t filestream_view(RFILE *stream, int64_t len, const uint8_t **ptr)
{
   (void)stream; (void)len; (void)ptr;
   return -1;
}
int filestream_close(RFILE *stream) { (void)stream; return 0; }

int main(int argc, char **argv)
{
   struct rslc_opts opts;
   struct rslc_result result;
   char err[1024];
   char *source = NULL;
   long size    = 0;
   FILE *file;
   int ok;
   if (argc != 4 || (strcmp(argv[1], "macos") && strcmp(argv[1], "ios")))
   {
      fprintf(stderr, "Usage: glsl_air macos|ios <in.comp> <out.metallib>\n");
      return 2;
   }
   file = fopen(argv[2], "rb");
   if (file && !fseek(file, 0, SEEK_END) && (size = ftell(file)) > 0)
      source = (char*)malloc((size_t)size);
   ok = source && !fseek(file, 0, SEEK_SET) && fread(source, 1, (size_t)size, file) == (size_t)size;
   if (file)
      fclose(file);
   if (!ok)
   {
      fprintf(stderr, "%s: cannot be read\n", argv[2]);
      return 1;
   }
   memset(&opts, 0, sizeof(opts));
   memset(&result, 0, sizeof(result));
   err[0]       = '\0';
   opts.dst     = RSLC_DST_AIR;
   opts.version = strcmp(argv[1], "ios") ? RSLC_AIR_MACOS : RSLC_AIR_IOS;
   opts.err     = err;
   opts.err_cap = sizeof(err);
   if (!rslc_compile(source, (size_t)size, RSLC_STAGE_COMPUTE, &opts, &result))
   {
      fprintf(stderr, "%s: %s\n", argv[2], err);
      return 1;
   }
   file = fopen(argv[3], "wb");
   ok   = file && fwrite(result.spirv, sizeof(uint32_t), result.spirv_len, file) == result.spirv_len;
   if (file && fclose(file))
      ok = 0;
   if (!ok)
      fprintf(stderr, "%s: cannot be written\n", argv[3]);
   rslc_result_free(&result, &opts);
   free(source);
   return !ok;
}
