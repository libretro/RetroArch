/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_spsc.h>
#include <formats/rac3.h>

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_CAPTURE)
#include "record_gpu_capture_d3d12.h"
#endif
#if (!defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_CAPTURE)) \
      && defined(_WIN32) && !defined(__WINRT__)
#include "shaders/capture_rgb.h"
#include "shaders/capture_hdr.h"
#endif
#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_WORKER)
#include "record_gpu_worker_d3d12.h"
#endif
#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_OUTPUT)
#include "record_gpu_output_d3d12.h"
#include "record_file_win32.h"
#endif
#if (!defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_OUTPUT)) \
      && defined(HAVE_D3D12) && defined(HAVE_MF_AUDIO) && defined(HAVE_RTMP) && defined(HAVE_RFLV)
#define RECORD_OUTPUT_STREAM
#include "record_stream_d3d12.h"
#endif
#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_SESSION)
#include "record_gpu_session_d3d12.h"
#endif
#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_DISPATCH)
#include "record_gpu_dispatch_d3d12.h"
#endif
#if (!defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_DISPATCH)) \
      && defined(_WIN32) && defined(HAVE_THREADS) && !defined(__WINRT__) && !defined(_XBOX)
#if defined(HAVE_D3D12) && defined(HAVE_MF_AUDIO) && defined(HAVE_RTMP) && defined(HAVE_RFLV) && defined(HAVE_CRYPTO)
#define RECORD_DISPATCH_STREAM
#include <net/net_rtmp_client.h>
#include <net/net_socket.h>
#include <crypto/kdf.h>
#endif
#include <windows.h>
#endif

#if (!defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_CAPTURE)) \
      && defined(_WIN32) && !defined(__WINRT__)
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <windows.h>
#include <d3d12.h>
#endif
/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define RECORD_GPU_D3D12_ONLY and a
 * RECORD_GPU_D3D12_WITH_<piece> per piece wanted, of CAPTURE, WORKER,
 * OUTPUT, SESSION, DISPATCH. */

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_CAPTURE)
#if defined(_WIN32) && !defined(__WINRT__)
typedef struct rgc_slot
{
   uint64_t value;
   ID3D12Resource *texture;
   ID3D12Resource *planes[2];
   ID3D12Resource *source;
   ID3D12Fence *source_fence;
   ID3D12CommandAllocator *allocator;
   ID3D12GraphicsCommandList *commands;
   bool hdr_direct;
} rgc_slot_t;

struct record_gpu_capture_d3d12
{
   uint64_t value;
   ID3D12Device *device;
   ID3D12CommandQueue *commands;
   ID3D12Fence *ready;
   ID3D12RootSignature *hdr_root;
   ID3D12PipelineState *hdr_pipeline;
   ID3D12DescriptorHeap *hdr_heap;
   ID3D12RootSignature *rgb_root;
   ID3D12PipelineState *rgb_pipeline;
   ID3D12DescriptorHeap *rgb_srv, *rgb_rtv;
   record_gpu_queue_t *queue;
   rgc_slot_t pool[RECORD_GPU_QUEUE_SLOTS];
   unsigned slots, width, height;
   unsigned srv_stride, rtv_stride;
   enum nvenc_d3d12_format format;
   DXGI_FORMAT dxgi;
   bool failed, unfenced, hdr, full_range, hdr_direct_capable;
};
#endif
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_WORKER)
struct record_gpu_worker_d3d12
{
   record_gpu_queue_t *queue;
   nvenc_d3d12_t *encoder;
   void *fence;
   record_gpu_frame_t frame;
   nvenc_d3d12_packet_t packet;
   uint32_t owned;
   bool pending, packet_ready, unlocked, input_end, eos, ended, started;
};
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_OUTPUT)
struct record_gpu_output_d3d12
{
   retro_spsc_t audio;
   uint64_t audio_pts;
#ifdef RECORD_OUTPUT_STREAM
   record_stream_d3d12_t *stream;
   record_stream_wait_t stream_wait;
#endif
   record_gpu_worker_d3d12_t *worker;
   record_mux_mp4_t *mux;
   record_file_win32_t *file;
   rac3_encoder_t *encoder;
   int16_t *samples;
   float *pcm;
   uint8_t *packet;
   size_t frame_bytes, fifo_bytes;
   unsigned rate, channels, staged;
   retro_atomic_int_t audio_closed, failed;
   bool writing, video_end, audio_end, audio_turn, ended;
};
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_SESSION)
enum record_gpu_session_stage
{
   RGS_RUNNING, RGS_OUTPUT, RGS_VIDEO, RGS_ENCODER, RGS_ABANDON, RGS_RETIRED
};
struct record_gpu_session_d3d12
{
   record_gpu_capture_d3d12_t *capture;
   nvenc_d3d12_t *encoder;
   record_gpu_worker_d3d12_t *worker;
   record_gpu_output_d3d12_t *output;
   retro_atomic_int_t video_closed, audio_closed, cancelled, error, file_error;
   enum record_gpu_session_stage stage;
};
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_DISPATCH)
#if defined(_WIN32) && defined(HAVE_THREADS) && !defined(__WINRT__) && !defined(_XBOX)
struct record_gpu_dispatch_d3d12
{
   nvenc_d3d12_config_t encoder;
   record_gpu_output_config_t output;
   record_gpu_capture_d3d12_t *capture;
   record_gpu_session_d3d12_t *session;
   char *path;
   HANDLE wake, thread;
#ifdef RECORD_DISPATCH_STREAM
   net_rtmp_client_t *client;
   net_rtmp_client_view_t connect_view;
   WSAEVENT network_event;
   long network_mask;
   int network_fd;
   DWORD network_started;
   unsigned network_phase;
   uint8_t random[1528];
   bool streaming, legacy, bootstrapping;
#endif
   retro_atomic_int_t epoch, state, cancelled, video_closed, audio_closed;
   retro_atomic_int_t error, file_error, system_error;
   int completion;
   bool owns_capture;
};
#endif
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_DISPATCH)
#if defined(_WIN32) && defined(HAVE_THREADS) && !defined(__WINRT__) && !defined(_XBOX)
#ifdef RECORD_DISPATCH_STREAM
struct record_dispatch_resolve
{
   void (*work)(void*);
   void *job;
   HANDLE wake;
};
#endif
#endif
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_CAPTURE)
#if defined(_WIN32) && !defined(__WINRT__)

static void rgc_source_release(rgc_slot_t *s)
{
   if (s->source) ID3D12Resource_Release(s->source);
   if (s->source_fence) ID3D12Fence_Release(s->source_fence);
   s->source = NULL;
   s->source_fence = NULL;
}

static bool rgc_reap(record_gpu_capture_d3d12_t *c, uint64_t completed)
{
   unsigned i;
   bool retired = true;
   for (i = 0; i < c->slots; i++)
   {
      rgc_slot_t *s = &c->pool[i];
      if (!s->source)
         continue;
      if (completed >= s->value
            && (!c->unfenced || s->value < c->value || completed == UINT64_MAX))
         rgc_source_release(s);
      else
         retired = false;
   }
   return retired;
}

bool record_gpu_capture_d3d12_reap(record_gpu_capture_d3d12_t *c)
{
   uint64_t completed;
   if (!c)
      return true;
   completed = ID3D12Fence_GetCompletedValue(c->ready);
   if (completed == UINT64_MAX
         && SUCCEEDED(ID3D12Device_GetDeviceRemovedReason(c->device)))
      return false;
   return rgc_reap(c, completed);
}

static void rgc_destroy(record_gpu_capture_d3d12_t *c)
{
   unsigned i;
   for (i = 0; i < c->slots; i++)
   {
      rgc_source_release(&c->pool[i]);
      if (c->pool[i].planes[0]) ID3D12Resource_Release(c->pool[i].planes[0]);
      if (c->pool[i].planes[1]) ID3D12Resource_Release(c->pool[i].planes[1]);
      if (c->pool[i].commands) ID3D12GraphicsCommandList_Release(c->pool[i].commands);
      if (c->pool[i].allocator) ID3D12CommandAllocator_Release(c->pool[i].allocator);
      if (c->pool[i].texture) ID3D12Resource_Release(c->pool[i].texture);
   }
   if (c->ready) ID3D12Fence_Release(c->ready);
   if (c->hdr_pipeline) ID3D12PipelineState_Release(c->hdr_pipeline);
   if (c->hdr_root) ID3D12RootSignature_Release(c->hdr_root);
   if (c->hdr_heap) ID3D12DescriptorHeap_Release(c->hdr_heap);
   if (c->rgb_pipeline) ID3D12PipelineState_Release(c->rgb_pipeline);
   if (c->rgb_root) ID3D12RootSignature_Release(c->rgb_root);
   if (c->rgb_srv) ID3D12DescriptorHeap_Release(c->rgb_srv);
   if (c->rgb_rtv) ID3D12DescriptorHeap_Release(c->rgb_rtv);
   if (c->commands) ID3D12CommandQueue_Release(c->commands);
   if (c->device) ID3D12Device_Release(c->device);
   free(c);
}

