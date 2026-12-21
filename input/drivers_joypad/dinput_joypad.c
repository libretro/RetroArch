/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2020 - Daniel De Matteis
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
#include <stddef.h>
#include <string.h>
#include <wchar.h>
#define WIN32_LEAN_AND_MEAN
#include <windowsx.h>

#include <dinput.h>
#include <mmsystem.h>

#include <boolean.h>
#include <compat/strl.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../tasks/tasks_internal.h"
#include "../input_keymaps.h"
#include "../../retroarch.h"

#include "../../verbosity.h"

#include <queues/task_queue.h>

#include "dinput_joypad.h"

struct dinput_joypad_data g_pads[MAX_USERS];
unsigned g_joypad_cnt;

/* Joypad-owned DirectInput context, separate from the shared
 * keyboard/mouse context (g_dinput_ctx) in dinput.c: pad enumeration
 * and device creation run on the task queue - possibly a worker
 * thread - and a private context keeps that activity off the COM
 * object the main thread polls every frame. Created synchronously at
 * init (cheap; also preserves the driver-fallback semantics of a
 * failed DirectInput8Create()), used by the enumeration task,
 * released in dinput_joypad_destroy(). */
LPDIRECTINPUT8 g_dinput_joypad_ctx   = NULL;

/* True while this generation's pad enumeration is in flight. Set on
 * the main thread when its job is pushed; cleared on the main thread
 * when the job publishes or destroy() abandons it. */
volatile bool g_dinput_enum_inflight = false;

/* The current generation's job, or NULL. Main thread only. */
struct dinput_enum_job *g_dinput_enum_job = NULL;

/* Defined in dinput.c / dinput_input.c */
extern LPDIRECTINPUT8 g_dinput_ctx;

/* Shared by this driver and xinput_hybrid_joypad.c, which links
 * against this file (both are built only with HAVE_DINPUT). */

void dinput_pad_rebind_rumble(struct dinput_joypad_data *pad)
{
   pad->rumble_props.rgdwAxes              = &pad->rumble_axis;
   pad->rumble_props.rglDirection          = &pad->rumble_direction;
   pad->rumble_props.lpEnvelope            = &pad->rumble_envelope;
   pad->rumble_props.lpvTypeSpecificParams = &pad->rumble_force;
}

void dinput_pad_release(struct dinput_joypad_data *pad)
{
   unsigned r;

   for (r = 0; r < 2; r++)
   {
      if (pad->rumble_iface[r])
      {
         IDirectInputEffect_Stop(pad->rumble_iface[r]);
         IDirectInputEffect_Release(pad->rumble_iface[r]);
      }
   }

   if (pad->joypad)
   {
      IDirectInputDevice8_Unacquire(pad->joypad);
      IDirectInputDevice8_Release(pad->joypad);
   }

   free(pad->joy_name);
   memset(pad, 0, sizeof(*pad));
}

void dinput_pad_report_rumble(unsigned port,
      const struct dinput_joypad_data *pad)
{
   if (!pad->joypad)
      return;
   if (!pad->rumble_iface[0])
      RARCH_WARN("[DInput] Pad %u: strong rumble unavailable.\n", port);
   if (!pad->rumble_iface[1])
      RARCH_WARN("[DInput] Pad %u: weak rumble unavailable.\n", port);
}

struct dinput_enum_job *dinput_enum_job_new(void)
{
   unsigned i;
   struct dinput_enum_job *job = NULL;

   if (!g_dinput_joypad_ctx)
      return NULL;
   if (!(job = (struct dinput_enum_job*)calloc(1, sizeof(*job))))
      return NULL;

   job->ctx  = g_dinput_joypad_ctx;
   IDirectInput8_AddRef(job->ctx);
   job->hwnd = (HWND)video_driver_window_get();
   for (i = 0; i < MAX_USERS; i++)
      job->xuser[i] = -1;
   retro_atomic_store_release_int(&job->walk_done, 0);
   retro_atomic_store_release_int(&job->abandoned, 0);
   retro_atomic_store_release_int(&job->refs, 2);
   return job;
}

/* Frees the job and whatever pads it still holds. From whichever
 * thread drops the last reference: the walk's, if it outlived the
 * driver, which releases the COM objects it created itself. */
