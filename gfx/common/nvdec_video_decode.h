/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
/* Included by d3d11_video_decode.c: NVDEC owns reconstruction; the shared
 * texture pool owns exported leases. All CUDA session calls run on the decode
 * worker, never on a renderer or input/presentation thread. */
#ifndef RETROARCH_NVDEC_VIDEO_DECODE_H
#define RETROARCH_NVDEC_VIDEO_DECODE_H
#include <compat/win32_guid.h>
#include "../../deps/nvdec/dynlink_cuda.h"
#include "../../deps/nvdec/dynlink_nvcuvid.h"

typedef CUresult CUDAAPI nv_surf_create_t(uint64_t*, const CUDA_RESOURCE_DESC*);
#define NV_CUDA_FUNCTIONS(X) \
 X(Init, tcuInit, "cuInit") \
 X(Adapter, tcuD3D11GetDevice, "cuD3D11GetDevice") \
 X(CreateContext, tcuCtxCreate_v2, "cuCtxCreate_v2") \
 X(DestroyContext, tcuCtxDestroy_v2, "cuCtxDestroy_v2") \
 X(Push, tcuCtxPushCurrent_v2, "cuCtxPushCurrent_v2") \
 X(Pop, tcuCtxPopCurrent_v2, "cuCtxPopCurrent_v2") \
 X(LoadModule, tcuModuleLoadData, "cuModuleLoadData") \
 X(Function, tcuModuleGetFunction, "cuModuleGetFunction") \
 X(Launch, tcuLaunchKernel, "cuLaunchKernel") \
 X(ImportMemory, tcuImportExternalMemory, "cuImportExternalMemory") \
 X(MapArray, tcuExternalMemoryGetMappedMipmappedArray, "cuExternalMemoryGetMappedMipmappedArray") \
 X(ArrayLevel, tcuMipmappedArrayGetLevel, "cuMipmappedArrayGetLevel") \
 X(Surface, nv_surf_create_t, "cuSurfObjectCreate") \
 X(ImportFence, tcuImportExternalSemaphore, "cuImportExternalSemaphore") \
 X(Signal, tcuSignalExternalSemaphoresAsync, "cuSignalExternalSemaphoresAsync") \
 X(CreateEvent, tcuEventCreate, "cuEventCreate") \
 X(RecordEvent, tcuEventRecord, "cuEventRecord") \
 X(QueryEvent, tcuEventQuery, "cuEventQuery")
#define NV_VIDEO_FUNCTIONS(X) \
 X(Caps, tcuvidGetDecoderCaps, "cuvidGetDecoderCaps") \
 X(CreateDecoder, tcuvidCreateDecoder, "cuvidCreateDecoder") \
 X(DestroyDecoder, tcuvidDestroyDecoder, "cuvidDestroyDecoder") \
 X(Decode, tcuvidDecodePicture, "cuvidDecodePicture") \
 X(Map, tcuvidMapVideoFrame64, "cuvidMapVideoFrame64") \
 X(Unmap, tcuvidUnmapVideoFrame64, "cuvidUnmapVideoFrame64") \
 X(CreateParser, tcuvidCreateVideoParser, "cuvidCreateVideoParser") \
 X(DestroyParser, tcuvidDestroyVideoParser, "cuvidDestroyVideoParser") \
 X(Parse, tcuvidParseVideoData, "cuvidParseVideoData")

static struct
{
   HMODULE cuda, video;
#define NV_MEMBER(name, type, symbol) type *name;
   NV_CUDA_FUNCTIONS(NV_MEMBER)
   NV_VIDEO_FUNCTIONS(NV_MEMBER)
#undef NV_MEMBER
   rh264_hw_ops_t h264;
   rh265_hw_backend_t hevc;
#ifdef HAVE_RVP9
   rvp9_hw_backend_t vp9;
#endif
#ifdef HAVE_RAV1
   rav1_hw_backend_t av1;
#endif
   bool offered, loaded;
} nvd;

typedef struct nvdec_session
{
   d3d11vd_dec_t *exports;
   CUcontext context;
   CUvideodecoder decoder;
   CUvideoparser parser;
   CUmodule module;
   CUfunction pack;
   CUexternalSemaphore ready;
   CUexternalMemory memory[D3D11VD_OUTS];
   CUmipmappedArray arrays[D3D11VD_OUTS];
   uint64_t surfaces[D3D11VD_OUTS];
   CUevent events[D3D11VD_OUTS];
   unsigned long long mapped[D3D11VD_OUTS];
   CUVIDPICPARAMS picture;
   unsigned map[32], submitting, decoded;
   unsigned width, height, depth, coded_width, coded_height;
   uint8_t *input;
   size_t input_capacity;
   int parser_error;
} nvdec_session_t;

