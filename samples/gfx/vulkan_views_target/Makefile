CC ?= cc
PYTHON ?= python3
BUILD_DIR ?= .build
REPO_ROOT := ../../..
TARGET := $(BUILD_DIR)/vulkan_views_target_test$(EXE)

CFLAGS += -Wall -Wextra -pedantic -std=c89 -D_GNU_SOURCE \
          -Werror=declaration-after-statement \
          -Werror=implicit-function-declaration -Wno-long-long \
          -I$(REPO_ROOT) -I$(REPO_ROOT)/libretro-common/include \
          -I$(REPO_ROOT)/gfx/include -I$(BUILD_DIR)
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif

# The headset's layout, which the draw asks for an inset's pixels.
OBJECTS := $(BUILD_DIR)/video_xr.o $(BUILD_DIR)/video_views.o \
           $(BUILD_DIR)/video_windows.o

all: $(TARGET)

$(BUILD_DIR)/driver_code.inc: extract.py $(REPO_ROOT)/gfx/drivers/vulkan.c $(REPO_ROOT)/gfx/video_views_draw.h $(REPO_ROOT)/gfx/video_driver.c $(REPO_ROOT)/gfx/video_windows.h
	@mkdir -p $(BUILD_DIR)
	$(PYTHON) extract.py $@

$(BUILD_DIR)/%.o: $(REPO_ROOT)/gfx/%.c
	@mkdir -p $(BUILD_DIR)
	$(CC) $(filter-out -Wextra,$(CFLAGS)) -c $< -o $@

$(TARGET): vulkan_views_target_test.c $(BUILD_DIR)/driver_code.inc $(OBJECTS)
	$(CC) $(CFLAGS) $< $(OBJECTS) -o $@ $(LDFLAGS) -lm

check: $(TARGET)
	$(RUNNER) $(TARGET)

clean:
	rm -f $(BUILD_DIR)/driver_code.inc $(OBJECTS) $(TARGET)

.PHONY: all check clean
