CORE_DIR = ../../..
CC      ?= cc
PYTHON  ?= python3
RETROARCH ?= $(CORE_DIR)/retroarch
CORE    := rewind_e2e_libretro.so

CFLAGS += -O2 -g -std=gnu99 -Wall -fPIC -I$(CORE_DIR)/libretro-common/include

all: $(CORE)

$(CORE): rewind_e2e_core.c
	$(CC) $(CFLAGS) -shared -o $@ $< $(LDFLAGS)

check: $(CORE)
	$(PYTHON) rewind_e2e.py $(RETROARCH) ./$(CORE)

clean:
	rm -f $(CORE)

.PHONY: all check clean