/* Pack integer Y/Cb/Cr samples directly into the renderer's shared RGBA16F
 * surface. No intermediate GPU buffer, CPU pixels, colour conversion or SDK
 * compiler is involved. Source and generated PTX are committed together. */
#include "nvdec_video_pack.h"

static bool nvdec_ok(CUresult result, const char *operation)
{
   if (result == CUDA_SUCCESS) return true;
   RARCH_ERR("[NVDEC] %s failed (%d).\n", operation, (int)result);
   return false;
}
#define NV_OK(operation) nvdec_ok((operation), #operation)

static bool nvdec_load(void)
{
   if (nvd.loaded) return true;
   nvd.cuda = LoadLibraryA("nvcuda.dll");
   nvd.video = LoadLibraryA("nvcuvid.dll");
   if (!nvd.cuda || !nvd.video) goto fail;
#define NV_LOAD_CUDA(name, type, symbol) \
   nvd.name = (type*)(void (*)(void))GetProcAddress(nvd.cuda, symbol); \
   if (!nvd.name) goto fail;
   NV_CUDA_FUNCTIONS(NV_LOAD_CUDA)
#undef NV_LOAD_CUDA
#define NV_LOAD_VIDEO(name, type, symbol) \
   nvd.name = (type*)(void (*)(void))GetProcAddress(nvd.video, symbol); \
   if (!nvd.name) goto fail;
   NV_VIDEO_FUNCTIONS(NV_LOAD_VIDEO)
#undef NV_LOAD_VIDEO
   nvd.loaded = true;
   return true;
fail:
   if (nvd.video) FreeLibrary(nvd.video);
   if (nvd.cuda) FreeLibrary(nvd.cuda);
   memset(&nvd, 0, sizeof(nvd));
   return false;
}

/* Advertise a candidate from the render adapter and driver exports.
 * Only the decode worker needs CUDA. Check the actual codec and bit
 * depth in its session context instead of probing H.264 in a throwaway
 * context every time the video driver starts. */
bool d3d11_video_decode_nvdec_available(void *adapter)
{
   IDXGIAdapter *a = (IDXGIAdapter*)adapter;
   DXGI_ADAPTER_DESC desc;
   if (!a || FAILED(a->lpVtbl->GetDesc(a, &desc))
         || desc.VendorId != 0x10de || !nvdec_load())
      return false;
   if (!d3d11vd.up)
   {
      FreeLibrary(nvd.video); FreeLibrary(nvd.cuda);
      memset(&nvd, 0, sizeof(nvd));
   }
   return true;
}

static void nvdec_close(void *opaque)
{
   nvdec_session_t *d = (nvdec_session_t*)opaque;
   unsigned i;
   CUcontext previous;
   if (!d) return;
   if (d->context)
   {
      nvd.Push(d->context);
      if (d->parser) nvd.DestroyParser(d->parser);
      for (i = 0; i < D3D11VD_OUTS; i++)
         if (d->mapped[i]) nvd.Unmap(d->decoder, d->mapped[i]);
      if (d->decoder) nvd.DestroyDecoder(d->decoder);
      nvd.Pop(&previous);
      /* Decoder-worker teardown retires its CUDA work/imports. The pool's
       * D3D handles remain alive until the renderer returns every lease. */
      nvd.DestroyContext(d->context);
   }
   if (d->exports) d3d11vd_close(d->exports);
   free(d->input);
   free(d);
}

