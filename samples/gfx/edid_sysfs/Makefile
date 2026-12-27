# gfx/display_servers/edid_sysfs.h against a stand-in for /sys/class/drm.
#
# native:     make check
# mingw-w64:  make CC=x86_64-w64-mingw32-gcc check

include ../../sample_objdir.mk

CC       ?= gcc
TARGET   := edid_sysfs_test

REPO_ROOT := ../../..

SOURCES := edid_sysfs_test.c \
           $(REPO_ROOT)/libretro-common/compat/compat_strl.c

CFLAGS  += -std=gnu99 -Wall -Wextra -Werror -g1 -O0 \
           -I$(REPO_ROOT) \
           -I$(REPO_ROOT)/libretro-common/include

ifeq ($(findstring mingw,$(sample_machine)),)
   RUN     := ./$(TARGET)
else
   TARGET  := $(TARGET).exe
   RUN     := wine ./$(TARGET)
endif

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

check: $(TARGET)
	$(RUN)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET).exe $(OBJS)

.PHONY: all check clean
