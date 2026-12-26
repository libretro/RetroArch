include ../../sample_objdir.mk

TARGET := rslc_air_test
TARGET_TEST := rslc_air_ext_test

LIBRETRO_COMM_DIR := ../../..

SOURCES := \
	rslc_air_test.c \
	$(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_front.c \
	$(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_ir.c \
	$(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_emit.c \
	$(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_air.c \
	$(LIBRETRO_COMM_DIR)/hash/lrc_hash.c

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

# The compiler is C89 everywhere it ships; the test is held to the
# same flags so a C99-ism cannot hide in it. -O2 lets the bounds
# checker see the fixed-size block arrays of the default build.
CFLAGS  += -Wall -Wextra -pedantic -std=c89 -Wno-long-long -Wno-overlength-strings -D_GNU_SOURCE \
	-Werror=implicit-function-declaration -g1 -O2 -Werror=array-bounds -DRSLC_AIR \
	-I$(LIBRETRO_COMM_DIR)/include -I$(LIBRETRO_COMM_DIR)/gfx/shaders

# Constant folding of the GLSL math builtins runs on libm.
LDLIBS  += -lm

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET) $(TARGET_TEST)

# every object sees both headers, so a layout change rebuilds all of them
$(OBJS): $(LIBRETRO_COMM_DIR)/include/gfx/shaders/rslc.h $(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_share.h

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

# An emulator's stages (RSLC_EXTENDED), of the same sources built that way
$(TARGET_TEST): rslc_air_ext_test.c $(filter-out rslc_air_test.c,$(SOURCES)) $(LIBRETRO_COMM_DIR)/include/gfx/shaders/rslc.h $(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_share.h
	$(CC) $(CFLAGS) -DRSLC_EXTENDED -DRSLC_NO_DXBC -o $@ $(filter %.c,$^) $(LDFLAGS) $(LDLIBS)

check: $(TARGET) $(TARGET_TEST)
	./$(TARGET)
	./$(TARGET_TEST)

# Every stage through LLVM's own reader and verifier, where there is one
OPT ?= $(firstword $(shell command -v opt opt-20 opt-19 opt-18 opt-17 opt-16 opt-15 2>/dev/null))
check-llvm: $(TARGET) $(TARGET_TEST)
	@mkdir -p $(SAMPLE_OBJDIR)/stages $(SAMPLE_OBJDIR)/ext
	./$(TARGET) $(SAMPLE_OBJDIR)/stages
	./$(TARGET_TEST) $(SAMPLE_OBJDIR)/ext
	@if test -z "$(OPT)"; then echo "SKIP: needs LLVM's opt"; else \
		python3 verify.py $(OPT) $(SAMPLE_OBJDIR)/stages/*.metallib $(SAMPLE_OBJDIR)/ext/*.metallib; \
	fi

# On a Mac: Metal loads each, and draws what it draws from the source
check-native: $(TARGET) $(TARGET_TEST)
	@mkdir -p $(SAMPLE_OBJDIR)/stages $(SAMPLE_OBJDIR)/ext
	./$(TARGET) $(SAMPLE_OBJDIR)/stages
	./$(TARGET_TEST) $(SAMPLE_OBJDIR)/ext
	$(CC) -fobjc-arc -Wall -Wextra -o $(SAMPLE_OBJDIR)/air_native air_native.m -framework Foundation -framework Metal
	$(SAMPLE_OBJDIR)/air_native $(SAMPLE_OBJDIR)/stages || { \
		for f in $(SAMPLE_OBJDIR)/stages/*.metal; do echo "== $$f, as Apple's compiler has it"; \
			xcrun metal -std=macos-metal2.0 -S -emit-llvm -o - $$f || break; done; exit 1; }
	$(SAMPLE_OBJDIR)/air_native $(SAMPLE_OBJDIR)/ext ext || { \
		for f in $(SAMPLE_OBJDIR)/ext/*.metal; do echo "== $$f, as Apple's compiler has it"; \
			xcrun metal -std=macos-metal2.3 -S -emit-llvm -o - $$f || break; done; exit 1; }

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET_TEST) $(OBJS)

# How long Metal takes from a pass's bytes to its pipeline, both ways
time-native: $(TARGET)
	@mkdir -p $(SAMPLE_OBJDIR)/time
	./$(TARGET) --time $(SAMPLE_OBJDIR)/time
	$(CC) -O2 -fobjc-arc -Wall -Wextra -o $(SAMPLE_OBJDIR)/air_native air_native.m -framework Foundation -framework Metal
	$(SAMPLE_OBJDIR)/air_native $(SAMPLE_OBJDIR)/time time

.PHONY: all check check-llvm check-native time-native clean
