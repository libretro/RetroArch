/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2025 - RetroArch team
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

#import <Foundation/Foundation.h>
#include "../../apple_runtime.h"
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#import <CoreMedia/CoreMedia.h>
#import <AudioToolbox/AudioToolbox.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <defines/cocoa_defines.h>
#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>
#include <string/stdstring.h>

#include "record_avfoundation.h"
#include "../../retroarch.h"
#include "../../verbosity.h"

typedef struct record_avfoundation
{
   AVAssetWriter *assetWriter;
   AVAssetWriterInput *videoInput;
   AVAssetWriterInput *audioInput;
   AVAssetWriterInputPixelBufferAdaptor *pixelBufferAdaptor;

   /* Timing */
   CMTime lastVideoTime;
   CMTime lastAudioTime;
   int64_t videoFrameCount;
   int64_t audioSampleCount;
   double fps;
   double sourceSampleRate; /* actual rate of incoming audio data */
   double outputSampleRate; /* valid AAC rate for encoder output */
   bool hasStarted;

   /* Video properties */
   unsigned width;
   unsigned height;
   enum ffemu_pix_format pix_fmt;
   struct scaler_ctx scaler;
   unsigned scaler_in_width;
   unsigned scaler_in_height;

   /* Audio properties */
   CMAudioFormatDescriptionRef pcmFormat;
   unsigned channels;

   /* Dispatch queue for encoding */
   dispatch_queue_t encodingQueue;
} record_avfoundation_t;

#include "record_avfoundation_audio.h"

static void avfoundation_release_handle(record_avfoundation_t *handle)
{
   if (!handle)
      return;
   if (handle->pcmFormat)
      CFRelease(handle->pcmFormat);
   scaler_ctx_gen_reset(&handle->scaler);

   /* Release (MRC) / auto-release (ARC) the owned Objective-C objects,
    * then clear the field so any subsequent access sees nil rather
    * than a dangling pointer.  Under ARC the RARCH_RELEASE is a no-op
    * and the field-assignment-to-nil releases via __strong auto-
    * qualification; under MRC RARCH_RELEASE sends -release and the
    * field-assignment-to-nil just overwrites the now-stale pointer.
    * See libretro-common/include/defines/cocoa_defines.h. */
   RARCH_RELEASE(handle->pixelBufferAdaptor);
   handle->pixelBufferAdaptor = nil;
   RARCH_RELEASE(handle->videoInput);
   handle->videoInput         = nil;
   RARCH_RELEASE(handle->audioInput);
   handle->audioInput         = nil;
   RARCH_RELEASE(handle->assetWriter);
   handle->assetWriter        = nil;
   RARCH_DISPATCH_RELEASE(handle->encodingQueue);
   handle->encodingQueue      = nil;

   free(handle);
}