static nvdec_session_t *nvdec_open(cudaVideoCodec codec, unsigned width,
      unsigned height, unsigned coded_width, unsigned coded_height,
      unsigned crop_x, unsigned crop_y, unsigned depth, unsigned slots)
{
   nvdec_session_t *d;
   d3d11vd_dec_t *e;
   CUdevice device;
   CUVIDDECODECREATEINFO create;
   CUVIDDECODECAPS caps;
   CUDA_EXTERNAL_MEMORY_HANDLE_DESC memory;
   CUDA_EXTERNAL_MEMORY_MIPMAPPED_ARRAY_DESC array;
   CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC fence;
   CUDA_RESOURCE_DESC surface;
   CUarray level;
   CUcontext previous;
   unsigned i;
   if (!d3d11vd.up || !nvd.offered || !width || !height || !slots || slots > 32
         || width > 16384 || height > 16384 || coded_width > 16384 || coded_height > 16384
         || (depth != 8 && depth != 10) || ((width | height) & 1)) return NULL;
   /* The adapter is retained until all sessions close. Keep the CUDA
    * ordinal local so concurrent opens only read the dispatch table. */
   if (!NV_OK(nvd.Init(0))
         || !NV_OK(nvd.Adapter(&device, d3d11vd.adapter)))
      return NULL;
   d = (nvdec_session_t*)calloc(1, sizeof(*d));
   if (!d) return NULL;
   if (!NV_OK(nvd.CreateContext(&d->context, CU_CTX_SCHED_BLOCKING_SYNC, device))) goto fail;
   memset(&caps, 0, sizeof(caps));
   caps.eCodecType = codec; caps.eChromaFormat = cudaVideoChromaFormat_420;
   caps.nBitDepthMinus8 = depth - 8;
   if (!NV_OK(nvd.Caps(&caps)) || !caps.bIsSupported
         || coded_width < caps.nMinWidth || coded_height < caps.nMinHeight
         || coded_width > caps.nMaxWidth || coded_height > caps.nMaxHeight) goto fail_current;
   e = (d3d11vd_dec_t*)calloc(1, sizeof(*e));
   if (!e) goto fail_current;
   e->packed_yuv = e->external_writer = true;
   e->visible_w = width; e->visible_h = height; e->slots = slots;
   e->bit_depth = depth; e->format = depth == 10 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
   e->gen = (unsigned)retro_atomic_fetch_add_int(&d3d11vd.serial, 1) + 1;
   if (!d3d11vd_make_device(e) || !d3d11vd_make_outputs(e))
   { d3d11vd_destroy(e); goto fail_current; }
   d->exports = e;
   retro_atomic_fetch_add_int(&d3d11vd.live, 1);
   d->width = width; d->height = height; d->depth = depth;
   d->coded_width = coded_width; d->coded_height = coded_height;
   memset(&create, 0, sizeof(create));
   create.CodecType = codec; create.ChromaFormat = cudaVideoChromaFormat_420;
   create.ulWidth = coded_width; create.ulHeight = coded_height;
   create.ulNumDecodeSurfaces = 32;
   create.ulCreationFlags = cudaVideoCreate_PreferCUVID;
   create.bitDepthMinus8 = depth - 8;
   create.OutputFormat = depth == 10 ? cudaVideoSurfaceFormat_P016 : cudaVideoSurfaceFormat_NV12;
   create.DeinterlaceMode = cudaVideoDeinterlaceMode_Weave;
   create.ulTargetWidth = width; create.ulTargetHeight = height;
   create.ulNumOutputSurfaces = D3D11VD_OUTS;
   create.display_area.left = (short)crop_x; create.display_area.top = (short)crop_y;
   create.display_area.right = (short)(crop_x + width); create.display_area.bottom = (short)(crop_y + height);
   if (!NV_OK(nvd.CreateDecoder(&d->decoder, &create))
         || !NV_OK(nvd.LoadModule(&d->module, nvdec_pack_ptx))
         || !NV_OK(nvd.Function(&d->pack, d->module, "nvdec_pack"))) goto fail_current;
   memset(&fence, 0, sizeof(fence));
   /* CUDA's D3D11 fence handle type (append-only ABI value 5). */
   fence.type = (CUexternalSemaphoreHandleType)5;
   fence.handle.win32.handle = e->ready_handle;
   if (!NV_OK(nvd.ImportFence(&d->ready, &fence))) goto fail_current;
   for (i = 0; i < D3D11VD_OUTS; i++)
   {
      memset(&memory, 0, sizeof(memory));
      memory.type = (CUexternalMemoryHandleType)6; /* D3D11_RESOURCE */
      memory.handle.win32.handle = e->out_handle[i];
      memory.size = (uint64_t)width * height * 8;
      memory.flags = 1; /* dedicated resource */
      memset(&array, 0, sizeof(array));
      array.arrayDesc.Width = width; array.arrayDesc.Height = height;
      array.arrayDesc.Format = CU_AD_FORMAT_HALF; array.arrayDesc.NumChannels = 4;
      array.arrayDesc.Flags = 2; /* CUDA_ARRAY3D_SURFACE_LDST */
      array.numLevels = 1;
      if (!NV_OK(nvd.ImportMemory(&d->memory[i], &memory))
            || !NV_OK(nvd.MapArray(&d->arrays[i], d->memory[i], &array))
            || !NV_OK(nvd.ArrayLevel(&level, d->arrays[i], 0))) goto fail_current;
      memset(&surface, 0, sizeof(surface));
      surface.resType = CU_RESOURCE_TYPE_ARRAY; surface.res.array.hArray = level;
      if (!NV_OK(nvd.Surface(&d->surfaces[i], &surface))
            || !NV_OK(nvd.CreateEvent(&d->events[i], CU_EVENT_DISABLE_TIMING))) goto fail_current;
   }
   nvd.Pop(&previous);
   RARCH_LOG("[NVDEC] GPU decoder opened: codec %d, %ux%u, %u-bit.\n", (int)codec, width, height, depth);
   return d;
fail_current:
   nvd.Pop(&previous);
fail:
   nvdec_close(d);
   return NULL;
}

