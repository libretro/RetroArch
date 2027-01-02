/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* What the drivers that draw views on the CPU share: a rectangle of the
 * frame scaled straight into a rectangle of an XRGB8888 surface, by a
 * scaler kept while its sizes stay, and of one the surface cuts only
 * the part shown. At its own size a view is turned straight into the
 * surface. Included by each such driver. */

#ifndef __VIDEO_VIEWS_CPU_H
#define __VIDEO_VIEWS_CPU_H

#include <stdlib.h>
#include <string.h>

#include <gfx/scaler/pixconv.h>
#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>
#include <retro_miscellaneous.h>

#include "video_views.h"
#include "video_defines.h"
#include "video_turn.h"

typedef struct video_views_cpu
{
   struct scaler_ctx scalers[VIDEO_VIEWS_MAX_PLACEMENTS];
   /* A row of a view turned, as the scaler reads it */
   uint8_t *turned;
   size_t turned_size;
   /* A band of both eyes side by side, for anaglyph */
   uint32_t *canvas;
   size_t canvas_size;
   /* Some rows of a translucent inset, ahead of their blend */
   uint32_t *aside;
   size_t aside_size;
   unsigned next;
   /* Quarter turns counter-clockwise each view is drawn at, in its own
    * placement, as the layout laid it out for the core's rotation; set
    * by a driver that does not turn the composed surface itself */
   unsigned rot;
   /* 0: every row of the surface is drawn; else its even (1) or odd (2)
    * ones alone, an interlaced eye's */
   unsigned lines;
   /* The surface is its rows from @top on, @rows of them; 0 is all */
   unsigned top;
   unsigned rows;
   /* Insets are blended at their opacity; else they are solid. Set by a
    * driver whose surface is memory quick to read */
   bool translucent;
} video_views_cpu_t;

/* The rows of a band */
#define VIDEO_VIEWS_CPU_BAND 32

static INLINE void video_views_cpu_free(video_views_cpu_t *cpu)
{
   unsigned i;
   for (i = 0; i < VIDEO_VIEWS_MAX_PLACEMENTS; i++)
      scaler_ctx_gen_reset(&cpu->scalers[i]);
   free(cpu->turned);
   free(cpu->canvas);
   free(cpu->aside);
   cpu->turned      = NULL;
   cpu->turned_size = 0;
   cpu->canvas      = NULL;
   cpu->canvas_size = 0;
   cpu->aside       = NULL;
   cpu->aside_size  = 0;
}

/* A scaler from @in_w x @in_h to @out_w x @out_h through @type: one
 * kept from an earlier frame, or the oldest made again */
static INLINE struct scaler_ctx *video_views_cpu_scaler(
      video_views_cpu_t *cpu, enum scaler_pix_fmt fmt,
      enum scaler_type type, int in_w, int in_h, int in_stride,
      int out_w, int out_h, int out_stride)
{
   unsigned i;
   struct scaler_ctx *ctx;
   for (i = 0; i < VIDEO_VIEWS_MAX_PLACEMENTS; i++)
   {
      ctx = &cpu->scalers[i];
      if (     ctx->in_width    == in_w   && ctx->in_height  == in_h
            && ctx->in_stride   == in_stride
            && ctx->out_width   == out_w  && ctx->out_height == out_h
            && ctx->out_stride  == out_stride
            && ctx->in_fmt      == fmt
            && ctx->scaler_type == type)
         return ctx;
   }
   ctx              = &cpu->scalers[cpu->next];
   cpu->next        = (cpu->next + 1) % VIDEO_VIEWS_MAX_PLACEMENTS;
   scaler_ctx_gen_reset(ctx);
   ctx->in_fmt      = fmt;
   ctx->out_fmt     = SCALER_FMT_ARGB8888;
   ctx->scaler_type = type;
   ctx->in_width    = in_w;
   ctx->in_height   = in_h;
   ctx->in_stride   = in_stride;
   ctx->out_width   = out_w;
   ctx->out_height  = out_h;
   ctx->out_stride  = out_stride;
   if (!scaler_ctx_gen_filter(ctx))
   {
      ctx->in_width = 0;
      return NULL;
   }
   return ctx;
}

