/* A stand-in OpenXR API layer for loader_threads_test: it takes its
 * place in the chain the loader builds, hands everything on to the
 * layer or the runtime below it, and puts its mark on xrStubTrace as
 * that call returns, so the test reads the order of the chain. Built
 * twice, as layer 1 and layer 2. */

#include <stdint.h>
#include <string.h>

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#if defined(_WIN32)
#define STUB_EXPORT __declspec(dllexport)
#else
#define STUB_EXPORT __attribute__((visibility("default")))
#endif

#ifndef STUB_LAYER_ID
#define STUB_LAYER_ID 1
#endif
#ifndef STUB_LAYER_NEGOTIATE
#define STUB_LAYER_NEGOTIATE xrNegotiateLoaderApiLayerInterface
#endif

typedef XrResult (XRAPI_PTR *stub_trace_t)(XrInstance instance,
      uint32_t *trace);

/* The next layer's, or the runtime's. */
static PFN_xrGetInstanceProcAddr stub_next;

static XRAPI_ATTR XrResult XRAPI_CALL stub_Trace(XrInstance instance,
      uint32_t *trace)
{
   stub_trace_t next = NULL;
   XrResult res      = stub_next(instance, "xrStubTrace",
         (PFN_xrVoidFunction*)&next);
   if (XR_FAILED(res) || !next)
      return XR_ERROR_FUNCTION_UNSUPPORTED;
   if (XR_FAILED(res = next(instance, trace)))
      return res;
   *trace = *trace * 10 + STUB_LAYER_ID;
   return XR_SUCCESS;
}

static XRAPI_ATTR XrResult XRAPI_CALL stub_GetInstanceProcAddr(
      XrInstance instance, const char *name, PFN_xrVoidFunction *fn)
{
   if (!strcmp(name, "xrStubTrace"))
   {
      *fn = (PFN_xrVoidFunction)stub_Trace;
      return XR_SUCCESS;
   }
   return stub_next(instance, name, fn);
}

static XRAPI_ATTR XrResult XRAPI_CALL stub_CreateApiLayerInstance(
      const XrInstanceCreateInfo *info,
      const struct XrApiLayerCreateInfo *layer_info, XrInstance *instance)
{
   XrApiLayerCreateInfo below;
   const XrApiLayerNextInfo *next;
   if (     !layer_info
         || layer_info->structType
            != XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO
         || !(next = layer_info->nextInfo)
         || next->structType
            != XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO
         || !next->nextGetInstanceProcAddr
         || !next->nextCreateApiLayerInstance)
      return XR_ERROR_INITIALIZATION_FAILED;
   stub_next      = next->nextGetInstanceProcAddr;
   below          = *layer_info;
   below.nextInfo = next->next;
   return next->nextCreateApiLayerInstance(info, &below, instance);
}

STUB_EXPORT XRAPI_ATTR XrResult XRAPI_CALL STUB_LAYER_NEGOTIATE(
      const XrNegotiateLoaderInfo *li, const char *layer_name,
      XrNegotiateApiLayerRequest *req)
{
   if (     !li || !req || !layer_name
         || li->structType  != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO
         || req->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST
         || li->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION
         || li->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION)
      return XR_ERROR_INITIALIZATION_FAILED;
   req->layerInterfaceVersion  = XR_CURRENT_LOADER_API_LAYER_VERSION;
   req->layerApiVersion        = XR_MAKE_VERSION(1, 0, 0);
   req->getInstanceProcAddr    = stub_GetInstanceProcAddr;
   req->createApiLayerInstance = stub_CreateApiLayerInstance;
   return XR_SUCCESS;
}