static void *avfoundation_record_init(const struct record_params *params)
{
   record_avfoundation_t *handle = NULL;

   if (!params || !params->filename)
   {
      RARCH_ERR("[AVFoundation] Invalid parameters\n");
      return NULL;
   }

   handle = (record_avfoundation_t*)calloc(1, sizeof(record_avfoundation_t));
   if (!handle)
   {
      RARCH_ERR("[AVFoundation] Failed to allocate handle\n");
      return NULL;
   }

   @autoreleasepool
   {
      NSError *error                     = nil;
      NSDictionary *videoSettings        = nil;
      NSDictionary *audioSettings        = nil;
      NSDictionary *pixelBufferAttributes = nil;
      NSDictionary *compressionProperties = nil;

      /* Store parameters — apply scale factor to output dimensions */
      {
         unsigned scale = params->video_record_scale_factor > 0
                        ? params->video_record_scale_factor : 1;
         handle->width  = VIDEO_SCALE_W(params->out_dims) * scale;
         handle->height = VIDEO_SCALE_H(params->out_dims) * scale;
         /* H.264 requires even dimensions */
         handle->width  = (handle->width  + 1) & ~1;
         handle->height = (handle->height + 1) & ~1;
      }
      handle->fps        = params->fps;
      handle->channels   = params->channels;
      handle->pix_fmt    = params->pix_fmt;
      handle->hasStarted = false;

      /* Source rate is the actual rate of incoming PCM data.
       * Output rate must be a valid AAC rate; the encoder
       * handles the conversion internally. */
      handle->sourceSampleRate = params->samplerate;
      handle->outputSampleRate = avfoundation_nearest_aac_sample_rate(
            params->samplerate);
      RARCH_LOG("[AVFoundation] Audio: source %.2f Hz, AAC output %.0f Hz\n",
                handle->sourceSampleRate, handle->outputSampleRate);

      /* Create output URL */
      NSURL *outputURL = [NSURL fileURLWithPath:@(params->filename)];

      /* Determine file type from extension */
      NSString *pathExtension = [[outputURL pathExtension] lowercaseString];
      AVFileType fileType     = AVFileTypeQuickTimeMovie;

      if (   [pathExtension isEqualToString:@"mp4"]
          || [pathExtension isEqualToString:@"m4v"])
         fileType = AVFileTypeMPEG4;

      /* Create asset writer */
      handle->assetWriter = [[AVAssetWriter alloc] initWithURL:outputURL
                                                      fileType:fileType
                                                         error:&error];
      if (error)
      {
         RARCH_ERR("[AVFoundation] Failed to create asset writer: %s\n",
                   [[error localizedDescription] UTF8String]);
         free(handle);
         return NULL;
      }

      /* Select bitrate based on recording quality preset */
      unsigned videoBitRate;
      unsigned audioBitRate;
      switch (params->preset)
      {
         case RECORD_CONFIG_TYPE_RECORDING_LOW_QUALITY:
            videoBitRate = 2000000;
            audioBitRate = 96000;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_HIGH_QUALITY:
         case RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY:
            videoBitRate = 10000000;
            audioBitRate = 192000;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_MED_QUALITY:
         default:
            videoBitRate = 5000000;
            audioBitRate = 128000;
            break;
      }

      /* Configure video codec */
      NSString *videoCodec = AVVideoCodecTypeH264;
      bool useHEVC         = false;
#if defined(MAC_OS_X_VERSION_10_13) || defined(__IPHONE_11_0)
      if (apple_runtime_available(APPLE_RUNTIME_VER(10, 13, 0), APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(11, 0, 0)))
      {
         if (params->preset == RECORD_CONFIG_TYPE_RECORDING_HIGH_QUALITY
               || params->preset == RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY)
         {
            videoCodec = AVVideoCodecTypeHEVC;
            useHEVC    = true;
         }
      }
#endif

      /* Build compression properties depending on codec */
      if (useHEVC)
      {
         compressionProperties = @{
            AVVideoAverageBitRateKey: @(videoBitRate),
            AVVideoExpectedSourceFrameRateKey: @(handle->fps),
            AVVideoMaxKeyFrameIntervalKey: @(60)
         };
      }
      else
      {
         compressionProperties = @{
            AVVideoAverageBitRateKey: @(videoBitRate),
            AVVideoExpectedSourceFrameRateKey: @(handle->fps),
            AVVideoMaxKeyFrameIntervalKey: @(60),
            AVVideoProfileLevelKey: AVVideoProfileLevelH264HighAutoLevel
         };
      }

      videoSettings = @{
         AVVideoCodecKey: videoCodec,
         AVVideoWidthKey: @(handle->width),
         AVVideoHeightKey: @(handle->height),
         AVVideoCompressionPropertiesKey: compressionProperties
      };

      /* Create video input */
      handle->videoInput = [[AVAssetWriterInput alloc]
                            initWithMediaType:AVMediaTypeVideo
                            outputSettings:videoSettings];
      handle->videoInput.expectsMediaDataInRealTime = YES;

      /* Configure pixel buffer attributes */
      pixelBufferAttributes = @{
         (NSString*)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
         (NSString*)kCVPixelBufferWidthKey: @(handle->width),
         (NSString*)kCVPixelBufferHeightKey: @(handle->height),
         (NSString*)kCVPixelBufferIOSurfacePropertiesKey: @{}
      };

      /* Create pixel buffer adaptor */
      handle->pixelBufferAdaptor = [[AVAssetWriterInputPixelBufferAdaptor alloc]
                                    initWithAssetWriterInput:handle->videoInput
                                    sourcePixelBufferAttributes:pixelBufferAttributes];

      /* Add video input to writer */
      if ([handle->assetWriter canAddInput:handle->videoInput])
         [handle->assetWriter addInput:handle->videoInput];
      else
      {
         RARCH_ERR("[AVFoundation] Cannot add video input\n");
         avfoundation_release_handle(handle);
         return NULL;
      }

      /* Configure audio settings */
      if (handle->channels > 0 && handle->sourceSampleRate > 0)
      {
         AudioChannelLayout channelLayout;
         memset(&channelLayout, 0, sizeof(channelLayout));
         /* the frames arrive in the WAV order - FL FR FC LFE BL BR
          * SL SR - which is the channel bitmap's ascending order, so
          * a wider layout is named by its bitmap rather than a tag
          * whose order might differ (the MPEG 7.1 tags put the pairs
          * the other way about) */
         switch (handle->channels)
         {
            case 1:  channelLayout.mChannelLayoutTag = kAudioChannelLayoutTag_Mono; break;
            case 4:  channelLayout.mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelBitmap;
                     channelLayout.mChannelBitmap    = 0x33; break;
            case 6:  channelLayout.mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelBitmap;
                     channelLayout.mChannelBitmap    = 0x3F; break;
            case 8:  channelLayout.mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelBitmap;
                     channelLayout.mChannelBitmap    = 0x63F; break;
            default: channelLayout.mChannelLayoutTag = kAudioChannelLayoutTag_Stereo; break;
         }

         NSData *channelLayoutData = [NSData dataWithBytes:&channelLayout
                                                    length:sizeof(channelLayout)];

         audioSettings = @{
            AVFormatIDKey: @(kAudioFormatMPEG4AAC),
            AVSampleRateKey: @(handle->outputSampleRate),
            AVNumberOfChannelsKey: @(handle->channels),
            AVChannelLayoutKey: channelLayoutData,
            AVEncoderBitRateKey: @(audioBitRate)
         };

         if (![handle->assetWriter canApplyOutputSettings:audioSettings
                      forMediaType:AVMediaTypeAudio])
         {
            NSMutableDictionary *fallback =
                  [NSMutableDictionary dictionaryWithDictionary:audioSettings];
            [fallback removeObjectForKey:AVEncoderBitRateKey];
            audioSettings = fallback;
            if (![handle->assetWriter canApplyOutputSettings:audioSettings
                         forMediaType:AVMediaTypeAudio])
            {
               RARCH_ERR("[AVFoundation] Unsupported AAC output settings\n");
               avfoundation_release_handle(handle);
               return NULL;
            }
            RARCH_WARN("[AVFoundation] AAC bitrate preset unsupported; using encoder default\n");
         }

         /* Create audio input */
         handle->audioInput = [[AVAssetWriterInput alloc]
                               initWithMediaType:AVMediaTypeAudio
                               outputSettings:audioSettings];
         handle->audioInput.expectsMediaDataInRealTime = YES;

         /* Add audio input to writer */
         if ([handle->assetWriter canAddInput:handle->audioInput])
            [handle->assetWriter addInput:handle->audioInput];
         else
         {
            RARCH_WARN("[AVFoundation] Cannot add audio input, continuing without audio\n");
            RARCH_RELEASE(handle->audioInput);
            handle->audioInput = nil;
         }
      }

      /* Create encoding queue */
      handle->encodingQueue = dispatch_queue_create(
            "com.retroarch.avfoundation.encoding",
            DISPATCH_QUEUE_SERIAL);

      /* Start writing - pool becomes available after this */
      if (![handle->assetWriter startWriting])
      {
         RARCH_ERR("[AVFoundation] Failed to start writing: %s\n",
                   [[handle->assetWriter.error localizedDescription] UTF8String]);
         avfoundation_release_handle(handle);
         return NULL;
      }

      RARCH_LOG("[AVFoundation] Initialized recording to %s (%ux%u @ %.2f fps, "
                "video %u kbps, audio preset %u kbps)\n",
                params->filename, handle->width, handle->height,
                handle->fps, videoBitRate / 1000, audioBitRate / 1000);
   }

   return handle;
}