#define VIDEO_VIEWS_CPU_BPP(fmt) ((fmt) == SCALER_FMT_RGB565 ? 2u : 4u)

/* The first of the rows of @r that are drawn, and how many there are */
static INLINE unsigned video_views_cpu_lines(unsigned lines,
      const video_views_rect_t *r, int *first)
{
   int h  = (int)VIDEO_SCALE_H(r->dims);
   *first = VIDEO_POS_Y(r->pos);
   if (!lines)
      return (unsigned)h;
   if ((*first & 1) != (int)(lines - 1))
   {
      (*first)++;
      h--;
   }
   return (unsigned)(h + 1) >> 1;
}

/* The @in_w x @in_h rectangle at @in (of @fmt, rows @in_stride bytes
 * apart) scaled over @dst of the surface at @pixels (rows @stride bytes
 * apart), drawing only the part in @cut. False with nothing drawn. */
static INLINE bool video_views_cpu_draw(video_views_cpu_t *cpu,
      enum scaler_pix_fmt fmt, enum scaler_type type,
      const void *in, unsigned in_w, unsigned in_h, unsigned in_stride,
      uint8_t *pixels, unsigned stride,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   struct scaler_ctx *ctx;
   int dw      = (int)VIDEO_SCALE_W(dst->dims);
   int dh      = (int)VIDEO_SCALE_H(dst->dims);
   int cx      = VIDEO_POS_X(cut->pos);
   int cy;
   unsigned cw = VIDEO_SCALE_W(cut->dims);
   unsigned ch = video_views_cpu_lines(cpu->lines, cut, &cy);
   int step    = cpu->lines ? 2 : 1;
   bool whole  = !cpu->lines
      && cut->pos == dst->pos && cut->dims == dst->dims;

   if (!ch)
      return true;

   /* At its own size the part shown is a rectangle of the source */
   if (!whole && in_w == (unsigned)dw && in_h == (unsigned)dh)
   {
      unsigned y;
      const uint8_t *src = (const uint8_t*)in
         + (size_t)(cy - VIDEO_POS_Y(dst->pos)) * in_stride
         + (size_t)(cx - VIDEO_POS_X(dst->pos)) * VIDEO_VIEWS_CPU_BPP(fmt);
      uint8_t *out       = pixels + (size_t)cy * stride
         + (size_t)cx * sizeof(uint32_t);
      if (fmt == SCALER_FMT_RGB565)
         conv_rgb565_argb8888(out, src, (int)cw, (int)ch,
               (int)stride * step, (int)in_stride * step);
      else
         for (y = 0; y < ch; y++, out += stride * step,
               src += in_stride * step)
            memcpy(out, src, cw * sizeof(uint32_t));
      return true;
   }
   /* Whole: straight into the surface */
   if (whole)
   {
      if (!(ctx = video_views_cpu_scaler(cpu, fmt, type, (int)in_w,
               (int)in_h, (int)in_stride, dw, dh, (int)stride * step)))
         return false;
      scaler_ctx_scale_direct(ctx, pixels + (size_t)cy * stride
            + (size_t)cx * sizeof(uint32_t), in);
      return true;
   }
   /* Cut: the part shown alone */
   if (!(ctx = video_views_cpu_scaler(cpu, fmt, type, (int)in_w,
            (int)in_h, (int)in_stride, dw, dh, (int)stride * step)))
      return false;
   return scaler_ctx_scale_part(ctx, pixels + (size_t)cy * stride
         + (size_t)cx * sizeof(uint32_t), in,
         cx - VIDEO_POS_X(dst->pos), cy - VIDEO_POS_Y(dst->pos),
         (int)cw, (int)ch, step);
}

