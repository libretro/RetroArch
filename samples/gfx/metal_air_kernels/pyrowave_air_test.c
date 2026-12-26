/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
/* PyroWave's binaries for Metal, run by the encoder and the decoder that
 * ship (record/record_pyrowave_metal.c) on a Metal that is this file's: each
 * packet is decoded by the CPU's codec and compared, and so is the picture
 * the kernels decode of it. As ../pyrowave_metal/native_gpu_test.m has it on
 * a Mac. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air_cpu.h"
#include "../../../record/record_pyrowave_metal_internal.h"
#include "../pyrowave_metal/pyrowave_compare.h"
#include "../../../libretro-common/samples/formats/pyrowave/gpu_color_check.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

extern void kernel_color(const void *constants, const void *source, void *destination, air_cpu_texture_t *rgb_out,
      const air_cpu_texture_t *rgb_in, air_uint3 thread);
extern void kernel_dwt(const void *constants, void *destination, const void *source, air_uint3 thread);
extern void kernel_packet(const void *constants, void *workspace, const void *blocks, const void *coefficients,
      void *reconstructed, air_uint3 group, uint32_t index);

enum { OBJECT_OTHER = 0, OBJECT_BUFFER, OBJECT_TEXTURE, OBJECT_KERNEL };
typedef struct object
{
   int refs, kind;
   unsigned kernel, status;
   size_t bytes;
   uint8_t *data;
   air_cpu_texture_t texture;
} object_t;

static struct
{
   uint8_t *buffer[5];
   air_cpu_texture_t *texture[4];
   unsigned kernel, dispatches;
   int objects;
} gpu;

static object_t *object_new(int kind, size_t bytes)
{
   object_t *o = (object_t*)calloc(1, sizeof(*o));
   CHECK(o);
   o->refs  = 1;
   o->kind  = kind;
   o->bytes = bytes;
   if (bytes)
   {
      CHECK(o->data = (uint8_t*)malloc(bytes));
      memset(o->data, 0xcd, bytes);
   }
   gpu.objects++;
   return o;
}

static void *m_retain(void *user, void *o) { (void)user; ((object_t*)o)->refs++; return o; }
static void m_release(void *user, void *p)
{
   object_t *o = (object_t*)p;
   (void)user;
   if (!o || --o->refs)
      return;
   free(o->data);
   free(o);
   gpu.objects--;
}
static size_t m_limit(void *user, void *device) { (void)user; (void)device; return (size_t)1 << 30; }
static void *m_buffer_new(void *user, void *device, size_t bytes, bool cpu)
{ (void)user; (void)device; (void)cpu; return object_new(OBJECT_BUFFER, bytes); }
static void *m_buffer_data(void *user, void *buffer) { (void)user; return ((object_t*)buffer)->data; }
static void m_flush(void *user, void *buffer, size_t bytes) { (void)user; CHECK(bytes <= ((object_t*)buffer)->bytes); }
static void *m_texture_new(void *user, void *device, unsigned width, unsigned height)
{
   object_t *o = object_new(OBJECT_TEXTURE, (size_t)width * height * 16);
   (void)user; (void)device;
   o->texture.texels = (float*)o->data;
   o->texture.width  = width;
   o->texture.height = height;
   return o;
}
static void *m_pipeline_new(void *user, void *device, const void *shader, size_t bytes, unsigned threads)
{
   object_t *o = object_new(OBJECT_KERNEL, 0);
   (void)user; (void)device;
   CHECK(bytes == 1 && threads == (*(const char*)shader == 2 ? 128 : 64));
   o->kernel = (unsigned)*(const char*)shader;
   return o;
}
static bool m_source_valid(void *user, void *source, void *device, unsigned width, unsigned height)
{
   const object_t *o = (const object_t*)source;
   (void)user; (void)device;
   return o->texture.width == width && o->texture.height == height;
}
static bool m_commands_valid(void *user, void *commands, void *device, void *queue)
{ (void)user; (void)device; (void)queue; return ((object_t*)commands)->status <= 1; }
static unsigned m_status(void *user, void *commands) { (void)user; return ((object_t*)commands)->status; }
static void *m_encoder(void *user, void *commands)
{
   (void)user;
   memset(gpu.buffer, 0, sizeof(gpu.buffer));
   memset(gpu.texture, 0, sizeof(gpu.texture));
   return commands;
}
static void m_pipeline(void *user, void *encoder, void *pipeline)
{ (void)user; (void)encoder; gpu.kernel = ((object_t*)pipeline)->kernel; }
static void m_buffer(void *user, void *encoder, void *buffer, size_t offset, unsigned index)
{
   object_t *o = (object_t*)buffer;
   (void)user; (void)encoder;
   CHECK(index < 5 && offset < o->bytes);
   gpu.buffer[index] = o->data + offset;
}
static void m_texture(void *user, void *encoder, void *texture, unsigned index)
{ (void)user; (void)encoder; CHECK(index < 4); gpu.texture[index] = &((object_t*)texture)->texture; }

/* (each binary's parameters are in the order it declares them in) */
static void thread(void *user, const air_cpu_at_t *at)
{
   (void)user;
   if (gpu.kernel == 0)
      kernel_color(gpu.buffer[4], gpu.buffer[1], gpu.buffer[2], gpu.texture[3], gpu.texture[0], at->thread);
   else if (gpu.kernel == 1)
      kernel_dwt(gpu.buffer[2], gpu.buffer[1], gpu.buffer[0], at->thread);
   else
      kernel_packet(gpu.buffer[4], gpu.buffer[2], gpu.buffer[1], gpu.buffer[0], gpu.buffer[3], at->group, at->index);
}
static void m_dispatch(void *user, void *encoder, unsigned x, unsigned y, unsigned z, unsigned tx, unsigned ty)
{
   unsigned i;
   (void)user; (void)encoder;
   for (i = 0; i < (gpu.kernel == 1 ? 3u : 5u); i++)
      CHECK(gpu.buffer[i] || (!gpu.kernel && (!i || i == 3)));
   CHECK(gpu.kernel || (gpu.texture[0] && gpu.texture[3]));
   CHECK(air_cpu_dispatch(thread, NULL, gpu.kernel == 2, x, y, z, tx, ty));
   CHECK(gpu.kernel || !gpu.texture[3]->outside);
   gpu.dispatches++;
}
static void m_barrier(void *user, void *encoder, bool textures) { (void)user; (void)encoder; (void)textures; }
static void m_end(void *user, void *encoder) { (void)user; (void)encoder; }
static void m_copy(void *user, void *encoder, void *source, size_t from, void *destination, size_t to, size_t bytes)
{
   object_t *s = (object_t*)source, *d = (object_t*)destination;
   (void)user; (void)encoder;
   CHECK(from + bytes <= s->bytes && to + bytes <= d->bytes);
   memcpy(d->data + to, s->data + from, bytes);
}
static void m_synchronize(void *user, void *encoder, void *buffer) { (void)user; (void)encoder; (void)buffer; }
static void *m_pool_push(void *user) { (void)user; return NULL; }
static void m_pool_pop(void *user, void *pool) { (void)user; (void)pool; }

