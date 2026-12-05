# slock_t and scond_t through the shipping rthreads.c.
#
#   make check                 host build, run here (Linux; Windows with
#                              CC=x86_64-w64-mingw32-gcc EXE=.exe
#                              RUNNER=wine)
#   make PS2=1                 PS2 ELF with the ps2dev toolchain
#                              ($PS2SDK), run under Play!'s headless
#                              AutoTest as ps2_whole_file is
CORE_DIR := ../../..
LRC      := $(CORE_DIR)/libretro-common

SOURCES := ps2_slock_test.c \
           $(LRC)/rthreads/rthreads.c

ifeq ($(PS2),1)
   ifeq ($(strip $(PS2SDK)),)
      $(error PS2=1 needs PS2SDK set to the ps2sdk directory)
   endif
   TARGET  := ps2_slock_test.elf
   CC      := mips64r5900el-ps2-elf-gcc
   CFLAGS  += -D_EE -DPS2 -O2 -G0 -Wall -I$(LRC)/include \
              -I$(PS2SDK)/ee/include -I$(PS2SDK)/common/include
   LDFLAGS += -T$(PS2SDK)/ee/startup/linkfile -L$(PS2SDK)/ee/lib \
              -lpatches -lkernel
else
   TARGET  := ps2_slock_test$(EXE)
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

check: all
	$(RUNNER) ./$(TARGET)

clean:
	rm -f ps2_slock_test ps2_slock_test.exe ps2_slock_test.elf

.PHONY: all check clean
