/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <string/stdstring.h>

#include <compat/strl.h>

#ifdef HAVE_CHEEVOS
#include "cheevos/cheevos.h"
#endif

#ifdef HAVE_MENU
#include "menu/menu_driver.h"
#endif

#include "core_option_manager.h"
#include "msg_hash.h"
#include "verbosity.h"
#include "ui/ui_companion_driver.h"

/* Serials are never reused while the counter lasts, across managers
 * too, so a layout read from a freed manager never matches a new one */
static unsigned core_option_manager_serial_next = 0;

static unsigned core_option_manager_new_serial(void)
{
   if (!++core_option_manager_serial_next)
      ++core_option_manager_serial_next;
   return core_option_manager_serial_next;
}

/*********************/
/* Option Conversion */
/*********************/

/**
 * core_option_manager_convert_v1:
 *
 * @options_v1 : an array of retro_core_option_definition
 *               structs
 *
 * Converts an array of core option v1 definitions into
 * a v2 core options struct. Returned pointer must be
 * freed using core_option_manager_free_converted().
 *
 * Returns: Valid pointer to a new v2 core options struct
 * if successful, otherwise NULL.
 **/
struct retro_core_options_v2 *core_option_manager_convert_v1(
      const struct retro_core_option_definition *options_v1)
{
   size_t i;
   size_t num_options                                     = 0;
   struct retro_core_options_v2 *options_v2               = NULL;
   struct retro_core_option_v2_definition *option_v2_defs = NULL;

   if (!options_v1)
      return NULL;

   /* Determine number of options */
   for (;;)
   {
      if (!options_v1[num_options].key || !*options_v1[num_options].key)
         break;
      num_options++;
   }

   if (num_options < 1)
      return NULL;

   /* Allocate output retro_core_options_v2 struct */
   if (!(options_v2 = (struct retro_core_options_v2 *)
         malloc(sizeof(*options_v2))))
      return NULL;

   /* Note: v1 options have no concept of
    * categories, so this field will be left
    * as NULL */
   options_v2->categories  = NULL;
   options_v2->definitions = NULL;

   /* Allocate output option_v2_defs array
    * > One extra entry required for terminating NULL entry
    * > Note that calloc() sets terminating NULL entry and
    *   correctly 'nullifies' each values array */
   if (!(option_v2_defs = (struct retro_core_option_v2_definition *)
         calloc(num_options + 1, sizeof(*option_v2_defs))))
   {
      free(options_v2);
      return NULL;
   }

   options_v2->definitions = option_v2_defs;

   /* Loop through options... */
   for (i = 0; i < num_options; i++)
   {
      size_t j;
      size_t num_values = 0;

      /* Set key */
      option_v2_defs[i].key           = options_v1[i].key;

      /* Set default value */
      option_v2_defs[i].default_value = options_v1[i].default_value;

      /* Set desc and info strings */
      option_v2_defs[i].desc          = options_v1[i].desc;
      option_v2_defs[i].info          = options_v1[i].info;

      /* v1 options have no concept of categories
       * (Note: These are already nullified by
       * the preceding calloc(), but we do it
       * explicitly here for code clarity) */
      option_v2_defs[i].desc_categorized = NULL;
      option_v2_defs[i].info_categorized = NULL;
      option_v2_defs[i].category_key     = NULL;

      /* Determine number of values */
      for (;;)
      {
         if (!options_v1[i].values[num_values].value || !*options_v1[i].values[num_values].value)
            break;
         num_values++;
      }

      /* Copy values */
      for (j = 0; j < num_values; j++)
      {
         /* Set value string */
         option_v2_defs[i].values[j].value = options_v1[i].values[j].value;

         /* Set value label string */
         option_v2_defs[i].values[j].label = options_v1[i].values[j].label;
      }
   }

   return options_v2;
}

/**
 * core_option_manager_convert_v1_intl:
 *
 * @options_v1_intl : pointer to a retro_core_options_intl
 *                    struct
 *
 * Converts a v1 'international' core options definition
 * struct into a v2 core options struct. Returned pointer
 * must be freed using core_option_manager_free_converted().
 *
 * Returns: Valid pointer to a new v2 core options struct
 * if successful, otherwise NULL.
 **/
struct retro_core_options_v2 *core_option_manager_convert_v1_intl(
      const struct retro_core_options_intl *options_v1_intl)
{
   size_t i;
   size_t num_options                                     = 0;
   struct retro_core_option_definition *option_defs_us    = NULL;
   struct retro_core_option_definition *option_defs_local = NULL;
   struct retro_core_options_v2 *options_v2               = NULL;
   struct retro_core_option_v2_definition *option_v2_defs = NULL;

   if (!options_v1_intl)
      return NULL;

   option_defs_us    = options_v1_intl->us;
   option_defs_local = options_v1_intl->local;

   if (!option_defs_us)
      return NULL;

   /* Determine number of options */
   for (;;)
   {
      if (!option_defs_us[num_options].key || !*option_defs_us[num_options].key)
         break;
      num_options++;
   }

   if (num_options < 1)
      return NULL;

   /* Allocate output retro_core_options_v2 struct */
   if (!(options_v2 = (struct retro_core_options_v2 *)
         malloc(sizeof(*options_v2))))
      return NULL;

   /* Note: v1 options have no concept of
    * categories, so this field will be left
    * as NULL */
   options_v2->categories  = NULL;
   options_v2->definitions = NULL;

   /* Allocate output option_v2_defs array
    * > One extra entry required for terminating NULL entry
    * > Note that calloc() sets terminating NULL entry and
    *   correctly 'nullifies' each values array */
   if (!(option_v2_defs = (struct retro_core_option_v2_definition *)
         calloc(num_options + 1, sizeof(*option_v2_defs))))
   {
      core_option_manager_free_converted(options_v2);
      return NULL;
   }

   options_v2->definitions = option_v2_defs;

   /* Loop through options... */
   for (i = 0; i < num_options; i++)
   {
      size_t j;
      size_t num_values                            = 0;
      const char *key                              = option_defs_us[i].key;
      const char *local_desc                       = NULL;
      const char *local_info                       = NULL;
      struct retro_core_option_value *local_values = NULL;

      /* Key is always taken from us english defs */
      option_v2_defs[i].key = key;

      /* Default value is always taken from us english defs */
      option_v2_defs[i].default_value = option_defs_us[i].default_value;

      /* Try to find corresponding entry in local defs array */
      if (option_defs_local)
      {
         size_t index = 0;

         for (;;)
         {
            const char *local_key = option_defs_local[index].key;
            if (!local_key || !*local_key)
               break;
            if (string_is_equal(key, local_key))
            {
               local_desc   = option_defs_local[index].desc;
               local_info   = option_defs_local[index].info;
               local_values = option_defs_local[index].values;
               break;
            }

            index++;
         }
      }

      /* Set desc and info strings */
      option_v2_defs[i].desc = (local_desc && *local_desc)
            ? local_desc : option_defs_us[i].desc;
      option_v2_defs[i].info = (local_info && *local_info)
            ? local_info : option_defs_us[i].info;

      /* v1 options have no concept of categories
       * (Note: These are already nullified by
       * the preceding calloc(), but we do it
       * explicitly here for code clarity) */
      option_v2_defs[i].desc_categorized = NULL;
      option_v2_defs[i].info_categorized = NULL;
      option_v2_defs[i].category_key     = NULL;

      /* Determine number of values
       * (always taken from us english defs) */
      for (;;)
      {
         if (!option_defs_us[i].values[num_values].value || !*option_defs_us[i].values[num_values].value)
            break;
         num_values++;
      }

      /* Copy values */
      for (j = 0; j < num_values; j++)
      {
         const char *value       = option_defs_us[i].values[j].value;
         const char *local_label = NULL;

         /* Value string is always taken from us english defs */
         option_v2_defs[i].values[j].value = value;

         /* Try to find corresponding entry in local defs values array */
         if (local_values)
         {
            size_t value_index = 0;

            for (;;)
            {
               const char *local_value = local_values[value_index].value;
               if (!local_value || !*local_value)
                  break;
               if (string_is_equal(value, local_value))
               {
                  local_label = local_values[value_index].label;
                  break;
               }

               value_index++;
            }
         }

         /* Set value label string */
         option_v2_defs[i].values[j].label = (local_label && *local_label)
               ? local_label : option_defs_us[i].values[j].label;
      }
   }

   return options_v2;
}

