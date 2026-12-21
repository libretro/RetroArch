/* Browser-managed range loading, decoding and A/V clock. Only the displayed
 * frame crosses into Wasm. Keep DOM access on the browser main thread. */
#include <emscripten.h>

struct gfx_web_movie
{
   gfx_thumbnail_playback_state_t state;
   struct texture_image frame;
   bool repeat;
};

static bool gfx_web_movie_open(gfx_thumbnail_t *t, const char *url)
{
   struct gfx_web_movie *m = (struct gfx_web_movie*)calloc(1, sizeof(*m));
   if (!m)
      return false;
   if (!MAIN_THREAD_EM_ASM_INT({
      if (typeof document === 'undefined') return 0;
      var v = document.createElement('video');
      var canvas = document.createElement('canvas');
      var ctx = canvas.getContext('2d', {willReadFrequently:true});
      if (!ctx) return 0;
      var movies = Module['raMovies'] || (Module['raMovies'] = {});
      var item = movies[$0] = ({video:v, ctx:ctx, dirty:true, time:-1});
      v.crossOrigin = 'anonymous';
      v.playsInline = true;
      v.src = UTF8ToString($1);
      if (v.requestVideoFrameCallback) {
         var mark = function() {
            if (movies[$0] !== item) return;
            item.dirty = true;
            item.id = v.requestVideoFrameCallback(mark);
         };
         mark();
      }
      v.play().catch(function() {});
      return 1;
   }, m, url))
   {
      free(m);
      return false;
   }
   t->web_movie = m;
   t->list_id = gfx_thumb_st.list_id;
   GFX_THUMB_STATUS_STORE(&t->status, GFX_THUMBNAIL_STATUS_PENDING);
   return true;
}

static void gfx_web_movie_close(gfx_thumbnail_t *t)
{
   struct gfx_web_movie *m = t->web_movie;
   MAIN_THREAD_EM_ASM({
      var item = Module['raMovies'][$0];
      delete Module['raMovies'][$0];
      var v = item.video;
      if (item.id !== undefined) v.cancelVideoFrameCallback(item.id);
      v.pause();
      v.removeAttribute('src');
      v.load();
   }, m);
   free(m->frame.pixels);
   free(m);
   t->web_movie = NULL;
}

static bool gfx_web_movie_command(struct gfx_web_movie *m, int op, double seconds)
{
   return MAIN_THREAD_EM_ASM_INT({
      var v = Module['raMovies'][$0].video;
      if (v.error) return 0;
      if ($1 === 1) v.pause();
      else if ($1 === 2) v.play().catch(function() {});
      else {
         if (!v.seekable.length) return 0;
         v.currentTime = Math.max(0, Math.min(v.duration, $2));
      }
      return 1;
   }, m, op, seconds);
}

static void gfx_web_movie_poll(gfx_thumbnail_t *t)
{
   struct gfx_web_movie *m = t->web_movie;
   struct texture_image *frame = &m->frame;
   gfx_surface_t *surface;
   double info[4];
   int flags = MAIN_THREAD_EM_ASM_INT({
      var item = Module['raMovies'][$0]; var v = item.video;
      if (v.error) return -1;
      v.loop = !!$1;
      var i = $2 >> 3;
      HEAPF64[i] = v.currentTime;
      HEAPF64[i+1] = isFinite(v.duration) ? v.duration : 0;
      var scale = Math.min(1, 1920 / Math.max(v.videoWidth, v.videoHeight));
      HEAPF64[i+2] = Math.round(v.videoWidth * scale);
      HEAPF64[i+3] = Math.round(v.videoHeight * scale);
      var dirty = v.requestVideoFrameCallback ? item.dirty : item.time !== v.currentTime;
      return (v.paused ? 1 : 0) | (v.seeking ? 2 : 0) |
         (v.seekable.length ? 4 : 0) | (v.ended ? 8 : 0) |
         (dirty && v.readyState >= 2 ? 16 : 0);
   }, m, (int)m->repeat, info);
   if (flags < 0)
      goto error;
   m->state.position_us = (int64_t)(info[0] * 1000000.0);
   m->state.duration_us = (int64_t)(info[1] * 1000000.0);
   m->state.paused = (flags & 1) != 0;
   m->state.seeking = (flags & 2) != 0;
   m->state.seekable = (flags & 4) != 0;
   if (flags & 8)
   {
      if (!(t->flags & GFX_THUMB_FLAG_MEDIA_ENDED))
         t->flags |= GFX_THUMB_FLAG_MEDIA_ENDED | GFX_THUMB_FLAG_MEDIA_COMPLETED;
   }
   else
      t->flags &= ~GFX_THUMB_FLAG_MEDIA_ENDED;
   if (!(flags & 16) || !info[2] || !info[3])
      return;
   if (frame->width != (unsigned)info[2] || frame->height != (unsigned)info[3])
   {
      free(frame->pixels);
      frame->width  = (unsigned)info[2];
      frame->height = (unsigned)info[3];
      frame->pixels = (uint32_t*)malloc(frame->width * frame->height * 4);
      if (!frame->pixels)
         goto error;
      m->state.dims = VIDEO_SCALE_PACK(frame->width, frame->height);
   }
   frame->supports_rgba = gfx_thumbnail_use_rgba();
   if (!MAIN_THREAD_EM_ASM_INT({
      var item = Module['raMovies'][$0]; var ctx = item.ctx; var v = item.video;
      try {
         if (ctx.canvas.width !== $2) ctx.canvas.width = $2;
         if (ctx.canvas.height !== $3) ctx.canvas.height = $3;
         ctx.drawImage(v, 0, 0, $2, $3);
         HEAPU8.set(ctx.getImageData(0, 0, $2, $3).data, $1);
         item.dirty = false;
         item.time = v.currentTime;
         return 1;
      } catch (e) { return 0; }
   }, m, frame->pixels, frame->width, frame->height))
      goto error;
   if (!frame->supports_rgba)
   {
      size_t i;
      for (i = 0; i < (size_t)frame->width * frame->height; i++)
      {
         uint32_t p = frame->pixels[i];
         frame->pixels[i] = (p & 0xff00ff00u) | ((p & 255) << 16) | ((p >> 16) & 255);
      }
   }
   surface = gfx_thumbnail_anim_surface(t, 0, 0, 0);
   if (!surface || !gfx_surface_submit_image_now_borrowed(surface, frame))
      goto error;
   gfx_thumbnail_surface_shown(t, surface, 0, false);
   return;

error:
   gfx_web_movie_close(t);
   GFX_THUMB_STATUS_STORE(&t->status, GFX_THUMBNAIL_STATUS_MISSING);
}
