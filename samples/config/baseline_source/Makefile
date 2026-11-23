ROOT := ../../..
LRC  := $(ROOT)/libretro-common
CC   ?= gcc
EXE  ?=
CPPFLAGS += -I$(ROOT) -I$(LRC)/include -I$(ROOT)/deps -I$(ROOT)/deps/stb \
	-DRARCH_INTERNAL -DHAVE_CONFIGFILE -DHAVE_MENU -DHAVE_RGUI \
	-DHAVE_COMPRESSION -D_GNU_SOURCE
CFLAGS   += -O1 -Wall

ifneq ($(SANITIZER),)
   CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
   LDFLAGS += -fsanitize=$(SANITIZER)
endif

all: baseline_source_test$(EXE)

baseline_source_test$(EXE): baseline_source_test.c $(ROOT)/configuration.c \
	$(ROOT)/configuration.h $(ROOT)/configuration_baseline.h \
	$(ROOT)/menu/menu_defines.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -fwhole-program $< $(LDFLAGS) -lm -o $@

check: baseline_source_test$(EXE)
	$(RUNNER) ./baseline_source_test$(EXE)

clean:
	rm -f baseline_source_test baseline_source_test.exe

.PHONY: all check clean
