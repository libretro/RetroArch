ROOT := ../../..
TARGET := overlay_canvas_test
CPPFLAGS += -DHAVE_MENU -DHAVE_OVERLAY -DHAVE_RPNG -I$(ROOT) -I$(ROOT)/libretro-common/include
SOURCES := overlay_canvas_test.c $(ROOT)/libretro-common/compat/compat_strcasestr.c $(ROOT)/input/overlay_v2_art.c

all: $(TARGET)
$(TARGET): $(SOURCES) $(ROOT)/menu/menu_overlay_canvas.inc $(ROOT)/menu/menu_overlay_tools.inc $(ROOT)/menu/menu_overlay_picker.inc $(ROOT)/input/overlay_editor.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=gnu89 -o $@ $(SOURCES) $(LDFLAGS) -lm

test: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) $(TARGET).exe

.PHONY: all test clean