static bool rgc_rgb_new(record_gpu_capture_d3d12_t *c)
{
   D3D12_ROOT_SIGNATURE_DESC root;
   D3D12_ROOT_PARAMETER params[2];
   D3D12_DESCRIPTOR_RANGE range;
   D3D12_STATIC_SAMPLER_DESC sampler;
   D3D12_DESCRIPTOR_HEAP_DESC heap;
   D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline;
   ID3DBlob *blob = NULL;
   HRESULT result;
   memset(&root, 0, sizeof(root)); memset(params, 0, sizeof(params));
   memset(&range, 0, sizeof(range)); memset(&sampler, 0, sizeof(sampler));
   range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; range.NumDescriptors = 1;
   params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].Constants.Num32BitValues = 4;
   params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
   params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[1].DescriptorTable.NumDescriptorRanges = 1;
   params[1].DescriptorTable.pDescriptorRanges = &range;
   params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
   sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
   sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
   sampler.MaxAnisotropy = 1;
   sampler.MaxLOD = D3D12_FLOAT32_MAX;
   sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
   root.NumParameters = 2; root.pParameters = params;
   root.NumStaticSamplers = 1; root.pStaticSamplers = &sampler;
   result = D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL);
   if (FAILED(result))
      return false;
   result = ID3D12Device_CreateRootSignature(c->device, 0,
         blob->lpVtbl->GetBufferPointer(blob), blob->lpVtbl->GetBufferSize(blob),
         &IID_ID3D12RootSignature, (void**)&c->rgb_root);
   blob->lpVtbl->Release(blob);
   if (FAILED(result))
      return false;
   memset(&heap, 0, sizeof(heap));
   heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
   heap.NumDescriptors = c->slots; heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   if (FAILED(ID3D12Device_CreateDescriptorHeap(c->device, &heap,
            &IID_ID3D12DescriptorHeap, (void**)&c->rgb_srv)))
      return false;
   heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
   if (FAILED(ID3D12Device_CreateDescriptorHeap(c->device, &heap,
            &IID_ID3D12DescriptorHeap, (void**)&c->rgb_rtv)))
      return false;
   c->srv_stride = ID3D12Device_GetDescriptorHandleIncrementSize(c->device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   c->rtv_stride = ID3D12Device_GetDescriptorHandleIncrementSize(c->device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
   memset(&pipeline, 0, sizeof(pipeline));
   pipeline.pRootSignature = c->rgb_root;
   pipeline.VS.pShaderBytecode = rgc_vs; pipeline.VS.BytecodeLength = sizeof(rgc_vs);
   pipeline.PS.pShaderBytecode = rgc_ps; pipeline.PS.BytecodeLength = sizeof(rgc_ps);
   pipeline.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
   pipeline.BlendState.RenderTarget[0].SrcBlend = pipeline.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
   pipeline.BlendState.RenderTarget[0].DestBlend = pipeline.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
   pipeline.BlendState.RenderTarget[0].BlendOp = pipeline.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
   pipeline.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
   pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
   pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
   pipeline.RasterizerState.DepthClipEnable = TRUE;
   pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
   pipeline.DepthStencilState.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
   pipeline.DepthStencilState.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
   pipeline.DepthStencilState.FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
   pipeline.DepthStencilState.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
   pipeline.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
   pipeline.DepthStencilState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
   pipeline.DepthStencilState.BackFace = pipeline.DepthStencilState.FrontFace;
   pipeline.SampleMask = UINT_MAX;
   pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   pipeline.NumRenderTargets = 1; pipeline.RTVFormats[0] = c->dxgi;
   pipeline.SampleDesc.Count = 1;
   return SUCCEEDED(ID3D12Device_CreateGraphicsPipelineState(c->device, &pipeline,
            &IID_ID3D12PipelineState, (void**)&c->rgb_pipeline));
}

static bool rgc_hdr_new(record_gpu_capture_d3d12_t *c)
{
   D3D12_ROOT_SIGNATURE_DESC root;
   D3D12_ROOT_PARAMETER params[2];
   D3D12_DESCRIPTOR_RANGE ranges[2];
   D3D12_DESCRIPTOR_HEAP_DESC heap;
   D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline;
   D3D12_FEATURE_DATA_FORMAT_SUPPORT support;
   ID3DBlob *blob = NULL;
   HRESULT result;
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      memset(&support, 0, sizeof(support));
      support.Format = i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM;
      if (FAILED(ID3D12Device_CheckFeatureSupport(c->device, D3D12_FEATURE_FORMAT_SUPPORT,
                  &support, sizeof(support)))
            || !(support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE))
         return false;
   }
   support.Format = DXGI_FORMAT_P010;
   c->hdr_direct_capable = SUCCEEDED(ID3D12Device_CheckFeatureSupport(c->device,
            D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
      && (support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW)
      && (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE);
   memset(&root, 0, sizeof(root)); memset(params, 0, sizeof(params));
   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[0].NumDescriptors = 1;
   ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[1].NumDescriptors = 2;
   ranges[1].OffsetInDescriptorsFromTableStart = 1;
   params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].Constants.Num32BitValues = 6;
   params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[1].DescriptorTable.NumDescriptorRanges = 2;
   params[1].DescriptorTable.pDescriptorRanges = ranges;
   root.NumParameters = 2; root.pParameters = params;
   result = D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL);
   if (FAILED(result)) return false;
   result = ID3D12Device_CreateRootSignature(c->device, 0,
         blob->lpVtbl->GetBufferPointer(blob), blob->lpVtbl->GetBufferSize(blob),
         &IID_ID3D12RootSignature, (void**)&c->hdr_root);
   blob->lpVtbl->Release(blob);
   if (FAILED(result)) return false;
   memset(&heap, 0, sizeof(heap));
   heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
   heap.NumDescriptors = c->slots * 3;
   heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   if (FAILED(ID3D12Device_CreateDescriptorHeap(c->device, &heap,
               &IID_ID3D12DescriptorHeap, (void**)&c->hdr_heap)))
      return false;
   c->srv_stride = ID3D12Device_GetDescriptorHandleIncrementSize(c->device, heap.Type);
   memset(&pipeline, 0, sizeof(pipeline));
   pipeline.pRootSignature = c->hdr_root;
   pipeline.CS.pShaderBytecode = rgh_cs; pipeline.CS.BytecodeLength = sizeof(rgh_cs);
   return SUCCEEDED(ID3D12Device_CreateComputePipelineState(c->device, &pipeline,
            &IID_ID3D12PipelineState, (void**)&c->hdr_pipeline));
}

record_gpu_capture_d3d12_t *record_gpu_capture_d3d12_new(
      const nvenc_d3d12_config_t *config, void *command_queue)
{
   static const DXGI_FORMAT formats[] = {DXGI_FORMAT_R8G8B8A8_UNORM,
      DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_NV12, DXGI_FORMAT_P010};
   record_gpu_capture_d3d12_t *c;
   ID3D12Device *device = NULL;
   D3D12_HEAP_PROPERTIES heap;
   D3D12_RESOURCE_DESC desc;
   D3D12_COMMAND_QUEUE_DESC qdesc;
   D3D12_COMMAND_QUEUE_DESC *(STDMETHODCALLTYPE *get_desc)(ID3D12CommandQueue*, D3D12_COMMAND_QUEUE_DESC*);
   unsigned i;
   if (!config || !config->device || !command_queue
         || config->slots < 4 || config->slots > RECORD_GPU_QUEUE_SLOTS
         || !config->width || !config->height || ((config->width | config->height) & 1)
         || config->width > 16384 || config->height > 16384
         || (unsigned)config->format > NVENC_D3D12_P010)
      return NULL;
   memcpy(&get_desc, &((ID3D12CommandQueue*)command_queue)->lpVtbl->GetDesc, sizeof(get_desc));
   get_desc((ID3D12CommandQueue*)command_queue, &qdesc);
   if (qdesc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT
         || FAILED(ID3D12CommandQueue_GetDevice((ID3D12CommandQueue*)command_queue,
            &IID_ID3D12Device, (void**)&device)))
      return NULL;
   ID3D12Device_Release(device);
   if (device != config->device)
      return NULL;
   c = (record_gpu_capture_d3d12_t*)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   c->device = device; ID3D12Device_AddRef(device);
   c->commands = (ID3D12CommandQueue*)command_queue;
   ID3D12CommandQueue_AddRef(c->commands);
   c->slots = config->slots; c->width = config->width; c->height = config->height;
   c->format = config->format; c->dxgi = formats[config->format];
   c->hdr = config->format == NVENC_D3D12_P010 && config->color == NVENC_D3D12_COLOR_BT2020_PQ;
   c->full_range = config->full_range;
   if (c->hdr && !rgc_hdr_new(c))
      goto fail;
   c->queue = record_gpu_queue_new(c->slots);
   if (!c->queue || FAILED(ID3D12Device_CreateFence(device, 0,
            D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void**)&c->ready)))
      goto fail;
   memset(&heap, 0, sizeof(heap)); heap.Type = D3D12_HEAP_TYPE_DEFAULT;
   memset(&desc, 0, sizeof(desc));
   desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   desc.Width = c->width; desc.Height = c->height; desc.Format = c->dxgi;
   desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
   if (c->format == NVENC_D3D12_BGRA8)
   {
      if (!rgc_rgb_new(c))
         goto fail;
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   }
   for (i = 0; i < c->slots; i++)
   {
      rgc_slot_t *s = &c->pool[i];
      D3D12_RESOURCE_DESC output = desc;
      unsigned plane;
      output.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      s->hdr_direct = c->hdr_direct_capable
         && SUCCEEDED(ID3D12Device_CreateCommittedResource(device, &heap,
               D3D12_HEAP_FLAG_NONE, &output, D3D12_RESOURCE_STATE_COMMON,
               NULL, &IID_ID3D12Resource, (void**)&s->texture));
      if (!s->hdr_direct && FAILED(ID3D12Device_CreateCommittedResource(device, &heap,
               D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
               NULL, &IID_ID3D12Resource, (void**)&s->texture)))
         goto fail;
      for (plane = 0; c->hdr && !s->hdr_direct && plane < 2; plane++)
      {
         D3D12_RESOURCE_DESC planar = desc;
         planar.Format = plane ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM;
         planar.Width >>= plane; planar.Height >>= plane;
         planar.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
         if (FAILED(ID3D12Device_CreateCommittedResource(device, &heap,
                     D3D12_HEAP_FLAG_NONE, &planar, D3D12_RESOURCE_STATE_COMMON,
                     NULL, &IID_ID3D12Resource, (void**)&s->planes[plane])))
            goto fail;
      }
      if (FAILED(ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
               &IID_ID3D12CommandAllocator, (void**)&s->allocator))
            || FAILED(ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
               s->allocator, NULL, &IID_ID3D12GraphicsCommandList, (void**)&s->commands))
            || FAILED(ID3D12GraphicsCommandList_Close(s->commands)))
         goto fail;
   }
   return c;
fail:
   record_gpu_queue_free(c->queue);
   rgc_destroy(c);
   return NULL;
}

bool record_gpu_capture_d3d12_bind(record_gpu_capture_d3d12_t *c, nvenc_d3d12_config_t *config)
{
   unsigned i;
   if (!c || !config || (c->hdr && (config->color != NVENC_D3D12_COLOR_BT2020_PQ
               || config->full_range != c->full_range)))
      return false;
   config->device = c->device; config->slots = c->slots;
   config->width = c->width; config->height = c->height; config->format = c->format;
   for (i = 0; i < NVENC_D3D12_SLOTS; i++)
      config->textures[i] = i < c->slots ? c->pool[i].texture : NULL;
   return true;
}

record_gpu_queue_t *record_gpu_capture_d3d12_queue(record_gpu_capture_d3d12_t *c)
{
   return c ? c->queue : NULL;
}

void *record_gpu_capture_d3d12_fence(record_gpu_capture_d3d12_t *c)
{
   return c ? c->ready : NULL;
}

static int rgc_fail(record_gpu_capture_d3d12_t *c)
{
   c->failed = true;
   record_gpu_queue_cancel(c->queue);
   record_gpu_queue_finish(c->queue);
   return RECORD_GPU_QUEUE_ERROR;
}

static void rgc_rgb_draw(record_gpu_capture_d3d12_t *c, rgc_slot_t *s,
      unsigned index, ID3D12Resource *source, const D3D12_RESOURCE_DESC *desc,
      unsigned x, unsigned y)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC srv;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_srv, rtv;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_srv;
   D3D12_VIEWPORT viewport;
   D3D12_RECT scissor;
   float crop[4];
   /* Descriptor-handle getters have COM's explicit return buffer ABI. */
   D3D12_CPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *get_cpu)(ID3D12DescriptorHeap*, D3D12_CPU_DESCRIPTOR_HANDLE*);
   D3D12_GPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *get_gpu)(ID3D12DescriptorHeap*, D3D12_GPU_DESCRIPTOR_HANDLE*);
   memcpy(&get_cpu, &c->rgb_srv->lpVtbl->GetCPUDescriptorHandleForHeapStart, sizeof(get_cpu));
   get_cpu(c->rgb_srv, &cpu_srv);
   memcpy(&get_gpu, &c->rgb_srv->lpVtbl->GetGPUDescriptorHandleForHeapStart, sizeof(get_gpu));
   get_gpu(c->rgb_srv, &gpu_srv);
   memcpy(&get_cpu, &c->rgb_rtv->lpVtbl->GetCPUDescriptorHandleForHeapStart, sizeof(get_cpu));
   get_cpu(c->rgb_rtv, &rtv);
   cpu_srv.ptr += index * c->srv_stride;
   gpu_srv.ptr += index * c->srv_stride;
   rtv.ptr += index * c->rtv_stride;
   memset(&srv, 0, sizeof(srv));
   srv.Format = desc->Format; srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
   srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   srv.Texture2D.MipLevels = 1;
   ID3D12Device_CreateShaderResourceView(c->device, source, &srv, cpu_srv);
   ID3D12Device_CreateRenderTargetView(c->device, s->texture, NULL, rtv);
   viewport.TopLeftX = viewport.TopLeftY = viewport.MinDepth = 0;
   viewport.Width = (float)c->width; viewport.Height = (float)c->height; viewport.MaxDepth = 1;
   scissor.left = scissor.top = 0; scissor.right = c->width; scissor.bottom = c->height;
   crop[0] = x / (float)desc->Width; crop[1] = y / (float)desc->Height;
   crop[2] = c->width / (float)desc->Width; crop[3] = c->height / (float)desc->Height;
   ID3D12GraphicsCommandList_SetPipelineState(s->commands, c->rgb_pipeline);
   ID3D12GraphicsCommandList_SetGraphicsRootSignature(s->commands, c->rgb_root);
   ID3D12GraphicsCommandList_SetDescriptorHeaps(s->commands, 1, &c->rgb_srv);
   ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(s->commands, 0, 4, crop, 0);
   ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(s->commands, 1, gpu_srv);
   ID3D12GraphicsCommandList_RSSetViewports(s->commands, 1, &viewport);
   ID3D12GraphicsCommandList_RSSetScissorRects(s->commands, 1, &scissor);
   ID3D12GraphicsCommandList_OMSetRenderTargets(s->commands, 1, &rtv, FALSE, NULL);
   ID3D12GraphicsCommandList_IASetPrimitiveTopology(s->commands, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   ID3D12GraphicsCommandList_DrawInstanced(s->commands, 3, 1, 0, 0);
}

