/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------
 * The following license statement only applies to this file (task_subtitle.c).
 * ---------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#include <retro_dirent.h>
#include <string/stdstring.h>
#include <queues/task_queue.h>
#include <streams/file_stream.h>
#include <formats/rsubtitle_vtt.h>
#include "task_subtitle.h"
#include "tasks_internal.h"

#if defined(HAVE_RMP4) || defined(HAVE_RWEBM)
#include <formats/data_transfer.h>
#include <streams/data_transfer_file.h>
#include "subtitle_iso639.h"

/* Copy only a short language tag while the demuxer still owns the
 * metadata. Never pass arbitrary container text through to menu labels. */
static void subtitle_catalog_language(task_subtitle_entry_t *entry,
      const char *prefix, const char *tag, size_t size)
{
   size_t i, offset = prefix ? 2 : 0;
   if (size + offset >= sizeof(entry->language))
      return;
   for (i = 0; i < size; i++)
      if (!(tag[i] >= 'a' && tag[i] <= 'z') &&
          !(tag[i] >= 'A' && tag[i] <= 'Z') &&
          !(tag[i] >= '0' && tag[i] <= '9') && tag[i] != '-')
         return;
   if (prefix)
      memcpy(entry->language, prefix, offset);
   memcpy(entry->language + offset, tag, size);
   entry->language[offset + size] = 0;
}
#endif

#ifdef HAVE_RMP4
#include <formats/rmp4.h>
#include "subtitle_mac_language.h"

struct subtitle_mp4
{
   data_transfer_t *window;
   rmp4_t *demux;
   rsubtitle_srt_span_t *spans;
   char *text, *language;
   size_t language_size;
   size_t length, avail, need_lo, need_hi, admitted;
   size_t used, capacity, count, span_capacity;
   uint32_t sample, samples;
};
#endif

#ifdef HAVE_RWEBM
#include <formats/rwebm.h>

struct subtitle_webm
{
   data_transfer_t *window;
   rwebm_t *demux;
   rsubtitle_srt_span_t *spans;
   rsubtitle_vtt_span_t *metadata;
   char *text, *header, *language;
   size_t language_size;
   size_t length, avail, need_hi, feed_from;
   size_t used, capacity, count, span_capacity;
   size_t header_size, header_done;
   size_t attachment_cursor, font_offset, font_left;
   unsigned attachment_count;
   uint8_t *font_dst;
   bool vtt, ass;
};
#endif

struct task_subtitle_request
{
   char *path, *input;
   RFILE *file;
   rsubtitle_srt_t *track;
   size_t size, done;
   int embedded_track;
   enum task_subtitle_source source_kind;
#ifdef HAVE_RMP4
   struct subtitle_mp4 *mp4;
#endif
#ifdef HAVE_RWEBM
   struct subtitle_webm *webm;
#endif
   retro_atomic_int_t refs, cancelled, status;
};

#if defined(HAVE_RMP4) || defined(HAVE_RWEBM)
static const char *subtitle_iso639(const char *code)
{
   size_t low = 0;
   size_t high = sizeof(subtitle_iso639_pairs) / sizeof(subtitle_iso639_pairs[0]);
   while (low < high)
   {
      size_t mid = low + (high - low) / 2;
      int order = memcmp(code, subtitle_iso639_pairs[mid], 3);
      if (order < 0) high = mid;
      else if (order > 0) low = mid + 1;
      else return subtitle_iso639_pairs[mid] + 3;
   }
   return NULL;
}
#endif

static bool subtitle_ass_extension(const char *extension)
{
   return extension && (string_is_equal_noncase(extension, ".ass")
         || string_is_equal_noncase(extension, ".ssa"));
}

#ifdef HAVE_RWEBM
static void subtitle_webm_free(struct subtitle_webm *webm)
{
   if (!webm) return;
   rwebm_close(webm->demux);
   data_transfer_free(webm->window);
   free(webm->spans);
   free(webm->metadata);
   free(webm->header);
   free(webm->text);
   free(webm->language);
   free(webm);
}

static int subtitle_webm_open(struct subtitle_webm *webm, const char *path)
{
   const uint8_t *base;
   int more = 0;
   size_t end;
   if (!webm->window)
   {
      RFILE *file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      int64_t size = file ? filestream_get_size(file) : -1;
      if (file) filestream_close(file);
      if (size <= 0 || (uint64_t)size > (size_t)-1
            || (!data_transfer_reserve_supported()
               && (uint64_t)size > RSUBTITLE_SRT_MAX_INPUT))
         return -1;
      webm->window = data_transfer_open_window(path, 4096);
      if (!webm->window) return -1;
      base = data_transfer_window_base(webm->window, &webm->length);
      if (!base || !webm->length) return -1;
      webm->avail = webm->length < 4096 ? webm->length : 4096;
      return 0;
   }
   base = data_transfer_window_base(webm->window, NULL);
   webm->demux = rwebm_open_memory_avail(base, webm->length, webm->avail, &more);
   if (webm->demux)
      return data_transfer_window_grow_keep(webm->window,
            rwebm_media_floor(webm->demux)) ? 1 : -1;
   if (!more || webm->avail == webm->length
         || webm->avail >= RSUBTITLE_SRT_MAX_INPUT)
      return -1;
   end = webm->avail + 65536;
   if (end > RSUBTITLE_SRT_MAX_INPUT) end = RSUBTITLE_SRT_MAX_INPUT;
   if (end > webm->length) end = webm->length;
   if (!data_transfer_window_extend(webm->window, end)) return -1;
   webm->avail = end;
   return 0;
}

static bool subtitle_webm_ass(const char *id)
{
   return !strcmp(id, "S_TEXT/ASS") || !strcmp(id, "S_TEXT/SSA")
      || !strcmp(id, "S_ASS") || !strcmp(id, "S_SSA");
}

static int subtitle_webm_vtt_metadata(const rwebm_packet *packet,
      const uint8_t **identifier, size_t *identifier_size,
      const uint8_t **settings, size_t *settings_size)
{
   const uint8_t *data, *line;
   size_t size;
   int status = rwebm_packet_addition(packet, 1, &data, &size);
   *identifier = *settings = (const uint8_t*)"";
   *identifier_size = *settings_size = 0;
   if (status <= 0) return status >= 0;
   if (size > 65536 || !(line = (const uint8_t*)memchr(data, '\n', size)))
      return 0;
   *settings = data;
   *settings_size = (size_t)(line - data);
   *identifier = line + 1;
   size -= *settings_size + 1;
   line = (const uint8_t*)memchr(*identifier, '\n', size);
   *identifier_size = line ? (size_t)(line - *identifier) : size;
   return *identifier_size <= 128 && *settings_size <= 128;
}

