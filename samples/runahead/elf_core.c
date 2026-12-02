/* A stand-in core the ELF reader reads and nothing loads. Built twice:
 * with HARNESS_UNIQUE it defines one GNU-unique object, as a C++ core's
 * inline statics and template members are unless built with
 * -fno-gnu-unique. ELF only: elsewhere both builds are plain. */
#if defined(HARNESS_UNIQUE) && defined(__ELF__)
__asm__(".pushsection .data\n"
      ".globl harness_unique\n"
      ".type harness_unique, @gnu_unique_object\n"
      ".size harness_unique, 4\n"
      "harness_unique:\n"
      ".long 1\n"
      ".popsection\n");
#endif

int harness_core_id(void) { return 1; }