static void rgc_hdr_dispatch(record_gpu_capture_d3d12_t *c, rgc_slot_t *s,
      unsigned index, ID3D12Resource *source, DXGI_FORMAT format, unsigned x, unsigned y)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC srv;
   D3D12_UNORDERED_ACCESS_VIEW_DESC uav;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
   D3D12_RESOURCE_BARRIER barriers[2];
   unsigned constants[6], i;
   D3D12_CPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *get_cpu)(ID3D12DescriptorHeap*, D3D12_CPU_DESCRIPTOR_HANDLE*);
   D3D12_GPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *get_gpu)(ID3D12DescriptorHeap*, D3D12_GPU_DESCRIPTOR_HANDLE*);
   memcpy(&get_cpu, &c->hdr_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart, sizeof(get_cpu));
   get_cpu(c->hdr_heap, &cpu);
   memcpy(&get_gpu, &c->hdr_heap->lpVtbl->GetGPUDescriptorHandleForHeapStart, sizeof(get_gpu));
   get_gpu(c->hdr_heap, &gpu);
   cpu.ptr += index * 3 * c->srv_stride; gpu.ptr += index * 3 * c->srv_stride;
   memset(&srv, 0, sizeof(srv));
   srv.Format = format; srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
   srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   srv.Texture2D.MipLevels = 1;
   ID3D12Device_CreateShaderResourceView(c->device, source, &srv, cpu);
   memset(barriers, 0, sizeof(barriers));
   for (i = 0; i < 2; i++)
   {
      cpu.ptr += c->srv_stride;
      memset(&uav, 0, sizeof(uav));
      uav.Format = i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM;
      uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      uav.Texture2D.PlaneSlice = s->hdr_direct ? i : 0;
      ID3D12Device_CreateUnorderedAccessView(c->device,
            s->hdr_direct ? s->texture : s->planes[i], NULL, &uav, cpu);
      if (!s->hdr_direct)
      {
         barriers[i].Transition.pResource = s->planes[i];
         barriers[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
         barriers[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
         barriers[i].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      }
   }
   if (!s->hdr_direct)
      ID3D12GraphicsCommandList_ResourceBarrier(s->commands, 2, barriers);
   constants[0] = x; constants[1] = y; constants[2] = c->width; constants[3] = c->height;
   constants[4] = format == DXGI_FORMAT_R16G16B16A16_FLOAT; constants[5] = c->full_range;
   ID3D12GraphicsCommandList_SetPipelineState(s->commands, c->hdr_pipeline);
   ID3D12GraphicsCommandList_SetComputeRootSignature(s->commands, c->hdr_root);
   ID3D12GraphicsCommandList_SetDescriptorHeaps(s->commands, 1, &c->hdr_heap);
   ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(s->commands, 0, 6, constants, 0);
   ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(s->commands, 1, gpu);
   ID3D12GraphicsCommandList_Dispatch(s->commands, (c->width + 15) / 16, (c->height + 15) / 16, 1);
   if (s->hdr_direct)
      return;
   for (i = 0; i < 2; i++)
   {
      barriers[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      barriers[i].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
   }
   ID3D12GraphicsCommandList_ResourceBarrier(s->commands, 2, barriers);
   for (i = 0; i < 2; i++)
   {
      D3D12_TEXTURE_COPY_LOCATION from, to;
      memset(&from, 0, sizeof(from)); memset(&to, 0, sizeof(to));
      from.pResource = s->planes[i]; to.pResource = s->texture;
      from.Type = to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      to.SubresourceIndex = i;
      ID3D12GraphicsCommandList_CopyTextureRegion(s->commands, &to, 0, 0, 0, &from, NULL);
      barriers[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
      barriers[i].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
   }
   ID3D12GraphicsCommandList_ResourceBarrier(s->commands, 2, barriers);
}

int record_gpu_capture_d3d12_push(record_gpu_capture_d3d12_t *c,
      void *source, unsigned source_state, unsigned x, unsigned y,
      void *source_fence, uint64_t source_value,
      uint64_t timestamp, uint64_t duration, bool keyframe, uint64_t *ready_value)
{
   D3D12_RESOURCE_DESC desc;
   D3D12_RESOURCE_DESC *(STDMETHODCALLTYPE *get_desc)(ID3D12Resource*, D3D12_RESOURCE_DESC*);
   D3D12_RESOURCE_BARRIER barriers[2];
   ID3D12Device *device = NULL;
   ID3D12Resource *input = (ID3D12Resource*)source;
   record_gpu_frame_t frame;
   rgc_slot_t *s;
   unsigned i, count = 0;
   bool convert, hdr;
   D3D12_RESOURCE_STATES input_state, output_state;
   uint64_t completed;
   int result;
   if (ready_value)
      *ready_value = 0;
   if (!c || !source || !duration || c->failed || (!source_fence && source_value)
         || c->value >= UINT64_MAX - 1)
      return RECORD_GPU_QUEUE_ERROR;
   for (i = 0; i < c->slots; i++)
      if (source == c->pool[i].texture)
         return RECORD_GPU_QUEUE_ERROR;
   memcpy(&get_desc, &input->lpVtbl->GetDesc, sizeof(get_desc));
   get_desc(input, &desc);
   hdr = c->hdr && (desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM
         || desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
   convert = c->format == NVENC_D3D12_BGRA8 && desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
   if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || (!convert && !hdr && desc.Format != c->dxgi)
         || ((convert || hdr) && (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
         || desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1
         || desc.Width < c->width || x > desc.Width - c->width
         || desc.Height < c->height || y > desc.Height - c->height
         || (!hdr && c->format >= NVENC_D3D12_NV12
            && (x || y || desc.Width != c->width || desc.Height != c->height)))
      return RECORD_GPU_QUEUE_ERROR;
   if (FAILED(ID3D12Resource_GetDevice(input, &IID_ID3D12Device, (void**)&device)))
      return RECORD_GPU_QUEUE_ERROR;
   ID3D12Device_Release(device);
   if (device != c->device)
      return RECORD_GPU_QUEUE_ERROR;
   if (source_fence)
   {
      if (FAILED(ID3D12Fence_GetDevice((ID3D12Fence*)source_fence,
               &IID_ID3D12Device, (void**)&device)))
         return RECORD_GPU_QUEUE_ERROR;
      ID3D12Device_Release(device);
      if (device != c->device || source_fence == c->ready)
         return RECORD_GPU_QUEUE_ERROR;
   }
   result = record_gpu_queue_acquire(c->queue, &frame.slot);
   if (result != RECORD_GPU_QUEUE_OK)
      return result;
   s = &c->pool[frame.slot];
   completed = ID3D12Fence_GetCompletedValue(c->ready);
   if (completed == UINT64_MAX)
      return rgc_fail(c);
   if (completed < s->value)
   {
      record_gpu_queue_cancel(c->queue);
      return RECORD_GPU_QUEUE_BUSY;
   }
   if (FAILED(ID3D12CommandAllocator_Reset(s->allocator))
         || FAILED(ID3D12GraphicsCommandList_Reset(s->commands, s->allocator, NULL)))
      return rgc_fail(c);
   memset(barriers, 0, sizeof(barriers));
   input_state = hdr ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
      : (convert ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_SOURCE);
   output_state = hdr && s->hdr_direct ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
      : (convert ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COPY_DEST);
   if (source_state != (unsigned)input_state)
   {
      barriers[count].Transition.pResource = input;
      barriers[count].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      barriers[count].Transition.StateBefore = (D3D12_RESOURCE_STATES)source_state;
      barriers[count++].Transition.StateAfter = input_state;
   }
   barriers[count].Transition.pResource = s->texture;
   barriers[count].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   barriers[count].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
   barriers[count++].Transition.StateAfter = output_state;
   ID3D12GraphicsCommandList_ResourceBarrier(s->commands, count, barriers);
   if (hdr)
      rgc_hdr_dispatch(c, s, frame.slot, input, desc.Format, x, y);
   else if (convert)
      rgc_rgb_draw(c, s, frame.slot, input, &desc, x, y);
   else if (!x && !y && desc.Width == c->width && desc.Height == c->height)
      ID3D12GraphicsCommandList_CopyResource(s->commands, s->texture, input);
   else
   {
      D3D12_TEXTURE_COPY_LOCATION from, to;
      D3D12_BOX box;
      memset(&from, 0, sizeof(from)); memset(&to, 0, sizeof(to));
      from.pResource = input; to.pResource = s->texture;
      from.Type = to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      box.left = x; box.top = y; box.front = 0;
      box.right = x + c->width; box.bottom = y + c->height; box.back = 1;
      ID3D12GraphicsCommandList_CopyTextureRegion(s->commands, &to, 0, 0, 0, &from, &box);
   }
   for (i = 0; i < count; i++)
   {
      D3D12_RESOURCE_STATES state = barriers[i].Transition.StateBefore;
      barriers[i].Transition.StateBefore = barriers[i].Transition.StateAfter;
      barriers[i].Transition.StateAfter = state;
   }
   ID3D12GraphicsCommandList_ResourceBarrier(s->commands, count, barriers);
   if (FAILED(ID3D12GraphicsCommandList_Close(s->commands)))
      return rgc_fail(c);
   if (source_fence && FAILED(ID3D12CommandQueue_Wait(c->commands,
            (ID3D12Fence*)source_fence, source_value)))
      return rgc_fail(c);
   ID3D12Resource_AddRef(input);
   if (source_fence) ID3D12Fence_AddRef((ID3D12Fence*)source_fence);
   rgc_reap(c, completed);
   s->source = input;
   s->source_fence = (ID3D12Fence*)source_fence;
   {
      ID3D12CommandList *list = (ID3D12CommandList*)s->commands;
      ID3D12CommandQueue_ExecuteCommandLists(c->commands, 1, &list);
   }
   s->value = ++c->value;
   if (ready_value)
      *ready_value = c->value;
   if (FAILED(ID3D12CommandQueue_Signal(c->commands, c->ready, c->value)))
   {
      c->unfenced = true;
      return rgc_fail(c);
   }
   frame.timestamp = timestamp; frame.duration = duration;
   frame.ready_value = c->value; frame.keyframe = keyframe;
   if (!record_gpu_queue_submit(c->queue, &frame))
      return rgc_fail(c);
   return RECORD_GPU_QUEUE_OK;
}

bool record_gpu_capture_d3d12_finish(record_gpu_capture_d3d12_t *c)
{
   return c && record_gpu_queue_finish(c->queue);
}

bool record_gpu_capture_d3d12_free(record_gpu_capture_d3d12_t *c)
{
   if (!c)
      return true;
   if (SUCCEEDED(ID3D12Device_GetDeviceRemovedReason(c->device)))
   {
      if (c->unfenced)
      {
         if (FAILED(ID3D12CommandQueue_Signal(c->commands, c->ready, c->value)))
            return false;
         c->unfenced = false;
      }
      if (ID3D12Fence_GetCompletedValue(c->ready) < c->value)
         return false;
   }
   if (!record_gpu_queue_free(c->queue))
      return false;
   rgc_destroy(c);
   return true;
}
#else
record_gpu_capture_d3d12_t *record_gpu_capture_d3d12_new(
      const nvenc_d3d12_config_t *config, void *commands)
{ (void)config; (void)commands; return NULL; }
bool record_gpu_capture_d3d12_bind(record_gpu_capture_d3d12_t *c, nvenc_d3d12_config_t *config)
{ (void)c; (void)config; return false; }
record_gpu_queue_t *record_gpu_capture_d3d12_queue(record_gpu_capture_d3d12_t *c)
{ (void)c; return NULL; }
void *record_gpu_capture_d3d12_fence(record_gpu_capture_d3d12_t *c)
{ (void)c; return NULL; }
int record_gpu_capture_d3d12_push(record_gpu_capture_d3d12_t *c,
      void *source, unsigned state, unsigned x, unsigned y,
      void *fence, uint64_t value, uint64_t timestamp, uint64_t duration, bool keyframe, uint64_t *ready_value)
{
   (void)c; (void)source; (void)state; (void)x; (void)y;
   (void)fence; (void)value; (void)timestamp; (void)duration; (void)keyframe;
   if (ready_value) *ready_value = 0;
   return RECORD_GPU_QUEUE_ERROR;
}
bool record_gpu_capture_d3d12_finish(record_gpu_capture_d3d12_t *c)
{ (void)c; return false; }
bool record_gpu_capture_d3d12_reap(record_gpu_capture_d3d12_t *c)
{ return c == NULL; }
bool record_gpu_capture_d3d12_free(record_gpu_capture_d3d12_t *c)
{ return c == NULL; }
#endif
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_WORKER)

record_gpu_worker_d3d12_t *record_gpu_worker_d3d12_new(
      record_gpu_queue_t *queue, nvenc_d3d12_t *encoder, void *ready_fence)
{
   record_gpu_worker_d3d12_t *w;
   if (!queue || !encoder)
      return NULL;
   w = (record_gpu_worker_d3d12_t*)calloc(1, sizeof(*w));
   if (w)
   {
      w->queue = queue;
      w->encoder = encoder;
      w->fence = ready_fence;
   }
   return w;
}

int record_gpu_worker_d3d12_step(record_gpu_worker_d3d12_t *w,
      nvenc_d3d12_packet_t *packet)
{
   int result;
   bool progress = false;
   if (!w || !packet || !w->encoder)
      return RECORD_GPU_WORKER_ERROR;
   if (w->ended)
      return RECORD_GPU_WORKER_END;
   if (w->packet_ready)
   {
      if (w->unlocked)
         return RECORD_GPU_WORKER_ERROR;
      *packet = w->packet;
      return RECORD_GPU_WORKER_PACKET;
   }
   result = nvenc_d3d12_poll(w->encoder, &w->packet);
   if (result == NVENC_D3D12_ERROR)
      return RECORD_GPU_WORKER_ERROR;
   if (result == NVENC_D3D12_OK)
   {
      if (w->packet.slot >= RECORD_GPU_QUEUE_SLOTS
            || !(w->owned & ((uint32_t)1 << w->packet.slot)))
         return RECORD_GPU_WORKER_ERROR;
      w->packet_ready = true;
      *packet = w->packet;
      return RECORD_GPU_WORKER_PACKET;
   }
   if (result == NVENC_D3D12_END)
   {
      if (!w->eos || !w->input_end || w->owned || w->pending)
         return RECORD_GPU_WORKER_ERROR;
      w->ended = true;
      return RECORD_GPU_WORKER_END;
   }
   if (!w->pending && !w->input_end)
   {
      result = record_gpu_queue_take(w->queue, &w->frame);
      if (result == RECORD_GPU_QUEUE_ERROR)
         return RECORD_GPU_WORKER_ERROR;
      if (result == RECORD_GPU_QUEUE_OK)
      {
         w->started = w->pending = true;
         w->owned |= (uint32_t)1 << w->frame.slot;
         progress = true;
      }
      else if (result == RECORD_GPU_QUEUE_END)
      {
         w->input_end = true;
         progress = true;
      }
   }
   if (w->pending)
   {
      result = nvenc_d3d12_submit(w->encoder, w->frame.slot,
            w->frame.timestamp, w->frame.duration, w->fence,
            w->frame.ready_value, w->frame.keyframe);
      if (result == NVENC_D3D12_ERROR)
         return RECORD_GPU_WORKER_ERROR;
      if (result == NVENC_D3D12_OK)
      {
         w->pending = false;
         progress = true;
      }
   }
   if (w->input_end && !w->eos)
   {
      result = nvenc_d3d12_finish(w->encoder);
      if (result == NVENC_D3D12_ERROR)
         return RECORD_GPU_WORKER_ERROR;
      if (result == NVENC_D3D12_OK)
      {
         w->eos = true;
         progress = true;
      }
   }
   return progress ? RECORD_GPU_WORKER_PROGRESS : RECORD_GPU_WORKER_BUSY;
}

void *record_gpu_worker_d3d12_wait_handle(const record_gpu_worker_d3d12_t *w)
{
   return w && w->encoder && !w->packet_ready && !w->ended
      ? nvenc_d3d12_wait_handle(w->encoder) : NULL;
}

bool record_gpu_worker_d3d12_retry_needed(const record_gpu_worker_d3d12_t *w)
{
   return w && w->encoder && !w->ended
      && (w->pending || w->owned || w->input_end);
}

bool record_gpu_worker_d3d12_release(record_gpu_worker_d3d12_t *w)
{
   if (!w || !w->encoder || !w->packet_ready)
      return false;
   if (!w->unlocked)
   {
      if (nvenc_d3d12_release(w->encoder) != NVENC_D3D12_OK)
         return false;
      w->unlocked = true;
   }
   if (!record_gpu_queue_release(w->queue, w->packet.slot))
      return false;
   w->owned &= ~((uint32_t)1 << w->packet.slot);
   w->packet_ready = w->unlocked = false;
   return true;
}

bool record_gpu_worker_d3d12_free(record_gpu_worker_d3d12_t *w)
{
   if (!w)
      return true;
   if (w->owned || w->pending || w->packet_ready
         || ((!w->ended) && (w->started || w->eos)))
      return false;
   free(w);
   return true;
}

bool record_gpu_worker_d3d12_abandon(record_gpu_worker_d3d12_t *w)
{
   unsigned slot;
   int result;
   record_gpu_frame_t frame;
   if (!w)
      return true;
   w->encoder = NULL;
   for (slot = 0; slot < RECORD_GPU_QUEUE_SLOTS; slot++)
      if (w->owned & ((uint32_t)1 << slot))
      {
         if (!record_gpu_queue_release(w->queue, slot))
            return false;
         w->owned &= ~((uint32_t)1 << slot);
      }
   for (slot = 0; slot <= RECORD_GPU_QUEUE_SLOTS; slot++)
   {
      result = record_gpu_queue_take(w->queue, &frame);
      if (result == RECORD_GPU_QUEUE_END)
      {
         free(w);
         return true;
      }
      if (result != RECORD_GPU_QUEUE_OK)
         return false;
      if (!record_gpu_queue_release(w->queue, frame.slot))
      {
         w->owned |= (uint32_t)1 << frame.slot;
         return false;
      }
   }
   return false;
}
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_OUTPUT)

static int record_gpu_output_fail(record_gpu_output_d3d12_t *p,
      enum record_gpu_output_error error)
{
   if (!retro_atomic_load_acquire_int(&p->failed))
      retro_atomic_store_release_int(&p->failed, (int)error);
   return RECORD_GPU_OUTPUT_ERROR;
}

static void record_gpu_output_destroy(record_gpu_output_d3d12_t *p)
{
   record_mux_mp4_free(p->mux);
   rac3_encoder_free(p->encoder);
   retro_spsc_free(&p->audio);
   free(p->packet);
   free(p->samples);
   free(p->pcm);
   free(p);
}

record_gpu_output_d3d12_t *record_gpu_output_d3d12_new(
      record_gpu_worker_d3d12_t *worker, const record_gpu_output_config_t *config,
      const char *path)
{
   record_gpu_output_d3d12_t *p;
   record_mp4_config_t mux;
   if (!worker || !config || !path || !*path
         || config->video.ac3_header || config->video.ac3_header_size)
      return NULL;
#ifndef RECORD_OUTPUT_STREAM
   if (config->stream_client)
      return NULL;
#endif
   p = (record_gpu_output_d3d12_t*)calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   retro_atomic_int_init(&p->audio_closed, config->audio_rate ? 0 : 1);
   retro_atomic_int_init(&p->failed, 0);
   p->worker = worker;
   p->rate = config->audio_rate;
#ifdef RECORD_OUTPUT_STREAM
   if (config->stream_client)
   {
      p->stream = record_stream_d3d12_new(worker, config, config->stream_client);
      if (!p->stream)
         goto error;
      p->stream_wait.network.fd = -1;
      return p;
   }
#endif
   mux = config->video;
   if (p->rate)
   {
      rac3_frame_info_t info;
      size_t size;
      if ((p->rate != 32000 && p->rate != 44100 && p->rate != 48000)
            || config->audio_fifo_frames < 1536
            || config->audio_fifo_frames > p->rate * 2u)
         goto error;
      p->encoder = rac3_encoder_new(p->rate, config->audio_layout,
            config->audio_kbps);
      if (!p->encoder || rac3_encoder_frame_bytes(p->encoder) > mux.max_packet_size)
         goto error;
      p->packet = (uint8_t*)malloc(RAC3_MAX_FRAME_BYTES);
      p->pcm = (float*)calloc(1536 * 6, sizeof(*p->pcm));
      p->samples = (int16_t*)malloc(1536 * 6 * sizeof(*p->samples));
      if (!p->encoder || !p->packet || !p->pcm || !p->samples)
         goto error;
      size = rac3_encode_frame(p->encoder, p->pcm, p->packet,
            RAC3_MAX_FRAME_BYTES);
      if (!size || rac3_parse_frame_info(p->packet, size, &info) != RAC3_OK
            || !info.channels || info.channels > 6)
         goto error;
      p->channels = info.channels;
      p->frame_bytes = sizeof(*p->samples) * p->channels;
      p->fifo_bytes = config->audio_fifo_frames * p->frame_bytes;
      if (!retro_spsc_init(&p->audio, p->fifo_bytes))
         goto error;
      mux.ac3_header = p->packet;
      mux.ac3_header_size = size;
      /* Header generation must not advance the live encoder's history. */
      rac3_encoder_free(p->encoder);
      p->encoder = rac3_encoder_new(p->rate, config->audio_layout,
            config->audio_kbps);
      if (!p->encoder)
         goto error;
   }
   else
   {
      if (config->audio_layout || config->audio_kbps || config->audio_fifo_frames)
         goto error;
      p->audio_end = true;
   }
   p->mux = record_mux_mp4_new(&mux);
   if (!p->mux)
      goto error;
   p->file = record_file_win32_new(path);
   if (!p->file)
      goto error;
   return p;
error:
   record_gpu_output_destroy(p);
   return NULL;
}

int record_gpu_output_d3d12_audio(record_gpu_output_d3d12_t *p,
      const int16_t *samples, size_t frames)
{
   size_t bytes, space, used;
#ifdef RECORD_OUTPUT_STREAM
   if (p && p->stream)
      return record_stream_d3d12_audio(p->stream, samples, frames);
#endif
   if (!p || !p->rate || !samples || !frames
         || frames > p->fifo_bytes / p->frame_bytes
         || retro_atomic_load_acquire_int(&p->audio_closed)
         || retro_atomic_load_acquire_int(&p->failed))
      return RECORD_GPU_OUTPUT_ERROR;
   bytes = frames * p->frame_bytes;
   space = retro_spsc_write_avail(&p->audio);
   used = p->audio.capacity - space;
   if (used > p->fifo_bytes || bytes > p->fifo_bytes - used)
      return RECORD_GPU_OUTPUT_BUSY;
   return retro_spsc_write(&p->audio, samples, bytes) == bytes
      ? RECORD_GPU_OUTPUT_PROGRESS : RECORD_GPU_OUTPUT_ERROR;
}

bool record_gpu_output_d3d12_audio_finish(record_gpu_output_d3d12_t *p)
{
   if (!p)
      return false;
   retro_atomic_store_release_int(&p->audio_closed, 1);
#ifdef RECORD_OUTPUT_STREAM
   if (p->stream)
      return record_stream_d3d12_audio_finish(p->stream);
#endif
   return true;
}

static int record_gpu_output_audio_step(record_gpu_output_d3d12_t *p)
{
   size_t bytes, frames, size, i;
   int closed;
   if (p->audio_end)
      return RECORD_GPU_OUTPUT_BUSY;
   closed = retro_atomic_load_acquire_int(&p->audio_closed);
   bytes = retro_spsc_read_avail(&p->audio);
   frames = bytes / p->frame_bytes;
   if (frames > 1536 - p->staged)
      frames = 1536 - p->staged;
   if (frames)
   {
      bytes = frames * p->frame_bytes;
      if (retro_spsc_read(&p->audio, p->samples + p->staged * p->channels,
               bytes) != bytes)
         return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_AUDIO);
      p->staged += (unsigned)frames;
   }
   if (p->staged < 1536 && !closed)
   {
      p->audio_turn = false;
      return frames ? RECORD_GPU_OUTPUT_PROGRESS : RECORD_GPU_OUTPUT_BUSY;
   }
   if (!p->staged)
   {
      p->audio_end = true;
      return RECORD_GPU_OUTPUT_PROGRESS;
   }
   if (p->audio_pts > (uint64_t)-1 - 1536)
      return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_AUDIO);
   memset(p->pcm, 0, 1536 * p->channels * sizeof(*p->pcm));
   for (i = 0; i < p->staged * p->channels; i++)
      p->pcm[i] = p->samples[i] * (1.0f / 32768.0f);
   size = rac3_encode_frame(p->encoder, p->pcm, p->packet, RAC3_MAX_FRAME_BYTES);
   if (!size)
      return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_AUDIO);
   if (record_mux_mp4_push(p->mux, 2, p->packet, size, p->audio_pts,
            1536, true) != RECORD_MP4_OK)
      return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_MUX);
   p->audio_pts += 1536;
   p->staged = 0;
   p->audio_turn = false;
   return RECORD_GPU_OUTPUT_PROGRESS;
}

