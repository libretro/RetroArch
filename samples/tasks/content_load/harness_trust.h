#ifndef CONTENT_LOAD_HARNESS_TRUST_H
#define CONTENT_LOAD_HARNESS_TRUST_H

#include "../../../core_trust_runtime.h"

/* Give a fixture core a persistent trust record before startup creates
 * the frontend's task queue. */
static bool harness_trust_core(const char *store, const char *core)
{
   size_t key_count;
   const uint8_t *keys = core_sig_builtin_keys(&key_count);
   core_trust_t *trust = core_trust_new();
   core_trust_set_t *set;
   core_trust_write_t *write;
   struct core_check check;
   bool ok = false;
   if (!trust)
      return false;
   set = core_trust_get(trust);
   core_check_file(set, keys, key_count, core, 0, &check);
   core_trust_set_put(set);
   if (core_trust_always(trust, &check)
         && (write = core_trust_write_begin(trust)))
   {
      ok = core_trust_write_run(write, store);
      core_trust_write_end(trust, write, ok);
   }
   core_trust_free(trust);
   return ok && core_trust_runtime_init(store, NULL, NULL);
}

#endif