static int nvdec_output(void *opaque, unsigned slot, video_hw_frame_t *frame)
{
   nvdec_session_t *d = (nvdec_session_t*)opaque;
   d3d11vd_dec_t *e;
   CUVIDPROCPARAMS process;
   CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal;
   CUcontext previous;
   unsigned o, n, pitch;
   int status = -1;
   void *args[6];
   if (!d || !frame || slot >= d->exports->slots) return -1;
   e = d->exports;
   if (!NV_OK(nvd.Push(d->context))) return -1;
   for (n = 0; n < D3D11VD_OUTS; n++)
   {
      o = (e->out_next + n) % D3D11VD_OUTS;
      status = d3d11vd_out_status(e, o);
      if (status < 0) goto end;
      if (status) continue;
      if (d->mapped[o])
      {
         CUresult result = nvd.QueryEvent(d->events[o]);
         if (result == CUDA_ERROR_NOT_READY) continue;
         if (!NV_OK(result) || !NV_OK(nvd.Unmap(d->decoder, d->mapped[o])))
         { status = -1; goto end; }
         d->mapped[o] = 0;
      }
      break;
   }
   if (n == D3D11VD_OUTS) { status = 1; goto end; }
   status = -1;
   memset(&process, 0, sizeof(process)); process.progressive_frame = 1;
   if (!NV_OK(nvd.Map(d->decoder, (int)d->map[slot], &d->mapped[o], &pitch, &process))) goto end;
   args[0] = &d->mapped[o]; args[1] = &d->surfaces[o]; args[2] = &pitch;
   args[3] = &d->width; args[4] = &d->height; args[5] = &d->depth;
   memset(&signal, 0, sizeof(signal));
   signal.params.fence.value = e->ready_value + 1;
   if (!NV_OK(nvd.Launch(d->pack, (d->width + 15) / 16, (d->height + 15) / 16,
               1, 16, 16, 1, 0, NULL, args, NULL))
         || !NV_OK(nvd.Signal(&d->ready, &signal, 1, NULL))
         || !NV_OK(nvd.RecordEvent(d->events[o], NULL))) goto end;
   e->ready_value++;
   e->out_next = (o + 1) % D3D11VD_OUTS;
   memset(frame, 0, sizeof(*frame));
   frame->image = (uint64_t)(uintptr_t)e->out_handle[o];
   frame->wait = (uint64_t)(uintptr_t)e->ready_handle; frame->wait_value = e->ready_value;
   frame->done = (uint64_t)(uintptr_t)e->out_done_handle[o]; frame->done_value = ++e->out_value[o];
   frame->abandon = d3d11vd_abandon; frame->owner = e;
   frame->width = d->width; frame->height = d->height; frame->layout = e->gen;
   frame->pixfmt = d->depth == 10 ? IMAGE_PIXFMT_YUV10_FP16 : IMAGE_PIXFMT_YUV8_FP16;
   frame->api = VIDEO_HW_API_D3D11; frame->yuv = e->yuv[slot];
   status = 0;
end:
   nvd.Pop(&previous);
   return status;
}

static void *nvdec_h264_open(void *user, const rh264_hw_sps_t *s, unsigned slots)
{
   (void)user;
   if (!s || s->bit_depth != 8 || s->chroma_format_idc != 1
         || s->width_in_mbs <= 0 || s->width_in_mbs > 1024
         || s->height_in_mbs <= 0 || s->height_in_mbs > 1024
         || s->width <= 0 || s->height <= 0 || s->crop_x < 0 || s->crop_y < 0
         || s->crop_x > s->width_in_mbs * 16 - s->width
         || s->crop_y > s->height_in_mbs * 16 - s->height) return NULL;
   return nvdec_open(cudaVideoCodec_H264, s->width, s->height,
         s->width_in_mbs * 16, s->height_in_mbs * 16, s->crop_x, s->crop_y, 8, slots);
}