int record_gpu_output_d3d12_step(record_gpu_output_d3d12_t *p)
{
   const void *data;
   size_t size;
   nvenc_d3d12_packet_t packet;
   int result;
   if (!p)
      return RECORD_GPU_OUTPUT_ERROR;
#ifdef RECORD_OUTPUT_STREAM
   if (p->stream)
      return record_stream_d3d12_step(p->stream, 0, &p->stream_wait);
#endif
   if (p->writing)
   {
      result = record_file_win32_step(p->file);
      if (result == RECORD_FILE_BUSY)
         return RECORD_GPU_OUTPUT_BUSY;
      p->writing = false;
      if (result == RECORD_FILE_ERROR)
         return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_FILE);
      if (!record_mux_mp4_release(p->mux))
         return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_MUX);
      if (!retro_atomic_load_acquire_int(&p->failed))
         return RECORD_GPU_OUTPUT_PROGRESS;
   }
   if (retro_atomic_load_acquire_int(&p->failed))
      return RECORD_GPU_OUTPUT_ERROR;
   if (p->ended)
      return RECORD_GPU_OUTPUT_END;
   if (record_mux_mp4_get(p->mux, &data, &size))
   {
      if (record_file_win32_push(p->file, data, size) != RECORD_FILE_OK)
         return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_FILE);
      p->writing = true;
      return RECORD_GPU_OUTPUT_PROGRESS;
   }
   if (p->video_end && p->audio_end)
   {
      if (!record_mux_mp4_finish(p->mux))
         return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_MUX);
      if (!record_file_win32_finish(p->file))
         return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_FILE);
      p->ended = true;
      return RECORD_GPU_OUTPUT_END;
   }
   if (p->audio_turn)
   {
      result = record_gpu_output_audio_step(p);
      if (result != RECORD_GPU_OUTPUT_BUSY)
         return result;
   }
   if (!p->video_end)
   {
      result = record_gpu_worker_d3d12_step(p->worker, &packet);
      if (result == RECORD_GPU_WORKER_ERROR)
         return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_VIDEO);
      if (result == RECORD_GPU_WORKER_PACKET)
      {
         int mux_result = RECORD_MP4_ERROR;
         if (packet.duration && packet.duration <= 0xffffffffu)
            mux_result = record_mux_mp4_push(p->mux, 1, packet.data, packet.size,
                  packet.timestamp, (uint32_t)packet.duration, packet.keyframe);
         if (!record_gpu_worker_d3d12_release(p->worker))
            return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_VIDEO);
         if (mux_result != RECORD_MP4_OK)
            return record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_MUX);
         p->audio_turn = true;
         return RECORD_GPU_OUTPUT_PROGRESS;
      }
      if (result == RECORD_GPU_WORKER_END)
         p->video_end = true;
      if (result == RECORD_GPU_WORKER_END || result == RECORD_GPU_WORKER_PROGRESS)
      {
         p->audio_turn = true;
         return RECORD_GPU_OUTPUT_PROGRESS;
      }
   }
   return record_gpu_output_audio_step(p);
}