/**
 * core_option_manager_convert_v2_intl:
 *
 * @options_v2_intl : pointer to a retro_core_options_v2_intl
 *                    struct
 *
 * Converts a v2 'international' core options struct
 * into a regular v2 core options struct. Returned pointer
 * must be freed using core_option_manager_free_converted().
 *
 * Returns: Valid pointer to a new v2 core options struct
 * if successful, otherwise NULL.
 **/
struct retro_core_options_v2 *core_option_manager_convert_v2_intl(
      const struct retro_core_options_v2_intl *options_v2_intl)
{
   size_t i;
   size_t num_categories                                  = 0;
   size_t num_options                                     = 0;
   struct retro_core_options_v2 *options_v2_us            = NULL;
   struct retro_core_options_v2 *options_v2_local         = NULL;
   struct retro_core_options_v2 *options_v2               = NULL;
   struct retro_core_option_v2_category *option_v2_cats   = NULL;
   struct retro_core_option_v2_definition *option_v2_defs = NULL;

   if (!options_v2_intl)
      return NULL;

   options_v2_us    = options_v2_intl->us;
   options_v2_local = options_v2_intl->local;

   if (     !options_v2_us
         || !options_v2_us->definitions)
      return NULL;

   /* Determine number of categories
    * (Note: zero categories are permitted) */
   if (options_v2_us->categories)
   {
      for (;;)
      {
         if (!options_v2_us->categories[num_categories].key || !*options_v2_us->categories[num_categories].key)
            break;
         num_categories++;
      }
   }

   /* Determine number of options */
   for (;;)
   {
      if (!options_v2_us->definitions[num_options].key || !*options_v2_us->definitions[num_options].key)
         break;
      num_options++;
   }

   if (num_options < 1)
      return NULL;

   /* Allocate output retro_core_options_v2 struct */
   if (!(options_v2 = (struct retro_core_options_v2 *)
         malloc(sizeof(*options_v2))))
      return NULL;

   options_v2->categories  = NULL;
   options_v2->definitions = NULL;

   /* Allocate output option_v2_cats array
    * > One extra entry required for terminating NULL entry
    * > Note that calloc() sets terminating NULL entry */
   if (num_categories > 0)
   {
      if (!(option_v2_cats = (struct retro_core_option_v2_category *)
            calloc(num_categories + 1, sizeof(*option_v2_cats))))
      {
         core_option_manager_free_converted(options_v2);
         return NULL;
      }
   }

   options_v2->categories = option_v2_cats;

   /* Allocate output option_v2_defs array
    * > One extra entry required for terminating NULL entry
    * > Note that calloc() sets terminating NULL entry and
    *   correctly 'nullifies' each values array */
   if (!(option_v2_defs = (struct retro_core_option_v2_definition *)
         calloc(num_options + 1, sizeof(*option_v2_defs))))
   {
      core_option_manager_free_converted(options_v2);
      return NULL;
   }

   options_v2->definitions = option_v2_defs;

   /* Loop through categories...
    * (Note: This loop will not execute if
    * options_v2_us->categories is NULL) */
   for (i = 0; i < num_categories; i++)
   {
      const char *key        = options_v2_us->categories[i].key;
      const char *local_desc = NULL;
      const char *local_info = NULL;

      /* Key is always taken from us english
       * categories */
      option_v2_cats[i].key = key;

      /* Try to find corresponding entry in local
       * categories array */
      if (     options_v2_local
            && options_v2_local->categories)
      {
         size_t index = 0;

         for (;;)
         {
            const char *local_key = options_v2_local->categories[index].key;
            if (!local_key || !*local_key)
               break;
            if (string_is_equal(key, local_key))
            {
               local_desc = options_v2_local->categories[index].desc;
               local_info = options_v2_local->categories[index].info;
               break;
            }

            index++;
         }
      }

      /* Set desc and info strings */
      option_v2_cats[i].desc = (local_desc && *local_desc)
            ? local_desc : options_v2_us->categories[i].desc;
      option_v2_cats[i].info = (local_info && *local_info)
            ? local_info : options_v2_us->categories[i].info;

   }

   /* Loop through options... */
   for (i = 0; i < num_options; i++)
   {
      size_t j;
      size_t num_values                            = 0;
      const char *key                              = options_v2_us->definitions[i].key;
      const char *local_desc                       = NULL;
      const char *local_desc_categorized           = NULL;
      const char *local_info                       = NULL;
      const char *local_info_categorized           = NULL;
      struct retro_core_option_value *local_values = NULL;

      /* Key is always taken from us english defs */
      option_v2_defs[i].key = key;

      /* Default value is always taken from us english defs */
      option_v2_defs[i].default_value = options_v2_us->definitions[i].default_value;

      /* Try to find corresponding entry in local defs array */
      if (     options_v2_local
            && options_v2_local->definitions)
      {
         size_t index = 0;

         for (;;)
         {
            const char *local_key = options_v2_local->definitions[index].key;
            if (!local_key || !*local_key)
               break;
            if (string_is_equal(key, local_key))
            {
               local_desc             = options_v2_local->definitions[index].desc;
               local_desc_categorized = options_v2_local->definitions[index].desc_categorized;
               local_info             = options_v2_local->definitions[index].info;
               local_info_categorized = options_v2_local->definitions[index].info_categorized;
               local_values           = options_v2_local->definitions[index].values;
               break;
            }

            index++;
         }
      }

      /* Set desc and info strings */
      option_v2_defs[i].desc             = (local_desc && *local_desc)
            ? local_desc : options_v2_us->definitions[i].desc;
      option_v2_defs[i].desc_categorized = (local_desc_categorized && *local_desc_categorized)
            ? local_desc_categorized : options_v2_us->definitions[i].desc_categorized;
      option_v2_defs[i].info             = (local_info && *local_info)
            ? local_info : options_v2_us->definitions[i].info;
      option_v2_defs[i].info_categorized = (local_info_categorized && *local_info_categorized)
            ? local_info_categorized : options_v2_us->definitions[i].info_categorized;

      /* Category key is always taken from us english defs */
      option_v2_defs[i].category_key = options_v2_us->definitions[i].category_key;

      /* Determine number of values
       * (always taken from us english defs) */
      for (;;)
      {
         if (     ! options_v2_us->definitions[i].values[num_values].value
               || !*options_v2_us->definitions[i].values[num_values].value)
            break;
         num_values++;
      }

      /* Copy values */
      for (j = 0; j < num_values; j++)
      {
         const char *value       = options_v2_us->definitions[i].values[j].value;
         const char *local_label = NULL;

         /* Value string is always taken from us english defs */
         option_v2_defs[i].values[j].value = value;

         /* Try to find corresponding entry in local defs values array */
         if (local_values)
         {
            size_t value_index = 0;

            for (;;)
            {
               const char *local_value = local_values[value_index].value;
               if (!local_value || !*local_value)
                  break;
               if (string_is_equal(value, local_value))
               {
                  local_label = local_values[value_index].label;
                  break;
               }

               value_index++;
            }
         }

         /* Set value label string */
         option_v2_defs[i].values[j].label = (local_label && *local_label)
               ? local_label : options_v2_us->definitions[i].values[j].label;
      }
   }

   return options_v2;
}

