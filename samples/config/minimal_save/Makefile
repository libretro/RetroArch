ROOT := ../../..
CC   ?= gcc
EXE  ?=
CPPFLAGS += -I$(ROOT) -I$(ROOT)/libretro-common/include -I$(ROOT)/deps -I$(ROOT)/deps/stb \
	-DRARCH_INTERNAL -DHAVE_CONFIGFILE -DHAVE_AUDIOMIXER -DHAVE_LANGEXTRA -D_GNU_SOURCE
CFLAGS   += -O1 -Wall

ifneq ($(SANITIZER),)
   CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
   LDFLAGS += -fsanitize=$(SANITIZER)
endif

all: minimal_save_test$(EXE)

minimal_save_test$(EXE): minimal_save_test.c $(ROOT)/configuration.c $(ROOT)/configuration.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -fwhole-program $< $(LDFLAGS) -lm -o $@

check: minimal_save_test$(EXE)
	$(RUNNER) ./minimal_save_test$(EXE)

clean:
	rm -f minimal_save_test minimal_save_test.exe

.PHONY: all check clean
