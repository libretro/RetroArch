/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RETROARCH_GL_NVDEC_H
#define RETROARCH_GL_NVDEC_H
#if defined(_WIN32) && !defined(__WINRT__) && !defined(HAVE_OPENGLES) \
      && (defined(HAVE_D3D11) || defined(HAVE_D3D12)) \
      && (defined(HAVE_RMP4) || defined(HAVE_RWEBM)) && defined(HAVE_GL_PLANAR)
#define HAVE_GL_NVDEC
#include "d3d11_video_decode.h"
#include "../video_driver.h"
#include "../../verbosity.h"
#include <gfx/gl_capabilities.h>

typedef void (*gl_nvdec_proc_t)(void);
typedef gl_nvdec_proc_t (*gl_nvdec_get_t)(const char*);
typedef void (APIENTRY *gl_nvdec_create_memory_t)(GLsizei, GLuint*);
typedef void (APIENTRY *gl_nvdec_delete_memory_t)(GLsizei, const GLuint*);
typedef void (APIENTRY *gl_nvdec_import_memory_t)(GLuint, uint64_t, GLenum, void*);
typedef void (APIENTRY *gl_nvdec_memory_parameter_t)(GLuint, GLenum, const GLint*);
typedef void (APIENTRY *gl_nvdec_storage_t)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, uint64_t);
typedef void (APIENTRY *gl_nvdec_luid_t)(GLenum, GLubyte*);
typedef void (APIENTRY *gl_nvdec_gen_sem_t)(GLsizei, GLuint*);
typedef void (APIENTRY *gl_nvdec_delete_sem_t)(GLsizei, const GLuint*);
typedef void (APIENTRY *gl_nvdec_import_sem_t)(GLuint, GLenum, void*);
typedef void (APIENTRY *gl_nvdec_sem_value_t)(GLuint, GLenum, const uint64_t*);
typedef void (APIENTRY *gl_nvdec_sem_command_t)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*);

typedef struct gl_nvdec
{
   gl_nvdec_create_memory_t CreateMemory;
   gl_nvdec_delete_memory_t DeleteMemory;
   gl_nvdec_import_memory_t ImportMemory;
   gl_nvdec_memory_parameter_t MemoryParameter;
   gl_nvdec_storage_t Storage;
   gl_nvdec_luid_t GetLuid;
   gl_nvdec_gen_sem_t GenSem;
   gl_nvdec_delete_sem_t DeleteSem;
   gl_nvdec_import_sem_t ImportSem;
   gl_nvdec_sem_value_t SemValue;
   gl_nvdec_sem_command_t Wait, Signal;
   struct { uint64_t handle; GLuint memory, texture; } image[8];
   struct { uint64_t handle; GLuint name; } semaphore[12];
   void *owner;
   unsigned layout, images, semaphores;
   GLuint fbo;
   bool available, decoder;
} gl_nvdec_t;

static void gl_nvdec_clear(gl_nvdec_t *n)
{
   unsigned i;
   for (i = 0; i < n->images; i++)
   {
      glDeleteTextures(1, &n->image[i].texture);
      n->DeleteMemory(1, &n->image[i].memory);
   }
   for (i = 0; i < n->semaphores; i++) n->DeleteSem(1, &n->semaphore[i].name);
   n->images = n->semaphores = 0;
}

static void gl_nvdec_free(gl_nvdec_t *n)
{
   if (!n) return;
   gl_nvdec_clear(n);
   if (n->fbo) glDeleteFramebuffers(1, &n->fbo);
   if (n->decoder) d3d11_video_decode_deinit();
   memset(n, 0, sizeof(*n));
}

/* The context owner probes immutable identity/capabilities once. No GL call
 * or adapter probing is needed by get_device on another thread. */
static void gl_nvdec_init(gl_nvdec_t *n, gl_nvdec_get_t get, unsigned mode)
{
   uint8_t luid[8];
   if (!n || !get || !gl_query_extension("EXT_memory_object_win32")
         || !gl_query_extension("EXT_semaphore_win32"))
   {
      if (mode == VIDEO_HW_DECODE_NVDEC)
         RARCH_WARN("[GL] NVDEC interop extensions unavailable.\n");
      return;
   }
#define GL_NVD_LOAD(member, type, symbol) \
   n->member = (type)get(symbol); \
   if (!n->member) \
   { \
      if (mode == VIDEO_HW_DECODE_NVDEC) \
         RARCH_WARN("[GL] Missing " symbol ".\n"); \
      return; \
   }
   GL_NVD_LOAD(CreateMemory, gl_nvdec_create_memory_t, "glCreateMemoryObjectsEXT")
   GL_NVD_LOAD(DeleteMemory, gl_nvdec_delete_memory_t, "glDeleteMemoryObjectsEXT")
   GL_NVD_LOAD(ImportMemory, gl_nvdec_import_memory_t, "glImportMemoryWin32HandleEXT")
   GL_NVD_LOAD(MemoryParameter, gl_nvdec_memory_parameter_t, "glMemoryObjectParameterivEXT")
   GL_NVD_LOAD(Storage, gl_nvdec_storage_t, "glTexStorageMem2DEXT")
   GL_NVD_LOAD(GetLuid, gl_nvdec_luid_t, "glGetUnsignedBytevEXT")
   GL_NVD_LOAD(GenSem, gl_nvdec_gen_sem_t, "glGenSemaphoresEXT")
   GL_NVD_LOAD(DeleteSem, gl_nvdec_delete_sem_t, "glDeleteSemaphoresEXT")
   GL_NVD_LOAD(ImportSem, gl_nvdec_import_sem_t, "glImportSemaphoreWin32HandleEXT")
   GL_NVD_LOAD(SemValue, gl_nvdec_sem_value_t, "glSemaphoreParameterui64vEXT")
   GL_NVD_LOAD(Wait, gl_nvdec_sem_command_t, "glWaitSemaphoreEXT")
   GL_NVD_LOAD(Signal, gl_nvdec_sem_command_t, "glSignalSemaphoreEXT")
#undef GL_NVD_LOAD
   memset(luid, 0, sizeof(luid));
   n->GetLuid(0x9599, luid); /* GL_DEVICE_LUID_EXT */
   if (glGetError() != GL_NO_ERROR)
   {
      if (mode == VIDEO_HW_DECODE_NVDEC)
         RARCH_WARN("[GL] NVDEC adapter LUID unavailable.\n");
      return;
   }
   n->available = d3d11_video_decode_nvdec_luid(luid, false);
   if (n->available && mode == VIDEO_HW_DECODE_NVDEC)
      n->decoder = d3d11_video_decode_nvdec_luid(luid, true);
   if (n->available) glGenFramebuffers(1, &n->fbo);
   if (mode == VIDEO_HW_DECODE_NVDEC) RARCH_LOG("[GL] NVDEC adapter=%u decoder=%u.\n", n->available, n->decoder);
}