static int subtitle_webm_language(struct subtitle_webm *webm, int index,
      task_subtitle_entry_t *entry)
{
   size_t size, output;
   enum rwebm_language_kind kind;
   const char *raw = rwebm_get_track_language(webm->demux, index, &size, &kind);
   const char *end, *mapped = NULL;
   char code[3];
   unsigned i;
   if (!raw) return 0;
   if (!size && kind == RWEBM_LANGUAGE_LEGACY)
   {
      raw = "eng";
      size = 3;
   }
   end = (const char*)memchr(raw, 0, size > 65536 ? 65537 : size);
   if (end) size = (size_t)(end - raw);
   if (size > 65536) return 0;
   if (kind == RWEBM_LANGUAGE_LEGACY && size >= 3 && (size == 3 || raw[3] == '-'))
   {
      for (i = 0; i < 3; i++)
         code[i] = raw[i] >= 'A' && raw[i] <= 'Z' ? raw[i] + ('a' - 'A') : raw[i];
      mapped = subtitle_iso639(code);
   }
   if (entry)
   {
      subtitle_catalog_language(entry, mapped, mapped ? raw + 3 : raw, mapped ? size - 3 : size);
      return 1;
   }
   output = size - (mapped ? 1 : 0);
   webm->language = (char*)malloc(output ? output : 1);
   if (!webm->language) return 0;
   if (mapped)
   {
      memcpy(webm->language, mapped, 2);
      memcpy(webm->language + 2, raw + 3, size - 3);
   }
   else
      memcpy(webm->language, raw, size);
   webm->language_size = output;
   return 1;
}

static bool subtitle_webm_peek(void *user, size_t offset, void *dst, size_t size)
{
   return data_transfer_window_peek((data_transfer_t*)user, offset, dst, size);
}

/* Read directly into the track's final font storage. Each worker step
 * walks one attachment or transfers at most 64 KiB. */
static int subtitle_webm_fonts(task_subtitle_request_t *request)
{
   struct subtitle_webm *webm = request->webm;
   rwebm_attachment_t file;
   const char *name, *ext;
   int result;
   if (webm->font_left)
   {
      size_t n = webm->font_left > 65536 ? 65536 : webm->font_left;
      if (!data_transfer_window_peek(webm->window, webm->font_offset,
               webm->font_dst, n)) return -1;
      webm->font_offset += n;
      webm->font_dst += n;
      webm->font_left -= n;
      return 0;
   }
   if (webm->attachment_count++ >= 256) return 1;
   result = rwebm_next_attachment(webm->demux, &webm->attachment_cursor,
         subtitle_webm_peek, webm->window, &file);
   /* Missing or malformed optional metadata leaves fallback fonts usable. */
   if (result <= 0) return 1;
   if (result == RWEBM_READ_YIELD) return 0;
   name = strrchr(file.name, '/');
   name = name ? name + 1 : file.name;
   ext = strrchr(name, '\\');
   if (ext) name = ext + 1;
   ext = strrchr(name, '.');
   if (!ext || (!string_is_equal_noncase(ext, ".ttf")
            && !string_is_equal_noncase(ext, ".otf"))) return 0;
   webm->font_dst = rsubtitle_ass_reserve_font(request->track, name, file.size);
   if (webm->font_dst)
   {
      webm->font_left = file.size;
      webm->font_offset = file.offset;
   }
   return 0;
}