static void avfoundation_record_free(void *data)
{
   record_avfoundation_t *handle = (record_avfoundation_t*)data;

   if (!handle)
      return;

   @autoreleasepool
   {
      /* Finalize if still writing */
      if (   handle->assetWriter
          && handle->assetWriter.status == AVAssetWriterStatusWriting)
      {
         dispatch_semaphore_t sem = dispatch_semaphore_create(0);

         if (handle->encodingQueue)
         {
            dispatch_sync(handle->encodingQueue, ^{
               [handle->videoInput markAsFinished];
               if (handle->audioInput)
                  [handle->audioInput markAsFinished];
            });
         }

         [handle->assetWriter finishWritingWithCompletionHandler:^{
            dispatch_semaphore_signal(sem);
         }];

         dispatch_semaphore_wait(sem,
               dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
      }

      /* Drain encoding queue */
      if (handle->encodingQueue)
         dispatch_sync(handle->encodingQueue, ^{});

      avfoundation_release_handle(handle);
   }
}

static bool avfoundation_record_push_video(void *data,
      const struct record_video_data *video_data)
{
   record_avfoundation_t *handle = (record_avfoundation_t*)data;
   CVPixelBufferRef pixelBuffer  = NULL;
   CVReturn result;
   __block bool success         = false;

   if (!handle || !video_data)
      return false;

   if (video_data->is_dupe)
      return true;

   if (!video_data->data || video_data->pitch == 0)
      return false;

   @autoreleasepool
   {
      /* Start session on first frame */
      if (!handle->hasStarted)
      {
         CMTime startTime = CMTimeMake(0, (int32_t)(handle->fps * 1000));
         [handle->assetWriter startSessionAtSourceTime:startTime];
         handle->hasStarted      = true;
         handle->videoFrameCount = 0;
         handle->audioSampleCount = 0;
      }

      /* Presentation time based on frame count for monotonic timestamps */
      CMTime presentationTime = CMTimeMake(
            handle->videoFrameCount * 1000,
            (int32_t)(handle->fps * 1000));
      handle->videoFrameCount++;

      /* Get pixel buffer from pool (available after startWriting+startSession) */
      CVPixelBufferPoolRef pool = handle->pixelBufferAdaptor.pixelBufferPool;
      if (pool)
      {
         result = CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &pixelBuffer);
         if (result != kCVReturnSuccess)
            pool = NULL;
      }

      if (!pool)
      {
         result = CVPixelBufferCreate(NULL,
               handle->width, handle->height,
               kCVPixelFormatType_32BGRA,
               NULL, &pixelBuffer);
         if (result != kCVReturnSuccess)
         {
            RARCH_WARN("[AVFoundation] Failed to create pixel buffer\n");
            return false;
         }
      }

      CVPixelBufferLockBaseAddress(pixelBuffer, 0);

      void  *baseAddress = CVPixelBufferGetBaseAddress(pixelBuffer);
      size_t bytesPerRow = CVPixelBufferGetBytesPerRow(pixelBuffer);

      unsigned src_w = VIDEO_SCALE_W(video_data->dims);
      unsigned src_h = VIDEO_SCALE_H(video_data->dims);

      /* Clamp destination to source size (like ffmpeg does) */
      unsigned dst_w = src_w < handle->width
                     ? src_w : handle->width;
      unsigned dst_h = src_h < handle->height
                     ? src_h : handle->height;
      bool shrunk    = dst_w < src_w || dst_h < src_h;

      /* Regenerate scaler filter when input dimensions change */
      if (   handle->scaler_in_width  != src_w
          || handle->scaler_in_height != src_h)
      {
         struct scaler_ctx *scaler = &handle->scaler;
         scaler_ctx_gen_reset(scaler);

         scaler->in_width   = src_w;
         scaler->in_height  = src_h;
         scaler->in_stride  = video_data->pitch;
         scaler->out_width  = dst_w;
         scaler->out_height = dst_h;
         scaler->out_stride = (int)bytesPerRow;
         scaler->out_fmt    = SCALER_FMT_ARGB8888;
         scaler->scaler_type = shrunk
                             ? SCALER_TYPE_BILINEAR : SCALER_TYPE_POINT;

         switch (handle->pix_fmt)
         {
            case FFEMU_PIX_RGB565:
               scaler->in_fmt = SCALER_FMT_RGB565;
               break;
            case FFEMU_PIX_BGR24:
               scaler->in_fmt = SCALER_FMT_BGR24;
               break;
            case FFEMU_PIX_ARGB8888:
            default:
               scaler->in_fmt = SCALER_FMT_ARGB8888;
               break;
         }

         if (!scaler_ctx_gen_filter(scaler))
         {
            RARCH_ERR("[AVFoundation] Failed to generate scaler filter\n");
            CVPixelBufferUnlockBaseAddress(pixelBuffer, 0);
            CVPixelBufferRelease(pixelBuffer);
            return false;
         }

         handle->scaler_in_width  = src_w;
         handle->scaler_in_height = src_h;
      }

      {
         struct scaler_ctx *scaler = &handle->scaler;
         /* data points at the logical first row even for bottom-up
          * readback. Let the scaler walk the source in display order. */
         scaler->in_stride  = video_data->pitch;
         scaler->out_stride = (int)bytesPerRow;
         scaler_ctx_scale_direct(scaler, baseAddress, video_data->data);
      }

      CVPixelBufferUnlockBaseAddress(pixelBuffer, 0);

      /* Append pixel buffer on encoding queue */
      dispatch_sync(handle->encodingQueue, ^{
         if (handle->assetWriter.status == AVAssetWriterStatusWriting
               && handle->videoInput.readyForMoreMediaData)
            success = [handle->pixelBufferAdaptor appendPixelBuffer:pixelBuffer
                                  withPresentationTime:presentationTime];
      });

      CVPixelBufferRelease(pixelBuffer);
   }

   return success;
}