static int nvdec_h264_decode(void *opaque, const rh264_hw_pic_t *pic)
{
   nvdec_session_t *d = (nvdec_session_t*)opaque;
   CUVIDPICPARAMS *p = &d->picture;
   CUVIDH264PICPARAMS *h = &p->CodecSpecific.h264;
   const rh264_hw_sps_t *s;
   const rh264_hw_pps_t *q;
   CUcontext previous;
   uint8_t matrix[DXVA_H264_QM_SIZE];
   unsigned i;
   bool ok;
   if (!pic || !pic->sps || !pic->pps || pic->slot < 0 || (unsigned)pic->slot >= d->exports->slots
         || pic->num_refs > 16 || pic->size > 0xffffffffu || !pic->num_slices) return -1;
   s = pic->sps; q = pic->pps;
   if (s->width_in_mbs * 16 != (int)d->coded_width
         || s->height_in_mbs * 16 != (int)d->coded_height) return -1;
   memset(p, 0, sizeof(*p));
   p->PicWidthInMbs = s->width_in_mbs; p->FrameHeightInMbs = s->height_in_mbs;
   p->CurrPicIdx = pic->slot; p->ref_pic_flag = pic->reference; p->intra_pic_flag = pic->intra;
   p->pBitstreamData = pic->data; p->nBitstreamDataLen = (unsigned)pic->size;
   p->nNumSlices = pic->num_slices; p->pSliceDataOffsets = pic->slice_offsets;
   h->log2_max_frame_num_minus4 = s->log2_max_frame_num - 4;
   h->pic_order_cnt_type = s->poc_type; h->log2_max_pic_order_cnt_lsb_minus4 = s->poc_type == 0 ? s->log2_max_poc_lsb - 4 : 0;
   h->delta_pic_order_always_zero_flag = s->delta_pic_order_always_zero;
   h->frame_mbs_only_flag = 1; h->direct_8x8_inference_flag = s->direct_8x8_inference;
   h->num_ref_frames = s->max_num_ref_frames; h->qpprime_y_zero_transform_bypass_flag = (unsigned char)s->transform_bypass;
   h->entropy_coding_mode_flag = q->entropy_coding_mode;
   h->pic_order_present_flag = q->bottom_field_pic_order_in_frame_present;
   h->num_ref_idx_l0_active_minus1 = q->num_ref_idx_l0_default - 1;
   h->num_ref_idx_l1_active_minus1 = q->num_ref_idx_l1_default - 1;
   h->weighted_pred_flag = q->weighted_pred; h->weighted_bipred_idc = q->weighted_bipred_idc;
   h->pic_init_qp_minus26 = q->pic_init_qp - 26;
   h->deblocking_filter_control_present_flag = q->deblocking_filter_control_present;
   h->transform_8x8_mode_flag = q->transform_8x8_mode; h->constrained_intra_pred_flag = q->constrained_intra_pred;
   h->chroma_qp_index_offset = q->chroma_qp_index_offset; h->second_chroma_qp_index_offset = q->second_chroma_qp_index_offset;
   h->pic_init_qs_minus26 = (signed char)(q->pic_init_qs - 26);
   h->ref_pic_flag = pic->reference; h->frame_num = pic->frame_num;
   h->CurrFieldOrderCnt[0] = pic->poc[0]; h->CurrFieldOrderCnt[1] = pic->poc[1];
   for (i = 0; i < 16; i++)
   {
      h->dpb[i].PicIdx = -1;
      if (i < pic->num_refs)
      {
         const rh264_hw_ref_t *r = &pic->refs[i];
         if (r->slot < 0 || (unsigned)r->slot >= d->exports->slots) return -1;
         h->dpb[i].PicIdx = r->slot; h->dpb[i].FrameIdx = r->frame_num;
         h->dpb[i].is_long_term = r->long_term; h->dpb[i].used_for_reference = 3;
         h->dpb[i].FieldOrderCnt[0] = r->poc[0]; h->dpb[i].FieldOrderCnt[1] = r->poc[1];
      }
   }
   dxva_h264_qmatrix(matrix, pic, 1);
   memcpy(h->WeightScale4x4, matrix, 96); memcpy(h->WeightScale8x8, matrix + 96, 128);
   if (!NV_OK(nvd.Push(d->context))) return -1;
   ok = NV_OK(nvd.Decode(d->decoder, p));
   nvd.Pop(&previous);
   d->map[pic->slot] = (unsigned)pic->slot;
   return ok ? 0 : -1;
}