static GLuint gl_nvdec_semaphore(gl_nvdec_t *n, uint64_t handle)
{
   unsigned i;
   GLuint name = 0;
   for (i = 0; i < n->semaphores; i++)
      if (n->semaphore[i].handle == handle) return n->semaphore[i].name;
   if (!handle || n->semaphores == 12) return 0;
   n->GenSem(1, &name);
   n->ImportSem(name, 0x9594, (void*)(uintptr_t)handle); /* D3D12_FENCE_EXT */
   if (!name || glGetError() != GL_NO_ERROR)
   { if (name) n->DeleteSem(1, &name); return 0; }
   n->semaphore[i].handle = handle; n->semaphore[i].name = name; n->semaphores++;
   return name;
}

static GLuint gl_nvdec_image(gl_nvdec_t *n, const video_frame_import_t *frame)
{
   GLuint texture = 0, memory = 0;
   GLint previous, dedicated = 1;
   unsigned i, width = VIDEO_SCALE_W(frame->dims), height = VIDEO_SCALE_H(frame->dims);
   for (i = 0; i < n->images; i++)
      if (n->image[i].handle == frame->image) return n->image[i].texture;
   if (n->images == 8) return 0;
   glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
   n->CreateMemory(1, &memory);
   n->MemoryParameter(memory, 0x9581, &dedicated); /* DEDICATED_MEMORY_OBJECT_EXT */
   n->ImportMemory(memory, 0, 0x958B,
         (void*)(uintptr_t)frame->image); /* D3D11_IMAGE_EXT */
   glGenTextures(1, &texture);
   glBindTexture(GL_TEXTURE_2D, texture);
   n->Storage(GL_TEXTURE_2D, 1, GL_RGBA16F, width, height, memory, 0);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glBindTexture(GL_TEXTURE_2D, previous);
   if (!texture || !memory || glGetError() != GL_NO_ERROR)
   {
      if (texture) glDeleteTextures(1, &texture);
      if (memory) n->DeleteMemory(1, &memory);
      return 0;
   }
   n->image[i].handle = frame->image; n->image[i].texture = texture;
   n->image[i].memory = memory; n->images++;
   return texture;
}

static bool gl_nvdec_convert(gl_nvdec_t *n, gl_planar_t *planar,
      const video_frame_import_t *frame, GLuint target, bool core)
{
   GLuint texture, wait, done;
   GLenum layout = 0x958D; /* GL_LAYOUT_GENERAL_EXT */
   bool ok;
   if (!n->decoder || !target || !frame || !frame->image || !frame->wait || !frame->done
         || frame->array_slice || frame->crop_x || frame->crop_y
         || (frame->pixfmt != IMAGE_PIXFMT_YUV8_FP16 && frame->pixfmt != IMAGE_PIXFMT_YUV10_FP16))
      return false;
   if (n->owner != frame->owner || n->layout != frame->layout)
   {
      gl_nvdec_clear(n);
      n->owner = frame->owner; n->layout = frame->layout;
   }
   texture = gl_nvdec_image(n, frame);
   wait = gl_nvdec_semaphore(n, frame->wait); done = gl_nvdec_semaphore(n, frame->done);
   if (!texture || !wait || !done) return false;
   /* These are GPU queue commands, not host waits or GPU readbacks. */
   n->SemValue(wait, 0x9595, &frame->wait_value);
   n->Wait(wait, 0, NULL, 1, &texture, &layout);
   ok = gl_planar_convert_packed(planar, texture, target, n->fbo,
         VIDEO_SCALE_W(frame->dims), VIDEO_SCALE_H(frame->dims), frame->pixfmt,
         frame->yuv, &frame->color, frame->output_pixfmt == IMAGE_PIXFMT_FP16, core);
   n->SemValue(done, 0x9595, &frame->done_value);
   n->Signal(done, 0, NULL, 1, &texture, &layout);
   return ok;
}
#endif
#endif