/* The @w x @h rectangle at @in (of @fmt, rows @pitch bytes apart) turned
 * @rot quarter turns counter-clockwise straight into the surface, at its
 * own size: the part of @dst in @cut, of the rows @lines says */
static INLINE void video_views_cpu_turn(enum scaler_pix_fmt fmt,
      const uint8_t *in, unsigned w, unsigned h, unsigned pitch,
      unsigned rot, unsigned lines, uint8_t *pixels, unsigned stride,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   int cy;
   uint16_t run[256];
   unsigned x, y, i, n;
   unsigned bpp = VIDEO_VIEWS_CPU_BPP(fmt);
   unsigned ox  = (unsigned)(VIDEO_POS_X(cut->pos) - VIDEO_POS_X(dst->pos));
   unsigned cw  = VIDEO_SCALE_W(cut->dims);
   unsigned ch  = video_views_cpu_lines(lines, cut, &cy);
   unsigned oy  = (unsigned)(cy - VIDEO_POS_Y(dst->pos));
   unsigned by  = lines ? 2 : 1;

   pixels += (size_t)cy * stride
      + (size_t)VIDEO_POS_X(cut->pos) * sizeof(uint32_t);
   stride *= by;
   for (y = 0; y < ch; y++, pixels += stride)
   {
      ptrdiff_t step;
      uint32_t *out      = (uint32_t*)pixels;
      const uint8_t *src = video_turned_row(in, pitch, w, h, bpp, rot,
            oy + y * by, &step);
      src += (ptrdiff_t)ox * step;
      if (bpp == 4)
      {
         for (x = 0; x < cw; x++, src += step)
            out[x] = *(const uint32_t*)src;
         continue;
      }
      for (x = 0; x < cw; x += n)
      {
         n = cw - x;
         if (n > ARRAY_SIZE(run))
            n = ARRAY_SIZE(run);
         for (i = 0; i < n; i++, src += step)
            run[i] = *(const uint16_t*)src;
         conv_rgb565_argb8888(out + x, run, (int)n, 1,
               (int)(n * sizeof(uint32_t)), (int)(n * sizeof(uint16_t)));
      }
   }
}

/* A view's rows as they are once it is turned */
struct video_views_cpu_rows
{
   const uint8_t *in;
   uint8_t *row;
   unsigned w, h, pitch, bpp, rot;
};

static INLINE const void *video_views_cpu_row(void *user, unsigned y)
{
   ptrdiff_t step;
   const struct video_views_cpu_rows *r =
      (const struct video_views_cpu_rows*)user;
   unsigned x, n      = (r->rot & 1) ? r->h : r->w;
   const uint8_t *src = video_turned_row(r->in, r->pitch, r->w, r->h,
         r->bpp, r->rot, y, &step);
   if (r->bpp == 4)
      for (x = 0; x < n; x++, src += step)
         ((uint32_t*)r->row)[x] = *(const uint32_t*)src;
   else
      for (x = 0; x < n; x++, src += step)
         ((uint16_t*)r->row)[x] = *(const uint16_t*)src;
   return r->row;
}

/* View @v of the frame at @frame (rows @pitch bytes apart, of @fmt)
 * over @dst, cut to @cut. False with nothing drawn. */
