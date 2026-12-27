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

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>

#include <boolean.h>
#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <string/stdstring.h>
#include <retro_atomic.h>
#include <features/features_cpu.h>
#include <retro_timers.h>
#include <encodings/utf.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "openxr_runtime.h"
#include "../../msg_hash.h"
#include "../../runloop.h"
#include "../../verbosity.h"
#include "openxr_session.h"
#include "openxr_tracking.h"
#include "openxr_host.h"
#include "../video_xr.h"
#include "openxr_swapchain.h"
#include "../video_defines.h"
#include "../video_driver.h"
#include "openxr_frame.h"
#include "../font_driver.h"

/* Sessions any host made, so a reinit's next session is another. */
static int openxr_host_sessions;
/* The last stopped host's, for the next to start after a reinit. */
static openxr_host_kept_t openxr_host_record;

/* A new session's frame loop holds nothing, whatever the input does:
 * its own copy is cleared and what is published now is passed over,
 * the main thread staying the one writer of the grabs. */
static const openxr_grabs_t openxr_frame_no_grabs = {0};
static const openxr_aims_t openxr_frame_no_aims = {0};

static openxr_input_hooks_t openxr_frame_input_hooks;

/* ---- openxr_runtime ---- */

/* The Steam Frame's controllers; newer than the bundled headers. */
#define OPENXR_FRAME_EXT "XR_VALVE_frame_controller_interaction"

PFN_xrVoidFunction openxr_runtime_proc(const openxr_runtime_t *rt,
      const char *name)
{
   PFN_xrVoidFunction fn = NULL;
   if (rt->GetInstanceProcAddr(rt->instance, name, &fn) != XR_SUCCESS)
      return NULL;
   return fn;
}

void openxr_runtime_notify(unsigned msg)
{
   const char *s = msg_hash_to_str((enum msg_hash_enums)msg);
   runloop_msg_queue_push(s, strlen(s), 2, 240, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}

static bool openxr_runtime_has_extension(
      PFN_xrEnumerateInstanceExtensionProperties enum_exts,
      uint32_t count, const char *name)
{
   uint32_t i;
   bool found                   = false;
   XrExtensionProperties *props = (XrExtensionProperties*)
      calloc(count, sizeof(*props));
   if (!props)
      return false;
   for (i = 0; i < count; i++)
      props[i].type = XR_TYPE_EXTENSION_PROPERTIES;
   if (XR_SUCCEEDED(enum_exts(NULL, count, &count, props)))
      for (i = 0; i < count && !found; i++)
         found = string_is_equal(props[i].extensionName, name);
   free(props);
   return found;
}

/* Before anything else is asked of the loader. */
static bool openxr_runtime_start_loader(openxr_runtime_t *rt)
{
   XrResult res;
   PFN_xrInitializeLoaderKHR init = NULL;
   if (     XR_FAILED(res = rt->GetInstanceProcAddr(XR_NULL_HANDLE,
               "xrInitializeLoaderKHR", (PFN_xrVoidFunction*)&init))
         || !init
         || XR_FAILED(res = init(rt->platform.loader)))
   {
      RARCH_WARN("[OpenXR] The loader could not be started (%d).\n",
            (int)res);
      return false;
   }
   return true;
}

/* An optional extension the runtime has, while there is room for it. */
static bool openxr_runtime_want_extension(
      PFN_xrEnumerateInstanceExtensionProperties enum_exts, uint32_t count,
      const char **exts, uint32_t *num_exts, uint32_t cap, const char *name)
{
   if (!openxr_runtime_has_extension(enum_exts, count, name))
      return false;
   if (*num_exts >= cap)
   {
      RARCH_WARN("[OpenXR] No room to enable %s.\n", name);
      return false;
   }
   exts[(*num_exts)++] = name;
   return true;
}

#define OPENXR_RUNTIME_WANT(name) openxr_runtime_want_extension(enum_exts, \
      count, exts, &num_exts, cap, (name))