static void dinput_enum_job_unref(struct dinput_enum_job *job)
{
   unsigned i;

   if (retro_atomic_fetch_sub_int(&job->refs, 1) != 1)
      return;
   /* An abandoned walk still owns the pads it accepted. */
   for (i = 0; i < job->cnt; i++)
      dinput_pad_release(&job->pads[i]);
   if (job->ctx)
      IDirectInput8_Release(job->ctx);
   free(job);
}

void dinput_enum_job_poll(void)
{
   unsigned i;
   struct dinput_enum_job *job = g_dinput_enum_job;

   if (!job || !retro_atomic_load_acquire_int(&job->walk_done))
      return;

   g_dinput_enum_job      = NULL;
   g_dinput_enum_inflight = false;

   /* Both drivers zero g_pads at init. Move only the accepted pads,
    * then drop the job's ownership before either thread can free it. */
   memcpy(g_pads, job->pads, job->cnt * sizeof(*g_pads));
   for (i = 0; i < job->cnt; i++)
      dinput_pad_rebind_rumble(&g_pads[i]);
   g_joypad_cnt = job->cnt;
   job->cnt     = 0;

   job->done(job);
   dinput_enum_job_unref(job);
}

void dinput_enum_job_abandon(void)
{
   /* No wait. The walk holds its own references and writes only into
    * the job; it stops at its next device and frees the job itself. */
   struct dinput_enum_job *job = g_dinput_enum_job;

   g_dinput_enum_job      = NULL;
   g_dinput_enum_inflight = false;
   if (!job)
      return;
   retro_atomic_store_release_int(&job->abandoned, 1);
   dinput_enum_job_unref(job);
}

static void dinput_enum_job_walk(struct dinput_enum_job *job)
{
   job->run(job);
   retro_atomic_store_release_int(&job->walk_done, 1);
   dinput_enum_job_unref(job);
}

static void dinput_enum_job_task_handler(retro_task_t *task)
{
   struct dinput_enum_job *job = (struct dinput_enum_job*)task->user_data;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   dinput_enum_job_walk(job);
}

void dinput_enum_job_start(struct dinput_enum_job *job,
      dinput_enum_fn run, dinput_enum_fn done)
{
   retro_task_t *task = NULL;

   job->run               = run;
   job->done              = done;
   g_dinput_enum_job      = job;
   g_dinput_enum_inflight = true;

   if (!(task = task_init()))
   {
      /* Allocation failure: walk synchronously, as before the task
       * queue took this over. */
      dinput_enum_job_walk(job);
      dinput_enum_job_poll();
      return;
   }

   /* Detachable: EnumDevices() can block in the device stack for as
    * long as it likes, and the walk touches nothing but the job and
    * this task's flags, so the task queue may stop waiting for it. */
   task->handler   = dinput_enum_job_task_handler;
   task->user_data = job;
   task->flags    |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_DETACHABLE;
   task_queue_push(task);
}

#ifndef __DINPUT_JOYPAD_INL_H
#define __DINPUT_JOYPAD_INL_H

#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

#include <windowsx.h>
#include <dinput.h>
#include <mmsystem.h>

/* Forward declarations */
extern struct dinput_joypad_data g_pads[MAX_USERS];
extern unsigned g_joypad_cnt;
extern LPDIRECTINPUT8 g_dinput_ctx;
extern LPDIRECTINPUT8 g_dinput_joypad_ctx;
extern volatile bool g_dinput_enum_inflight;

void dinput_destroy_context(void);
bool dinput_init_context(void);

