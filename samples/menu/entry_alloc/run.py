#!/usr/bin/env python3
"""Exercise production menu allocation checks before any driver callbacks."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
s = (root/'menu/menu_driver.c').read_text()
functions = []
for name, tail in [('static bool menu_entries_append_internal(', 'return true;'),
                   ('void menu_entries_prepend(', 'return;')]:
    start = s.rindex(name)
    end = s.index('   if (mlist && mlist->size)', start)
    functions.append(s[start:end] + '\n   continued++;\n   ' + tail + '\n}\n')
# Extract the two wrappers explicitly. Other helpers between the internal
# prototype and definition depend on the full menu driver.
for name in ('bool menu_entries_append(', 'bool menu_entries_append_owned('):
    start = s.index(name)
    functions.append(s[start:s.index('\n}', start) + 2])
program = r'''
#include <assert.h>
#include <stdio.h>
#include <boolean.h>
#include <stddef.h>
typedef int menu_ctx_list_t;
typedef int menu_file_list_cbs_t;
typedef int rarch_setting_t;
struct scan_row { void *userdata; };
typedef struct { unsigned size; struct scan_row *list; } menu_rows_t;
enum msg_hash_enums { MSG_UNKNOWN };
struct menu_state { struct { void *list; } entries; };
static struct menu_state menu_driver_state;
static menu_rows_t settings_scan;
#define MENU_LIST_GET(a,b) NULL
static int menu_cbs_pool, value;
static unsigned live, fail_cbs, fail_list, continued, owned_calls;
static rarch_setting_t *menu_setting_cached_enum(enum msg_hash_enums id)
{ return id == 1 ? &value : NULL; }
static char *expected_owned;
static const char *last_path, *last_label;
static menu_file_list_cbs_t *menu_cbs_shared_row(
      const struct menu_state *menu, const menu_rows_t *stack,
      const menu_rows_t *list, const char *label, enum msg_hash_enums id,
      unsigned type, unsigned stem_len, unsigned badge)
{
   assert(list->size);
   return &value;
}
static menu_file_list_cbs_t *menu_cbs_alloc(void)
{ if (fail_cbs) return NULL; live++; return &value; }
static void mempool_free(int *pool, void *p)
{ (void)pool; (void)p; assert(live); live--; }
static bool menu_rows_append(menu_rows_t *list, const char *p, const char *l,
      unsigned t, size_t d, size_t e)
{
   last_path = p; last_label = l; (void)t; (void)d; (void)e;
   if (fail_list) return false;
   list->size++; return true;
}
static bool menu_rows_insert(menu_rows_t *list, const char *p, const char *l,
      unsigned t, size_t d, size_t e, size_t i)
{ (void)i; return menu_rows_append(list,p,l,t,d,e); }
static bool menu_rows_append_owned(menu_rows_t *list, char *p, const char *l,
      unsigned t, size_t d, size_t e)
{
   assert(p == expected_owned);
   owned_calls++;
   return menu_rows_append(list,p,l,t,d,e);
}
''' + '\n'.join(functions) + r'''
int main(void)
{
   struct scan_row scan_rows[4] = {{0}};
   menu_rows_t list;
   char path[] = "p";
   unsigned operation, failure, initial;
   expected_owned = path;
   for (initial = 0; initial < 2; initial++)
   for (operation = 0; operation < 3; operation++)
      for (failure = 0; failure < 3; failure++)
      {
         bool ok;
         list.size = initial;
         fail_cbs = failure == 0;
         fail_list = failure == 1;
         continued = live = owned_calls = 0;
         if (operation == 0)
         {
            menu_entries_prepend(&list,path,"l",MSG_UNKNOWN,0,0,0);
            ok = continued != 0;
         }
         else if (operation == 1)
            ok = menu_entries_append(&list,path,"l",MSG_UNKNOWN,0,0,0,NULL);
         else
            ok = menu_entries_append_owned(&list,path,"l",MSG_UNKNOWN,0,0,0,NULL);
         assert(owned_calls == (unsigned)(operation == 2 && !fail_cbs));
         assert(path[0] == 'p' && path[1] == '\0');
         if (failure < 2)
            assert(!ok && !continued && !live && list.size == initial);
         else
         {
            assert(ok && continued == 1 && live == 1 && list.size == initial + 1);
            mempool_free(&menu_cbs_pool, &value);
         }
      }
   /* A matched dropdown needs no fresh block. Failure to append the
    * row must leave the previous binding alone. */
   list.size = 1;
   fail_cbs = fail_list = 1;
   continued = 0;
   assert(!menu_entries_append_internal(&list,path,NULL,"l",MSG_UNKNOWN,0,0,0,NULL,true,0,0));
   assert(!continued && !live && list.size == 1);
   fail_list = 0;
   assert(menu_entries_append_internal(&list,path,NULL,"l",MSG_UNKNOWN,0,0,0,NULL,true,0,0));
   assert(continued == 1 && !live && list.size == 2);
   /* Search keeps a lookup label only for rows without an enum. */
   settings_scan.list = scan_rows;
   assert(menu_entries_append(&settings_scan,path,"key",1,0,0,0,NULL));
   assert(!last_path && !last_label && scan_rows[0].userdata == &value);
   assert(menu_entries_append(&settings_scan,path,"key",MSG_UNKNOWN,0,0,0,&value));
   assert(!last_path && last_label && last_label[0] == 'k');
   assert(!menu_entries_append(&settings_scan,path,"key",MSG_UNKNOWN,0,0,0,NULL));
   owned_calls = 0;
   assert(menu_entries_append_owned(&settings_scan,path,"key",1,0,0,0,NULL));
   assert(owned_calls == 1 && last_path == path && !last_label);
   puts("PASS: menu append/owned append/prepend allocation failures and success controls");
   return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='menu-entry-oom-') as tmp:
    tmp = Path(tmp)
    src = tmp/'test.c'
    src.write_text(program)
    exe = tmp/'menu_test.exe'
    subprocess.run(shlex.split(os.environ.get('CC','cc')) + [
        '-std=c89','-Wall','-Wextra','-Werror','-Wno-unused-variable','-Wno-unused-parameter',
        '-I'+str(root/'libretro-common/include'), str(src), '-o', str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get('RUNNER','')) + [str(exe)], check=True)