static int subtitle_webm_step(task_subtitle_request_t *request)
{
   struct subtitle_webm *webm = request->webm;
   const rwebm_track *track;
   rwebm_packet packet;
   int result;
   int64_t first, last, duration, origin_ns;
   uint64_t limit = (~(uint64_t)0) >> 1;
   size_t lo, hi, end, i, written, extra = 0;
   size_t identifier_size = 0, settings_size = 0;
   const uint8_t *identifier = NULL, *settings = NULL;
   if (!webm)
   {
      request->webm = (struct subtitle_webm*)calloc(1, sizeof(*webm));
      return request->webm ? 0 : -1;
   }
   if (!webm->demux)
   {
      result = subtitle_webm_open(webm, request->path);
      if (result != 1) return result;
      track = rwebm_get_track(webm->demux, request->embedded_track);
      if (!track || track->type != RWEBM_TRACK_OTHER
            || (strcmp(track->codec_id, "S_TEXT/UTF8")
               && !subtitle_webm_ass(track->codec_id)
               && strcmp(track->codec_id, "S_TEXT/WEBVTT")))
         return -1;
      if (!subtitle_webm_language(webm, request->embedded_track, NULL)) return -1;
      webm->ass = subtitle_webm_ass(track->codec_id);
      webm->vtt = !strcmp(track->codec_id, "S_TEXT/WEBVTT");
      if (webm->vtt || (webm->ass && track->codec_private_size))
      {
         webm->header_size = track->codec_private_size;
         if (!webm->header_size || webm->header_size >= RSUBTITLE_SRT_MAX_INPUT)
            return -1;
         webm->header = (char*)malloc(webm->header_size + (webm->ass ? 1 : 0));
         if (!webm->header) return -1;
      }
      return 0;
   }
   if (webm->header_done < webm->header_size)
   {
      size_t bytes = webm->header_size - webm->header_done;
      if (bytes > 65536) bytes = 65536;
      track = rwebm_get_track(webm->demux, request->embedded_track);
      memcpy(webm->header + webm->header_done,
            track->codec_private + webm->header_done, bytes);
      webm->header_done += bytes;
      return 0;
   }
   if (webm->need_hi)
   {
      data_transfer_window_skip(webm->window, webm->feed_from);
      data_transfer_window_advance(webm->window, webm->feed_from);
      if (webm->avail < webm->feed_from) webm->avail = webm->feed_from;
      end = webm->need_hi - webm->avail > 65536
         ? webm->avail + 65536 : webm->need_hi;
      if (!data_transfer_window_extend(webm->window, end)) return -1;
      webm->avail = end;
      rwebm_set_avail(webm->demux, end);
      if (end == webm->need_hi) webm->need_hi = 0;
      return 0;
   }
   result = rwebm_read_packet_track(webm->demux, request->embedded_track, &packet);
   if (result == RWEBM_READ_YIELD) return 0;
   if (result == RWEBM_READ_AGAIN)
   {
      webm->feed_from = rwebm_consumed(webm->demux);
      rwebm_read_span(webm->demux, &lo, &hi);
      if (!hi)
      {
         hi = webm->avail > webm->feed_from ? webm->avail : webm->feed_from;
         hi = webm->length - hi < 64 ? webm->length : hi + 64;
      }
      if (hi <= webm->avail || hi > webm->length
            || hi < webm->feed_from
            || hi - webm->feed_from > RSUBTITLE_SRT_MAX_INPUT)
         return -1;
      webm->need_hi = hi;
      return 0;
   }
   if (result < 0) return -1;
   if (!result)
   {
      char *text = webm->text;
      rsubtitle_srt_span_t *spans = webm->spans;
      webm->text = NULL; webm->spans = NULL;
      if (webm->vtt)
      {
         char *header = webm->header;
         rsubtitle_vtt_span_t *metadata = webm->metadata;
         webm->header = NULL; webm->metadata = NULL;
         request->track = rsubtitle_vtt_begin_cues(text, webm->used, spans,
               webm->count, metadata, header, webm->header_size);
      }
      else if (webm->ass)
      {
         request->track = rsubtitle_ass_begin_cues(text, webm->used, spans, webm->count);
         if (request->track && webm->header)
         {
            char *header = webm->header;
            webm->header = NULL;
            header[webm->header_size] = 0;
            if (!rsubtitle_ass_take_header(request->track, header, webm->header_size + 1))
               return -1;
         }
      }
      else
         request->track = rsubtitle_srt_begin_cues(text, webm->used, spans, webm->count);
      if (request->track)
      {
         char *language = webm->language;
         webm->language = NULL;
         if (!rsubtitle_vtt_take_language(request->track, language,
                  webm->language_size)) return -1;
         return webm->ass ? 0 : 1;
      }
      return -1;
   }
   if (packet.track != request->embedded_track || !packet.size) return 0;
   track = rwebm_get_track(webm->demux, request->embedded_track);
   duration = packet.duration_ns;
   if (duration == -1 && track->default_duration_ns <= limit)
      duration = (int64_t)track->default_duration_ns;
   if (duration < 0 || (!duration && packet.duration_ns == -1)
         || packet.timestamp_continuation || packet.size > 65536
         || track->codec_delay_ns > limit
         || packet.timestamp < -(int64_t)limit + (int64_t)track->codec_delay_ns)
      return -1;
   first = packet.timestamp - (int64_t)track->codec_delay_ns;
   origin_ns = first;
   if (first > (int64_t)limit - duration) return -1;
   last = first + duration;
   if (first < 0) first = 0;
   if (last / 1000 <= first / 1000) return 0;
   if (webm->vtt)
   {
      if (!subtitle_webm_vtt_metadata(&packet, &identifier, &identifier_size,
               &settings, &settings_size))
         return -1;
      extra = identifier_size + settings_size + 2;
   }
   end = packet.size + 1 + extra;
   if (webm->count == 65536 || end > RSUBTITLE_SRT_MAX_INPUT - webm->header_size
         || webm->used > RSUBTITLE_SRT_MAX_INPUT - webm->header_size - end)
      return -1;
   end += webm->used;
   if (end > webm->capacity)
   {
      size_t capacity = webm->capacity ? webm->capacity * 2 : 65536;
      char *text;
      if (capacity < end) capacity = end;
      if (capacity > RSUBTITLE_SRT_MAX_INPUT - webm->header_size)
         capacity = RSUBTITLE_SRT_MAX_INPUT - webm->header_size;
      text = (char*)realloc(webm->text, capacity);
      if (!text) return -1;
      webm->text = text; webm->capacity = capacity;
   }
   if (webm->count == webm->span_capacity)
   {
      size_t capacity = webm->span_capacity ? webm->span_capacity * 2 : 64;
      rsubtitle_srt_span_t *spans = (rsubtitle_srt_span_t*)realloc(webm->spans,
            capacity * sizeof(*spans));
      if (!spans) return -1;
      webm->spans = spans;
      if (webm->vtt)
      {
         rsubtitle_vtt_span_t *metadata = (rsubtitle_vtt_span_t*)realloc(
               webm->metadata, capacity * sizeof(*metadata));
         if (!metadata) return -1;
         webm->metadata = metadata;
      }
      webm->span_capacity = capacity;
   }
   for (i = 0, written = 0; i < packet.size; i++)
   {
      char c = (char)packet.data[i];
      if (c == '\r')
      {
         c = '\n';
         if (i + 1 < packet.size && packet.data[i + 1] == '\n') i++;
      }
      webm->text[webm->used + written++] = c;
   }
   webm->text[webm->used + written] = 0;
   webm->spans[webm->count].start_us = first / 1000;
   webm->spans[webm->count].end_us = last / 1000;
   webm->spans[webm->count].offset = webm->used;
   webm->spans[webm->count].length = written;
   webm->used += written + 1;
   if (webm->vtt)
   {
      rsubtitle_vtt_span_t *metadata = &webm->metadata[webm->count];
      metadata->timestamp_origin_ns = origin_ns;
      metadata->flags = RSUBTITLE_VTT_CUE_RELATIVE_TIMESTAMPS;
      metadata->identifier_offset = webm->used;
      metadata->identifier_length = identifier_size;
      memcpy(webm->text + webm->used, identifier, identifier_size);
      webm->used += identifier_size;
      webm->text[webm->used++] = 0;
      metadata->settings_offset = webm->used;
      metadata->settings_length = settings_size;
      memcpy(webm->text + webm->used, settings, settings_size);
      webm->used += settings_size;
      webm->text[webm->used++] = 0;
   }
   webm->count++;
   return 0;
}
#endif

#ifdef HAVE_RMP4
static void subtitle_mp4_free(struct subtitle_mp4 *mp4)
{
   if (!mp4) return;
   rmp4_close(mp4->demux);
   data_transfer_free(mp4->window);
   free(mp4->spans);
   free(mp4->text);
   free(mp4->language);
   free(mp4);
}