static INLINE bool video_views_cpu_draw_view(video_views_cpu_t *cpu,
      enum scaler_pix_fmt fmt, enum scaler_type type,
      const struct retro_video_view *v, const void *frame, unsigned pitch,
      uint8_t *pixels, unsigned stride,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   int cy;
   unsigned tw, th, ch;
   size_t size;
   int step          = cpu->lines ? 2 : 1;
   struct scaler_ctx *ctx;
   struct video_views_cpu_rows rows;
   unsigned bpp      = VIDEO_VIEWS_CPU_BPP(fmt);
   const uint8_t *in = (const uint8_t*)frame + (size_t)v->y * pitch
      + (size_t)v->x * bpp;

   if (!(cpu->rot & 3))
      return video_views_cpu_draw(cpu, fmt, type, in, v->width, v->height,
            pitch, pixels, stride, dst, cut);
   tw   = (cpu->rot & 1) ? v->height : v->width;
   th   = (cpu->rot & 1) ? v->width  : v->height;
   if (VIDEO_SCALE_W(dst->dims) == tw && VIDEO_SCALE_H(dst->dims) == th)
   {
      video_views_cpu_turn(fmt, in, v->width, v->height, pitch,
            cpu->rot & 3, cpu->lines, pixels, stride, dst, cut);
      return true;
   }
   /* Turned a row at a time as the scaler asks for them */
   if (!(ch = video_views_cpu_lines(cpu->lines, cut, &cy)))
      return true;
   size = (size_t)tw * bpp;
   if (size > cpu->turned_size)
   {
      uint8_t *grown = (uint8_t*)realloc(cpu->turned, size);
      if (!grown)
         return false;
      cpu->turned      = grown;
      cpu->turned_size = size;
   }
   if (!(ctx = video_views_cpu_scaler(cpu, fmt, type, (int)tw, (int)th,
            (int)size, (int)VIDEO_SCALE_W(dst->dims),
            (int)VIDEO_SCALE_H(dst->dims), (int)stride * step)))
      return false;
   rows.in    = in;
   rows.row   = cpu->turned;
   rows.w     = v->width;
   rows.h     = v->height;
   rows.pitch = pitch;
   rows.bpp   = bpp;
   rows.rot   = cpu->rot & 3;
   return scaler_ctx_scale_part_from(ctx, pixels
         + (size_t)cy * stride
         + (size_t)VIDEO_POS_X(cut->pos) * sizeof(uint32_t),
         video_views_cpu_row, &rows,
         VIDEO_POS_X(cut->pos) - VIDEO_POS_X(dst->pos),
         cy - VIDEO_POS_Y(dst->pos),
         (int)VIDEO_SCALE_W(cut->dims), (int)ch, step);
}

/* The scale a driver whose display hardware scales a surface to the
 * screen composes the views at, with each view drawn turned by @rot
 * quarter turns CCW: the most any drawn placement shrinks its view by,
 * so that no view is drawn larger than it is and the hardware does the
 * enlarging; at most 1, and 1 for interlaced, whose rows are the
 * screen's, or with nothing drawn. */