/**
 * core_option_manager_convert_v2_intl:
 *
 * @options_v2 : pointer to a retro_core_options_v2
 *               struct
 *
 * Frees the pointer returned by any
 * core_option_manager_convert_*() function.
 **/
void core_option_manager_free_converted(
      struct retro_core_options_v2 *options_v2)
{
   if (!options_v2)
      return;

   if (options_v2->categories)
   {
      free(options_v2->categories);
      options_v2->categories = NULL;
   }

   if (options_v2->definitions)
   {
      free(options_v2->definitions);
      options_v2->definitions = NULL;
   }

   free(options_v2);
}

/**************************************/
/* Initialisation / De-Initialisation */
/**************************************/

/* Generates a hash key for the specified string */
static INLINE uint32_t core_option_manager_hash_end(const char *str,
      const char **end)
{
   unsigned char c;
   uint32_t hash = (uint32_t)0x811c9dc5;
   while ((c = (unsigned char)*(str++)) != '\0')
      hash = ((hash * (uint32_t)0x01000193) ^ (uint32_t)c);
   if (end)
      *end = str;
   return (hash ? hash : 1);
}

static uint32_t core_option_manager_hash_string(const char *str)
{
   return core_option_manager_hash_end(str, NULL);
}

/* Up to this many options are looked for in order, which is quicker
 * than probing the slots */
#define CORE_OPTION_SCAN_MAX 64

/* Options, optional key slots and value hashes share a lifetime.
 * Only the first two need clearing. Parsing fills the hashes. */
static uint32_t *core_option_manager_alloc_options(core_option_manager_t *opt,
      size_t count, size_t values)
{
   size_t bytes, slots = 0;
   size_t slot_size = count <= UINT16_MAX ? sizeof(uint16_t) : sizeof(uint32_t);

   if (count > UINT32_MAX || count > SIZE_MAX / sizeof(*opt->opts))
      return NULL;
   bytes = count * sizeof(*opt->opts);
   if (count > CORE_OPTION_SCAN_MAX)
   {
      slots = 2 * CORE_OPTION_SCAN_MAX;
      while (slots < 2 * count)
         slots <<= 1;
   }
   if (slots > (SIZE_MAX - bytes) / slot_size)
      return NULL;
   bytes += slots * slot_size;
   if (values > (SIZE_MAX - bytes) / sizeof(uint32_t))
      return NULL;

   opt->opts = (struct core_option*)malloc(bytes + values * sizeof(uint32_t));
   if (!opt->opts)
      return NULL;
   memset(opt->opts, 0, bytes);
   opt->size = count;
   if (slots)
   {
      opt->key_slots = opt->opts + count;
      opt->key_mask  = slots - 1;
   }
   /* Slot counts are even, keeping the value hashes aligned. */
   return (uint32_t*)((char*)opt->opts + bytes);
}

static INLINE uint32_t core_option_manager_slot(
      const core_option_manager_t *opt, size_t at, bool wide)
{
   return !wide
      ? ((const uint16_t*)opt->key_slots)[at]
      : ((const uint32_t*)opt->key_slots)[at];
}

/* The slots of every keyed option, the first of a key kept */
static void core_option_manager_index_keys(core_option_manager_t *opt)
{
   size_t i;
   if (!opt->key_slots)
      return;
   for (i = 0; i < opt->size; i++)
   {
      const struct core_option *option = &opt->opts[i];
      size_t at = option->key_hash & opt->key_mask;
      if (!option->key)
         continue;
      for (;;)
      {
         uint32_t slot = core_option_manager_slot(opt, at, opt->size > UINT16_MAX);
         if (!slot)
         {
            if (opt->size <= UINT16_MAX)
               ((uint16_t*)opt->key_slots)[at] = (uint16_t)(i + 1);
            else
               ((uint32_t*)opt->key_slots)[at] = (uint32_t)(i + 1);
            break;
         }
         if (     opt->opts[slot - 1].key_hash == option->key_hash
               && string_is_equal(opt->opts[slot - 1].key, option->key))
            break;
         at = (at + 1) & opt->key_mask;
      }
   }
}

/* Select the slot width once before probing a collision chain. */
static INLINE size_t core_option_manager_probe(
      const core_option_manager_t *opt, const char *key, uint32_t hash, bool wide)
{
   size_t at;
   for (at = hash & opt->key_mask; ; at = (at + 1) & opt->key_mask)
   {
      uint32_t slot = core_option_manager_slot(opt, at, wide);
      if (!slot)
         return (size_t)-1;
      if (     opt->opts[slot - 1].key_hash == hash
            && string_is_equal(key, opt->opts[slot - 1].key))
         return slot - 1;
   }
}

/* The index of the option of @key, or -1 */
static INLINE size_t core_option_manager_find(
      const core_option_manager_t *opt, const char *key)
{
   uint32_t hash = core_option_manager_hash_string(key);
   size_t   at;
   if (!opt->key_slots)
   {
      for (at = 0; at < opt->size; at++)
         if (     opt->opts[at].key_hash == hash
               && string_is_equal(key, opt->opts[at].key))
            return at;
      return (size_t)-1;
   }
   if (opt->size <= UINT16_MAX)
      return core_option_manager_probe(opt, key, hash, false);
   return core_option_manager_probe(opt, key, hash, true);
}

/* Sanitises a core option value label, handling the case
 * where an explicit label is not provided and performing
 * conversion of various true/false identifiers to
 * ON/OFF strings */