static bool avfoundation_push_pcm(void *data, size_t frames,
      record_audio_fill_t fill, const void *source)
{
   record_avfoundation_t *handle = (record_avfoundation_t*)data;
   CMSampleBufferRef sampleBuffer       = NULL;
   CMBlockBufferRef blockBuffer         = NULL;
   OSStatus status;
   __block bool success                = false;

   if (!handle || !handle->audioInput || !source)
      return false;

   if (!handle->hasStarted || !handle->channels
         || frames > SIZE_MAX / sizeof(int16_t) / handle->channels)
      return false;

   @autoreleasepool
   {
      size_t dataSize = frames * sizeof(int16_t) * handle->channels;

      /* Presentation time from cumulative sample count at source rate */
      CMTime presentationTime = CMTimeMake(
            handle->audioSampleCount, (int32_t)handle->sourceSampleRate);
      handle->audioSampleCount += (int64_t)frames;

      if (!handle->pcmFormat)
      {
         /* Create format description for raw PCM input at source rate.
          * AVAssetWriter handles conversion to the AAC output rate. */
         CMAudioFormatDescriptionRef format = NULL;
         AudioStreamBasicDescription audioFormat;
         audioFormat.mSampleRate       = handle->sourceSampleRate;
         audioFormat.mFormatID         = kAudioFormatLinearPCM;
         audioFormat.mFormatFlags      = kAudioFormatFlagIsSignedInteger
                                       | kAudioFormatFlagIsPacked;
         audioFormat.mBytesPerPacket   = sizeof(int16_t) * handle->channels;
         audioFormat.mFramesPerPacket  = 1;
         audioFormat.mBytesPerFrame    = sizeof(int16_t) * handle->channels;
         audioFormat.mChannelsPerFrame = handle->channels;
         audioFormat.mBitsPerChannel   = 16;
         audioFormat.mReserved         = 0;

         status = CMAudioFormatDescriptionCreate(NULL, &audioFormat,
               0, NULL, 0, NULL, NULL, &format);
         if (status != noErr)
         {
            RARCH_WARN("[AVFoundation] Failed to create audio format description\n");
            return false;
         }
         handle->pcmFormat = format;
      }

      /* The writer may retain the samples after this push returns. */
      status = CMBlockBufferCreateWithMemoryBlock(NULL,
            NULL, dataSize, NULL, NULL, 0, dataSize,
            kCMBlockBufferAssureMemoryNowFlag, &blockBuffer);
      if (status != noErr)
      {
         RARCH_WARN("[AVFoundation] Failed to create block buffer\n");
         return false;
      }

      if (fill)
      {
         char *dst = NULL;
         size_t span = 0;
         status = CMBlockBufferGetDataPointer(blockBuffer, 0, &span, NULL, &dst);
         if (status != noErr || !dst || span < dataSize)
         {
            CFRelease(blockBuffer);
            return false;
         }
         fill((int16_t*)dst, source, 0, frames);
      }
      else if (CMBlockBufferReplaceDataBytes(source, blockBuffer, 0, dataSize) != noErr)
      {
         CFRelease(blockBuffer);
         RARCH_WARN("[AVFoundation] Failed to copy audio data\n");
         return false;
      }

      /* Create sample buffer */
      status = CMAudioSampleBufferCreateWithPacketDescriptions(NULL,
            blockBuffer, true, NULL, NULL, handle->pcmFormat,
            (CMItemCount)frames,
            presentationTime, NULL, &sampleBuffer);

      CFRelease(blockBuffer);

      if (status != noErr)
      {
         RARCH_WARN("[AVFoundation] Failed to create audio sample buffer\n");
         return false;
      }

      /* Append on encoding queue */
      dispatch_sync(handle->encodingQueue, ^{
         if (handle->assetWriter.status == AVAssetWriterStatusWriting
               && handle->audioInput.readyForMoreMediaData)
            success = [handle->audioInput appendSampleBuffer:sampleBuffer];
      });

      CFRelease(sampleBuffer);
   }

   return success;
}