void *record_gpu_output_d3d12_wait_handle(const record_gpu_output_d3d12_t *p)
{
   if (!p) return NULL;
#ifdef RECORD_OUTPUT_STREAM
   if (p->stream)
      return p->stream_wait.encoder_retry
         ? record_gpu_worker_d3d12_wait_handle(p->worker) : NULL;
#endif
   if (p->writing) return record_file_win32_wait_handle(p->file);
   if (p->ended || p->video_end || retro_atomic_load_acquire_int(&p->failed))
      return NULL;
   return record_gpu_worker_d3d12_wait_handle(p->worker);
}

bool record_gpu_output_d3d12_retry_needed(const record_gpu_output_d3d12_t *p)
{
   if (!p) return false;
#ifdef RECORD_OUTPUT_STREAM
   if (p->stream)
      return p->stream_wait.encoder_retry || p->stream_wait.network.again;
#endif
   if (p->writing) return true;
   return !p->ended && !p->video_end
      && !retro_atomic_load_acquire_int(&p->failed)
      && record_gpu_worker_d3d12_retry_needed(p->worker);
}

bool record_gpu_output_d3d12_abort(record_gpu_output_d3d12_t *p)
{
#ifdef RECORD_OUTPUT_STREAM
   if (p && p->stream)
   {
      record_stream_d3d12_abort(p->stream);
      return true;
   }
#endif
   if (!p || p->ended)
      return false;
   record_gpu_output_fail(p, RECORD_GPU_OUTPUT_ERROR_ABORTED);
   return !p->writing || record_file_win32_cancel(p->file);
}

enum record_gpu_output_error record_gpu_output_d3d12_error(
      const record_gpu_output_d3d12_t *p)
{
#ifdef RECORD_OUTPUT_STREAM
   if (p && p->stream)
      return record_stream_d3d12_error(p->stream);
#endif
   return p ? (enum record_gpu_output_error)retro_atomic_load_acquire_int(&p->failed)
      : RECORD_GPU_OUTPUT_ERROR_VIDEO;
}

uint32_t record_gpu_output_d3d12_file_error(const record_gpu_output_d3d12_t *p)
{
#ifdef RECORD_OUTPUT_STREAM
   if (p && p->stream)
      return 0;
#endif
   return record_file_win32_error(p ? p->file : NULL);
}

bool record_gpu_output_d3d12_free(record_gpu_output_d3d12_t *p)
{
   if (!p)
      return true;
#ifdef RECORD_OUTPUT_STREAM
   if (p->stream)
   {
      if (!retro_atomic_load_acquire_int(&p->audio_closed)
            || !record_stream_d3d12_free(p->stream))
         return false;
      p->stream = NULL;
      record_gpu_output_destroy(p);
      return true;
   }
#endif
   if (!retro_atomic_load_acquire_int(&p->audio_closed) || p->writing
         || (!p->ended && !retro_atomic_load_acquire_int(&p->failed)))
      return false;
   if (!record_file_win32_free(p->file))
      return false;
   record_gpu_output_destroy(p);
   return true;
}

bool record_gpu_output_d3d12_network(const record_gpu_output_d3d12_t *p,
      int *fd, bool *read, bool *write)
{
   if (!fd || !read || !write)
      return false;
   *fd = -1;
   *read = *write = false;
#ifdef RECORD_OUTPUT_STREAM
   if (p && p->stream && p->stream_wait.network.fd >= 0)
   {
      *fd = p->stream_wait.network.fd;
      *read = p->stream_wait.network.read;
      *write = p->stream_wait.network.write;
      return true;
   }
#else
   (void)p;
#endif
   return false;
}
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_SESSION)

static void record_gpu_session_fail(record_gpu_session_d3d12_t *s,
      enum record_gpu_session_error error)
{
   if (!retro_atomic_load_acquire_int(&s->error))
      retro_atomic_store_release_int(&s->error, (int)error);
}

record_gpu_session_d3d12_t *record_gpu_session_d3d12_new(
      record_gpu_capture_d3d12_t *capture, const nvenc_d3d12_config_t *encoder,
      const record_gpu_output_config_t *output, const char *path)
{
   record_gpu_session_d3d12_t *s;
   nvenc_d3d12_config_t config;
   record_gpu_output_config_t mux;
   void *headers;
   size_t size = 0;
   if (!capture || !encoder || !output || !path || !*path
         || output->video.headers || output->video.headers_size
         || output->video.ac3_header || output->video.ac3_header_size
         || output->video.color_primaries || output->video.transfer_characteristics
         || output->video.matrix_coefficients || output->video.full_range
         || encoder->codec < NVENC_D3D12_H264 || encoder->codec > NVENC_D3D12_AV1)
      return NULL;
   config = *encoder;
   if (!record_gpu_capture_d3d12_bind(capture, &config))
      return NULL;
   s = (record_gpu_session_d3d12_t*)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->capture = capture;
   retro_atomic_int_init(&s->video_closed, 0);
   retro_atomic_int_init(&s->audio_closed, output->audio_rate ? 0 : 1);
   retro_atomic_int_init(&s->cancelled, 0);
   retro_atomic_int_init(&s->error, 0);
   retro_atomic_int_init(&s->file_error, 0);
   s->stage = RGS_OUTPUT;
   headers = malloc(65536);
   if (headers)
   {
      s->encoder = nvenc_d3d12_open(&config);
      if (s->encoder && nvenc_d3d12_headers(s->encoder, headers, 65536, &size))
      {
         s->worker = record_gpu_worker_d3d12_new(
               record_gpu_capture_d3d12_queue(capture), s->encoder,
               record_gpu_capture_d3d12_fence(capture));
         mux = *output;
         mux.video.headers = headers;
         mux.video.headers_size = size;
         mux.video.width = config.width;
         mux.video.height = config.height;
         mux.video.bit_depth = config.format == NVENC_D3D12_P010 ? 10 : 8;
         switch (config.color)
         {
            case NVENC_D3D12_COLOR_BT709:
               mux.video.color_primaries = 1;
               mux.video.transfer_characteristics = 1;
               mux.video.matrix_coefficients = 1;
               break;
            case NVENC_D3D12_COLOR_BT2020_PQ:
            case NVENC_D3D12_COLOR_BT2020_HLG:
               mux.video.color_primaries = 9;
               mux.video.transfer_characteristics =
                  config.color == NVENC_D3D12_COLOR_BT2020_PQ ? 16 : 18;
               mux.video.matrix_coefficients = 9;
               break;
            default: break;
         }
         if (mux.video.color_primaries)
            mux.video.full_range = config.full_range;
         memset(&mux.stream_color, 0, sizeof(mux.stream_color));
         mux.stream_color.primaries = mux.video.color_primaries;
         mux.stream_color.transfer = mux.video.transfer_characteristics;
         mux.stream_color.matrix = mux.video.matrix_coefficients;
         mux.stream_color.range = mux.video.color_primaries ? config.full_range ? 2 : 1 : 0;
         mux.stream_color.mastering = config.mastering;
         mux.stream_color.max_cll = config.max_cll;
         mux.stream_color.max_fall = config.max_fall;
         switch (config.codec)
         {
            case NVENC_D3D12_H264: mux.video.codec = RECORD_MP4_H264; break;
            case NVENC_D3D12_HEVC: mux.video.codec = RECORD_MP4_HEVC; break;
            default: mux.video.codec = RECORD_MP4_AV1; break;
         }
         if (s->worker)
            s->output = record_gpu_output_d3d12_new(s->worker, &mux, path);
      }
      free(headers);
   }
   if (s->output)
      s->stage = RGS_RUNNING;
   else
      record_gpu_session_fail(s, RECORD_GPU_SESSION_ERROR_STARTUP);
   return s;
}

