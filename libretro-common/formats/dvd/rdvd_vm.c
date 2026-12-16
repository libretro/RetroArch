/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/*
 * What it implements: DVD VM register operations, conditions, bounded command
 * execution and transfer effects.
 *
 * What it does not implement: disc I/O, navigation-session routing or audio/video
 * decoding; rdvd_nav.c applies the transfer effects.
 */
/* DVD VM wire facts: dvd.sourceforge.net/dvdinfo/vmi.html and sprm.html.
 * Instruction effects are planned before any register is changed. */
#include <string.h>
#include <formats/rdvd_vm.h>

typedef struct rdvd_vm_plan
{
   uint32_t random_state;
   uint16_t gvalue[2], svalue[3];
   unsigned greg[2], sreg[3], gn, sn, mode_reg;
   bool random_changed, mode_changed, counter;
} rdvd_vm_plan_t;

static unsigned rdvd_vm_word(const uint8_t *p)
{
   return ((unsigned)p[0] << 8) | p[1];
}

void rdvd_vm_init(rdvd_vm_t *vm, uint32_t seed)
{
   if (!vm)
      return;
   memset(vm, 0, sizeof(*vm));
   vm->random_state = seed ? seed : 0x6d2b79f5u;
   vm->sprm[1] = 15;
   vm->sprm[2] = 62;
   vm->sprm[3] = 1;
   vm->sprm[4] = vm->sprm[5] = vm->sprm[7] = 1;
   vm->sprm[8] = 1024;
   vm->sprm[13] = 15;
   vm->sprm[16] = vm->sprm[18] = 0xffff;
}

bool rdvd_vm_register(const rdvd_vm_t *vm, unsigned reg, uint64_t ticks,
                      uint16_t *value)
{
   if (!value)
      return false;
   *value = 0;
   if (!vm)
      return false;
   if (reg < 16)
   {
      uint64_t elapsed = ticks >= vm->counter_ticks[reg]
                             ? (ticks - vm->counter_ticks[reg]) / 90000
                             : 0;
      *value = vm->gprm[reg];
      if (vm->counter_mask & (1u << reg))
         *value = (uint16_t)(*value + (uint16_t)elapsed);
      return true;
   }
   if (reg < 0x80 || reg >= 0x98)
      return false;
   reg -= 0x80;
   *value = vm->sprm[reg];
   if (reg == 9)
   {
      uint64_t elapsed =
          ticks >= vm->timer_ticks ? (ticks - vm->timer_ticks) / 90000 : 0;
      *value = elapsed >= *value ? 0 : (uint16_t)(*value - elapsed);
   }
   return true;
}

static bool rdvd_vm_compare(unsigned op, uint16_t a, uint16_t b)
{
   switch (op)
   {
   case 0:
      return true;
   case 1:
      return (a & b) != 0;
   case 2:
      return a == b;
   case 3:
      return a != b;
   case 4:
      return a >= b;
   case 5:
      return a > b;
   case 6:
      return a <= b;
   case 7:
      return a < b;
   }
   return false;
}

static bool rdvd_vm_condition(const rdvd_vm_t *vm, unsigned op, unsigned lhs,
                              unsigned rhs, bool immediate, uint64_t ticks,
                              bool *pass)
{
   uint16_t a, b;
   *pass = true;
   if (!op)
      return true;
   if (!rdvd_vm_register(vm, lhs, ticks, &a))
      return false;
   b = (uint16_t)rhs;
   if (!immediate && !rdvd_vm_register(vm, rhs, ticks, &b))
      return false;
   *pass = rdvd_vm_compare(op, a, b);
   return true;
}

static bool rdvd_vm_set_plan(const rdvd_vm_t *vm, unsigned op, unsigned dest,
                             unsigned src, bool immediate, uint64_t ticks,
                             rdvd_vm_plan_t *plan, uint16_t *result)
{
   uint16_t a, b;
   uint32_t product;
   if (op > 11 || dest > 15)
      return false;
   rdvd_vm_register(vm, dest, ticks, &a);
   *result = a;
   if (!op)
      return true;
   b = (uint16_t)src;
   if (!immediate && !rdvd_vm_register(vm, src, ticks, &b))
      return false;
   if (op == 2 && (immediate || src > 15))
      return false;
   if (!immediate && src >= 0x80 && op >= 3 && op <= 8)
      return false;
   switch (op)
   {
   case 1:
      a = b;
      break;
   case 2:
      plan->greg[plan->gn] = src;
      plan->gvalue[plan->gn++] = a;
      a = b;
      break;
   case 3:
      product = (uint32_t)a + b;
      a = product > 65535 ? 65535 : (uint16_t)product;
      break;
   case 4:
      a = a < b ? 0 : (uint16_t)(a - b);
      break;
   case 5:
      product = (uint32_t)a * b;
      a = product > 65535 ? 65535 : (uint16_t)product;
      break;
   case 6:
      a = b ? (uint16_t)(a / b) : 65535;
      break;
   case 7:
      a = b ? (uint16_t)(a % b) : 65535;
      break;
   case 8:
      product = vm->random_state ? vm->random_state : 0x6d2b79f5u;
      product ^= product << 13;
      product ^= product >> 17;
      product ^= product << 5;
      plan->random_state = product;
      plan->random_changed = true;
      a = (uint16_t)(1 + (unsigned)(((uint64_t)product * b) >> 32));
      break;
   case 9:
      a = (uint16_t)(a & b);
      break;
   case 10:
      a = (uint16_t)(a | b);
      break;
   case 11:
      a = (uint16_t)(a ^ b);
      break;
   }
   plan->greg[plan->gn] = dest;
   plan->gvalue[plan->gn++] = a;
   *result = a;
   return true;
}

