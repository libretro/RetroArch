/* fast_cores_test: the Linux fast-core classifier behind
 * sthread_prefer_fast_cores(), driven from a fixture sysfs tree.
 *
 * Each case writes the files a real kernel would publish for one kind
 * of machine and checks which CPUs the classifier would pin the main
 * and audio threads to. The x86 favoured-core case is the regression:
 * the exact-frequency match the classifier used to do put two cores
 * in the fast set on a plain 16-core part. */

#include "rthreads.c"
#include "../../../compat/compat_strl.c"
#include "../../../features/features_cpu.c"

#include <sys/stat.h>
#include <string.h>

#ifndef RTHREADS_HAVE_AFFINITY
#error "this test is for the Linux affinity classifier"
#endif

static const char *sysfs_root = RTHREADS_CPU_SYSFS;
static int fails;

static void rmtree(const char *path)
{
   char cmd[1024];
   snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
   if (system(cmd)) { }
}

static void mkdirs(const char *path)
{
   char tmp[1024];
   char *p;
   snprintf(tmp, sizeof(tmp), "%s", path);
   for (p = tmp + 1; *p; p++)
      if (*p == '/')
      {
         *p = '\0';
         mkdir(tmp, 0755);
         *p = '/';
      }
   mkdir(tmp, 0755);
}

static void put(const char *rel, const char *text)
{
   char path[1024];
   char *slash;
   FILE *f;
   snprintf(path, sizeof(path), "%s/%s", sysfs_root, rel);
   if ((slash = strrchr(path, '/')))
   {
      *slash = '\0';
      mkdirs(path);
      *slash = '/';
   }
   if (!(f = fopen(path, "w")))
   {
      printf("FAIL: cannot write %s\n", path);
      exit(1);
   }
   fputs(text, f);
   fclose(f);
}

static void put_cpu(unsigned cpu, const char *leaf, unsigned long v)
{
   char rel[128], text[32];
   snprintf(rel, sizeof(rel), "cpu%u/%s", cpu, leaf);
   snprintf(text, sizeof(text), "%lu\n", v);
   put(rel, text);
}

/* Wipes the fixture tree (the directory two levels above
 * <root>/system/cpu) and recreates the empty cpu directory. */
/* Writes thread_siblings_list for CPUs [lo,hi] in pairs (lo,lo+1),
 * i.e. two SMT threads per core. */
static void put_smt_pairs(unsigned lo, unsigned hi)
{
   unsigned i;
   for (i = lo; i + 1 <= hi; i += 2)
   {
      char rel[128], text[32];
      snprintf(text, sizeof(text), "%u-%u\n", i, i + 1);
      snprintf(rel, sizeof(rel), "cpu%u/topology/thread_siblings_list", i);
      put(rel, text);
      snprintf(rel, sizeof(rel), "cpu%u/topology/thread_siblings_list", i + 1);
      put(rel, text);
   }
}

static void fresh(void)
{
   char  root[1024];
   char *tail;
   snprintf(root, sizeof(root), "%s", sysfs_root);
   if ((tail = strstr(root, "/system/cpu")))
      *tail = '\0';
   rmtree(root);
   mkdirs(sysfs_root);
}

static void allow(unsigned long *m, unsigned lo, unsigned hi)
{
   unsigned i;
   for (i = lo; i <= hi; i++)
      RTHREADS_MASK_SET(m, i);
}

static void masktext(const unsigned long *m, char *s, size_t len)
{
   unsigned i;
   size_t   n = 0;
   s[0] = '\0';
   for (i = 0; i < (unsigned)RTHREADS_MASK_BITS; i++)
      if (RTHREADS_MASK_TEST(m, i) && n < len - 8)
         n += snprintf(s + n, len - n, "%s%u", n ? "," : "", i);
}

/* Ranks the fixture under allowed = [lo,hi] and checks the first
 * n_want entries against want (the rest, if any, is not checked). */
