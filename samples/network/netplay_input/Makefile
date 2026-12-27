TARGET := netplay_input_test
BUFFER := netplay_buffer_test

CORE_DIR = ../../..
INCDIRS  := -I$(CORE_DIR)/libretro-common/include -I$(CORE_DIR) -I$(CORE_DIR)/deps

CC ?= gcc
PYTHON ?= python3

# The helpers are extracted from netplay_frontend.c between their
# BEGIN/END markers, so the test runs the shipping code.
CFLAGS += -std=gnu99 -O1 -g1 -Wall -Werror=implicit-function-declaration \
	$(INCDIRS) -DRARCH_INTERNAL -DHAVE_NETWORKING

ifneq ($(SAN),)
   SANITIZER := $(SAN)
endif
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

FRAGMENTS := real_clients_fragment.c input_decode_fragment.c \
	socket_buffer_fragment.c

all: $(TARGET) $(BUFFER)

real_clients_fragment.c: $(CORE_DIR)/network/netplay/netplay_frontend.c
	sed -n '/===== BEGIN netplay real clients =====/,/===== END netplay real clients =====/p' $< > $@

input_decode_fragment.c: $(CORE_DIR)/network/netplay/netplay_frontend.c
	sed -n '/===== BEGIN netplay input decode =====/,/===== END netplay input decode =====/p' $< > $@

socket_buffer_fragment.c: $(CORE_DIR)/network/netplay/netplay_frontend.c
	sed -n '/===== BEGIN netplay socket buffer =====/,/===== END netplay socket buffer =====/p' $< > $@

$(TARGET): netplay_input_test.c $(FRAGMENTS)
	$(CC) $(CFLAGS) -o $@ netplay_input_test.c $(LDFLAGS)

$(BUFFER): netplay_buffer_test.c $(FRAGMENTS)
	$(CC) $(CFLAGS) -o $@ netplay_buffer_test.c $(LDFLAGS)

check: $(TARGET) $(BUFFER)
	./$(TARGET)
	./$(BUFFER)
	CC="$(CC)" CFLAGS="$(CFLAGS)" LDFLAGS="$(LDFLAGS)" $(PYTHON) host_setup_run.py

clean:
	rm -f $(TARGET) $(TARGET).exe $(BUFFER) $(BUFFER).exe $(FRAGMENTS)

.PHONY: all check clean