static void dinput_create_rumble_effects(struct dinput_joypad_data *pad,
      LPDIRECTINPUTDEVICE8 dev)
{
   /* Store rumble parameters in the pad struct so that rumble_props pointers
    * remain valid for the lifetime of the pad (fixes dangling-pointer UB). */
   pad->rumble_force.lMagnitude  = 0;
   pad->rumble_direction         = 0;
   pad->rumble_axis              = DIJOFS_X;

   pad->rumble_envelope.dwSize        = sizeof(DIENVELOPE);
   pad->rumble_envelope.dwAttackLevel  = 5000;
   pad->rumble_envelope.dwAttackTime   = 250000;
   pad->rumble_envelope.dwFadeLevel    = 0;
   pad->rumble_envelope.dwFadeTime     = 250000;

   pad->rumble_props.dwSize                  = sizeof(DIEFFECT);
   pad->rumble_props.dwFlags                 = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
   pad->rumble_props.dwDuration              = INFINITE;
   pad->rumble_props.dwStartDelay            = 0;
   pad->rumble_props.dwTriggerButton         = DIEB_NOTRIGGER;
   pad->rumble_props.dwTriggerRepeatInterval = 0;
   pad->rumble_props.cAxes                   = 1;
   pad->rumble_props.rgdwAxes                = &pad->rumble_axis;
   pad->rumble_props.rglDirection            = &pad->rumble_direction;
   pad->rumble_props.lpEnvelope              = &pad->rumble_envelope;
   pad->rumble_props.cbTypeSpecificParams    = sizeof(DICONSTANTFORCE);
   pad->rumble_props.lpvTypeSpecificParams   = &pad->rumble_force;
   pad->rumble_props.dwGain                  = 0;

   /* --- strong motor (X axis) --- */
#ifdef __cplusplus
   if (IDirectInputDevice8_CreateEffect(dev, GUID_ConstantForce,
         &pad->rumble_props, &pad->rumble_iface[0], NULL) != DI_OK)
#else
   if (IDirectInputDevice8_CreateEffect(dev, &GUID_ConstantForce,
         &pad->rumble_props, &pad->rumble_iface[0], NULL) != DI_OK)
#endif
      pad->rumble_iface[0] = NULL;

   /* --- weak motor (Y axis) --- */
   pad->rumble_axis = DIJOFS_Y;
#ifdef __cplusplus
   if (IDirectInputDevice8_CreateEffect(dev, GUID_ConstantForce,
         &pad->rumble_props, &pad->rumble_iface[1], NULL) != DI_OK)
#else
   if (IDirectInputDevice8_CreateEffect(dev, &GUID_ConstantForce,
         &pad->rumble_props, &pad->rumble_iface[1], NULL) != DI_OK)
#endif
      pad->rumble_iface[1] = NULL;
}

static BOOL CALLBACK enum_axes_cb(
      const DIDEVICEOBJECTINSTANCE *inst, void *p)
{
   DIPROPRANGE          range;
   LPDIRECTINPUTDEVICE8 joypad = (LPDIRECTINPUTDEVICE8)p;

   range.diph.dwSize       = sizeof(DIPROPRANGE);
   range.diph.dwHeaderSize = sizeof(DIPROPHEADER);
   range.diph.dwHow        = DIPH_BYID;
   range.diph.dwObj        = inst->dwType;
   range.lMin              = -0x7fff;
   range.lMax              =  0x7fff;

   IDirectInputDevice8_SetProperty(joypad, DIPROP_RANGE, &range.diph);
   return DIENUM_CONTINUE;
}

/* The pad on @port's view; NULL with none there */
static const input_pad_view_t *dinput_joypad_view(unsigned port)
{
   if (port >= MAX_USERS || !g_pads[port].joypad)
      return NULL;
   return &g_pads[port].view;
}

static int32_t dinput_joypad_button(unsigned port, uint16_t joykey)
{
   const input_pad_view_t *v = dinput_joypad_view(port);
   return v ? input_pad_view_button(v, joykey) : 0;
}

static void dinput_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   const input_pad_view_t *v = dinput_joypad_view(port);
   if (v)
      *state = v->buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t dinput_joypad_axis(unsigned port, uint32_t joyaxis)
{
   const input_pad_view_t *v = dinput_joypad_view(port);
   return v ? input_pad_view_axis(v, joyaxis) : 0;
}

static int16_t dinput_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   const input_pad_view_t *v = dinput_joypad_view(joypad_info->joy_idx);
   return v ? input_pad_view_state(v, joypad_info, joykeys, joyaxes) : 0;
}

static bool dinput_joypad_query_pad(unsigned port)
{
   return port < MAX_USERS && g_pads[port].joypad;
}

static bool dinput_joypad_set_rumble(unsigned port,
      enum retro_rumble_effect type, uint16_t strength)
{
   /* RETRO_RUMBLE_STRONG == 0, RETRO_RUMBLE_WEAK == 1 — map directly */
   int iface_idx = (type == RETRO_RUMBLE_STRONG) ? 0 : 1;

