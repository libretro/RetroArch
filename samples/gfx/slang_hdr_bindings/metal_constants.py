#!/usr/bin/env python3
"""Model queued draws, and the sizes a view's placement gives its last
pass, using the shipping Metal code."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / "gfx/drivers/metal.m").read_text(encoding="utf-8")
match = re.search(r"^static bool metal_bind_slang_constants\(", source, re.M)
assert match, "Metal per-draw constant binding is missing"
brace = source.index("{", match.start())
end, depth = brace + 1, 1
while depth:
    depth += (source[end] == "{") - (source[end] == "}")
    end += 1
binding = source[match.start():end]
assert "if (!metal_main_view_chain_bind(view, e, i, rce))" in source
assert re.search(r"bound = metal_main_view_chain_bind_last\(vs->frameView, c,\s+dst->dims, d->rce\)", source)
assert source.index("if (!data || buffer.length < buffer_sem->size)") < source.index("while (uniform->size)", source.index("static BOOL metal_main_view_chain_bind("))
assert "commandBufferWithUnretainedReferences" not in source

for metal, native in (("id<MTLRenderCommandEncoder>", "struct encoder *"),
                      ("metal_context_t *context", "struct device *context"),
                      ("id<MTLBuffer>", "struct buffer *")):
    binding = binding.replace(metal, native)
binding = re.sub(r"\[rce set(Vertex|Fragment)Bytes:data\s+length:size atIndex:buffer_sem->binding\]",
                 lambda m: f"set_bytes(rce, {0 if m[1] == 'Vertex' else 1}, data, size, buffer_sem->binding)", binding)
binding = re.sub(r"\[rce set(Vertex|Fragment)Buffer:(range\.buffer) offset:range\.offset atIndex:buffer_sem->binding\]",
                 lambda m: f"set_buffer(rce, {0 if m[1] == 'Vertex' else 1}, {m[2]}, buffer_sem->binding)", binding)
binding = binding.replace("metal_context_alloc_range(context, &range, size)",
                          "alloc_range(context, &range, size)")
binding = re.sub(r"(?<!range\.)\bbuffer\.(length|contents)", r"buffer->\1", binding)
binding = binding.replace("nil", "NULL")
assert "[rce " not in binding and "[context " not in binding, binding

last_pass = re.search(r"^static BOOL metal_main_view_chain_bind_last\([^;{]*\{(.*?)^\}", source, re.M | re.S)
assert last_pass, "Metal view placement sizes are missing"
last_pass = last_pass[1].replace("metal_main_view_chain_bind(view, e, last, rce)", "chain_bind(e, last)")
assert "metal_main_view" not in last_pass, last_pass

fixture = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
typedef int bool;
typedef size_t NSUInteger;
#define true 1
#define false 0
#define SLANG_STAGE_VERTEX_MASK 1
#define SLANG_STAGE_FRAGMENT_MASK 2
#define RARCH_AUTORELEASE_R(x) (x)
typedef struct { unsigned stage_mask, binding, size; } cbuffer_sem_t;
struct buffer { unsigned char *contents; size_t length; struct buffer *next; };
typedef struct { void *data; size_t offset; struct buffer *buffer; } BufferRange;
struct device { struct buffer *buffers; unsigned large_calls; int fail; };
struct encoder { struct device *device; struct buffer *stage[2]; unsigned index[2]; unsigned bytes_calls, buffer_calls; };
static struct buffer *copy_buffer(struct device *d, const void *data, size_t length)
{
   struct buffer *b = (struct buffer*)calloc(1, sizeof(*b));
   if (!b || !(b->contents = (unsigned char*)malloc(length)))
      exit(2);
   b->length = length;
   memcpy(b->contents, data, length);
   b->next = d->buffers;
   d->buffers = b;
   return b;
}
/* The frame's ring: a range of its own for each call */
static int alloc_range(struct device *d, BufferRange *range, size_t length)
{
   unsigned char *blank;
   d->large_calls++;
   if (d->fail)
      return 0;
   if (!(blank = (unsigned char*)calloc(1, length)))
      exit(2);
   range->buffer = copy_buffer(d, blank, length);
   range->data   = range->buffer->contents;
   range->offset = 0;
   free(blank);
   return 1;
}
static void set_bytes(struct encoder *e, unsigned stage, const void *data, size_t length, unsigned index)
{
   e->stage[stage] = copy_buffer(e->device, data, length);
   e->index[stage] = index;
   e->bytes_calls++;
}
static void set_buffer(struct encoder *e, unsigned stage, struct buffer *b, unsigned index)
{
   e->stage[stage] = b;
   e->index[stage] = index;
   e->buffer_calls++;
}
static void cleanup(struct device *d)
{
   while (d->buffers)
   {
      struct buffer *b = d->buffers;
      d->buffers = b->next;
      free(b->contents);
      free(b);
   }
}
BINDING
#define BOOL int
#define YES 1
#define NO 0
#define VIDEO_SCALE_W(dims) ((dims) & 0xffff)
#define VIDEO_SCALE_H(dims) ((dims) >> 16)
typedef struct { float x, y, z, w; } float4_t;
typedef struct
{
   struct { unsigned passes; } *shader;
   int media;
   unsigned rot;
   struct { int valid; float4_t output_size; } frame;
   struct { struct { float4_t size_data; } rt; } pass[2];
} engine_t;
typedef struct { engine_t engine; } metal_view_chain_t;
static float4_t seen_output, seen_viewport;
static int rotation;
static int retroarch_get_rotation(void) { return (rotation + 1) & 3; }
static BOOL chain_bind(engine_t *e, size_t pass)
{
   seen_output   = e->pass[pass].rt.size_data;
   seen_viewport = e->frame.output_size;
   return YES;
}
static BOOL bind_last(metal_view_chain_t *c, unsigned vp_dims)
{LAST_PASS}
/* OutputSize turns with the picture, but not a media view's;
 * FinalViewportSize stays, and both are given back */
static int check_last_pass(void)
{
   static metal_view_chain_t c;
   unsigned media;
   (void)retroarch_get_rotation;
   c.engine.shader = malloc(sizeof(*c.engine.shader));
   CHECK(c.engine.shader);
   c.engine.shader->passes          = 2;
   c.engine.frame.valid             = 1;
   c.engine.frame.output_size.x     = 7.0f;
   c.engine.pass[1].rt.size_data.x  = 9.0f;
   for (media = 0; media < 2; media++)
      for (rotation = 0; rotation < 4; rotation++)
      {
         float w = 320.0f;
         float h = 200.0f;
         int turned = !media && (rotation & 1);
         c.engine.media = media;
         c.engine.rot = (unsigned)rotation;
         CHECK(bind_last(&c, (200u << 16) | 320u));
         CHECK(seen_viewport.x == w && seen_viewport.y == h);
         CHECK(seen_viewport.z == 1.0f / w && seen_viewport.w == 1.0f / h);
         CHECK(seen_output.x == (turned ? h : w));
         CHECK(seen_output.y == (turned ? w : h));
         CHECK(seen_output.z == (turned ? 1.0f / h : 1.0f / w));
         CHECK(seen_output.w == (turned ? 1.0f / w : 1.0f / h));
         CHECK(c.engine.frame.output_size.x == 7.0f);
         CHECK(c.engine.pass[1].rt.size_data.x == 9.0f);
      }
   free(c.engine.shader);
   return 0;
}
int main(void)
{
   const unsigned sizes[] = { 16, 4095, 4096, 8192 };
   struct device device = { 0 };
   struct buffer staging = { 0 };
   unsigned n, mask, stage;
   staging.contents = (unsigned char*)malloc(8192);
   staging.length = 8192;
   CHECK(staging.contents);
   for (n = 0; n < sizeof(sizes) / sizeof(sizes[0]); n++)
   {
      for (mask = 1; mask <= 3; mask++)
      {
         cbuffer_sem_t semantic = { 0 };
         struct encoder first = { 0 }, second = { 0 };
         unsigned stages = mask == 3 ? 2 : 1;
         first.device = second.device = &device;
         semantic.stage_mask = mask;
         semantic.binding = 7;
         semantic.size = sizes[n];
         device.large_calls = 0;
         memset(staging.contents, 0x11, staging.length);
         CHECK(metal_bind_slang_constants(&first, &device, &semantic, &staging));
         memset(staging.contents, 0x22, staging.length);
         CHECK(metal_bind_slang_constants(&second, &device, &semantic, &staging));
         memset(staging.contents, 0x33, staging.length);
         for (stage = 0; stage < 2; stage++)
         {
            if (mask & (1u << stage))
            {
               CHECK(first.stage[stage] && second.stage[stage]);
               CHECK(first.stage[stage]->length == semantic.size);
               CHECK(first.stage[stage]->contents[0] == 0x11);
               CHECK(first.stage[stage]->contents[semantic.size - 1] == 0x11);
               CHECK(second.stage[stage]->contents[0] == 0x22);
               CHECK(first.index[stage] == 7 && second.index[stage] == 7);
            }
            else
               CHECK(!first.stage[stage] && !second.stage[stage]);
         }
         CHECK(device.large_calls == (semantic.size < 4096 ? 0u : 2u));
         CHECK(first.bytes_calls == (semantic.size < 4096 ? stages : 0u));
         CHECK(first.buffer_calls == (semantic.size < 4096 ? 0u : stages));
         if (semantic.size >= 4096 && mask == 3)
            CHECK(first.stage[0] == first.stage[1]);
         cleanup(&device);
      }
   }
   {
      cbuffer_sem_t semantic = { 3, 7, 8192 };
      struct encoder encoder = { 0 };
      encoder.device = &device;
      device.fail = 1;
      CHECK(!metal_bind_slang_constants(&encoder, &device, &semantic, &staging));
      CHECK(!encoder.stage[0] && !encoder.stage[1]);
      device.fail = 0;
      CHECK(!metal_bind_slang_constants(NULL, &device, &semantic, &staging));
      CHECK(!metal_bind_slang_constants(&encoder, &device, &semantic, NULL));
      staging.length = 16;
      CHECK(!metal_bind_slang_constants(&encoder, &device, &semantic, &staging));
      staging.length = 8192;
      semantic.size = 16;
      free(staging.contents);
      staging.contents = NULL;
      CHECK(!metal_bind_slang_constants(&encoder, &device, &semantic, &staging));
      semantic.size = 0;
      CHECK(metal_bind_slang_constants(&encoder, &device, &semantic, NULL));
   }
   cleanup(&device);
   if (check_last_pass())
      return 1;
   puts("PASS: queued Metal constants survive staging reuse, boundaries and allocation refusal");
   return 0;
}
'''
code = fixture.replace("BINDING", binding).replace("LAST_PASS", last_pass)
cc = shlex.split(os.environ.get("CC", "cc"))
flags = shlex.split(os.environ.get("CFLAGS", ""))
with tempfile.TemporaryDirectory(prefix="retroarch-metal-constants-") as directory:
    directory = Path(directory)
    src = directory / "constants.c"
    exe = directory / ("constants.exe" if os.name == "nt" else "constants")
    src.write_text(code, encoding="utf-8")
    for cocoa in (False, True):
        defines = ["-DHAVE_COCOATOUCH"] if cocoa else []
        subprocess.run(cc + flags + defines + ["-std=gnu89", "-O1", "-Wall", "-Wextra",
                       "-Werror", "-Werror=declaration-after-statement", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