static int subtitle_mp4_language(struct subtitle_mp4 *mp4, int index,
      task_subtitle_entry_t *entry)
{
   const uint8_t *raw;
   const char *value = "", *mapped;
   enum rmp4_language_kind kind;
   size_t size, length = 0;
   char code[3];
   unsigned packed, i;
   raw = rmp4_get_track_language(mp4->demux, index, &size, &kind);
   if (raw && kind == RMP4_LANGUAGE_BCP47)
   {
      const uint8_t *end = (const uint8_t*)memchr(raw, 0,
            size > 65536 ? 65537 : size);
      length = end ? (size_t)(end - raw) : size;
      if (length > 65536) return 0;
      value = (const char*)raw;
   }
   else if (raw && kind == RMP4_LANGUAGE_MDHD && size == 2)
   {
      packed = ((unsigned)raw[0] << 8) | raw[1];
      if (packed < sizeof(subtitle_mac_language) / sizeof(subtitle_mac_language[0]))
      {
         value = subtitle_mac_language[packed];
         length = strlen(value);
      }
      else if (packed >= 0x400 && packed < 0x7fff)
      {
         for (i = 0; i < 3; i++)
         {
            unsigned c = (packed >> (10 - i * 5)) & 31;
            if (!c || c > 26) break;
            code[i] = (char)(c + 'a' - 1);
         }
         if (i == 3)
         {
            mapped = subtitle_iso639(code);
            value = mapped ? mapped : code;
            length = mapped ? 2 : 3;
         }
      }
   }
   if (entry)
   {
      subtitle_catalog_language(entry, NULL, value, length);
      return 1;
   }
   mp4->language = (char*)malloc(length ? length : 1);
   if (!mp4->language) return 0;
   memcpy(mp4->language, value, length);
   mp4->language_size = length;
   return 1;
}

static int subtitle_mp4_open(struct subtitle_mp4 *mp4, const char *path)
{
   const uint8_t *base;
   if (!mp4->window)
   {
      RFILE *file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      int64_t size = file ? filestream_get_size(file) : -1;
      if (file) filestream_close(file);
      if (size <= 0 || (uint64_t)size > (size_t)-1
            || (!data_transfer_reserve_supported()
               && (uint64_t)size > RSUBTITLE_SRT_MAX_INPUT))
         return -1;
      mp4->window = data_transfer_open_window(path, 4096);
      if (!mp4->window) return -1;
      base = data_transfer_window_base(mp4->window, &mp4->length);
      if (!base || !mp4->length) return -1;
      mp4->avail = mp4->length < 4096 ? mp4->length : 4096;
      mp4->admitted = mp4->avail;
      return 0;
   }
   if (mp4->need_hi > mp4->need_lo)
   {
      size_t end = mp4->need_hi;
      if (end - mp4->need_lo > 65536) end = mp4->need_lo + 65536;
      if (mp4->admitted > RSUBTITLE_SRT_MAX_INPUT - (end - mp4->need_lo)
            || !data_transfer_window_ensure(mp4->window, mp4->need_lo, end))
         return -1;
      mp4->admitted += end - mp4->need_lo;
      mp4->need_lo = end;
      if (end < mp4->need_hi) return 0;
      mp4->avail = end;
   }
   {
      int more = 0;
      base = data_transfer_window_base(mp4->window, NULL);
      mp4->demux = rmp4_open_memory_avail(base, mp4->length, mp4->avail,
            &more, &mp4->need_lo, &mp4->need_hi);
      if (mp4->demux) return 1;
      if (!more || mp4->need_hi <= mp4->need_lo
            || mp4->need_hi > mp4->length
            || mp4->need_hi - mp4->need_lo > RSUBTITLE_SRT_MAX_INPUT)
         return -1;
   }
   return 0;
}

static int subtitle_tx3g_text(struct subtitle_mp4 *mp4, size_t offset,
      size_t length, size_t *written)
{
   unsigned char prefix[2];
   char *out;
   size_t i, n, used = 0, room;
   bool little;
   if (length < 2 || !data_transfer_window_peek(mp4->window, offset, prefix, 2))
      return -1;
   n = ((size_t)prefix[0] << 8) | prefix[1];
   if (n > length - 2) return -1;
   if (!n) { *written = 0; return 1; }
   room = n * 2 + 1;
   if (mp4->used > RSUBTITLE_SRT_MAX_INPUT - room) return -1;
   if (mp4->used + room > mp4->capacity)
   {
      size_t capacity = mp4->capacity ? mp4->capacity * 2 : 65536;
      if (capacity < mp4->used + room) capacity = mp4->used + room;
      if (capacity > RSUBTITLE_SRT_MAX_INPUT) capacity = RSUBTITLE_SRT_MAX_INPUT;
      out = (char*)realloc(mp4->text, capacity);
      if (!out) return -1;
      mp4->text = out; mp4->capacity = capacity;
   }
   out = mp4->text + mp4->used;
   if (!data_transfer_window_peek(mp4->window, offset + 2, out, n)) return -1;
   little = n >= 2 && (unsigned char)out[0] == 0xff && (unsigned char)out[1] == 0xfe;
   if (little || (n >= 2 && (unsigned char)out[0] == 0xfe && (unsigned char)out[1] == 0xff))
   {
      /* Each input pair emits at most three bytes. Starting the source
       * n bytes ahead keeps unread pairs beyond the growing output. */
      unsigned char *encoded = (unsigned char*)out + n;
      if (n & 1) return -1;
      memcpy(encoded, out, n);
      for (i = 2; i < n; i += 2)
      {
         unsigned scalar = little ? encoded[i] | (encoded[i + 1] << 8)
            : (encoded[i] << 8) | encoded[i + 1];
         if (scalar >= 0xd800 && scalar <= 0xdbff)
         {
            unsigned low;
            if (n - i < 4) return -1;
            i += 2;
            low = little ? encoded[i] | (encoded[i + 1] << 8)
               : (encoded[i] << 8) | encoded[i + 1];
            if (low < 0xdc00 || low > 0xdfff) return -1;
            scalar = 0x10000 + ((scalar - 0xd800) << 10) + low - 0xdc00;
         }
         else if (scalar >= 0xdc00 && scalar <= 0xdfff)
            return -1;
         if (scalar < 0x80) out[used++] = (char)scalar;
         else if (scalar < 0x800)
         {
            out[used++] = (char)(0xc0 | (scalar >> 6));
            out[used++] = (char)(0x80 | (scalar & 63));
         }
         else if (scalar < 0x10000)
         {
            out[used++] = (char)(0xe0 | (scalar >> 12));
            out[used++] = (char)(0x80 | ((scalar >> 6) & 63));
            out[used++] = (char)(0x80 | (scalar & 63));
         }
         else
         {
            out[used++] = (char)(0xf0 | (scalar >> 18));
            out[used++] = (char)(0x80 | ((scalar >> 12) & 63));
            out[used++] = (char)(0x80 | ((scalar >> 6) & 63));
            out[used++] = (char)(0x80 | (scalar & 63));
         }
      }
   }
   else used = n;
   if (used > 65536) return -1;
   n = used;
   used = 0;
   if (n > 16)
   {
      const char *cr = (const char*)memchr(out, '\r', n);
      used = cr ? (size_t)(cr - out) : n;
   }
   for (i = used; i < n; i++)
   {
      if (out[i] == '\r')
      {
         out[used++] = '\n';
         if (i + 1 < n && out[i + 1] == '\n') i++;
      }
      else out[used++] = out[i];
   }
   out[used] = 0;
   *written = used;
   return 1;
}