   if (port >= g_joypad_cnt || !g_pads[port].rumble_iface[iface_idx])
      return false;

   if (strength)
   {
      /* Integer approximation: avoids float/double entirely.
       * strength in [0, 65535], DI_FFNOMINALMAX = 10000.
       * Result fits in DWORD. */
      g_pads[port].rumble_props.dwGain =
            (DWORD)(((unsigned)strength * (unsigned)DI_FFNOMINALMAX) / 65535u);
      IDirectInputEffect_SetParameters(g_pads[port].rumble_iface[iface_idx],
            &g_pads[port].rumble_props, DIEP_GAIN | DIEP_START);
   }
   else
      IDirectInputEffect_Stop(g_pads[port].rumble_iface[iface_idx]);

   return true;
}

static bool dinput_joypad_ctx_create(void)
{
   if (!g_dinput_joypad_ctx)
   {
#ifdef __cplusplus
      if (!(SUCCEEDED(DirectInput8Create(
                     GetModuleHandle(NULL), DIRECTINPUT_VERSION,
                     IID_IDirectInput8,
                     (void**)&g_dinput_joypad_ctx, NULL))))
#else
      if (!(SUCCEEDED(DirectInput8Create(
                     GetModuleHandle(NULL), DIRECTINPUT_VERSION,
                     &IID_IDirectInput8,
                     (void**)&g_dinput_joypad_ctx, NULL))))
#endif
         return false;
   }
   return true;
}

static void dinput_joypad_destroy(void)
{
   unsigned i;

   /* An enumeration still walking the device tree is let go rather
    * than joined: it fills its own job, not g_pads[], and releases
    * what it found when it ends. Nothing here waits on it. */
   dinput_enum_job_abandon();

   /* No input_config_clear_device_name() here. Disconnects are
    * announced from poll() - joypad_driver_reinit() runs it once
    * more before destroy() for exactly that - and
    * input_autoconfigure_disconnect() clears the whole port record.
    * Clearing just the name here left vid, pid and the
    * autoconfigured flag behind, and blanked the field that
    * input_autoconfigure_connect_ex() compares against to suppress
    * a repeat 'configured in port' notification. No other joypad
    * driver does this. */
   for (i = 0; i < MAX_USERS; i++)
      dinput_pad_release(&g_pads[i]);

   g_joypad_cnt = 0;

   if (g_dinput_joypad_ctx)
   {
      IDirectInput8_Release(g_dinput_joypad_ctx);
      g_dinput_joypad_ctx = NULL;
   }
}

static const char *dinput_joypad_name(unsigned port)
{
   if (port < MAX_USERS)
      return g_pads[port].joy_name;
   return NULL;
}

#endif /* __DINPUT_JOYPAD_INL_H */

#ifndef __DINPUT_JOYPAD_EXCL_INL_H
#define __DINPUT_JOYPAD_EXCL_INL_H

#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

#include <windowsx.h>
#include <dinput.h>
#include <mmsystem.h>

#include "../common/input_ignore_devices.h"

/* ---------------------------------------------------------------------------
 * dinput_joypad_cleanup_pad
 *
 * Releases the DirectInput device and frees heap-allocated name strings
 * for the pad at the given index, then zeroes the slot.  Used both for
 * error roll-back during enumeration and for disconnect cleanup.
 * --------------------------------------------------------------------------*/
static void dinput_joypad_cleanup_pad(unsigned idx)
{
   /* Also stops and releases the rumble effects, which a disconnect
    * used to leave behind. */
   dinput_pad_release(&g_pads[idx]);
}