static const char *core_option_manager_parse_value_label(
      const char *value, const char *value_label)
{
   /* 'value_label' may be NULL */
   const char *label = (value_label && *value_label)
         ? value_label : value;
   if (!label || !*label)
      return value;
   /* Any label starting with a digit (or +/-)
    * cannot be a boolean string, and requires
    * no further processing */
   if (     ISDIGIT((unsigned char)*label)
         || (*label == '+')
         || (*label == '-'))
      return label == value || string_is_equal(label, value) ? value : label;

   /* Core devs have a habit of using arbitrary
    * strings to label boolean values (i.e. enabled,
    * Enabled, on, On, ON, true, True, TRUE, disabled,
    * Disabled, off, Off, OFF, false, False, FALSE).
    * These should all be converted to standard ON/OFF
    * strings
    * > Note: We require some duplication here
    *   (e.g. MENU_ENUM_LABEL_ENABLED *and*
    *    MENU_ENUM_LABEL_VALUE_ENABLED) in order
    *   to match both localised and non-localised
    *   strings. This function is not performance
    *   critical, so these extra comparisons do
    *   no harm */
   if (     string_is_equal_noncase(label, msg_hash_to_str(MENU_ENUM_LABEL_ENABLED))
         || string_is_equal_noncase(label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ENABLED))
         || string_is_equal_noncase(label, "enable")
         || string_is_equal_noncase(label, "on")
         || string_is_equal_noncase(label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON))
         || string_is_equal_noncase(label, "true")
         || string_is_equal_noncase(label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_TRUE)))
      label = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON);
   else if (string_is_equal_noncase(label, msg_hash_to_str(MENU_ENUM_LABEL_DISABLED))
         || string_is_equal_noncase(label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED))
         || string_is_equal_noncase(label, "disable")
         || string_is_equal_noncase(label, "off")
         || string_is_equal_noncase(label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF))
         || string_is_equal_noncase(label, "false")
         || string_is_equal_noncase(label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FALSE)))
      label = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);

   return !label || !*label || label == value || string_is_equal(label, value)
         ? value : label;
}

/* Returns the start of the value list of a legacy
 * core options variable ("<desc>; <val>|<val>|..."),
 * or NULL if it has none */
static const char *core_option_manager_var_values(
      const char *value, size_t *desc_len)
{
   const char *p;
   if (!value)
      return NULL;
   for (p = value; *p; p++)
   {
      if (p[0] == ';' && p[1] == ' ')
      {
         *desc_len = (size_t)(p - value);
         return p + 2;
      }
   }
   return NULL;
}

/* Upper bound on the number of values string_split_packed()
 * extracts from a legacy value list */
static size_t core_option_manager_var_num_values(const char *val_start)
{
   size_t n = 1;
   for (; *val_start; val_start++)
      if (*val_start == '|')
         n++;
   return n;
}

/* Keep the key and description in one allocation. A legacy description
 * is a span ending before the option values, not a terminated string. */
static bool core_option_manager_copy_key_desc(struct core_option *option,
      const char *key, const char *desc, size_t desc_len)
{
   const char *end;
   size_t key_size = 0;
   size_t desc_size = desc_len ? desc_len + 1 : 0;
   char *text;

   if (*key)
   {
      /* The hash scan already advances past the terminator. */
      option->key_hash = core_option_manager_hash_end(key, &end);
      key_size = (size_t)(end - key);
   }
   if (!key_size && !desc_size)
      return true;
   if (key_size > SIZE_MAX - desc_size)
      return false;
   if (!(text = (char*)malloc(key_size + desc_size)))
      return false;

   if (key_size)
   {
      option->key = text;
      memcpy(text, key, key_size);
   }
   if (desc_size)
   {
      option->desc = text + key_size;
      memcpy(option->desc, desc, desc_len);
      option->desc[desc_len] = '\0';
   }
   return true;
}

/* A missing or unrecognized config value leaves the default intact. */
static void core_option_manager_apply_config(core_option_manager_t *opt,
      size_t idx, config_file_t *config_src)
{
   struct core_option *option = &opt->opts[idx];
   struct config_entry_list *entry = config_get_entry(
         config_src ? config_src : opt->conf, option->key);
   if (entry)
      core_option_manager_get_val_idx(opt, idx, entry->value, &option->index);
}

/* Parses a single legacy core options interface
 * variable, extracting all present core_option
 * information. @val_hashes has room for every value
 * the variable defines. */
static bool core_option_manager_parse_variable(
      core_option_manager_t *opt, size_t idx,
      const struct retro_variable *var,
      config_file_t *config_src,
      uint32_t *val_hashes)
{
   size_t i;
   size_t desc_len            = 0;
   const char *val_start      = NULL;
   struct core_option *option = (struct core_option*)&opt->opts[idx];

   /* All options are visible by default */
   option->visible            = true;

   if (!(val_start = core_option_manager_var_values(var->value, &desc_len)))
      return false;
   if (!core_option_manager_copy_key_desc(option, var->key, var->value, desc_len))
      return false;

   option->vals       = string_split_packed(val_start, "|");

   if (!option->vals)
      return false;

   option->val_hashes = val_hashes;
   for (i = 0; i < option->vals->size; i++)
   {
      const char *value = option->vals->elems[i].data;
      val_hashes[i]     = core_option_manager_hash_string(value);
      /* Legacy labels are the packed value or a static translation. */
      option->vals->elems[i].attr.str =
            core_option_manager_parse_value_label(value, NULL);
   }

   /* Legacy core option interface always uses first
    * defined value as the default */
   option->default_index = 0;
   option->index         = 0;

   core_option_manager_apply_config(opt, idx, config_src);
   return true;
}

/**
 * core_option_manager_new_vars:
 *
 * @conf_path     : Filesystem path to write core option
 *                  config file to
 * @src_conf_path : Filesystem path from which to load
 *                  initial config settings.
 * @vars          : Pointer to core option variable array
 *                  handle
 *
 * Legacy version of core_option_manager_new().
 * Creates and initializes a core manager handle.
 *
 * Returns: handle to new core manager handle if successful,
 * otherwise NULL.
 **/
core_option_manager_t *core_option_manager_new_vars(
      const char *conf_path, const char *src_conf_path,
      const struct retro_variable *vars)
{
   const struct retro_variable *var = NULL;
   size_t _len                      = 0;
   size_t num_vals                  = 0;
   config_file_t *config_src        = NULL;
   uint32_t *hashes;
   core_option_manager_t *opt       = NULL;

   if (!vars)
      return NULL;

   if (!(opt = (core_option_manager_t*)malloc(sizeof(*opt))))
      return NULL;

   opt->conf                        = NULL;
   opt->conf_path[0]                = '\0';
   /* Legacy core option interface has no concept
    * of categories, so leave opt->cats as NULL
    * and opt->cats_size as zero */
   opt->cats                        = NULL;
   opt->cats_size                   = 0;
   opt->opts                        = NULL;
   opt->size                        = 0;
   opt->key_slots                   = NULL;
   opt->key_mask                    = 0;
   opt->option_map                  = nested_list_init();
   opt->serial                      = core_option_manager_new_serial();
   opt->updated                     = false;
   opt->log                         = true;

   if (!opt->option_map)
      goto error;

   /* Open 'output' config file */
   if (conf_path && *conf_path)
      if (!(opt->conf = config_file_new_from_path_to_string(conf_path)))
         if (!(opt->conf = config_file_new_alloc()))
            goto error;

   strlcpy(opt->conf_path, conf_path, sizeof(opt->conf_path));

   /* Load source config file, if required */
   if (src_conf_path && *src_conf_path)
      config_src = config_file_new_from_path_to_string(src_conf_path);

   /* Get number of variables and values */
   for (var = vars; var->key && var->value; var++)
   {
      size_t desc_len       = 0;
      const char *val_start = core_option_manager_var_values(
            var->value, &desc_len);
      if (val_start)
      {
         size_t count = core_option_manager_var_num_values(val_start);
         if (count > SIZE_MAX - num_vals)
            goto error;
         num_vals += count;
      }
      _len++;
   }

   if (_len == 0 || num_vals == 0)
      goto error;

   if (!(hashes = core_option_manager_alloc_options(opt, _len, num_vals)))
      goto error;

   _len = 0;

   /* Parse each variable */
   for (var = vars; var->key && var->value; _len++, var++)
   {
      if (core_option_manager_parse_variable(opt, _len, var, config_src,
               hashes))
      {
         size_t __len = 0;
         /* If variable is read correctly, add it to
          * the map */
         char address[256];
         address[  __len]  = '#';
         address[++__len]  = '\0';

         /* Address string is normally:
          *    <category_key><delim><tag><option_key>
          * ...where <tag> is prepended to the option
          * key in order to avoid category/option key
          * collisions. Legacy options have no categories,
          * so we could just set the address to
          * <option_key> - but for consistency with
          * 'modern' options, we apply the tag regardless */
         strlcpy(address + __len, var->key, sizeof(address) - __len);

         if (!nested_list_add_item(opt->option_map,
               address, NULL, (const void*)&opt->opts[_len]))
            goto error;
         hashes += opt->opts[_len].vals->size;
      }
      else
         goto error;
   }

   core_option_manager_index_keys(opt);

   if (config_src)
      config_file_free(config_src);

   return opt;

error:
   if (config_src)
      config_file_free(config_src);
   core_option_manager_free(opt);
   return NULL;
}

