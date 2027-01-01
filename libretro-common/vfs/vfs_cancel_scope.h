/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vfs_cancel_scope.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_VFS_CANCEL_SCOPE_H__
#define __LIBRETRO_SDK_VFS_CANCEL_SCOPE_H__

/* The thread's vfs_cancel_t, for the backends' own files. Those built as
 * one share it, which a caller that sets every backend's and takes them
 * back in reverse does not notice. */

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#include "vfs_cancel.h"

#if defined(HAVE_THREADS) && defined(HAVE_THREAD_STORAGE)
static sthread_tls_once_t vfs_cancel_key;
#elif !defined(HAVE_THREADS)
static vfs_cancel_t *vfs_cancel_st;
#elif defined(RTHREADS_COMPILER_TLS)
static RTHREADS_COMPILER_TLS vfs_cancel_t *vfs_cancel_st;
#else
#define VFS_NO_CANCEL_SCOPE
#endif

static vfs_cancel_t *vfs_cancel_now(void)
{
#if defined(HAVE_THREADS) && defined(HAVE_THREAD_STORAGE)
   sthread_tls_t *key = sthread_tls_get_key(&vfs_cancel_key);
   return key ? (vfs_cancel_t*)sthread_tls_get(key) : NULL;
#elif defined(VFS_NO_CANCEL_SCOPE)
   return NULL;
#else
   return vfs_cancel_st;
#endif
}

static vfs_cancel_t *vfs_cancel_set(vfs_cancel_t *scope)
{
   vfs_cancel_t *previous = vfs_cancel_now();
#if defined(HAVE_THREADS) && defined(HAVE_THREAD_STORAGE)
   sthread_tls_t *key = sthread_tls_get_key(&vfs_cancel_key);
   if (key)
      sthread_tls_set(key, scope);
#elif defined(VFS_NO_CANCEL_SCOPE)
   (void)scope;
#else
   vfs_cancel_st = scope;
#endif
   return previous;
}

#endif
