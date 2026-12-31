CC ?= cc
THREADS ?= 1
MIXER ?= 1
TARGET := media_controls_test
CFLAGS += -O2 -g1 -std=c89 -pedantic -Wall -Wextra -Werror -Wno-long-long -Wno-unused-parameter -Wframe-larger-than=4096 -D_GNU_SOURCE -I../../.. -I../../../libretro-common/include
ifneq ($(findstring clang,$(shell $(CC) --version 2>/dev/null)),)
CFLAGS += -Wno-c99-extensions -Wno-c11-extensions
endif
ifeq ($(MIXER),1)
CFLAGS += -DHAVE_MENU -DHAVE_AUDIOMIXER -DHAVE_OVERLAY -DHAVE_GFX_WIDGETS
endif
LRC := ../../../libretro-common
# The display and controls pieces of gfx_media.c
CFLAGS += -DGFX_MEDIA_ONLY -DGFX_MEDIA_WITH_DISPLAY -DGFX_MEDIA_WITH_CONTROLS
SOURCES := media_controls_test.c ../../../gfx/gfx_media.c ../../../menu/menu_media_controls.c \
 ../../../menu/menu_media_browser.c ../../../menu/menu_rows.c \
 ../../../libretro-common/compat/compat_strldup.c ../../../libretro-common/compat/compat_strl.c \
 ../../../libretro-common/compat/compat_strcasestr.c
SOURCES += $(LRC)/formats/subtitle/rsubtitle_ass.c $(LRC)/gfx/font/rtt.c
SOURCES += ../../../gfx/gfx_media_subtitle.c $(LRC)/formats/subtitle/rsubtitle_srt.c $(LRC)/formats/subtitle/rsubtitle_vtt.c \
           $(LRC)/string/stdstring.c $(LRC)/encodings/encoding_utf.c
ifeq ($(THREADS),1)
CFLAGS += -DHAVE_THREADS
ifeq ($(MIXER),1)
CFLAGS += -DHAVE_MENU_DVD
endif
SOURCES += ../../../libretro-common/rthreads/rthreads.c
ifneq ($(OS),Windows_NT)
LDFLAGS += -lpthread
endif
endif
ifeq ($(OS),Windows_NT)
TARGET := $(TARGET).exe
LDFLAGS += -lwinmm
endif
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
LDFLAGS += -lm
all: $(TARGET)
$(TARGET): ../../../menu/menu_home_placement.inc ../../../menu/menu_grid_placement.inc
$(TARGET): ../../../menu/menu_image_placement.inc ../../../menu/menu_widget_placement.inc
$(TARGET): ../../../menu/menu_media_placement.inc ../../../menu/menu_media_arrange.inc
$(TARGET): $(SOURCES) ../../../gfx/gfx_media_controls.h \
      ../../../gfx/gfx_media_layout.h \
           $(LRC)/formats/subtitle/rsubtitle_ass_internal.h \
           $(LRC)/formats/subtitle/rsubtitle_ass_workspace.h \
           $(LRC)/include/formats/rsubtitle_ass.h \
           $(LRC)/formats/subtitle/rsubtitle_vtt_internal.h \
           $(LRC)/formats/subtitle/rsubtitle_languages.h
	$(CC) $(CFLAGS) $(SOURCES) -o $@ $(LDFLAGS)
check: all
	./$(TARGET)
clean:
	rm -f media_controls_test media_controls_test.exe
.PHONY: all check clean
