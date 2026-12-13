# slock_t and scond_t through the shipping rthreads.c.
#
#   make check                 host build, run here (Linux; Windows with
#                              CC=x86_64-w64-mingw32-gcc EXE=.exe
#                              RUNNER=wine)
#   make PS2=1                 PS2 ELF with the ps2dev toolchain
#                              ($PS2SDK), run under Play!'s headless
#                              AutoTest as ps2_whole_file is
#   make PSP=1                 PSP ELF with the pspdev toolchain
#                              ($PSPDEV), run under PPSSPPHeadless
CORE_DIR := ../../..
LRC      := $(CORE_DIR)/libretro-common

SOURCES := slock_runtime_test.c \
           $(LRC)/rthreads/rthreads.c

ifeq ($(PS2),1)
   ifeq ($(strip $(PS2SDK)),)
      $(error PS2=1 needs PS2SDK set to the ps2sdk directory)
   endif
   TARGET  := slock_runtime_test.elf
   CC      := mips64r5900el-ps2-elf-gcc
   CFLAGS  += -D_EE -DPS2 -O2 -G0 -Wall -I$(LRC)/include \
              -I$(PS2SDK)/ee/include -I$(PS2SDK)/common/include
   LDFLAGS += -T$(PS2SDK)/ee/startup/linkfile -L$(PS2SDK)/ee/lib \
              -lpatches -lkernel
else ifeq ($(PSP),1)
   ifeq ($(strip $(PSPDEV)),)
      $(error PSP=1 needs PSPDEV set to the pspdev directory)
   endif
   TARGET  := slock_runtime_test.elf
   CC      := psp-gcc
   FIXUP   := psp-fixup-imports
   CFLAGS  += -DPSP -D_PSP_FW_VERSION=600 -O2 -G0 -Wall -I$(LRC)/include \
              -I$(PSPDEV)/psp/sdk/include
   LDFLAGS += -L$(PSPDEV)/psp/sdk/lib -L$(PSPDEV)/psp/lib \
              -Wl,-zmax-page-size=128
else
   TARGET  := slock_runtime_test$(EXE)
   CFLAGS  += -std=gnu89 -Wall -g1 -O1 -I$(LRC)/include
   LDFLAGS += -lpthread
   ifneq ($(SANITIZER),)
      CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
      LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
   endif
endif

all: $(TARGET)

$(TARGET): $(SOURCES)
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDFLAGS)
ifneq ($(FIXUP),)
	$(FIXUP) $@
endif

check: all
	$(RUNNER) ./$(TARGET)

clean:
	rm -f slock_runtime_test slock_runtime_test.exe slock_runtime_test.elf

.PHONY: all check clean
