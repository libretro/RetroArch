CORE_DIR = ../../..
CC      ?= cc
PYTHON  ?= python3
RETROARCH ?= $(abspath $(CORE_DIR)/retroarch)
RUN_ARGS  ?= --group 1 --group 2

ifeq ($(OS),Windows_NT)
   CORE := cloudsync_e2e_libretro.dll
else
   CORE := cloudsync_e2e_libretro.so
endif

CFLAGS += -O1 -g -Wall -fPIC -I$(CORE_DIR)/libretro-common/include

all: $(CORE)

$(CORE): cloudsync_e2e_core.c
	$(CC) $(CFLAGS) -shared -o $@ $< $(LDFLAGS)

check: $(CORE)
	$(PYTHON) -B run.py $(RETROARCH) $(abspath $(CORE)) $(RUN_ARGS)

clean:
	rm -f cloudsync_e2e_libretro.so cloudsync_e2e_libretro.dll

.PHONY: all check clean
