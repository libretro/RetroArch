/* A test's own scratch directory: made without a shell, and removed with
 * the one the system has, as Windows' knows neither mkdir -p nor rm. */
#ifndef SAMPLE_FIXTURE_H
#define SAMPLE_FIXTURE_H

#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include <boolean.h>
#include <file/file_path.h>

static void sample_fixture_remove(const char *dir)
{
   char cmd[1024];
#ifdef _WIN32
   char *p;
   /* cmd.exe reads a forward slash as a switch */
   snprintf(cmd, sizeof(cmd), "rmdir /s /q \"%s\"", dir);
   for (p = cmd + sizeof("rmdir /s /q ") - 1; *p; p++)
      if (*p == '/')
         *p = '\\';
#else
   snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
#endif
   if (system(cmd) != 0) { /* left behind; harmless */ }
}

/* Into @s, forward slashes throughout, as a playlist's or a config's text
 * takes it. False if it cannot be made. */
static bool sample_fixture_make(char *s, size_t len, const char *name)
{
   char *p;
   const char *tmp = getenv("TMPDIR");
#ifdef _WIN32
   long pid        = (long)_getpid();
#else
   long pid        = (long)getpid();
#endif
   if (!tmp || !*tmp)
      tmp = getenv("TEMP");
   if (!tmp || !*tmp)
      tmp = "/tmp";
   snprintf(s, len, "%s/%s_%ld", tmp, name, pid);
   for (p = s; *p; p++)
      if (*p == '\\')
         *p = '/';
   /* One an earlier process of this number left */
   if (path_is_directory(s))
      sample_fixture_remove(s);
   return path_mkdir(s);
}

/* For a test that asks for it: the others would have it unused */
#ifdef SAMPLE_FIXTURE_HOME
static void sample_fixture_set_home(const char *path)
{
#ifdef _WIN32
   static char env[1100];
   snprintf(env, sizeof(env), "HOME=%s", path);
   _putenv(env);
#else
   setenv("HOME", path, 1);
#endif
}
#endif

#endif