int record_gpu_session_d3d12_audio(record_gpu_session_d3d12_t *s,
      const int16_t *samples, size_t frames)
{
   if (!s || retro_atomic_load_acquire_int(&s->audio_closed)
         || retro_atomic_load_acquire_int(&s->cancelled)
         || retro_atomic_load_acquire_int(&s->error))
      return RECORD_GPU_OUTPUT_ERROR;
   return record_gpu_output_d3d12_audio(s->output, samples, frames);
}

bool record_gpu_session_d3d12_video_finish(record_gpu_session_d3d12_t *s)
{
   if (!s) return false;
   if (retro_atomic_load_acquire_int(&s->video_closed)) return true;
   if (!record_gpu_capture_d3d12_finish(s->capture)) return false;
   retro_atomic_store_release_int(&s->video_closed, 1);
   return true;
}

bool record_gpu_session_d3d12_audio_finish(record_gpu_session_d3d12_t *s)
{
   if (!s) return false;
   retro_atomic_store_release_int(&s->audio_closed, 1);
   return true;
}

void record_gpu_session_d3d12_cancel(record_gpu_session_d3d12_t *s)
{
   if (s) retro_atomic_store_release_int(&s->cancelled, 1);
}

int record_gpu_session_d3d12_step(record_gpu_session_d3d12_t *s)
{
   nvenc_d3d12_packet_t packet;
   int result;
   bool closed;
   if (!s) return RECORD_GPU_OUTPUT_ERROR;
   if (s->stage == RGS_RETIRED)
      return retro_atomic_load_acquire_int(&s->error)
         ? RECORD_GPU_OUTPUT_ERROR : RECORD_GPU_OUTPUT_END;
   closed = retro_atomic_load_acquire_int(&s->audio_closed)
      && retro_atomic_load_acquire_int(&s->video_closed);
   if (s->output && retro_atomic_load_acquire_int(&s->audio_closed))
      record_gpu_output_d3d12_audio_finish(s->output);
   if (retro_atomic_load_acquire_int(&s->cancelled))
   {
      record_gpu_session_fail(s, RECORD_GPU_SESSION_ERROR_CANCELLED);
      if (s->stage == RGS_RUNNING) s->stage = RGS_OUTPUT;
   }
   switch (s->stage)
   {
      case RGS_RUNNING:
         result = record_gpu_output_d3d12_step(s->output);
         if (result == RECORD_GPU_OUTPUT_END || result == RECORD_GPU_OUTPUT_ERROR)
         {
            if (result == RECORD_GPU_OUTPUT_ERROR)
               record_gpu_session_fail(s, RECORD_GPU_SESSION_ERROR_OUTPUT);
            s->stage = RGS_OUTPUT;
            return RECORD_GPU_OUTPUT_PROGRESS;
         }
         return result;
      case RGS_OUTPUT:
         if (s->output)
         {
            if (retro_atomic_load_acquire_int(&s->error))
               record_gpu_output_d3d12_abort(s->output);
            result = record_gpu_output_d3d12_step(s->output);
            if (result == RECORD_GPU_OUTPUT_BUSY)
               return RECORD_GPU_OUTPUT_BUSY;
            retro_atomic_store_release_int(&s->file_error,
                  (int)record_gpu_output_d3d12_file_error(s->output));
            if (!closed || !record_gpu_output_d3d12_free(s->output))
               return RECORD_GPU_OUTPUT_BUSY;
            s->output = NULL;
         }
         if (!closed) return RECORD_GPU_OUTPUT_BUSY;
         s->stage = RGS_VIDEO;
         return RECORD_GPU_OUTPUT_PROGRESS;
      case RGS_VIDEO:
         if (s->worker)
         {
            result = record_gpu_worker_d3d12_step(s->worker, &packet);
            if (result == RECORD_GPU_WORKER_PACKET)
            {
               if (record_gpu_worker_d3d12_release(s->worker))
                  return RECORD_GPU_OUTPUT_PROGRESS;
               result = RECORD_GPU_WORKER_ERROR;
            }
            if (result == RECORD_GPU_WORKER_ERROR)
            {
               record_gpu_session_fail(s, RECORD_GPU_SESSION_ERROR_VIDEO);
               if (!nvenc_d3d12_free(s->encoder)) return RECORD_GPU_OUTPUT_BUSY;
               s->encoder = NULL;
               s->stage = RGS_ABANDON;
               return RECORD_GPU_OUTPUT_PROGRESS;
            }
            if (result != RECORD_GPU_WORKER_END)
               return result == RECORD_GPU_WORKER_PROGRESS
                  ? RECORD_GPU_OUTPUT_PROGRESS : RECORD_GPU_OUTPUT_BUSY;
            if (!record_gpu_worker_d3d12_free(s->worker))
               return RECORD_GPU_OUTPUT_BUSY;
            s->worker = NULL;
         }
         s->stage = RGS_ENCODER;
         return RECORD_GPU_OUTPUT_PROGRESS;
      case RGS_ENCODER:
         if (!nvenc_d3d12_free(s->encoder)) return RECORD_GPU_OUTPUT_BUSY;
         s->encoder = NULL;
         s->stage = RGS_RETIRED;
         return retro_atomic_load_acquire_int(&s->error)
            ? RECORD_GPU_OUTPUT_ERROR : RECORD_GPU_OUTPUT_END;
      case RGS_ABANDON:
         if (!record_gpu_worker_d3d12_abandon(s->worker))
            return RECORD_GPU_OUTPUT_BUSY;
         s->worker = NULL;
         s->stage = RGS_RETIRED;
         return RECORD_GPU_OUTPUT_ERROR;
      default: break;
   }
   return RECORD_GPU_OUTPUT_ERROR;
}

void *record_gpu_session_d3d12_wait_handle(const record_gpu_session_d3d12_t *s)
{
   if (!s) return NULL;
   if (s->output) return record_gpu_output_d3d12_wait_handle(s->output);
   if (s->stage == RGS_VIDEO)
      return record_gpu_worker_d3d12_wait_handle(s->worker);
   return NULL;
}

bool record_gpu_session_d3d12_retry_needed(const record_gpu_session_d3d12_t *s)
{
   if (!s || s->stage == RGS_RETIRED) return false;
   if (s->stage == RGS_RUNNING)
      return record_gpu_output_d3d12_retry_needed(s->output);
   if (s->output && record_gpu_output_d3d12_retry_needed(s->output)) return true;
   return retro_atomic_load_acquire_int(&s->audio_closed)
      && retro_atomic_load_acquire_int(&s->video_closed);
}

bool record_gpu_session_d3d12_network(const record_gpu_session_d3d12_t *s,
      int *fd, bool *read, bool *write)
{
   return record_gpu_output_d3d12_network(s ? s->output : NULL, fd, read, write);
}

enum record_gpu_session_error record_gpu_session_d3d12_error(
      const record_gpu_session_d3d12_t *s, uint32_t *file_error)
{
   if (file_error)
      *file_error = s ? (uint32_t)retro_atomic_load_acquire_int(&s->file_error) : 0;
   return s ? (enum record_gpu_session_error)retro_atomic_load_acquire_int(&s->error)
      : RECORD_GPU_SESSION_ERROR_STARTUP;
}

bool record_gpu_session_d3d12_free(record_gpu_session_d3d12_t *s)
{
   if (!s) return true;
   if (s->stage != RGS_RETIRED) return false;
   free(s);
   return true;
}
#endif

#if !defined(RECORD_GPU_D3D12_ONLY) || defined(RECORD_GPU_D3D12_WITH_DISPATCH)
#if defined(_WIN32) && defined(HAVE_THREADS) && !defined(__WINRT__) && !defined(_XBOX)

static void record_gpu_dispatch_os_error(record_gpu_dispatch_d3d12_t *j)
{
   DWORD error = GetLastError();
   retro_atomic_cas_int(&j->system_error, 0, (int)(error ? error : ERROR_GEN_FAILURE));
   retro_atomic_store_release_int(&j->cancelled, 1);
}

static void record_gpu_dispatch_notify(record_gpu_dispatch_d3d12_t *j)
{
   if ((retro_atomic_fetch_add_seq_cst_int(&j->epoch, 2) & 1)
         && !SetEvent(j->wake))
      record_gpu_dispatch_os_error(j);
}

#ifdef RECORD_DISPATCH_STREAM
/* Only setup and final drain have deadlines; live capture uses readiness. */
static DWORD record_gpu_dispatch_deadline(record_gpu_dispatch_d3d12_t *j, DWORD now)
{
   unsigned phase = j->bootstrapping ? 1 :
      (j->session && retro_atomic_load_acquire_int(&j->video_closed)
       && retro_atomic_load_acquire_int(&j->audio_closed) ? 2 : 0);
   DWORD elapsed, limit = phase == 1 ? 30000 : 10000;
   if (!j->streaming || retro_atomic_load_acquire_int(&j->cancelled))
      phase = 0;
   if (phase != j->network_phase)
   {
      j->network_phase = phase;
      j->network_started = now;
   }
   if (!phase)
      return INFINITE;
   elapsed = now - j->network_started;
   if (elapsed < limit)
      return limit - elapsed;
   SetLastError(ERROR_TIMEOUT);
   record_gpu_dispatch_os_error(j);
   return 0;
}

static DWORD WINAPI record_dispatch_resolve_run(void *opaque)
{
   struct record_dispatch_resolve *r = (struct record_dispatch_resolve*)opaque;
   r->work(r->job);
   SetEvent(r->wake);
   CloseHandle(r->wake);
   free(r);
   return 0;
}

static bool record_dispatch_resolve(void (*work)(void*), void *job, void *userdata)
{
   record_gpu_dispatch_d3d12_t *j = (record_gpu_dispatch_d3d12_t*)userdata;
   struct record_dispatch_resolve *r;
   HANDLE thread;
   r = (struct record_dispatch_resolve*)calloc(1, sizeof(*r));
   if (!r)
      return false;
   r->work = work;
   r->job = job;
   /* The lookup may outlive its canceled recording job. */
   if (!DuplicateHandle(GetCurrentProcess(), j->wake, GetCurrentProcess(),
            &r->wake, 0, FALSE, DUPLICATE_SAME_ACCESS))
   {
      free(r);
      return false;
   }
   thread = CreateThread(NULL, 0, record_dispatch_resolve_run, r, 0, NULL);
   if (!thread)
   {
      CloseHandle(r->wake);
      free(r);
      return false;
   }
   if (!CloseHandle(thread))
      record_gpu_dispatch_os_error(j);
   return true;
}