static bool rdvd_vm_link(unsigned op, const uint8_t *c,
                         rdvd_vm_effect_t *effect)
{
   unsigned target;
   if (!op)
      return true;
   if (op == 1)
   {
      target = c[7] & 31;
      if (target > 16 || target == 4 || target == 8 || target == 14 ||
          target == 15)
         return false;
      effect->kind = RDVD_VM_LINK_SUB;
      effect->target = target;
   }
   else if (op == 4)
   {
      effect->kind = RDVD_VM_LINK_PGC;
      effect->target = rdvd_vm_word(c + 6) & 32767;
      return effect->target != 0;
   }
   else if (op == 5)
   {
      effect->kind = RDVD_VM_LINK_PTT;
      effect->target = rdvd_vm_word(c + 6) & 1023;
      if (!effect->target)
         return false;
   }
   else if (op == 6 || op == 7)
   {
      effect->kind = op == 6 ? RDVD_VM_LINK_PROGRAM : RDVD_VM_LINK_CELL;
      effect->target = op == 6 ? c[7] & 127 : c[7];
      if (!effect->target)
         return false;
   }
   else
      return false;
   effect->button = c[6] >> 2;
   return effect->button <= 36;
}

static bool rdvd_vm_jump(unsigned op, const uint8_t *c,
                         rdvd_vm_effect_t *effect)
{
   if (!op)
      return true;
   if (op == 1)
      effect->kind = RDVD_VM_EXIT;
   else if (op == 2 || op == 3 || op == 5)
   {
      effect->kind = op == 2   ? RDVD_VM_JUMP_TITLE
                     : op == 3 ? RDVD_VM_JUMP_VTS_TITLE
                               : RDVD_VM_JUMP_VTS_PTT;
      effect->title = c[5] & 127;
      if (!effect->title || effect->title > 99)
         return false;
      if (op == 5)
      {
         effect->target = rdvd_vm_word(c + 2) & 1023;
         if (!effect->target)
            return false;
      }
   }
   else if (op == 6 || op == 8)
   {
      effect->kind = op == 6 ? RDVD_VM_JUMP_SS : RDVD_VM_CALL_SS;
      effect->system_space = c[5] >> 6;
      if (op == 8)
         effect->resume_cell = c[4];
      switch (effect->system_space)
      {
      case RDVD_VM_SS_FIRST_PLAY:
         break;
      case RDVD_VM_SS_VMGM_MENU:
         effect->menu = c[5] & 15;
         if (effect->menu != 2)
            return false;
         break;
      case RDVD_VM_SS_VTS_MENU:
         effect->menu = c[5] & 15;
         if (effect->menu < 3 || effect->menu > 7)
            return false;
         if (op == 6)
         {
            effect->title = c[3];
            effect->title_set = c[4];
               if (effect->title_set > 99 ||
                effect->title > 99)
               return false;
         }
         break;
      case RDVD_VM_SS_VMGM_PGC:
         effect->target = rdvd_vm_word(c + 2) & 32767;
         if (!effect->target)
            return false;
         break;
      }
   }
   else
      return false;
   return true;
}