static void expect_order(const char *name, unsigned alo, unsigned ahi,
      const unsigned *want, size_t n_want)
{
   unsigned char allowed[CPU_CLASS_MAX_IDS];
   unsigned      got[CPU_CLASS_MAX_IDS];
   size_t        n, i;
   bool          ok;
   char          text[512];
   size_t        t = 0;

   memset(allowed, 0, sizeof(allowed));
   for (i = alo; i <= ahi; i++)
      allowed[i] = 1;
   n  = cpu_features_processor_order_masked(allowed, got, CPU_CLASS_MAX_IDS);
   ok = (n >= n_want);
   for (i = 0; ok && i < n_want; i++)
      ok = (got[i] == want[i]);
   text[0] = '\0';
   for (i = 0; i < n && t < sizeof(text) - 8; i++)
      t += snprintf(text + t, sizeof(text) - t, "%s%u", i ? "," : "", got[i]);
   if (ok)
      printf("ok   %-44s order %s\n", name, text);
   else
   {
      printf("FAIL %-44s order %s (%u entries, want %u)\n", name, text,
            (unsigned)n, (unsigned)n_want);
      fails++;
   }
}

/* shared_cpu_list and size of the level-3 cache behind CPUs [lo,hi]. */
static void put_llc(unsigned lo, unsigned hi, const char *size)
{
   unsigned i;
   for (i = lo; i <= hi; i++)
   {
      char rel[128], text[32];
      snprintf(text, sizeof(text), "%u-%u\n", lo, hi);
      snprintf(rel, sizeof(rel), "cpu%u/cache/index3/shared_cpu_list", i);
      put(rel, text);
      snprintf(rel, sizeof(rel), "cpu%u/cache/index3/size", i);
      put(rel, size);
   }
}

/* The mask of the shared cache a caller with use for @cores is given. */
static void expect_cache(const char *name, uint64_t allowed, unsigned cores,
      uint64_t want)
{
   uint64_t got = cpu_features_shared_cache_masked(allowed, cores);

   if (got == want)
      printf("ok   %-44s cache mask %08lx%08lx\n", name,
            (unsigned long)(got >> 32), (unsigned long)(got & 0xffffffff));
   else
   {
      printf("FAIL %-44s cache mask %08lx%08lx, want %08lx%08lx\n", name,
            (unsigned long)(got >> 32), (unsigned long)(got & 0xffffffff),
            (unsigned long)(want >> 32), (unsigned long)(want & 0xffffffff));
      fails++;
   }
}

/* thread_siblings_list naming only itself, for CPUs [lo,hi]. */
static void put_smt_single(unsigned lo, unsigned hi)
{
   unsigned i;
   for (i = lo; i <= hi; i++)
   {
      char rel[128], text[32];
      snprintf(text, sizeof(text), "%u\n", i);
      snprintf(rel, sizeof(rel), "cpu%u/topology/thread_siblings_list", i);
      put(rel, text);
   }
}

static void expect_topology(const char *name, unsigned alo, unsigned ahi,
      unsigned wfast, unsigned wslow)
{
   unsigned long allowed[RTHREADS_MASK_WORDS];
   unsigned fast = 99, slow = 99;
   bool ok;
   memset(allowed, 0, sizeof(allowed));
   allow(allowed, alo, ahi);
   ok = rthreads_count_cores_masked(allowed, &fast, &slow);
   if (ok && fast == wfast && slow == wslow)
      printf("ok   %-44s %u fast + %u slow\n", name, fast, slow);
   else
   {
      printf("FAIL %-44s want %u fast + %u slow, got %u + %u (%s)\n", name,
            wfast, wslow, fast, slow, ok ? "known" : "unknown");
      fails++;
   }
}

/* Runs the classifier with allowed = [lo,hi] and checks the verdict
 * and the resulting fast set against want (a mask, or NULL for
 * "leave the thread alone"). */
static void expect(const char *name, unsigned alo, unsigned ahi,
      const unsigned long *want)
{
   unsigned long allowed[RTHREADS_MASK_WORDS];
   unsigned long fast[RTHREADS_MASK_WORDS];
   char got[512], exp[512];
   int  state;

   memset(allowed, 0, sizeof(allowed));
   allow(allowed, alo, ahi);
   state = rthreads_classify_fast_cores(allowed, fast);
   masktext(fast, got, sizeof(got));
   if (want)
      masktext(want, exp, sizeof(exp));
   else
      strcpy(exp, "(no pin)");

   if (state == 1 && want && !memcmp(fast, want, sizeof(fast)))
      printf("ok   %-44s pin -> %s\n", name, got);
   else if (state == -1 && !want)
      printf("ok   %-44s no pin\n", name);
   else
   {
      printf("FAIL %-44s want %s, got %s%s\n", name, exp,
            state == 1 ? "pin -> " : "no pin ", state == 1 ? got : "");
      fails++;
   }
}

