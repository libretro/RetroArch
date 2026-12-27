/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include "capture_reference.h"
#include "../../../record/shaders/capture_metal_air.h"
/* The capture goes by the source where the binary is refused, and draws the
 * same: a refusal is only seen here. */
static void check_binary(id<MTLDevice> device)
{
   NSError *error=nil;
   dispatch_data_t data=dispatch_data_create(record_capture_metal_air,sizeof(record_capture_metal_air),NULL,^{});
   id<MTLLibrary> library=[device newLibraryWithData:data error:&error];
   id<MTLFunction> function=[library newFunctionWithName:@"main0"];
   id<MTLComputePipelineState> pipeline=function?[device newComputePipelineStateWithFunction:function error:&error]:nil;
   if (!pipeline)
      fprintf(stderr,"The capture kernel's binary was refused: %s\n",
            error?[[error localizedDescription] UTF8String]:"no function in it");
   assert(pipeline);
#if !__has_feature(objc_arc)
   dispatch_release(data);
#endif
   RARCH_RELEASE(pipeline); RARCH_RELEASE(function); RARCH_RELEASE(library);
}
static void test(id<MTLDevice> device,unsigned depth,unsigned mode,bool reverse)
{
   CVPixelBufferRef images[2]={NULL,NULL};
   void *buffers[2];
   record_gpu_capture_metal_t *capture;
   NSDictionary *attrs=@{(__bridge NSString*)kCVPixelBufferMetalCompatibilityKey:@YES,
         (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}};
   id<MTLCommandQueue> queue=[device newCommandQueue];
   id<MTLTexture> source=source_new(device,mode,reverse);
   id<MTLCommandBuffer> commands=[queue commandBuffer];
   unsigned i,peak=0;
   assert(queue && commands);
   for (i=0;i<2;i++)
   {
      assert(!CVPixelBufferCreate(NULL,WIDTH,HEIGHT,depth==10
               ?kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
               (__bridge CFDictionaryRef)attrs,&images[i])); buffers[i]=images[i];
   }
   capture=record_gpu_capture_metal_new((__bridge void*)device,buffers,2,WIDTH,HEIGHT,depth,mode); if (!capture) diagnose_shader(device);
      assert(capture);
   assert(record_gpu_capture_metal_encode(capture,2,(__bridge void*)commands,(__bridge void*)source,2,2)==-1);
   assert(record_gpu_capture_metal_encode(capture,0,(__bridge void*)commands,(__bridge void*)source,SOURCE_W,2)==-1);
   for (i=0;i<2;i++)
   {
      assert(!record_gpu_capture_metal_buffer(capture,i));
      assert(record_gpu_capture_metal_encode(capture,i,(__bridge void*)commands,(__bridge void*)source,2,2)==1);
      assert(!record_gpu_capture_metal_ready(capture,i));
      assert(!record_gpu_capture_metal_release(capture,i));
      assert(record_gpu_capture_metal_encode(capture,i,(__bridge void*)commands,(__bridge void*)source,2,2)==0);
   }
   assert(!record_gpu_capture_metal_free(capture));
   [commands commit]; [commands waitUntilCompleted]; /* Oracle only. */
   assert(commands.status==MTLCommandBufferStatusCompleted);
   for (i=0;i<2;i++)
   {
      unsigned error;
      assert(record_gpu_capture_metal_ready(capture,i)==1);
      assert(record_gpu_capture_metal_buffer(capture,i)==images[i]);
      error=check_pixels(images[i],depth,mode); if (error>peak) peak=error;
      assert(!record_gpu_capture_metal_free(capture));
      assert(record_gpu_capture_metal_release(capture,i));
      assert(!record_gpu_capture_metal_release(capture,i));
   }
   assert(record_gpu_capture_metal_free(capture));
   for (i=0;i<2;i++) CVPixelBufferRelease(images[i]);
   RARCH_RELEASE(source); RARCH_RELEASE(queue);
   printf("PASS: Metal capture depth=%u mode=%u reverse=%u crop/two-slot lifetime, peak=%u\n",depth,mode,reverse,peak);
}
int main(void)
{
   unsigned source;
   @autoreleasepool
   {
      id<MTLDevice> device=MTLCreateSystemDefaultDevice();
      if (!device) { puts("SKIP: no native Metal device"); return 77; }
      check_binary(device);
      for (source=0;source<2;source++)
      {
         setenv("RETROARCH_METAL_AIR",source?"0":"1",1);
         puts(source?"By the kernel's source:":"By the kernel's binary:");
         test(device,8,0,false); test(device,8,0,true);
         test(device,10,0,false); test(device,10,1,false); test(device,10,1,true); test(device,10,2,false);
      }
      RARCH_RELEASE(device);
   }
   return 0;
}
