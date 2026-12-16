/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: GPL-3.0-or-later */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <formats/rjson.h>

#define PROP_VALUE_MAX 92
#define SCRATCH "os_version_test.txt"

static const char *os_release;
static const char *os_info;
static const char *prop_manufacturer;
static const char *prop_model;
static int failures;

/* Stands in for the two files webOS has, or has not */
static FILE *test_fopen(const char *path, const char *mode)
{
   FILE *f;
   const char *text = strstr(path, "os-release") ? os_release : os_info;
   if (!text || !(f = fopen(SCRATCH, "wb")))
      return NULL;
   fwrite(text, 1, strlen(text), f);
   fclose(f);
   return fopen(SCRATCH, mode);
}

/* As bionic does: the whole value and its terminator */
static int __system_property_get(const char *name, char *value)
{
   const char *v = strstr(name, "model") ? prop_model : prop_manufacturer;
   strcpy(value, v);
   return (int)strlen(v);
}

#define fopen test_fopen
#include "os_version_driver.h"
#undef fopen

static void check_webos(const char *what, const char *release,
      const char *info, size_t len, const char *want, int major, int minor)
{
   /* Exact size, so a sanitizer sees a write past the end */
   char *s    = (char*)malloc(len);
   int got_ma = 0;
   int got_mi = 0;
   size_t ret;
   os_release = release;
   os_info    = info;
   ret        = webos_get_version(s, len, &got_ma, &got_mi);
   if (strcmp(s, want) || got_ma != major || got_mi != minor
         || (strlen(want) + 1 < len && ret != strlen(want)))
   {
      printf("FAIL %s: \"%s\" %d.%d, want \"%s\" %d.%d\n", what,
            s, got_ma, got_mi, want, major, minor);
      failures++;
   }
   free(s);
}

static void check_android(const char *what, const char *manufacturer,
      const char *model, size_t len, const char *want)
{
   char *s           = (char*)malloc(len);
   prop_manufacturer = manufacturer;
   prop_model        = model;
   frontend_android_get_manufacturer_model(s, len);
   if (strcmp(s, want))
   {
      printf("FAIL %s: \"%s\", want \"%s\"\n", what, s, want);
      failures++;
   }
   free(s);
}

int main(void)
{
   char longest[PROP_VALUE_MAX];
   char both[PROP_VALUE_MAX * 2];

   check_webos("os-release", "NAME=x\nPRETTY_NAME=\"webOS TV 6.0\"\n"
         "VERSION_ID=6.3.1\n", NULL, 128, "webOS TV 6.0", 6, 3);
   check_webos("os-release, quoted version", "VERSION_ID=\"7.2\"\n"
         "PRETTY_NAME=webOS\n", NULL, 128, "webOS", 7, 2);
   check_webos("os-release, no name", "VERSION_ID=5\n", NULL, 128,
         "webOS (unknown)", 5, 0);
   check_webos("os_info", NULL, "{\"core_os\":\"4.4.84\",\"n\":1,"
         "\"webos_name\":\"webOS TV\",\"webos_release\":\"4.9.5\"}", 128,
         "webOS TV 4.9.5", 4, 9);
   check_webos("os_info, release first", NULL,
         "{\"webos_release\":\"3.4\",\"webos_name\":\"web\\u004fS\"}", 128,
         "webOS 3.4", 3, 4);
   check_webos("os_info, name only", NULL, "{\"webos_name\":\"webOS\"}", 128,
         "webOS", 0, 0);
   check_webos("os_info, room for the name only", NULL,
         "{\"webos_name\":\"webOS\",\"webos_release\":\"4.9\"}", 7,
         "webOS", 4, 9);
   check_webos("os_info, broken", NULL, "{\"webos_name\":\"web", 128,
         "webOS (unknown)", 0, 0);
   check_webos("no file", NULL, NULL, 128, "webOS (unknown)", 0, 0);
   remove(SCRATCH);

   check_android("device", "samsung", "SM-G991B", PROP_VALUE_MAX * 2,
         "Samsung SM-G991B");
   memset(longest, 'A', sizeof(longest));
   longest[sizeof(longest) - 1] = '\0';
   strcpy(both, longest);
   strcat(both, " ");
   strcat(both, longest);
   check_android("longest device", longest, longest, PROP_VALUE_MAX * 2,
         both);
   check_android("no room", "a", "b", 16, "");

   if (failures)
      return 1;
   puts("PASS os_version_test");
   return 0;
}
