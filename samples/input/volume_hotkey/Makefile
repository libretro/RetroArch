TARGET := volume_hotkey_test$(EXE)

CORE_DIR = ../../..
CC ?= gcc

# runloop_volume_hotkey_step() is extracted from runloop.c between its
# BEGIN/END markers, so the test runs the shipping code.
CFLAGS += -std=gnu89 -O1 -g -Wall -Wextra -Werror=implicit-function-declaration \
	-I$(CORE_DIR)/libretro-common/include

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

volume_hotkey_fragment.c: $(CORE_DIR)/runloop.c
	sed -n '/===== BEGIN volume hotkey step =====/,/===== END volume hotkey step =====/p' $< > $@

$(TARGET): volume_hotkey_test.c volume_hotkey_fragment.c
	$(CC) $(CFLAGS) -o $@ volume_hotkey_test.c $(LDFLAGS)

check: $(TARGET)
	$(RUNNER) ./$(TARGET)

clean:
	rm -f volume_hotkey_test volume_hotkey_test.exe volume_hotkey_fragment.c

.PHONY: all check clean
