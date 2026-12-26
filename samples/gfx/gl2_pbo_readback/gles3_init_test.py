#!/usr/bin/env python3
"""gfx/common/gl_record.h as a GLES 3 build has it, with scripted GL calls:
RGBA read back, and handed out as B,G,R,X and BGR24."""
import os
import argparse
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
parser = argparse.ArgumentParser()
parser.add_argument("--header", type=Path,
                    default=root / "gfx/common/gl_record.h")
header = parser.parse_args().header.resolve()
glsym = r'''
#ifndef FAKE_GLSYM_H
#define FAKE_GLSYM_H
#include <stddef.h>
#include <stdint.h>
typedef unsigned GLuint;
typedef unsigned GLenum;
typedef struct fake_sync *GLsync;
#define GL_PIXEL_PACK_BUFFER 1
#define GL_STREAM_READ 2
#define GL_MAP_READ_BIT 3
#define GL_RGBA 4
#define GL_UNSIGNED_BYTE 5
#define GL_SYNC_GPU_COMMANDS_COMPLETE 6
#define GL_ALREADY_SIGNALED 7
#define GL_CONDITION_SATISFIED 8
#define GL_TIMEOUT_EXPIRED 9
static uint8_t store[16][64 * 32 * 4];
static size_t capacity[16];
static unsigned bound, names, allocations, fences, retired, done;
static void glGenBuffers(int n, GLuint *ids)
{ while (n--) *ids++ = ++names; }
static void glDeleteBuffers(int n, const GLuint *ids)
{ while (n--) capacity[*ids++] = 0; }
static void glBindBuffer(GLenum target, GLuint id)
{ (void)target; bound = id; }
static void glBufferData(GLenum target, size_t size, const void *data,
      GLenum usage)
{ (void)target; (void)data; (void)usage; capacity[bound] = size; allocations++; }
static void *glMapBufferRange(GLenum target, size_t offset, size_t size,
      GLenum access)
{ (void)target; (void)offset; (void)access;
  return size <= capacity[bound] ? store[bound] : NULL; }
static int glUnmapBuffer(GLenum target) { (void)target; return 1; }
static GLsync glFenceSync(GLenum what, unsigned flags)
{ (void)what; (void)flags; return (GLsync)(uintptr_t)++fences; }
static void glDeleteSync(GLsync sync) { (void)sync; retired++; }
static GLenum glClientWaitSync(GLsync sync, unsigned flags, unsigned timeout)
{ (void)flags; (void)timeout;
  return (uintptr_t)sync <= done ? GL_ALREADY_SIGNALED : GL_TIMEOUT_EXPIRED; }
#endif
'''
unit = r'''
#include <stdio.h>
#include <stdlib.h>
#include "%s"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %%d: %%s\n", \
   __LINE__, #x); exit(1); } } while (0)

static void show(gl_record_t *rec, unsigned dims, unsigned value)
{
   unsigned i;
   int slot = gl_record_bind(rec, dims);
   CHECK(slot >= 0);
   CHECK(capacity[bound] == VIDEO_SCALE_AREA(dims) * 4);
   for (i = 0; i < VIDEO_SCALE_AREA(dims); i++)
   {
      store[bound][i * 4 + 0] = 0x5a;
      store[bound][i * 4 + 1] = (uint8_t)value;
      store[bound][i * 4 + 2] = (uint8_t)i;
      store[bound][i * 4 + 3] = 0xff;
   }
   gl_record_put(rec, slot, dims, true);
}

static void check(const uint8_t *out, unsigned dims, unsigned bpp,
      unsigned value)
{
   unsigned i;
   for (i = 0; i < VIDEO_SCALE_AREA(dims); i++, out += bpp)
      CHECK(out[0] == (uint8_t)i && out[1] == value && out[2] == 0x5a);
}

int main(void)
{
   static uint8_t out[64 * 32 * 4];
   gl_record_t rec;
   unsigned i;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   gl_record_start(&rec);
   CHECK(!gl_record_next(&rec, dims, out, true));
   /* Every frame once and in turn, however late the GPU is */
   for (i = 1; i <= 40; i++)
   {
      bool got;
      show(&rec, dims, i);
      done = i > 3 ? i - 3 : 0;
      got  = gl_record_next(&rec, dims, out, (i & 1) != 0);
      CHECK(got == (i > 3));
      if (got)
         check(out, dims, (i & 1) ? 4 : 3, i - 3);
   }
   CHECK(allocations <= RECORD_RING_SLOTS);
   /* Resized: the buffers follow, and no frame of the old size is given */
   dims = VIDEO_SCALE_PACK(32, 16);
   done = fences;
   CHECK(!gl_record_next(&rec, dims, out, true));
   gl_record_free(&rec);
   show(&rec, dims, 77);
   done = fences;
   CHECK(gl_record_newest(&rec, dims, out, false));
   check(out, dims, 3, 77);
   gl_record_free(&rec);
   CHECK(retired == fences);
   return 0;
}
''' % header.as_posix()
with tempfile.TemporaryDirectory(prefix="gles3-pbo-") as directory:
    path = Path(directory)
    (path / "glsym").mkdir()
    (path / "glsym/glsym.h").write_text(glsym)
    cfile = path / "test.c"
    exe = path / "test.exe"
    cfile.write_text(unit)
    common = root / "libretro-common"
    subprocess.run(shlex.split(os.environ.get("CC", "cc")) +
                   ["-std=gnu99", "-Wall", "-Wno-unused-function", "-Werror",
                    "-DHAVE_OPENGLES", "-DHAVE_OPENGLES3",
                    "-I", str(path), "-I", str(common / "include"),
                    str(cfile), str(common / "gfx/scaler/pixconv.c"),
                    "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
print("PASS GLES3 recording buffers: order, RGBA conversion and resize")