static bool rdvd_vm_system_plan(const rdvd_vm_t *vm, unsigned op,
                                bool immediate, const uint8_t *c,
                                uint64_t ticks, rdvd_vm_plan_t *plan,
                                rdvd_vm_effect_t *effect)
{
   unsigned i, src;
   uint16_t value;
   if (!op)
      return true;
   if (op == 1)
   {
      for (i = 1; i <= 3; i++)
      {
         if (!(c[i + 2] & 128))
            continue;
         value = c[i + 2] & 127;
         if (!immediate && !rdvd_vm_register(vm, c[i + 2] & 15, ticks, &value))
            return false;
         plan->sreg[plan->sn] = i;
         plan->svalue[plan->sn++] = value;
      }
      effect->changed |= RDVD_VM_CHANGED_STREAMS;
      return true;
   }
   if (op == 2 || op == 3)
   {
      src = immediate ? rdvd_vm_word(c + 2) : c[3];
      value = (uint16_t)src;
      if (!immediate && !rdvd_vm_register(vm, src, ticks, &value))
         return false;
      if (op == 2)
      {
         plan->sreg[0] = 9;
         plan->svalue[0] = value;
         plan->sreg[1] = 10;
         plan->svalue[1] = (uint16_t)(rdvd_vm_word(c + 4) & 32767);
         plan->sn = 2;
         effect->changed |= RDVD_VM_CHANGED_TIMER;
      }
      else
      {
         plan->mode_changed = true;
         plan->mode_reg = c[5] & 15;
         plan->counter = (c[5] & 128) != 0;
         plan->greg[0] = plan->mode_reg;
         plan->gvalue[0] = value;
         plan->gn = 1;
      }
      return true;
   }
   if (op != 4 && op != 6)
      return false;
   src = immediate ? rdvd_vm_word(c + 4) : c[5] & 15;
   value = (uint16_t)src;
   if (!immediate && !rdvd_vm_register(vm, src, ticks, &value))
      return false;
   plan->sreg[0] = op == 4 ? 11 : 8;
   plan->svalue[0] = value;
   plan->sn = 1;
   effect->changed |= op == 4 ? RDVD_VM_CHANGED_MIX : RDVD_VM_CHANGED_HIGHLIGHT;
   return true;
}

static void rdvd_vm_commit(rdvd_vm_t *vm, const rdvd_vm_plan_t *plan,
                           uint64_t ticks)
{
   unsigned i;
   for (i = 0; i < plan->gn; i++)
   {
      vm->gprm[plan->greg[i]] = plan->gvalue[i];
      vm->counter_ticks[plan->greg[i]] = ticks;
   }
   for (i = 0; i < plan->sn; i++)
   {
      vm->sprm[plan->sreg[i]] = plan->svalue[i];
      if (plan->sreg[i] == 9)
         vm->timer_ticks = ticks;
   }
   if (plan->mode_changed)
   {
      uint16_t mask = (uint16_t)(1u << plan->mode_reg);
      vm->counter_mask = (uint16_t)(vm->counter_mask & ~mask);
      if (plan->counter)
         vm->counter_mask = (uint16_t)(vm->counter_mask | mask);
   }
   if (plan->random_changed)
      vm->random_state = plan->random_state;
}

