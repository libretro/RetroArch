/* A stand-in core for instance_load_test: state of its own, a thread,
 * thread-local storage and its own heap use. INSTANCE_CORE_ID tells two
 * builds of it apart. */
#include <stdlib.h>
#include <pthread.h>

static int counter;
static __thread int tls_value;

int instance_core_id(void) { return INSTANCE_CORE_ID; }
int instance_core_bump(void) { return ++counter; }

static void *worker(void *arg)
{
   int *out = (int*)malloc(sizeof(int));
   tls_value = *(int*)arg * 3;
   if (out)
      *out = tls_value + 1;
   return out;
}

/* a thread of the core's own: its result through the heap */
int instance_core_thread(int v)
{
   pthread_t t;
   void *res = NULL;
   int ret;
   if (pthread_create(&t, NULL, worker, &v))
      return -1;
   pthread_join(t, &res);
   ret = res ? *(int*)res : -1;
   free(res);
   return ret;
}