static int subtitle_mp4_step(task_subtitle_request_t *request)
{
   struct subtitle_mp4 *mp4 = request->mp4;
   size_t lo, hi, written;
   int64_t first, last;
   if (!mp4)
   {
      request->mp4 = (struct subtitle_mp4*)calloc(1, sizeof(*mp4));
      return request->mp4 ? 0 : -1;
   }
   if (!mp4->demux)
   {
      const rmp4_track *track;
      int result = subtitle_mp4_open(mp4, request->path);
      if (result != 1) return result;
      track = rmp4_get_track(mp4->demux, request->embedded_track);
      if (!track || track->type != RMP4_TRACK_OTHER || strcmp(track->codec_id, "tx3g")
            || !rmp4_track_pts(mp4->demux, request->embedded_track, &mp4->samples)
            || mp4->samples > 65536
            || !subtitle_mp4_language(mp4, request->embedded_track, NULL))
         return -1;
      return 0;
   }
   if (mp4->sample == mp4->samples)
   {
      char *text = mp4->text;
      rsubtitle_srt_span_t *spans = mp4->spans;
      mp4->text = NULL; mp4->spans = NULL;
      request->track = rsubtitle_srt_begin_cues(text, mp4->used, spans, mp4->count);
      if (request->track)
      {
         char *language = mp4->language;
         mp4->language = NULL;
         return rsubtitle_vtt_take_language(request->track, language,
               mp4->language_size) ? 1 : -1;
      }
      return -1;
   }
   if (!rmp4_track_sample_span(mp4->demux, request->embedded_track,
            mp4->sample, &lo, &hi)
         || !rmp4_track_text_time(mp4->demux, request->embedded_track,
            mp4->sample, &first, &last))
      return -1;
   mp4->sample++;
   if (last / 1000 <= first / 1000) return 0;
   if (subtitle_tx3g_text(mp4, lo, hi - lo, &written) < 0) return -1;
   if (!written) return 0;
   if (mp4->count == mp4->span_capacity)
   {
      size_t capacity = mp4->span_capacity ? mp4->span_capacity * 2 : 64;
      rsubtitle_srt_span_t *spans = (rsubtitle_srt_span_t*)realloc(mp4->spans,
            capacity * sizeof(*spans));
      if (!spans) return -1;
      mp4->spans = spans; mp4->span_capacity = capacity;
   }
   mp4->spans[mp4->count].start_us = first / 1000;
   mp4->spans[mp4->count].end_us = last / 1000;
   mp4->spans[mp4->count].offset = mp4->used;
   mp4->spans[mp4->count++].length = written;
   mp4->used += written + 1;
   return 0;
}
#endif

static void subtitle_task_close(task_subtitle_request_t *request)
{
   if (request->file)
      filestream_close(request->file);
   request->file = NULL;
#ifdef HAVE_RMP4
   subtitle_mp4_free(request->mp4);
   request->mp4 = NULL;
#endif
#ifdef HAVE_RWEBM
   subtitle_webm_free(request->webm);
   request->webm = NULL;
#endif
   free(request->input);
   request->input = NULL;
}

static void subtitle_task_unref(task_subtitle_request_t *request)
{
   if (retro_atomic_fetch_sub_int(&request->refs, 1) != 1)
      return;
   rsubtitle_srt_free(request->track);
   free(request);
}

