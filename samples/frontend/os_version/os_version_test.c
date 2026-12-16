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
static const char *lakka;
static const char *cpuinfo;
static const char *lscpu;
static char unix_cpu_model_name[64];
static bool unix_cpu_model_read;
static int cpu_reads;
static int failures;

struct test_stat { int unused; };

/* Stands in for the files the getters read; NULL is no such file */
static FILE *test_fopen(const char *path, const char *mode)
{
   FILE *f;
   const char *text = os_info;
   if (strstr(path, "os-release"))
      text = os_release;
   else if (strstr(path, "/etc/release"))
      text = lakka;
   else if (strstr(path, "cpuinfo"))
   {
      cpu_reads++;
      text = cpuinfo;
   }
   else if (strstr(path, "lscpu"))
      text = lscpu;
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

static int test_stat(const char *path, struct test_stat *st)
{
   (void)path;
   (void)st;
   return lscpu ? 0 : -1;
}

/* webOS's branch, on any host */
#undef CPU_X86
#undef __MACH__
#ifndef __linux__
#define __linux__ 1
#endif
#define WEBOS 1
#undef popen
#undef pclose
#define fopen  test_fopen
#define popen  test_fopen
#define pclose fclose
#define stat   test_stat
#include "cpu_model_driver.h"
#include "os_version_driver.h"
#undef fopen
#undef popen
#undef pclose
#undef stat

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

static void check_name(const char *what, const char *got, const char *want)
{
   if (strcmp(got, want))
   {
      printf("FAIL %s: \"%s\", want \"%s\"\n", what, got, want);
      failures++;
   }
}

static void check_cpu(const char *what, const char *info, const char *ls,
      int len, const char *want)
{
   char *s = (char*)malloc(len);
   int i;
   cpuinfo = info;
   lscpu   = ls;
   memset(s, 'x', len);
   s[len - 1] = '\0';
   /* A second read into the same buffer must not add to the first */
   for (i = 0; i < 2; i++)
   {
      cpu_features_get_model_name(s, len);
      check_name(what, s, want);
   }
   free(s);
}

static void check_lakka(const char *what, const char *text, size_t len,
      const char *want)
{
   char *s = (char*)malloc(len);
   lakka   = text;
   frontend_unix_get_lakka_version(s, len);
   check_name(what, s, want);
   free(s);
}

int main(void)
{
   char name[PROP_VALUE_MAX];
   char small_name[4];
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

   check_cpu("cpuinfo", "processor\t: 0\nmodel name\t: ARMv8 rev 4\n",
         NULL, 64, "ARMv8 rev 4");
   check_cpu("cpuinfo and lscpu", "model name\t: ARMv8\n",
         "CPU(s): 4\nModel name:   Cortex-A55\n", 64, "ARMv8 (Cortex-A55)");
   check_cpu("lscpu only", "processor\t: 0\n",
         "Model name:\tCortex-A73\n", 64, "Cortex-A73");
   check_cpu("cpu cut short", "model name\t: ARMv8\n",
         "Model name: Cortex-A55\n", 10, "ARMv8 (Co");
   check_cpu("no cpu name", "processor\t: 0\n", NULL, 64, "");

   /* Read once, with or without a name in it */
   cpu_reads = 0;
   frontend_unix_get_cpu_model_name();
   check_name("cpu asked again", frontend_unix_get_cpu_model_name(), "");
   if (cpu_reads != 1)
   {
      printf("FAIL cpuinfo was read %d times\n", cpu_reads);
      failures++;
   }

   check_lakka("lakka", "Lakka 5.0\nmore\n", 64, "Lakka 5.0");
   check_lakka("lakka cut short", "Lakka 5.0\n", 6, "Lakka");
   check_lakka("lakka, empty file", "", 64, "");
   check_lakka("lakka, no file", NULL, 64, "");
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
   frontend_android_get_name(name, sizeof(name));
   check_name("android name", name, "b");
   prop_model = longest;
   frontend_android_get_name(small_name, sizeof(small_name));
   check_name("android name cut short", small_name, "AAA");

   if (failures)
      return 1;
   puts("PASS os_version_test");
   return 0;
}
