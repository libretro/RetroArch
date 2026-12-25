include ../../sample_objdir.mk

# Every pass of a shader collection drawn by Metal as rslc's binary and
# from source, and the two pictures compared.  passes.c writes the passes
# and runs anywhere; draw.m draws them and needs a Mac:
#
#   make check SHADERS=../../../../slang-shaders          the passes
#   make check-native SHADERS=../../../../slang-shaders   and the pictures

TARGET := passes

REPO_ROOT         := ../../..
LIBRETRO_COMM_DIR := $(REPO_ROOT)/libretro-common
SHADERS           ?= $(REPO_ROOT)/../slang-shaders
PASSES            := $(SAMPLE_OBJDIR)/passes

SOURCES := passes.c \
           $(REPO_ROOT)/gfx/drivers_shader/glslang_util.c \
           $(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_front.c \
           $(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_ir.c \
           $(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_emit.c \
           $(LIBRETRO_COMM_DIR)/gfx/shaders/rslc_air.c \
           $(LIBRETRO_COMM_DIR)/hash/lrc_hash.c \
           $(LIBRETRO_COMM_DIR)/file/file_path.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
           $(LIBRETRO_COMM_DIR)/string/stdstring.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
           $(LIBRETRO_COMM_DIR)/time/rtime.c

CFLAGS += -Wall -O2 -g1 -D_GNU_SOURCE -DRARCH_INTERNAL -DHAVE_SLANG \
          -DHAVE_RSLC -DRSLC_AIR -I$(REPO_ROOT) -I$(LIBRETRO_COMM_DIR)/include \
          -I$(LIBRETRO_COMM_DIR)/gfx/shaders
OWN_CFLAGS := -std=c89 -pedantic -Wextra -Wno-long-long \
              -Werror=declaration-after-statement \
              -Werror=implicit-function-declaration

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

# file_path.c asks the bundle where it is
ifeq ($(shell uname -s),Darwin)
   LDFLAGS += -framework CoreFoundation
endif

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) -lm

%.o: %.c
	$(CC) $(CFLAGS) $(OWN_CFLAGS) -c -o $@ $<

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

check: $(TARGET)
	@test -d "$(SHADERS)" || { echo "SHADERS=$(SHADERS): no such directory"; exit 1; }
	rm -rf $(PASSES)
	@mkdir -p $(PASSES)
	find "$(SHADERS)" -name '*.slang' | LC_ALL=C sort | ./$(TARGET) $(PASSES)

check-native: check
	$(CC) -O2 -fobjc-arc -Wall -Wextra -o $(SAMPLE_OBJDIR)/draw draw.m -framework Foundation -framework Metal -framework CoreGraphics
	$(SAMPLE_OBJDIR)/draw $(PASSES)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(OBJS) $(TARGET) $(TARGET).exe

.PHONY: all check check-native clean