static bool avfoundation_record_push_audio(void *data,
      const struct record_audio_data *audio_data)
{
   return audio_data && avfoundation_push_pcm(data, audio_data->frames,
         NULL, audio_data->data);
}

static enum record_audio_convert_result avfoundation_push_audio_convert(
      void *data, size_t frames, unsigned channels,
      record_audio_fill_t fill, const void *source)
{
   record_avfoundation_t *handle = (record_avfoundation_t*)data;
   if (!handle || !fill || !channels || channels != handle->channels)
      return RECORD_CONVERT_FALLBACK;
   return avfoundation_push_pcm(data, frames, fill, source)
      ? RECORD_CONVERT_HANDLED : RECORD_CONVERT_FAILED;
}

static bool avfoundation_record_finalize(void *data)
{
   record_avfoundation_t *handle = (record_avfoundation_t*)data;
   __block BOOL success          = NO;

   if (!handle || !handle->assetWriter)
      return false;

   if (handle->assetWriter.status != AVAssetWriterStatusWriting)
      return false;

   @autoreleasepool
   {
      dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);

      RARCH_LOG("[AVFoundation] Finalizing recording...\n");

      /* Mark inputs as finished */
      dispatch_sync(handle->encodingQueue, ^{
         [handle->videoInput markAsFinished];
         if (handle->audioInput)
            [handle->audioInput markAsFinished];
      });

      /* Finish writing */
      [handle->assetWriter finishWritingWithCompletionHandler:^{
         if (handle->assetWriter.status == AVAssetWriterStatusCompleted)
         {
            RARCH_LOG("[AVFoundation] Recording completed successfully\n");
            success = YES;
         }
         else if (handle->assetWriter.status == AVAssetWriterStatusFailed)
            RARCH_ERR("[AVFoundation] Recording failed: %s\n",
                     [[handle->assetWriter.error localizedDescription] UTF8String]);
         else
            RARCH_WARN("[AVFoundation] Recording ended with status: %ld\n",
                      (long)handle->assetWriter.status);
         dispatch_semaphore_signal(semaphore);
      }];

      dispatch_time_t timeout = dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC);
      if (dispatch_semaphore_wait(semaphore, timeout) != 0)
      {
         RARCH_WARN("[AVFoundation] Timeout waiting for finalization\n");
         return false;
      }
   }

   return success;
}

const record_driver_t record_avfoundation = {
   avfoundation_record_init,
   avfoundation_record_free,
   avfoundation_record_push_video,
   avfoundation_record_push_audio,
   avfoundation_record_finalize,
   "avfoundation", avfoundation_push_audio_convert, NULL, NULL, NULL
};
