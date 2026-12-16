/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#include <formats/rdvd_vm.h>

static unsigned failures, checks;
#define CHECK(c)                                                               \
   do                                                                          \
   {                                                                           \
      checks++;                                                                \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void control(void)
{
   static const uint8_t commands[][8] = {
       {0x30, 0x06, 0, 0, 0, 0x42, 0, 0}, {0x30, 0x02, 0, 0, 0, 1, 0, 0},
       {0x30, 0x06, 0, 1, 1, 0x83, 0, 0}, {0x30, 0x05, 0, 2, 0, 1, 0, 0},
       {0x30, 0x08, 0, 0, 2, 0x83, 0, 0}, {0x20, 0x01, 0, 0, 0, 0, 0, 0x10},
       {0x30, 0x03, 0, 0, 0, 2, 0, 0},    {0x30, 0x06, 0, 0, 0, 0, 0, 0},
       {0x30, 0x06, 0, 3, 0, 0xc0, 0, 0}, {0x30, 0x08, 0, 4, 7, 0xc0, 0, 0},
       {0x30, 0x01, 0, 0, 0, 0, 0, 0}};
   rdvd_vm_t vm;
   rdvd_vm_effect_t out;
   unsigned i;
   rdvd_vm_init(&vm, 1);
   for (i = 0; i < sizeof(commands) / sizeof(commands[0]); i++)
   {
      CHECK(rdvd_vm_execute(&vm, commands[i], 0, &out) == RDVD_VM_TRANSFER);
      if (i == 0)
         CHECK(out.kind == RDVD_VM_JUMP_SS && out.system_space == 1 &&
               out.menu == 2);
      if (i == 1)
         CHECK(out.kind == RDVD_VM_JUMP_TITLE && out.title == 1);
      if (i == 2)
         CHECK(out.kind == RDVD_VM_JUMP_SS && out.system_space == 2 &&
               out.title_set == 1 && out.title == 1 && out.menu == 3);
      if (i == 3)
         CHECK(out.kind == RDVD_VM_JUMP_VTS_PTT && out.title == 1 &&
               out.target == 2);
      if (i == 4)
         CHECK(out.kind == RDVD_VM_CALL_SS && out.system_space == 2 &&
               out.resume_cell == 2 && out.menu == 3);
      if (i == 5)
         CHECK(out.kind == RDVD_VM_LINK_SUB &&
               out.target == RDVD_VM_LINK_RESUME);
      if (i == 6)
         CHECK(out.kind == RDVD_VM_JUMP_VTS_TITLE && out.title == 2);
      if (i == 7)
         CHECK(out.kind == RDVD_VM_JUMP_SS && out.system_space == 0);
      if (i == 8)
         CHECK(out.kind == RDVD_VM_JUMP_SS && out.system_space == 3 &&
               out.target == 3);
      if (i == 9)
         CHECK(out.kind == RDVD_VM_CALL_SS && out.system_space == 3 &&
               out.target == 4 && out.resume_cell == 7);
      if (i == 10)
         CHECK(out.kind == RDVD_VM_EXIT);
   }
   {
      static const uint8_t pgc[] = {0x20, 4, 0, 0, 0, 0, 0x12, 0x34};
      static const uint8_t ptt[] = {0x20, 5, 0, 0, 0, 0, 0x0d, 0x23};
      static const uint8_t pg[] = {0x20, 6, 0, 0, 0, 0, 8, 7};
      static const uint8_t cell[] = {0x20, 7, 0, 0, 0, 0, 12, 200};
      CHECK(rdvd_vm_execute(&vm, pgc, 0, &out) == RDVD_VM_TRANSFER &&
            out.target == 0x1234 && !out.button);
      CHECK(rdvd_vm_execute(&vm, ptt, 0, &out) == RDVD_VM_TRANSFER &&
            out.target == 0x123 && out.button == 3 && vm.sprm[8] == 3072);
      CHECK(rdvd_vm_execute(&vm, pg, 0, &out) == RDVD_VM_TRANSFER &&
            out.target == 7 && out.button == 2);
      CHECK(rdvd_vm_execute(&vm, cell, 0, &out) == RDVD_VM_TRANSFER &&
            out.target == 200 && out.button == 3);
   }
   for (i = 0; i < 32; i++)
   {
      uint8_t c[8] = {0x20, 1, 0, 0, 0, 0, 4, 0};
      bool valid = i <= 16 && i != 4 && i != 8 && i != 14 && i != 15;
      c[7] = (uint8_t)i;
      CHECK((rdvd_vm_execute(&vm, c, 0, &out) != RDVD_VM_INVALID) == valid);
      if (valid)
         CHECK(vm.sprm[8] == 1024);
   }
}

static void arithmetic(void)
{
   static const uint16_t expected[12] = {10, 3, 3, 13, 7,  30,
                                         3,  1, 0, 2,  11, 9};
   rdvd_vm_t vm, other;
   rdvd_vm_effect_t out;
   unsigned op;
   for (op = 0; op < 12; op++)
   {
      uint8_t c[8] = {0x70, 0, 0, 2, 0, 3, 0, 0};
      rdvd_vm_init(&vm, 77);
      vm.gprm[2] = 10;
      vm.gprm[3] = 3;
      c[0] = (uint8_t)(0x70 | op);
      if (op == 2)
         c[0] = 0x62;
      CHECK(rdvd_vm_execute(&vm, c, 0, &out) == RDVD_VM_NEXT);
      if (op == 8)
         CHECK(vm.gprm[2] >= 1 && vm.gprm[2] <= 3);
      else
         CHECK(vm.gprm[2] == expected[op]);
      if (op == 2)
         CHECK(vm.gprm[3] == 10);
   }
   {
      static const uint8_t add[] = {0x73, 0, 0, 0, 0xff, 0xff, 0, 0};
      static const uint8_t mul[] = {0x75, 0, 0, 0, 0xff, 0xff, 0, 0};
      static const uint8_t sub[] = {0x74, 0, 0, 0, 0xff, 0xff, 0, 0};
      static const uint8_t div[] = {0x76, 0, 0, 0, 0, 0, 0, 0};
      static const uint8_t mod[] = {0x77, 0, 0, 0, 0, 0, 0, 0};
      static const uint8_t rnd[] = {0x78, 0, 0, 0, 0, 0, 0, 0};
      rdvd_vm_init(&vm, 1);
      vm.gprm[0] = 2;
      CHECK(rdvd_vm_execute(&vm, add, 0, &out) == RDVD_VM_NEXT &&
            vm.gprm[0] == 65535);
      CHECK(rdvd_vm_execute(&vm, mul, 0, &out) == RDVD_VM_NEXT &&
            vm.gprm[0] == 65535);
      CHECK(rdvd_vm_execute(&vm, sub, 0, &out) == RDVD_VM_NEXT &&
            vm.gprm[0] == 0);
      CHECK(rdvd_vm_execute(&vm, div, 0, &out) == RDVD_VM_NEXT &&
            vm.gprm[0] == 65535);
      CHECK(rdvd_vm_execute(&vm, mod, 0, &out) == RDVD_VM_NEXT &&
            vm.gprm[0] == 65535);
      CHECK(rdvd_vm_execute(&vm, rnd, 0, &out) == RDVD_VM_NEXT &&
            vm.gprm[0] == 1);
   }
   rdvd_vm_init(&vm, 123);
   rdvd_vm_init(&other, 123);
   for (op = 0; op < 1000; op++)
   {
      static const uint8_t rnd[] = {0x78, 0, 0, 0, 0x01, 0x17, 0, 0};
      CHECK(rdvd_vm_execute(&vm, rnd, 0, &out) == RDVD_VM_NEXT);
      CHECK(rdvd_vm_execute(&other, rnd, 0, &out) == RDVD_VM_NEXT);
      CHECK(vm.gprm[0] == other.gprm[0] && vm.gprm[0] >= 1 &&
            vm.gprm[0] <= 279);
   }
}

static void comparisons(void)
{
   static const bool expected[8] = {true, true,  true, false,
                                    true, false, true, false};
   rdvd_vm_t vm;
   rdvd_vm_effect_t out;
   unsigned op;
   rdvd_vm_init(&vm, 1);
   vm.gprm[1] = vm.gprm[2] = 6;
   for (op = 0; op < 8; op++)
   {
      uint8_t c[8] = {0, 1, 0, 1, 0, 6, 0, 3};
      c[1] = (uint8_t)(0x81 | (op << 4));
      CHECK(rdvd_vm_execute(&vm, c, 0, &out) ==
            (expected[op] ? RDVD_VM_GOTO : RDVD_VM_NEXT));
      c[1] = (uint8_t)(1 | (op << 4));
      c[5] = 2;
      CHECK(rdvd_vm_execute(&vm, c, 0, &out) ==
            (expected[op] ? RDVD_VM_GOTO : RDVD_VM_NEXT));
   }
   {
      static const uint8_t jump[] = {0x30, 0x22, 0, 0, 0, 1, 1, 2};
      static const uint8_t set[] = {0x71, 0xa0, 1, 3, 0x12, 0x34, 0, 6};
      CHECK(rdvd_vm_execute(&vm, jump, 0, &out) == RDVD_VM_TRANSFER);
      CHECK(rdvd_vm_execute(&vm, set, 0, &out) == RDVD_VM_NEXT &&
            vm.gprm[3] == 0x1234);
      vm.gprm[1] = 7;
      CHECK(rdvd_vm_execute(&vm, jump, 0, &out) == RDVD_VM_NEXT);
      CHECK(rdvd_vm_execute(&vm, set, 0, &out) == RDVD_VM_NEXT &&
            vm.gprm[3] == 0x1234);
   }
}

static void system_settings(void)
{
   static const uint8_t streams[] = {0x51, 0, 0, 0x83, 0xc2, 0x82, 0, 0};
   static const uint8_t streams_reg[] = {0x41, 0, 0, 0x84, 0x85, 0x86, 0, 0};
   static const uint8_t highlight[] = {0x56, 0, 0, 0, 0x1c, 0, 0, 0};
   static const uint8_t highlight_reg[] = {0x46, 0, 0, 0, 0, 7, 0, 0};
   static const uint8_t mix[] = {0x54, 0, 0, 0, 0x12, 0x34, 0, 0};
   static const uint8_t timer[] = {0x52, 0, 0, 3, 0, 7, 0, 0};
   static const uint8_t mode[] = {0x53, 0, 0, 5, 0, 0x82, 0, 0};
   static const uint8_t mode_false[] = {0x53, 0x20, 0, 9, 0, 0x83, 0, 1};
   static const uint8_t add_counter[] = {0x73, 0, 0, 2, 0, 1, 0, 0};
   static const uint8_t parental[] = {0, 3, 0, 0, 0, 0, 8, 2};
   rdvd_vm_t vm;
   rdvd_vm_effect_t out;
   uint16_t value;
   rdvd_vm_init(&vm, 1);
   CHECK(rdvd_vm_execute(&vm, streams, 0, &out) == RDVD_VM_NEXT &&
         vm.sprm[1] == 3 && vm.sprm[2] == 66 && vm.sprm[3] == 2);
   vm.gprm[4] = 2;
   vm.gprm[5] = 64;
   vm.gprm[6] = 1;
   CHECK(rdvd_vm_execute(&vm, streams_reg, 0, &out) == RDVD_VM_NEXT &&
         vm.sprm[1] == 2 && vm.sprm[2] == 64 && vm.sprm[3] == 1);
   CHECK(rdvd_vm_execute(&vm, highlight, 0, &out) == RDVD_VM_NEXT &&
         vm.sprm[8] == 7168);
   vm.gprm[7] = 2048;
   CHECK(rdvd_vm_execute(&vm, highlight_reg, 0, &out) == RDVD_VM_NEXT &&
         vm.sprm[8] == 2048);
   CHECK(rdvd_vm_execute(&vm, mix, 0, &out) == RDVD_VM_NEXT &&
         vm.sprm[11] == 0x1234);
   CHECK(rdvd_vm_execute(&vm, timer, 100, &out) == RDVD_VM_NEXT &&
         vm.sprm[10] == 7);
   CHECK(rdvd_vm_register(&vm, 0x89, 90100, &value) && value == 2);
   CHECK(rdvd_vm_register(&vm, 0x89, 360100, &value) && value == 0);
   CHECK(rdvd_vm_execute(&vm, mode, 1000, &out) == RDVD_VM_NEXT);
   CHECK(rdvd_vm_register(&vm, 2, 91000, &value) && value == 6);
   CHECK(rdvd_vm_execute(&vm, add_counter, 181000, &out) == RDVD_VM_NEXT);
   CHECK(rdvd_vm_register(&vm, 2, 271000, &value) && value == 9);
   vm.gprm[0] = 1;
   vm.gprm[1] = 2;
   vm.gprm[3] = 7;
   CHECK(rdvd_vm_execute(&vm, mode_false, 0, &out) == RDVD_VM_NEXT &&
         vm.gprm[3] == 7 && (vm.counter_mask & 8));
   CHECK(rdvd_vm_execute(&vm, parental, 0, &out) == RDVD_VM_GOTO &&
         out.line == 2 && vm.sprm[13] == 8);
   CHECK(!rdvd_vm_register(&vm, 16, 0, &value) && !value);
   CHECK(!rdvd_vm_register(&vm, 0x98, 0, &value));
   vm.gprm[2] = 65535;
   vm.counter_ticks[2] = 0;
   CHECK(rdvd_vm_register(&vm, 2, 90000, &value) && value == 0);
}

static void compound(void)
{
   static const uint8_t type4_self[] = {0x91, 0x21, 0, 5, 0, 1, 0, 2};
   static const uint8_t type4_swap[] = {0x82, 0x21, 0, 2, 0, 2, 0, 2};
   static const uint8_t type4_true[] = {0x93, 0xa2, 0, 5, 0, 7, 12, 2};
   static const uint8_t type4_false[] = {0x93, 0xa2, 0, 5, 0, 99, 12, 2};
   static const uint8_t type5_true[] = {0xb1, 0x23, 0, 9, 0, 1, 8, 13};
   static const uint8_t type6_false[] = {0xd1, 0x23, 0, 9, 0, 1, 8, 13};
   static const uint8_t type5_reg[] = {0xa3, 0xa2, 0, 1, 0, 5, 0, 2};
   static const uint8_t type6_reg_false[] = {0xc3, 0xa2, 0, 1, 0, 99, 0, 2};
   rdvd_vm_t vm;
   rdvd_vm_effect_t out;
   rdvd_vm_init(&vm, 1);
   vm.gprm[1] = 3;
   CHECK(rdvd_vm_execute(&vm, type4_self, 0, &out) == RDVD_VM_TRANSFER &&
         vm.gprm[1] == 5);
   vm.gprm[1] = 3;
   vm.gprm[2] = 5;
   CHECK(rdvd_vm_execute(&vm, type4_swap, 0, &out) == RDVD_VM_NEXT &&
         vm.gprm[1] == 5 && vm.gprm[2] == 3);
   vm.gprm[2] = 2;
   CHECK(rdvd_vm_execute(&vm, type4_true, 0, &out) == RDVD_VM_TRANSFER &&
         vm.gprm[2] == 7 && vm.sprm[8] == 3072 && out.target == 2);
   CHECK(rdvd_vm_execute(&vm, type4_false, 0, &out) == RDVD_VM_NEXT &&
         vm.gprm[2] == 12 && !out.kind);
   vm.gprm[0] = vm.gprm[1] = 4;
   CHECK(rdvd_vm_execute(&vm, type5_true, 0, &out) == RDVD_VM_TRANSFER &&
         vm.gprm[3] == 9 && out.target == 13);
   vm.gprm[1] = 5;
   vm.gprm[3] = 22;
   CHECK(rdvd_vm_execute(&vm, type5_true, 0, &out) == RDVD_VM_NEXT &&
         vm.gprm[3] == 22 && !out.kind);
   CHECK(rdvd_vm_execute(&vm, type6_false, 0, &out) == RDVD_VM_TRANSFER &&
         vm.gprm[3] == 22 && out.target == 13);
   vm.gprm[0] = 3;
   vm.gprm[1] = 5;
   vm.gprm[2] = 4;
   CHECK(rdvd_vm_execute(&vm, type5_reg, 0, &out) == RDVD_VM_TRANSFER &&
         vm.gprm[2] == 7);
   CHECK(rdvd_vm_execute(&vm, type6_reg_false, 0, &out) == RDVD_VM_TRANSFER &&
         vm.gprm[2] == 7);
}

static void bounded(void)
{
   static const uint8_t loop[][8] = {{0x73, 0, 0, 0, 0, 1, 0, 0},
                                     {0, 1, 0, 0, 0, 0, 0, 1}};
   static const uint8_t broken[][8] = {{0, 3, 0, 0, 0, 0, 3, 3}};
   static const uint8_t stop[][8] = {{0x56, 0, 0, 0, 8, 0, 0, 0},
                                     {0, 2, 0, 0, 0, 0, 0, 0}};
   rdvd_vm_t vm, saved;
   rdvd_vm_effect_t out;
   size_t pc = 0;
   rdvd_vm_init(&vm, 1);
   CHECK(rdvd_vm_run(&vm, &loop[0][0], 2, &pc, 5, 0, &out) == RDVD_VM_YIELD &&
         pc == 1 && vm.gprm[0] == 3);
   CHECK(rdvd_vm_run(&vm, &loop[0][0], 2, &pc, 3, 0, &out) == RDVD_VM_YIELD &&
         pc == 0 && vm.gprm[0] == 4);
   CHECK(rdvd_vm_run(&vm, &loop[0][0], 2, &pc, 0, 0, &out) == RDVD_VM_YIELD &&
         pc == 0);
   saved = vm;
   CHECK(rdvd_vm_run(&vm, &broken[0][0], 1, &pc, 1, 0, &out) ==
             RDVD_VM_INVALID &&
         pc == 0 && !memcmp(&saved, &vm, sizeof(vm)));
   CHECK(rdvd_vm_run(&vm, &stop[0][0], 2, &pc, 3, 0, &out) == RDVD_VM_BREAK &&
         pc == 2 && (out.changed & RDVD_VM_CHANGED_HIGHLIGHT));
   pc = 0;
   CHECK(rdvd_vm_run(&vm, NULL, 0, &pc, 2, 0, &out) == RDVD_VM_END);
}

static void invalid(void)
{
   static const uint8_t cases[][8] = {
       {0xe0, 0, 0, 0, 0, 0, 0, 0},    {0x7f, 0, 0, 0, 0, 1, 0, 0},
       {0x72, 0, 0, 0, 0, 1, 0, 0},    {0x61, 0, 0, 0, 0, 0x10, 0, 0},
       {0x62, 0, 0, 0, 0, 0x80, 0, 0}, {0x73, 0x21, 0, 0, 0, 1, 0, 2},
       {0x78, 1, 0, 0, 0, 6, 0, 4},    {0x53, 3, 0, 5, 0, 0x82, 0, 0},
       {0xb1, 0xa0, 0, 3, 0, 0, 0, 2}, {0, 0x21, 0, 0x10, 0, 0, 0, 1},
       {0x30, 2, 0, 0, 0, 0, 0, 0}};
   rdvd_vm_t vm, saved;
   rdvd_vm_effect_t out, empty;
   uint32_t random = 0x49b3f1u;
   unsigned i, j;
   memset(&empty, 0, sizeof(empty));
   rdvd_vm_init(&vm, 1);
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      saved = vm;
      CHECK(rdvd_vm_execute(&vm, cases[i], 0, &out) == RDVD_VM_INVALID);
      CHECK(!memcmp(&saved, &vm, sizeof(vm)) &&
            !memcmp(&out, &empty, sizeof(out)));
   }
   for (i = 0; i < 20000; i++)
   {
      uint8_t c[8];
      enum rdvd_vm_result result;
      for (j = 0; j < 8; j++)
      {
         random = random * 1664525u + 1013904223u;
         c[j] = (uint8_t)(random >> 24);
      }
      saved = vm;
      result = rdvd_vm_execute(&vm, c, (uint64_t)i * 9000, &out);
      if (result == RDVD_VM_INVALID)
         CHECK(!memcmp(&saved, &vm, sizeof(vm)) &&
               !memcmp(&out, &empty, sizeof(out)));
   }
}
int main(void)
{
   control();
   arithmetic();
   comparisons();
   system_settings();
   compound();
   bounded();
   invalid();
   printf("DVD VM: %u checks, %u failures\n", checks, failures);
   return failures ? 1 : 0;
}