static double run(unsigned width, unsigned height, unsigned count, unsigned chroma_444)
{
   static const char kernels[3] = { 0, 1, 2 };
   static const uint8_t missing_sign[12] = { 1, 0, 3, 0, 128, 0, 0, 0, 1, 0, 0, 255 };
   record_pyrowave_metal_api_t api;
   record_pyrowave_metal_config_t config;
   record_pyrowave_metal_t *encoder, *decoder;
   record_pyrowave_metal_image_t image;
   record_pyrowave_packet_t packet;
   record_gpu_frame_t frame;
   rpyrowave_image_t reference;
   rpyrowave_decoder_t *cpu = rpyrowave_decoder_new(width, height, chroma_444, 16 * 1024 * 1024);
   object_t *device = object_new(OBJECT_OTHER, 0), *queue = object_new(OBJECT_OTHER, 0), *commands;
   const unsigned w = width + 4, h = height + 6;
   object_t *source = (object_t*)m_texture_new(NULL, NULL, w, h);
   float *rgb = source->texture.texels;
   double source_maximum = 0.0, maximum = 0.0;
   size_t capacity;
   uint64_t ticket;
   unsigned x, y, i, slot;
   void *input;
   CHECK(cpu);
   memset(&api, 0, sizeof(api));
   api.retain           = m_retain;
   api.release          = m_release;
   api.buffer_limit     = m_limit;
   api.buffer_new       = m_buffer_new;
   api.buffer_data      = m_buffer_data;
   api.buffer_flush     = m_flush;
   api.texture_new      = m_texture_new;
   api.pipeline_new     = m_pipeline_new;
   api.source_valid     = m_source_valid;
   api.commands_valid   = m_commands_valid;
   api.status           = m_status;
   api.compute_begin    = m_encoder;
   api.compute_pipeline = m_pipeline;
   api.compute_buffer   = m_buffer;
   api.compute_texture  = m_texture;
   api.compute_dispatch = m_dispatch;
   api.compute_barrier  = m_barrier;
   api.end              = m_end;
   api.blit_begin       = m_encoder;
   api.blit_copy        = m_copy;
   api.synchronize      = m_synchronize;
   api.pool_push        = m_pool_push;
   api.pool_pop         = m_pool_pop;
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++, rgb += 4)
      {
         rgb[0] = (float)x / (w - 1);
         rgb[1] = (float)y / (h - 1);
         rgb[2] = (rgb[0] + rgb[1]) * 0.5f;
         rgb[3] = 0.25f;
      }
   memset(&config, 0, sizeof(config));
   config.device = device;
   config.queue  = queue;
   for (i = 0; i < 3; i++)
   {
      config.shaders[i]      = &kernels[i];
      config.shader_bytes[i] = 1;
   }
   config.sequence.width  = width;
   config.sequence.height = height;
   config.maximum_bytes   = 262144;
   config.slots           = 3;
   config.bit_depth       = 8;
   config.texture_width   = w;
   config.texture_height  = h;
   config.x = 2;
   config.y = 3;
   CHECK(encoder = record_pyrowave_metal_new_with_api(&config, &api));
   config.decode = true;
   CHECK(decoder = record_pyrowave_metal_new_with_api(&config, &api));
   for (i = 0; i < count; i++)
   {
      commands = object_new(OBJECT_OTHER, 0);
      CHECK(record_pyrowave_metal_push(encoder, commands, source, i * 16667u, 16667, &ticket) == RECORD_GPU_QUEUE_OK);
      CHECK(record_pyrowave_metal_take(encoder, &frame) == RECORD_GPU_QUEUE_OK);
      commands->status = 4;
      CHECK(record_pyrowave_metal_poll(encoder));
      CHECK(record_pyrowave_metal_packet(encoder, frame.slot, &packet) == RECORD_GPU_QUEUE_OK);
      CHECK(packet.bytes <= config.maximum_bytes && !rpyrowave_decode_frame(cpu, packet.data, packet.bytes, 0, &reference));
      CHECK(metal_native_encoder_compare(&reference, source->texture.texels, w, &source_maximum));
      m_release(NULL, commands);
      CHECK(record_pyrowave_metal_receive_acquire(decoder, &slot, &input, &capacity) == RECORD_GPU_QUEUE_OK);
      CHECK(capacity >= packet.bytes);
      memcpy(input, packet.data, packet.bytes);
      CHECK(record_pyrowave_metal_receive_submit(decoder, packet.bytes, frame.timestamp, frame.duration) == RECORD_GPU_QUEUE_OK);
      CHECK(record_pyrowave_metal_release(encoder, frame.slot));
      commands = object_new(OBJECT_OTHER, 0);
      CHECK(record_pyrowave_metal_decode(decoder, commands) == RECORD_GPU_QUEUE_OK);
      commands->status = 4;
      CHECK(record_pyrowave_metal_poll(decoder));
      m_release(NULL, commands);
      CHECK(record_pyrowave_metal_image(decoder, &image) == RECORD_GPU_QUEUE_OK);
      for (y = 0; y < height; y++)
         for (x = 0; x < width; x++)
         {
            const float *is = ((object_t*)image.texture)->texture.texels + ((size_t)y * width + x) * 4;
            double to_be[4], off;
            unsigned c;
            metal_native_expected(&reference, x, y, to_be);
            for (c = 0; c < 4; c++)
            {
               off = fabs(is[c] - metal_native_clip(to_be[c]));
               CHECK(off < 0.00001);
               if (off > maximum)
                  maximum = off;
            }
         }
      CHECK(record_pyrowave_metal_present(decoder, image.frame.slot, NULL) && record_pyrowave_metal_poll(decoder));
   }
   CHECK(source_maximum < 0.0001);
   /* a body with a sign too few is refused by the kernel */
   CHECK(record_pyrowave_metal_receive_acquire(decoder, &slot, &input, &capacity) == RECORD_GPU_QUEUE_OK);
   {
      const uint32_t first = 0x80000000u | ((height - 1) << 14) | (width - 1);
      static const uint8_t blocks[4] = { 1, 0, 0, 0 };
      memcpy(input, &first, 4);
      memcpy((uint8_t*)input + 4, blocks, 4);
      memcpy((uint8_t*)input + 8, missing_sign, sizeof(missing_sign));
   }
   CHECK(record_pyrowave_metal_receive_submit(decoder, 20, 0, 0) == RECORD_GPU_QUEUE_OK);
   commands = object_new(OBJECT_OTHER, 0);
   CHECK(record_pyrowave_metal_decode(decoder, commands) == RECORD_GPU_QUEUE_OK);
   commands->status = 4;
   CHECK(!record_pyrowave_metal_poll(decoder));
   CHECK(record_pyrowave_metal_image(decoder, &image) == RECORD_GPU_QUEUE_BUSY);
   m_release(NULL, commands);
   CHECK(record_pyrowave_metal_finish(encoder) && record_pyrowave_metal_finish(decoder));
   CHECK(record_pyrowave_metal_free(encoder) && record_pyrowave_metal_free(decoder));
   m_release(NULL, source);
   m_release(NULL, queue);
   m_release(NULL, device);
   rpyrowave_decoder_free(cpu);
   CHECK(!gpu.objects);
   printf("PASS: %ux%u, %u pictures, %u dispatches: source %.6f, RGB %.6f off at most\n", width, height, count,
         gpu.dispatches, source_maximum, maximum);
   return maximum;
}

