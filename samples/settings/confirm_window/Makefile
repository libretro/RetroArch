ROOT := ../../..
CC   ?= gcc
EXE  ?=
CPPFLAGS += -I$(ROOT) -I$(ROOT)/libretro-common/include -I$(ROOT)/deps -I$(ROOT)/deps/stb \
	-DRARCH_INTERNAL -DHAVE_CONFIGFILE -D_GNU_SOURCE
CFLAGS   += -O1 -Wall -std=gnu99

ifneq ($(SANITIZER),)
   CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
   LDFLAGS += -fsanitize=$(SANITIZER)
endif

all: confirm_window_test$(EXE)

confirm_window_test$(EXE): confirm_window_test.c $(ROOT)/configuration.c $(ROOT)/configuration.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -fwhole-program $< $(LDFLAGS) -lm -o $@

check: confirm_window_test$(EXE)
	$(RUNNER) ./confirm_window_test$(EXE)

clean:
	rm -f confirm_window_test confirm_window_test.exe confirm_window_test.cfg

.PHONY: all check clean
