/*  RetroArch - A frontend for libretro.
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

#ifndef __RARCH_SHARE_CANCEL_H
#define __RARCH_SHARE_CANCEL_H

#include <retro_inline.h>

#include "libretro-common/vfs/vfs_cancel.h"
#if defined(HAVE_SMBCLIENT) && defined(HAVE_RETROSMB)
#include "libretro-common/vfs/vfs_implementation_smb.h"
#endif
#ifdef HAVE_NFSCLIENT
#include "libretro-common/vfs/vfs_implementation_nfs.h"
#endif

/* From here to share_cancel_end(), this thread's waits for a share are
 * given up once @cancelled says so. */
static INLINE void share_cancel_begin(vfs_cancel_t *scope,
      bool (*cancelled)(void*), void *userdata)
{
   scope->cancelled = cancelled;
   scope->userdata  = userdata;
#if defined(HAVE_SMBCLIENT) && defined(HAVE_RETROSMB)
   smb_cancel_scope(scope);
#endif
#ifdef HAVE_NFSCLIENT
   nfs_cancel_scope(scope);
#endif
}

static INLINE void share_cancel_end(void)
{
#ifdef HAVE_NFSCLIENT
   nfs_cancel_scope(NULL);
#endif
#if defined(HAVE_SMBCLIENT) && defined(HAVE_RETROSMB)
   smb_cancel_scope(NULL);
#endif
}

#endif