/* The colour kernel by itself: scRGB, PQ, BT.2020 and the rest */
static struct
{
   air_cpu_texture_t source, output;
   float *atlas;
   size_t bytes;
} color;

static int color_begin(void *user, unsigned width, unsigned height, const float *rgb, size_t atlas_bytes)
{
   (void)user;
   color.source.texels = (float*)rgb;
   color.source.width  = color.output.width  = width;
   color.source.height = color.output.height = height;
   color.bytes = atlas_bytes;
   return (color.atlas = (float*)calloc(1, atlas_bytes)) != NULL;
}

static int color_dispatch(void *user, const rpyrowave_color_parameters_t *p, float *atlas, float *output)
{
   (void)user;
   color.output.texels  = output;
   color.output.outside = 0;
   gpu.kernel     = 0;
   gpu.buffer[1]  = gpu.buffer[2] = (uint8_t*)color.atlas;
   gpu.buffer[4]  = (uint8_t*)p;
   gpu.texture[0] = &color.source;
   gpu.texture[3] = &color.output;
   if (!air_cpu_dispatch(thread, NULL, 0, ((output ? p->width : p->image_width) + 7) / 8,
            ((output ? p->height : p->image_height) + 7) / 8, output ? 1 : 3, 8, 8))
      return 0;
   memcpy(atlas, color.atlas, color.bytes);
   return !color.output.outside;
}

static void color_end(void *user) { (void)user; free(color.atlas); color.atlas = NULL; }

int main(void)
{
   rpy_color_gpu_t kernel;
   unsigned cases;
   kernel.rpy_user     = NULL;
   kernel.rpy_begin    = color_begin;
   kernel.rpy_dispatch = color_dispatch;
   kernel.rpy_end      = color_end;
   CHECK(cases = rpy_color_check(&kernel));
   printf("PASS: %u configurations of the colour kernel\n", cases);
   run(130, 98, 9, 0);
   run(640, 360, 2, 0);
   return 0;
}
