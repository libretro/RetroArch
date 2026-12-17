/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier:
 * GPL-3.0-or-later */
#ifndef RECORD_EGL_H
#define RECORD_EGL_H
#include <EGL/egl.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS

/* Android's EGL headers declare the core entry points without the PFNEGL*
 * typedefs provided by newer Khronos headers. Keep the recording loader's
 * types private to the project and preserve EGL's calling convention. */
typedef const char *(EGLAPIENTRYP record_egl_query_string_t)(
      EGLDisplay display, EGLint name);
typedef EGLBoolean (EGLAPIENTRYP record_egl_get_config_attrib_t)(
      EGLDisplay display, EGLConfig config, EGLint attribute, EGLint *value);
typedef EGLContext (EGLAPIENTRYP record_egl_create_context_t)(
      EGLDisplay display, EGLConfig config, EGLContext share,
      const EGLint *attributes);
typedef EGLSurface (EGLAPIENTRYP record_egl_create_window_surface_t)(
      EGLDisplay display, EGLConfig config, EGLNativeWindowType window,
      const EGLint *attributes);
typedef EGLBoolean (EGLAPIENTRYP record_egl_destroy_context_t)(
      EGLDisplay display, EGLContext context);
typedef EGLBoolean (EGLAPIENTRYP record_egl_destroy_surface_t)(
      EGLDisplay display, EGLSurface surface);
typedef EGLBoolean (EGLAPIENTRYP record_egl_query_surface_t)(
      EGLDisplay display, EGLSurface surface, EGLint attribute, EGLint *value);
typedef EGLenum (EGLAPIENTRYP record_egl_query_api_t)(void);
typedef EGLContext (EGLAPIENTRYP record_egl_get_current_context_t)(void);
typedef EGLDisplay (EGLAPIENTRYP record_egl_get_current_display_t)(void);
typedef EGLSurface (EGLAPIENTRYP record_egl_get_current_surface_t)(EGLint mode);
typedef EGLBoolean (EGLAPIENTRYP record_egl_make_current_t)(
      EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context);
typedef EGLBoolean (EGLAPIENTRYP record_egl_swap_buffers_t)(
      EGLDisplay display, EGLSurface surface);
typedef __eglMustCastToProperFunctionPointerType
      (EGLAPIENTRYP record_egl_get_proc_address_t)(const char *name);
typedef EGLBoolean (EGLAPIENTRYP record_egl_terminate_t)(EGLDisplay display);
typedef EGLDisplay (EGLAPIENTRYP record_egl_get_display_t)(
      EGLNativeDisplayType display);
typedef EGLBoolean (EGLAPIENTRYP record_egl_initialize_t)(
      EGLDisplay display, EGLint *major, EGLint *minor);
typedef EGLBoolean (EGLAPIENTRYP record_egl_choose_config_t)(
      EGLDisplay display, const EGLint *attributes, EGLConfig *configs,
      EGLint capacity, EGLint *count);
RETRO_END_DECLS
#endif