static int CUDAAPI nvdec_sequence(void *opaque, CUVIDEOFORMAT *format)
{
   nvdec_session_t *d = (nvdec_session_t*)opaque;
   if (!format || !format->progressive_sequence || format->chroma_format != cudaVideoChromaFormat_420
         || (unsigned)format->bit_depth_luma_minus8 + 8 != d->depth
         || format->min_num_decode_surfaces > 32) return 0;
   if (format->coded_width > ((d->coded_width + 15) & ~15u)
         || format->coded_height > ((d->coded_height + 15) & ~15u)
         || format->display_area.right - format->display_area.left != (int)d->width
         || format->display_area.bottom - format->display_area.top != (int)d->height)
      return 0;
   return 32;
}

static int CUDAAPI nvdec_picture(void *opaque, CUVIDPICPARAMS *picture)
{
   nvdec_session_t *d = (nvdec_session_t*)opaque;
   if (!picture || picture->CurrPicIdx < 0 || picture->CurrPicIdx >= 32
         || !NV_OK(nvd.Decode(d->decoder, picture)))
   { d->parser_error = 1; return 0; }
   d->map[d->submitting] = (unsigned)picture->CurrPicIdx;
   d->decoded++;
   return 1;
}

static bool nvdec_parser(nvdec_session_t *d, cudaVideoCodec codec)
{
   CUVIDPARSERPARAMS params;
   CUcontext previous;
   bool ok;
   memset(&params, 0, sizeof(params));
   params.CodecType = codec; params.ulMaxNumDecodeSurfaces = 32;
   params.ulMaxDisplayDelay = 0; params.pUserData = d;
   params.pfnSequenceCallback = nvdec_sequence; params.pfnDecodePicture = nvdec_picture;
   if (!NV_OK(nvd.Push(d->context))) return false;
   ok = NV_OK(nvd.CreateParser(&d->parser, &params));
   nvd.Pop(&previous);
   return ok;
}

static int nvdec_packet(nvdec_session_t *d, const uint8_t *bytes, size_t size, unsigned slot, bool require_picture)
{
   CUVIDSOURCEDATAPACKET packet;
   CUcontext previous;
   bool ok;
   if (!bytes || !size || slot >= d->exports->slots || size > 0xffffffffu) return -1;
   memset(&packet, 0, sizeof(packet));
   packet.payload = bytes; packet.payload_size = (unsigned long)size;
   packet.flags = CUVID_PKT_ENDOFPICTURE;
   d->submitting = slot; d->decoded = 0; d->parser_error = 0;
   if (!NV_OK(nvd.Push(d->context))) return -1;
   ok = NV_OK(nvd.Parse(d->parser, &packet)) && !d->parser_error;
   nvd.Pop(&previous);
   return ok && (!require_picture || d->decoded == 1) ? 0 : -1;
}

static int nvdec_hevc_decode(void *opaque, const rh265_video_params_t *params,
      const rh265_access_unit_t *au, const rh265_nal_t *slices, const rh265_hw_picture_t *picture)
{
   nvdec_session_t *d = (nvdec_session_t*)opaque;
   uint8_t *packet;
   size_t size = 0, at = 0;
   unsigned i;
   int result;
   (void)params;
   if (!au || !slices || !picture || au->num_slices > 64) return -1;
   for (i = 0; i < au->num_slices; i++)
   {
      if (!slices[i].data || slices[i].size < 2 || size > 0x7fffffffu - 4
            || slices[i].size > 0x7fffffffu - 4 - size) return -1;
      size += slices[i].size + 4;
   }
   if (size > d->input_capacity)
   {
      uint8_t *resized = (uint8_t*)realloc(d->input, size);
      if (!resized) return -1;
      d->input = resized; d->input_capacity = size;
   }
   packet = d->input;
   for (i = 0; i < au->num_slices; i++)
   {
      packet[at++] = 0; packet[at++] = 0; packet[at++] = 0; packet[at++] = 1;
      memcpy(packet + at, slices[i].data, slices[i].size); at += slices[i].size;
   }
   result = nvdec_packet(d, packet, size, picture->slot, true);
   return result;
}