static void dinput_joypad_poll(void)
{
   unsigned i;

   /* Publishes the pads of a walk that has ended since last frame. */
   dinput_enum_job_poll();
   /* Only iterate connected pad slots — avoids touching empty entries.
    * Note: disconnect via cleanup_pad zeroes the slot but does not compact
    * the array, so mid-array gaps have pad->joypad == NULL and are skipped
    * by the existing NULL check below. */
   for (i = 0; i < g_joypad_cnt; i++)
   {
      HRESULT ret;
      struct dinput_joypad_data *pad = &g_pads[i];

      if (!pad->joypad)
         continue;

      /* If Poll() fails, attempt to re-acquire and poll again.
       * If that also fails, skip this pad for this frame.
       * Zero the cached state first: DirectInput devices lose
       * acquisition on focus loss (alt-tab, UAC prompt, screen
       * saver), and 'joy_state' would otherwise keep reporting
       * whatever was held at that moment - including rgdwPOV[],
       * so a D-pad direction held when focus was lost is seen as
       * still held for the whole unfocused period and beyond. */
      if (FAILED(IDirectInputDevice8_Poll(pad->joypad)))
         if (  FAILED(IDirectInputDevice8_Acquire(pad->joypad))
            || FAILED(IDirectInputDevice8_Poll(pad->joypad)))
         {
            dinput_pad_release_state(pad);
            continue;
         }

      ret = IDirectInputDevice8_GetDeviceState(pad->joypad,
            sizeof(DIJOYSTATE2), &pad->joy_state);

      if (ret == DIERR_INPUTLOST || ret == DIERR_NOTACQUIRED)
      {
         input_autoconfigure_disconnect(i, g_pads[i].joy_friendly_name);
         dinput_joypad_cleanup_pad(i);
      }
      else
         dinput_pad_make_view(pad);
      /* GetDeviceState writes the full DIJOYSTATE2 on success, so no
       * pre-zeroing is needed.  On failure the pad is cleaned up above,
       * which zeroes the entire slot including joy_state. */
   }
}

void dinput_pad_copy_names(struct dinput_joypad_data *pad,
      const DIDEVICEINSTANCE *inst)
{
   /* The callback owns the source strings. Keep one copy of each
    * distinct name in the pad's allocation. */
   char *names;
#ifdef UNICODE
   bool same_name = wcscmp(inst->tszProductName, inst->tszInstanceName) == 0;
   int product_len = WideCharToMultiByte(CP_UTF8, 0, inst->tszProductName,
         -1, NULL, 0, NULL, NULL);
   int instance_len = same_name ? 0 : WideCharToMultiByte(CP_UTF8, 0,
         inst->tszInstanceName, -1, NULL, 0, NULL, NULL);
   if (!product_len || (!same_name && !instance_len))
      return;
#else
   bool same_name = strcmp(inst->tszProductName, inst->tszInstanceName) == 0;
   size_t product_len  = strlen(inst->tszProductName) + 1;
   size_t instance_len = same_name ? 0 : strlen(inst->tszInstanceName) + 1;
#endif

   if (!(names = (char*)malloc(product_len + instance_len)))
      return;
#ifdef UNICODE
   if (   !WideCharToMultiByte(CP_UTF8, 0, inst->tszProductName,
               -1, names, product_len, NULL, NULL)
       || (!same_name && !WideCharToMultiByte(CP_UTF8, 0, inst->tszInstanceName,
               -1, names + product_len, instance_len, NULL, NULL)))
   {
      free(names);
      return;
   }
#else
   memcpy(names, inst->tszProductName, product_len);
   if (!same_name)
      memcpy(names + product_len, inst->tszInstanceName, instance_len);
#endif
   pad->joy_name          = names;
   pad->joy_friendly_name = same_name ? names : names + product_len;
}

