/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (disk_control_interface.c).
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
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <string/stdstring.h>
#include <file/file_path.h>

#include <compat/strl.h>

#include "paths.h"
#include "file_path_special.h"
#include "retroarch.h"
#include "verbosity.h"
#include "msg_hash.h"

#include "disk_control_interface.h"

#ifdef HAVE_GFX_WIDGETS
#include "gfx/gfx_widgets.h"
#endif

#ifdef HAVE_CHEEVOS
#include "cheevos/cheevos.h"
#endif

/*****************/
/* Configuration */
/*****************/

/**
 * disk_control_reset_callback:
 *
 * Sets all disk interface callback functions
 * to NULL
 **/
static void disk_control_reset_callback(
      disk_control_interface_t *disk_control)
{
   if (!disk_control)
      return;

   memset(&disk_control->cb, 0,
         sizeof(struct retro_disk_control_ext_callback));
   disk_control->swap_from = 0;
}

/**
 * disk_control_set_callback:
 *
 * Set v0 disk interface callback functions
 **/
void disk_control_set_callback(
      disk_control_interface_t *disk_control,
      const struct retro_disk_control_callback *cb)
{
   if (!disk_control)
      return;

   disk_control_reset_callback(disk_control);

   if (!cb)
      return;

   disk_control->cb.set_eject_state     = cb->set_eject_state;
   disk_control->cb.get_eject_state     = cb->get_eject_state;
   disk_control->cb.get_image_index     = cb->get_image_index;
   disk_control->cb.set_image_index     = cb->set_image_index;
   disk_control->cb.get_num_images      = cb->get_num_images;
   disk_control->cb.replace_image_index = cb->replace_image_index;
   disk_control->cb.add_image_index     = cb->add_image_index;
}

/**
 * disk_control_set_ext_callback:
 *
 * Set v1+ disk interface callback functions
 **/
void disk_control_set_ext_callback(
      disk_control_interface_t *disk_control,
      const struct retro_disk_control_ext_callback *cb)
{
   if (!disk_control)
      return;

   disk_control_reset_callback(disk_control);

   if (!cb)
      return;

   disk_control->cb.set_eject_state     = cb->set_eject_state;
   disk_control->cb.get_eject_state     = cb->get_eject_state;
   disk_control->cb.get_image_index     = cb->get_image_index;
   disk_control->cb.set_image_index     = cb->set_image_index;
   disk_control->cb.get_num_images      = cb->get_num_images;
   disk_control->cb.replace_image_index = cb->replace_image_index;
   disk_control->cb.add_image_index     = cb->add_image_index;

   disk_control->cb.set_initial_image   = cb->set_initial_image;
   disk_control->cb.get_image_path      = cb->get_image_path;
   disk_control->cb.get_image_label     = cb->get_image_label;
}

/**********/
/* Status */
/**********/

/**
 * disk_control_enabled:
 *
 * Leaf function.
 *
 * @return true if core supports basic disk control functionality
 * - set_eject_state
 * - get_eject_state
 * - get_image_index
 * - set_image_index
 * - get_num_images
 **/
bool disk_control_enabled(
      disk_control_interface_t *disk_control)
{
   if (     disk_control
         && disk_control->cb.set_eject_state
         && disk_control->cb.get_eject_state
         && disk_control->cb.get_image_index
         && disk_control->cb.set_image_index
         && disk_control->cb.get_num_images)
      return true;
   return false;
}

/**
 * disk_control_append_enabled:
 *
 * Leaf function.
 *
 * @return true if core supports disk append functionality
 * - replace_image_index
 * - add_image_index
 **/
bool disk_control_append_enabled(
      disk_control_interface_t *disk_control)
{
   if (     disk_control
         && disk_control->cb.replace_image_index
         && disk_control->cb.add_image_index)
      return true;
   return false;
}

/**
 * disk_control_image_label_enabled:
 *
 * Leaf function.
 *
 * @return true if core supports image labels
 * - get_image_label
 **/
