/* SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_COMPAT_WIN32_GUID_H
#define LIBRETRO_COMPAT_WIN32_GUID_H

/* REFGUID, REFIID and REFCLSID are references in C++ even when the
 * caller uses CINTERFACE and dispatches through the C vtable. */
#ifdef __cplusplus
#define RETRO_GUID_REF(id) (id)
#else
#define RETRO_GUID_REF(id) (&(id))
#endif

#endif
