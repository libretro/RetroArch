#ifndef STATE_REWIND_PREEMPT_HISTORY_TEST_H
#define STATE_REWIND_PREEMPT_HISTORY_TEST_H

typedef struct
{
   struct state_manager_rewind_state rewind_st;
   preempt_t *preempt_data;
} rewind_test_runloop_t;

static struct { void (*release)(void); } serialization_interface;
static unsigned fallback_saves;
static bool serialization_save(void *data, size_t size, bool *owned);

#endif
