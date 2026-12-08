CC ?= cc
ROOT := ../../..

CORE := save_e2e_core.so
SHIM := stall_shim.so
# A core whose saves are save items: save_ordering's, built here since
# that step cleans its own build.
ITEM_CORE := save_core.so
# Windows lanes: make CC=x86_64-w64-mingw32-gcc save_e2e_core.dll save_core.dll
DLL := save_e2e_core.dll
ITEM_DLL := save_core.dll

CFLAGS += -std=gnu89 -Wall -O1 -g -fPIC -I$(ROOT)/libretro-common/include

all: $(CORE) $(SHIM) $(ITEM_CORE)

$(CORE): save_e2e_core.c
	$(CC) $(CFLAGS) -shared save_e2e_core.c -o $@

$(DLL): save_e2e_core.c
	$(CC) $(CFLAGS) -shared save_e2e_core.c \
	   $(ROOT)/libretro-common/time/rtime.c -o $@

$(ITEM_CORE) $(ITEM_DLL): ../save_ordering/save_core.c
	$(CC) $(CFLAGS) -shared ../save_ordering/save_core.c -o $@

$(SHIM): stall_shim.c $(ROOT)/libretro-common/include/retro_atomic.h
	$(CC) $(CFLAGS) -shared stall_shim.c -o $@ -ldl -pthread

clean:
	rm -f $(CORE) $(SHIM) $(DLL) $(ITEM_CORE) $(ITEM_DLL)

.PHONY: all clean