/* Number of values a v2 option definition lists */
static size_t core_option_manager_def_num_values(
      const struct retro_core_option_value *values)
{
   size_t n = 0;
   while (     n < RETRO_NUM_CORE_OPTION_VALUES_MAX
         && values[n].value && *values[n].value)
      n++;
   return n;
}

/* Parses a single v2 core options interface
 * option, extracting all present core_option
 * information. @val_hashes has room for every value
 * the option defines. */
static bool core_option_manager_parse_option(
      core_option_manager_t *opt, size_t idx,
      const struct retro_core_option_v2_definition *option_def,
      config_file_t *config_src,
      uint32_t *val_hashes, const char **matched_category)
{
   size_t i;
   const char *displays[RETRO_NUM_CORE_OPTION_VALUES_MAX];
   uint16_t value_sizes[RETRO_NUM_CORE_OPTION_VALUES_MAX];
   uint16_t label_sizes[RETRO_NUM_CORE_OPTION_VALUES_MAX];
   size_t bytes = 0;
   char *data;
   size_t num_vals            = 0;
   struct core_option *option = (struct core_option*)&opt->opts[idx];
   const char *key            = option_def->key;
   const char *category_key   = option_def->category_key;
   const struct retro_core_option_value
         *values              = option_def->values;

   /* All options are visible by default */
   option->visible            = true;

   if (option_def->info && *option_def->info)
      option->info            = strdup(option_def->info);

   *matched_category = NULL;

   /* Set category-related parameters
    * > Ignore if specified category key does not
    *   match an entry in the categories array
    * > Category key cannot contain a map delimiter
    *   character */
   if (     opt->cats
         && (category_key && *category_key)
         && !strchr(category_key, ':'))
   {
      for (i = 0; i < opt->cats_size; i++)
      {
         const char *search_key = opt->cats[i].key;

         if (!search_key || !*search_key)
            break;

         if (string_is_equal(search_key, category_key))
         {
            *matched_category = search_key;

            if (option_def->desc_categorized && *option_def->desc_categorized)
               option->desc_categorized = strdup(option_def->desc_categorized);

            if (option_def->info_categorized && *option_def->info_categorized)
               option->info_categorized = strdup(option_def->info_categorized);

            break;
         }
      }
   }

   /* Categorized keys cannot contain the map delimiter. */
   if (*matched_category && strchr(key, ':'))
      return false;
   if (!core_option_manager_copy_key_desc(option, key, option_def->desc,
            strlen(option_def->desc)))
      return false;

   /* Size the block while hashing. Cache common lengths separately
    * from pointers to avoid padding. UINT16_MAX means remeasure on
    * copy, so the cache imposes no limit on core strings. */
   option->val_hashes = val_hashes;

   /* Initialise default value */
   option->default_index = 0;
   option->index         = 0;

   /* Count the values during extraction instead of walking them again. */
   for (i = 0; i < RETRO_NUM_CORE_OPTION_VALUES_MAX
         && values[i].value && *values[i].value; i++)
   {
      const char *value       = values[i].value;
      const char *display     = core_option_manager_parse_value_label(
            value, values[i].label);
      const char *end;
      size_t value_size, label_size = 0;

      /* The hash scan includes the terminator. Keep a distinct core
       * label after the value and borrow static ON/OFF translations. */
      val_hashes[i] = core_option_manager_hash_end(value, &end);
      value_size    = (size_t)(end - value);
      if (display == value)
         display = NULL;
      else if (display == values[i].label)
         label_size = strlen(display) + 1;

      if (value_size > SIZE_MAX - bytes || label_size > SIZE_MAX - bytes - value_size)
         return false;
      bytes += value_size + label_size;
      value_sizes[i] = value_size < UINT16_MAX ? (uint16_t)value_size : UINT16_MAX;
      label_sizes[i] = label_size < UINT16_MAX ? (uint16_t)label_size : UINT16_MAX;
      displays[i]    = display;

      /* Check whether this value is the default setting */
      if (option_def->default_value && *option_def->default_value)
      {
         if (string_is_equal(option_def->default_value, value))
         {
            option->default_index = i;
            option->index         = i;
         }
      }
   }

   num_vals = i;
   if (!num_vals || !(option->vals = string_list_new_packed(num_vals, bytes, &data)))
      return false;
   for (i = 0; i < num_vals; i++)
   {
      struct string_list_elem *elem = &option->vals->elems[i];
      size_t value_size = value_sizes[i];
      size_t label_size = label_sizes[i];
      if (value_size == UINT16_MAX)
         value_size = strlen(values[i].value) + 1;
      elem->data     = data;
      elem->userdata = NULL;
      memcpy(data, values[i].value, value_size);
      data += value_size;
      if (label_size)
      {
         if (label_size == UINT16_MAX)
            label_size = strlen(displays[i]) + 1;
         elem->attr.str = data;
         memcpy(data, displays[i], label_size);
         data += label_size;
      }
      else
         elem->attr.str = displays[i] ? displays[i] : elem->data;
   }

   core_option_manager_apply_config(opt, idx, config_src);
   return true;
}

/**
 * core_option_manager_new:
 *
 * @conf_path     : Filesystem path to write core option
 *                  config file to
 * @src_conf_path : Filesystem path from which to load
 *                  initial config settings.
 * @options_v2    : Pointer to retro_core_options_v2 struct
 * @categorized   : Flag specifying whether core option
 *                  category information should be read
 *                  from @options_v2
 *
 * Creates and initializes a core manager handle. Parses
 * information from a retro_core_options_v2 struct.
 * If @categorized is false, all option category
 * assignments will be ignored.
 *
 * Returns: handle to new core manager handle if successful,
 * otherwise NULL.
 **/
