include ../../sample_objdir.mk

compiler     := gcc
TARGET       := upmix_test

CORE_DIR = ../../..
LIBRETRO_COMM_DIR = $(CORE_DIR)/libretro-common
INCDIRS := -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR)

CC      := $(compiler)
flags   += -std=gnu99

SOURCES_C := \
	upmix_test.c \
	$(CORE_DIR)/audio/audio_upmix.c

CFLAGS += -Wall $(INCDIRS) -D_GNU_SOURCE
LDFLAGS += -lm

ifneq ($(SAN),)
   SANITIZER := $(SAN)
endif
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1 $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

OBJS := $(call sample_objs,$(SOURCES_C:.c=.o))

all: $(TARGET)

%.o: %.c
	$(CC) $(INCDIRS) $(CFLAGS) $(flags) -c -o$@ $<

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(INCDIRS) $(CFLAGS) $(flags) -c -o$@ $<

$(TARGET): $(OBJS)
	$(CC) -o$@ $(OBJS) $(LDFLAGS)

check: $(TARGET)
	./$(TARGET)

# The vector arms under qemu: NEON on aarch64 and armv7, AltiVec on a
# G4. Static, so no target sysroot is needed beyond the cross compiler.
CROSS_SRC := upmix_test.c $(CORE_DIR)/audio/audio_upmix.c
CROSS_FLAGS := -O2 -static $(INCDIRS) -Wall -D_GNU_SOURCE $(flags)

check-aarch64:
	aarch64-linux-gnu-gcc $(CROSS_FLAGS) -o $(TARGET)_aarch64 $(CROSS_SRC) -lm
	qemu-aarch64-static ./$(TARGET)_aarch64

check-armhf:
	arm-linux-gnueabihf-gcc $(CROSS_FLAGS) -mfpu=neon -mfloat-abi=hard -o $(TARGET)_armhf $(CROSS_SRC) -lm
	qemu-arm-static ./$(TARGET)_armhf

check-ppc:
	powerpc-linux-gnu-gcc $(CROSS_FLAGS) -maltivec -o $(TARGET)_ppc $(CROSS_SRC) -lm
	qemu-ppc-static -cpu g4 ./$(TARGET)_ppc

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET)_aarch64 $(TARGET)_armhf $(TARGET)_ppc
	rm -f $(OBJS)
	rm -f $(TARGET)

.PHONY: clean all check check-aarch64 check-armhf check-ppc