static int record_gpu_dispatch_bootstrap(record_gpu_dispatch_d3d12_t *j)
{
   net_rtmp_client_config_t config;
   net_rtmp_codec_capability_t video = {NET_RTMP_CODEC_ENCODE, "avc1"};
   net_rtmp_codec_capability_t audio = {NET_RTMP_CODEC_ENCODE, "mp4a"};
   net_rtmp_codec_caps_t caps;
   enum net_rtmp_client_state state;
   enum record_gpu_session_error error;
   if (retro_atomic_load_acquire_int(&j->cancelled)
         || (retro_atomic_load_acquire_int(&j->video_closed)
            && retro_atomic_load_acquire_int(&j->audio_closed)))
      goto failed;
   if (!j->client)
   {
      if (crypto_random_bytes(j->random, sizeof(j->random)) != 0)
         goto failed;
      config.url = j->path;
      config.random = j->random;
      config.dispatch = record_dispatch_resolve;
      config.userdata = j;
      config.max_reply = 65536;
      config.time = 0;
      config.streams = 8;
      config.legacy_commands = j->legacy;
      if (j->encoder.codec == NVENC_D3D12_HEVC)
         memcpy(video.fourcc, "hvc1", 5);
      else if (j->encoder.codec != NVENC_D3D12_H264)
         goto failed;
      caps.video = &video;
      caps.audio = &audio;
      caps.video_count = 1;
      caps.audio_count = j->output.audio_rate ? 1 : 0;
      j->client = net_rtmp_client_new_caps(&config, &caps);
      if (!j->client)
         goto failed;
   }
   state = net_rtmp_client_step(j->client, 0, &j->connect_view);
   if (state == NET_RTMP_CLIENT_FAILED)
      goto failed;
   if (state != NET_RTMP_CLIENT_READY)
      return j->connect_view.again ? RECORD_GPU_OUTPUT_PROGRESS : RECORD_GPU_OUTPUT_BUSY;
   j->output.stream_client = j->client;
   j->session = record_gpu_session_d3d12_new(j->capture, &j->encoder, &j->output, j->path);
   error = j->session ? record_gpu_session_d3d12_error(j->session, NULL)
      : RECORD_GPU_SESSION_ERROR_STARTUP;
   j->bootstrapping = false;
   retro_atomic_store_release_int(&j->error, (int)error);
   retro_atomic_store_release_int(&j->state, error ? RECORD_GPU_DISPATCH_DRAINING
         : RECORD_GPU_DISPATCH_READY);
   return RECORD_GPU_OUTPUT_PROGRESS;
failed:
   if (j->client)
      net_rtmp_client_cancel(j->client);
   j->bootstrapping = false;
   retro_atomic_cas_int(&j->error, 0, RECORD_GPU_SESSION_ERROR_STARTUP);
   retro_atomic_store_release_int(&j->state, RECORD_GPU_DISPATCH_DRAINING);
   return RECORD_GPU_OUTPUT_PROGRESS;
}

static int record_gpu_dispatch_network(record_gpu_dispatch_d3d12_t *j, HANDLE *handle)
{
   WSANETWORKEVENTS events;
   int fd = -1;
   long mask;
   bool read = false, write = false;
   *handle = NULL;
   if (!j->streaming || !j->network_event
         || retro_atomic_load_acquire_int(&j->system_error))
      return 0;
   if (j->bootstrapping)
   {
      fd = j->connect_view.fd;
      read = j->connect_view.read;
      write = j->connect_view.write;
   }
   else if (j->session)
      record_gpu_session_d3d12_network(j->session, &fd, &read, &write);
   if (fd < 0)
   {
      j->network_fd = -1;
      j->network_mask = 0;
      if (!ResetEvent(j->network_event))
         goto failed;
      return 0;
   }
   mask = FD_CLOSE | (read ? FD_READ : 0) | (write ? FD_WRITE : 0)
      | (j->bootstrapping ? FD_CONNECT : 0);
   if (fd != j->network_fd || mask != j->network_mask)
   {
      if (WSAEventSelect((SOCKET)fd, j->network_event, mask))
         goto socket_failed;
      j->network_fd = fd;
      j->network_mask = mask;
   }
   if (WSAEnumNetworkEvents((SOCKET)fd, j->network_event, &events))
      goto socket_failed;
   *handle = j->network_event;
   return events.lNetworkEvents ? 1 : 0;
socket_failed:
   SetLastError((DWORD)WSAGetLastError());
failed:
   record_gpu_dispatch_os_error(j);
   return -1;
}
#endif

static int record_gpu_dispatch_service(record_gpu_dispatch_d3d12_t *j)
{
   enum record_gpu_session_error error;
   uint32_t detail;
   int result;
   bool closed = retro_atomic_load_acquire_int(&j->video_closed)
      && retro_atomic_load_acquire_int(&j->audio_closed);
#ifdef RECORD_DISPATCH_STREAM
   if (j->bootstrapping)
      return record_gpu_dispatch_bootstrap(j);
#endif
   if (!j->session)
   {
#ifdef RECORD_DISPATCH_STREAM
      if (j->client)
      {
         net_rtmp_client_cancel(j->client);
         if (!net_rtmp_client_free(j->client))
            return RECORD_GPU_OUTPUT_BUSY;
         j->client = NULL;
         j->output.stream_client = NULL;
         j->connect_view.fd = -1;
      }
#endif
      if (!closed) return RECORD_GPU_OUTPUT_BUSY;
      if (retro_atomic_load_acquire_int(&j->cancelled))
      {
         j->completion = RECORD_GPU_OUTPUT_ERROR;
         if (!retro_atomic_load_acquire_int(&j->error))
            retro_atomic_store_release_int(&j->error, RECORD_GPU_SESSION_ERROR_CANCELLED);
      }
      if (j->owns_capture && j->capture)
      {
         if (!record_gpu_capture_d3d12_free(j->capture))
            return RECORD_GPU_OUTPUT_BUSY;
         j->capture = NULL;
      }
      return j->completion;
   }
   if (retro_atomic_load_acquire_int(&j->video_closed))
      record_gpu_session_d3d12_video_finish(j->session);
   if (retro_atomic_load_acquire_int(&j->audio_closed))
      record_gpu_session_d3d12_audio_finish(j->session);
   if (retro_atomic_load_acquire_int(&j->cancelled))
      record_gpu_session_d3d12_cancel(j->session);
   result = record_gpu_session_d3d12_step(j->session);
   error = record_gpu_session_d3d12_error(j->session, &detail);
   retro_atomic_store_release_int(&j->file_error, (int)detail);
   retro_atomic_store_release_int(&j->error, (int)error);
   if (error || retro_atomic_load_acquire_int(&j->cancelled))
      retro_atomic_store_release_int(&j->state, RECORD_GPU_DISPATCH_DRAINING);
   if (result == RECORD_GPU_OUTPUT_END || result == RECORD_GPU_OUTPUT_ERROR)
   {
      if (!closed || !record_gpu_session_d3d12_free(j->session))
         return RECORD_GPU_OUTPUT_BUSY;
      j->session = NULL;
      j->completion = result;
      retro_atomic_store_release_int(&j->state, RECORD_GPU_DISPATCH_DRAINING);
      return RECORD_GPU_OUTPUT_PROGRESS;
   }
   return result;
}

static DWORD WINAPI record_gpu_dispatch_run(void *opaque)
{
   record_gpu_dispatch_d3d12_t *j = (record_gpu_dispatch_d3d12_t*)opaque;
   enum record_gpu_session_error error;
   int result;
   /* The completion handle that last woke this worker with the session
    * still busy, and how many times running */
   HANDLE stuck = NULL;
   unsigned stuck_wakes = 0;
#ifdef RECORD_DISPATCH_STREAM
   if (j->streaming)
   {
      if (!network_init() || (j->network_event = WSACreateEvent()) == WSA_INVALID_EVENT)
      {
         record_gpu_dispatch_os_error(j);
         retro_atomic_store_release_int(&j->error, RECORD_GPU_SESSION_ERROR_STARTUP);
         retro_atomic_store_release_int(&j->state, RECORD_GPU_DISPATCH_DRAINING);
      }
      else
         j->bootstrapping = true;
   }
   else
#endif
   {
      j->session = record_gpu_session_d3d12_new(j->capture, &j->encoder, &j->output, j->path);
      error = j->session ? record_gpu_session_d3d12_error(j->session, NULL)
         : RECORD_GPU_SESSION_ERROR_STARTUP;
      retro_atomic_store_release_int(&j->error, (int)error);
      retro_atomic_store_release_int(&j->state, error ? RECORD_GPU_DISPATCH_DRAINING
            : RECORD_GPU_DISPATCH_READY);
   }
   for (;;)
   {
      HANDLE handles[3], completion;
      DWORD timeout, waited, count;
#ifdef RECORD_DISPATCH_STREAM
      if (j->streaming)
         record_gpu_dispatch_deadline(j, GetTickCount());
#endif
      result = record_gpu_dispatch_service(j);
      if (result == RECORD_GPU_OUTPUT_END || result == RECORD_GPU_OUTPUT_ERROR)
         break;
      if (result != RECORD_GPU_OUTPUT_BUSY)
      {
         stuck_wakes = 0;
         continue;
      }
      if (!ResetEvent(j->wake))
      {
         record_gpu_dispatch_os_error(j);
         /* An unusable owned wake handle cannot safely retire this worker. */
         retro_atomic_store_release_int(&j->state, RECORD_GPU_DISPATCH_DRAINING);
         return 0;
      }
      /* Register before rechecking; notifications then either publish or wake. */
      retro_atomic_fetch_or_int(&j->epoch, 1);
      retro_atomic_thread_fence_seq_cst();
      result = record_gpu_dispatch_service(j);
      if (result != RECORD_GPU_OUTPUT_BUSY)
      {
         retro_atomic_fetch_and_int(&j->epoch, ~1);
         if (result == RECORD_GPU_OUTPUT_END || result == RECORD_GPU_OUTPUT_ERROR)
            break;
         stuck_wakes = 0;
         continue;
      }
      handles[0] = j->wake;
      handles[1] = j->session ? record_gpu_session_d3d12_wait_handle(j->session) : NULL;
      timeout = j->session && record_gpu_session_d3d12_retry_needed(j->session) ? 1 : INFINITE;
      if (!j->session && j->owns_capture && j->capture
            && retro_atomic_load_acquire_int(&j->video_closed)
            && retro_atomic_load_acquire_int(&j->audio_closed))
         timeout = 1;
      if (retro_atomic_load_acquire_int(&j->system_error))
      {
         handles[1] = NULL;
         timeout = 1;
      }
      else if (handles[1])
      {
         /* A handle that keeps waking the worker without the session
          * moving is signalled for something else: retry shortly
          * rather than spin on it. One such wake is expected, from an
          * auto-reset completion that fired while the worker was busy. */
         if (handles[1] == stuck && stuck_wakes >= 2)
         {
            handles[1] = NULL;
            timeout = 1;
         }
         else
            timeout = INFINITE;
      }
      completion = handles[1];
      count = handles[1] ? 2 : 1;
#ifdef RECORD_DISPATCH_STREAM
      if (j->streaming)
      {
         HANDLE network;
         int activity = record_gpu_dispatch_network(j, &network);
         if (activity > 0)
         {
            retro_atomic_fetch_and_int(&j->epoch, ~1);
            continue;
         }
         if (activity < 0)
            timeout = 1;
         else if (network)
            handles[count++] = network;
         {
            DWORD remaining = record_gpu_dispatch_deadline(j, GetTickCount());
            if (remaining < timeout)
               timeout = remaining;
         }
      }
#endif
      waited = WaitForMultipleObjects(count, handles, FALSE, timeout);
      if (waited == WAIT_FAILED) record_gpu_dispatch_os_error(j);
      if (waited == WAIT_OBJECT_0 + 1 && completion)
      {
         stuck_wakes = completion == stuck ? stuck_wakes + 1 : 1;
         stuck       = completion;
      }
      else if (waited != WAIT_TIMEOUT)
         stuck_wakes = 0;
      retro_atomic_fetch_and_int(&j->epoch, ~1);
   }
#ifdef RECORD_DISPATCH_STREAM
   if (j->network_event)
   {
      if (!WSACloseEvent(j->network_event))
         record_gpu_dispatch_os_error(j);
      j->network_event = NULL;
   }
#endif
   if (retro_atomic_load_acquire_int(&j->cancelled))
   {
      retro_atomic_cas_int(&j->error, RECORD_GPU_SESSION_ERROR_NONE,
            RECORD_GPU_SESSION_ERROR_CANCELLED);
      result = RECORD_GPU_OUTPUT_ERROR;
   }
   retro_atomic_store_release_int(&j->state, result == RECORD_GPU_OUTPUT_END
         && !retro_atomic_load_acquire_int(&j->system_error)
         ? RECORD_GPU_DISPATCH_DONE : RECORD_GPU_DISPATCH_FAILED);
   return 0;
}