static INLINE float video_views_cpu_scale_rot(const video_views_map_t *map,
      const video_views_layout_t *layout, unsigned rot)
{
   unsigned i;
   float scale = 0.0f;
   bool odd    = (rot & 1u) != 0;
   if (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
      return 1.0f;
   for (i = 0; i < layout->num_placements; i++)
   {
      const video_views_placement_t *p  = &layout->placements[i];
      const struct retro_video_view *v = &map->views[p->view];
      unsigned vw, vh;
      float sw, sh;
      if (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
         continue;
      vw = odd ? v->height : v->width;
      vh = odd ? v->width  : v->height;
      sw = VIDEO_SCALE_W(p->dst.dims)
         ? (float)vw / VIDEO_SCALE_W(p->dst.dims) : 1.0f;
      sh = VIDEO_SCALE_H(p->dst.dims)
         ? (float)vh / VIDEO_SCALE_H(p->dst.dims) : 1.0f;
      if (sw > scale)
         scale = sw;
      if (sh > scale)
         scale = sh;
   }
   return (scale <= 0.0f || scale > 1.0f) ? 1.0f : scale;
}

static INLINE float video_views_cpu_scale(const video_views_map_t *map,
      const video_views_layout_t *layout)
{
   return video_views_cpu_scale_rot(map, layout, layout->turn);
}

/* @dims scaled by @scale, at least 1x1 */
static INLINE unsigned video_views_cpu_dims(unsigned dims, float scale)
{
   unsigned w = (unsigned)(VIDEO_SCALE_W(dims) * scale + 0.5f);
   unsigned h = (unsigned)(VIDEO_SCALE_H(dims) * scale + 0.5f);
   return VIDEO_SCALE_PACK(w ? w : 1, h ? h : 1);
}

/* @r scaled by @scale */
static INLINE void video_views_cpu_rect(const video_views_rect_t *r,
      float scale, video_views_rect_t *out)
{
   int x0    = (int)((float)VIDEO_POS_X(r->pos) * scale + 0.5f);
   int y0    = (int)((float)VIDEO_POS_Y(r->pos) * scale + 0.5f);
   int x1    = (int)((float)(VIDEO_POS_X(r->pos)
            + (int)VIDEO_SCALE_W(r->dims)) * scale + 0.5f);
   int y1    = (int)((float)(VIDEO_POS_Y(r->pos)
            + (int)VIDEO_SCALE_H(r->dims)) * scale + 0.5f);
   out->pos  = VIDEO_POS_PACK(x0, y0);
   out->dims = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
}

/* Placement @p of @layout at @scale, in a target of the layout's size
 * at that scale, @dims, or with @offscreen the canvas of both eyes side
 * by side: the whole of it in @dst, and in @cut the part drawn, inside
 * its own eye's area and the target. False when nothing is. */
static INLINE bool video_views_cpu_cut(const video_views_layout_t *layout,
      const video_views_placement_t *p, float scale, unsigned dims,
      bool offscreen, video_views_rect_t *dst, video_views_rect_t *cut)
{
   video_views_rect_t area;
   int x0, y0, x1, y1, ax, ay;
   unsigned tdims = offscreen
      ? VIDEO_SCALE_PACK(2 * VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims))
      : dims;
   video_views_cpu_rect(&p->dst, scale, dst);
   if (offscreen)
   {
      area.pos  = VIDEO_POS_PACK(p->area ? VIDEO_SCALE_W(dims) : 0, 0);
      area.dims = dims;
   }
   else if (layout->num_areas)
      video_views_cpu_rect(&layout->areas[p->area], scale, &area);
   else
   {
      area.pos  = VIDEO_POS_PACK(0, 0);
      area.dims = dims;
   }
   if (!video_views_clip(dst, tdims, cut))
      return false;
   x0 = VIDEO_POS_X(cut->pos);
   y0 = VIDEO_POS_Y(cut->pos);
   x1 = x0 + (int)VIDEO_SCALE_W(cut->dims);
   y1 = y0 + (int)VIDEO_SCALE_H(cut->dims);
   ax = VIDEO_POS_X(area.pos);
   ay = VIDEO_POS_Y(area.pos);
   if (x0 < ax)
      x0 = ax;
   if (y0 < ay)
      y0 = ay;
   if (x1 > ax + (int)VIDEO_SCALE_W(area.dims))
      x1 = ax + (int)VIDEO_SCALE_W(area.dims);
   if (y1 > ay + (int)VIDEO_SCALE_H(area.dims))
      y1 = ay + (int)VIDEO_SCALE_H(area.dims);
   if (     x1 <= x0 || y1 <= y0
         || !VIDEO_SCALE_W(dst->dims) || !VIDEO_SCALE_H(dst->dims))
      return false;
   cut->pos  = VIDEO_POS_PACK(x0, y0);
   cut->dims = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
   return true;
}

static INLINE void video_views_cpu_black(uint32_t *target, size_t tstride,
      const video_views_rect_t *r, unsigned lines)
{
   int first;
   unsigned y;
   unsigned h = video_views_cpu_lines(lines, r, &first);
   for (y = 0; y < h; y++)
      memset(target + ((size_t)first + (lines ? 2 * y : y)) * tstride
            + VIDEO_POS_X(r->pos), 0,
            VIDEO_SCALE_W(r->dims) * sizeof(uint32_t));
}

/* Blacks what none of the @count rectangles at @r, all inside the @w x
 * @h target, covers, in the rows @lines says: each pixel is written
 * once. */
static INLINE void video_views_cpu_clear_around(uint32_t *target,
      size_t tstride, int w, int h, const video_views_rect_t *r,
      unsigned count, unsigned lines)
{
   int y = 0;
   while (y < h)
   {
      /* The rows down to the next edge are alike */
      unsigned i;
      video_views_rect_t gap;
      int x    = 0;
      int next = h;
      for (i = 0; i < count; i++)
      {
         int top    = VIDEO_POS_Y(r[i].pos);
         int bottom = top + (int)VIDEO_SCALE_H(r[i].dims);
         if (top > y && top < next)
            next = top;
         if (bottom > y && bottom < next)
            next = bottom;
      }
      while (x < w)
      {
         int right = w;   /* where the gap at x ends */
         int past  = x;   /* where what covers x ends */
         for (i = 0; i < count; i++)
         {
            int left = VIDEO_POS_X(r[i].pos);
            int top  = VIDEO_POS_Y(r[i].pos);
            int end  = left + (int)VIDEO_SCALE_W(r[i].dims);
            if (top > y || top + (int)VIDEO_SCALE_H(r[i].dims) <= y)
               continue;
            if (left > x)
            {
               if (left < right)
                  right = left;
            }
            else if (end > past)
               past = end;
         }
         if (past > x)
         {
            x = past;
            continue;
         }
         gap.pos  = VIDEO_POS_PACK(x, y);
         gap.dims = VIDEO_SCALE_PACK(right - x, next - y);
         video_views_cpu_black(target, tstride, &gap, lines);
         x = right;
      }
      y = next;
   }
}

/* @r moved @x left and the composer's band up */
static INLINE void video_views_cpu_move(const video_views_cpu_t *cpu,
      video_views_rect_t *r, int x)
{
   r->pos = VIDEO_POS_PACK(VIDEO_POS_X(r->pos) - x,
         VIDEO_POS_Y(r->pos) - (int)cpu->top);
}

/* video_views_cpu_cut(), in the surface the composer draws: of one
 * eye's half with its lines set, and of its band */
static INLINE bool video_views_cpu_place(const video_views_cpu_t *cpu,
      const video_views_layout_t *layout, const video_views_placement_t *p,
      float scale, unsigned dims, bool offscreen,
      video_views_rect_t *dst, video_views_rect_t *cut)
{
   int y0, y1;
   int shift = (cpu->lines == 2) ? (int)VIDEO_SCALE_W(dims) : 0;
   if (     (cpu->lines && p->area != cpu->lines - 1)
         || !video_views_cpu_cut(layout, p, scale, dims, offscreen,
            dst, cut))
      return false;
   video_views_cpu_move(cpu, dst, shift);
   video_views_cpu_move(cpu, cut, shift);
   if (!cpu->rows)
      return true;
   y0 = VIDEO_POS_Y(cut->pos);
   y1 = y0 + (int)VIDEO_SCALE_H(cut->dims);
   if (y0 < 0)
      y0 = 0;
   if (y1 > (int)cpu->rows)
      y1 = (int)cpu->rows;
   if (y1 <= y0)
      return false;
   cut->pos  = VIDEO_POS_PACK(VIDEO_POS_X(cut->pos), y0);
   cut->dims = VIDEO_SCALE_PACK(VIDEO_SCALE_W(cut->dims), y1 - y0);
   return true;
}

/* @v over @dst, or black with no @v, the part in @cut blended into
 * @target at @alpha, below 255, of the rows the composer draws. False
 * with nothing drawn. */
static INLINE bool video_views_cpu_blend(video_views_cpu_t *cpu,
      enum scaler_pix_fmt fmt, enum scaler_type type,
      const struct retro_video_view *v, const void *frame, unsigned pitch,
      uint32_t *target, unsigned tstride, const video_views_rect_t *dst,
      const video_views_rect_t *cut, unsigned alpha)
{
   int y;
   unsigned w  = VIDEO_SCALE_W(cut->dims);
   int h       = (int)VIDEO_SCALE_H(cut->dims);
   int step    = cpu->lines ? 2 : 1;
   /* Even rows stay even ones */
   int odd     = VIDEO_POS_Y(cut->pos) & 1;
   size_t size = (size_t)w * (VIDEO_VIEWS_CPU_BAND + 1) * sizeof(uint32_t);

   if (size > cpu->aside_size)
   {
      uint32_t *grown = (uint32_t*)realloc(cpu->aside, size);
      if (!grown)
         return false;
      cpu->aside      = grown;
      cpu->aside_size = size;
   }
   if (!v)
      memset(cpu->aside, 0, size);
   for (y = 0; y < h; y += VIDEO_VIEWS_CPU_BAND)
   {
      int row, rows;
      video_views_rect_t at, part;
      int top   = VIDEO_POS_Y(cut->pos) + y - odd;
      part.pos  = VIDEO_POS_PACK(0, odd);
      part.dims = VIDEO_SCALE_PACK(w, h - y < VIDEO_VIEWS_CPU_BAND
            ? h - y : VIDEO_VIEWS_CPU_BAND);
      at.pos    = VIDEO_POS_PACK(VIDEO_POS_X(dst->pos)
            - VIDEO_POS_X(cut->pos), VIDEO_POS_Y(dst->pos) - top);
      at.dims   = dst->dims;
      if (v && !video_views_cpu_draw_view(cpu, fmt, type, v, frame, pitch,
               (uint8_t*)cpu->aside, w * sizeof(uint32_t), &at, &part))
         return false;
      rows      = (int)video_views_cpu_lines(cpu->lines, &part, &row);
      for (; rows > 0; rows--, row += step)
         video_views_mix_row(target + (size_t)(top + row) * tstride
               + VIDEO_POS_X(cut->pos), cpu->aside + (size_t)row * w, w,
               alpha);
   }
   return true;
}

/* @layout's placements drawn at @scale into the XRGB8888 @target, rows
 * @tstride pixels apart: the layout's size at that scale, @dims, or with
 * @offscreen the canvas of both eyes side by side, unblended. Black
 * where none is. Each view straight from the frame. With the composer's
 * lines set, one eye's alone, into those rows; with a band, that. */
static INLINE void video_views_cpu_draw_placements(video_views_cpu_t *cpu,
      const video_views_map_t *map, const video_views_layout_t *layout,
      const void *frame, unsigned pitch, enum scaler_pix_fmt fmt,
      enum scaler_type type, float scale, unsigned dims, bool offscreen,
      uint32_t *target, unsigned tstride)
{
   unsigned i;
   unsigned lines = cpu->lines;
   video_views_rect_t covered[VIDEO_VIEWS_MAX_PLACEMENTS];
   unsigned count = 0;
   unsigned tw    = (offscreen && !lines)
      ? 2 * VIDEO_SCALE_W(dims) : VIDEO_SCALE_W(dims);

   for (i = 0; i < layout->num_placements; i++)
   {
      video_views_rect_t dst;
      const video_views_placement_t *p = &layout->placements[i];
      /* An inset is over its base */
      if (     !(p->flags & (VIDEO_VIEWS_PLACEMENT_BLANK
                  | VIDEO_VIEWS_PLACEMENT_INSET))
            && video_views_cpu_place(cpu, layout, p, scale, dims, offscreen,
               &dst, &covered[count]))
         count++;
   }
   video_views_cpu_clear_around(target, tstride, (int)tw,
         (int)(cpu->rows ? cpu->rows : VIDEO_SCALE_H(dims)), covered, count,
         lines);
   for (i = 0; i < layout->num_placements; i++)
   {
      video_views_rect_t dst, cut;
      const video_views_placement_t *p = &layout->placements[i];
      unsigned alpha = cpu->translucent
         ? VIDEO_VIEWS_PLACEMENT_ALPHA(p->flags) : 255;
      /* A blank root's place is black already; a blank inset's is over
       * its base */
      if (     ((p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
               && !(p->flags & VIDEO_VIEWS_PLACEMENT_INSET))
            || !video_views_cpu_place(cpu, layout, p, scale, dims, offscreen,
               &dst, &cut))
         continue;
      if (alpha < 255 && video_views_cpu_blend(cpu, fmt, type,
               (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
               ? NULL : &map->views[p->view], frame, pitch, target, tstride,
               &dst, &cut, alpha))
         continue;
      if (     (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
            || !video_views_cpu_draw_view(cpu, fmt, type,
               &map->views[p->view], frame, pitch, (uint8_t*)target,
               tstride * sizeof(uint32_t), &dst, &cut))
         video_views_cpu_black(target, tstride, &cut, lines);
   }
}

/* Whether @layout can be composed at @dims: anaglyph takes a canvas of
 * a band, made here. Asked before video_views_cpu_compose(). */
static INLINE bool video_views_cpu_ready(video_views_cpu_t *cpu,
      const video_views_layout_t *layout, unsigned dims)
{
   uint32_t *grown;
   size_t size = (size_t)2 * VIDEO_SCALE_W(dims) * VIDEO_VIEWS_CPU_BAND
      * sizeof(uint32_t);
   if (     !layout->offscreen
         || layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED
         || size <= cpu->canvas_size)
      return true;
   if (!(grown = (uint32_t*)realloc(cpu->canvas, size)))
      return false;
   cpu->canvas      = grown;
   cpu->canvas_size = size;
   return true;
}

/* Both eyes side by side in the composer's canvas, from row @top on:
 * the rows drawn, up to a band of them */
static INLINE unsigned video_views_cpu_band(video_views_cpu_t *cpu,
      const video_views_map_t *map, const video_views_layout_t *layout,
      const void *frame, unsigned pitch, enum scaler_pix_fmt fmt,
      enum scaler_type type, float scale, unsigned dims, unsigned top)
{
   unsigned rows = VIDEO_SCALE_H(dims) - top;
   if (rows > VIDEO_VIEWS_CPU_BAND)
      rows = VIDEO_VIEWS_CPU_BAND;
   cpu->top  = top;
   cpu->rows = rows;
   video_views_cpu_draw_placements(cpu, map, layout, frame, pitch, fmt,
         type, scale, dims, true, cpu->canvas, 2 * VIDEO_SCALE_W(dims));
   cpu->top  = 0;
   cpu->rows = 0;
   return rows;
}

/* @layout's views composed at @scale into the XRGB8888 surface at
 * @pixels, rows @stride pixels apart, of the layout's size at that
 * scale (video_views_cpu_dims), once video_views_cpu_ready(). Anaglyph
 * blends the eyes a band at a time; interlaced, each eye's rows are
 * drawn in place.
 * Each view straight from the frame. */
static INLINE void video_views_cpu_compose(video_views_cpu_t *cpu,
      const video_views_map_t *map, const video_views_layout_t *layout,
      const void *frame, unsigned pitch, enum scaler_pix_fmt fmt,
      enum scaler_type type, float scale, unsigned dims,
      uint32_t *pixels, unsigned stride)
{
   unsigned y, rows;
   unsigned w = VIDEO_SCALE_W(dims);
   if (!layout->offscreen)
      video_views_cpu_draw_placements(cpu, map, layout, frame, pitch, fmt,
            type, scale, dims, false, pixels, stride);
   else if (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
   {
      for (cpu->lines = 1; cpu->lines <= 2; cpu->lines++)
         video_views_cpu_draw_placements(cpu, map, layout, frame, pitch,
               fmt, type, scale, dims, true, pixels, stride);
      cpu->lines = 0;
   }
   else
      for (y = 0; y < VIDEO_SCALE_H(dims); y += rows)
      {
         rows = video_views_cpu_band(cpu, map, layout, frame, pitch, fmt,
               type, scale, dims, y);
         video_views_blend_xrgb8888(cpu->canvas, 2 * w,
               pixels + (size_t)y * stride, stride,
               VIDEO_SCALE_PACK(w, rows), layout->stereo_mode);
      }
}

#endif
