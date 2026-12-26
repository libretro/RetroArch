ROOT := ../../..
CC   ?= gcc
EXE  ?=
CPPFLAGS += -I$(ROOT) -I$(ROOT)/libretro-common/include -I$(ROOT)/deps -I$(ROOT)/deps/stb \
	-DRARCH_INTERNAL -DHAVE_CONFIGFILE -DGLOBAL_CONFIG_DIR='"/etc"' -D_GNU_SOURCE
CFLAGS   += -O1 -Wall

ifneq ($(SANITIZER),)
   CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
   LDFLAGS += -fsanitize=$(SANITIZER)
endif

all: skeleton_config_test$(EXE)

skeleton_config_test$(EXE): skeleton_config_test.c $(ROOT)/configuration.c $(ROOT)/configuration.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -fwhole-program $< $(LDFLAGS) -lm -o $@

check: skeleton_config_test$(EXE)
	$(RUNNER) ./skeleton_config_test$(EXE)

clean:
	rm -f skeleton_config_test skeleton_config_test.exe

.PHONY: all check clean
