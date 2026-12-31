include ../../sample_objdir.mk

CC ?= cc
PYTHON ?= python3
BUILD_DIR ?= .build
REPO_ROOT := ../../..
LIBRETRO_COMM_DIR := $(REPO_ROOT)/libretro-common
TARGET := $(BUILD_DIR)/upscaler_views_test$(EXE)

SOURCES := upscaler_views_test.c \
           $(REPO_ROOT)/gfx/video_views.c

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

CFLAGS += -Wall -Wextra -pedantic -std=c89 -Werror=declaration-after-statement \
          -Werror=implicit-function-declaration -Wno-long-long \
          -g1 -O1 \
          -I$(REPO_ROOT) -I$(LIBRETRO_COMM_DIR)/include -I$(BUILD_DIR)
LDLIBS += -lm

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

$(BUILD_DIR)/driver_code.inc: extract.py $(REPO_ROOT)/gfx/drivers/vulkan.c $(REPO_ROOT)/gfx/drivers/d3d12.c \
		$(REPO_ROOT)/gfx/common/dxgi_common.c
	@mkdir -p $(BUILD_DIR)
	$(PYTHON) extract.py $@

upscaler_views_test.o: upscaler_views_test.c $(BUILD_DIR)/driver_code.inc
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	@mkdir -p $(@D)
	$(CC) -o $@ $(OBJS) $(LDFLAGS) $(LDLIBS)

check: $(TARGET)
	$(RUNNER) $(TARGET)

clean:
	rm -rf $(BUILD_DIR) $(SAMPLE_OBJDIR) upscaler_views_test.o

.PHONY: all check clean