core_option_manager_t *core_option_manager_new(
      const char *conf_path, const char *src_conf_path,
      const struct retro_core_options_v2 *options_v2,
      bool categorized)
{
   const struct retro_core_option_v2_category *option_cat   = NULL;
   const struct retro_core_option_v2_definition *option_def = NULL;
   struct retro_core_option_v2_category *option_cats        = NULL;
   struct retro_core_option_v2_definition *option_defs      = NULL;
   size_t cats_size                                         = 0;
   size_t _len                                              = 0;
   size_t num_vals                                          = 0;
   config_file_t *config_src                                = NULL;
   uint32_t *hashes;
   core_option_manager_t *opt                               = NULL;

   if (     !options_v2
         || !options_v2->definitions)
      return NULL;

   option_cats = options_v2->categories;
   option_defs = options_v2->definitions;

   if (!(opt = (core_option_manager_t*)malloc(sizeof(*opt))))
      return NULL;

   opt->conf                         = NULL;
   opt->conf_path[0]                 = '\0';
   opt->cats                         = NULL;
   opt->cats_size                    = 0;
   opt->opts                         = NULL;
   opt->size                         = 0;
   opt->key_slots                    = NULL;
   opt->key_mask                     = 0;
   opt->option_map                   = nested_list_init();
   opt->serial                       = core_option_manager_new_serial();
   opt->updated                      = false;
   opt->log                          = true;

   if (!opt->option_map)
      goto error;

   /* Open 'output' config file */
   if (conf_path && *conf_path)
      if (!(opt->conf = config_file_new_from_path_to_string(conf_path)))
         if (!(opt->conf = config_file_new_alloc()))
            goto error;

   strlcpy(opt->conf_path, conf_path, sizeof(opt->conf_path));

   /* Load source config file, if required */
   if (src_conf_path && *src_conf_path)
      config_src = config_file_new_from_path_to_string(src_conf_path);

   /* Get number of categories, if required
    * > Note: 'option_cat->info == NULL' is valid */
   if (categorized && option_cats)
   {
      for ( option_cat = option_cats;
               (option_cat->key && *option_cat->key)
            && (option_cat->desc && *option_cat->desc);
            option_cat++)
         cats_size++;
   }

   /* Get number of options
    * > Note: 'option_def->info == NULL' is valid */
   for ( option_def = option_defs;
         option_def->key && option_def->desc && option_def->values[0].value;
         option_def++)
   {
      size_t count = core_option_manager_def_num_values(option_def->values);
      if (count > SIZE_MAX - num_vals)
         goto error;
      num_vals += count;
      _len++;
   }

   if (_len == 0 || num_vals == 0)
      goto error;

   /* Create categories array */
   if (cats_size > 0)
   {
      if (!(opt->cats = (struct core_category*)calloc(cats_size,
                  sizeof(*opt->cats))))
         goto error;

      opt->cats_size = cats_size;
      cats_size      = 0;

      /* Parse each category
       * > Note: 'option_cat->info == NULL' is valid */
      for ( option_cat = option_cats;
               (option_cat->key  && *option_cat->key)
            && (option_cat->desc && *option_cat->desc);
            cats_size++, option_cat++)
      {
         opt->cats[cats_size].key      = strdup(option_cat->key);
         opt->cats[cats_size].key_hash = core_option_manager_hash_string(option_cat->key);
         opt->cats[cats_size].desc     = strdup(option_cat->desc);

         if (option_cat->info && *option_cat->info)
            opt->cats[cats_size].info  = strdup(option_cat->info);
      }
   }

   if (!(hashes = core_option_manager_alloc_options(opt, _len, num_vals)))
      goto error;

   _len = 0;

   /* Parse each option
    * > Note: 'option_def->info == NULL' is valid */
   for ( option_def = option_defs;
         option_def->key && option_def->desc && option_def->values[0].value;
         _len++, option_def++)
   {
      /* Borrow the matched key only while constructing the map address. */
      const char *category_key;
      if (core_option_manager_parse_option(opt, _len, option_def, config_src,
               hashes, &category_key))
      {
         /* If option is read correctly, add it to
          * the map */
         char address[256];
         size_t __len = 0;

         /* Address string is nominally:
          *    <category_key><delim><tag><option_key>
          * ...where <tag> is prepended to the option
          * key in order to avoid category/option key
          * collisions */
         if (!category_key)
            address[  __len] = '#';
         else
         {
            __len = strlcpy(address, category_key, sizeof(address) - 3);
            address[  __len]  = ':';
            address[++__len]  = '#';
         }
         address[++__len]  = '\0';
         strlcpy(address + __len, option_def->key, sizeof(address) - __len);

         if (!nested_list_add_item(opt->option_map,
               address, ":",
               (const void*)&opt->opts[_len]))
            goto error;
         hashes += opt->opts[_len].vals->size;
      }
      else
         goto error;
   }

   core_option_manager_index_keys(opt);

   if (config_src)
      config_file_free(config_src);

   return opt;

error:
   if (config_src)
      config_file_free(config_src);
   core_option_manager_free(opt);
   return NULL;
}

/**
 * core_option_manager_free:
 *
 * @opt : options manager handle
 *
 * Frees specified core options manager handle.
 **/
void core_option_manager_free(core_option_manager_t *opt)
{
   size_t i;

   if (!opt)
      return;

   for (i = 0; i < opt->cats_size; i++)
   {
      if (opt->cats[i].key)
         free(opt->cats[i].key);
      if (opt->cats[i].desc)
         free(opt->cats[i].desc);
      if (opt->cats[i].info)
         free(opt->cats[i].info);

      opt->cats[i].key  = NULL;
      opt->cats[i].desc = NULL;
      opt->cats[i].info = NULL;
   }

   for (i = 0; i < opt->size; i++)
   {
      struct core_option *option = (struct core_option*)&opt->opts[i];
      if (option)
      {
         /* With an empty key the description owns the allocation. */
         free(option->key ? option->key : option->desc);
         if (option->desc_categorized)
            free(option->desc_categorized);
         if (option->info)
            free(option->info);
         if (option->info_categorized)
            free(option->info_categorized);

         if (option->vals)
            string_list_free(option->vals);

         option->desc             = NULL;
         option->desc_categorized = NULL;
         option->info             = NULL;
         option->info_categorized = NULL;
         option->key              = NULL;
         option->vals             = NULL;
      }
   }

   if (opt->option_map)
      nested_list_free(opt->option_map);

   if (opt->conf)
      config_file_free(opt->conf);

   free(opt->cats);
   free(opt->opts);
   free(opt);
}

/********************/
/* Category Getters */
/********************/

/**
 * core_option_manager_get_category_desc:
 *
 * @opt : options manager handle
 * @key : core option category id string
 *
 * Fetches the 'description' text of the core option
 * category identified by @key (used as the
 * category label in the menu).
 *
 * Returns: description string (menu label) of the
 * specified option category if successful,
 * otherwise NULL.
 **/
const char *core_option_manager_get_category_desc(
      core_option_manager_t *opt, const char *key)
{
   size_t i;
   uint32_t key_hash;

   if (!opt || (!key || !*key))
      return NULL;

   key_hash = core_option_manager_hash_string(key);

   for (i = 0; i < opt->cats_size; i++)
   {
      struct core_category *category = &opt->cats[i];

      if (     (key_hash == category->key_hash)
            && (category->key && *category->key)
            && string_is_equal(key, category->key))
         return category->desc;
   }

   return NULL;
}

