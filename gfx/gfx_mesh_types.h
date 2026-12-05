/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GFX_MESH_TYPES_H
#define GFX_MESH_TYPES_H
#include <stdint.h>
#include <boolean.h>

/* 20 bytes: position, texture coordinates in 1/65535ths, colour */
typedef struct gfx_display_mesh_vertex
{
   float    x, y, z;
   uint16_t u, v;
   uint8_t  rgba[4];
} gfx_display_mesh_vertex_t;


/* The producer writes directly into a driver lend. No destination measures
 * the triangle list; a destination is exactly vertex_count entries long. */
#define GFX_DISPLAY_MESH_STREAM_MAX_VERTICES 1048576u

typedef unsigned (*gfx_display_mesh_write_t)(void *user,
      gfx_display_mesh_vertex_t *vertices);
typedef struct gfx_display_mesh_stream
{
   gfx_display_mesh_write_t write;
   void *user;
   unsigned vertex_count;
} gfx_display_mesh_stream_t;
typedef bool (*gfx_display_mesh_sink_t)(void *user,
      const gfx_display_mesh_stream_t *stream);
#endif
