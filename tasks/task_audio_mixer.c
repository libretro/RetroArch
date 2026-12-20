/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <memory/mem_stats.h>
#include "tasks_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <formats/data_transfer.h>
#include <streams/data_transfer_file.h>
#include <formats/audio.h>
#if defined(HAVE_RWEBM) && (defined(HAVE_RVORBIS) || defined(HAVE_ROPUS) || defined(HAVE_RDTS_DECODER))
#include <formats/rwebm.h>
#endif
#include <formats/rwav.h>
#include <file/file_path.h>
#include <audio/audio_mixer.h>
#include <compat/strl.h>
#include <string/stdstring.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <queues/task_queue.h>

#include "../file_path_special.h"
#include "../audio/audio_driver.h"
#include "../frontend/frontend_driver.h"
#include "../verbosity.h"

#include "task_file_transfer.h"
#include "task_audio_mixer.h"
#include "tasks_internal.h"

struct audio_mixer_userdata
{
   task_audio_mixer_viewer_t viewer;
   unsigned slot_selection_idx;
   enum audio_mixer_stream_type stream_type;
   enum audio_mixer_slot_selection_type slot_selection_type;
};

static void task_audio_mixer_user_free(retro_task_t *task, void *data)
{
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)data;
   if (!user) return;
   if (task && task->user_data == user) task->user_data = NULL;
   if (user->viewer.observer.release)
      user->viewer.observer.release(user->viewer.observer.user);
   free(user);
}

static void task_audio_mixer_user_viewer(struct audio_mixer_userdata *user,
      const task_audio_mixer_viewer_t *viewer)
{
   if (!user || !viewer) return;
   user->viewer = *viewer;
   if (viewer->observer.retain) viewer->observer.retain(viewer->observer.user);
}

static bool task_audio_mixer_add_prepared(audio_mixer_stream_params_t *params,
      struct audio_mixer_userdata *user, audio_mixer_sound_t *prepared)
{
   audio_mixer_voice_t *voice = NULL;
   size_t serial = 0;
   int slot = -1;
   bool result;
   task_audio_mixer_viewer_t *viewer = &user->viewer;
   if (!viewer->observer.samples) return audio_driver_mixer_add_stream(params);
   if (viewer->active && !viewer->active(viewer->observer.user))
   {
      if (prepared) audio_mixer_destroy(prepared);
      else if (params->buf_owner) params->buf_owner_free(params->buf_owner);
      return false;
   }
   if (!params->out_slot) params->out_slot = &slot;
   result = prepared
      ? audio_driver_mixer_add_prepared_stream_observed(params, prepared,
            &voice, &serial, &viewer->observer)
      : audio_driver_mixer_add_stream_observed(params, &voice, &serial,
            &viewer->observer);
   if (result && viewer->started && *params->out_slot >= 0)
      viewer->started(viewer->observer.user, (unsigned)*params->out_slot, voice, serial);
   return result;
}

static bool task_audio_mixer_add_stream(audio_mixer_stream_params_t *params,
      struct audio_mixer_userdata *user)
{
   return task_audio_mixer_add_prepared(params, user, NULL);
}

/* task_data handed to the upload callbacks: the classic buffer view
 * plus the data_transfer that owns the bytes, donated onward to the
 * mixer so no copy is ever made. */
struct audio_mixer_task_data
{
   nbio_buf_t b;
   struct data_transfer *xfer;
};

static void task_audio_mixer_release_xfer(void *owner)
{
   data_transfer_free((data_transfer_t*)owner);
}

struct audio_mixer_handle
{
   nbio_buf_t *buffer;
   retro_task_callback_t cb;
   enum audio_mixer_type type;
   char path[4095];
   bool copy_data_over;
   bool is_finished;
};

static void task_audio_mixer_load_free(retro_task_t *task)
{
   nbio_handle_t       *nbio        = (nbio_handle_t*)task->state;
   struct audio_mixer_handle *mixer = (struct audio_mixer_handle*)nbio->data;

   task_audio_mixer_user_free(task, task->user_data);

   if (mixer)
   {
      if (mixer->buffer)
      {
         if (mixer->buffer->path)
            free(mixer->buffer->path);
         free(mixer->buffer);
      }

      if (mixer->cb)
         mixer->cb(task, NULL, NULL, NULL);
   }

   if (nbio->path && *nbio->path)
      free(nbio->path);
   if (nbio->data)
      free(nbio->data);
   nbio_xfer_close(nbio);
   free(nbio);
}

static int cb_nbio_audio_mixer_load(void *data, size_t len)
{
   nbio_handle_t *nbio             = (nbio_handle_t*)data;
   struct audio_mixer_handle *mixer= (struct audio_mixer_handle*)nbio->data;
   void *ptr                       = (void*)nbio_xfer_ptr(nbio, &len);
   nbio_buf_t *buffer              = (nbio_buf_t*)calloc(1, sizeof(*mixer->buffer));

   if (!buffer)
      return -1;

   mixer->buffer                   = buffer;
   mixer->buffer->buf              = ptr;
   mixer->buffer->bufsize          = (unsigned)len;
   mixer->copy_data_over           = true;
   nbio->is_finished               = true;

   return 0;
}