static BOOL CALLBACK enum_joypad_cb(const DIDEVICEINSTANCE *inst, void *p)
{
   /* Runs on the task queue. Fills the job only; the main thread
    * sees none of it until the job's callback moves it over. */
   struct dinput_enum_job *job    = (struct dinput_enum_job*)p;
   LPDIRECTINPUTDEVICE8 dev       = NULL;
   struct dinput_joypad_data *pad = NULL;

   if (retro_atomic_load_acquire_int(&job->abandoned) || job->cnt == MAX_USERS)
      return DIENUM_STOP;

   pad = &job->pads[job->cnt];

#ifdef __cplusplus
   if (FAILED(IDirectInput8_CreateDevice(
               job->ctx, inst->guidInstance, &dev, NULL)))
#else
   if (FAILED(IDirectInput8_CreateDevice(
               job->ctx, &inst->guidInstance, &dev, NULL)))
#endif
      return DIENUM_CONTINUE;

   /* VID is in the low 16 bits of guidProduct.Data1,
    * PID is in the high 16 bits. */
   pad->vid = (int32_t)(inst->guidProduct.Data1 & 0xFFFFu);
   pad->pid = (int32_t)(inst->guidProduct.Data1 >> 16);

   /* Another program reads it and stands in for it (Steam Input) */
   if (input_device_ignored((uint16_t)pad->vid, (uint16_t)pad->pid))
      goto cfg_failed;

   /* A pad already listed, on its other link */
   pad->link_addr = dinput_pad_link_addr(dev, pad->vid, pad->pid);
   if (dinput_pad_is_link(job->pads, job->cnt, pad->link_addr))
      goto cfg_failed;

   /* Set data format to extended joystick state.
    * If either SetDataFormat or SetCooperativeLevel fails the device
    * is unusable - release everything and move on to the next pad. */
   if (FAILED(IDirectInputDevice8_SetDataFormat(dev, &c_dfDIJoystick2)))
      goto cfg_failed;

   if (FAILED(IDirectInputDevice8_SetCooperativeLevel(dev, job->hwnd,
         DISCL_EXCLUSIVE | DISCL_BACKGROUND)))
      goto cfg_failed;

   IDirectInputDevice8_EnumObjects(dev, enum_axes_cb,
         dev, DIDFT_ABSAXIS);

   dinput_create_rumble_effects(pad, dev);

   /* Only accepted pads outlive the enumeration callback. */
   dinput_pad_copy_names(pad, inst);
   pad->joypad = dev;
   job->cnt++;
   return DIENUM_CONTINUE;

cfg_failed:
   IDirectInputDevice8_Release(dev);
   memset(pad, 0, sizeof(*pad));
   return DIENUM_CONTINUE;
}

static void dinput_joypad_autoconf_flush(void)
{
   unsigned i;
   for (i = 0; i < g_joypad_cnt; i++)
   {
      if (!g_pads[i].joypad)
         continue;
      input_autoconfigure_connect(
            g_pads[i].joy_name,
            g_pads[i].joy_friendly_name,
            NULL,
            dinput_joypad.ident,
            i,
            g_pads[i].vid,
            g_pads[i].pid);
   }
}

static void dinput_joypad_enum_run(struct dinput_enum_job *job)
{
   /* EnumDevices() walks the whole HID/PnP tree synchronously and
    * can stall for seconds if a device driver stack (e.g. Bluetooth)
    * is still coming up after a fresh boot - which is exactly why it
    * runs on the task queue instead of blocking startup. */
   IDirectInput8_EnumDevices(job->ctx, DI8DEVCLASS_GAMECTRL,
         enum_joypad_cb, job, DIEDFL_ATTACHEDONLY);
}

static void dinput_joypad_enum_done(struct dinput_enum_job *job)
{
   unsigned i;
   for (i = 0; i < g_joypad_cnt; i++)
      dinput_pad_report_rumble(i, &g_pads[i]);
   dinput_joypad_autoconf_flush();
}

static void *dinput_joypad_init(void *data)
{
   struct dinput_enum_job *job = NULL;

   if (!dinput_joypad_ctx_create())
      return NULL;
   /* Zero the pad array; dinput_joypad_destroy() uses memset() on the same
    * region, so we stay consistent and avoid partial-initialisation bugs. */
   ZeroMemory(g_pads, sizeof(g_pads));
   g_joypad_cnt = 0;

   if (!(job = dinput_enum_job_new()))
   {
      RARCH_ERR("[DInput] Could not allocate pad enumeration.\n");
      return (void*)-1;
   }

   dinput_enum_job_start(job, dinput_joypad_enum_run,
         dinput_joypad_enum_done);

   return (void*)-1;
}

#endif /* __DINPUT_JOYPAD_EXCL_INL_H */

input_device_driver_t dinput_joypad = {
   dinput_joypad_init,
   dinput_joypad_query_pad,
   dinput_joypad_destroy,
   dinput_joypad_button,
   dinput_joypad_state,
   dinput_joypad_get_buttons,
   dinput_joypad_axis,
   dinput_joypad_poll,
   dinput_joypad_set_rumble,
   NULL, /* set_rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   dinput_joypad_name,
   "dinput",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   dinput_joypad_view
};