static void subtitle_task_finish(retro_task_t *task, int status)
{
   task_subtitle_request_t *request = (task_subtitle_request_t*)task->state;
   subtitle_task_close(request);
   if (status < 0)
   {
      rsubtitle_srt_free(request->track);
      request->track = NULL;
   }
   retro_atomic_store_release_int(&request->status, status);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void subtitle_task_handler(retro_task_t *task)
{
   task_subtitle_request_t *request = (task_subtitle_request_t*)task->state;
   if (retro_atomic_load_acquire_int(&request->cancelled)
         || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      subtitle_task_finish(task, -1);
      return;
   }
#ifdef HAVE_RWEBM
   if (request->track && request->webm)
   {
      int status = subtitle_webm_fonts(request);
      if (status < 0) subtitle_task_finish(task, -1);
      else if (status > 0) subtitle_task_close(request);
      return;
   }
#endif
   if (request->track)
   {
      nbio_budget_t budget;
      int status = 0;
      task_nbio_slice_open(&budget);
      while (!status && task_nbio_slice_within_budget(&budget, 0, 0))
      {
         if (retro_atomic_load_acquire_int(&request->cancelled))
            status = -1;
         else
            status = rsubtitle_srt_iterate(request->track, 4096);
      }
      task_nbio_slice_close(&budget);
      if (status)
         subtitle_task_finish(task, status);
      return;
   }
   if (request->source_kind == TASK_SUBTITLE_WEBM)
   {
#ifdef HAVE_RWEBM
      int status = subtitle_webm_step(request);
      if (status < 0) subtitle_task_finish(task, -1);
      else if (status > 0) subtitle_task_close(request);
#else
      subtitle_task_finish(task, -1);
#endif
      return;
   }
   if (request->embedded_track >= 0)
   {
#ifdef HAVE_RMP4
      int status = subtitle_mp4_step(request);
      if (status < 0) subtitle_task_finish(task, -1);
      else if (status > 0) subtitle_task_close(request);
#else
      subtitle_task_finish(task, -1);
#endif
      return;
   }
   if (!request->file)
   {
      int64_t size;
      request->file = filestream_open(request->path,
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      size = request->file ? filestream_get_size(request->file) : -1;
      if (size <= 0 || (uint64_t)size > RSUBTITLE_SRT_MAX_INPUT)
      {
         subtitle_task_finish(task, -1);
         return;
      }
      request->size = (size_t)size;
      request->input = (char*)malloc(request->size + 1);
      if (!request->input)
         subtitle_task_finish(task, -1);
      return;
   }
   {
      size_t bytes = request->size - request->done;
      int64_t got;
      if (bytes > 65536)
         bytes = 65536;
      got = filestream_read(request->file, request->input + request->done, bytes);
      if (got <= 0 || (uint64_t)got > bytes)
      {
         subtitle_task_finish(task, -1);
         return;
      }
      request->done += (size_t)got;
      if (request->done == request->size)
      {
         char *input = request->input;
         const char *extension = strrchr(request->path, '.');
         request->input = NULL;
         subtitle_task_close(request);
         request->track = subtitle_ass_extension(extension)
            ? rsubtitle_ass_begin(input, request->size)
            : extension && string_is_equal_noncase(extension, ".vtt")
            ? rsubtitle_vtt_begin(input, request->size)
            : rsubtitle_srt_begin(input, request->size);
         if (!request->track)
            subtitle_task_finish(task, -1);
      }
   }
}

static void subtitle_task_cleanup(retro_task_t *task)
{
   task_subtitle_request_t *request = (task_subtitle_request_t*)task->state;
   if (!retro_atomic_load_acquire_int(&request->status))
   {
      subtitle_task_close(request);
      rsubtitle_srt_free(request->track);
      request->track = NULL;
      retro_atomic_store_release_int(&request->status, -1);
   }
   subtitle_task_unref(request);
}

static task_subtitle_request_t *subtitle_task_create(const char *path, int embedded_track,
      enum task_subtitle_source source_kind)
{
   task_subtitle_request_t *request;
   retro_task_t *task;
   size_t length;
   if (!path || !*path)
      return NULL;
   length = strlen(path);
   if (length >= (size_t)-1 - sizeof(*request))
      return NULL;
   request = (task_subtitle_request_t*)calloc(1, sizeof(*request) + length + 1);
   if (!request)
      return NULL;
   request->path = (char*)(request + 1);
   memcpy(request->path, path, length + 1);
   request->embedded_track = embedded_track;
   request->source_kind = source_kind;
   task = task_init();
   if (!task)
   {
      free(request);
      return NULL;
   }
   retro_atomic_int_init(&request->refs, 2);
   retro_atomic_int_init(&request->cancelled, 0);
   retro_atomic_int_init(&request->status, 0);
   task->state = request;
   task->handler = subtitle_task_handler;
   task->cleanup = subtitle_task_cleanup;
   task_set_flags(task, RETRO_TASK_FLG_MUTE, true);
   if (!task_queue_push(task))
   {
      free(request);
      free(task);
      return NULL;
   }
   return request;
}

task_subtitle_request_t *task_subtitle_load(const char *path)
{
   return subtitle_task_create(path, -1, TASK_SUBTITLE_SIDECAR);
}

task_subtitle_request_t *task_subtitle_load_embedded(const char *path, int track)
{
   return track >= 0 ? subtitle_task_create(path, track, TASK_SUBTITLE_MP4) : NULL;
}

task_subtitle_request_t *task_subtitle_load_entry(const task_subtitle_entry_t *entry)
{
   if (!entry) return NULL;
   if (entry->source == TASK_SUBTITLE_SIDECAR)
      return task_subtitle_load(entry->path);
   if (entry->source == TASK_SUBTITLE_WEBM && entry->track >= 0)
      return subtitle_task_create(entry->path, entry->track, TASK_SUBTITLE_WEBM);
   if (entry->source == TASK_SUBTITLE_MP4)
      return task_subtitle_load_embedded(entry->path, entry->track);
   return NULL;
}

int task_subtitle_status(const task_subtitle_request_t *request)
{
   return request ? retro_atomic_load_acquire_int(&request->status) : -1;
}

rsubtitle_srt_t *task_subtitle_take(task_subtitle_request_t *request)
{
   rsubtitle_srt_t *track;
   if (task_subtitle_status(request) != 1)
      return NULL;
   track = request->track;
   request->track = NULL;
   retro_atomic_store_release_int(&request->status, 2);
   return track;
}

void task_subtitle_release(task_subtitle_request_t *request)
{
   if (!request)
      return;
   retro_atomic_store_release_int(&request->cancelled, 1);
   subtitle_task_unref(request);
}

#define SUBTITLE_CATALOG_LIMIT 64
#define SUBTITLE_CATALOG_INLINE 8

struct task_subtitle_catalog
{
   struct RDIR *directory;
   char *movie;
   task_subtitle_entry_t *entries;
   task_subtitle_entry_t local[SUBTITLE_CATALOG_INLINE];
   char paths[256];
   size_t used;
   unsigned embedded_cursor;
   bool directory_done;
#ifdef HAVE_RMP4
   struct subtitle_mp4 *mp4;
#endif
#ifdef HAVE_RWEBM
   struct subtitle_webm *webm;
#endif
   size_t count, folder_length, stem_length;
   retro_atomic_int_t refs, cancelled, status;
};

/* Entries are private to the worker until status publishes the catalog.
 * Paths stay in place when the table grows. */
static bool subtitle_catalog_reserve(task_subtitle_catalog_t *catalog)
{
   if (catalog->count == SUBTITLE_CATALOG_INLINE)
   {
      task_subtitle_entry_t *entries = (task_subtitle_entry_t*)malloc(
            SUBTITLE_CATALOG_LIMIT * sizeof(*entries));
      if (!entries)
         return false;
      memcpy(entries, catalog->local, sizeof(catalog->local));
      catalog->entries = entries;
   }
   return true;
}

static void subtitle_catalog_free_path(task_subtitle_catalog_t *catalog,
      const char *path)
{
   if ((uintptr_t)path - (uintptr_t)catalog->paths >= sizeof(catalog->paths))
      free((void*)path);
}

static void subtitle_catalog_unref(task_subtitle_catalog_t *catalog)
{
   size_t i;
   if (retro_atomic_fetch_sub_int(&catalog->refs, 1) != 1)
      return;
   for (i = 0; i < catalog->count; i++)
      if (catalog->entries[i].source == TASK_SUBTITLE_SIDECAR)
         subtitle_catalog_free_path(catalog, catalog->entries[i].path);
   if (catalog->entries != catalog->local)
      free(catalog->entries);
   free(catalog);
}

static void subtitle_catalog_finish(retro_task_t *task, int status)
{
   task_subtitle_catalog_t *catalog = (task_subtitle_catalog_t*)task->state;
   retro_closedir(catalog->directory);
   catalog->directory = NULL;
#ifdef HAVE_RMP4
   subtitle_mp4_free(catalog->mp4);
   catalog->mp4 = NULL;
#endif
#ifdef HAVE_RWEBM
   subtitle_webm_free(catalog->webm);
   catalog->webm = NULL;
#endif
   retro_atomic_store_release_int(&catalog->status, status);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static bool subtitle_catalog_add(task_subtitle_catalog_t *catalog,
      const char *name)
{
   size_t length = strlen(name), folder_length = catalog->folder_length, index;
   size_t bytes;
   const char *stem = catalog->movie + folder_length;
   char *path;
   if (length < catalog->stem_length + 4
#if defined(_WIN32)
         || _strnicmp(name, stem, catalog->stem_length)
#else
         || memcmp(name, stem, catalog->stem_length)
#endif
         || name[catalog->stem_length] != '.'
         || (!string_is_equal_noncase(name + length - 4, ".srt")
            && !subtitle_ass_extension(name + length - 4)
            && !string_is_equal_noncase(name + length - 4, ".vtt")))
      return true;
   if (retro_dirent_is_dir(catalog->directory, NULL))
      return true;
   if (length > 32768 - folder_length)
      return true;
   /* Sidecars are collected before embedded tracks and share this folder. */
   index = catalog->count;
   if (index && strcmp(name, catalog->entries[index - 1].path + folder_length) < 0)
   {
      size_t hi = index - 1;
      if (hi && strcmp(name, catalog->entries[0].path + folder_length) < 0)
         hi = 0;
      index = 0;
      while (index < hi)
      {
         size_t mid = index + (hi - index) / 2;
         if (strcmp(name, catalog->entries[mid].path + folder_length) < 0)
            hi = mid;
         else
            index = mid + 1;
      }
   }
   if (index == SUBTITLE_CATALOG_LIMIT)
      return true;
   if (!subtitle_catalog_reserve(catalog))
      return false;
   bytes = folder_length + length + 1;
   if (bytes <= sizeof(catalog->paths) - catalog->used)
   {
      path = catalog->paths + catalog->used;
      catalog->used += bytes;
   }
   else if (!(path = (char*)malloc(bytes)))
      return false;
   memcpy(path, catalog->movie, folder_length);
   memcpy(path + folder_length, name, length + 1);
   if (catalog->count == SUBTITLE_CATALOG_LIMIT)
      subtitle_catalog_free_path(catalog, catalog->entries[catalog->count - 1].path);
   else
      catalog->count++;
   if (index + 1 < catalog->count)
      memmove(catalog->entries + index + 1, catalog->entries + index,
            (catalog->count - index - 1) * sizeof(*catalog->entries));
   catalog->entries[index].path = path;
   catalog->entries[index].source = TASK_SUBTITLE_SIDECAR;
   catalog->entries[index].language[0] = 0;
   catalog->entries[index].track = -1;
   return true;
}

#ifdef HAVE_RWEBM
static int subtitle_catalog_webm(task_subtitle_catalog_t *catalog)
{
   const rwebm_track *track;
   if (!catalog->webm)
   {
      catalog->webm = (struct subtitle_webm*)calloc(1, sizeof(*catalog->webm));
      return catalog->webm ? 0 : -1;
   }
   if (!catalog->webm->demux)
      return subtitle_webm_open(catalog->webm, catalog->movie) < 0 ? 1 : 0;
   if (catalog->embedded_cursor >= (unsigned)rwebm_num_tracks(catalog->webm->demux)
         || catalog->count == SUBTITLE_CATALOG_LIMIT)
      return 1;
   track = rwebm_get_track(catalog->webm->demux, catalog->embedded_cursor);
   if (track && track->type == RWEBM_TRACK_OTHER
         && (!strcmp(track->codec_id, "S_TEXT/UTF8")
            || subtitle_webm_ass(track->codec_id)
            || !strcmp(track->codec_id, "S_TEXT/WEBVTT")))
   {
      if (!subtitle_catalog_reserve(catalog))
         return -1;
      catalog->entries[catalog->count].path = catalog->movie;
      catalog->entries[catalog->count].source = TASK_SUBTITLE_WEBM;
      catalog->entries[catalog->count].language[0] = 0;
      subtitle_webm_language(catalog->webm, (int)catalog->embedded_cursor,
            &catalog->entries[catalog->count]);
      catalog->entries[catalog->count++].track = (int)catalog->embedded_cursor;
   }
   catalog->embedded_cursor++;
   return 0;
}
#endif

static int subtitle_catalog_embedded(task_subtitle_catalog_t *catalog)
{
#ifdef HAVE_RMP4
   const rmp4_track *track;
   const char *extension = strrchr(catalog->movie, '.');
   int result;
#endif
#ifdef HAVE_RWEBM
   const char *webm_extension = strrchr(catalog->movie, '.');
   if (webm_extension && (string_is_equal_noncase(webm_extension, ".webm")
            || string_is_equal_noncase(webm_extension, ".mkv")))
      return subtitle_catalog_webm(catalog);
#endif
#ifdef HAVE_RMP4
   if (!extension || (!string_is_equal_noncase(extension, ".mp4")
            && !string_is_equal_noncase(extension, ".mov")
            && !string_is_equal_noncase(extension, ".m4v")))
      return 1;
   if (!catalog->mp4)
   {
      catalog->mp4 = (struct subtitle_mp4*)calloc(1, sizeof(*catalog->mp4));
      return catalog->mp4 ? 0 : -1;
   }
   if (!catalog->mp4->demux)
   {
      result = subtitle_mp4_open(catalog->mp4, catalog->movie);
      return result < 0 ? 1 : 0;
   }
   if (catalog->embedded_cursor >= (unsigned)rmp4_num_tracks(catalog->mp4->demux)
         || catalog->count == SUBTITLE_CATALOG_LIMIT)
      return 1;
   track = rmp4_get_track(catalog->mp4->demux, catalog->embedded_cursor);
   if (track && track->type == RMP4_TRACK_OTHER && !strcmp(track->codec_id, "tx3g"))
   {
      if (!subtitle_catalog_reserve(catalog))
         return -1;
      catalog->entries[catalog->count].path = catalog->movie;
      catalog->entries[catalog->count].source = TASK_SUBTITLE_MP4;
      catalog->entries[catalog->count].language[0] = 0;
      subtitle_mp4_language(catalog->mp4, (int)catalog->embedded_cursor,
            &catalog->entries[catalog->count]);
      catalog->entries[catalog->count++].track = (int)catalog->embedded_cursor;
   }
   catalog->embedded_cursor++;
   return 0;
#else
   (void)catalog;
   return 1;
#endif
}

static void subtitle_catalog_handler(retro_task_t *task)
{
   task_subtitle_catalog_t *catalog = (task_subtitle_catalog_t*)task->state;
   nbio_budget_t budget;
   unsigned entries = 0;
   int status = 0;
   if (retro_atomic_load_acquire_int(&catalog->cancelled)
         || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      subtitle_catalog_finish(task, -1);
      return;
   }
   if (catalog->directory_done)
   {
      status = subtitle_catalog_embedded(catalog);
      if (status) subtitle_catalog_finish(task, status);
      return;
   }
   if (!catalog->directory)
   {
      if (retro_atomic_load_acquire_int(&catalog->cancelled))
      {
         subtitle_catalog_finish(task, -1);
         return;
      }
      if (catalog->folder_length)
      {
         char *stem = catalog->movie + catalog->folder_length;
         char first = *stem;
         *stem = '\0';
         catalog->directory = retro_opendir(catalog->movie);
         *stem = first;
      }
      else
         catalog->directory = retro_opendir(".");
      if (!catalog->directory)
      {
         catalog->directory_done = true;
         return;
      }
   }
   task_nbio_slice_open(&budget);
   while (entries++ < 32 && task_nbio_slice_within_budget(&budget, 0, 0))
   {
      const char *name;
      if (retro_atomic_load_acquire_int(&catalog->cancelled)
            || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      {
         status = -1;
         break;
      }
      if (!retro_readdir(catalog->directory))
      {
         status = 1;
         break;
      }
      name = retro_dirent_get_name(catalog->directory);
      if (name && !subtitle_catalog_add(catalog, name))
      {
         status = -1;
         break;
      }
   }
   task_nbio_slice_close(&budget);
   if (status == 1)
   {
      retro_closedir(catalog->directory);
      catalog->directory = NULL;
      catalog->directory_done = true;
   }
   else if (status < 0)
      subtitle_catalog_finish(task, status);
}

static void subtitle_catalog_cleanup(retro_task_t *task)
{
   task_subtitle_catalog_t *catalog = (task_subtitle_catalog_t*)task->state;
   if (!retro_atomic_load_acquire_int(&catalog->status))
      subtitle_catalog_finish(task, -1);
   subtitle_catalog_unref(catalog);
}

task_subtitle_catalog_t *task_subtitle_discover(const char *movie_path)
{
   task_subtitle_catalog_t *catalog;
   retro_task_t *task;
   size_t length, start, end;
   if (!movie_path || !*movie_path || (length = strlen(movie_path)) > 32768)
      return NULL;
   start = length;
   while (start && movie_path[start - 1] != '/' && movie_path[start - 1] != '\\')
      start--;
   end = length;
   while (end > start && movie_path[end - 1] != '.')
      end--;
   if (end > start)
      end--;
   else
      end = length;
   if (end == start)
      return NULL;
   catalog = (task_subtitle_catalog_t*)calloc(1, sizeof(*catalog) + length + 1);
   if (!catalog)
      return NULL;
   retro_atomic_int_init(&catalog->refs, 1);
   retro_atomic_int_init(&catalog->cancelled, 0);
   retro_atomic_int_init(&catalog->status, 0);
   catalog->movie = (char*)(catalog + 1);
   catalog->entries = catalog->local;
   catalog->folder_length = start;
   catalog->stem_length = end - start;
   memcpy(catalog->movie, movie_path, length + 1);
   task = task_init();
   if (!task)
   {
      subtitle_catalog_unref(catalog);
      return NULL;
   }
   task->state = catalog;
   task->handler = subtitle_catalog_handler;
   task->cleanup = subtitle_catalog_cleanup;
   task_set_flags(task, RETRO_TASK_FLG_MUTE, true);
   retro_atomic_fetch_add_int(&catalog->refs, 1);
   if (!task_queue_push(task))
   {
      free(task);
      subtitle_catalog_unref(catalog);
      subtitle_catalog_unref(catalog);
      return NULL;
   }
   return catalog;
}

int task_subtitle_catalog_status(const task_subtitle_catalog_t *catalog)
{
   return catalog ? retro_atomic_load_acquire_int(&catalog->status) : -1;
}

size_t task_subtitle_catalog_count(const task_subtitle_catalog_t *catalog)
{
   return task_subtitle_catalog_status(catalog) == 1 ? catalog->count : 0;
}

const char *task_subtitle_catalog_path(const task_subtitle_catalog_t *catalog,
      size_t index)
{
   return index < task_subtitle_catalog_count(catalog) ? catalog->entries[index].path : NULL;
}

const task_subtitle_entry_t *task_subtitle_catalog_entry(
      const task_subtitle_catalog_t *catalog, size_t index)
{
   return index < task_subtitle_catalog_count(catalog) ? &catalog->entries[index] : NULL;
}

void task_subtitle_catalog_release(task_subtitle_catalog_t *catalog)
{
   if (!catalog)
      return;
   retro_atomic_store_release_int(&catalog->cancelled, 1);
   subtitle_catalog_unref(catalog);
}