static void task_audio_mixer_handle_upload_ogg(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_OGG;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_ogg_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_OGG;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_flac(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_FLAC;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_flac_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_FLAC;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_mp3(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_MP3;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_mp3_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_MP3;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_m4a(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_M4A;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

#if defined(HAVE_RAAC) && defined(HAVE_RMP4)
/* The full-load MOV path owns a complete, seekable buffer. Prepare
 * the replacement voice before handing it to the mixer, as for FLAC. */
static void task_audio_mixer_seek_movie(audio_mixer_stream_params_t *params,
      struct audio_mixer_userdata *user)
{
   task_audio_mixer_viewer_t *v = &user->viewer;
   unsigned rate = 0;
   uint64_t frame;
   audio_mixer_sound_t *sound;
   void *decoder = audio_transfer_new(AUDIO_TYPE_AAC);
   if (!decoder) goto fail;
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_AAC, params->buf, params->bufsize);
   audio_transfer_set_output_rate(decoder, AUDIO_TYPE_AAC, v->seek_rate);
   if (!audio_transfer_start(decoder, AUDIO_TYPE_AAC)
         || !audio_transfer_info(decoder, AUDIO_TYPE_AAC, NULL, &rate, NULL)
         || !rate) goto fail;
   frame = (uint64_t)(v->seek_us / 1000000) * rate
         + (uint64_t)(v->seek_us % 1000000) * rate / 1000000;
   if (!audio_transfer_seek(decoder, AUDIO_TYPE_AAC, frame)) goto fail;
   sound = audio_mixer_load_m4a_track_avail(params->buf, params->bufsize,
         params->bufsize, -1);
   if (!sound) goto fail;
   audio_mixer_sound_set_data_owner(sound, params->buf_owner, params->buf_owner_free);
   if (!audio_mixer_sound_set_prepared_transfer(sound, decoder, v->seek_rate, v->seek_s16))
   {
      audio_transfer_free(decoder, AUDIO_TYPE_AAC);
      audio_mixer_destroy(sound);
      return;
   }
   audio_mixer_sound_set_initial_paused(sound, true);
   task_audio_mixer_add_prepared(params, user, sound);
   return;

fail:
   if (decoder) audio_transfer_free(decoder, AUDIO_TYPE_AAC);
   params->buf_owner_free(params->buf_owner);
}
#endif

static void task_audio_mixer_handle_upload_m4a_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_M4A;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

#if defined(HAVE_RAAC) && defined(HAVE_RMP4)
   if (user->viewer.seek)
      task_audio_mixer_seek_movie(&params, user);
   else
#endif
      task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_framed(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_AC3;
#ifdef HAVE_RDTS_DECODER
   if (img->b.path && audio_decode_get_type(img->b.path) == AUDIO_TYPE_DTS)
      params.type = AUDIO_MIXER_TYPE_DTS;
#endif
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_lpcm(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_LPCM;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_framed_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_AC3;
#ifdef HAVE_RDTS_DECODER
   if (img->b.path && audio_decode_get_type(img->b.path) == AUDIO_TYPE_DTS)
      params.type = AUDIO_MIXER_TYPE_DTS;
#endif
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_lpcm_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_LPCM;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_opus(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_OPUS;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_opus_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_OPUS;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_weba(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_WEBA;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_weba_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_WEBA;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_mod(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_MOD;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_mod_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_MOD;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

#ifdef HAVE_RWAV
static void task_audio_mixer_handle_upload_wav(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_WAV;
   params.state                = AUDIO_STREAM_STATE_STOPPED;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}

static void task_audio_mixer_handle_upload_wav_and_play(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   audio_mixer_stream_params_t params;
   struct audio_mixer_task_data *img =
         (struct audio_mixer_task_data*)task_data;
   struct audio_mixer_userdata *user = (struct audio_mixer_userdata*)user_data;
   if (!img || !user)
   {
      if (img)
      {
         if (img->xfer)
            task_audio_mixer_release_xfer(img->xfer);
         if (img->b.path)
            free(img->b.path);
         free(img);
      }
      task_audio_mixer_user_free(task, user_data);
      return;
   }

   memset(&params, 0, sizeof(params));
   params.volume               = 1.0f;
   params.slot_selection_type  = user->slot_selection_type;
   params.slot_selection_idx   = user->slot_selection_idx;
   params.stream_type          = user->stream_type;
   params.type                 = AUDIO_MIXER_TYPE_WAV;
   params.state                = AUDIO_STREAM_STATE_PLAYING;
   params.buf                  = img->b.buf;
   params.bufsize              = img->b.bufsize;
   params.cb                   = NULL;
   params.buf_owner            = img->xfer;
   params.buf_owner_free       = task_audio_mixer_release_xfer;
   params.out_slot             = NULL;
   params.end_granule          = 0;
   params.basename             = (img->b.path && *img->b.path) ? (char*)path_basename_nocompression(img->b.path) : NULL;

   task_audio_mixer_add_stream(&params, user);

   if (img->b.path)
      free(img->b.path);
   free(img);
   task_audio_mixer_user_free(task, user_data);
}
#endif

bool task_audio_mixer_load_handler(retro_task_t *task)
{
   nbio_handle_t             *nbio  = (nbio_handle_t*)task->state;
   struct audio_mixer_handle *mixer = (struct audio_mixer_handle*)nbio->data;
   uint8_t flg                      = task_get_flags(task);

   if (
         nbio->is_finished
         && (mixer && !mixer->is_finished)
         && (mixer->copy_data_over)
         && (!((flg & RETRO_TASK_FLG_CANCELLED) > 0)))
   {
      struct audio_mixer_task_data *img = (struct audio_mixer_task_data*)
            malloc(sizeof(*img));

      if (img)
      {
         img->b.buf     = mixer->buffer->buf;
         img->b.bufsize = mixer->buffer->bufsize;
         img->b.path    = strdup(nbio->path);
         /* donate the transfer: the buffer lives inside it, and the
          * upload callback lends both onward to the mixer */
         img->xfer      = nbio->xfer;
         nbio->xfer     = NULL;
      }

      task_set_data(task, img);

      mixer->copy_data_over = false;
      mixer->is_finished    = true;

      return false;
   }

   return true;
}

#if defined(HAVE_AUDIOMIXER) && (defined(HAVE_RVORBIS) || defined(HAVE_RMP3) \
      || defined(HAVE_RFLAC) || defined(HAVE_RWAV) || defined(HAVE_RWMA))
/* ---- windowed streaming for large background music ----
 * Files past the threshold, in codecs whose buffer-mode access
 * pattern is head-bounded-open + monotonic reads + loop-to-head
 * (Vorbis, MP3, and FLAC, verified against the decoders), do not
 * get read
 * into memory at all: the sound borrows a data_transfer window - the
 * head resident forever, a window sliding with the decoder - and
 * this task, after opening the window and adding the stream, becomes
 * its feeder for the stream's lifetime.  Residency is head plus
 * window instead of the file. */

/* the fallback path below re-enters the public push functions */
bool task_push_audio_mixer_load(const char *fullpath,
      retro_task_callback_t cb, void *user_data, bool system,
      enum audio_mixer_slot_selection_type slot_selection_type,
      int slot_selection_idx);
bool task_push_audio_mixer_load_and_play(const char *fullpath,
      retro_task_callback_t cb, void *user_data, bool system,
      enum audio_mixer_slot_selection_type slot_selection_type,
      int slot_selection_idx);

/* Files past the threshold are windowed rather than read whole.  Where
 * the platform reports free memory and there is plenty, the threshold
 * doubles: reading a mid-sized file whole is simpler than feeding a
 * window for it, and on a machine with room to spare there is no reason
 * not to.  A platform that cannot report free memory returns 0 and
 * keeps the lower figure, as does one that can and has not got it. */
#define AMIX_WINDOW_THRESHOLD    (8 * 1024 * 1024)
#define AMIX_WINDOW_THRESHOLD_HI (16 * 1024 * 1024)
#define AMIX_WINDOW_KEEP      (2 * 1024 * 1024)
#define AMIX_WINDOW_LOOKAHEAD (2 * 1024 * 1024)
#define AMIX_WINDOW_MARGIN    (1 * 1024 * 1024)
/* How long the feeder parks between looks.  A feed leaves the frontier
 * a full lookahead ahead of the decoder, which this horizon would cover
 * at 20 MB/s; nothing wakes the feeder, since the decoder's position and
 * the release both move on the mixer thread. */
#define AMIX_WINDOW_PARK_USEC 100000

struct audio_mixer_wfeed
{
   char *path;
   struct data_transfer *dt;
   struct audio_mixer_userdata *user;
   void *seek_transfer;
   audio_mixer_sound_t *prepared;
   int   slot;
   enum audio_mixer_type mtype;
   bool  play;
   bool  added;          /* the sound borrows dt once this is set */
   bool  keep_set;       /* head sized to the decoder's start     */
   size_t punch_lo;      /* inert metadata span released from the  */
   size_t punch_hi;      /*  head after the decoder skips it       */
   int64_t end_granule;  /* windowed Opus: last-page granule, or 0 */
   size_t  avail;        /* windowed WebM: resident prefix, or 0    */
   /* Set by the sound's release, which audio_mixer runs on the mixer
    * thread as well as the caller's, and read by this task's handler on
    * the task thread. An atomic and not a volatile bool: volatile
    * orders nothing between the two. */
   retro_atomic_int_t dead;
};

#ifdef HAVE_RFLAC
/* Walk the FLAC metadata headers before the first window punch.
 * Borrow resident bytes and peek only beyond the head. The first frame
 * can follow megabytes of PICTURE data. Record the largest such span.
 * Return 0 to request a full load on unexpected input. */
static size_t task_audio_mixer_flac_first_frame(struct data_transfer *dt,
      const uint8_t *base, size_t flen, size_t *inert_lo, size_t *inert_hi)
{
   size_t keep = data_transfer_window_is_reserved(dt)
         ? AMIX_WINDOW_KEEP : flen;
   size_t  off  = 4;             /* past the fLaC magic */
   unsigned i;
   *inert_lo = 0;
   *inert_hi = 0;
   if (flen < 4 || memcmp(base, "fLaC", 4) != 0)
      return 0;
   for (i = 0; i < 64; i++)
   {
      size_t  blen;
      uint8_t last;
      uint8_t tmp[4];
      const uint8_t *h;
      if (off > flen || flen - off < 4)
         return 0;
      if (off + 4 <= keep)
         h = base + off;
      else
      {
         if (!data_transfer_window_peek(dt, off, tmp, 4))
            return 0;
         h = tmp;
      }
      last = h[0] >> 7;
      blen = ((size_t)h[1] << 16) | ((size_t)h[2] << 8) | (size_t)h[3];
      if ((h[0] & 0x7f) == 6 && blen > *inert_hi - *inert_lo)
      {
         /* the largest PICTURE block is the punch candidate */
         *inert_lo = off + 4;
         *inert_hi = off + 4 + blen;
      }
      off += 4 + blen;
      if (last)
         return off <= flen ? off : 0;
   }
   return 0;
}
#endif

#ifdef HAVE_ROPUS
/* Ogg page size at 'off' within a peeked buffer 'b' of length 'n'
 * (header only, no body needed): 0 if not a valid page there. */
static size_t task_audio_mixer_ogg_page(const uint8_t *b, size_t n,
      size_t off)
{
   size_t hdr, total;
   unsigned i, segs;
   if (off + 27 > n)
      return 0;
   if (memcmp(b + off, "OggS", 4) != 0 || b[off + 4] != 0)
      return 0;
   segs = b[off + 26];
   hdr  = 27 + segs;
   if (off + hdr > n)
      return 0;
   total = hdr;
   for (i = 0; i < segs; i++)
      total += b[off + 27 + i];
   return off + total <= n ? total : 0;
}

/* Find an Ogg stream's last-page granule from a bounded tail peek: an
 * Ogg page is at most 27 + 255 + 255*255 bytes, so a window past that
 * always contains the final page's start.  Scans the tail forward for
 * the last valid 'OggS' page and returns its granule, or -1 if the
 * tail could not be read or no page was found.  Reads only the tail,
 * never the whole file. */
static int64_t task_audio_mixer_opus_end_granule(struct data_transfer *dt,
      size_t flen)
{
   /* one max Ogg page (~65 KB) plus slack.  Heap, not stack: a 73 KB
    * frame overflows the default task-thread stack on 3DS/Vita and
    * Emscripten's 64 KB default.  This runs once per stream load, and
    * a failed scan already falls back to the classic full load, so a
    * failed allocation simply takes that path too. */
   size_t   win  = 65536 + 8192;
   size_t   base = flen > win ? flen - win : 0;
   size_t   n    = flen - base;
   size_t   i;
   long     last = -1;
   int64_t  ret  = -1;
   uint8_t *scratch = NULL;
   const uint8_t *buf;
   if (n < 27)
      return -1;
   /* At open the entire fallback buffer and the initial head are live. */
   if (!data_transfer_window_is_reserved(dt) || flen <= AMIX_WINDOW_KEEP)
      buf = data_transfer_window_base(dt, NULL) + base;
   else
   {
      if (!(scratch = (uint8_t*)malloc(n)))
         return -1;
      if (!data_transfer_window_peek(dt, base, scratch, n))
         goto done;
      buf = scratch;
   }
   for (i = 0; i + 27 <= n; i++)
      if (buf[i] == 'O' && buf[i + 1] == 'g' && buf[i + 2] == 'g'
            && buf[i + 3] == 'S' && buf[i + 4] == 0
            && task_audio_mixer_ogg_page(buf, n, i))
         last = (long)i;
   if (last >= 0)
   {
      uint64_t g = 0;
      unsigned k;
      for (k = 0; k < 8; k++)
         g |= (uint64_t)buf[(size_t)last + 6 + k] << (8 * k);
      /* -1 granule (continued page) is not a valid end bound */
      if (g != (uint64_t)-1)
         ret = (int64_t)g;
   }
done:
   free(scratch);
   return ret;
}
#endif

static void task_audio_mixer_wfeed_release(void *owner)
{
   /* runs when the sound is destroyed; the feeder task frees */
   retro_atomic_store_release_int(
         &((struct audio_mixer_wfeed*)owner)->dead, 1);
}

static void task_audio_mixer_wfeed_free(retro_task_t *task)
{
   struct audio_mixer_wfeed *w =
         (struct audio_mixer_wfeed*)task->state;
   if (!w)
      return;
   if (w->seek_transfer) audio_transfer_free(w->seek_transfer, AUDIO_TYPE_FLAC);
   if (!w->added && w->dt)
      data_transfer_free(w->dt);   /* never handed over */
   if (w->path)
      free(w->path);
   if (w->user)
      task_audio_mixer_user_free(NULL, w->user);
   free(w);
}

/* Exclusive preparation: the voice is not visible until seek is complete.
 * Encoded bytes remain borrowed from this task's own bounded window. */
static int task_audio_mixer_prepare_seek(struct audio_mixer_wfeed *w,
      const uint8_t *base, size_t length)
{
#ifdef HAVE_RFLAC
   task_audio_mixer_viewer_t *v = &w->user->viewer;
   size_t anchor, hi;
   unsigned rate;
   int result;
   if (w->mtype != AUDIO_MIXER_TYPE_FLAC || !v->seek_rate) return -1;
   if (!w->seek_transfer)
   {
      uint64_t frame;
      if (!data_transfer_window_feed_budget(w->dt, 0, AMIX_WINDOW_LOOKAHEAD,
               0, 256 * 1024, &w->avail)) return -1;
      w->seek_transfer = audio_transfer_new(AUDIO_TYPE_FLAC);
      if (!w->seek_transfer) return -1;
      audio_transfer_set_buffer_ptr(w->seek_transfer, AUDIO_TYPE_FLAC, (void*)base, length);
      audio_transfer_set_avail(w->seek_transfer, AUDIO_TYPE_FLAC, w->avail);
      audio_transfer_set_output_rate(w->seek_transfer, AUDIO_TYPE_FLAC, v->seek_rate);
      if (!audio_transfer_start(w->seek_transfer, AUDIO_TYPE_FLAC)
            || !audio_transfer_info(w->seek_transfer, AUDIO_TYPE_FLAC, NULL, &rate, NULL)
            || !rate) return -1;
      frame = (uint64_t)(v->seek_us / 1000000) * rate
         + (uint64_t)(v->seek_us % 1000000) * rate / 1000000;
      if (!audio_transfer_seek_begin_format(w->seek_transfer, AUDIO_TYPE_FLAC,
               frame, v->seek_s16)) return -1;
   }
   anchor = audio_transfer_buffer_tell(w->seek_transfer, AUDIO_TYPE_FLAC);
   if (anchor > length) return -1;
   if (anchor > w->avail) data_transfer_window_rewind(w->dt);
   data_transfer_window_rebase(w->dt, anchor);
   hi = length - anchor < 256 * 1024 ? length : anchor + 256 * 1024;
   if (!data_transfer_window_extend(w->dt, hi)
         || !data_transfer_window_feed_budget(w->dt, anchor, AMIX_WINDOW_LOOKAHEAD,
               AMIX_WINDOW_MARGIN, 256 * 1024, &w->avail)) return -1;
   audio_transfer_set_avail(w->seek_transfer, AUDIO_TYPE_FLAC, w->avail);
   result = audio_transfer_seek_step(w->seek_transfer, AUDIO_TYPE_FLAC);
   if (result != 1) return result;
   w->prepared = audio_mixer_load_flac((void*)base, length);
   if (!w->prepared) return -1;
   audio_mixer_sound_set_avail(w->prepared, w->avail);
   if (!audio_mixer_sound_set_prepared_transfer(w->prepared, w->seek_transfer,
            v->seek_rate, v->seek_s16))
   {
      audio_mixer_destroy(w->prepared);
      w->prepared = NULL;
      return -1;
   }
   w->seek_transfer = NULL;
   audio_mixer_sound_set_initial_paused(w->prepared, true);
   audio_mixer_sound_set_data_owner(w->prepared, w, task_audio_mixer_wfeed_release);
   return 1;
#else
   (void)w; (void)base; (void)length;
   return -1;
#endif
}

/* Note on cancellation: this handler deliberately does not check
 * RETRO_TASK_FLG_CANCELLED, and must not be "fixed" to.
 *
 * Once the stream is handed over, the sound decodes on the audio
 * thread straight out of the window this task advances.  Pages ahead
 * of the frontier are reserved but uncommitted, so a decoder that
 * outruns its feeder faults rather than reading zeros - which means
 * the feeder is not a background convenience that can stop early, it
 * is a liveness requirement for as long as the sound exists.  A task
 * that finished on the cancelled flag would leave the sound playing
 * with nobody extending the window ahead of it.
 *
 * The sound's own release callback sets w->dead, and that - not
 * cancellation - is what ends this task.  Everything before the
 * handover can still bail freely; every goto bail below sits above
 * the point where ownership transfers. */
static void task_audio_mixer_handle_wfeed(retro_task_t *task)
{
   struct audio_mixer_wfeed *w =
         (struct audio_mixer_wfeed*)task->state;
   int64_t tell;

   if (retro_atomic_load_acquire_int(&w->dead))
   {
      /* the borrowing sound is gone: the window with it */
      data_transfer_free(w->dt);
      w->dt    = NULL;
      w->added = false;
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   if (!w->added)
   {
      /* first tick: open the window, identify the codec, hand the
       * stream over, then settle into feeding */
      audio_mixer_stream_params_t params;
      size_t flen           = 0;
      const uint8_t *base   = NULL;

      if (w->user->viewer.active && !w->user->viewer.active(w->user->viewer.observer.user))
      { task_set_flags(task, RETRO_TASK_FLG_FINISHED, true); return; }
      if (!w->dt)
      {
      if (!(w->dt = data_transfer_open_window(w->path,
            w->mtype == AUDIO_MIXER_TYPE_WMA ? 64*1024 : AMIX_WINDOW_KEEP)))
         goto bail;
      base = data_transfer_window_base(w->dt, &flen);
#ifdef HAVE_RWMA
      if (w->mtype == AUDIO_MIXER_TYPE_WMA)
      {
         size_t keep = flen < 64*1024 ? flen : 64*1024;
         if (flen >= 30 && !memcmp(base,"\x30\x26\xb2\x75\x8e\x66\xcf\x11",8))
         {
            uint64_t header = 0;
            unsigned i;
            for (i = 0; i < 8; i++) header |= (uint64_t)base[16+i] << (i*8);
            if (header > 16*1024*1024 || header > flen || flen-(size_t)header < 50)
               goto bail;
            w->punch_hi = (size_t)header + 50;
            keep = w->punch_hi > (size_t)-1 - 64*1024 ? flen : w->punch_hi + 64*1024;
            if (keep > flen) keep = flen;
            if (!data_transfer_window_grow_keep(w->dt, keep)) goto bail;
         }
         w->avail = keep;
      }
#endif

      if (w->mtype == AUDIO_MIXER_TYPE_OGG)
      {
         /* an .ogg can wrap Opus, whose seek pattern is not
          * window-verified: only Vorbis streams windowed */
         if (audio_transfer_ogg_audio_type(base,
               flen < AMIX_WINDOW_KEEP ? flen : AMIX_WINDOW_KEEP)
               != AUDIO_TYPE_VORBIS)
            goto bail;
      }
#ifdef HAVE_RAAC
      if (w->mtype == AUDIO_MIXER_TYPE_M4A)
      {
         /* Confirm ADTS or LOAS at the head: both buffer paths expose
          * a windowable cursor. A file that reached here as raw AAC
          * but is really an MP4 (or anything
          * without the syncword) falls back to the classic load. */
         const uint8_t *sync = base;
         if (flen < 2
               || !((sync[0] == 0xFF && (sync[1] & 0xF6) == 0xF0)
                  || (sync[0] == 0x56 && (sync[1] & 0xE0) == 0xE0)))
            goto bail;
      }
#endif
#ifdef HAVE_ROPUS
      if (w->mtype == AUDIO_MIXER_TYPE_OPUS)
      {
         /* Confirm this .opus is really Ogg-Opus (the head must open
          * as an Opus stream, not e.g. a mislabelled Vorbis), then
          * find the last-page granule from a bounded tail peek and
          * carry it so add_stream can inject it - the decoder then
          * skips its full-file end scan.  A tail that cannot be read
          * or holds no page falls back to the classic full load. */
         if (audio_transfer_ogg_audio_type(base,
               flen < AMIX_WINDOW_KEEP ? flen : AMIX_WINDOW_KEEP)
               != AUDIO_TYPE_OPUS)
            goto bail;
         w->end_granule = task_audio_mixer_opus_end_granule(w->dt, flen);
         if (w->end_granule <= 0)
            goto bail;
      }
#endif
#ifdef HAVE_RWAV
      if (w->mtype == AUDIO_MIXER_TYPE_WAV_STREAM)
      {
         /* The head must carry the whole chunk list: the decoder
          * walks it at open and again on every loop seek, and both
          * happen on the audio thread with nothing extending the
          * window ahead of them.  Parse bounded by the head - a file
          * whose 'data' chunk sits past it (a huge LIST, cover art)
          * simply falls back to the classic full load rather than
          * walking into the reserved space beyond the frontier.
          * This also confirms the format is one the arm streams. */
         rwav_t hdr;
         if (rwav_parse(&hdr, base,
               flen < AMIX_WINDOW_KEEP ? flen : AMIX_WINDOW_KEEP)
               != RWAV_ITERATE_DONE)
            goto bail;
         w->avail = flen < AMIX_WINDOW_KEEP ? flen : AMIX_WINDOW_KEEP;
      }
#endif
#ifdef HAVE_RFLAC
      if (w->mtype == AUDIO_MIXER_TYPE_FLAC)
      {
         /* the loop seek lands on the first audio frame - on the
          * audio thread, before any feeder tick - and PICTURE
          * metadata can push that frame past any fixed head.  Walk
          * the block headers, grow the head to cover the frame, and
          * remember the largest inert block to punch back out once
          * the decoder has skipped it. */
         size_t ff = task_audio_mixer_flac_first_frame(w->dt, base, flen,
               &w->punch_lo, &w->punch_hi);
         if (!ff)
            goto bail;
         w->avail = AMIX_WINDOW_KEEP;
         if (ff + (512 * 1024) > AMIX_WINDOW_KEEP)
         {
            w->avail = ff + AMIX_WINDOW_MARGIN;
            if (!data_transfer_window_grow_keep(w->dt, w->avail))
               goto bail;
         }
         if (w->avail > (size_t)flen)
            w->avail = (size_t)flen;
      }
#endif

#if defined(HAVE_RWEBM) && (defined(HAVE_RVORBIS) || defined(HAVE_ROPUS) || defined(HAVE_RDTS_DECODER))
      if (w->mtype == AUDIO_MIXER_TYPE_WEBA)
      {
         /* Parse the container header bounded by the head, the way the
          * WAV arm parses its chunk list: a file whose Tracks sit past
          * the head falls back to the classic full load rather than
          * reading into the reserved space beyond it.  rwebm walks the
          * segment's top-level children as far as its wall, so the
          * wall is what keeps this off unpopulated pages - the bounded
          * opener is not an optimisation here, it is the correctness
          * condition.  Out of it come the codec and the media floor,
          * everything below which is header material the demuxer keeps
          * borrowed pointers into for its lifetime. */
         size_t   keep  = flen < AMIX_WINDOW_KEEP
                        ? (size_t)flen : AMIX_WINDOW_KEEP;
         rwebm_t *probe = rwebm_open_memory_avail(base, (size_t)flen,
               keep, NULL);
         size_t   floor = 0;
         bool     ok    = false;   /* a codec this arm can window */
         if (probe)
         {
            int i;
            for (i = 0; i < rwebm_num_tracks(probe); i++)
            {
               const rwebm_track *tr = rwebm_get_track(probe, i);
               if (!tr || tr->type != RWEBM_TRACK_AUDIO)
                  continue;
#ifdef HAVE_RDTS_DECODER
               if (tr->codec == RWEBM_CODEC_DTS && !tr->codec_private_size)
                  ok = true;
#endif
               if (!tr->codec_private_size && !ok) continue;
#ifdef HAVE_RVORBIS
               if (tr->codec == RWEBM_CODEC_VORBIS)
                  ok = true;
#endif
#ifdef HAVE_ROPUS
               if (tr->codec == RWEBM_CODEC_OPUS)
                  ok = true;
#endif
               if (ok)
                  break;
            }
            floor = rwebm_media_floor(probe);
            rwebm_close(probe);
         }
         if (!ok || !floor)
            goto bail;
         if (floor + AMIX_WINDOW_MARGIN > AMIX_WINDOW_KEEP
               && !data_transfer_window_grow_keep(w->dt,
                     floor + AMIX_WINDOW_MARGIN))
            goto bail;
         /* What the decoder's own open may read.  The head covers the
          * floor after the grow above, so this is the head. */
         w->avail = floor + AMIX_WINDOW_MARGIN > AMIX_WINDOW_KEEP
                  ? floor + AMIX_WINDOW_MARGIN : AMIX_WINDOW_KEEP;
         if (w->avail > (size_t)flen)
            w->avail = (size_t)flen;
      }
#endif

      }
      base = data_transfer_window_base(w->dt, &flen);
      if (w->user->viewer.seek)
      {
         unsigned budget = 16;
         int ready;
         do { ready = task_audio_mixer_prepare_seek(w, base, flen); }
         while (!ready && --budget);
         if (!ready) return;
         if (ready < 0) goto bail;
      }
      memset(&params, 0, sizeof(params));
      params.volume               = 1.0f;
      params.slot_selection_type  = w->user->slot_selection_type;
      params.slot_selection_idx   = w->user->slot_selection_idx;
      params.stream_type          = w->user->stream_type;
      params.type                 = w->mtype;
      params.state                = w->play
            ? AUDIO_STREAM_STATE_PLAYING : AUDIO_STREAM_STATE_STOPPED;
      params.buf                  = (void*)base;
      params.bufsize              = flen;
      params.cb                   = NULL;
      params.basename             = (char*)path_basename_nocompression(
            w->path);
      params.buf_owner            = w;
      params.buf_owner_free       = task_audio_mixer_wfeed_release;
      params.out_slot             = &w->slot;
      params.end_granule          = w->end_granule;
      params.avail                = w->avail;

      w->added = true;   /* ownership transfers on the call in every
                          * outcome: from here the release runs */
      if (!task_audio_mixer_add_prepared(&params, w->user, w->prepared))
      {
         /* release already ran synchronously: dead is set and the
          * next tick frees the window */
         return;
      }
      /* the decoder has opened and seek-skipped the metadata: an
       * inert block inside the grown head can leave residency now */
      if (w->punch_hi > w->punch_lo
            && w->punch_hi - w->punch_lo >= (256 * 1024))
         data_transfer_window_punch(w->dt, w->punch_lo, w->punch_hi);
      return;
   }

   tell = audio_driver_mixer_stream_byte_tell((unsigned)w->slot);
   if (tell >= 0)
   {
      bool fed = true;

      if (!w->keep_set)
      {
         /* First sighting of the decoder's start position.  The
          * loop seek lands here on the audio thread, before any
          * feeder tick, so the head must cover it - and FLAC
          * metadata (PICTURE blocks) can push the first frame past
          * any fixed head.  Grow the head to the decoder's start
          * plus slack once, now that the position is known. */
         if ((size_t)tell + (512 * 1024) > AMIX_WINDOW_KEEP)
            fed = data_transfer_window_grow_keep(w->dt,
                  (size_t)tell + (1024 * 1024));
         w->keep_set = true;
      }
      if (fed)
         fed = data_transfer_window_feed(w->dt, (size_t)tell,
               AMIX_WINDOW_LOOKAHEAD, AMIX_WINDOW_MARGIN);
      if (fed && w->avail)
      {
         /* Follow the window forward.  A demuxer that reads only at
          * its own cursor needs a wall ahead of that cursor, not a
          * promise about every byte below it, so the lookahead the
          * feed just committed is the right figure.  Monotonic: the
          * decoder clamps a value below the one it holds. */
         size_t hi = (size_t)tell + AMIX_WINDOW_LOOKAHEAD;
         /* Native FLAC loops restart with only the head resident. */
         if (w->mtype != AUDIO_MIXER_TYPE_FLAC && hi < w->avail)
            hi = w->avail;
         w->avail = hi;
         audio_driver_mixer_stream_set_avail((unsigned)w->slot, hi);
      }

      if (!fed)
      {
         /* The window cannot be maintained any longer - the file
          * shrank, or the read errored - and the transfer has
          * settled, so nothing will extend it again.
          *
          * Merely giving up on the feed is not an option here.  The
          * decoder runs on the audio thread straight out of this
          * window, and pages ahead of the frontier are reserved but
          * uncommitted, so a sound left playing against a frozen
          * window does not glitch, it faults - the same reason the
          * note above this handler gives for ignoring cancellation.
          * Destroy the sound instead.  The release callback runs
          * synchronously inside the removal and sets dead, so the
          * next tick frees the window and finishes the task by the
          * ordinary path.
          *
          * Note this returns rather than jumping to bail.  Every
          * goto bail sits above the handover, as the note says, and
          * bail frees the window - doing that here would pull it out
          * from under a live sound.  Nor is bail's fall back to the
          * classic full load right here: that is for failures before
          * anything is playing, whereas reading this file has just
          * failed, so a full load would most likely fail the same
          * way, and restarting the music from the beginning
          * underneath a listener is not a recovery worth making. */
         RARCH_ERR("[Audio mixer] Lost the streaming window for "
               "\"%s\", stopping the stream.\n", w->path);
         audio_driver_mixer_remove_stream((unsigned)w->slot);
         return;
      }
   }
   /* Fed, or a stopped stream (tell < 0 while not dead): nothing to do
    * until the decoder has eaten into the lookahead. */
   task_queue_park(task, AMIX_WINDOW_PARK_USEC);
   return;

bail:
   if (w->dt)
   {
      data_transfer_free(w->dt);
      w->dt = NULL;
   }
#ifdef HAVE_RWMA
   if (w->mtype == AUDIO_MIXER_TYPE_WMA)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
#endif
   /* A failed seek must never restart the song from its beginning. */
   if (w->user->viewer.seek)
   { task_set_flags(task, RETRO_TASK_FLG_FINISHED, true); return; }
   /* fall back to the classic full-load path */
   if (w->play)
      task_push_audio_mixer_load_and_play(w->path, NULL, NULL,
            w->user->stream_type == AUDIO_STREAM_TYPE_SYSTEM,
            w->user->slot_selection_type, w->user->slot_selection_idx);
   else
      task_push_audio_mixer_load(w->path, NULL, NULL,
            w->user->stream_type == AUDIO_STREAM_TYPE_SYSTEM,
            w->user->slot_selection_type, w->user->slot_selection_idx);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* What reading a file of the doubled threshold whole would cost, judged
 * against the same quarter-of-free-memory admission the thumbnail
 * loader uses.  For the compressed types that cost is the file itself,
 * which the sound holds and decodes from as it plays.  A WAV is also
 * converted at load, to float or s16 PCM, which for the common 16-bit
 * stereo case is two more times the file on top of it. */
static int64_t task_audio_mixer_threshold(enum audio_mixer_type mtype)
{
   uint64_t free_mem = mem_stats_free();
   uint64_t charge   = (uint64_t)AMIX_WINDOW_THRESHOLD_HI;

   if (mtype == AUDIO_MIXER_TYPE_WAV_STREAM)
      charge *= 3;
   if (free_mem && charge <= free_mem / 4)
      return (int64_t)AMIX_WINDOW_THRESHOLD_HI;
   return (int64_t)AMIX_WINDOW_THRESHOLD;
}

/* Returns true when the load was taken over by the windowed path. */
static bool task_audio_mixer_try_windowed(const char *fullpath,
      bool system, bool play,
      enum audio_mixer_slot_selection_type slot_selection_type,
      int slot_selection_idx, const task_audio_mixer_viewer_t *viewer)
{
   enum audio_mixer_type mtype = AUDIO_MIXER_TYPE_NONE;
   struct audio_mixer_wfeed *w = NULL;
   retro_task_t *t             = NULL;
   const char *ext             = path_get_extension(fullpath);
   int64_t sz;

   if (!ext)
      return false;
#ifdef HAVE_RWMA
   if (string_is_equal_noncase(ext, "wma") || string_is_equal_noncase(ext, "xwma"))
      mtype = AUDIO_MIXER_TYPE_WMA;
#endif
#ifdef HAVE_RVORBIS
   if (string_is_equal_noncase(ext, "ogg"))
      mtype = AUDIO_MIXER_TYPE_OGG;
#endif
#ifdef HAVE_RMP3
   if (string_is_equal_noncase(ext, "mp3"))
      mtype = AUDIO_MIXER_TYPE_MP3;
#endif
#ifdef HAVE_RFLAC
   if (string_is_equal_noncase(ext, "flac"))
      mtype = AUDIO_MIXER_TYPE_FLAC;
#endif
#ifdef HAVE_RAAC
   /* Raw ADTS/LOAS streams are window-eligible: decoder open reads
    * the initial configuration, reads run monotonically forward, and
    * the loop seek returns to the head. An
    * .m4a/MP4 is excluded here - its moov can be trailing and the
    * demuxer seeks - so it keeps the classic full load.  The actual
    * ADTS/LOAS syncword is still verified from the head below, the way OGG
    * confirms Vorbis rather than Opus. */
   if (string_is_equal_noncase(ext, "aac")
         || string_is_equal_noncase(ext, "loas")
         || string_is_equal_noncase(ext, "latm"))
      mtype = AUDIO_MIXER_TYPE_M4A;
#endif
#ifdef HAVE_RWAV
   /* A .wav streams once its arm stopped decoding whole: the open
    * reads the chunk list only, reads run monotonically forward with
    * the frame cursor, and the loop seek returns to the first frame,
    * which the head holds.  Confirmed against the head below, the way
    * OGG confirms Vorbis rather than Opus. */
   if (string_is_equal_noncase(ext, "wav"))
      mtype = AUDIO_MIXER_TYPE_WAV_STREAM;
#endif
#ifdef HAVE_ROPUS
   /* An .opus is Ogg-Opus: pages read monotonically forward (pg_off)
    * and the loop seek returns to the first audio page.  Its one
    * whole-file dependency - the end-granule scan - is satisfied
    * below from a bounded tail peek and injected, so it does not
    * force the tail resident. */
   if (string_is_equal_noncase(ext, "opus"))
      mtype = AUDIO_MIXER_TYPE_OPUS;
#endif
#if defined(HAVE_RWEBM) && (defined(HAVE_RVORBIS) || defined(HAVE_ROPUS) || defined(HAVE_RDTS_DECODER))
   /* Matroska/WebM holding Vorbis, Opus or optional DTS core streams.  rwebm's header parse is bounded
    * by whatever prefix it is told is resident, the packet walk runs
    * monotonically forward through the clusters, and a loop seek
    * rewinds it to the first one.  The arm's own whole-file dependency
    * went when it stopped pre-walking the packets to find the end.
    * The codec is confirmed from the head below; unsupported codecs use the full-load fallback. */
   if (string_is_equal_noncase(ext, "weba") || string_is_equal_noncase(ext, "mka")
         || string_is_equal_noncase(ext, "mkv"))
      mtype = AUDIO_MIXER_TYPE_WEBA;
#endif
   if (mtype == AUDIO_MIXER_TYPE_NONE)
      return false;
   sz = path_get_size(fullpath);
   /* Below the lower threshold the answer cannot depend on how much
    * memory there is, so do not go and ask: the query costs a file read
    * on some platforms and, on one that has no accounting to consult, a
    * probe that transiently allocates most of RAM.  Menu sounds come
    * through here, and they are kilobytes. */
   if (!viewer && mtype != AUDIO_MIXER_TYPE_WMA && sz < (int64_t)AMIX_WINDOW_THRESHOLD)
      return false;
   if (!viewer && mtype != AUDIO_MIXER_TYPE_WMA && sz < task_audio_mixer_threshold(mtype))
      return false;

   if (!(t = task_init()))
      return false;
   if (!(w = (struct audio_mixer_wfeed*)calloc(1, sizeof(*w))))
      goto error;
   retro_atomic_int_init(&w->dead, 0);
   if (!(w->user = (struct audio_mixer_userdata*)
         calloc(1, sizeof(*w->user))))
      goto error;
   if (!(w->path = strdup(fullpath)))
      goto error;
   task_audio_mixer_user_viewer(w->user, viewer);
   w->mtype                     = mtype;
   w->play                      = play;
   w->slot                      = -1;
   w->user->stream_type         = system
         ? AUDIO_STREAM_TYPE_SYSTEM : AUDIO_STREAM_TYPE_USER;
   w->user->slot_selection_type = slot_selection_type;
   w->user->slot_selection_idx  = slot_selection_idx;

   t->state   = w;
   t->handler = task_audio_mixer_handle_wfeed;
   t->cleanup = task_audio_mixer_wfeed_free;
   t->flags  |= RETRO_TASK_FLG_MUTE;
   task_queue_push(t);
   return true;

error:
   if (w)
   {
      if (w->user)
         task_audio_mixer_user_free(NULL, w->user);
      if (w->path)
         free(w->path);
      free(w);
   }
   free(t);
   return false;
}
#endif /* windowed streaming */

static bool task_audio_mixer_load_and_play(
      const char *fullpath, retro_task_callback_t cb, void *user_data,
      bool system,
      enum audio_mixer_slot_selection_type slot_selection_type,
      int slot_selection_idx, const task_audio_mixer_viewer_t *viewer)
{
#if defined(HAVE_AUDIOMIXER) && (defined(HAVE_RVORBIS) || defined(HAVE_RMP3) \
      || defined(HAVE_RFLAC) || defined(HAVE_RWAV) || defined(HAVE_RWMA))
   if (task_audio_mixer_try_windowed(fullpath, system, true,
         slot_selection_type, slot_selection_idx, viewer))
      return true;
#endif
   {
   nbio_handle_t             *nbio    = NULL;
   struct audio_mixer_handle   *mixer = NULL;
   retro_task_t                   *t  = task_init();
   struct audio_mixer_userdata *user  = (struct audio_mixer_userdata*)calloc(1, sizeof(*user));
   /* We are comparing against a fixed list of file
    * extensions, the longest (jpeg) being 4 characters
    * in length. We therefore only need to extract the first
    * 5 characters from the extension of the input path
    * to correctly validate a match */
   const char *ext                    = NULL;
   char ext_lower[6];

   task_audio_mixer_user_viewer(user, viewer);
   if (!t || !user)
      goto error;

   if (!(nbio = (nbio_handle_t*)calloc(1, sizeof(*nbio))))
      goto error;

   nbio->path         = strdup(fullpath);
   /* NULL-check strdup: downstream strdup(nbio->path) calls at
    * lines 72 and 429 assume this is non-NULL.  strdup(NULL) is
    * UB per POSIX; glibc crashes.  Fail the task setup so the
    * caller can surface the error. */
   if (!nbio->path)
      goto error;

   if (!(mixer = (struct audio_mixer_handle*)calloc(1, sizeof(*mixer))))
      goto error;

   mixer->is_finished = false;

   strlcpy(mixer->path, fullpath, sizeof(mixer->path));

   nbio->type         = NBIO_TYPE_NONE;
   mixer->type        = AUDIO_MIXER_TYPE_NONE;

   /* Get file extension */
   ext                = strrchr(fullpath, '.');

   if (!ext || (*(++ext) == '\0'))
      goto error;

   /* Copy and convert to lower case */
   strlcpy(ext_lower, ext, sizeof(ext_lower));
   string_to_lower(ext_lower);

#ifdef HAVE_RWAV
   if (string_is_equal(ext_lower, "wav"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_WAV;
      nbio->type      = NBIO_TYPE_WAV;
      t->callback     = task_audio_mixer_handle_upload_wav_and_play;
   }
   else
#endif
      if (string_is_equal(ext_lower, "ogg")
         || string_is_equal(ext_lower, "oga"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_OGG;
      nbio->type      = NBIO_TYPE_OGG;
      t->callback     = task_audio_mixer_handle_upload_ogg_and_play;
   }
   else if (string_is_equal(ext_lower, "mp3"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_MP3;
      nbio->type      = NBIO_TYPE_MP3;
      t->callback     = task_audio_mixer_handle_upload_mp3_and_play;
   }
   else if (string_is_equal(ext_lower, "m4a")
         || (viewer && (string_is_equal(ext_lower, "mov")
                     || string_is_equal(ext_lower, "mp4")))
         || string_is_equal(ext_lower, "aac")
         || string_is_equal(ext_lower, "loas")
         || string_is_equal(ext_lower, "latm"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_M4A;
      nbio->type      = NBIO_TYPE_M4A;
      t->callback     = task_audio_mixer_handle_upload_m4a_and_play;
   }
#ifdef HAVE_RDTS_DECODER
   else if (string_is_equal(ext_lower, "dts"))
   {
      mixer->type = AUDIO_MIXER_TYPE_DTS;
      nbio->type = NBIO_TYPE_DTS;
      t->callback = task_audio_mixer_handle_upload_framed_and_play;
   }
#endif
   else if (string_is_equal(ext_lower, "ac3")
         || string_is_equal(ext_lower, "eac3")
         || string_is_equal(ext_lower, "ec3"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_AC3;
      nbio->type      = NBIO_TYPE_AC3;
      t->callback     = task_audio_mixer_handle_upload_framed_and_play;
   }
   else if (string_is_equal(ext_lower, "lpcm")
         || string_is_equal(ext_lower, "pcm"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_LPCM;
      nbio->type      = NBIO_TYPE_LPCM;
      t->callback     = task_audio_mixer_handle_upload_lpcm_and_play;
   }
   else if (string_is_equal(ext_lower, "opus"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_OPUS;
      nbio->type      = NBIO_TYPE_OPUS;
      t->callback     = task_audio_mixer_handle_upload_opus_and_play;
   }
   else if (string_is_equal(ext_lower, "weba")
         || string_is_equal(ext_lower, "mka")
         || string_is_equal(ext_lower, "mkv"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_WEBA;
      nbio->type      = NBIO_TYPE_WEBM;
      t->callback     = task_audio_mixer_handle_upload_weba_and_play;
   }
   else if (string_is_equal(ext_lower, "flac"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_FLAC;
      nbio->type      = NBIO_TYPE_FLAC;
      t->callback     = task_audio_mixer_handle_upload_flac_and_play;
   }
   else if (
            string_is_equal(ext_lower, "mod")
         || string_is_equal(ext_lower, "s3m")
         || string_is_equal(ext_lower, "xm"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_MOD;
      nbio->type      = NBIO_TYPE_MOD;
      t->callback     = task_audio_mixer_handle_upload_mod_and_play;
   }

   if (system)
      user->stream_type      = AUDIO_STREAM_TYPE_SYSTEM;
   else
      user->stream_type      = AUDIO_STREAM_TYPE_USER;

   user->slot_selection_type = slot_selection_type;
   user->slot_selection_idx  = slot_selection_idx;

   nbio->data                = (struct audio_mixer_handle*)mixer;
   nbio->is_finished         = false;
   nbio->cb                  = &cb_nbio_audio_mixer_load;
   nbio->status              = NBIO_STATUS_INIT;

   t->state           = nbio;
   t->handler         = task_file_load_handler;
   t->cleanup         = task_audio_mixer_load_free;
   t->user_data       = user;

   task_queue_push(t);

   return true;

error:
   if (nbio)
   {
      if (nbio->path && *nbio->path)
         free(nbio->path);
      if (nbio->data)
         free(nbio->data);
      nbio_xfer_close(nbio);
      free(nbio);
   }
   if (user)
      task_audio_mixer_user_free(t, user);
   if (t)
      free(t);

   RARCH_ERR("[Audio mixer] Failed to open \"%s\".\n",
         fullpath);

   return false;
   }
}

bool task_push_audio_mixer_load_and_play(const char *fullpath,
      retro_task_callback_t cb, void *user_data, bool system,
      enum audio_mixer_slot_selection_type slot_selection_type,
      int slot_selection_idx)
{
   return task_audio_mixer_load_and_play(fullpath, cb, user_data, system,
         slot_selection_type, slot_selection_idx, NULL);
}

bool task_push_audio_mixer_viewer(const char *fullpath,
      const task_audio_mixer_viewer_t *viewer)
{
   return task_audio_mixer_load_and_play(fullpath, NULL, NULL, false,
         AUDIO_MIXER_SLOT_SELECTION_AUTOMATIC, 0, viewer);
}


bool task_push_audio_mixer_load(
      const char *fullpath, retro_task_callback_t cb, void *user_data,
      bool system,
      enum audio_mixer_slot_selection_type slot_selection_type,
      int slot_selection_idx)
{
#if defined(HAVE_AUDIOMIXER) && (defined(HAVE_RVORBIS) || defined(HAVE_RMP3) \
      || defined(HAVE_RFLAC) || defined(HAVE_RWAV) || defined(HAVE_RWMA))
   if (task_audio_mixer_try_windowed(fullpath, system, false,
         slot_selection_type, slot_selection_idx, NULL))
      return true;
#endif
   {
   nbio_handle_t             *nbio    = NULL;
   struct audio_mixer_handle   *mixer = NULL;
   retro_task_t                   *t  = task_init();
   struct audio_mixer_userdata *user  = (struct audio_mixer_userdata*)calloc(1, sizeof(*user));
   /* We are comparing against a fixed list of file
    * extensions, the longest (jpeg) being 4 characters
    * in length. We therefore only need to extract the first
    * 5 characters from the extension of the input path
    * to correctly validate a match */
   const char *ext                    = NULL;
   char ext_lower[6];

   if (!t || !user)
      goto error;

   if (!(nbio = (nbio_handle_t*)calloc(1, sizeof(*nbio))))
      goto error;

   nbio->path         = strdup(fullpath);
   /* NULL-check strdup: see the twin check in the sibling
    * task_push_audio_mixer_load for the reasoning.  strdup(NULL)
    * is UB and downstream code dereferences nbio->path. */
   if (!nbio->path)
      goto error;

   if (!(mixer = (struct audio_mixer_handle*)calloc(1, sizeof(*mixer))))
      goto error;

   mixer->is_finished = false;
   mixer->cb          = cb;

   strlcpy(mixer->path, fullpath, sizeof(mixer->path));

   nbio->type         = NBIO_TYPE_NONE;
   mixer->type        = AUDIO_MIXER_TYPE_NONE;

   /* Get file extension */
   ext                = strrchr(fullpath, '.');

   if (!ext || (*(++ext) == '\0'))
      goto error;

   /* Copy and convert to lower case */
   strlcpy(ext_lower, ext, sizeof(ext_lower));
   string_to_lower(ext_lower);

#ifdef HAVE_RWAV
   if (string_is_equal(ext_lower, "wav"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_WAV;
      nbio->type      = NBIO_TYPE_WAV;
      t->callback     = task_audio_mixer_handle_upload_wav;
   }
   else
#endif
      if (string_is_equal(ext_lower, "ogg")
         || string_is_equal(ext_lower, "oga"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_OGG;
      nbio->type      = NBIO_TYPE_OGG;
      t->callback     = task_audio_mixer_handle_upload_ogg;
   }
   else if (string_is_equal(ext_lower, "mp3"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_MP3;
      nbio->type      = NBIO_TYPE_MP3;
      t->callback     = task_audio_mixer_handle_upload_mp3;
   }
   else if (string_is_equal(ext_lower, "m4a")
         || string_is_equal(ext_lower, "aac")
         || string_is_equal(ext_lower, "loas")
         || string_is_equal(ext_lower, "latm"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_M4A;
      nbio->type      = NBIO_TYPE_M4A;
      t->callback     = task_audio_mixer_handle_upload_m4a;
   }
#ifdef HAVE_RDTS_DECODER
   else if (string_is_equal(ext_lower, "dts"))
   {
      mixer->type = AUDIO_MIXER_TYPE_DTS;
      nbio->type = NBIO_TYPE_DTS;
      t->callback = task_audio_mixer_handle_upload_framed;
   }
#endif
   else if (string_is_equal(ext_lower, "ac3")
         || string_is_equal(ext_lower, "eac3")
         || string_is_equal(ext_lower, "ec3"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_AC3;
      nbio->type      = NBIO_TYPE_AC3;
      t->callback     = task_audio_mixer_handle_upload_framed;
   }
   else if (string_is_equal(ext_lower, "lpcm")
         || string_is_equal(ext_lower, "pcm"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_LPCM;
      nbio->type      = NBIO_TYPE_LPCM;
      t->callback     = task_audio_mixer_handle_upload_lpcm;
   }
   else if (string_is_equal(ext_lower, "opus"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_OPUS;
      nbio->type      = NBIO_TYPE_OPUS;
      t->callback     = task_audio_mixer_handle_upload_opus;
   }
   else if (string_is_equal(ext_lower, "weba")
         || string_is_equal(ext_lower, "mka")
         || string_is_equal(ext_lower, "mkv"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_WEBA;
      nbio->type      = NBIO_TYPE_WEBM;
      t->callback     = task_audio_mixer_handle_upload_weba;
   }
   else if (string_is_equal(ext_lower, "flac"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_FLAC;
      nbio->type      = NBIO_TYPE_FLAC;
      t->callback     = task_audio_mixer_handle_upload_flac;
   }
   else if (
            string_is_equal(ext_lower, "mod")
         || string_is_equal(ext_lower, "s3m")
         || string_is_equal(ext_lower, "xm"))
   {
      mixer->type     = AUDIO_MIXER_TYPE_MOD;
      nbio->type      = NBIO_TYPE_MOD;
      t->callback     = task_audio_mixer_handle_upload_mod;
   }

   nbio->data         = (struct audio_mixer_handle*)mixer;
   nbio->is_finished  = false;
   nbio->cb           = &cb_nbio_audio_mixer_load;
   nbio->status       = NBIO_STATUS_INIT;

   if (system)
      user->stream_type      = AUDIO_STREAM_TYPE_SYSTEM;
   else
      user->stream_type      = AUDIO_STREAM_TYPE_USER;

   user->slot_selection_type = slot_selection_type;
   user->slot_selection_idx  = slot_selection_idx;

   t->state                  = nbio;
   t->handler                = task_file_load_handler;
   t->cleanup                = task_audio_mixer_load_free;
   t->user_data              = user;

   task_queue_push(t);

   return true;

error:
   if (nbio)
   {
      if (nbio->path && *nbio->path)
         free(nbio->path);
      if (nbio->data)
         free(nbio->data);
      nbio_xfer_close(nbio);
      free(nbio);
   }
   if (user)
      task_audio_mixer_user_free(t, user);
   if (t)
      free(t);

   RARCH_ERR("[Audio mixer] Failed to open \"%s\".\n",
         fullpath);

   return false;
   }
}
