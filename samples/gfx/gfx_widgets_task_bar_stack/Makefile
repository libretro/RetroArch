include ../../sample_objdir.mk

TARGET := gfx_widgets_task_bar_stack_test

# Path back to the repo root from this sample dir.  Links the real
# gfx/gfx_widgets.c; the point is to put it under the sanitizers, so a
# mirror would prove nothing.
REPO_ROOT         := ../../..
LIBRETRO_COMM_DIR := $(REPO_ROOT)/libretro-common

# Link the real widget and task snapshot implementations; remaining
# frontend dependencies are supplied by stubs_retroarch.c.
SOURCES := gfx_widgets_task_bar_stack_test.c \
           stubs_retroarch.c \
           $(REPO_ROOT)/gfx/gfx_widgets.c \
           $(REPO_ROOT)/gfx/widgets/gfx_widget_generic_message.c \
           $(REPO_ROOT)/gfx/widgets/gfx_widget_libretro_message.c \
           $(REPO_ROOT)/gfx/widgets/gfx_widget_progress_message.c \
           $(REPO_ROOT)/gfx/widgets/gfx_widget_leaderboard_display.c \
           $(REPO_ROOT)/gfx/widgets/gfx_widget_achievement_popup.c \
           $(REPO_ROOT)/gfx/widgets/gfx_widget_screenshot.c \
           $(REPO_ROOT)/gfx/widgets/gfx_widget_volume.c \
           $(LIBRETRO_COMM_DIR)/queues/task_queue.c \
           $(LIBRETRO_COMM_DIR)/string/stdstring.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
           $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
           $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
           $(LIBRETRO_COMM_DIR)/file/file_path.c \
           $(LIBRETRO_COMM_DIR)/lists/string_list.c \
           $(LIBRETRO_COMM_DIR)/time/rtime.c

CFLAGS  += -Wall -std=gnu99 -g1 -O1 \
           -DHAVE_CHEEVOS -DTEST_ACHIEVEMENT_WIDGET -DHAVE_SCREENSHOTS -DTEST_SCREENSHOT_WIDGET -DTEST_GENERIC_WIDGET -DTEST_PROGRESS_WIDGET -DTEST_LIBRETRO_WIDGET -DTEST_VOLUME_WIDGET \
           -DHAVE_THREADS -DHAVE_MENU -DHAVE_GFX_WIDGETS \
           -I$(REPO_ROOT) \
           -I$(LIBRETRO_COMM_DIR)/include

LDFLAGS += -lpthread -lm

# Extra flags for the caller; CFLAGS= on the command line would replace
# everything set above, -DHAVE_GFX_WIDGETS included.
CFLAGS += $(EXTRA_CFLAGS)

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

# ASan and TSan are mutually exclusive, hence separate passes.
sweep:
	$(MAKE) clean && $(MAKE) && ./$(TARGET)
	$(MAKE) clean && $(MAKE) SANITIZER=address,undefined && \
	   ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=1 \
	   UBSAN_OPTIONS=print_stacktrace=1 ./$(TARGET)
	$(MAKE) clean && $(MAKE) SANITIZER=thread && \
	   TSAN_OPTIONS=halt_on_error=0 ./$(TARGET)
	@echo "sweep clean"

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(OBJS)

.PHONY: all sweep clean