enum openxr_runtime_result openxr_runtime_create_instance(
      openxr_runtime_t *rt, PFN_xrGetInstanceProcAddr get_proc,
      const char *graphics_ext)
{
   XrResult res;
   uint32_t count = 0;
   uint32_t num_exts;
   uint32_t cap;
   /* The graphics and binding extensions, then the optional ones. */
   const char *exts[10];
   XrInstanceCreateInfo ici;
   PFN_xrEnumerateInstanceExtensionProperties enum_exts;
   PFN_xrCreateInstance create_instance;

   rt->GetInstanceProcAddr = get_proc;
   if (rt->platform.loader && !openxr_runtime_start_loader(rt))
      return OPENXR_RUNTIME_UNAVAILABLE;
   enum_exts       = (PFN_xrEnumerateInstanceExtensionProperties)
      openxr_runtime_proc(rt, "xrEnumerateInstanceExtensionProperties");
   create_instance = (PFN_xrCreateInstance)
      openxr_runtime_proc(rt, "xrCreateInstance");
   if (!enum_exts || !create_instance)
   {
      RARCH_WARN("[OpenXR] No runtime (the loader lacks xrCreateInstance or xrEnumerateInstanceExtensionProperties).\n");
      return OPENXR_RUNTIME_UNAVAILABLE;
   }
   if (XR_FAILED(res = enum_exts(NULL, 0, &count, NULL)))
   {
      RARCH_WARN("[OpenXR] No runtime (xrEnumerateInstanceExtensionProperties: %d).\n",
            (int)res);
      return OPENXR_RUNTIME_UNAVAILABLE;
   }
   if (!openxr_runtime_has_extension(enum_exts, count, graphics_ext))
   {
      RARCH_WARN("[OpenXR] The runtime lacks %s.\n", graphics_ext);
      return OPENXR_RUNTIME_UNAVAILABLE;
   }
   exts[0]  = graphics_ext;
   num_exts = 1;
   if (     rt->binding_ext
         && !string_is_equal(rt->binding_ext, graphics_ext))
   {
      if (!openxr_runtime_has_extension(enum_exts, count, rt->binding_ext))
      {
         RARCH_WARN("[OpenXR] The runtime lacks %s.\n", rt->binding_ext);
         return OPENXR_RUNTIME_UNAVAILABLE;
      }
      exts[num_exts++] = rt->binding_ext;
   }
   /* The platform's goes last, its room kept. */
   cap = (uint32_t)ARRAY_SIZE(exts) - (rt->platform.instance_ext ? 1 : 0);
   rt->frame_controller = OPENXR_RUNTIME_WANT(OPENXR_FRAME_EXT);
   rt->refresh_ext      = OPENXR_RUNTIME_WANT(
         XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
   /* The hands for a core's RETRO_ENVIRONMENT_GET_VR_CONTROLLER_POSES:
    * the palm pose, and the joints where the headset sees them. */
   rt->palm_pose        = OPENXR_RUNTIME_WANT(
         XR_EXT_PALM_POSE_EXTENSION_NAME);
   rt->hand_tracking    = OPENXR_RUNTIME_WANT(
         XR_EXT_HAND_TRACKING_EXTENSION_NAME);
   if (rt->hand_tracking)
      rt->hand_data_source = OPENXR_RUNTIME_WANT(
            XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);
   /* To ask for the clocks a core's frame needs: see
    * openxr_frame_ask_perf. */
   rt->perf_settings    = OPENXR_RUNTIME_WANT(
         XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
   cap = (uint32_t)ARRAY_SIZE(exts);
   if (rt->platform.instance_ext)
      OPENXR_RUNTIME_WANT(rt->platform.instance_ext);

   ici.type                               = XR_TYPE_INSTANCE_CREATE_INFO;
   ici.createFlags                        = 0;
   ici.applicationInfo.applicationVersion = 0;
   ici.applicationInfo.engineVersion      = 0;
   ici.enabledApiLayerCount               = 0;
   ici.enabledApiLayerNames               = NULL;
   ici.next                               = rt->platform.instance_next;
   strlcpy(ici.applicationInfo.applicationName, "RetroArch",
         sizeof(ici.applicationInfo.applicationName));
   strlcpy(ici.applicationInfo.engineName, "RetroArch",
         sizeof(ici.applicationInfo.engineName));
   ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
   ici.enabledExtensionCount      = num_exts;
   ici.enabledExtensionNames      = exts;
   if (XR_FAILED(res = create_instance(&ici, &rt->instance)))
   {
      RARCH_WARN("[OpenXR] No runtime (xrCreateInstance: %d).\n", (int)res);
      rt->instance = XR_NULL_HANDLE;
      return OPENXR_RUNTIME_UNAVAILABLE;
   }
   if (!OPENXR_FN(rt, rt, DestroyInstance))
   {
      RARCH_ERR("[OpenXR] The runtime lacks functions headset output needs.\n");
      return OPENXR_RUNTIME_FAILED;
   }
   /* Without them the rate is still measured, never asked for. */
   if (     rt->refresh_ext
         && (  !OPENXR_FN(rt, rt, EnumerateDisplayRefreshRatesFB)
            || !OPENXR_FN(rt, rt, RequestDisplayRefreshRateFB)))
      rt->refresh_ext = false;
   if (     rt->perf_settings
         && !OPENXR_FN(rt, rt, PerfSettingsSetPerformanceLevelEXT))
      rt->perf_settings = false;
   return OPENXR_RUNTIME_OK;
}

enum openxr_runtime_result openxr_runtime_find_system(openxr_runtime_t *rt)
{
   XrResult res;
   uint32_t count = 0;
   XrSystemGetInfo sgi;
   XrSystemProperties props;
   XrSystemHandTrackingPropertiesEXT hand_props;
   XrViewConfigurationView views[2];
   XrEnvironmentBlendMode modes[8];
   PFN_xrGetSystem get_system;
   PFN_xrGetSystemProperties get_system_properties;
   PFN_xrEnumerateViewConfigurationViews enum_views;
   PFN_xrEnumerateEnvironmentBlendModes enum_modes;

   get_system            = (PFN_xrGetSystem)
      openxr_runtime_proc(rt, "xrGetSystem");
   get_system_properties = (PFN_xrGetSystemProperties)
      openxr_runtime_proc(rt, "xrGetSystemProperties");
   enum_views            = (PFN_xrEnumerateViewConfigurationViews)
      openxr_runtime_proc(rt, "xrEnumerateViewConfigurationViews");
   enum_modes            = (PFN_xrEnumerateEnvironmentBlendModes)
      openxr_runtime_proc(rt, "xrEnumerateEnvironmentBlendModes");
   if (!get_system || !get_system_properties || !enum_views || !enum_modes)
   {
      RARCH_ERR("[OpenXR] The runtime lacks functions headset output needs.\n");
      return OPENXR_RUNTIME_FAILED;
   }

   sgi.type       = XR_TYPE_SYSTEM_GET_INFO;
   sgi.next       = NULL;
   sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
   if (XR_FAILED(res = get_system(rt->instance, &sgi, &rt->system)))
   {
      RARCH_WARN("[OpenXR] No headset (xrGetSystem: %d).\n", (int)res);
      return OPENXR_RUNTIME_UNAVAILABLE;
   }

   rt->max_dim    = 4096;
   rt->max_width  = 0;
   rt->max_layers = XR_MIN_COMPOSITION_LAYERS_SUPPORTED;
   props.type      = XR_TYPE_SYSTEM_PROPERTIES;
   props.next      = NULL;
   hand_props.type = XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT;
   hand_props.next = NULL;
   if (rt->hand_tracking)
      props.next   = &hand_props;
   if (XR_SUCCEEDED(get_system_properties(rt->instance, rt->system, &props)))
   {
      uint32_t mw = props.graphicsProperties.maxSwapchainImageWidth;
      uint32_t mh = props.graphicsProperties.maxSwapchainImageHeight;
      rt->max_width = mw;
      if (mw && mw < rt->max_dim)
         rt->max_dim = mw;
      if (mh && mh < rt->max_dim)
         rt->max_dim = mh;
      if (props.graphicsProperties.maxLayerCount)
         rt->max_layers = props.graphicsProperties.maxLayerCount;
      if (rt->hand_tracking && !hand_props.supportsHandTracking)
         rt->hand_tracking = false;
      RARCH_LOG("[OpenXR] Headset: %s.\n", props.systemName);
   }

   views[0].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
   views[0].next = NULL;
   views[1].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
   views[1].next = NULL;
   count         = 0;
   if (     XR_FAILED(enum_views(rt->instance, rt->system,
               XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &count, views))
         || count < 1)
   {
      RARCH_WARN("[OpenXR] No headset (no stereo view configuration).\n");
      return OPENXR_RUNTIME_UNAVAILABLE;
   }
   rt->rec_width  = views[0].recommendedImageRectWidth;
   rt->rec_height = views[0].recommendedImageRectHeight;

   count          = 0;
   rt->blend_mode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
   if (     XR_SUCCEEDED(enum_modes(rt->instance, rt->system,
               XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &count, modes))
         && count)
   {
      uint32_t i;
      /* A runtime with passthrough may list a blend first. */
      rt->blend_mode = modes[0];
      for (i = 0; i < count && i < 8; i++)
         if (modes[i] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE)
            rt->blend_mode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
   }
   return OPENXR_RUNTIME_OK;
}

void openxr_runtime_deinit(openxr_runtime_t *rt)
{
   if (rt->instance && rt->DestroyInstance)
      rt->DestroyInstance(rt->instance);
   rt->instance = XR_NULL_HANDLE;
}

/* ---- openxr_session ---- */

const char *openxr_session_state_name(XrSessionState state)
{
   switch (state)
   {
      case XR_SESSION_STATE_IDLE:
         return "idle";
      case XR_SESSION_STATE_READY:
         return "ready";
      case XR_SESSION_STATE_SYNCHRONIZED:
         return "synchronized";
      case XR_SESSION_STATE_VISIBLE:
         return "visible";
      case XR_SESSION_STATE_FOCUSED:
         return "focused";
      case XR_SESSION_STATE_STOPPING:
         return "stopping";
      case XR_SESSION_STATE_LOSS_PENDING:
         return "loss pending";
      case XR_SESSION_STATE_EXITING:
         return "exiting";
      default:
         break;
   }
   return "unknown";
}

void openxr_session_end(openxr_session_t *s, bool instance_lost)
{
   retro_atomic_store_release_int(&s->running, 0);
   if (instance_lost)
      s->lost = true;
   if (retro_atomic_load_acquire_int(&s->ended))
      return;
   retro_atomic_store_release_int(&s->ended, 1);
   retro_atomic_store_release_int(&s->alive, 0);
   if (s->hooks.ended)
      s->hooks.ended(s->hooks.user);
}

void openxr_session_lock(openxr_session_t *s)
{
   if (s->hooks.lock)
      s->hooks.lock(s->hooks.user);
}

void openxr_session_unlock(openxr_session_t *s)
{
   if (s->hooks.unlock)
      s->hooks.unlock(s->hooks.user);
}

static void openxr_session_state(openxr_session_t *s, XrSessionState state)
{
   XrResult res;
   retro_atomic_store_release_int(&s->state, (int)state);
   RARCH_LOG("[OpenXR] Session %s.\n", openxr_session_state_name(state));
   if (s->hooks.state_changed)
      s->hooks.state_changed(s->hooks.user, state);
   switch (state)
   {
      case XR_SESSION_STATE_READY:
         {
            XrSessionBeginInfo bi;
            bi.type                         = XR_TYPE_SESSION_BEGIN_INFO;
            bi.next                         = NULL;
            bi.primaryViewConfigurationType =
               XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            openxr_session_lock(s);
            res = s->BeginSession(s->session, &bi);
            openxr_session_unlock(s);
            if (XR_SUCCEEDED(res))
               retro_atomic_store_release_int(&s->running, 1);
            else
               RARCH_ERR("[OpenXR] xrBeginSession failed (%d).\n", (int)res);
         }
         break;
      case XR_SESSION_STATE_STOPPING:
         openxr_session_lock(s);
         s->EndSession(s->session);
         openxr_session_unlock(s);
         retro_atomic_store_release_int(&s->running, 0);
         break;
      case XR_SESSION_STATE_EXITING:
         openxr_session_end(s, false);
         if (s->hooks.exiting)
            s->hooks.exiting(s->hooks.user);
         break;
      case XR_SESSION_STATE_LOSS_PENDING:
         openxr_session_end(s, false);
         break;
      default:
         break;
   }
}

bool openxr_session_next_event(openxr_session_t *s, openxr_event_t *e)
{
   XrResult res;
   XrEventDataBuffer ev;
   for (;;)
   {
      ev.type = XR_TYPE_EVENT_DATA_BUFFER;
      ev.next = NULL;
      res     = s->PollEvent(s->rt->instance, &ev);
      memset(e, 0, sizeof(*e));
      if (res == XR_ERROR_INSTANCE_LOST)
      {
         e->kind = OPENXR_EVENT_INSTANCE_LOST;
         return true;
      }
      if (res != XR_SUCCESS)
         return false;
      switch (ev.type)
      {
         case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
            {
               const XrEventDataReferenceSpaceChangePending *sc =
                  (const XrEventDataReferenceSpaceChangePending*)&ev;
               e->kind    = OPENXR_EVENT_SPACE_CHANGE;
               e->session = sc->session;
               e->value   = (int)sc->referenceSpaceType;
            }
            return true;
         case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED:
            {
               const XrEventDataSessionStateChanged *sc =
                  (const XrEventDataSessionStateChanged*)&ev;
               e->kind    = OPENXR_EVENT_STATE;
               e->session = sc->session;
               e->value   = (int)sc->state;
            }
            return true;
         case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
            e->kind = OPENXR_EVENT_LOSS_PENDING;
            return true;
         case XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB:
            {
               const XrEventDataDisplayRefreshRateChangedFB *rc =
                  (const XrEventDataDisplayRefreshRateChangedFB*)&ev;
               e->kind    = OPENXR_EVENT_REFRESH_RATE;
               e->from_hz = rc->fromDisplayRefreshRate;
               e->to_hz   = rc->toDisplayRefreshRate;
            }
            return true;
         default:
            break;
      }
   }
}

void openxr_session_apply(openxr_session_t *s, const openxr_event_t *e)
{
   switch (e->kind)
   {
      case OPENXR_EVENT_INSTANCE_LOST:
      case OPENXR_EVENT_LOSS_PENDING:
         openxr_session_end(s, true);
         break;
      case OPENXR_EVENT_SPACE_CHANGE:
         if (e->session != s->session)
            break;
         if (     e->value == (int)XR_REFERENCE_SPACE_TYPE_LOCAL
               && s->hooks.local_changed)
            s->hooks.local_changed(s->hooks.user);
         else if (e->value == (int)XR_REFERENCE_SPACE_TYPE_STAGE
               && s->hooks.stage_changed)
            s->hooks.stage_changed(s->hooks.user);
         break;
      case OPENXR_EVENT_STATE:
         /* A session destroyed for a new one may have some queued. */
         if (e->session == s->session)
            openxr_session_state(s, (XrSessionState)e->value);
         break;
      case OPENXR_EVENT_REFRESH_RATE:
         RARCH_LOG("[OpenXR] The headset changed from %.2f to %.2f Hz.\n",
               e->from_hz, e->to_hz);
         break;
   }
}

void openxr_session_poll(openxr_session_t *s)
{
   openxr_event_t e;
   while (openxr_session_next_event(s, &e))
   {
      openxr_session_apply(s, &e);
      if (e.kind == OPENXR_EVENT_INSTANCE_LOST)
         break;
   }
}

bool openxr_session_load(openxr_session_t *s, const openxr_runtime_t *rt)
{
   s->rt = rt;
   return OPENXR_FN(rt, s, PollEvent)
       && OPENXR_FN(rt, s, CreateSession)
       && OPENXR_FN(rt, s, DestroySession)
       && OPENXR_FN(rt, s, BeginSession)
       && OPENXR_FN(rt, s, EndSession)
       && OPENXR_FN(rt, s, CreateReferenceSpace)
       && OPENXR_FN(rt, s, DestroySpace)
       && OPENXR_FN(rt, s, LocateViews)
       && OPENXR_FN(rt, s, LocateSpace);
}

bool openxr_session_create(openxr_session_t *s, const void *graphics_binding)
{
   XrResult res;
   XrSessionCreateInfo sci;
   XrReferenceSpaceCreateInfo rci;

   sci.type        = XR_TYPE_SESSION_CREATE_INFO;
   sci.next        = graphics_binding;
   sci.createFlags = 0;
   sci.systemId    = s->rt->system;
   if (XR_FAILED(res = s->CreateSession(s->rt->instance, &sci, &s->session)))
   {
      RARCH_ERR("[OpenXR] xrCreateSession failed (%d).\n", (int)res);
      s->session = XR_NULL_HANDLE;
      return false;
   }

   rci.type                               = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
   rci.next                               = NULL;
   rci.poseInReferenceSpace.orientation.x = 0.0f;
   rci.poseInReferenceSpace.orientation.y = 0.0f;
   rci.poseInReferenceSpace.orientation.z = 0.0f;
   rci.poseInReferenceSpace.position.x    = 0.0f;
   rci.poseInReferenceSpace.position.y    = 0.0f;
   rci.poseInReferenceSpace.position.z    = 0.0f;
   rci.referenceSpaceType                 = XR_REFERENCE_SPACE_TYPE_LOCAL;
   rci.poseInReferenceSpace.orientation.w = 1.0f;
   if (XR_FAILED(res = s->CreateReferenceSpace(s->session, &rci,
               &s->local_space)))
   {
      RARCH_ERR("[OpenXR] No LOCAL space (%d).\n", (int)res);
      s->local_space = XR_NULL_HANDLE;
      goto error;
   }
   rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
   if (XR_FAILED(res = s->CreateReferenceSpace(s->session, &rci,
               &s->view_space)))
   {
      RARCH_ERR("[OpenXR] No VIEW space (%d).\n", (int)res);
      s->view_space = XR_NULL_HANDLE;
      goto error;
   }
   return true;

error:
   if (s->local_space)
      s->DestroySpace(s->local_space);
   s->local_space = XR_NULL_HANDLE;
   s->DestroySession(s->session);
   s->session     = XR_NULL_HANDLE;
   return false;
}

void openxr_session_destroy(openxr_session_t *s)
{
   openxr_track_t *t;
   openxr_session_take_track(s);
   if ((t = (openxr_track_t*)retro_atomic_exchange_ptr(&s->track, NULL)))
   {
      s->DestroySpace(t->space);
      free(t);
   }
   s->carry_from = s->carry_to = 0;
   if (s->view_space)
      s->DestroySpace(s->view_space);
   if (s->local_space)
      s->DestroySpace(s->local_space);
   if (s->session)
      s->DestroySession(s->session);
   s->track_space = XR_NULL_HANDLE;
   s->view_space  = XR_NULL_HANDLE;
   s->local_space = XR_NULL_HANDLE;
   s->session     = XR_NULL_HANDLE;
}

bool openxr_session_swap_track_space(openxr_session_t *s,
      enum retro_vr_reference_space *space, const XrPosef *origin,
      void (*swapped)(void *user, int from, int to), void *user)
{
   XrResult res;
   XrReferenceSpaceCreateInfo rci;
   openxr_track_t *t, *old;
   XrSpace fresh                     = XR_NULL_HANDLE;
   enum retro_vr_reference_space got = RETRO_VR_REFERENCE_SPACE_LOCAL;
   bool stage_failed                 = false;
   int from                          = retro_atomic_load_acquire_int(
         &s->track_seq);

   if (!s->session)
      return false;
   rci.type                               = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
   rci.next                               = NULL;
   rci.poseInReferenceSpace.orientation.x = 0.0f;
   rci.poseInReferenceSpace.orientation.y = 0.0f;
   rci.poseInReferenceSpace.orientation.z = 0.0f;
   rci.poseInReferenceSpace.position.x    = 0.0f;
   rci.poseInReferenceSpace.position.y    = 0.0f;
   rci.poseInReferenceSpace.position.z    = 0.0f;
   if (*space == RETRO_VR_REFERENCE_SPACE_STAGE)
   {
      rci.referenceSpaceType                 = XR_REFERENCE_SPACE_TYPE_STAGE;
      rci.poseInReferenceSpace.orientation.w = 1.0f;
      if (XR_SUCCEEDED(s->CreateReferenceSpace(s->session, &rci, &fresh)))
         got = RETRO_VR_REFERENCE_SPACE_STAGE;
      else
      {
         fresh        = XR_NULL_HANDLE;
         stage_failed = true;
      }
   }
   if (!fresh)
   {
      rci.referenceSpaceType   = XR_REFERENCE_SPACE_TYPE_LOCAL;
      rci.poseInReferenceSpace = *origin;
      if (XR_FAILED(res = s->CreateReferenceSpace(s->session, &rci, &fresh)))
      {
         RARCH_ERR("[OpenXR] No space for tracked content (%d).\n", (int)res);
         return false;
      }
      if (stage_failed)
         RARCH_WARN("[OpenXR] No STAGE space: tracked content is seated.\n");
   }
   if (!(t = (openxr_track_t*)malloc(sizeof(*t))))
   {
      s->DestroySpace(fresh);
      return false;
   }
   /* Consecutive carries make one range. */
   if (swapped)
   {
      if (from != s->carry_to)
         s->carry_from = from;
      s->carry_to = from + 1;
   }
   t->space       = fresh;
   t->origin      = *origin;
   t->seq         = from + 1;
   t->carry_from  = s->carry_from;
   t->carry_to    = s->carry_to;
   t->local       = (got == RETRO_VR_REFERENCE_SPACE_LOCAL);
   s->track_space = fresh;
   retro_atomic_store_release_int(&s->track_seq, from + 1);
   /* The frame loop may be submitting in the old one: it goes at that
    * thread's next frame, which takes this one. */
   if ((old = (openxr_track_t*)retro_atomic_exchange_ptr(&s->track, t)))
      mpsc_stack_push(&s->track_retired, &old->park);
   if (swapped)
      swapped(user, from, from + 1);
   *space = got;
   return true;
}

const openxr_track_t *openxr_session_take_track(openxr_session_t *s)
{
   mpsc_stack_node_t *n = mpsc_stack_drain(&s->track_retired);
   while (n)
   {
      openxr_track_t *t = (openxr_track_t*)n;
      n                 = n->next;
      s->DestroySpace(t->space);
      free(t);
   }
   return (const openxr_track_t*)retro_atomic_load_acquire_ptr(&s->track);
}

/* Keeps lost: a lost instance cannot make a new session. */
void openxr_session_reset(openxr_session_t *s)
{
   openxr_session_destroy(s);
   retro_atomic_store_release_int(&s->ended, 0);
   retro_atomic_store_release_int(&s->state, XR_SESSION_STATE_UNKNOWN);
}

void openxr_session_set_alive(openxr_session_t *s, bool alive)
{
   retro_atomic_store_release_int(&s->alive, alive ? 1 : 0);
}

bool openxr_session_alive(openxr_session_t *s)
{
   return retro_atomic_load_acquire_int(&s->alive) != 0;
}

bool openxr_session_ended(openxr_session_t *s)
{
   return retro_atomic_load_acquire_int(&s->ended) != 0;
}

bool openxr_session_running(openxr_session_t *s)
{
   return retro_atomic_load_acquire_int(&s->running) != 0;
}

bool openxr_session_focused(openxr_session_t *s)
{
   return retro_atomic_load_acquire_int(&s->alive)
      && retro_atomic_load_acquire_int(&s->state) == XR_SESSION_STATE_FOCUSED;
}

bool openxr_session_visible(openxr_session_t *s)
{
   int state = retro_atomic_load_acquire_int(&s->state);
   return retro_atomic_load_acquire_int(&s->alive)
      && (   state == XR_SESSION_STATE_VISIBLE
          || state == XR_SESSION_STATE_FOCUSED);
}

/* ---- openxr_tracking ---- */

void openxr_tracking_eye(const XrView *v, struct retro_vr_eye_state *out)
{
   out->position[0]    = v->pose.position.x;
   out->position[1]    = v->pose.position.y;
   out->position[2]    = v->pose.position.z;
   out->orientation[0] = v->pose.orientation.x;
   out->orientation[1] = v->pose.orientation.y;
   out->orientation[2] = v->pose.orientation.z;
   out->orientation[3] = v->pose.orientation.w;
   /* Magnitudes, as libretro.h has them: OpenXR's left and down
    * angles are negative. */
   out->fov_tan[0]     = (float)fabs(tan(v->fov.angleLeft));
   out->fov_tan[1]     = (float)fabs(tan(v->fov.angleRight));
   out->fov_tan[2]     = (float)fabs(tan(v->fov.angleUp));
   out->fov_tan[3]     = (float)fabs(tan(v->fov.angleDown));
}

bool openxr_tracking_sample(openxr_tracking_t *t, const openxr_session_t *s,
      XrSpace base, XrTime time)
{
   uint32_t n = 0;
   XrViewLocateInfo li;
   XrViewState vs;
   XrSpaceVelocity vel;
   XrSpaceLocation loc;

   t->valid = false;
   if (!s->session || !s->view_space || !base || time <= 0)
      return false;

   li.type                  = XR_TYPE_VIEW_LOCATE_INFO;
   li.next                  = NULL;
   li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
   li.displayTime           = time;
   li.space                 = base;
   vs.type = XR_TYPE_VIEW_STATE;
   vs.next = NULL;
   t->views[0].type         = XR_TYPE_VIEW;
   t->views[0].next         = NULL;
   t->views[1].type         = XR_TYPE_VIEW;
   t->views[1].next         = NULL;
   if (     s->LocateViews(s->session, &li, &vs, 2, &n, t->views) != XR_SUCCESS
         || n != 2
         || !(vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT))
      return false;

   vel.type = XR_TYPE_SPACE_VELOCITY;
   vel.next = NULL;
   loc.type = XR_TYPE_SPACE_LOCATION;
   loc.next = &vel;
   if (     s->LocateSpace(s->view_space, base, time, &loc) != XR_SUCCESS
         || !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
      return false;

   memset(&t->head, 0, sizeof(t->head));
   t->head.orientation[0] = loc.pose.orientation.x;
   t->head.orientation[1] = loc.pose.orientation.y;
   t->head.orientation[2] = loc.pose.orientation.z;
   t->head.orientation[3] = loc.pose.orientation.w;
   t->head.flags         |= RETRO_VR_HEAD_POSE_ORIENTATION_VALID;
   if (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)
   {
      t->head.position[0] = loc.pose.position.x;
      t->head.position[1] = loc.pose.position.y;
      t->head.position[2] = loc.pose.position.z;
      t->head.flags      |= RETRO_VR_HEAD_POSE_POSITION_VALID;
   }
   if (vel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT)
   {
      t->head.linear_velocity[0] = vel.linearVelocity.x;
      t->head.linear_velocity[1] = vel.linearVelocity.y;
      t->head.linear_velocity[2] = vel.linearVelocity.z;
   }
   if (vel.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT)
   {
      t->head.angular_velocity[0] = vel.angularVelocity.x;
      t->head.angular_velocity[1] = vel.angularVelocity.y;
      t->head.angular_velocity[2] = vel.angularVelocity.z;
   }
   if (vel.velocityFlags & (XR_SPACE_VELOCITY_LINEAR_VALID_BIT
            | XR_SPACE_VELOCITY_ANGULAR_VALID_BIT))
      t->head.flags |= RETRO_VR_HEAD_POSE_VELOCITY_VALID;

   t->valid = true;
   return true;
}

/* ---- openxr_host ---- */

void openxr_host_init(openxr_host_t *h, const openxr_runtime_t *rt,
      openxr_session_t *session, openxr_frame_t *frame)
{
   memset(h, 0, sizeof(*h));
   h->rt      = rt;
   h->session = session;
   h->frame   = frame;
}

void openxr_host_session_created(openxr_host_t *h)
{
   h->tracking.valid  = false;
   h->given_valid     = false;
   h->given_kept      = false;
   h->kept_pending    = false;
   h->stage_missing   = false;
   h->origin_changed  = h->track_made;
   h->session_serial  = ++openxr_host_sessions;
}

void openxr_host_stage_changed(openxr_host_t *h)
{
   retro_atomic_fetch_add_int(&h->stage_moves, 1);
}

/* A recenter's remake: what the core drew in the old seated space keeps
 * its poses in the new, so its world moves with the screens. The views
 * handed out move here; a projection already published carries with
 * the space the swap publishes. */
static void openxr_host_carry(void *user, int from, int to)
{
   openxr_host_t *h = (openxr_host_t*)user;
   unsigned i;
   if (h->given_seq == from)
      h->given_seq = to;
   for (i = 0; i < 4; i++)
      if (h->handed[i].seq == from)
         h->handed[i].seq = to;
}

static bool openxr_host_make_space(openxr_host_t *h,
      enum retro_vr_reference_space *space, bool carry)
{
   XrPosef origin;
   video_xr_pose_t anchor;
   /* For a STAGE ask too: a LOCAL fallback is at the anchor from the
    * first frame shown in it. */
   openxr_frame_get_anchor(h->frame, &anchor);
   origin.orientation.x = anchor.orientation.x;
   origin.orientation.y = anchor.orientation.y;
   origin.orientation.z = anchor.orientation.z;
   origin.orientation.w = anchor.orientation.w;
   origin.position.x    = anchor.position.x;
   origin.position.y    = anchor.position.y;
   origin.position.z    = anchor.position.z;
   return openxr_session_swap_track_space(h->session, space, &origin,
         carry ? openxr_host_carry : NULL, h);
}

/* The track space: a seated world at the anchor, so a recenter moves it
 * and the screens' Fixed and Lazy anchors together; a standing one where
 * the room puts it. */
static bool openxr_host_track_space(openxr_host_t *h, bool carry)
{
   enum retro_vr_reference_space space = h->track_asked;
   int recenters;
   int stage_moves;
   h->track_done = false;
   if (h->stage_missing)
      space = RETRO_VR_REFERENCE_SPACE_LOCAL;
   /* Counts from before the anchor is read: a later move is not lost. */
   recenters   = openxr_frame_recenters(h->frame);
   stage_moves = retro_atomic_load_acquire_int(&h->stage_moves);
   if (!openxr_host_make_space(h, &space, carry))
      return false;
   h->track_made = true;
   h->track_type = space;
   /* Seated for the session. */
   if (     space == RETRO_VR_REFERENCE_SPACE_LOCAL
         && h->track_asked == RETRO_VR_REFERENCE_SPACE_STAGE)
      h->stage_missing = true;
   h->track_recenters   = recenters;
   h->track_stage_moves = stage_moves;
   h->track_done        = true;
   return true;
}

bool openxr_host_sample(openxr_host_t *h, unsigned ahead,
      uint32_t *frame_flags)
{
   XrTime time;
   XrDuration period;
   int recenters;
   int stage;

   /* When the frame about to be built will be displayed. */
   time = openxr_frame_predicted_time(h->frame);
   if (time <= 0)
      return false;
   period = openxr_frame_period(h->frame);
   if (period > 0)
      time += period * (XrDuration)(1 + ahead);
   recenters = openxr_frame_recenters(h->frame);
   stage     = retro_atomic_load_acquire_int(&h->stage_moves);

   if (h->session->track_space)
   {
      bool stage_moved = h->track_type == RETRO_VR_REFERENCE_SPACE_STAGE
         && stage != h->track_stage_moves;
      if (recenters != h->track_recenters || stage_moved)
      {
         if (     recenters != h->track_recenters
               && h->track_type == RETRO_VR_REFERENCE_SPACE_LOCAL)
         {
            /* A failed remake is tried again at the next sample. */
            if (openxr_host_track_space(h, true))
               *frame_flags |= RETRO_VR_FRAME_RECENTERED;
         }
         else
         {
            *frame_flags        |= RETRO_VR_FRAME_RECENTERED;
            h->track_recenters   = recenters;
            h->track_stage_moves = stage;
         }
      }
   }
   if (!h->session->track_space && !openxr_host_track_space(h, false))
      return false;
   if (h->origin_changed)
   {
      *frame_flags     |= RETRO_VR_FRAME_RECENTERED;
      h->origin_changed = false;
   }
   h->tracking_seq = retro_atomic_load_acquire_int(&h->session->track_seq);
   h->tracking_time = time;
   return openxr_tracking_sample(&h->tracking, h->session,
         h->session->track_space, time);
}

/* The hands where the last sample put the head. */
bool openxr_host_locate_hands(openxr_host_t *h)
{
   if (!h->tracking.valid)
      return false;
   return openxr_frame_locate_hands(h->frame, h->session->track_space,
         h->tracking_time, &h->tracking.hands);
}

bool openxr_host_eye_state(openxr_host_t *h,
      struct retro_vr_eye_state out[2], unsigned *token)
{
   unsigned i;
   if (!h->tracking.valid)
      return false;
   openxr_tracking_eye(&h->tracking.views[0], &out[0]);
   openxr_tracking_eye(&h->tracking.views[1], &out[1]);
   i                      = h->handed_count & 3;
   h->handed[i].views[0]  = h->tracking.views[0];
   h->handed[i].views[1]  = h->tracking.views[1];
   h->handed[i].seq       = h->tracking_seq;
   *token                 = h->handed_count++;
   return true;
}

void openxr_host_give(openxr_host_t *h, unsigned token)
{
   unsigned i = token & 3;
   /* Overwritten since: four eyes handed out after it and none drawn */
   if (h->handed_count - token > 4)
      return;
   h->given[0]     = h->handed[i].views[0];
   h->given[1]     = h->handed[i].views[1];
   h->given_seq    = h->handed[i].seq;
   h->given_valid  = true;
   h->given_kept   = false;
   h->kept_pending = false;
}

bool openxr_host_head_pose(const openxr_host_t *h,
      struct retro_vr_head_pose *out)
{
   if (!h->tracking.valid)
      return false;
   *out = h->tracking.head;
   return true;
}

bool openxr_host_controller_poses(const openxr_host_t *h,
      struct retro_vr_controller_poses *out)
{
   if (!h->tracking.valid)
      return false;
   *out = h->tracking.hands;
   return true;
}

bool openxr_host_eye_size(const openxr_host_t *h, unsigned *width,
      unsigned *height)
{
   *width  = h->rt->rec_width;
   *height = h->rt->rec_height;
   return *width && *height;
}

bool openxr_host_set_space(openxr_host_t *h,
      enum retro_vr_reference_space *space, unsigned *width,
      unsigned *height)
{
   bool same = h->session->track_space && h->track_done
      && *space == h->track_asked
      && h->track_type == (h->stage_missing
         ? RETRO_VR_REFERENCE_SPACE_LOCAL : h->track_asked);
   h->track_asked  = *space;
   h->kept_pending = false;
   /* A remade space orphans the views given in it. */
   if (!same && !openxr_host_track_space(h, false))
      return false;
   *space = h->track_type;
   return openxr_host_eye_size(h, width, height);
}

void openxr_host_projection(const openxr_host_t *h, unsigned width,
      unsigned height, openxr_projection_t *out)
{
   memset(out, 0, sizeof(*out));
   if (!h->given_valid)
      return;
   out->pose[0]   = h->given[0].pose;
   out->pose[1]   = h->given[1].pose;
   out->fov[0]    = h->given[0].fov;
   out->fov[1]    = h->given[1].fov;
   out->width     = width;
   out->height    = height;
   out->track_seq = h->given_seq;
   out->active    = true;
}

bool openxr_host_has_given(const openxr_host_t *h)
{
   return h->given_valid && h->session->track_space
      && h->given_seq == retro_atomic_load_acquire_int(
            &h->session->track_seq);
}

static XrQuaternionf openxr_host_quat_mul(const XrQuaternionf *a,
      const XrQuaternionf *b)
{
   XrQuaternionf q;
   q.x = a->w * b->x + a->x * b->w + a->y * b->z - a->z * b->y;
   q.y = a->w * b->y - a->x * b->z + a->y * b->w + a->z * b->x;
   q.z = a->w * b->z + a->x * b->y - a->y * b->x + a->z * b->w;
   q.w = a->w * b->w - a->x * b->x - a->y * b->y - a->z * b->z;
   return q;
}

/* out: pose, given in a space that is at origin, in origin's parent;
 * with invert, the other way. */
static void openxr_host_pose(const XrPosef *origin, const XrPosef *pose,
      bool invert, XrPosef *out)
{
   video_xr_quat_t r;
   video_xr_vec3_t v;
   XrQuaternionf q = origin->orientation;
   if (invert)
   {
      q.x = -q.x;
      q.y = -q.y;
      q.z = -q.z;
      v.x = pose->position.x - origin->position.x;
      v.y = pose->position.y - origin->position.y;
      v.z = pose->position.z - origin->position.z;
   }
   else
   {
      v.x = pose->position.x;
      v.y = pose->position.y;
      v.z = pose->position.z;
   }
   r.x = q.x;
   r.y = q.y;
   r.z = q.z;
   r.w = q.w;
   video_xr_rotate(&r, &v, &v);
   out->position.x = v.x;
   out->position.y = v.y;
   out->position.z = v.z;
   if (!invert)
   {
      out->position.x += origin->position.x;
      out->position.y += origin->position.y;
      out->position.z += origin->position.z;
   }
   out->orientation = openxr_host_quat_mul(&q, &pose->orientation);
}

/* Where the track space is in STAGE at time: STAGE content's is STAGE
 * itself; a seated one's is located. 1 when it is, 0 not yet (no time
 * or space, or a location the runtime has not got), -1 without a
 * STAGE. */
static int openxr_host_track_in_stage(const openxr_host_t *h,
      XrTime time, XrPosef *out)
{
   bool ok;
   XrSpaceLocation loc;
   XrReferenceSpaceCreateInfo rci;
   XrSpace stage              = XR_NULL_HANDLE;
   XrSpaceLocationFlags valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT
      | XR_SPACE_LOCATION_POSITION_VALID_BIT;
   if (h->track_type == RETRO_VR_REFERENCE_SPACE_STAGE)
   {
      memset(out, 0, sizeof(*out));
      out->orientation.w = 1.0f;
      return 1;
   }
   if (h->stage_missing)
      return -1;
   if (time <= 0 || !h->session->track_space)
      return 0;
   rci.type                               = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
   rci.next                               = NULL;
   rci.poseInReferenceSpace.orientation.x = 0.0f;
   rci.poseInReferenceSpace.orientation.y = 0.0f;
   rci.poseInReferenceSpace.orientation.z = 0.0f;
   rci.poseInReferenceSpace.position.x    = 0.0f;
   rci.poseInReferenceSpace.position.y    = 0.0f;
   rci.poseInReferenceSpace.position.z    = 0.0f;
   rci.referenceSpaceType                 = XR_REFERENCE_SPACE_TYPE_STAGE;
   rci.poseInReferenceSpace.orientation.w = 1.0f;
   if (XR_FAILED(h->session->CreateReferenceSpace(h->session->session,
               &rci, &stage)))
      return -1;
   loc.type = XR_TYPE_SPACE_LOCATION;
   loc.next = NULL;
   ok       = XR_SUCCEEDED(h->session->LocateSpace(h->session->track_space,
            stage, time, &loc))
      && (loc.locationFlags & valid) == valid;
   h->session->DestroySpace(stage);
   if (!ok)
      return 0;
   *out = loc.pose;
   return 1;
}

void openxr_host_keep(const openxr_host_t *h)
{
   unsigned e;
   XrPosef origin;
   openxr_host_kept_t *out = &openxr_host_record;
   memset(out, 0, sizeof(*out));
   if (!h->session->track_space)
      return;
   out->session    = h->session_serial;
   out->track_type = h->track_type;
   /* Views given while the session showed no tracked content are not
    * the ones the kept frame was drawn from. */
   if (     !openxr_session_alive(h->session)
         || !openxr_session_running(h->session)
         || !openxr_host_has_given(h)
         || openxr_host_track_in_stage(h,
               openxr_frame_predicted_time(h->frame), &origin) <= 0)
      return;
   for (e = 0; e < 2; e++)
   {
      out->views[e] = h->given[e];
      openxr_host_pose(&origin, &h->given[e].pose, false,
            &out->views[e].pose);
   }
   out->valid = true;
}

void openxr_host_forget(void)
{
   memset(&openxr_host_record, 0, sizeof(openxr_host_record));
}

void openxr_host_resume(openxr_host_t *h)
{
   const openxr_host_kept_t kept = openxr_host_record;
   memset(&openxr_host_record, 0, sizeof(openxr_host_record));
   if (!kept.session)
      return;
   /* Another session's origin is not this one's, unless both are the
    * room. */
   if (     kept.session != h->session_serial
         && (   kept.track_type != RETRO_VR_REFERENCE_SPACE_STAGE
             || h->track_type   != RETRO_VR_REFERENCE_SPACE_STAGE))
      h->origin_changed = true;
   if (!kept.valid)
      return;
   h->kept[0]      = kept.views[0];
   h->kept[1]      = kept.views[1];
   h->kept_pending = true;
   openxr_host_place_kept(h);
}

void openxr_host_place_kept(openxr_host_t *h)
{
   unsigned e;
   int located;
   XrPosef origin;
   /* A paused core takes no sample, so its seated world follows a
    * recenter here, and the core hears of it at its next sample. */
   if (     h->session->track_space
         && h->track_type == RETRO_VR_REFERENCE_SPACE_LOCAL
         && openxr_frame_recenters(h->frame) != h->track_recenters
         && openxr_host_track_space(h, true))
      h->origin_changed = true;
   if (!h->kept_pending)
      return;
   /* A new session's first frames may have no time or location yet:
    * tried again at the next repeat, until a new frame drops them. */
   located = openxr_host_track_in_stage(h,
         openxr_frame_predicted_time(h->frame), &origin);
   if (!located)
      return;
   h->kept_pending = false;
   if (located < 0)
      return;
   for (e = 0; e < 2; e++)
   {
      h->given[e] = h->kept[e];
      openxr_host_pose(&origin, &h->kept[e].pose, true,
            &h->given[e].pose);
   }
   h->given_seq   = retro_atomic_load_acquire_int(&h->session->track_seq);
   h->given_valid = true;
   h->given_kept  = true;
}

void openxr_host_new_frame(openxr_host_t *h)
{
   memset(&openxr_host_record, 0, sizeof(openxr_host_record));
   h->kept_pending = false;
   if (h->given_kept)
      h->given_valid = false;
   h->given_kept   = false;
}

/* ---- openxr_swapchain ---- */

bool openxr_swapchains_load(openxr_swapchains_t *sc,
      const openxr_runtime_t *rt, openxr_session_t *session)
{
   sc->session = session;
   return OPENXR_FN(rt, sc, EnumerateSwapchainFormats)
       && OPENXR_FN(rt, sc, CreateSwapchain)
       && OPENXR_FN(rt, sc, DestroySwapchain)
       && OPENXR_FN(rt, sc, EnumerateSwapchainImages)
       && OPENXR_FN(rt, sc, AcquireSwapchainImage)
       && OPENXR_FN(rt, sc, WaitSwapchainImage)
       && OPENXR_FN(rt, sc, ReleaseSwapchainImage);
}

void openxr_swapchains_list_formats(openxr_swapchains_t *sc)
{
   uint32_t count = 0;
   int64_t *all   = NULL;
   sc->num_formats = 0;
   if (     XR_FAILED(sc->EnumerateSwapchainFormats(sc->session->session,
               0, &count, NULL))
         || !count
         || !(all = (int64_t*)malloc(count * sizeof(*all))))
      return;
   /* The runtime's preferred come first. */
   if (XR_SUCCEEDED(sc->EnumerateSwapchainFormats(sc->session->session,
               count, &count, all)))
   {
      if (count > OPENXR_MAX_FORMATS)
         count = OPENXR_MAX_FORMATS;
      memcpy(sc->formats, all, count * sizeof(*all));
      sc->num_formats = count;
   }
   free(all);
}

bool openxr_swapchains_supports(const openxr_swapchains_t *sc,
      int64_t format)
{
   uint32_t i;
   for (i = 0; i < sc->num_formats; i++)
      if (sc->formats[i] == format)
         return true;
   return false;
}

XrSwapchain openxr_swapchains_create_filled(openxr_swapchains_t *sc,
      const int64_t *formats, unsigned num_formats, unsigned dims,
      openxr_images_cb images, void *images_user,
      openxr_fill_cb fill, void *fill_user,
      const char **step, int *code)
{
   unsigned i;
   uint32_t n        = 0;
   uint32_t index    = 0;
   bool found        = false;
   XrResult res      = XR_SUCCESS;
   XrSwapchain chain = XR_NULL_HANDLE;
   XrSwapchainCreateInfo ci;
   XrSwapchainImageAcquireInfo ai;
   XrSwapchainImageWaitInfo wi;
   XrSwapchainImageReleaseInfo ri;

   *step = NULL;
   *code = 0;
   for (i = 0; i < num_formats && !found; i++)
      if ((found = openxr_swapchains_supports(sc, formats[i])))
         ci.format = formats[i];
   if (!found)
   {
      *step = "no 8-bit RGBA format";
      return XR_NULL_HANDLE;
   }
   ci.type        = XR_TYPE_SWAPCHAIN_CREATE_INFO;
   ci.next        = NULL;
   ci.createFlags = 0;
   ci.usageFlags  = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT
      | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
   ci.sampleCount = 1;
   ci.width       = VIDEO_SCALE_W(dims);
   ci.height      = VIDEO_SCALE_H(dims);
   ci.faceCount   = 1;
   ci.arraySize   = 1;
   ci.mipCount    = 1;
   ai.type = XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;
   ai.next = NULL;
   wi.type    = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;
   wi.next    = NULL;
   wi.timeout = 100000000; /* 100 ms: a fresh swapchain is free */

   openxr_session_lock(sc->session);
   res = sc->CreateSwapchain(sc->session->session, &ci, &chain);
   if (XR_SUCCEEDED(res))
      res = sc->EnumerateSwapchainImages(chain, 0, &n, NULL);
   if (XR_SUCCEEDED(res) && (!n || n > OPENXR_MAX_IMAGES))
      res = XR_ERROR_SIZE_INSUFFICIENT;
   if (XR_SUCCEEDED(res))
      res = images(images_user, chain, 0, &n);
   if (XR_SUCCEEDED(res))
      res = sc->AcquireSwapchainImage(chain, &ai, &index);
   if (XR_SUCCEEDED(res) && index >= n)
      res = XR_ERROR_SIZE_INSUFFICIENT;
   if (XR_SUCCEEDED(res))
      res = sc->WaitSwapchainImage(chain, &wi);
   openxr_session_unlock(sc->session);
   /* XR_TIMEOUT_EXPIRED succeeds too, but leaves no image. */
   if (res != XR_SUCCESS)
   {
      *step = "swapchain";
      *code = (int)res;
      goto fail;
   }
   if (!fill(fill_user, index, step, code))
      goto fail;
   ri.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
   ri.next = NULL;
   openxr_session_lock(sc->session);
   res = sc->ReleaseSwapchainImage(chain, &ri);
   openxr_session_unlock(sc->session);
   if (XR_FAILED(res))
   {
      *step = "xrReleaseSwapchainImage";
      *code = (int)res;
      goto fail;
   }
   return chain;

fail:
   if (chain)
   {
      openxr_session_lock(sc->session);
      sc->DestroySwapchain(chain);
      openxr_session_unlock(sc->session);
   }
   return XR_NULL_HANDLE;
}

static void openxr_slot_destroy_chains(openxr_swapchains_t *sc,
      XrSwapchain *chains)
{
   unsigned l;
   for (l = 0; l < 2; l++)
      if (chains[l])
         sc->DestroySwapchain(chains[l]);
   chains[0] = XR_NULL_HANDLE;
   chains[1] = XR_NULL_HANDLE;
}

static void openxr_slot_drop_old(openxr_swapchains_t *sc, openxr_slot_t *s)
{
   openxr_slot_destroy_chains(sc, s->old);
   s->old_dims = 0;
   retro_atomic_store_release_int(&s->old_layers, 0);
}

/* Both sets; the caller holds the graphics lock. */
static void openxr_slot_clear(openxr_swapchains_t *sc, openxr_slot_t *s)
{
   memset(s->acquired, 0, sizeof(s->acquired));
   memset(s->waited, 0, sizeof(s->waited));
   s->dims     = 0;
   s->layers   = 0;
   s->old_dims = 0;
   retro_atomic_store_release_int(&s->content, 0);
   retro_atomic_store_release_int(&s->old_layers, 0);
   openxr_slot_destroy_chains(sc, s->swapchains);
   openxr_slot_destroy_chains(sc, s->old);
}

void openxr_slot_destroy(openxr_swapchains_t *sc, unsigned slot)
{
   openxr_slot_t *s = &sc->slots[slot];
   /* Old swapchains are only ever kept beside new ones. */
   if (!s->swapchains[0])
      return;
   openxr_session_lock(sc->session);
   openxr_slot_clear(sc, s);
   openxr_session_unlock(sc->session);
}

bool openxr_slot_create(openxr_swapchains_t *sc, unsigned slot,
      int64_t format, bool mutable_format, unsigned dims, unsigned layers,
      openxr_images_cb images, void *images_user, unsigned *num_images)
{
   uint32_t l;
   int content;
   uint32_t n   = 0;
   XrResult res = XR_SUCCESS;
   XrSwapchainCreateInfo ci;
   XrSwapchain chains[2];
   openxr_slot_t *s = &sc->slots[slot];

   ci.type        = XR_TYPE_SWAPCHAIN_CREATE_INFO;
   ci.next        = NULL;
   ci.createFlags = 0;
   ci.usageFlags  = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT
      | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
   /* The chains' final passes write through a view in the window's
    * format. */
   if (mutable_format)
      ci.usageFlags |= XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
   ci.format      = format;
   ci.sampleCount = 1;
   ci.width       = VIDEO_SCALE_W(dims);
   ci.height      = VIDEO_SCALE_H(dims);
   ci.faceCount   = 1;
   ci.arraySize   = 1;
   ci.mipCount    = 1;
   chains[0] = XR_NULL_HANDLE;
   chains[1] = XR_NULL_HANDLE;

   openxr_session_lock(sc->session);
   /* What the slot shows stays until the new ones have an image. */
   content = retro_atomic_load_acquire_int(&s->content);
   if (content)
      openxr_slot_drop_old(sc, s);
   else
      openxr_slot_destroy_chains(sc, s->swapchains);
   for (l = 0; l < layers && XR_SUCCEEDED(res); l++)
   {
      uint32_t count = 0;
      res = sc->CreateSwapchain(sc->session->session, &ci, &chains[l]);
      if (XR_SUCCEEDED(res))
         res = sc->EnumerateSwapchainImages(chains[l], 0, &count, NULL);
      /* The driver keeps one image count per slot. */
      if (     XR_SUCCEEDED(res)
            && (  !count || count > OPENXR_MAX_IMAGES
               || (l && count != n)))
         res = XR_ERROR_SIZE_INSUFFICIENT;
      if (XR_SUCCEEDED(res))
         res = images(images_user, chains[l], l, &count);
      n = count;
   }
   if (XR_SUCCEEDED(res))
   {
      if (content)
      {
         memcpy(s->old, s->swapchains, sizeof(s->old));
         s->old_dims = s->dims;
         retro_atomic_store_release_int(&s->old_layers, (int)s->layers);
      }
      memcpy(s->swapchains, chains, sizeof(chains));
      memset(s->acquired, 0, sizeof(s->acquired));
      memset(s->waited, 0, sizeof(s->waited));
      s->dims      = dims;
      s->layers    = layers;
      retro_atomic_store_release_int(&s->content, 0);
   }
   else
   {
      openxr_slot_destroy_chains(sc, chains);
      openxr_slot_clear(sc, s);
   }
   openxr_session_unlock(sc->session);

   if (XR_FAILED(res))
   {
      RARCH_ERR("[OpenXR] No %ux%u swapchain with %u layer(s) (%d).\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), layers, (int)res);
      return false;
   }
   *num_images = n;
   RARCH_LOG("[OpenXR] Slot %u: %ux%u, %u layer(s), %u images.\n", slot,
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), layers, (unsigned)n);
   return true;
}

/* An image of chain, acquired once and then waited on until free. */
static bool openxr_image_take(openxr_swapchains_t *sc, XrSwapchain chain,
      uint32_t *index, bool *acquired, bool *waited)
{
   if (!*acquired)
   {
      XrSwapchainImageAcquireInfo ai;
      ai.type = XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;
      ai.next = NULL;
      if (XR_FAILED(sc->AcquireSwapchainImage(chain, &ai, index)))
         return false;
      *acquired = true;
      *waited   = false;
   }
   if (!*waited)
   {
      XrSwapchainImageWaitInfo wi;
      wi.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;
      wi.next = NULL;
      /* Never stall the core, nor the XR thread behind the queue lock:
       * an image the compositor still reads is tried again next frame. */
      wi.timeout = 0;
      if (sc->WaitSwapchainImage(chain, &wi) != XR_SUCCESS)
         return false;
      *waited = true;
   }
   return true;
}

bool openxr_slot_acquire(openxr_swapchains_t *sc, unsigned slot,
      unsigned *index)
{
   unsigned l;
   openxr_slot_t *s = &sc->slots[slot];
   if (!s->swapchains[0])
      return false;
   for (l = 0; l < s->layers; l++)
   {
      if (!openxr_image_take(sc, s->swapchains[l], &s->index[l],
               &s->acquired[l], &s->waited[l]))
         return false;
      index[l] = s->index[l];
   }
   return true;
}

void openxr_slot_release(openxr_swapchains_t *sc, unsigned slot)
{
   unsigned l;
   bool released = true;
   XrSwapchainImageReleaseInfo ri;
   openxr_slot_t *s = &sc->slots[slot];
   if (!s->swapchains[0])
      return;
   for (l = 0; l < s->layers; l++)
      if (!s->acquired[l] || !s->waited[l])
         return;
   ri.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
   ri.next = NULL;
   for (l = 0; l < s->layers; l++)
   {
      if (XR_FAILED(sc->ReleaseSwapchainImage(s->swapchains[l], &ri)))
         released = false;
      s->acquired[l] = false;
      s->waited[l]   = false;
   }
   if (released)
      retro_atomic_store_release_int(&s->content, 1);
}

void openxr_slot_forget(openxr_swapchains_t *sc, unsigned slot)
{
   retro_atomic_store_release_int(&sc->slots[slot].old_layers, 0);
   retro_atomic_store_release_int(&sc->slots[slot].content, 0);
}

void openxr_swapchains_drop_old(openxr_swapchains_t *sc)
{
   unsigned i;
   for (i = 0; i < OPENXR_MAX_SLOTS; i++)
   {
      openxr_slot_t *s = &sc->slots[i];
      if (     s->old[0]
            && (   retro_atomic_load_acquire_int(&s->content)
                || !retro_atomic_load_acquire_int(&s->old_layers)))
         openxr_slot_drop_old(sc, s);
   }
}

/* ---- openxr_frame ---- */

static void openxr_frame_publish_tracked(openxr_frame_t *f)
{
   retro_seqlatch_publish(&f->tracked_seq, f->tracked_words,
         &f->tracked, sizeof(f->tracked));
}

static void openxr_frame_read_tracked(openxr_frame_t *f,
      openxr_tracked_t *out)
{
   retro_seqlatch_read(&f->tracked_seq, f->tracked_words,
         out, sizeof(*out));
}

void openxr_frame_tick_notify(openxr_frame_t *f)
{
   if (f->tick_ready)
      retro_eventcount_notify(&f->tick);
}

/* Pixels per radian across one eye, from the first located views. */
static void openxr_frame_measure(openxr_frame_t *f, XrTime time)
{
   float fov;
   uint32_t n = 0;
   XrViewLocateInfo li;
   XrViewState vs;
   XrView views[2];

   li.type                  = XR_TYPE_VIEW_LOCATE_INFO;
   li.next                  = NULL;
   li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
   li.displayTime           = time;
   li.space                 = f->session->local_space;
   vs.type = XR_TYPE_VIEW_STATE;
   vs.next = NULL;
   views[0].type            = XR_TYPE_VIEW;
   views[0].next            = NULL;
   views[1].type            = XR_TYPE_VIEW;
   views[1].next            = NULL;
   if (     XR_FAILED(f->session->LocateViews(f->session->session, &li,
                  &vs, 2, &n, views))
         || !n)
      return;
   fov = views[0].fov.angleRight - views[0].fov.angleLeft;
   if (fov < 0.1f || !f->rt->rec_width)
      return;
   f->tracked.px_per_rad = (float)f->rt->rec_width / fov;
   openxr_frame_publish_tracked(f);
   RARCH_LOG("[OpenXR] %u pixels across %.0f degrees per eye.\n",
         (unsigned)f->rt->rec_width, fov * 57.29578f);
}

static void openxr_frame_error(openxr_frame_t *f,
      const char *fn, XrResult res)
{
   if (!f->frame_failed)
   {
      f->frame_failed = true;
      RARCH_ERR("[OpenXR] %s failed (%d).\n", fn, (int)res);
   }
   /* A runtime may report the loss here without an event. */
   if (res == XR_ERROR_SESSION_LOST || res == XR_ERROR_INSTANCE_LOST)
      openxr_session_end(f->session, res == XR_ERROR_INSTANCE_LOST);
}

/* The swapchains slot shows and their size and layer count: its own
 * once released, else those a resize replaced; NULL for none. */
static const XrSwapchain *openxr_frame_chains(openxr_slot_t *slot,
      unsigned *dims, unsigned *layers)
{
   if (retro_atomic_load_acquire_int(&slot->content))
   {
      *dims   = slot->dims;
      *layers = slot->layers;
      return slot->swapchains[0] ? slot->swapchains : NULL;
   }
   *dims   = slot->old_dims;
   *layers = (unsigned)retro_atomic_load_acquire_int(&slot->old_layers);
   return (*layers && slot->old[0]) ? slot->old : NULL;
}

/* Every quad of slot's item at pose and g's size, both eyes of a stereo
 * screen; a fixed slot is no item. */
static void openxr_frame_hold_slot(video_xr_quad_set_t *set, unsigned slot,
      const video_xr_pose_t *pose, const video_xr_grab_t *g)
{
   unsigned i;
   if (set->slots[slot].fixed)
      return;
   for (i = 0; i < set->num_quads; i++)
      if (set->quads[i].slot == slot)
      {
         set->quads[i].pose   = *pose;
         set->quads[i].width  = g->width;
         set->quads[i].height = g->height;
      }
}

/* Edit mode, in the screens' frame: a held item goes where the hand's
 * aim at time puts it, kept while untracked, snapped and hinged as the
 * main thread does; a let-go one stays until quads planned at it show
 * it. */
static void openxr_frame_hold(openxr_frame_t *f, XrTime time,
      video_xr_quad_set_t *set)
{
   unsigned h, s;
   video_xr_pose_t inv;
   unsigned holding = 0;
   XrSpace space = f->screens.view
      ? f->session->view_space : f->session->local_space;
   for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
   {
      const video_xr_grab_t *g = &f->grabs.let_go[s];
      if (     g->state == VIDEO_XR_GRAB_RELEASED
            && (int)(set->slots[s].edit_seq - g->release_seq) < 0)
         openxr_frame_hold_slot(set, s, &g->last, g);
   }
   for (h = 0; h < 2; h++)
      if (     f->grabs.hand[h].state == VIDEO_XR_GRAB_HELD
            && f->grabs.hand[h].slot < VIDEO_XR_MAX_SLOTS)
         holding |= 1u << f->grabs.hand[h].slot;
   video_xr_pose_invert(&f->screens.pose, &inv);
   f->hinged = 0;
   for (h = 0; h < 2; h++)
   {
      video_xr_pose_t aim;
      const video_xr_grab_t *g = &f->grabs.hand[h];
      openxr_held_t *held      = &f->held[h];
      if (held->state != g->state || held->slot != g->slot)
      {
         held->pose   = g->last;
         held->slot   = g->slot;
         held->state  = g->state;
         held->hinged = false;
      }
      if (g->state != VIDEO_XR_GRAB_HELD || g->slot >= VIDEO_XR_MAX_SLOTS)
         continue;
      if (f->aim && time && f->aim(f->extra_user, h, space, time, &aim))
      {
         const video_xr_quad_set_t *targets = f->grabs.snap ? set : NULL;
         video_xr_compose(&inv, &aim, &aim);
         video_xr_grab_hinge(g, &aim, targets, holding,
               &f->grabs.start[h], &held->pose, NULL);
      }
      openxr_frame_hold_slot(set, g->slot, &held->pose, g);
      /* The hinge the main thread marks, nothing of the frame's own:
       * a wobble between its polls never flips the line. */
      held->hinged = video_xr_grab_marked(g, &held->pose, set, holding,
            &held->hinge);
      if (held->hinged)
      {
         video_xr_pose_t at;
         video_xr_vec3_t dir, flat;
         video_xr_hinge_t *k = &f->hinges[h];
         *k                  = held->hinge;
         video_xr_pose_identity(&at);
         at.position = k->point;
         video_xr_compose(&f->screens.pose, &at, &at);
         k->point = at.position;
         dir      = k->dir;
         flat     = k->flat;
         video_xr_rotate(&f->screens.pose.orientation, &dir, &k->dir);
         video_xr_rotate(&f->screens.pose.orientation, &flat, &k->flat);
         f->hinged |= 1u << h;
      }
   }
}

static bool openxr_frame_head(openxr_frame_t *f, XrTime time,
      video_xr_pose_t *head);

/* This frame's quads, holds applied, where the screens are, into
 * f->shown; layers of those whose slot shows an image. Runtimes draw
 * only a quad's front, so with the head behind one its back, the laser
 * image's grey square, takes its layer, turned to the head. No slot
 * changes under it: slots change under the graphics lock, or on this
 * thread where the host has none. */
static unsigned openxr_frame_layers(openxr_frame_t *f, XrTime time,
      XrCompositionLayerQuad *layers,
      const XrCompositionLayerBaseHeader **ptrs)
{
   unsigned i;
   video_xr_pose_t head;
   unsigned n                 = 0;
   bool seen                  = false;
   video_xr_quad_set_t *quads = &f->shown;
   retro_seqlatch_read(&f->quads_seq, f->quads_words,
         quads, sizeof(*quads));
   openxr_frame_hold(f, time, quads);
   f->backs      = 0;
   f->menu_layer = -1;
   /* Follow Head's space is the head's own. Backs are for edit mode,
    * where screens are turned around; outside it nothing changes. */
   if (f->cursor && f->grabs.editing)
   {
      if (f->screens.view)
      {
         video_xr_pose_identity(&head);
         seen = true;
      }
      else
         seen = openxr_frame_head(f, time, &head);
   }
   for (i = 0; i < quads->num_quads; i++)
   {
      unsigned dims, count;
      const XrSwapchain *chains;
      video_xr_pose_t pose;
      bool back;
      video_xr_quad_t *q        = &quads->quads[i];
      openxr_slot_t *slot       = &f->sc->slots[q->slot];
      XrCompositionLayerQuad *l = &layers[n];
      video_xr_compose(&f->screens.pose, &q->pose, &q->pose);
      if (     !(chains = openxr_frame_chains(slot, &dims, &count))
            || q->layer >= count)
         continue;
      back = seen && video_xr_quad_behind(q, &head.position);
      pose = q->pose;
      l->type                        = XR_TYPE_COMPOSITION_LAYER_QUAD;
      l->next                        = NULL;
      l->subImage.imageRect.offset.x = 0;
      l->subImage.imageRect.offset.y = 0;
      l->subImage.imageArrayIndex    = 0;
      /* The UI is drawn over transparent black: premultiplied. */
      l->layerFlags    = (q->kind == VIDEO_XR_QUAD_MENU && !back)
         ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;
      l->space         = f->screens.view
         ? f->session->view_space : f->session->local_space;
      l->eyeVisibility = (q->eye == VIDEO_XR_EYE_LEFT)
         ? XR_EYE_VISIBILITY_LEFT
         : ((q->eye == VIDEO_XR_EYE_RIGHT)
               ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_BOTH);
      if (back)
      {
         video_xr_turn_back(&pose);
         f->backs                           |= 1u << i;
         l->subImage.swapchain               = f->cursor;
         l->subImage.imageRect.offset.x      =
            VIDEO_XR_BACK_X + VIDEO_XR_BACK_MARGIN;
         l->subImage.imageRect.offset.y      =
            VIDEO_XR_BACK_Y + VIDEO_XR_BACK_MARGIN;
         l->subImage.imageRect.extent.width  = VIDEO_XR_BACK_DIM;
         l->subImage.imageRect.extent.height = VIDEO_XR_BACK_DIM;
      }
      else
      {
         l->subImage.swapchain               = chains[q->layer];
         l->subImage.imageRect.extent.width  = (int32_t)VIDEO_SCALE_W(dims);
         l->subImage.imageRect.extent.height = (int32_t)VIDEO_SCALE_H(dims);
      }
      l->pose.orientation.x = pose.orientation.x;
      l->pose.orientation.y = pose.orientation.y;
      l->pose.orientation.z = pose.orientation.z;
      l->pose.orientation.w = pose.orientation.w;
      l->pose.position.x    = pose.position.x;
      l->pose.position.y    = pose.position.y;
      l->pose.position.z    = pose.position.z;
      l->size.width         = q->width;
      l->size.height        = q->height;
      if (q->kind == VIDEO_XR_QUAD_MENU)
         f->menu_layer = (int)n;
      ptrs[n++]             = (const XrCompositionLayerBaseHeader*)l;
   }
   return n;
}

/* Whether what was drawn in the track space numbered seq shows in t:
 * drawn in it, or in one a recenter's remake carried to it. */
static bool openxr_frame_track_shows(const openxr_track_t *t, int seq)
{
   return t && (   seq == t->seq
                || (   t->carry_to == t->seq
                    && seq >= t->carry_from && seq < t->carry_to));
}

/* The published projection, if its slot has content and it was drawn
 * in the frame's track space or one carried to it. */
static bool openxr_frame_projection(openxr_frame_t *f,
      XrCompositionLayerProjection *layer,
      XrCompositionLayerProjectionView *views)
{
   unsigned eye, w, h;
   unsigned dims             = 0;
   unsigned count            = 0;
   const XrSwapchain *chains = NULL;
   openxr_projection_t p;
   openxr_slot_t *slot       = &f->sc->slots[OPENXR_PROJECTION_SLOT];
   const openxr_track_t *t   = f->track;
   retro_seqlatch_read(&f->proj_seq, f->proj_words, &p, sizeof(p));
   if (     !p.active
         || !(chains = openxr_frame_chains(slot, &dims, &count))
         || count < 2
         || !openxr_frame_track_shows(t, p.track_seq))
      return false;
   w = MIN(p.width,  VIDEO_SCALE_W(dims));
   h = MIN(p.height, VIDEO_SCALE_H(dims));
   if (!w || !h)
      return false;
   for (eye = 0; eye < 2; eye++)
   {
      views[eye].type                             =
         XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
      views[eye].next                             = NULL;
      views[eye].subImage.imageRect.offset.x      = 0;
      views[eye].subImage.imageRect.offset.y      = 0;
      views[eye].subImage.imageArrayIndex         = 0;
      views[eye].pose                             = p.pose[eye];
      views[eye].fov                              = p.fov[eye];
      views[eye].subImage.swapchain               = chains[eye];
      views[eye].subImage.imageRect.extent.width  = (int32_t)w;
      views[eye].subImage.imageRect.extent.height = (int32_t)h;
   }
   layer->type       = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
   layer->next       = NULL;
   layer->layerFlags = 0;
   layer->space      = t->space;
   layer->viewCount  = 2;
   layer->views      = views;
   return true;
}

/* The head in LOCAL at time, when the runtime finds it. */
static bool openxr_frame_head(openxr_frame_t *f, XrTime time,
      video_xr_pose_t *head)
{
   XrSpaceLocation loc;
   XrSpaceLocationFlags valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT
      | XR_SPACE_LOCATION_POSITION_VALID_BIT;

   loc.type = XR_TYPE_SPACE_LOCATION;
   loc.next = NULL;
   if (     XR_FAILED(f->session->LocateSpace(f->session->view_space,
               f->session->local_space, time, &loc))
         || (loc.locationFlags & valid) != valid)
      return false;
   head->orientation.x = loc.pose.orientation.x;
   head->orientation.y = loc.pose.orientation.y;
   head->orientation.z = loc.pose.orientation.z;
   head->orientation.w = loc.pose.orientation.w;
   head->position.x    = loc.pose.position.x;
   head->position.y    = loc.pose.position.y;
   head->position.z    = loc.pose.position.z;
   return true;
}

/* The head's position and heading at time become the anchor. Published
 * before it is counted: a host that reads the count, then the anchor,
 * gets the moved one. */
static void openxr_frame_recenter(openxr_frame_t *f, XrTime time)
{
   video_xr_pose_t head, anchor;
   if (!openxr_frame_head(f, time, &head))
   {
      RARCH_WARN("[OpenXR] Recenter: the headset is not tracked.\n");
      return;
   }
   if (!video_xr_anchor_from_head(&head, &anchor))
      return;
   f->tracked.anchor = anchor;
   openxr_frame_publish_tracked(f);
   retro_atomic_fetch_add_int(&f->recenters, 1);
   RARCH_LOG("[OpenXR] Recentered at %.2f, %.2f, %.2f.\n",
         anchor.position.x, anchor.position.y, anchor.position.z);
}

/* Where Recenter puts the screens: a seated world's origin while
 * tracked content holds one, so a recenter moves both in one frame;
 * else the anchor, by the frame's track space. */
static void openxr_frame_screens_anchor(openxr_frame_t *f,
      video_xr_pose_t *out)
{
   const openxr_track_t *t = f->track;
   /* Lives until the session goes; core_vr_content's sample remakes it. */
   if (!t || !t->local)
   {
      *out = f->tracked.anchor;
      return;
   }
   out->orientation.x = t->origin.orientation.x;
   out->orientation.y = t->origin.orientation.y;
   out->orientation.z = t->origin.orientation.z;
   out->orientation.w = t->origin.orientation.w;
   out->position.x    = t->origin.position.x;
   out->position.y    = t->origin.position.y;
   out->position.z    = t->origin.position.z;
}

/* Where the screens are for the frame shown at time, published for the
 * laser: Fixed in Room where Recenter puts them; Follow Head in VIEW
 * space; Lazy Follow at an anchor that stays until the head turns well
 * away, then glides back in front of it, and that each recenter puts
 * where Recenter puts them. */
static void openxr_frame_place_screens(openxr_frame_t *f, XrTime time)
{
   video_xr_pose_t at;
   bool held;
   int recenters = retro_atomic_load_acquire_int(&f->recenters);
   int placement = retro_atomic_load_acquire_int(&f->placement);
   int grabs     = retro_atomic_load_acquire_int(&f->grabs_seq);
   /* Outside edit mode nothing is published: no copy. */
   if (grabs != f->grabs_read)
   {
      retro_seqlatch_read(&f->grabs_seq, f->grabs_words, &f->grabs,
            sizeof(f->grabs));
      f->grabs_read = grabs;
   }
   held = f->grabs.hand[0].state == VIDEO_XR_GRAB_HELD
      || f->grabs.hand[1].state == VIDEO_XR_GRAB_HELD;
   openxr_frame_screens_anchor(f, &at);
   f->screens.view = (placement == VIDEO_OPENXR_PLACEMENT_FOLLOW);
   if (placement != VIDEO_OPENXR_PLACEMENT_LAZY)
   {
      f->lazy_valid = false;
      if (f->screens.view)
         video_xr_pose_identity(&f->screens.pose);
      else
         f->screens.pose = at;
   }
   else
   {
      video_xr_pose_t head, target;
      if (!f->lazy_valid)
      {
         f->lazy           = at;
         f->lazy_valid     = true;
         f->lazy_gliding   = false;
         f->lazy_recenters = recenters;
      }
      else if (recenters != f->lazy_recenters)
      {
         /* Held until a seated world is made at the new anchor: its
          * origin is a copy of the anchor. */
         if (!memcmp(&at, &f->tracked.anchor, sizeof(at)))
         {
            f->lazy           = at;
            f->lazy_gliding   = false;
            f->lazy_recenters = recenters;
         }
      }
      /* Edit mode holds the glide while anything is held. */
      else if (   !held
               && openxr_frame_head(f, time, &head)
               && video_xr_anchor_from_head(&head, &target))
         f->lazy_gliding = video_xr_lazy_follow(&f->lazy, &target,
               (f->lazy_time > 0 && time > f->lazy_time)
               ? (double)(time - f->lazy_time) / 1000000000.0 : 0.0,
               f->lazy_gliding);
      f->lazy_time    = time;
      f->screens.pose = f->lazy;
   }
   retro_seqlatch_publish(&f->screens_seq, f->screens_words,
         &f->screens, sizeof(f->screens));
}

/* Every interval headset frames, a tick for the core. */
static void openxr_frame_tick(openxr_frame_t *f)
{
   unsigned interval = (unsigned)retro_atomic_load_acquire_int(
         &f->interval);
   if (interval != f->tick_interval)
   {
      f->tick_interval = interval;
      f->tick_count    = 0;
   }
   if (!interval || ++f->tick_count < interval)
      return;
   f->tick_count = 0;
   retro_atomic_fetch_add_int(&f->tick_seq, 1);
   openxr_frame_tick_notify(f);
}

/* Performance Boost on: CPU boost, GPU sustained high. Off: both at
 * sustained high, the level a runtime holds when never asked. A refusal
 * is asked again a second later on @now, the frame's predicted display
 * time. */
static void openxr_frame_ask_perf(openxr_frame_t *f, XrTime now)
{
   XrResult cpu = XR_SUCCESS, gpu = XR_SUCCESS;
   int want = video_xr_perf_boost() ? 1 : 0;
   bool changed = want != f->asked_perf;
   if (     !f->rt->perf_settings
         || !f->rt->PerfSettingsSetPerformanceLevelEXT)
      return;
   if (!want && f->asked_perf < 0)
   {
      f->asked_perf = 0;
      f->perf_applied = 3;
      return;
   }
   if (changed)
   {
      f->perf_applied = 0;
      f->perf_retry_at = 0;
   }
   if (f->perf_applied == 3)
      return;
   if (now < f->perf_retry_at)
      return;
   f->asked_perf = want;
   if (!(f->perf_applied & 1))
   {
      cpu = f->rt->PerfSettingsSetPerformanceLevelEXT(f->session->session,
         XR_PERF_SETTINGS_DOMAIN_CPU_EXT, want
         ? XR_PERF_SETTINGS_LEVEL_BOOST_EXT
         : XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
      if (XR_SUCCEEDED(cpu))
         f->perf_applied |= 1;
   }
   if (!(f->perf_applied & 2))
   {
      gpu = f->rt->PerfSettingsSetPerformanceLevelEXT(f->session->session,
         XR_PERF_SETTINGS_DOMAIN_GPU_EXT,
         XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
      if (XR_SUCCEEDED(gpu))
         f->perf_applied |= 2;
   }
   f->perf_retry_at = now + 1000000000;
   if (f->perf_applied == 3)
      RARCH_LOG("[OpenXR] Performance: %s.\n", want
            ? "CPU boost, GPU sustained high"
            : "CPU and GPU sustained high");
   else if (changed)
      RARCH_WARN("[OpenXR] Performance levels refused (CPU %d, GPU %d).\n",
            (int)cpu, (int)gpu);
}

/* The rate the drawing thread wants, retained after runtime acceptance;
 * asked again a second later on @now, as the performance levels are. */
static void openxr_frame_ask_rate(openxr_frame_t *f, XrTime now)
{
   XrResult res;
   float hz;
   bool changed;
   int bits = retro_atomic_load_acquire_int(&f->want_rate);
   memcpy(&hz, &bits, sizeof(hz));
   if (!f->rt->refresh_ext || !f->rt->RequestDisplayRefreshRateFB)
      return;
   changed = hz != f->requested_rate;
   if (changed)
   {
      f->requested_rate = hz;
      f->rate_retry_at = 0;
   }
   if (hz <= 0.0f || hz == f->asked_rate)
      return;
   if (now < f->rate_retry_at)
      return;
   res           = f->rt->RequestDisplayRefreshRateFB(f->session->session, hz);
   if (XR_SUCCEEDED(res))
      f->asked_rate = hz;
   f->rate_retry_at = now + 1000000000;
   if (changed || XR_SUCCEEDED(res))
      RARCH_LOG("[OpenXR] Asked the headset for %.2f Hz (%d).\n", hz,
            (int)res);
}

/* The dot's image made again in place once the screen names have moved
 * past those its tags show: only in edit mode, where they show, and at
 * most once a second of the last frame's display time, since a core may
 * rename its screens every frame. An image the compositor still reads,
 * or one the host cannot fill yet, is held for a later frame, and the
 * quad shows the last one meanwhile. */
static void openxr_frame_cursor_due(openxr_frame_t *f)
{
   bool taken;
   XrSwapchainImageReleaseInfo ri;
   XrTime now = f->tracked.predicted_time;
   if (!f->cursor || !f->cursor_remake)
      return;
   if (!f->cursor_acquired)
   {
      if (     !f->grabs.editing
            || video_driver_screen_names_stamp() == f->names_baked
            || openxr_frame_cursor_w(f) < VIDEO_XR_CURSOR_TAGGED_W
            || now < f->cursor_retry_time)
         return;
      f->cursor_retry_time = now + 1000000000;
   }
   else if (f->cursor_waited && now < f->cursor_retry_time)
      return;
   openxr_session_lock(f->session);
   taken = openxr_image_take(f->sc, f->cursor, &f->cursor_index,
         &f->cursor_acquired, &f->cursor_waited);
   openxr_session_unlock(f->session);
   if (!taken)
      return;
   if (!f->cursor_remake(f->cursor_user, f->cursor_index))
   {
      f->cursor_retry_time = now + 1000000000;
      return;
   }
   ri.type = XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
   ri.next = NULL;
   openxr_session_lock(f->session);
   f->sc->ReleaseSwapchainImage(f->cursor, &ri);
   openxr_session_unlock(f->session);
   f->cursor_acquired = false;
   f->cursor_waited   = false;
}

/* xrWaitFrame and what every headset frame keeps, then xrBeginFrame
 * under the graphics lock, which keep_lock leaves held for the end. */
static bool openxr_frame_wait_begin(openxr_frame_t *f,
      openxr_frame_begun_t *b, bool keep_lock)
{
   XrResult res;
   int session_state;
   XrFrameWaitInfo wait_info;
   XrFrameState state;
   XrFrameBeginInfo begin_info;

   memset(b, 0, sizeof(*b));
   openxr_frame_cursor_due(f);
   wait_info.type = XR_TYPE_FRAME_WAIT_INFO;
   wait_info.next = NULL;
   state.type = XR_TYPE_FRAME_STATE;
   state.next = NULL;
   if (XR_FAILED(res = f->WaitFrame(f->session->session, &wait_info, &state)))
   {
      openxr_frame_error(f, "xrWaitFrame", res);
      return false;
   }
   b->waited       = true;
   b->display_time = state.predictedDisplayTime;
   f->track        = openxr_session_take_track(f->session);
   b->period       = state.predictedDisplayPeriod;
   session_state = retro_atomic_load_acquire_int(&f->session->state);
   /* A headset that is not worn reports periods that are not its own. */
   if (    (   session_state == XR_SESSION_STATE_VISIBLE
            || session_state == XR_SESSION_STATE_FOCUSED)
         && video_xr_period_add(&f->period,
            (int64_t)state.predictedDisplayPeriod))
   {
      retro_atomic_store_release_int(&f->period_ns,
            (int)f->period.published);
      RARCH_LOG("[OpenXR] The headset runs at %.2f Hz.\n",
            1000000000.0 / (double)f->period.published);
   }
   openxr_frame_ask_rate(f, state.predictedDisplayTime);
   openxr_frame_ask_perf(f, state.predictedDisplayTime);
   f->tracked.predicted_time = state.predictedDisplayTime;
   /* The world moves at the next core frame, so the screens wait too. */
   if (!f->repeating && retro_atomic_load_acquire_int(&f->recenter))
   {
      retro_atomic_store_release_int(&f->recenter, 0);
      openxr_frame_recenter(f, state.predictedDisplayTime);
   }
   openxr_frame_publish_tracked(f);
   if (f->tracked.px_per_rad <= 0.0f)
      openxr_frame_measure(f, state.predictedDisplayTime);

   if (keep_lock && f->thread_hooks.fill)
      f->thread_hooks.fill(f->thread_hooks.user, state.predictedDisplayTime);
   /* The core is woken after the host takes what it drew: a frame it
    * finished first would be shown a headset frame early. An in-line
    * host's frames are the core's own: no ticks. */
   if (!f->inline_host)
      openxr_frame_tick(f);

   begin_info.type = XR_TYPE_FRAME_BEGIN_INFO;
   begin_info.next = NULL;
   openxr_session_lock(f->session);
   if (XR_FAILED(res = f->BeginFrame(f->session->session, &begin_info)))
   {
      openxr_session_unlock(f->session);
      openxr_frame_error(f, "xrBeginFrame", res);
      return false;
   }
   if (!keep_lock)
      openxr_session_unlock(f->session);
   session_state = retro_atomic_load_acquire_int(&f->session->state);
   /* Layers only while the headset shows the session. */
   b->render = state.shouldRender
      && (   session_state == XR_SESSION_STATE_VISIBLE
          || session_state == XR_SESSION_STATE_FOCUSED);
   b->begun  = true;
   return true;
}

/* At most the runtime's layer count: the last screens go first, so the
 * menu and the host's layers over it stay. The quads are ptrs[first]
 * up to ptrs[end], as openxr_frame_layers made them; returns the count
 * kept. */
static uint32_t openxr_frame_fit(const openxr_frame_t *f,
      const XrCompositionLayerBaseHeader **ptrs, uint32_t count,
      uint32_t first, uint32_t end)
{
   while (count > f->rt->max_layers && end > first)
   {
      if ((int)(--end - first) == f->menu_layer)
         continue;
      memmove(&ptrs[end], &ptrs[end + 1],
            (count - end - 1) * sizeof(*ptrs));
      count--;
   }
   return MIN(count, f->rt->max_layers);
}

/* The layers and xrEndFrame; locked: the begin kept the lock. */
static void openxr_frame_submit(openxr_frame_t *f,
      const openxr_frame_begun_t *b, bool locked)
{
   XrResult res;
   XrFrameEndInfo end_info;
   XrCompositionLayerProjection proj;
   XrCompositionLayerProjectionView proj_views[2];
   XrCompositionLayerQuad layers[VIDEO_XR_MAX_QUADS];
   const XrCompositionLayerBaseHeader *ptrs[1 + VIDEO_XR_MAX_QUADS
      + OPENXR_MAX_EXTRA_LAYERS];

   end_info.type                 = XR_TYPE_FRAME_END_INFO;
   end_info.next                 = NULL;
   end_info.layerCount           = 0;
   end_info.displayTime          = b->display_time;
   end_info.environmentBlendMode = f->rt->blend_mode;
   if (!locked)
      openxr_session_lock(f->session);
   openxr_frame_place_screens(f, b->display_time);
   if (b->render)
   {
      uint32_t first, end;
      if (openxr_frame_projection(f, &proj, proj_views))
         ptrs[end_info.layerCount++] =
            (const XrCompositionLayerBaseHeader*)&proj;
      first               = end_info.layerCount;
      end                 = first + openxr_frame_layers(f, b->display_time,
            layers, ptrs + first);
      end_info.layerCount = end;
      if (f->extra_layers)
      {
         unsigned i, n;
         unsigned under = 0;
         unsigned cap   = (f->rt->max_layers > end)
            ? (unsigned)(f->rt->max_layers - end) : 0;
         if (cap < OPENXR_KEPT_EXTRA_LAYERS)
            cap = OPENXR_KEPT_EXTRA_LAYERS;
         if (cap > OPENXR_MAX_EXTRA_LAYERS)
            cap = OPENXR_MAX_EXTRA_LAYERS;
         n = f->extra_layers(f->extra_user, b->display_time, &f->shown,
               f->screens.view
               ? f->session->view_space : f->session->local_space,
               ptrs + end, cap, &under);
         end_info.layerCount += n;
         /* The first under go before the quads. */
         for (i = 0; i < under && i < n; i++, first++, end++)
         {
            const XrCompositionLayerBaseHeader *l = ptrs[end];
            memmove(&ptrs[first + 1], &ptrs[first],
                  (end - first) * sizeof(*ptrs));
            ptrs[first] = l;
         }
      }
      end_info.layerCount = openxr_frame_fit(f, ptrs,
            end_info.layerCount, first, end);
   }
   end_info.layers = end_info.layerCount ? ptrs : NULL;
   res = f->EndFrame(f->session->session, &end_info);
   openxr_swapchains_drop_old(f->sc);
   openxr_session_unlock(f->session);
   if (XR_FAILED(res))
      openxr_frame_error(f, "xrEndFrame", res);
   else
      f->frame_failed = false;
}

/* One headset frame on the XR thread. xrWaitFrame paces this thread at
 * the headset's rate, and the core too while the headset paces it.
 * False when it could not wait for one. */
static bool openxr_frame_run(openxr_frame_t *f)
{
   openxr_frame_begun_t b;
   if (openxr_frame_wait_begin(f, &b, true))
      openxr_frame_submit(f, &b, true);
   return b.waited;
}

/* Whose xrPollEvent it is: the XR thread's, or, while it is parked,
 * the drawing thread's, which takes POLLING for each poll it makes. */
#define OPENXR_POLLER_XR      0
#define OPENXR_POLLER_HOST    1
#define OPENXR_POLLER_POLLING 2
#define OPENXR_EVENTS_HELD    8

/* What the drawing thread fetched while this thread was parked. */
static void openxr_frame_take_events(openxr_frame_t *f)
{
   openxr_event_t e;
   while (retro_spsc_read(&f->events, &e, sizeof(e)) == sizeof(e))
      openxr_session_apply(f->session, &e);
}

/* With nothing to do until the runtime has news, nor a way to wait on
 * it: parked until the drawing thread fetches an event, or a stop, and
 * the polling its own again. */
static void openxr_frame_park(openxr_frame_t *f)
{
   retro_atomic_store_release_int(&f->poller, OPENXR_POLLER_HOST);
   for (;;)
   {
      int key;
      int who = retro_atomic_load_acquire_int(&f->poller);
      if (who == OPENXR_POLLER_XR)
         return;
      if (     who == OPENXR_POLLER_HOST
            && retro_atomic_load_acquire_int(&f->quit)
            && retro_atomic_cas_int(&f->poller, OPENXR_POLLER_HOST,
               OPENXR_POLLER_XR))
         return;
      key = retro_eventcount_prepare_wait(&f->idle);
      who = retro_atomic_load_acquire_int(&f->poller);
      if (     who == OPENXR_POLLER_XR
            || (   who == OPENXR_POLLER_HOST
                && retro_atomic_load_acquire_int(&f->quit)))
         retro_eventcount_cancel_wait(&f->idle);
      else
         retro_eventcount_commit_wait(&f->idle, key);
   }
}

void openxr_frame_host_poll(openxr_frame_t *f)
{
   openxr_event_t e;
   bool fetched = false;
   if (!retro_atomic_cas_int(&f->poller, OPENXR_POLLER_HOST,
            OPENXR_POLLER_POLLING))
      return;
   while (   retro_spsc_write_avail(&f->events) >= sizeof(e)
          && openxr_session_next_event(f->session, &e))
   {
      retro_spsc_write(&f->events, &e, sizeof(e));
      fetched = true;
      if (e.kind == OPENXR_EVENT_INSTANCE_LOST)
         break;
   }
   retro_atomic_store_release_int(&f->poller,
         fetched ? OPENXR_POLLER_XR : OPENXR_POLLER_HOST);
   /* against a stop between the poll and this: see openxr_frame_stop */
   retro_atomic_thread_fence_seq_cst();
   if (fetched || retro_atomic_load_acquire_int(&f->quit))
      retro_eventcount_notify(&f->idle);
}

static void openxr_frame_thread(void *data)
{
   openxr_frame_t *f = (openxr_frame_t*)data;
   if (f->thread_hooks.start)
   {
      bool started = f->thread_hooks.start(f->thread_hooks.user);
      retro_atomic_store_release_int(&f->thread_started, started ? 1 : -1);
      openxr_frame_tick_notify(f);
      if (!started)
         goto end;
   }
   while (!retro_atomic_load_acquire_int(&f->quit))
   {
      openxr_frame_take_events(f);
      openxr_session_poll(f->session);
      if (!openxr_session_running(f->session) || !openxr_frame_run(f))
         openxr_frame_park(f);
   }
end:
   if (f->thread_hooks.stop)
      f->thread_hooks.stop(f->thread_hooks.user);
}

/* The rates XR_FB_display_refresh_rate lists for this session. */
static void openxr_frame_list_rates(openxr_frame_t *f)
{
   char s[256];
   uint32_t i;
   size_t len   = 0;
   uint32_t n   = 0;
   f->num_rates = 0;
   if (     !f->rt->refresh_ext
         || XR_FAILED(f->rt->EnumerateDisplayRefreshRatesFB(
               f->session->session, 0, &n, NULL))
         || !n)
      return;
   if (n > VIDEO_HEADSET_MAX_RATES)
   {
      /* The runtime takes no less room than it lists. */
      uint32_t all = n;
      float *tmp   = (float*)malloc(all * sizeof(*tmp));
      if (!tmp)
         return;
      if (XR_FAILED(f->rt->EnumerateDisplayRefreshRatesFB(
               f->session->session, all, &all, tmp)))
      {
         free(tmp);
         return;
      }
      n = (all < VIDEO_HEADSET_MAX_RATES) ? all : VIDEO_HEADSET_MAX_RATES;
      memcpy(f->rates, tmp, n * sizeof(*tmp));
      free(tmp);
      if (all > n)
         RARCH_WARN("[OpenXR] The headset offers %u rates; %u dropped.\n",
               (unsigned)all, (unsigned)(all - n));
   }
   else if (XR_FAILED(f->rt->EnumerateDisplayRefreshRatesFB(
            f->session->session, n, &n, f->rates)))
      return;
   f->num_rates = n;
   s[0]         = '\0';
   for (i = 0; i < n && len < sizeof(s); i++)
      len += snprintf(s + len, sizeof(s) - len, "%s%.2f",
            i ? ", " : "", f->rates[i]);
   RARCH_LOG("[OpenXR] The headset offers %s Hz.\n", s);
}

bool openxr_frame_load(openxr_frame_t *f, const openxr_runtime_t *rt,
      openxr_session_t *session, openxr_swapchains_t *sc)
{
   f->rt      = rt;
   f->session = session;
   f->sc      = sc;
   if (!f->tick_ready)
   {
      if (!retro_eventcount_init(&f->tick))
         return false;
      f->tick_ready = true;
   }
   if (!f->idle_ready)
   {
      if (!retro_eventcount_init(&f->idle))
         return false;
      if (!retro_spsc_init(&f->events,
               OPENXR_EVENTS_HELD * sizeof(openxr_event_t)))
      {
         retro_eventcount_free(&f->idle);
         return false;
      }
      f->idle_ready = true;
   }
   return OPENXR_FN(rt, f, WaitFrame)
       && OPENXR_FN(rt, f, BeginFrame)
       && OPENXR_FN(rt, f, EndFrame);
}

void openxr_frame_deinit(openxr_frame_t *f)
{
   openxr_frame_stop(f);
   if (f->inline_host)
      openxr_frame_stop_inline(f);
   if (f->tick_ready)
      retro_eventcount_free(&f->tick);
   f->tick_ready = false;
   if (f->idle_ready)
   {
      retro_spsc_free(&f->events);
      retro_eventcount_free(&f->idle);
   }
   f->idle_ready = false;
}

void openxr_frame_session_created(openxr_frame_t *f)
{
   video_xr_pose_identity(&f->tracked.anchor);
   video_xr_pose_identity(&f->screens.pose);
   f->screens.view = 0;
   f->lazy_valid   = false;
   f->track        = NULL;
   openxr_frame_publish_tracked(f);
   retro_seqlatch_publish(&f->screens_seq, f->screens_words,
         &f->screens, sizeof(f->screens));
   f->grabs      = openxr_frame_no_grabs;
   f->grabs_read = retro_atomic_load_acquire_int(&f->grabs_seq);
   retro_seqlatch_publish(&f->aims_seq, f->aims_words,
         &openxr_frame_no_aims, sizeof(openxr_frame_no_aims));
   retro_atomic_store_release_int(&f->recenter, 0);
   openxr_frame_list_rates(f);
}

void openxr_frame_set_input_hooks(const openxr_input_hooks_t *hooks)
{
   if (hooks)
      openxr_frame_input_hooks = *hooks;
   else
      memset(&openxr_frame_input_hooks, 0,
            sizeof(openxr_frame_input_hooks));
}

void openxr_frame_input_attach(openxr_frame_t *f)
{
   openxr_input_handles_t h;
   const openxr_input_hooks_t *in = &openxr_frame_input_hooks;
   if (f->input_attached || !in->session_created)
      return;
   memset(&h, 0, sizeof(h));
   h.frame            = f;
   h.instance         = f->rt->instance;
   h.session          = f->session->session;
   h.get_proc         = f->rt->GetInstanceProcAddr;
   h.frame_controller = f->rt->frame_controller;
   h.palm_pose        = f->rt->palm_pose;
   h.hand_tracking    = f->rt->hand_tracking;
   h.hand_data_source = f->rt->hand_data_source;
   f->extra_layers    = in->frame_layers;
   f->locate_hands    = in->locate_hands;
   f->aim             = in->aim;
   f->extra_user      = in->user;
   f->input_attached  = true;
   in->session_created(in->user, &h);
}

void openxr_frame_input_detach(openxr_frame_t *f)
{
   const openxr_input_hooks_t *in = &openxr_frame_input_hooks;
   if (!f->input_attached)
      return;
   f->input_attached = false;
   f->extra_layers   = NULL;
   f->locate_hands   = NULL;
   f->aim            = NULL;
   f->extra_user     = NULL;
   if (in->session_destroying)
      in->session_destroying(in->user);
}

bool openxr_frame_locate_hands(openxr_frame_t *f, XrSpace base, XrTime time,
      struct retro_vr_controller_poses *out)
{
   if (!f->locate_hands)
   {
      memset(out, 0, sizeof(*out));
      return false;
   }
   return f->locate_hands(f->extra_user, base, time, out);
}

XrSwapchain openxr_frame_cursor(const openxr_frame_t *f)
{
   return f->cursor;
}

unsigned openxr_frame_cursor_w(const openxr_frame_t *f)
{
   /* Not said: 4096, as openxr_runtime's max_dim. */
   unsigned max = f->rt->max_width ? f->rt->max_width : 4096;
   if (max >= VIDEO_XR_CURSOR_W)
      return VIDEO_XR_CURSOR_W;
   return (max >= VIDEO_XR_CURSOR_TAGGED_W)
      ? VIDEO_XR_CURSOR_TAGGED_W : VIDEO_XR_CURSOR_UNTAGGED_W;
}

const char *openxr_frame_cursor_parts(const openxr_frame_t *f)
{
   unsigned w = openxr_frame_cursor_w(f);
   if (w == VIDEO_XR_CURSOR_W)
      return "cut outlines and tags";
   return (w == VIDEO_XR_CURSOR_TAGGED_W) ? "tags" : "no tags";
}

bool openxr_frame_start(openxr_frame_t *f)
{
   if (f->inline_host || f->thread)
      return false;
   video_xr_period_init(&f->period);
   retro_atomic_store_release_int(&f->period_ns, 0);
   f->tick_count    = 0;
   f->tick_interval = 0;
   f->asked_rate    = 0.0f;
   f->requested_rate = 0.0f;
   f->rate_retry_at = 0;
   f->asked_perf    = -1;
   f->perf_applied  = 0;
   f->perf_retry_at = 0;
   f->cursor_retry_time = 0;
   f->frame_failed  = false;
   retro_atomic_store_release_int(&f->thread_started, 0);
   retro_atomic_store_release_int(&f->quit, 0);
   retro_atomic_store_release_int(&f->poller, OPENXR_POLLER_XR);
   retro_spsc_clear(&f->events);
   openxr_session_set_alive(f->session, true);
   if (!(f->thread = sthread_create(openxr_frame_thread, f)))
   {
      openxr_session_set_alive(f->session, false);
      return false;
   }
   if (f->thread_hooks.start)
   {
      while (!retro_atomic_load_acquire_int(&f->thread_started))
      {
         int key = retro_eventcount_prepare_wait(&f->tick);
         if (retro_atomic_load_acquire_int(&f->thread_started))
         {
            retro_eventcount_cancel_wait(&f->tick);
            break;
         }
         retro_eventcount_commit_wait(&f->tick, key);
      }
      if (retro_atomic_load_acquire_int(&f->thread_started) < 0)
      {
         openxr_frame_stop(f);
         return false;
      }
   }
   return true;
}

void openxr_frame_stop(openxr_frame_t *f)
{
   if (!f->thread)
      return;
   retro_atomic_store_release_int(&f->quit, 1);
   /* A parked thread is woken; one the drawing thread's poll holds is
    * woken by that poll (openxr_frame_host_poll). */
   retro_atomic_thread_fence_seq_cst();
   retro_eventcount_notify(&f->idle);
   sthread_join(f->thread);
   f->thread = NULL;
   /* Nothing shows the session's frames now: a driver that presents on
    * (a staged content load keeps it up) draws none for it. */
   openxr_session_set_alive(f->session, false);
}

bool openxr_frame_start_inline(openxr_frame_t *f)
{
   if (f->thread)
      return false;
   video_xr_period_init(&f->period);
   retro_atomic_store_release_int(&f->period_ns, 0);
   f->asked_rate     = 0.0f;
   f->requested_rate = 0.0f;
   f->rate_retry_at = 0;
   f->asked_perf     = -1;
   f->perf_applied   = 0;
   f->perf_retry_at = 0;
   f->cursor_retry_time = 0;
   f->frame_failed   = false;
   f->pace_anchor_ns = 0;
   f->inline_host    = true;
   openxr_session_set_alive(f->session, true);
   return true;
}

void openxr_frame_stop_inline(openxr_frame_t *f)
{
   f->inline_host = false;
   if (f->session)
      openxr_session_set_alive(f->session, false);
}

bool openxr_frame_begin(openxr_frame_t *f, openxr_frame_begun_t *b)
{
   memset(b, 0, sizeof(*b));
   if (!f->inline_host)
      return false;
   openxr_session_poll(f->session);
   if (!openxr_session_running(f->session))
      return false;
   return openxr_frame_wait_begin(f, b, false);
}

void openxr_frame_end(openxr_frame_t *f, const openxr_frame_begun_t *b)
{
   retro_time_t sleep_us;
   int64_t period;
   if (!f->inline_host)
      return;
   if (b->begun)
   {
      openxr_frame_submit(f, b, false);
      return;
   }
   /* No headset frame: its last period on the clock, or the XR
    * thread's 10 ms while the session is down. */
   period = (int64_t)retro_atomic_load_acquire_int(&f->period_ns);
   if (period <= 0)
      period = 10000000;
   sleep_us = runloop_pace_schedule(&f->pace_anchor_ns, period,
         cpu_features_get_time_usec());
   if (sleep_us > 0)
      retro_sleep_us((unsigned)sleep_us);
}

void openxr_frame_repeat(openxr_frame_t *f, unsigned n)
{
   unsigned i;
   f->repeating = true;
   for (i = 0; i < n; i++)
   {
      openxr_frame_begun_t b;
      openxr_frame_begin(f, &b);
      openxr_frame_end(f, &b);
   }
   f->repeating = false;
}

/* The runtime's own recenter moves LOCAL, which the anchor is in: the
 * screens go back straight ahead, and a hotkey request with them. */
void openxr_frame_local_changed(openxr_frame_t *f)
{
   retro_atomic_store_release_int(&f->recenter, 0);
   video_xr_pose_identity(&f->tracked.anchor);
   openxr_frame_publish_tracked(f);
   retro_atomic_fetch_add_int(&f->recenters, 1);
   RARCH_LOG("[OpenXR] Recentered by the runtime.\n");
}

void openxr_frame_clear_quads(openxr_frame_t *f)
{
   video_xr_quad_set_t none;
   memset(&none, 0, sizeof(none));
   retro_seqlatch_publish(&f->quads_seq, f->quads_words, &none, sizeof(none));
}

XrTime openxr_frame_predicted_time(openxr_frame_t *f)
{
   openxr_tracked_t t;
   openxr_frame_read_tracked(f, &t);
   return t.predicted_time;
}

float openxr_frame_pixels_per_radian(openxr_frame_t *f)
{
   openxr_tracked_t t;
   openxr_frame_read_tracked(f, &t);
   return t.px_per_rad;
}

float openxr_frame_refresh_rate(openxr_frame_t *f)
{
   int ns = retro_atomic_load_acquire_int(&f->period_ns);
   return (ns > 0) ? (float)(1000000000.0 / (double)ns) : 0.0f;
}

void openxr_frame_set_pacing(openxr_frame_t *f, unsigned interval)
{
   retro_atomic_store_release_int(&f->interval, (int)interval);
   if (!interval)
      f->pace_mode = 0;
}

/* The next tick after the last one seen, or false after timeout_ns. */
static bool openxr_frame_wait_tick(openxr_frame_t *f, int64_t timeout_ns)
{
   int seq;
   cpu_features_bound_t bound;
   cpu_features_bound_begin(&bound, (retro_time_t)(timeout_ns / 1000));
   for (;;)
   {
      int key;
      retro_time_t left;
      seq = retro_atomic_load_acquire_int(&f->tick_seq);
      if (seq != f->tick_seen || !openxr_session_visible(f->session))
         break;
      if ((left = cpu_features_bound_left(&bound)) <= 0)
         break;
      key = retro_eventcount_prepare_wait(&f->tick);
      seq = retro_atomic_load_acquire_int(&f->tick_seq);
      if (seq != f->tick_seen || !openxr_session_visible(f->session))
      {
         retro_eventcount_cancel_wait(&f->tick);
         break;
      }
      if (!retro_eventcount_commit_wait_timeout(&f->tick, key, left))
      {
         seq = retro_atomic_load_acquire_int(&f->tick_seq);
         break;
      }
   }
   if (seq == f->tick_seen)
      return false;
   f->tick_seen = seq;
   return true;
}

void openxr_frame_pace_skip(openxr_frame_t *f)
{
   if (!f->tick_ready)
      return;
   f->tick_seen = retro_atomic_load_acquire_int(&f->tick_seq);
}

void openxr_frame_pace_wait(openxr_frame_t *f)
{
   int64_t period = (int64_t)retro_atomic_load_acquire_int(&f->period_ns)
      * retro_atomic_load_acquire_int(&f->interval);
   /* No XR-thread ticks to wait on, and pace_anchor_ns is the idle
    * clock's. */
   if (f->inline_host || period <= 0 || !f->tick_ready)
      return;
   if (openxr_session_visible(f->session))
   {
      if (f->pace_mode != 1)
         RARCH_LOG("[OpenXR] Pacing on the headset's frames.\n");
      f->pace_mode = 1;
      if (openxr_frame_wait_tick(f, period * 2))
         f->tick_late = false;
      else if (openxr_session_visible(f->session) && !f->tick_late)
      {
         f->tick_late = true;
         RARCH_WARN("[OpenXR] No headset frame for two intervals; the core carries on.\n");
      }
   }
   else
   {
      /* No ticks to wait on: keep the core's rate on the clock, laid
       * from the frame the headset stopped showing the session on. */
      retro_time_t sleep_us;
      retro_time_t now = cpu_features_get_time_usec();
      if (f->pace_mode != 2)
      {
         RARCH_LOG("[OpenXR] Pacing on the clock while the headset does not show the session.\n");
         f->pace_anchor_ns = (int64_t)now * 1000;
      }
      f->pace_mode = 2;
      openxr_frame_pace_skip(f);
      sleep_us     = runloop_pace_schedule(&f->pace_anchor_ns, period, now);
      if (sleep_us > 0)
         retro_sleep_us((unsigned)sleep_us);
   }
}

unsigned openxr_frame_refresh_rates(const openxr_frame_t *f,
      float *rates, unsigned cap)
{
   unsigned i;
   for (i = 0; i < f->num_rates && i < cap; i++)
      rates[i] = f->rates[i];
   return i;
}

void openxr_frame_request_rate(openxr_frame_t *f, float hz)
{
   int bits;
   memcpy(&bits, &hz, sizeof(bits));
   retro_atomic_store_release_int(&f->want_rate, bits);
}

void openxr_frame_publish(openxr_frame_t *f, const video_xr_quad_set_t *set)
{
   retro_seqlatch_publish(&f->quads_seq, f->quads_words, set, sizeof(*set));
}

void openxr_frame_publish_grabs(openxr_frame_t *f, const openxr_grabs_t *g)
{
   retro_seqlatch_publish(&f->grabs_seq, f->grabs_words, g, sizeof(*g));
}

void openxr_frame_publish_aims(openxr_frame_t *f, const openxr_aims_t *a)
{
   retro_seqlatch_publish(&f->aims_seq, f->aims_words, a, sizeof(*a));
}

void openxr_frame_publish_projection(openxr_frame_t *f,
      const openxr_projection_t *p)
{
   retro_seqlatch_publish(&f->proj_seq, f->proj_words, p, sizeof(*p));
}

void openxr_frame_clear_projection(openxr_frame_t *f)
{
   openxr_projection_t none;
   memset(&none, 0, sizeof(none));
   retro_seqlatch_publish(&f->proj_seq, f->proj_words, &none, sizeof(none));
}

void openxr_frame_get_anchor(openxr_frame_t *f, video_xr_pose_t *anchor)
{
   openxr_tracked_t t;
   openxr_frame_read_tracked(f, &t);
   *anchor = t.anchor;
}

void openxr_frame_get_quads(openxr_frame_t *f, video_xr_quad_set_t *out)
{
   retro_seqlatch_read(&f->quads_seq, f->quads_words, out, sizeof(*out));
}

void openxr_frame_set_placement(openxr_frame_t *f, unsigned placement)
{
   retro_atomic_store_release_int(&f->placement, (int)placement);
}

void openxr_frame_get_shown_quads(openxr_frame_t *f,
      video_xr_quad_set_t *out, XrSpace *space)
{
   unsigned i;
   openxr_screens_t at;
   openxr_frame_get_quads(f, out);
   retro_seqlatch_read(&f->screens_seq, f->screens_words, &at, sizeof(at));
   for (i = 0; i < out->num_quads; i++)
      video_xr_compose(&at.pose, &out->quads[i].pose,
            &out->quads[i].pose);
   *space = at.view ? f->session->view_space : f->session->local_space;
}

void openxr_frame_get_screens(openxr_frame_t *f, video_xr_pose_t *pose,
      XrSpace *space)
{
   openxr_screens_t at;
   retro_seqlatch_read(&f->screens_seq, f->screens_words, &at, sizeof(at));
   *pose  = at.pose;
   *space = at.view ? f->session->view_space : f->session->local_space;
}

void openxr_frame_get_aims(openxr_frame_t *f, openxr_aims_t *out)
{
   retro_seqlatch_read(&f->aims_seq, f->aims_words, out, sizeof(*out));
}

void openxr_frame_request_recenter(openxr_frame_t *f)
{
   retro_atomic_store_release_int(&f->recenter, 1);
}

int openxr_frame_recenters(openxr_frame_t *f)
{
   return retro_atomic_load_acquire_int(&f->recenters);
}

XrDuration openxr_frame_period(openxr_frame_t *f)
{
   return (XrDuration)retro_atomic_load_acquire_int(&f->period_ns);
}

/* A glyph's coverage from the font's atlas into a tag cell's cov at x,
 * y, kept VIDEO_XR_TAG_INSET inside the cell. */
static void openxr_frame_tag_glyph(const struct font_atlas *atlas,
      const struct font_glyph *g, int x, int y, uint8_t *cov)
{
   unsigned gx, gy;
   unsigned w  = VIDEO_SCALE_W(g->dims);
   unsigned h  = VIDEO_SCALE_H(g->dims);
   unsigned ax = VIDEO_SCALE_W(g->atlas_pos);
   unsigned ay = VIDEO_SCALE_H(g->atlas_pos);
   if (!atlas || !atlas->buffer || atlas->format != FONT_ATLAS_FORMAT_A8)
      return;
   for (gy = 0; gy < h && ay + gy < atlas->height; gy++)
      for (gx = 0; gx < w && ax + gx < atlas->width; gx++)
      {
         uint8_t a;
         int cx = x + (int)gx;
         int cy = y + (int)gy;
         if (     cx < VIDEO_XR_TAG_INSET || cy < VIDEO_XR_TAG_INSET
               || cx >= VIDEO_XR_TAG_COLS - VIDEO_XR_TAG_INSET
               || cy >= VIDEO_XR_TAG_ROWS - VIDEO_XR_TAG_INSET)
            continue;
         a = atlas->buffer[(ay + gy) * atlas->width + ax + gx];
         if (a > cov[cy * VIDEO_XR_TAG_COLS + cx])
            cov[cy * VIDEO_XR_TAG_COLS + cx] = a;
      }
}

/* A line of font's, size high, in whole rows above and below its
 * baseline: the font's own, or, where it gives none, a 1.25 em line
 * as a common font's. */
static void openxr_frame_tag_metrics(const font_renderer_driver_t *drv,
      void *font, unsigned size, int *asc, int *desc)
{
   struct font_line_metrics *m = NULL;
   *asc                        = (int)size;
   *desc                       = (int)size / 4;
   if (drv->get_line_metrics)
      drv->get_line_metrics(font, &m);
   if (m)
   {
      *asc  = (int)ceil(m->ascender);
      *desc = (int)ceil(m->descender);
   }
}

/* text in one line, centred in a tag cell's coverage cov, the line
 * (asc rows over its baseline, desc under) in the cell's text rows; a
 * line too tall loses the top of its ascender, never a descender. */
static void openxr_frame_tag_line(const font_renderer_driver_t *drv,
      void *font, int asc, int desc, const char *text, uint8_t *cov)
{
   const char *msg                   = text;
   size_t msg_len                    = strlen(text);
   void *font_data                   = font;
   const struct font_glyph *(*get_glyph)(void*, uint32_t) =
      drv->get_glyph;
   const struct font_glyph *glyph_q  = drv->get_glyph(font, '?');
   int line_x                        = 0;
   int spare                         = VIDEO_XR_TAG_TEXT_ROWS - asc - desc;
   int base                          = VIDEO_XR_TAG_ROWS
      - VIDEO_XR_TAG_INSET - desc - (spare > 0 ? spare / 2 : 0);
#define FONT_LAYOUT_ALIGNED 1
#define FONT_LAYOUT_LINE(line, width, count, bytes) \
   (void)(line); \
   line_x = ((int)VIDEO_XR_TAG_COLS - (int)(width)) / 2;
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
   openxr_frame_tag_glyph(drv->get_atlas(font), (glyph), \
         line_x + (pen_x) + (glyph)->draw_offset_x, \
         base - (pen_y) + (glyph)->draw_offset_y, cov);
#include "../font_layout.h"
}

/* Tag tag's words: the laser's, a screen's name or number, the
 * menu's. */
static void openxr_frame_tag_text(unsigned tag,
      const video_views_names_t *names, char *s, size_t len)
{
   if (!tag)
      strlcpy(s, msg_hash_to_str(MSG_OPENXR_EDIT_TAG_LASER), len);
   else if (tag == VIDEO_XR_MENU_SLOT + 1)
      strlcpy(s, msg_hash_to_str(MSG_OPENXR_EDIT_TAG_MENU), len);
   else if (names && *names->name[tag - 1])
      strlcpy(s, names->name[tag - 1], len);
   else
      snprintf(s, len, msg_hash_to_str(MSG_OPENXR_EDIT_TAG_SCREEN), tag);
}

/* The tags' default font, drawn smaller where its line is taller than
 * the rows, so no descender is cut. */
static void *openxr_frame_tag_font(const font_renderer_driver_t **drv,
      unsigned *size)
{
   int asc, desc;
   void *font = NULL;
   *size      = VIDEO_XR_TAG_FONT;
   if (!font_renderer_create_default(drv, &font, NULL, *size,
            FONT_ATLAS_FORMAT_A8))
      return NULL;
   openxr_frame_tag_metrics(*drv, font, *size, &asc, &desc);
   if (asc + desc <= VIDEO_XR_TAG_TEXT_ROWS)
      return font;
   if ((*drv)->free)
      (*drv)->free(font);
   font  = NULL;
   *size = VIDEO_XR_TAG_FONT * VIDEO_XR_TAG_TEXT_ROWS / (asc + desc);
   if (!*size || !font_renderer_create_default(drv, &font, NULL, *size,
            FONT_ATLAS_FORMAT_A8))
      return NULL;
   return font;
}

void openxr_frame_cursor_font_free(openxr_frame_t *f)
{
   if (f->tag_font && f->tag_drv && f->tag_drv->free)
      f->tag_drv->free(f->tag_font);
   f->tag_font       = NULL;
   f->tag_drv        = NULL;
   f->tag_font_tried = false;
}

/* Edit mode's tags into px, in the default font: @f's, loaded once and
 * kept, so a remake loads none; with no @f, one for this call. */
static void openxr_frame_cursor_tags(openxr_frame_t *f, uint8_t *px,
      bool bottom_up, const video_views_names_t *names)
{
   unsigned i;
   int asc, desc;
   uint8_t *cov                      = NULL;
   void *font                        = NULL;
   const font_renderer_driver_t *drv = NULL;
   unsigned size                     = 0;
   if (f && !f->tag_font_tried)
   {
      f->tag_font_tried = true;
      f->tag_font       = openxr_frame_tag_font(&f->tag_drv, &f->tag_size);
   }
   if (f)
   {
      drv  = f->tag_drv;
      font = f->tag_font;
      size = f->tag_size;
   }
   else
      font = openxr_frame_tag_font(&drv, &size);
   if (!font)
      return;
   openxr_frame_tag_metrics(drv, font, size, &asc, &desc);
   if ((cov = (uint8_t*)malloc(VIDEO_XR_TAG_COLS * VIDEO_XR_TAG_ROWS)))
   {
      for (i = 0; i < VIDEO_XR_TAGS; i++)
      {
         char text[64];
         openxr_frame_tag_text(i, names, text, sizeof(text));
         memset(cov, 0, VIDEO_XR_TAG_COLS * VIDEO_XR_TAG_ROWS);
         openxr_frame_tag_line(drv, font, asc, desc, text, cov);
         video_xr_tag_pixels(px, i, cov, bottom_up);
      }
      free(cov);
   }
   if (!f && drv->free)
      drv->free(font);
}

void openxr_frame_cursor_pixels(openxr_frame_t *f, uint8_t *px,
      unsigned w, bool bottom_up, const video_views_names_t *names)
{
   unsigned i;
   video_xr_cursor_pixels(px);
   if (w == VIDEO_XR_CURSOR_W)
      video_xr_cut_pixels(px, bottom_up);
   if (w >= VIDEO_XR_CURSOR_TAGGED_W)
      openxr_frame_cursor_tags(f, px, bottom_up, names);
   if (w < VIDEO_XR_CURSOR_W)
      for (i = 1; i < VIDEO_XR_CURSOR_H; i++)
         memmove(px + (size_t)i * w * 4,
               px + (size_t)i * VIDEO_XR_CURSOR_W * 4, (size_t)w * 4);
}