static bool nvdec_hevc_open(void *user, const rh265_video *source,
      const rh265_video_params_t *params, unsigned slots, rh265_hw_ops_t *ops)
{
   nvdec_session_t *d;
   rh265_nal_t sets[3];
   uint8_t *packet;
   size_t size = 0, at = 0;
   unsigned i;
   (void)user;
   if (!params || !ops || params->width <= 0 || params->height <= 0
         || params->chroma_format_idc != 1
         || params->crop_left < 0 || params->crop_right < 0
         || params->crop_top < 0 || params->crop_bottom < 0
         || params->crop_left >= params->width || params->crop_top >= params->height
         || params->crop_right >= params->width - params->crop_left
         || params->crop_bottom >= params->height - params->crop_top
         || rh265_video_get_parameter_sets(source, params->pps_id, sets)) return false;
   d = nvdec_open(cudaVideoCodec_HEVC, params->width - params->crop_left - params->crop_right,
         params->height - params->crop_top - params->crop_bottom, params->width, params->height,
         params->crop_left, params->crop_top, params->bit_depth, slots);
   if (!d) return false;
   if (!nvdec_parser(d, cudaVideoCodec_HEVC)) goto fail;
   for (i = 0; i < 3; i++) size += sets[i].size + 4;
   packet = (uint8_t*)malloc(size);
   if (!packet) goto fail;
   for (i = 0; i < 3; i++)
   {
      packet[at++] = 0; packet[at++] = 0; packet[at++] = 0; packet[at++] = 1;
      memcpy(packet + at, sets[i].data, sets[i].size); at += sets[i].size;
   }
   i = nvdec_packet(d, packet, size, 0, false) == 0;
   free(packet);
   if (!i) goto fail;
   memset(ops, 0, sizeof(*ops));
   ops->decoder = d; ops->decode = nvdec_hevc_decode; ops->output = nvdec_output;
   return true;
fail:
   nvdec_close(d);
   return false;
}

static void nvdec_hevc_close(rh265_hw_ops_t *ops)
{
   if (!ops) return;
   nvdec_close(ops->decoder); memset(ops, 0, sizeof(*ops));
}


#ifdef HAVE_RVP9
static int nvdec_vp9_decode(void *opaque, const uint8_t *bytes, size_t size,
      const rvp9_hw_picture_t *picture)
{
   nvdec_session_t *d = (nvdec_session_t*)opaque;
   int result;
   if (!picture || picture->slot < 0 || picture->header.w != (int)d->width
         || picture->header.h != (int)d->height) return -1;
   result = nvdec_packet(d, bytes, size, (unsigned)picture->slot, !picture->header.show_existing_frame);
   if (!result)
      d->exports->yuv[picture->slot] = (picture->header.color_range ? IMAGE_YUV_FLAG_FULL_RANGE : 0)
         | (picture->header.color_space == 2 ? IMAGE_YUV_FLAG_BT709 : 0);
   return result;
}
static bool nvdec_vp9_open(void *user, const rvp9_hdr *header, unsigned slots, rvp9_hw_ops_t *ops)
{
   nvdec_session_t *d;
   (void)user;
   if (!header || !ops || (header->profile != 0 && header->profile != 2)) return false;
   d = nvdec_open(cudaVideoCodec_VP9, header->w, header->h, header->w, header->h, 0, 0, header->bit_depth, slots);
   if (!d) return false;
   if (!nvdec_parser(d, cudaVideoCodec_VP9)) { nvdec_close(d); return false; }
   memset(ops, 0, sizeof(*ops));
   ops->decoder = d; ops->decode = nvdec_vp9_decode; ops->output = nvdec_output;
   return true;
}
static void nvdec_vp9_close(rvp9_hw_ops_t *ops)
{
   if (ops) { nvdec_close(ops->decoder); memset(ops, 0, sizeof(*ops)); }
}
#endif
#ifdef HAVE_RAV1
static int nvdec_av1_decode(void *opaque, const uint8_t *bytes, size_t size,
      const rav1_sequence_t *sequence, const rav1_hw_picture_t *picture)
{
   nvdec_session_t *d = (nvdec_session_t*)opaque;
   int result;
   if (!sequence || !picture || picture->slot < 0) return -1;
   result = nvdec_packet(d, bytes, size, (unsigned)picture->slot, !picture->header.show_existing);
   if (!result)
      d->exports->yuv[picture->slot] = (sequence->color_range ? IMAGE_YUV_FLAG_FULL_RANGE : 0)
         | (sequence->matrix_coefficients == 1 ? IMAGE_YUV_FLAG_BT709 : 0);
   return result;
}
static int nvdec_av1_output(void *opaque, unsigned slot, const rav1_grain_t *grain, video_hw_frame_t *frame)
{
   (void)grain; /* NVDEC applies film grain during output mapping. */
   return nvdec_output(opaque, slot, frame);
}
static bool nvdec_av1_open(void *user, const rav1_sequence_t *sequence,
      const rav1_obu_t *obu, const video_color_metadata_t *color, unsigned slots, rav1_hw_ops_t *ops)
{
   nvdec_session_t *d;
   (void)user; (void)color;
   if (!sequence || !obu || !obu->data || !ops || sequence->profile || sequence->monochrome
         || !sequence->subsampling_x || !sequence->subsampling_y || sequence->enable_superres) return false;
   d = nvdec_open(cudaVideoCodec_AV1, sequence->max_width, sequence->max_height,
         sequence->max_width, sequence->max_height, 0, 0, sequence->bit_depth, slots);
   if (!d) return false;
   if (!nvdec_parser(d, cudaVideoCodec_AV1) || nvdec_packet(d, obu->data, obu->size, 0, false))
   { nvdec_close(d); return false; }
   memset(ops, 0, sizeof(*ops));
   ops->decoder = d; ops->decode = nvdec_av1_decode; ops->output = nvdec_av1_output;
   return true;
}
static void nvdec_av1_close(rav1_hw_ops_t *ops)
{
   if (ops) { nvdec_close(ops->decoder); memset(ops, 0, sizeof(*ops)); }
}
#endif