bool disk_control_image_label_enabled(
      disk_control_interface_t *disk_control)
{
   return disk_control && disk_control->cb.get_image_label;
}

/**
 * disk_control_initial_image_enabled:
 *
 * Leaf function.
 *
 * @return true if core supports setting initial disk index
 * - set_initial_image
 * - get_image_path
 **/
bool disk_control_initial_image_enabled(
      disk_control_interface_t *disk_control)
{
   if (     disk_control
         && disk_control->cb.set_initial_image
         && disk_control->cb.get_image_path)
      return true;
   return false;
}

/***********/
/* Getters */
/***********/

/**
 * disk_control_get_eject_state:
 *
 * @return true if disk is currently ejected
 **/
bool disk_control_get_eject_state(
      disk_control_interface_t *disk_control)
{
   if (!disk_control || !disk_control->cb.get_eject_state)
      return false;
   return disk_control->cb.get_eject_state();
}

/**
 * disk_control_get_num_images:
 *
 * @return number of disk images registered by the core
 **/
unsigned disk_control_get_num_images(
      disk_control_interface_t *disk_control)
{
   if (!disk_control || !disk_control->cb.get_num_images)
      return 0;
   return disk_control->cb.get_num_images();
}

/**
 * disk_control_get_image_index:
 *
 * @return currently selected disk image index
 **/
unsigned disk_control_get_image_index(
      disk_control_interface_t *disk_control)
{
   if (!disk_control || !disk_control->cb.get_image_index)
      return 0;
   return disk_control->cb.get_image_index();
}

/**
 * disk_control_get_image_label:
 *
 * Fetches core-provided disk image label
 * (label is set to an empty string if core
 * does not support image labels)
 **/
void disk_control_get_image_label(
      disk_control_interface_t *disk_control,
      unsigned index, char *s, size_t len)
{
   if (!s || len < 1)
      return;

   if (!disk_control)
      goto error;

   if (!disk_control->cb.get_image_label)
      goto error;

   if (!disk_control->cb.get_image_label(index, s, len))
      goto error;

   return;

error:
   s[0] = '\0';
}

/***********/
/* Setters */
/***********/

/**
 * disk_control_get_index_set_msg:
 *
 * Generates an appropriate log/notification message
 * for a disk index change event
 **/
static size_t disk_control_get_index_set_msg(
      disk_control_interface_t *disk_control,
      unsigned num_images, unsigned index, bool success,
      unsigned *msg_duration, char *s, size_t len)
{
   size_t _len    = 0;
   if (!disk_control || !msg_duration || !s || len < 1)
      return 0;
   /* Check whether image was inserted or removed */
   if (index < num_images)
   {
      bool has_label = false;
      int n;

      _len = strlcpy(s,
            success
            ? msg_hash_to_str(MSG_SETTING_DISK_IN_TRAY)
            : msg_hash_to_str(MSG_FAILED_TO_SET_DISK), len);
      if (_len >= len - 1)
      {
         *msg_duration = success ? 60 : 180;
         return len - 1;
      }

      /* The core writes the label straight after the
       * " - " separator, which is dropped if it has none */
      n = snprintf(s + _len, len - _len, ": %u/%u - ",
            index + 1, num_images);
      if (n > 0 && (size_t)n < len - _len)
      {
         _len += (size_t)n;
         disk_control_get_image_label(
               disk_control, index, s + _len, len - _len);
         s[len - 1] = '\0';
         if ((has_label = (s[_len] != '\0')))
            _len += strlen(s + _len);
         else
            s[_len -= 3] = '\0';
      }
      else
         _len += strlen(s + _len);

      /* Get message duration
       * > Default is 60
       * > If a label is shown, then increase duration by 50%
       * > For errors, duration is always 180 */
      *msg_duration  = success ? (has_label ? 90 : 60) : 180;
   }
   else
   {
      *msg_duration = success ? 60 : 180;
      _len += strlcpy(
            s,
            success
            ? msg_hash_to_str(MSG_REMOVED_DISK_FROM_TRAY)
            : msg_hash_to_str(MSG_FAILED_TO_REMOVE_DISK_FROM_TRAY),
            len);
   }
   return _len;
}