int main(void)
{
   unsigned long want[RTHREADS_MASK_WORDS];
   unsigned i;

   /* Intel hybrid (8P with SMT + 8E): the kernel's own classification
    * wins even though max_freq would also work. */
   fresh();
   put("../../cpu_core/cpus", "0-15\n");
   put("../../cpu_atom/cpus", "16-23\n");
   for (i = 0; i < 24; i++)
      put_cpu(i, "cpufreq/cpuinfo_max_freq", i < 16 ? 5000000 : 3800000);
   memset(want, 0, sizeof(want)); allow(want, 0, 15);
   expect("intel hybrid 8P+8E via cpu_core/cpu_atom", 0, 23, want);
   put_smt_pairs(0, 15);
   put_smt_single(16, 23);
   expect_topology("intel hybrid: 8 fast + 8 slow cores", 0, 23, 8, 8);
   expect_topology("intel hybrid, affinity on P-cores only", 0, 15, 8, 0);
   expect_topology("intel hybrid, affinity on E-cores", 16, 23, 0, 8);
   {
      /* P-cores first (each core before its SMT sibling), E-cores after,
       * even though every id has the same clock within its class. */
      static const unsigned want[] = { 0,2,4,6,8,10,12,14, 1,3,5,7,9,11,13,15,
                                       16,17,18,19,20,21,22,23 };
      expect_order("intel hybrid: P, P siblings, then E", 0, 23, want, 24);
   }
   {
      static const unsigned want[] = { 16,17,18,19,20,21,22,23 };
      expect_order("intel hybrid, affinity on E: only E ranked", 16, 23, want, 8);
   }
   /* Confined to the E-cores already: nothing to prefer. */
   expect("intel hybrid, affinity already on E-cores", 16, 23, NULL);
   /* Confined to the P-cores already: nothing to change. */
   expect("intel hybrid, affinity already on P-cores", 0, 15, NULL);

   /* Homogeneous Intel publishes cpu_core alone: fall through to the
    * clocks, which are all equal. */
   fresh();
   put("../../cpu_core/cpus", "0-11\n");
   for (i = 0; i < 12; i++)
      put_cpu(i, "cpufreq/cpuinfo_max_freq", 5000000);
   expect("homogeneous intel, cpu_core only", 0, 11, NULL);

   /* ARM three-tier: 1 prime (1024) + 3 big (870) + 4 little (380).
    * The big cores stay in the fast set; the little ones do not. */
   fresh();
   for (i = 0; i < 8; i++)
      put_cpu(i, "cpu_capacity", i == 7 ? 1024 : (i >= 4 ? 870 : 380));
   memset(want, 0, sizeof(want)); allow(want, 4, 7);
   expect("arm 1+3+4 via cpu_capacity", 0, 7, want);
   expect_topology("arm 1+3+4: 4 fast + 4 slow", 0, 7, 4, 4);
   put_smt_single(0, 7);
   for (i = 0; i < 8; i++)
      put_cpu(i, "cpufreq/cpuinfo_max_freq", i == 7 ? 3000000 : (i >= 4 ? 2500000 : 1800000));
   {
      static const unsigned want[] = { 7, 4,5,6, 0,1,2,3 };
      expect_order("arm 1+3+4: prime, big, little", 0, 7, want, 8);
   }

   /* REGRESSION: no little cluster. 2 prime (1024) over 6 performance
    * (765) sits wholly inside the capacity band; the prime pair is the
    * fast class all the same. */
   fresh();
   for (i = 0; i < 8; i++)
      put_cpu(i, "cpu_capacity", i >= 6 ? 1024 : 765);
   memset(want, 0, sizeof(want)); allow(want, 6, 7);
   expect("arm 2+6, no little cluster", 0, 7, want);
   expect_topology("arm 2+6: 2 fast + 6 slow", 0, 7, 2, 6);
   expect("arm 2+6, affinity already on prime", 6, 7, NULL);
   put_smt_single(0, 7);
   for (i = 0; i < 8; i++)
      put_cpu(i, "cpufreq/cpuinfo_max_freq", i >= 6 ? 4473600 : 3532800);
   {
      static const unsigned want[] = { 6,7, 0,1,2,3,4,5 };
      expect_order("arm 2+6: prime, then performance", 0, 7, want, 8);
   }

   /* Three tiers, none little: 1 (1024) + 3 (900) + 4 (740). The
    * widest step is the lower one, so the top two tiers are fast. */
   fresh();
   for (i = 0; i < 8; i++)
      put_cpu(i, "cpu_capacity", i == 7 ? 1024 : (i >= 4 ? 900 : 740));
   memset(want, 0, sizeof(want)); allow(want, 4, 7);
   expect("arm 1+3+4, no little cluster", 0, 7, want);

   /* Capacities a few percent apart are one cluster: no pin. */
   fresh();
   for (i = 0; i < 8; i++)
      put_cpu(i, "cpu_capacity", i >= 4 ? 1024 : 990);
   expect("arm near-equal capacities are one class", 0, 7, NULL);

   /* Homogeneous ARM: every capacity 1024. */
   fresh();
   for (i = 0; i < 8; i++)
      put_cpu(i, "cpu_capacity", 1024);
   expect("homogeneous arm via cpu_capacity", 0, 7, NULL);

   /* Classic big.LITTLE with only cpufreq to go on. */
   fresh();
   for (i = 0; i < 8; i++)
      put_cpu(i, "cpufreq/cpuinfo_max_freq", i < 4 ? 1800000 : 2800000);
   memset(want, 0, sizeof(want)); allow(want, 4, 7);
   expect("big.LITTLE 4+4 via max_freq", 0, 7, want);

   /* REGRESSION: x86 favoured cores. 16 threads at 5.5 GHz, two of
    * them (Turbo Boost Max 3.0 / CPPC preferred) at 5.75 GHz. A plain
    * part: nothing must be pinned. The exact match used to pin the
    * main and audio threads onto CPUs 4 and 5. */
   fresh();
   for (i = 0; i < 16; i++)
      put_cpu(i, "cpufreq/cpuinfo_max_freq", (i == 4 || i == 5) ? 5750000 : 5500000);
   expect("x86 favoured cores are not a fast cluster", 0, 15, NULL);
   put_smt_single(0, 15);
   {
      /* Favoured first is right for "strongest processor", and the
       * pin stays off: the two cores lead the order without becoming
       * a class of their own. */
      static const unsigned want[] = { 4, 5, 0, 1 };
      expect_order("x86 favoured cores lead, same class", 0, 15, want, 4);
   }
   {
      static const unsigned want[] = { 8, 9, 10, 11 };
      expect_order("x86, affinity 8-11: only those ranked", 8, 11, want, 4);
   }

   /* X3D: the V-cache CCD boosts ~9% lower than the other. One class. */
   fresh();
   for (i = 0; i < 32; i++)
      put_cpu(i, "cpufreq/cpuinfo_max_freq", i < 16 ? 5250000 : 5750000);
   expect("x3d two CCDs are one class", 0, 31, NULL);
   put_smt_pairs(0, 31);
   expect_topology("x3d 16c/32t: 16 fast + 0 slow", 0, 31, 16, 0);
   expect_topology("x3d, affinity on 6 threads = 3 cores", 0, 5, 3, 0);
   {
      /* One class and no cache figures: the clock decides, so the
       * frequency CCD (16-31) ranks first, cores before siblings. */
      static const unsigned want[] = { 16,18,20,22,24,26,28,30 };
      expect_order("x3d, no cache info: clock decides", 0, 31, want, 8);
   }
   /* With the L3 published (96M behind CCD0, 32M behind CCD1) the
    * V-cache die leads despite its lower clock; the frequency CCD's
    * cores follow before any SMT sibling of the cache die's. */
   for (i = 0; i < 32; i++)
   {
      char rel[128];
      snprintf(rel, sizeof(rel), "cpu%u/cache/index3/size", i);
      put(rel, i < 16 ? "96M\n" : "32768K\n");
   }
   {
      static const unsigned want[] = { 0,2,4,6,8,10,12,14, 1,3,5,7,9,11,13,15,
                                       16,18,20,22,24,26,28,30 };
      expect_order("x3d: V-cache CCD first, then frequency CCD", 0, 31, want, 24);
   }
   {
      /* Confined to the frequency CCD: it is what there is. */
      static const unsigned want[] = { 16,18,20,22 };
      expect_order("x3d, affinity on frequency CCD", 16, 31, want, 4);
   }

   put_llc(0, 15, "98304K\n");
   put_llc(16, 31, "32768K\n");
   expect_cache("x3d: the V-cache CCD", 0xffffffff, 6, 0xffff);
   expect_cache("x3d: 8 cores are enough for 8", 0xffffffff, 8, 0xffff);
   expect_cache("x3d: no CCD has 9 cores", 0xffffffff, 9, 0);
   expect_cache("x3d, 4 cores of the V-cache CCD allowed", 0xffff00ff, 6, 0xffff0000u);
   expect_cache("x3d, affinity on one CCD: no choice", 0xffff0000u, 6, 0);
   put_llc(0, 15, "32768K\n");
   expect_cache("two CCDs alike: the first", 0xffffffff, 6, 0xffff);

   /* SMT siblings numbered in the upper half, as most Linux systems do */
   fresh();
   for (i = 0; i < 32; i++)
   {
      char rel[128], text[32];
      snprintf(text, sizeof(text), "%u,%u\n", i & 15, (i & 15) + 16);
      snprintf(rel, sizeof(rel), "cpu%u/topology/thread_siblings_list", i);
      put(rel, text);
      snprintf(text, sizeof(text), "%s\n", (i & 8) ? "8-15,24-31" : "0-7,16-23");
      snprintf(rel, sizeof(rel), "cpu%u/cache/index3/shared_cpu_list", i);
      put(rel, text);
      snprintf(rel, sizeof(rel), "cpu%u/cache/index3/size", i);
      put(rel, (i & 8) ? "98304K\n" : "32768K\n");
   }
   expect_cache("x3d, siblings 16 apart, V-cache second", 0xffffffff, 8, 0xff00ff00u);
   expect_cache("the same, no CCD has 9 cores", 0xffffffff, 9, 0);

   /* 4 big cores and 8 small ones with a cache for each: the big ones are
    * too few, and the small ones are never taken for them */
   fresh();
   put("../../cpu_core/cpus", "0-7\n");
   put("../../cpu_atom/cpus", "8-23\n");
   put_smt_pairs(0, 23);
   put_llc(0, 7, "16384K\n");
   put_llc(8, 23, "8192K\n");
   expect_cache("4 big + 8 small, 6 wanted", 0xffffff, 6, 0);
   expect_cache("4 big + 8 small, 4 wanted", 0xffffff, 4, 0xff);

   /* One cache for all */
   fresh();
   put_smt_pairs(0, 15);
   put_llc(0, 15, "98304K\n");
   expect_cache("one CCD: no choice", 0xffff, 6, 0);

   /* Nothing readable at all. */
   fresh();
   expect_cache("empty sysfs: no choice", 0xff, 1, 0);
   expect("empty sysfs", 0, 7, NULL);
   expect_topology("empty sysfs: every thread its own fast core", 0, 3, 4, 0);

   /* A hole: some CPUs have no cpufreq (offline or no driver); they
    * count as unknown and stay out of the fast set rather than
    * spoiling the classification. */
   fresh();
   for (i = 0; i < 8; i++)
      if (i != 3)
         put_cpu(i, "cpufreq/cpuinfo_max_freq", i < 4 ? 1800000 : 2800000);
   memset(want, 0, sizeof(want)); allow(want, 4, 7);
   expect("big.LITTLE with one CPU lacking cpufreq", 0, 7, want);

   fresh();
   {
      char root[1024];
      char *tail;
      snprintf(root, sizeof(root), "%s", sysfs_root);
      if ((tail = strstr(root, "/system/cpu")))
         *tail = '\0';
      rmtree(root);
   }
   /* Informational: what the public entry point says about this box
    * (its real sysfs is not the fixture, so this is not asserted). */
   {
      unsigned fast = 0, slow = 0;
      unsigned long allowed[RTHREADS_MASK_WORDS];
      memset(allowed, 0, sizeof(allowed));
      if (syscall(__NR_sched_getaffinity, 0, sizeof(allowed), allowed) > 0)
         printf("info this machine (fixture root, so unclassified): %s\n",
               rthreads_count_cores_masked(allowed, &fast, &slow) ? "ok" : "unknown");
   }
   printf("%s\n", fails ? "FAILED" : "PASSED");
   return fails ? 1 : 0;
}