static void nvdec_withdraw(void)
{
   if (nvd.offered)
   {
      rh264_set_hw_backend(NULL);
      rh265_unset_hw_backend(&nvd.hevc);
#ifdef HAVE_RVP9
      rvp9_unset_hw_backend(&nvd.vp9);
#endif
#ifdef HAVE_RAV1
      rav1_unset_hw_backend(&nvd.av1);
#endif
      nvd.offered = false;
   }
   if (nvd.video) FreeLibrary(nvd.video);
   if (nvd.cuda) FreeLibrary(nvd.cuda);
   memset(&nvd, 0, sizeof(nvd));
}

bool d3d11_video_decode_select_nvdec(void)
{
   if (!d3d11_video_decode_nvdec_available(d3d11vd.adapter)) return false;
   d3d11_video_decode_disable();
   memset(&nvd.h264, 0, sizeof(nvd.h264));
   nvd.h264.open = nvdec_h264_open; nvd.h264.decode = nvdec_h264_decode;
   nvd.h264.output = nvdec_output; nvd.h264.close = nvdec_close;
   nvd.h264.api = VIDEO_HW_API_D3D11;
   nvd.hevc.open = nvdec_hevc_open; nvd.hevc.close = nvdec_hevc_close;
#ifdef HAVE_RVP9
   nvd.vp9.open = nvdec_vp9_open; nvd.vp9.close = nvdec_vp9_close;
   nvd.vp9.packet_decoder = true;
   rvp9_set_hw_backend(&nvd.vp9);
#endif
#ifdef HAVE_RAV1
   nvd.av1.open_config = nvdec_av1_open; nvd.av1.close = nvdec_av1_close;
   nvd.av1.packet_decoder = true;
   rav1_set_hw_backend(&nvd.av1);
#endif
   nvd.offered = true;
   rh264_set_hw_backend(&nvd.h264); rh265_set_hw_backend(&nvd.hevc);
   return true;
}
/* Cold GL admission: enumerate once, never select another GPU as fallback. */
bool d3d11_video_decode_nvdec_luid(const uint8_t luid[8], bool enable)
{
   typedef HRESULT (WINAPI *create_factory_t)(REFIID, void**);
   static const GUID iid_factory1 = {0x770aae78,0xf26f,0x4dba,{0xa8,0x29,0x25,0x3c,0x83,0xd1,0xb3,0x87}};
   HMODULE library = LoadLibraryA("dxgi.dll");
   IDXGIFactory1 *factory = NULL;
   create_factory_t create;
   unsigned i;
   bool ok = false;
   if (!library || !luid) { if (library) FreeLibrary(library); return false; }
   create = (create_factory_t)(void (*)(void))GetProcAddress(library, "CreateDXGIFactory1");
   if (create && SUCCEEDED(create(RETRO_GUID_REF(iid_factory1), (void**)&factory)))
   {
      for (i = 0; i < 32; i++)
      {
         IDXGIAdapter1 *adapter = NULL;
         DXGI_ADAPTER_DESC1 description;
         bool match;
         if (factory->lpVtbl->EnumAdapters1(factory, i, &adapter) != S_OK) break;
         match = SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &description))
            && !memcmp(&description.AdapterLuid, luid, 8);
         if (match)
         {
            ok = d3d11_video_decode_nvdec_available(adapter);
            if (ok && enable)
            {
               ok = d3d11_video_decode_init_packed_adapter_all(adapter,
                     IMAGE_PIXFMT_YUV8_FP16 | IMAGE_PIXFMT_YUV10_FP16);
               if (ok && !d3d11_video_decode_select_nvdec())
               { d3d11_video_decode_deinit(); ok = false; }
            }
         }
         adapter->lpVtbl->Release(adapter);
         if (match) break;
      }
      factory->lpVtbl->Release(factory);
   }
   FreeLibrary(library);
   return ok;
}

#endif
