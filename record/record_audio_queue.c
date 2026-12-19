/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include "record_audio_queue.h"
#include <stdlib.h>
#include <string.h>
#include <retro_spsc.h>
#include <retro_inline.h>
typedef struct record_audio_packet
{ uint64_t timestamp,frames; } record_audio_packet_t;
struct record_audio_queue
{
   retro_spsc_t data;
   retro_atomic_int_t closed;
   int16_t *staging;
   const int16_t *samples;
   size_t max_frames,frame_bytes,slack,borrowed;
   uint64_t last_end,timestamp;
   bool submitted,lent;
};
static record_audio_queue_t *record_audio_queue_create(unsigned channels,
      size_t max_frames,size_t capacity_bytes,bool mirror)
{
   record_audio_queue_t *q;
   size_t frame_bytes=channels*2u;
   const size_t padding=RETRO_SPSC_CACHE_LINE-1;
   uint8_t *start;
   if (!channels || channels>8 || !max_frames || max_frames>65536
         || max_frames>((size_t)-1-sizeof(record_audio_packet_t))/frame_bytes
         || capacity_bytes<sizeof(record_audio_packet_t)+max_frames*frame_bytes
         || capacity_bytes>(size_t)-1/2) return NULL;
   if (max_frames*frame_bytes>(size_t)-1-sizeof(*q)-padding) return NULL;
   q=NULL;
   if (mirror)
   {
      /* Both peeks can lend every packet, even across a wrap. */
      q=(record_audio_queue_t*)calloc(1,sizeof(*q));
      if (!q) return NULL;
      if (!retro_spsc_try_init_mirrored(&q->data,capacity_bytes))
      { free(q); q=NULL; }
   }
   if (!q)
   {
      /* Keep one aligned packet for split payloads in the plain ring. */
      q=(record_audio_queue_t*)malloc(sizeof(*q)+padding+max_frames*frame_bytes);
      if (!q) return NULL;
      memset(q,0,sizeof(*q));
      start=(uint8_t*)(q+1)+padding;
      q->staging=(int16_t*)(start-((uintptr_t)start%RETRO_SPSC_CACHE_LINE));
      if (!retro_spsc_init(&q->data,capacity_bytes))
      { free(q); return NULL; }
   }
   q->max_frames=max_frames; q->frame_bytes=frame_bytes;
   q->slack=q->data.capacity-capacity_bytes;
   retro_atomic_int_init(&q->closed,0); return q;
}
record_audio_queue_t *record_audio_queue_new(unsigned channels,
      size_t max_frames,size_t capacity_bytes)
{
   return record_audio_queue_create(channels,max_frames,capacity_bytes,false);
}
record_audio_queue_t *record_audio_queue_new_mirrored(unsigned channels,
      size_t max_frames,size_t capacity_bytes)
{
   return record_audio_queue_create(channels,max_frames,capacity_bytes,true);
}
unsigned record_audio_queue_channels(const record_audio_queue_t *q)
{
   return q?(unsigned)(q->frame_bytes/sizeof(int16_t)):0;
}
static bool record_audio_convert_packet(record_audio_queue_t *q,const float *samples,
      size_t bytes,record_audio_packet_t header,
      void (*convert)(int16_t *,const float *,size_t))
{
   void *first,*second;
   size_t span,count;
   span=retro_spsc_write_reserve_pair(&q->data,&first,&second,sizeof(header)+bytes);
   if (!span) return false;
   /* Header and PCM lengths are even, so the wrap cannot split a sample.
    * A split header leaves the entire payload in the second span. */
   if (span<sizeof(header))
   {
      size_t rest=sizeof(header)-span;
      memcpy(first,&header,span);
      memcpy(second,(const uint8_t*)&header+span,rest);
      convert((int16_t*)((uint8_t*)second+rest),samples,bytes/sizeof(int16_t));
   }
   else
   {
      memcpy(first,&header,sizeof(header));
      count=(span-sizeof(header))/sizeof(int16_t);
      if (count)
         convert((int16_t*)((uint8_t*)first+sizeof(header)),samples,count);
      if (second)
         convert((int16_t*)second,samples+count,bytes/sizeof(int16_t)-count);
   }
   retro_spsc_write_end(&q->data,sizeof(header)+bytes);
   return true;
}
static INLINE int record_audio_push(record_audio_queue_t *q,const void *samples,
      size_t frames,uint64_t timestamp,void (*convert)(int16_t *,const float *,size_t))
{
   record_audio_packet_t header;
   size_t bytes;
   if (!q || !samples || !frames || frames>q->max_frames
         || timestamp>((uint64_t)1<<63)-1-frames
         || (q->submitted && timestamp<q->last_end)
         || retro_atomic_load_acquire_int(&q->closed)) return RECORD_AUDIO_ERROR;
   bytes=frames*q->frame_bytes;
   /* The ring checks its own capacity. Only a rounded-up ring needs
    * a separate check against the requested byte budget. */
   if (q->slack && retro_spsc_write_avail(&q->data)<q->slack+sizeof(header)+bytes)
      return RECORD_AUDIO_BUSY;
   header.timestamp=timestamp; header.frames=frames;
   if (convert)
   {
      if (!record_audio_convert_packet(q,(const float*)samples,bytes,header,convert))
         return RECORD_AUDIO_BUSY;
   }
   else if (!retro_spsc_write_pair(&q->data,&header,sizeof(header),samples,bytes))
      return RECORD_AUDIO_BUSY;
   q->last_end=timestamp+frames; q->submitted=true; return RECORD_AUDIO_OK;
}
int record_audio_queue_push(record_audio_queue_t *q,const int16_t *samples,
      size_t frames,uint64_t timestamp)
{
   return record_audio_push(q,samples,frames,timestamp,NULL);
}
int record_audio_queue_push_float(record_audio_queue_t *q,const float *samples,
      size_t frames,uint64_t timestamp,
      void (*convert)(int16_t *,const float *,size_t))
{
   if (!convert) return RECORD_AUDIO_ERROR;
   return record_audio_push(q,samples,frames,timestamp,convert);
}
bool record_audio_queue_finish(record_audio_queue_t *q)
{
   if (!q) return false;
   retro_atomic_store_release_int(&q->closed,1); return true;
}
static int record_audio_queue_view(record_audio_queue_t *q,const int16_t **samples,
      size_t *frames,uint64_t *timestamp,bool lend)
{
   record_audio_packet_t header;
   size_t available,bytes,contiguous;
   const void *span;
   int closed;
   if (samples) *samples=NULL;
   if (frames) *frames=0;
   if (timestamp) *timestamp=0;
   if (!q || !samples || !frames || !timestamp) return RECORD_AUDIO_ERROR;
   if (!q->borrowed)
   {
      closed=retro_atomic_load_acquire_int(&q->closed);
      available=retro_spsc_peek_available(&q->data,&span,&contiguous);
      if (!available) return closed?RECORD_AUDIO_END:RECORD_AUDIO_BUSY;
      if (available<sizeof(header)) return closed?RECORD_AUDIO_ERROR:RECORD_AUDIO_BUSY;
      if (contiguous>=sizeof(header))
         memcpy(&header,span,sizeof(header));
      else if (retro_spsc_peek(&q->data,&header,sizeof(header))!=sizeof(header))
         return RECORD_AUDIO_ERROR;
      if (!header.frames || header.frames>q->max_frames
            || header.timestamp>((uint64_t)1<<63)-1-header.frames) return RECORD_AUDIO_ERROR;
      bytes=(size_t)header.frames*q->frame_bytes;
      if (available<sizeof(header)+bytes) return closed?RECORD_AUDIO_ERROR:RECORD_AUDIO_BUSY;
      q->lent=false;
      if (contiguous>=sizeof(header)+bytes)
      {
         const uint8_t *payload=(const uint8_t*)span+sizeof(header);
         /* Release only the header for a loan. The suffix stays pinned
          * until ack. A staged packet can be released in one step. */
         if (lend)
         {
            q->samples=(const int16_t*)payload;
            q->lent=true;
            retro_spsc_skip(&q->data,sizeof(header));
         }
         else
         {
            memcpy(q->staging,payload,bytes);
            q->samples=q->staging;
            retro_spsc_skip(&q->data,sizeof(header)+bytes);
         }
      }
      else
      {
         if (retro_spsc_skip(&q->data,sizeof(header))!=sizeof(header)) return RECORD_AUDIO_ERROR;
         if (lend && contiguous<=sizeof(header)
               && retro_spsc_peek_span(&q->data,&span)>=bytes)
         {
            q->samples=(const int16_t*)span;
            q->lent=true;
         }
         else
         {
            if (retro_spsc_read(&q->data,q->staging,bytes)!=bytes) return RECORD_AUDIO_ERROR;
            q->samples=q->staging;
         }
      }
      q->borrowed=(size_t)header.frames; q->timestamp=header.timestamp;
   }
   *samples=q->samples; *frames=q->borrowed; *timestamp=q->timestamp;
   return RECORD_AUDIO_OK;
}
int record_audio_queue_peek(record_audio_queue_t *q,const int16_t **samples,
      size_t *frames,uint64_t *timestamp)
{
   return record_audio_queue_view(q,samples,frames,timestamp,q && q->data.mirror);
}
int record_audio_queue_peek_lend(record_audio_queue_t *q,const int16_t **samples,
      size_t *frames,uint64_t *timestamp)
{
   return record_audio_queue_view(q,samples,frames,timestamp,true);
}
bool record_audio_queue_ack(record_audio_queue_t *q)
{
   if (!q || !q->borrowed) return false;
   if (q->lent)
   {
      size_t bytes=q->borrowed*q->frame_bytes;
      if (retro_spsc_skip(&q->data,bytes)!=bytes) return false;
   }
   q->samples=NULL; q->lent=false;
   q->borrowed=0; return true;
}
bool record_audio_queue_free(record_audio_queue_t *q)
{
   if (!q) return true;
   if (q->borrowed || retro_spsc_read_avail(&q->data)) return false;
   retro_spsc_free(&q->data); free(q); return true;
}
