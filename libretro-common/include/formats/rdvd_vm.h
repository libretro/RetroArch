/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_VM_H
#define LIBRETRO_RDVD_VM_H
#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS

typedef struct rdvd_vm
{
   uint64_t counter_ticks[16], timer_ticks;
   uint32_t random_state;
   uint16_t gprm[16], sprm[24], counter_mask;
} rdvd_vm_t;

enum rdvd_vm_result
{
   RDVD_VM_INVALID = -1,
   RDVD_VM_NEXT = 0,
   RDVD_VM_GOTO,
   RDVD_VM_BREAK,
   RDVD_VM_TRANSFER,
   RDVD_VM_END,
   RDVD_VM_YIELD
};
enum rdvd_vm_effect_kind
{
   RDVD_VM_EFFECT_NONE = 0,
   RDVD_VM_EXIT,
   RDVD_VM_LINK_SUB,
   RDVD_VM_LINK_PGC,
   RDVD_VM_LINK_PTT,
   RDVD_VM_LINK_PROGRAM,
   RDVD_VM_LINK_CELL,
   RDVD_VM_JUMP_TITLE,
   RDVD_VM_JUMP_VTS_TITLE,
   RDVD_VM_JUMP_VTS_PTT,
   RDVD_VM_JUMP_SS,
   RDVD_VM_CALL_SS
};
enum rdvd_vm_system_space
{
   RDVD_VM_SS_FIRST_PLAY = 0,
   RDVD_VM_SS_VMGM_MENU,
   RDVD_VM_SS_VTS_MENU,
   RDVD_VM_SS_VMGM_PGC
};
enum rdvd_vm_link_subset
{
   RDVD_VM_LINK_NONE = 0,
   RDVD_VM_LINK_TOP_CELL = 1,
   RDVD_VM_LINK_NEXT_CELL = 2,
   RDVD_VM_LINK_PREV_CELL = 3,
   RDVD_VM_LINK_TOP_PROGRAM = 5,
   RDVD_VM_LINK_NEXT_PROGRAM = 6,
   RDVD_VM_LINK_PREV_PROGRAM = 7,
   RDVD_VM_LINK_TOP_PGC = 9,
   RDVD_VM_LINK_NEXT_PGC = 10,
   RDVD_VM_LINK_PREV_PGC = 11,
   RDVD_VM_LINK_UP_PGC = 12,
   RDVD_VM_LINK_TAIL_PGC = 13,
   RDVD_VM_LINK_RESUME = 16
};
#define RDVD_VM_CHANGED_STREAMS 1u
#define RDVD_VM_CHANGED_TIMER 2u
#define RDVD_VM_CHANGED_HIGHLIGHT 4u
#define RDVD_VM_CHANGED_PARENTAL 8u
#define RDVD_VM_CHANGED_MIX 16u

typedef struct rdvd_vm_effect
{
   enum rdvd_vm_effect_kind kind;
   unsigned target, title, title_set, menu, system_space;
   unsigned button, resume_cell, line, changed;
} rdvd_vm_effect_t;

/* No allocation, I/O or clock reads. One owner supplies monotonic 90-kHz
 * session ticks, independent of stream PTS/discontinuities. SPRMs describing
 * player capabilities/location may be set directly by the owning session. */
void rdvd_vm_init(rdvd_vm_t *vm, uint32_t seed);
/* Register IDs: GPRM 0..15 and SPRM 0x80..0x97. Counter reads are lazy;
 * SPRM9 counts down from its last SetNVTMR. Failure clears value. */
bool rdvd_vm_register(const rdvd_vm_t *vm, unsigned reg, uint64_t ticks,
                      uint16_t *value);
/* Executes one borrowed eight-byte instruction. Invalid instructions leave
 * vm unchanged and clear effect. Transfers only describe their destination:
 * domain legality, resume state, routing and parental policy are caller work.
 * Goto line numbers are one-based; no list length is assumed here. */
enum rdvd_vm_result rdvd_vm_execute(rdvd_vm_t *vm, const uint8_t command[8],
                                    uint64_t ticks, rdvd_vm_effect_t *effect);
/* Runs at most budget instructions from a borrowed immutable list of at most
 * 128 commands. pc is zero-based and resumable after YIELD. Goto destinations
 * are validated against count before mutation. On TRANSFER/BREAK pc advances;
 * INVALID leaves pc at the failing instruction. effect.changed accumulates
 * system changes during this call. No navigation/VM busy-loop is unbounded. */
enum rdvd_vm_result rdvd_vm_run(rdvd_vm_t *vm, const uint8_t *commands,
                                size_t count, size_t *pc, unsigned budget,
                                uint64_t ticks, rdvd_vm_effect_t *effect);
RETRO_END_DECLS
#endif