enum rdvd_vm_result rdvd_vm_execute(rdvd_vm_t *vm, const uint8_t command[8],
                                    uint64_t ticks, rdvd_vm_effect_t *effect)
{
   rdvd_vm_plan_t plan;
   rdvd_vm_effect_t out;
   enum rdvd_vm_result result = RDVD_VM_NEXT;
   unsigned group, op, compare, sub, src, dest;
   bool immediate, direct_compare, pass = true;
   uint16_t assigned = 0, compared = 0;
   if (!effect)
      return RDVD_VM_INVALID;
   memset(effect, 0, sizeof(*effect));
   if (!vm || !command)
      return RDVD_VM_INVALID;
   memset(&plan, 0, sizeof(plan));
   memset(&out, 0, sizeof(out));
   group = command[0] >> 5;
   op = command[0] & 15;
   immediate = (command[0] & 16) != 0;
   compare = (command[1] >> 4) & 7;
   direct_compare = (command[1] & 128) != 0;
   sub = command[1] & 15;
   if (group == 0 || (group == 1 && !immediate))
   {
      if (!rdvd_vm_condition(vm, compare, command[3],
                             direct_compare ? rdvd_vm_word(command + 4)
                                            : command[5],
                             direct_compare, ticks, &pass))
         return RDVD_VM_INVALID;
      if (group == 0)
      {
         if (sub > 3 || ((sub == 1 || sub == 3) && !command[7]))
            return RDVD_VM_INVALID;
         if (sub == 1 || sub == 3)
         {
            out.line = command[7];
            result = RDVD_VM_GOTO;
         }
         if (sub == 2)
            result = RDVD_VM_BREAK;
         if (sub == 3)
         {
            plan.sreg[0] = 13;
            plan.svalue[0] = command[6] & 15;
            plan.sn = 1;
            out.changed |= RDVD_VM_CHANGED_PARENTAL;
         }
      }
      else if (!rdvd_vm_link(sub, command, &out))
         return RDVD_VM_INVALID;
   }
   else if (group == 1 || group == 2)
   {
      if (!rdvd_vm_condition(vm, compare, command[6], command[7], false, ticks,
                             &pass))
         return RDVD_VM_INVALID;
      if (group == 1)
      {
         if (!rdvd_vm_jump(sub, command, &out))
            return RDVD_VM_INVALID;
      }
      else if ((compare && sub) ||
               !rdvd_vm_system_plan(vm, op, immediate, command, ticks, &plan,
                                    &out) ||
               !rdvd_vm_link(sub, command, &out))
         return RDVD_VM_INVALID;
   }
   else if (group == 3)
   {
      if ((compare && sub) ||
          !rdvd_vm_condition(vm, compare, command[2],
                             direct_compare ? rdvd_vm_word(command + 6)
                                            : command[7],
                             direct_compare, ticks, &pass))
         return RDVD_VM_INVALID;
      if (!rdvd_vm_set_plan(vm, op, command[3] & 15,
                            immediate ? rdvd_vm_word(command + 4) : command[5],
                            immediate, ticks, &plan, &assigned) ||
          !rdvd_vm_link(sub, command, &out))
         return RDVD_VM_INVALID;
   }
   else if (group >= 4 && group <= 6)
   {
      dest = sub;
      src = immediate ? rdvd_vm_word(command + 2) : command[group == 4 ? 3 : 2];
      if (!rdvd_vm_set_plan(vm, op, dest, src, immediate, ticks, &plan,
                            &assigned) ||
          !rdvd_vm_link(1, command, &out))
         return RDVD_VM_INVALID;
      if (group == 4)
      {
         compared = (uint16_t)rdvd_vm_word(command + 4);
         if (compare && !direct_compare &&
             !rdvd_vm_register(vm, command[5], ticks, &compared))
            return RDVD_VM_INVALID;
         if (compare && !direct_compare && command[5] < 16)
         {
            unsigned i;
            for (i = 0; i < plan.gn; i++)
               if (plan.greg[i] == command[5])
                  compared = plan.gvalue[i];
         }
         pass = rdvd_vm_compare(compare, assigned, compared);
      }
      else
      {
         if (immediate && direct_compare)
            return RDVD_VM_INVALID;
         if (!rdvd_vm_condition(vm, compare, command[immediate ? 4 : 3],
                                direct_compare ? rdvd_vm_word(command + 4)
                                               : command[5],
                                direct_compare, ticks, &pass))
            return RDVD_VM_INVALID;
      }
      if (!pass)
      {
         if (group == 5 || group == 6)
            memset(&plan, 0, sizeof(plan));
         if (group == 4 || group == 5)
            memset(&out, 0, sizeof(out));
      }
      pass = true;
   }
   else
      return RDVD_VM_INVALID;
   if (!pass)
   {
      /* DVD players apply SetGPRMMD's mode bit even when its value
       * assignment is conditional and the comparison is false. */
      if (group == 2 && op == 3)
      {
         plan.gn = plan.sn = 0;
         rdvd_vm_commit(vm, &plan, ticks);
      }
      return RDVD_VM_NEXT;
   }
   if (out.button)
   {
      /* At most SetSTN's three SPRMs precede a Link. Highlight is a
       * distinct final effect so that the write plan stays bounded. */
      out.changed |= RDVD_VM_CHANGED_HIGHLIGHT;
   }
   rdvd_vm_commit(vm, &plan, ticks);
   if (out.button)
      vm->sprm[8] = (uint16_t)(out.button << 10);
   *effect = out;
   if (out.kind != RDVD_VM_EFFECT_NONE &&
       (out.kind != RDVD_VM_LINK_SUB || out.target))
      return RDVD_VM_TRANSFER;
   return result;
}

enum rdvd_vm_result rdvd_vm_run(rdvd_vm_t *vm, const uint8_t *commands,
                                size_t count, size_t *pc, unsigned budget,
                                uint64_t ticks, rdvd_vm_effect_t *effect)
{
   unsigned changed = 0;
   if (!effect)
      return RDVD_VM_INVALID;
   memset(effect, 0, sizeof(*effect));
   if (!vm || !pc || (!commands && count) || count > 128 || *pc > count)
      return RDVD_VM_INVALID;
   while (*pc < count && budget--)
   {
      const uint8_t *c = commands + *pc * 8;
      enum rdvd_vm_result result;
      if ((c[0] >> 5) == 0 && ((c[1] & 15) == 1 || (c[1] & 15) == 3) &&
          (!c[7] || c[7] > count))
         return RDVD_VM_INVALID;
      result = rdvd_vm_execute(vm, c, ticks, effect);
      if (result == RDVD_VM_INVALID)
         return result;
      changed |= effect->changed;
      effect->changed = changed;
      if (result == RDVD_VM_GOTO)
         *pc = effect->line - 1;
      else
         ++*pc;
      if (result == RDVD_VM_TRANSFER || result == RDVD_VM_BREAK)
         return result;
   }
   effect->changed = changed;
   return *pc == count ? RDVD_VM_END : RDVD_VM_YIELD;
}