/**
 * core_option_manager_get_category_info:
 *
 * @opt : options manager handle
 * @key : core option category id string
 *
 * Fetches the 'info' text of the core option
 * category identified by @key (used as the category
 * sublabel in the menu).
 *
 * Returns: information string (menu sublabel) of
 * the specified option category if successful,
 * otherwise NULL.
 **/
const char *core_option_manager_get_category_info(core_option_manager_t *opt,
      const char *key)
{
   size_t i;
   uint32_t key_hash;

   if (!opt || (!key || !*key))
      return NULL;

   key_hash = core_option_manager_hash_string(key);

   for (i = 0; i < opt->cats_size; i++)
   {
      struct core_category *category = &opt->cats[i];

      if (     (key_hash == category->key_hash)
            && (category->key && *category->key)
            && string_is_equal(key, category->key))
         return category->info;
   }

   return NULL;
}

/**
 * core_option_manager_get_category_visible:
 *
 * @opt : options manager handle
 * @key : core option category id string
 *
 * Queries whether the core option category
 * identified by @key should be displayed in
 * the frontend menu. (A category is deemed to
 * be visible if at least one of the options
 * in the category is visible)
 *
 * @return true if option category should be
 * displayed by the frontend, otherwise false.
 **/
bool core_option_manager_get_category_visible(core_option_manager_t *opt,
      const char *key)
{
   size_t i;
   nested_list_item_t *category_item = NULL;
   nested_list_t *option_list        = NULL;

   if (!opt || (!key || !*key))
      return false;

   /* Fetch category item from map */
   if (!(category_item = nested_list_get_item(opt->option_map,
         key, NULL)))
      return false;

   /* Get child options of specified category */
   if (!(option_list = nested_list_item_get_children(category_item)))
      return false;

   /* Loop over child options */
   for (i = 0; i < nested_list_get_size(option_list); i++)
   {
      nested_list_item_t *option_item  = nested_list_get_item_idx(option_list, i);
      const struct core_option *option = (const struct core_option *)
            nested_list_item_get_value(option_item);
      /* Check if current option is visible */
      if (option && option->visible)
         return true;
   }

   return false;
}

/******************/
/* Option Getters */
/******************/

/**
 * core_option_manager_get_idx:
 *
 * @opt : options manager handle
 * @key : core option key string (variable to query
 *        in RETRO_ENVIRONMENT_GET_VARIABLE)
 * @idx : index of core option corresponding
 *        to @key
 *
 * Fetches the index of the core option identified
 * by the specified @key.
 *
 * @return true if option matching the specified
 * key was found, otherwise false.
 **/
bool core_option_manager_get_idx(core_option_manager_t *opt,
      const char *key, size_t *idx)
{
   size_t i;
   if (!opt || (!key || !*key) || !idx
         || (i = core_option_manager_find(opt, key)) == (size_t)-1)
      return false;
   *idx = i;
   return true;
}

/**
 * core_option_manager_get_val_idx:
 *
 * @opt     : options manager handle
 * @idx     : core option index
 * @val     : string representation of the
 *            core option value
 * @val_idx : index of core option value
 *            corresponding to @val
 *
 * Fetches the index of the core option value
 * identified by the specified core option @idx
 * and @val string.
 *
 * Returns: true if option value matching the
 * specified option index and value string
 * was found, otherwise false.
 **/
bool core_option_manager_get_val_idx(core_option_manager_t *opt,
      size_t idx, const char *val, size_t *val_idx)
{
   struct core_option *option = NULL;
   uint32_t val_hash;
   size_t i;

   if (     !opt
         || (idx >= opt->size)
         || (!val || !*val)
         || !val_idx)
      return false;

   val_hash = core_option_manager_hash_string(val);
   option   = (struct core_option*)&opt->opts[idx];

   for (i = 0; i < option->vals->size; i++)
   {
      const char *option_val   = option->vals->elems[i].data;

      if (     (val_hash == option->val_hashes[i])
            && (option_val && *option_val)
            && string_is_equal(val, option_val))
      {
         *val_idx = i;
         return true;
      }
   }

   return false;
}

/**
 * core_option_manager_get_desc:
 *
 * @opt         : options manager handle
 * @idx         : core option index
 * @categorized : flag specifying whether to
 *                fetch the categorised description
 *                or the legacy fallback
 *
 * Fetches the 'description' of the core option at
 * index @idx (used as the option label in the menu).
 * If menu has option category support, @categorized
 * should be true. (At present, only the Qt interface
 * requires @categorized to be false)
 *
 * Returns: description string (menu label) of the
 * specified option if successful, otherwise NULL.
 **/
const char *core_option_manager_get_desc(core_option_manager_t *opt,
      size_t idx, bool categorized)
{
   const char *desc = NULL;

   if (     !opt
         || (idx >= opt->size))
      return NULL;
   /* Try categorised description first,
    * if requested */
   if (categorized)
      desc = opt->opts[idx].desc_categorized;
   /* Fall back to legacy description, if
    * required */
   if (!desc || !*desc)
      return opt->opts[idx].desc;
   return desc;
}

/**
 * core_option_manager_get_info:
 *
 * @opt         : options manager handle
 * @idx         : core option index
 * @categorized : flag specifying whether to
 *                fetch the categorised information
 *                or the legacy fallback
 *
 * Fetches the 'info' text of the core option at
 * index @idx (used as the option sublabel in the
 * menu). If menu has option category support,
 * @categorized should be true. (At present, only
 * the Qt interface requires @categorized to be false)
 *
 * Returns: information string (menu sublabel) of the
 * specified option if successful, otherwise NULL.
 **/
const char *core_option_manager_get_info(core_option_manager_t *opt,
      size_t idx, bool categorized)
{
   const char *info = NULL;

   if (     !opt
         || (idx >= opt->size))
      return NULL;

   /* Try categorised information first,
    * if requested */
   if (categorized)
      info = opt->opts[idx].info_categorized;
   /* Fall back to legacy information, if
    * required */
   if (!info || !*info)
      return opt->opts[idx].info;
   return info;
}

/**
 * core_option_manager_get_val:
 *
 * @opt : options manager handle
 * @idx : core option index
 *
 * Fetches the string representation of the current
 * value of the core option at index @idx.
 *
 * Returns: core option value string if successful,
 * otherwise NULL.
 **/
const char *core_option_manager_get_val(core_option_manager_t *opt,
      size_t idx)
{
   struct core_option *option = NULL;

   if (     !opt
         || (idx >= opt->size))
      return NULL;

   option = (struct core_option*)&opt->opts[idx];

   return option->vals->elems[option->index].data;
}

/**
 * core_option_manager_get_val_label:
 *
 * @opt : options manager handle
 * @idx : core option index
 *
 * Fetches the 'label' text (used for display purposes
 * in the menu) for the current value of the core
 * option at index @idx.
 *
 * Returns: core option value label string if
 * successful, otherwise NULL.
 **/
const char *core_option_manager_get_val_label(core_option_manager_t *opt,
      size_t idx)
{
   struct core_option *option = NULL;

   if (     !opt
         || (idx >= opt->size))
      return NULL;

   option = (struct core_option*)&opt->opts[idx];

   return core_option_value_label(option, option->index);
}

