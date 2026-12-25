CORE_DIR = ../../..
CC      ?= cc
PYTHON  ?= python3
RETROARCH ?= $(CORE_DIR)/retroarch

ifeq ($(OS),Windows_NT)
   CORE := netplay_e2e_libretro.dll
   LINK := netplay_link_libretro.dll
else
   CORE := netplay_e2e_libretro.so
   LINK := netplay_link_libretro.so
endif

CFLAGS += -O1 -g -std=gnu99 -Wall -fPIC -I$(CORE_DIR)/libretro-common/include

all: $(CORE) $(LINK)

$(CORE): netplay_e2e_core.c
	$(CC) $(CFLAGS) -shared -o $@ $< $(LDFLAGS)

$(LINK): netplay_link_core.c
	$(CC) $(CFLAGS) -shared -o $@ $< $(LDFLAGS)

check: check-sync check-link

check-sync: $(CORE)
	$(PYTHON) netplay_e2e.py $(RETROARCH) ./$(CORE)

# The link cable over netplay
check-link: $(LINK)
	$(PYTHON) netplay_link_e2e.py $(RETROARCH) ./$(LINK)

clean:
	rm -f netplay_e2e_libretro.so netplay_e2e_libretro.dll
	rm -f netplay_link_libretro.so netplay_link_libretro.dll

.PHONY: all check check-sync check-link clean