/* Whether the image at @path went with its drive. In an archive, whether
 * that did. What only the core knows how to open is not looked for. */
static bool disk_control_path_is_away(char *path)
{
   bool ret;
   char *delim;
   if (!path_is_absolute(path) || strstr(path, "://"))
      return false;
   if ((delim = (char*)path_get_archive_delim(path)))
      *delim = '\0';
   ret = path_dir_is_away(path);
   if (delim)
      *delim = '#';
   return ret;
}

/* Says so when the image, whose path is at @at of @s, went with its drive.
 * @s has room for a last '"' */
static bool disk_control_tell_path_away(char *s, size_t at)
{
   size_t _len;
   if (!disk_control_path_is_away(s + at))
      return false;
   _len      = at + strlen(s + at);
   s[_len++] = '"';
   s[_len]   = '\0';
   RARCH_ERR("[Disc] %s\n", s);
   runloop_msg_queue_push(s, _len, 2, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   return true;
}

/* As above for image @index */
static bool disk_control_tell_away(
      disk_control_interface_t *disk_control, unsigned index)
{
   char msg[PATH_MAX_LENGTH + 256];
   size_t _len;
   if (     !disk_control->cb.get_image_path
         || !disk_control->cb.get_num_images
         || index >= disk_control->cb.get_num_images())
      return false;
   _len = snprintf(msg, sizeof(msg), "%s \"",
         msg_hash_to_str(MSG_NOT_FOUND_OR_DRIVE_AWAY));
   if (_len >= sizeof(msg) - 2)
      return false;
   msg[_len + 1] = '\0';
   msg[_len]     = '\0';
   return disk_control->cb.get_image_path(index,
               msg + _len, sizeof(msg) - 1 - _len)
         && disk_control_tell_path_away(msg, _len);
}

/* The disc that is selected is the one to start with the next time */
static void disk_control_record_index(disk_control_interface_t *disk_control)
{
   /* The index changed, so the record is modified whatever
    * the path: the core writes the path into it in place */
   disk_index_file_t *record = &disk_control->index_record;
   if (     !disk_control->record_enabled
         || !disk_control->cb.get_image_index
         || !disk_control->cb.get_image_path)
      return;
   record->image_index       = disk_control->cb.get_image_index();
   record->modified          = true;
   if (disk_control->cb.get_image_path(record->image_index,
            record->image_path, sizeof(record->image_path)))
      record->image_path[sizeof(record->image_path) - 1] = '\0';
   else
   {
      record->image_index    = 0;
      record->image_path[0]  = '\0';
   }
}

/**
 * disk_control_set_eject_state:
 *
 * Sets the eject state of the virtual disk tray
 **/
bool disk_control_set_eject_state(
      disk_control_interface_t *disk_control,
      bool eject, bool verbosity)
{
   bool err  = false;
   bool away = false;
   char msg[128];
   size_t _len;

   if (!disk_control || !disk_control->cb.set_eject_state)
      return err;

   /* Set eject state */
   if (disk_control->cb.set_eject_state(eject))
   {
      /* An explicit tray action replaces any scheduled insert */
      runloop_state_get_ptr()->pending_disk_control_insert = 0;
      disk_control->swap_from = 0;
      _len = strlcpy(msg,
            eject ? msg_hash_to_str(MSG_DISK_EJECTED) : msg_hash_to_str(MSG_DISK_CLOSED),
            sizeof(msg));
      if (     !eject
            && disk_control->cb.get_image_index
            && disk_control->cb.get_num_images)
      {
         unsigned index = disk_control->cb.get_image_index();
         /* Same "number: label" form as the Disc Index row; the
          * core writes the label in place, leaving room for ')' */
         if (     index < disk_control->cb.get_num_images()
               && _len < sizeof(msg))
         {
            size_t base = _len;
            int n       = snprintf(msg + _len, sizeof(msg) - _len,
                  " (%u: ", index + 1);
            if (n > 0 && (size_t)n + 1 < sizeof(msg) - _len)
            {
               _len += (size_t)n;
               disk_control_get_image_label(disk_control, index,
                     msg + _len, sizeof(msg) - _len - 1);
               msg[sizeof(msg) - 2] = '\0';
               if (msg[_len])
               {
                  _len       += strlen(msg + _len);
                  msg[_len++] = ')';
                  msg[_len]   = '\0';
               }
               else
                  msg[_len = base] = '\0';
            }
            else
               msg[_len = base] = '\0';
         }
      }
   }
   else
   {
      err  = true;
      _len = strlcpy(msg,
            eject ? msg_hash_to_str(MSG_VIRTUAL_DISK_TRAY_EJECT) : msg_hash_to_str(MSG_VIRTUAL_DISK_TRAY_CLOSE),
            sizeof(msg));
   }

   /* A core may close the tray on a disc it could not open */
   if (!eject && disk_control->cb.get_image_index)
      away = disk_control_tell_away(disk_control,
            disk_control->cb.get_image_index());

   if (_len > 0)
   {
      if (err)
         RARCH_ERR("[Disc] %s\n", msg);
      else
         RARCH_LOG("[Disc] %s\n", msg);

      /* Errors should always be displayed */
      if ((verbosity || err) && !away)
         runloop_msg_queue_push(
               msg, _len, 2, err ? 180 : 60, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT,
               err ? MESSAGE_QUEUE_CATEGORY_ERROR : MESSAGE_QUEUE_CATEGORY_INFO);
   }

#ifdef HAVE_CHEEVOS
   if (!err && !eject && !away)
   {
      if (disk_control->cb.get_image_index && disk_control->cb.get_image_path)
      {
         char image_path[PATH_MAX_LENGTH] = "";
         unsigned image_index = disk_control->cb.get_image_index();

         if (disk_control->cb.get_image_path(image_index, image_path, sizeof(image_path)))
            rcheevos_change_disc(image_path, false);
      }
   }
#endif

   return !err;
}

/**
 * disk_control_set_index:
 *
 * Sets currently selected disk index.
 * Does silent eject and delayed insert with
 * 'runloop_st->pending_disk_control_insert' if tray is closed.
 **/
bool disk_control_set_index(
      disk_control_interface_t *disk_control,
      unsigned index, bool verbosity)
{
   size_t _len;
   bool err              = false;
   unsigned num_images   = 0;
   unsigned msg_duration       = 0;
   bool insert                 = false;
   unsigned swap_from          = 0;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   char msg[128];

   msg[0] = '\0';

   if (     !disk_control
         || !disk_control->cb.get_eject_state
         || !disk_control->cb.get_num_images
         || !disk_control->cb.get_image_index
         || !disk_control->cb.set_image_index)
      return err;

   /* Do nothing if the desired disc is already in */
   if (disk_control->cb.get_image_index() == index)
      return !err;

   /* The disc in the tray stays there when the other one cannot be put
    * in its place: most cores open it only once the tray is closed */
   if (disk_control_tell_away(disk_control, index))
      return false;

   /* An automatic insert already scheduled carries over to
    * the new selection. A closed tray is ejected silently and
    * closed again after a delay, so the core can observe the
    * open tray; the delayed insert is kept even if the new
    * selection fails, closing the tray on the disc still in. */
   insert    = runloop_st->pending_disk_control_insert != 0;
   /* The last one that the tray was closed on */
   swap_from = (insert && disk_control->swap_from)
         ? disk_control->swap_from : disk_control->cb.get_image_index() + 1;
   runloop_st->pending_disk_control_insert = 0;

   if (!disk_control->cb.get_eject_state())
   {
      if (!disk_control_set_eject_state(disk_control, true, false))
         return false;
      insert = true;
   }

   /* Get current number of disk images */
   num_images = disk_control->cb.get_num_images();

   /* Perform 'set index' action */
   err = !disk_control->cb.set_image_index(index);

   if (insert)
   {
      runloop_st->pending_disk_control_insert = 100;
      disk_control->swap_from                 = swap_from;
   }

   /* Get log/notification message */
   _len = disk_control_get_index_set_msg(
         disk_control, num_images, index, !err,
         &msg_duration, msg, sizeof(msg));

   /* Output log/notification message */
   if (_len > 0)
   {
      if (err)
         RARCH_ERR("[Disc] %s\n", msg);
      else
         RARCH_LOG("[Disc] %s\n", msg);

      /* Errors should always be displayed */
      if (verbosity)
#ifdef HAVE_GFX_WIDGETS
         gfx_widget_set_generic_message(msg, msg_duration * 10);
#else
         runloop_msg_queue_push(msg, _len, 2, msg_duration, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
#endif
      else if (err)
         runloop_msg_queue_push(msg, _len, 2, msg_duration, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }

   /* If operation was successful, update disk
    * index record (if enabled) */
   if (!err)
      disk_control_record_index(disk_control);

   return !err;
}

/**
 * disk_control_insert_pending:
 *
 * Closes the tray on the disc that disk_control_set_index() has put in it.
 * The one before it goes back in where that cannot be read.
 **/
bool disk_control_insert_pending(
      disk_control_interface_t *disk_control)
{
   char msg[128];
   size_t _len;
   unsigned msg_duration = 0;
   unsigned from         = disk_control->swap_from;

   disk_control->swap_from = 0;

   /* A core may close the tray on a disc that is not there */
   if (     disk_control->cb.get_image_index
         && disk_control_tell_away(disk_control,
               disk_control->cb.get_image_index()))
   {
      if (!from)
         return false;
   }
   else if (disk_control_set_eject_state(disk_control, false, true))
      return true;

   if (     !from
         || !disk_control->cb.set_image_index
         || !disk_control->cb.get_image_index
         || (   !disk_control_get_eject_state(disk_control)
             && !disk_control_set_eject_state(disk_control, true, false))
         || (    disk_control->cb.get_image_index() != from - 1
             && !disk_control->cb.set_image_index(from - 1)))
      return false;

   disk_control_record_index(disk_control);
   if (!disk_control_set_eject_state(disk_control, false, false))
      return false;

   /* After the error, which says why */
   _len = disk_control_get_index_set_msg(disk_control,
         disk_control_get_num_images(disk_control), from - 1, true,
         &msg_duration, msg, sizeof(msg));
   RARCH_LOG("[Disc] %s\n", msg);
   runloop_msg_queue_push(msg, _len, 1, msg_duration, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   return false;
}

/**
 * disk_control_set_index_next:
 *
 * Increments selected disk index
 **/
bool disk_control_set_index_next(
      disk_control_interface_t *disk_control,
      bool verbosity)
{
   unsigned num_images   = 0;
   unsigned image_index  = 0;
   bool disk_next_enable = false;

   if (!disk_control)
      return false;

   if (   !disk_control->cb.get_num_images
       || !disk_control->cb.get_image_index)
      return false;

   num_images  = disk_control->cb.get_num_images();
   image_index = disk_control->cb.get_image_index();

   /* Would seem more sensible to check (num_images > 1)
    * here, but seems we need to be able to cycle the
    * same image for legacy reasons... */
   disk_next_enable = (num_images > 0) && (num_images != UINT_MAX);

   if (!disk_next_enable)
   {
      RARCH_ERR("[Disc] %s\n", msg_hash_to_str(MSG_GOT_INVALID_DISK_INDEX));
      return false;
   }

   if (image_index < (num_images - 1))
      image_index++;

   return disk_control_set_index(disk_control, image_index, verbosity);
}

/**
 * disk_control_set_index_prev:
 *
 * Decrements selected disk index
 **/
bool disk_control_set_index_prev(
      disk_control_interface_t *disk_control,
      bool verbosity)
{
   unsigned num_images   = 0;
   unsigned image_index  = 0;
   bool disk_prev_enable = false;

   if (!disk_control)
      return false;

   if (   !disk_control->cb.get_num_images
       || !disk_control->cb.get_image_index)
      return false;

   num_images       = disk_control->cb.get_num_images();
   image_index      = disk_control->cb.get_image_index();
   /* Would seem more sensible to check (num_images > 1)
    * here, but seems we need to be able to cycle the
    * same image for legacy reasons... */
   disk_prev_enable = (num_images > 0);

   if (!disk_prev_enable)
   {
      RARCH_ERR("[Disc] %s\n", msg_hash_to_str(MSG_GOT_INVALID_DISK_INDEX));
      return false;
   }

   if (image_index > 0)
      image_index--;

   return disk_control_set_index(disk_control, image_index, verbosity);
}

/**
 * disk_control_append_image:
 *
 * Appends specified image file to disk image list
 **/
bool disk_control_append_image(
      disk_control_interface_t *disk_control,
      const char *image_path)
{
   size_t _len;
   bool initial_disk_ejected   = false;
   unsigned initial_index      = 0;
   unsigned new_index          = 0;
   const char *image_filename  = NULL;
   struct retro_game_info info = {0};
   char msg[PATH_MAX_LENGTH + 256];

   /* Sanity check. If any of these fail then a
    * frontend error has occurred - we will not
    * deal with that here */
   if (!disk_control)
      return false;

   if (   !disk_control->cb.get_image_index
       || !disk_control->cb.get_num_images
       || !disk_control->cb.add_image_index
       || !disk_control->cb.replace_image_index
       || !disk_control->cb.get_eject_state)
      return false;

   if (!image_path || !*image_path)
      return false;

   image_filename = path_basename(image_path);

   if (!image_filename || !*image_filename)
      return false;

   /* Gone since it was picked: nothing is touched for it */
   _len = snprintf(msg, sizeof(msg), "%s \"",
         msg_hash_to_str(MSG_NOT_FOUND_OR_DRIVE_AWAY));
   if (     _len < sizeof(msg) - 2
         && strlcpy(msg + _len, image_path, sizeof(msg) - 1 - _len)
               < sizeof(msg) - 1 - _len
         && disk_control_tell_path_away(msg, _len))
      return false;

   /* Get initial disk eject state */
   initial_disk_ejected = disk_control_get_eject_state(disk_control);

   /* Cache initial image index */
   initial_index        = disk_control->cb.get_image_index();

   /* If tray is currently closed, eject disk */
   if (!initial_disk_ejected &&
       !disk_control_set_eject_state(disk_control, true, false))
      goto error;

   /* Append image */
   if (!disk_control->cb.add_image_index())
      goto error;

   if ((new_index = disk_control->cb.get_num_images()) < 1)
      goto error;

   new_index--;
   info.path = image_path;

   if (!disk_control->cb.replace_image_index(new_index, &info))
      goto error;

   /* If tray was initially closed, insert disk */
   if (   !initial_disk_ejected
       && !disk_control_set_eject_state(disk_control, false, false))
      goto error;

   /* Set new index */
   if (!disk_control_set_index(disk_control, new_index, false))
      goto error;

   /* Display log */
   _len        = strlcpy(msg, msg_hash_to_str(MSG_APPENDED_DISK), sizeof(msg) - 3);
   msg[  _len] = ':';
   msg[++_len] = ' ';
   msg[++_len] = '\0';
   _len += strlcpy(msg + _len, image_filename, sizeof(msg) - _len);

   RARCH_LOG("[Disc] %s\n", msg);
   /* This message should always be displayed, since
    * the menu itself does not provide sufficient
    * visual feedback */
   runloop_msg_queue_push(msg, _len, 0, 120, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

   return true;

error:
   /* If we reach this point then everything is
    * broken and the disk control interface is
    * in an undefined state. Try to restore some
    * sanity by reinserting the original disk...
    * NOTE: If this fails then it's game over -
    * just display the error notification and
    * hope for the best... */
   disk_control_set_index(disk_control, initial_index, false);
   /* It may be selected still, with the tray open */
   if (     !initial_disk_ejected
         && !runloop_state_get_ptr()->pending_disk_control_insert
         && disk_control_get_eject_state(disk_control))
      disk_control_set_eject_state(disk_control, false, false);

   _len        = strlcpy(msg,
         msg_hash_to_str(MSG_FAILED_TO_APPEND_DISK), sizeof(msg) - 3);
   msg[  _len] = ':';
   msg[++_len] = ' ';
   msg[++_len] = '\0';
   _len += strlcpy(msg + _len, image_filename, sizeof(msg) - _len);

   runloop_msg_queue_push(msg, _len, 2, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

   return false;
}

/*****************************/
/* 'Initial index' functions */
/*****************************/

/**
 * disk_control_set_initial_index:
 *
 * Attempts to set current core's initial disk index.
 * > disk_control->record_enabled will be set to
 *   'false' if core does not support initial
 *   index functionality
 * > disk_control->index_record will be loaded
 *   from file (if an existing record is found)
 * NOTE: Must be called immediately before
 * loading content
 **/
bool disk_control_set_initial_index(
      disk_control_interface_t *disk_control,
      const char *content_path,
      const char *dir_savefile)
{
   if (!disk_control)
      return false;

   if (!content_path || !*content_path)
      goto error;

   /* Check that 'initial index' functionality is enabled */
   if (   !disk_control->cb.set_initial_image
       || !disk_control->cb.get_num_images
       || !disk_control->cb.get_image_index
       || !disk_control->cb.get_image_path)
      goto error;

   /* Attempt to initialise disk index record (reading
    * from disk, if file exists) */
   disk_control->record_enabled = disk_index_file_init(
         &disk_control->index_record,
         content_path, dir_savefile);

   /* If record is enabled and initial index is *not*
    * zero, notify current core */
   if (    disk_control->record_enabled
       && (disk_control->index_record.image_index != 0))
   {
      if ( !disk_control->cb.set_initial_image(
            disk_control->index_record.image_index,
            disk_control->index_record.image_path))
      {
         /* Note: We don't bother with an on-screen
          * notification at this stage, since an error
          * here may not matter (have to wait until
          * disk index is verified) */
         RARCH_ERR(
               "[Disc] Failed to set initial disk index: #%u \"%s\".\n",
               disk_control->index_record.image_index,
               disk_control->index_record.image_path);
         return false;
      }
   }

   return true;

error:
   disk_control->record_enabled = false;
   return false;
}

/**
 * disk_control_verify_initial_index:
 *
 * Checks that initial index has been set correctly
 * and provides user notification.
 * > Sets disk_control->initial_num_images if
 *   if functionality is supported by core
 * NOTE: Must be called immediately after
 * loading content
 **/
bool disk_control_verify_initial_index(
      disk_control_interface_t *disk_control,
      bool verbosity,
      bool enabled)
{
   bool success         = false;
   unsigned image_index = 0;
   char image_path[PATH_MAX_LENGTH];

   image_path[0] = '\0';

   if (!disk_control)
      return false;

   /* If index record is disabled, can return immediately */
   if (!disk_control->record_enabled && enabled)
      return false;

   /* Check that 'initial index' functionality is enabled */
   if (   !disk_control->cb.set_initial_image
       || !disk_control->cb.get_num_images
       || !disk_control->cb.get_image_index
       || !disk_control->cb.get_image_path)
      return false;

   /* Cache initial number of images
    * (required for error checking when saving
    * disk index file) */
   disk_control->initial_num_images =
         disk_control->cb.get_num_images();

   /* A core that reports no images has no disk state to
    * restore. Cores are not required to confine the disk
    * control interface to disk content - a computer core
    * registers it once, in retro_set_environment(), long
    * before it knows whether the content it is about to be
    * handed is a disk image, a tape or a snapshot - so
    * "interface present" does not imply "content has disks".
    * There is nothing to verify here, and get_image_path() is
    * required to fail for every index when there are no
    * images, so going on would report a failed restore for
    * every non-disk load. */
   if (disk_control->initial_num_images < 1)
      return true;

   /* Get current image index + path */
   image_index = disk_control->cb.get_image_index();

   if (disk_control->cb.get_image_path(
         image_index, image_path, sizeof(image_path)))
   {
      /* Check whether index + path match set
       * values
       * > Note that if set index was zero and
       *   set path was empty, we ignore the path
       *   read here (since this corresponds to a
       *   'first run', where no existing disk index
       *   file was present) */
      if (   (image_index == disk_control->index_record.image_index)
          && (string_is_equal(image_path, disk_control->index_record.image_path)
          ||   ((disk_control->index_record.image_index == 0)
          &&  !*disk_control->index_record.image_path)))
         success = true;
   }

   /* If current disk is incorrect, notify user */
   if (!success && enabled)
   {
      char _msg[128];
      size_t _len = strlcpy(_msg,
            msg_hash_to_str(MSG_FAILED_TO_SET_INITIAL_DISK), sizeof(_msg));

      RARCH_ERR(
               "[Disc] Failed to set initial disc index. Expected"
               " #%u \"%s\", Detected #%u \"%s\".\n",
               disk_control->index_record.image_index + 1,
               disk_control->index_record.image_path,
               image_index + 1,
               image_path);

      /* Ignore 'verbosity' setting - errors should
       * always be displayed */
      runloop_msg_queue_push(_msg, _len, 0, 60, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

      /* The disc last used went with its drive: it is the one to start
       * with again when that is back */
      if (disk_control_path_is_away(disk_control->index_record.image_path))
         disk_control->record_enabled = false;
      else
      {
         /* Since a failure here typically means that the
          * original M3U content file has been altered,
          * any existing disk index record file will be
          * invalid. We therefore 'reset' and save the disk
          * index record to prevent a repeat of the error on
          * the next run */
         disk_index_file_set(&disk_control->index_record, 0, NULL);
         disk_index_file_save(&disk_control->index_record);
      }
   }

   /* If current disk is correct and recorded image
    * path is empty (i.e. first run), need to register
    * current image path */
   else if (!*disk_control->index_record.image_path)
      disk_index_file_set(
            &disk_control->index_record, image_index, image_path);

   /* Regardless of success/failure, notify user of
    * current disk index *if* more than one disk
    * is available */
   if (disk_control->initial_num_images > 1)
   {
      size_t _len;
      unsigned msg_duration = 0;
      char msg[128];

      msg[0] = '\0';

      _len = disk_control_get_index_set_msg(
            disk_control, disk_control->initial_num_images, image_index, true,
            &msg_duration, msg, sizeof(msg));

      RARCH_LOG("[Disc] %s\n", msg);

      /* Note: Do not flush message queue here, since
       * it is likely other notifications will be
       * generated before setting the disk index, and
       * we do not want to 'overwrite' them */
      if (verbosity)
         runloop_msg_queue_push(
               msg, _len, 2, msg_duration, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

#ifdef HAVE_CHEEVOS
      if (image_index > 0)
         rcheevos_change_disc(disk_control->index_record.image_path, true);
#endif
   }

   return success;
}

/**
 * disk_control_save_image_index:
 *
 * Saves current disk index to file, if supported
 * by current core
 **/
bool disk_control_save_image_index(
      disk_control_interface_t *disk_control)
{
   if (!disk_control)
      return false;

   /* If index record is disabled, can return immediately */
   if (!disk_control->record_enabled)
      return false;

   /* If core started with less than two disks,
    * then a disk index record is unnecessary */
   if (disk_control->initial_num_images < 2)
      return false;

   /* If current index is greater than initial
    * number of disks then user has appended a
    * disk and it is currently active. This setup
    * *cannot* be restored, so cancel the file save */
   if (disk_control->index_record.image_index >=
         disk_control->initial_num_images)
      return false;

   /* Save record */
   return disk_index_file_save(&disk_control->index_record);
}