/**
 * core_option_manager_get_visible:
 *
 * @opt : options manager handle
 * @idx : core option index
 *
 * Queries whether the core option at index @idx
 * should be displayed in the frontend menu.
 *
 * Returns: true if option should be displayed by
 * the frontend, otherwise false.
 **/
bool core_option_manager_get_visible(core_option_manager_t *opt,
      size_t idx)
{
   if (     !opt
         || (idx >= opt->size))
      return false;

   return opt->opts[idx].visible;
}

/******************/
/* Option Setters */
/******************/

/**
 * core_option_manager_set_val:
 *
 * @opt          : options manager handle
 * @idx          : core option index
 * @val_idx      : index of the value to set
 * @refresh_menu : flag specifying whether menu
 *                 should be refreshed if changes
 *                 to option visibility are detected
 *
 * Sets the core option at index @idx to the
 * option value corresponding to @val_idx.
 * After setting the option value, a request
 * will be made for the core to update the
 * in-menu visibility of all options; if
 * visibility changes are detected and
 * @refresh_menu is true, the menu will be
 * redrawn.
 **/
void core_option_manager_set_val(core_option_manager_t *opt,
      size_t idx, size_t val_idx, bool refresh_menu)
{
   struct core_option *option = NULL;
   size_t cur_idx = 0;

   if (     !opt
         || (idx >= opt->size))
      return;

   option        = (struct core_option*)&opt->opts[idx];
   cur_idx       = option->index;
   option->index = val_idx % option->vals->size;
   opt->updated  = true;
   opt->log      = false;

   /* Log changes only */
   if (cur_idx != opt->opts[idx].index)
      RARCH_DBG("[Core] Set option: %s = \"%s\"\n",
            opt->opts[idx].key,
            option->vals->elems[option->index].data);

#ifdef HAVE_CHEEVOS
   rcheevos_validate_config_settings();
#endif

#ifdef HAVE_MENU
   /* Refresh menu (if required) if core option
    * visibility has changed as a result of modifying
    * the current option value */
   if (retroarch_ctl(RARCH_CTL_CORE_OPTION_UPDATE_DISPLAY, NULL) &&
       refresh_menu)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_st->flags            |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                 |  MENU_ST_FLAG_PREVENT_POPULATE;
   }
#endif
}

/**
 * core_option_manager_adjust_val:
 *
 * @opt          : options manager handle
 * @idx          : core option index
 * @adjustment   : offset to apply from current
 *                 value index
 * @refresh_menu : flag specifying whether menu
 *                 should be refreshed if changes
 *                 to option visibility are detected
 *
 * Modifies the value of the core option at
 * index @idx by incrementing the current option
 * value index by @adjustment.
 * After setting the option value, a request
 * will be made for the core to update the
 * in-menu visibility of all options; if
 * visibility changes are detected and
 * @refresh_menu is true, the menu will be
 * redrawn.
 **/
void core_option_manager_adjust_val(core_option_manager_t* opt,
      size_t idx, int adjustment, bool refresh_menu)
{
   struct core_option *option = NULL;
   size_t cur_idx = 0;

   if (     !opt
         || (idx >= opt->size))
      return;

   option        = (struct core_option*)&opt->opts[idx];
   cur_idx       = option->index;
   option->index = (option->index + option->vals->size + adjustment) % option->vals->size;
   opt->updated  = true;
   opt->log      = false;

   /* Log changes only */
   if (cur_idx != opt->opts[idx].index)
      RARCH_DBG("[Core] Set option: %s = \"%s\"\n",
            opt->opts[idx].key,
            option->vals->elems[option->index].data);

#ifdef HAVE_CHEEVOS
   rcheevos_validate_config_settings();
#endif

#ifdef HAVE_MENU
   /* Refresh menu (if required) if core option
    * visibility has changed as a result of modifying
    * the current option value */
   if (retroarch_ctl(RARCH_CTL_CORE_OPTION_UPDATE_DISPLAY, NULL) &&
       refresh_menu)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_st->flags            |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                 |  MENU_ST_FLAG_PREVENT_POPULATE;
   }
#endif
}

/**
 * core_option_manager_set_default:
 *
 * @opt          : options manager handle
 * @idx          : core option index
 * @refresh_menu : flag specifying whether menu
 *                 should be refreshed if changes
 *                 to option visibility are detected
 *
 * Resets the core option at index @idx to
 * its default value.
 * After setting the option value, a request
 * will be made for the core to update the
 * in-menu visibility of all options; if
 * visibility changes are detected and
 * @refresh_menu is true, the menu will be
 * redrawn.
 **/
void core_option_manager_set_default(core_option_manager_t *opt,
      size_t idx, bool refresh_menu)
{
   struct core_option *option = NULL;
   size_t cur_idx = 0;

   if (     !opt
         || (idx >= opt->size))
      return;

   option        = (struct core_option*)&opt->opts[idx];
   cur_idx       = option->index;
   option->index = option->default_index;
   opt->updated  = true;
   opt->log      = false;

   /* Log changes only */
   if (cur_idx != option->index)
      RARCH_DBG("[Core] Reset option: %s = \"%s\"\n",
            opt->opts[idx].key,
            option->vals->elems[option->index].data);

#ifdef HAVE_CHEEVOS
   rcheevos_validate_config_settings();
#endif

#ifdef HAVE_MENU
   /* Refresh menu (if required) if core option
    * visibility has changed as a result of modifying
    * the current option value */
   if (retroarch_ctl(RARCH_CTL_CORE_OPTION_UPDATE_DISPLAY, NULL) &&
       refresh_menu)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_st->flags            |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                 |  MENU_ST_FLAG_PREVENT_POPULATE;
   }
#endif
}

/**
 * core_option_manager_set_display:
 *
 * @opt     : options manager handle
 * @key     : core option key string (variable to query
 *            in RETRO_ENVIRONMENT_GET_VARIABLE)
 * @visible : flag specifying whether option should
 *            be shown in the menu
 *
 * Sets the in-menu visibility of the core option
 * identified by the specified @key.
 *
 * Returns: true if the visibility changed.
 **/
bool core_option_manager_set_display(core_option_manager_t *opt,
      const char *key, bool visible)
{
   struct core_option *option;
   size_t i;
   if (!opt || (!key || !*key)
         || (i = core_option_manager_find(opt, key)) == (size_t)-1)
      return false;
   option = &opt->opts[i];
   if (option->visible == visible)
      return false;
   if (!opt->log)
      RARCH_DBG("[Core] Set display: %s = %s\n",
            option->key,
            visible ? "visible" : "hidden");
   option->visible = visible;
   opt->serial     = core_option_manager_new_serial();
   ui_companion_driver_notify_core_options();
   return true;
}

/**********************/
/* Configuration File */
/**********************/

/**
 * core_option_manager_flush:
 *
 * @opt  : options manager handle
 * @conf : configuration file handle
 *
 * Writes all core option key-pair values from the
 * specified core option manager handle to the
 * specified configuration file struct.
 **/
void core_option_manager_flush(core_option_manager_t *opt,
      config_file_t *conf)
{
   size_t i;

   for (i = 0; i < opt->size; i++)
   {
      struct core_option *option = (struct core_option*)&opt->opts[i];

      if (option)
         config_set_string(conf, option->key,
               opt->opts[i].vals->elems[opt->opts[i].index].data);
   }
}
