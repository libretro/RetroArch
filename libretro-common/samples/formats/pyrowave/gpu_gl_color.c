/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include "gpu_gl_context.h"
#include "gpu_color_check.h"

typedef void (APIENTRY *rpy_gl_bind_image_t)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum);

typedef struct rpy_gl_color
{
   rpy_gl_test_t gl;
   rpy_gl_bind_image_t bind_image;
   GLuint textures[2];
   unsigned texture_width, texture_height;
   size_t atlas_bytes;
} rpy_gl_color_t;

static int rpy_gl_color_begin(void *user, unsigned texture_width, unsigned texture_height,
      const float *rgb, size_t atlas_bytes)
{
   rpy_gl_color_t *c = (rpy_gl_color_t*)user;
   rpy_gl_test_t *gl = &c->gl;
   GLuint *textures = c->textures;
   c->texture_width = texture_width;
   c->texture_height = texture_height;
   c->atlas_bytes = atlas_bytes;
   glGenTextures(2, textures);
   glBindTexture(GL_TEXTURE_2D, textures[0]);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glTexImage2D(GL_TEXTURE_2D, 0, 0x8814, texture_width, texture_height, 0, GL_RGBA, GL_FLOAT, rgb);
   glBindTexture(GL_TEXTURE_2D, textures[1]);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glTexImage2D(GL_TEXTURE_2D, 0, 0x8814, texture_width, texture_height, 0, GL_RGBA, GL_FLOAT, NULL);
   c->bind_image(3, textures[1], 0, GL_FALSE, 0, 0x88b9, 0x8814);
   gl->api.BindBuffer(RPY_GL_STORAGE, gl->buffers[0]);
   gl->api.BufferData(RPY_GL_STORAGE, (ptrdiff_t)atlas_bytes, NULL, RPY_GL_DYNAMIC_COPY);
   gl->api.BindBufferBase(RPY_GL_STORAGE, 1, gl->buffers[0]);
   gl->api.BindBufferBase(RPY_GL_STORAGE, 2, gl->buffers[0]);
   gl->api.BindBufferBase(RPY_GL_UNIFORM, 4, gl->buffers[2]);
   return 1;
}

static int rpy_gl_color_dispatch(void *user, const rpyrowave_color_parameters_t *p, float *atlas, float *output)
{
   rpy_gl_color_t *c = (rpy_gl_color_t*)user;
   rpy_gl_test_t *gl = &c->gl;
   GLuint *textures = c->textures;
   if (!output)
   {
      glBindTexture(GL_TEXTURE_2D, textures[0]);
      gl->api.BindBuffer(RPY_GL_UNIFORM, gl->buffers[2]);
      gl->api.BufferData(RPY_GL_UNIFORM, sizeof(*p), p, RPY_GL_DYNAMIC_COPY);
      gl->api.DispatchCompute((p->image_width + 7) / 8, (p->image_height + 7) / 8, 3);
      gl->api.MemoryBarrier(RPY_GL_STORAGE_BARRIER | 0x200);
      gl->api.BindBuffer(RPY_GL_STORAGE, gl->buffers[0]);
      gl->api.GetBufferSubData(RPY_GL_STORAGE, 0, (ptrdiff_t)c->atlas_bytes, atlas);
   }
   else
   {
      glBindTexture(GL_TEXTURE_2D, textures[1]);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->texture_width, c->texture_height, GL_RGBA, GL_FLOAT, output);
      glBindTexture(GL_TEXTURE_2D, textures[0]);
      gl->api.BindBuffer(RPY_GL_UNIFORM, gl->buffers[2]);
      gl->api.BufferData(RPY_GL_UNIFORM, sizeof(*p), p, RPY_GL_DYNAMIC_COPY);
      gl->api.DispatchCompute((p->width + 7) / 8, (p->height + 7) / 8, 1);
      gl->api.MemoryBarrier(0x20 | 0x100);
      glBindTexture(GL_TEXTURE_2D, textures[1]);
      glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, output);
   }
   return glGetError() == GL_NO_ERROR;
}

static void rpy_gl_color_end(void *user)
{
   rpy_gl_color_t *c = (rpy_gl_color_t*)user;
   if (c->textures[0]) glDeleteTextures(2, c->textures);
   c->textures[0] = c->textures[1] = 0;
}

int main(int argc, char **argv)
{
   static rpy_gl_color_t color;
   rpy_gl_test_t *gl = &color.gl;
   rpy_color_gpu_t gpu;
   unsigned cases = 0;
   int success = 0;
   (void)rpy_gl_setup;
   (void)rpy_gl_execute;
   (void)rpy_gpu_vector_load;
   (void)rpy_gpu_vector_compare;
   gpu.rpy_user = &color;
   gpu.rpy_begin = rpy_gl_color_begin;
   gpu.rpy_dispatch = rpy_gl_color_dispatch;
   gpu.rpy_end = rpy_gl_color_end;
   if (argc != 2 || !rpy_gl_context(gl) || !rpy_gl_functions(gl) || !rpy_gl_program(gl, argv[1]))
      goto end;
#if defined(_WIN32)
   {
      PROC entry = wglGetProcAddress("glBindImageTexture");
      memcpy(&color.bind_image, &entry, sizeof(entry));
   }
#else
   {
      __eglMustCastToProperFunctionPointerType entry = eglGetProcAddress("glBindImageTexture");
      memcpy(&color.bind_image, &entry, sizeof(entry));
   }
#endif
   if (!color.bind_image) goto end;
   gl->api.GenBuffers(3, gl->buffers);
   cases = rpy_color_check(&gpu);
   if (!cases) goto end;
   printf("GPU RGB/YCbCr color conversion: %u configurations, %u HDR and %u negative scRGB samples PASS\n",
         cases, rpy_color_hdr_samples, rpy_color_negative_samples);
   success = 1;
end:
   rpy_gl_free(gl);
   return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