static record_gpu_dispatch_d3d12_t *record_gpu_dispatch_new(
      record_gpu_capture_d3d12_t *capture, const nvenc_d3d12_config_t *encoder,
      const record_gpu_output_config_t *output, const char *path, bool owns_capture,
      bool streaming, bool legacy)
{
   record_gpu_dispatch_d3d12_t *j;
   size_t length;
#ifndef RECORD_DISPATCH_STREAM
   (void)legacy;
   if (streaming)
      return NULL;
#endif
   if (!capture || !encoder || !output || !path || !*path
         || output->stream_client
         || output->video.headers || output->video.headers_size
         || output->video.ac3_header || output->video.ac3_header_size)
      return NULL;
   length = strlen(path);
   if (length == (size_t)-1) return NULL;
   j = (record_gpu_dispatch_d3d12_t*)calloc(1, sizeof(*j));
   if (!j) return NULL;
   j->encoder = *encoder;
   j->output = *output;
   j->capture = capture;
   j->owns_capture = owns_capture;
#ifdef RECORD_DISPATCH_STREAM
   j->streaming = streaming;
   j->legacy = legacy;
   j->network_fd = -1;
   j->connect_view.fd = -1;
#endif
   j->completion = RECORD_GPU_OUTPUT_ERROR;
   retro_atomic_int_init(&j->epoch, 0);
   retro_atomic_int_init(&j->state, RECORD_GPU_DISPATCH_STARTING);
   retro_atomic_int_init(&j->cancelled, 0);
   retro_atomic_int_init(&j->video_closed, 0);
   retro_atomic_int_init(&j->audio_closed, output->audio_rate ? 0 : 1);
   retro_atomic_int_init(&j->error, 0);
   retro_atomic_int_init(&j->file_error, 0);
   retro_atomic_int_init(&j->system_error, 0);
   j->path = (char*)malloc(length + 1);
   if (j->path)
   {
      memcpy(j->path, path, length + 1);
      j->wake = CreateEvent(NULL, TRUE, FALSE, NULL);
      if (j->wake)
         j->thread = CreateThread(NULL, 0, record_gpu_dispatch_run, j, 0, NULL);
   }
   if (j->thread) return j;
   if (j->wake) CloseHandle(j->wake);
   free(j->path);
   free(j);
   return NULL;
}

record_gpu_dispatch_d3d12_t *record_gpu_dispatch_d3d12_new(
      record_gpu_capture_d3d12_t *capture, const nvenc_d3d12_config_t *encoder,
      const record_gpu_output_config_t *output, const char *path)
{
   return record_gpu_dispatch_new(capture, encoder, output, path, false, false, false);
}

record_gpu_dispatch_d3d12_t *record_gpu_dispatch_d3d12_new_owned(
      record_gpu_capture_d3d12_t *capture, const nvenc_d3d12_config_t *encoder,
      const record_gpu_output_config_t *output, const char *path)
{
   return record_gpu_dispatch_new(capture, encoder, output, path, true, false, false);
}

record_gpu_dispatch_d3d12_t *record_gpu_dispatch_d3d12_new_stream_owned(
      record_gpu_capture_d3d12_t *capture, const nvenc_d3d12_config_t *encoder,
      const record_gpu_output_config_t *output, const char *url, bool legacy)
{
   return record_gpu_dispatch_new(capture, encoder, output, url, true, true, legacy);
}

bool record_gpu_dispatch_d3d12_video_reap(record_gpu_dispatch_d3d12_t *j)
{
   if (!j || retro_atomic_load_acquire_int(&j->video_closed)) return false;
   return record_gpu_capture_d3d12_reap(j->capture);
}

int record_gpu_dispatch_d3d12_video(record_gpu_dispatch_d3d12_t *j,
      void *source, unsigned state, unsigned x, unsigned y,
      void *fence, uint64_t value, uint64_t timestamp, uint64_t duration,
      bool keyframe, uint64_t *ready_value)
{
   int status, result;
   if (ready_value) *ready_value = 0;
   if (!j || retro_atomic_load_acquire_int(&j->video_closed)
         || retro_atomic_load_acquire_int(&j->cancelled)) return RECORD_GPU_QUEUE_ERROR;
   status = retro_atomic_load_acquire_int(&j->state);
   if (status == RECORD_GPU_DISPATCH_STARTING) return RECORD_GPU_QUEUE_BUSY;
   if (status != RECORD_GPU_DISPATCH_READY) return RECORD_GPU_QUEUE_ERROR;
   result = record_gpu_capture_d3d12_push(j->capture, source, state, x, y,
         fence, value, timestamp, duration, keyframe, ready_value);
   if (result == RECORD_GPU_QUEUE_ERROR)
      retro_atomic_store_release_int(&j->cancelled, 1);
   if (result != RECORD_GPU_QUEUE_BUSY) record_gpu_dispatch_notify(j);
   return result;
}

int record_gpu_dispatch_d3d12_audio(record_gpu_dispatch_d3d12_t *j,
      const int16_t *samples, size_t frames)
{
   int status, result;
   if (!j || retro_atomic_load_acquire_int(&j->audio_closed)
         || retro_atomic_load_acquire_int(&j->cancelled)) return RECORD_GPU_OUTPUT_ERROR;
   status = retro_atomic_load_acquire_int(&j->state);
   if (status == RECORD_GPU_DISPATCH_STARTING) return RECORD_GPU_OUTPUT_BUSY;
   if (status != RECORD_GPU_DISPATCH_READY) return RECORD_GPU_OUTPUT_ERROR;
   result = record_gpu_session_d3d12_audio(j->session, samples, frames);
   if (result == RECORD_GPU_OUTPUT_ERROR)
      retro_atomic_store_release_int(&j->cancelled, 1);
   if (result != RECORD_GPU_OUTPUT_BUSY) record_gpu_dispatch_notify(j);
   return result;
}

bool record_gpu_dispatch_d3d12_video_finish(record_gpu_dispatch_d3d12_t *j)
{
   if (!j) return false;
   if (retro_atomic_load_acquire_int(&j->video_closed)) return true;
   if (!record_gpu_capture_d3d12_finish(j->capture)) return false;
   retro_atomic_store_release_int(&j->video_closed, 1);
   record_gpu_dispatch_notify(j);
   return true;
}

bool record_gpu_dispatch_d3d12_audio_finish(record_gpu_dispatch_d3d12_t *j)
{
   if (!j) return false;
   retro_atomic_store_release_int(&j->audio_closed, 1);
   record_gpu_dispatch_notify(j);
   return true;
}

void record_gpu_dispatch_d3d12_cancel(record_gpu_dispatch_d3d12_t *j)
{
   if (!j) return;
   retro_atomic_store_release_int(&j->cancelled, 1);
   record_gpu_dispatch_notify(j);
}

enum record_gpu_dispatch_state record_gpu_dispatch_d3d12_status(
      const record_gpu_dispatch_d3d12_t *j, enum record_gpu_session_error *error,
      uint32_t *file_error, uint32_t *system_error)
{
   int status = j ? retro_atomic_load_acquire_int(&j->state) : RECORD_GPU_DISPATCH_FAILED;
   if (error) *error = j ? (enum record_gpu_session_error)retro_atomic_load_acquire_int(&j->error)
      : RECORD_GPU_SESSION_ERROR_STARTUP;
   if (file_error) *file_error = j ? (uint32_t)retro_atomic_load_acquire_int(&j->file_error) : 0;
   if (system_error) *system_error = j ? (uint32_t)retro_atomic_load_acquire_int(&j->system_error) : 0;
   if (j && status < RECORD_GPU_DISPATCH_DRAINING && retro_atomic_load_acquire_int(&j->cancelled))
      status = RECORD_GPU_DISPATCH_DRAINING;
   return (enum record_gpu_dispatch_state)status;
}

bool record_gpu_dispatch_d3d12_free(record_gpu_dispatch_d3d12_t *j)
{
   if (!j) return true;
   if (!retro_atomic_load_acquire_int(&j->video_closed)
         || !retro_atomic_load_acquire_int(&j->audio_closed)) return false;
   if (j->thread)
   {
      if (WaitForSingleObject(j->thread, 0) != WAIT_OBJECT_0 || j->session
            || (j->owns_capture && j->capture))
         return false;
      if (!CloseHandle(j->thread)) return false;
      j->thread = NULL;
   }
   if (!CloseHandle(j->wake)) return false;
   free(j->path);
   free(j);
   return true;
}
#else
record_gpu_dispatch_d3d12_t *record_gpu_dispatch_d3d12_new_stream_owned(
      record_gpu_capture_d3d12_t *c, const nvenc_d3d12_config_t *e,
      const record_gpu_output_config_t *o, const char *p, bool legacy)
{ (void)c; (void)e; (void)o; (void)p; (void)legacy; return NULL; }
record_gpu_dispatch_d3d12_t *record_gpu_dispatch_d3d12_new(
      record_gpu_capture_d3d12_t *c, const nvenc_d3d12_config_t *e,
      const record_gpu_output_config_t *o, const char *p)
{ (void)c; (void)e; (void)o; (void)p; return NULL; }
record_gpu_dispatch_d3d12_t *record_gpu_dispatch_d3d12_new_owned(
      record_gpu_capture_d3d12_t *c, const nvenc_d3d12_config_t *e,
      const record_gpu_output_config_t *o, const char *p)
{ (void)c; (void)e; (void)o; (void)p; return NULL; }
bool record_gpu_dispatch_d3d12_video_reap(record_gpu_dispatch_d3d12_t *j)
{ (void)j; return false; }
int record_gpu_dispatch_d3d12_video(record_gpu_dispatch_d3d12_t *j,
      void *s, unsigned t, unsigned x, unsigned y, void *f, uint64_t v,
      uint64_t p, uint64_t d, bool k, uint64_t *r)
{ (void)j; (void)s; (void)t; (void)x; (void)y; (void)f; (void)v; (void)p; (void)d; (void)k; if (r) *r = 0; return RECORD_GPU_QUEUE_ERROR; }
int record_gpu_dispatch_d3d12_audio(record_gpu_dispatch_d3d12_t *j, const int16_t *s, size_t n)
{ (void)j; (void)s; (void)n; return RECORD_GPU_OUTPUT_ERROR; }
bool record_gpu_dispatch_d3d12_video_finish(record_gpu_dispatch_d3d12_t *j) { (void)j; return false; }
bool record_gpu_dispatch_d3d12_audio_finish(record_gpu_dispatch_d3d12_t *j) { (void)j; return false; }
void record_gpu_dispatch_d3d12_cancel(record_gpu_dispatch_d3d12_t *j) { (void)j; }
enum record_gpu_dispatch_state record_gpu_dispatch_d3d12_status(
      const record_gpu_dispatch_d3d12_t *j, enum record_gpu_session_error *e, uint32_t *f, uint32_t *s)
{ (void)j; if (e) *e = RECORD_GPU_SESSION_ERROR_STARTUP; if (f) *f = 0; if (s) *s = 0; return RECORD_GPU_DISPATCH_FAILED; }
bool record_gpu_dispatch_d3d12_free(record_gpu_dispatch_d3d12_t *j) { return j == NULL; }
#endif
#endif
