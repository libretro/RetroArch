TARGET := cheevos_notices_test

# The notices of cheevos/cheevos.c, which the test includes. What else that
# file links against is not reached, and stubbed in stubs.c.
#    make SANITIZER=address,undefined check
#    make CC=x86_64-w64-mingw32-gcc TARGET=cheevos_notices_test.exe
REPO_ROOT := ../../..
LRC       := $(REPO_ROOT)/libretro-common

CFLAGS += -Wall -Wno-unused-function -Wno-format-truncation -std=gnu99 -g1 -O1 \
	-I$(REPO_ROOT) -I$(REPO_ROOT)/deps -I$(REPO_ROOT)/deps/rcheevos/include \
	-I$(LRC)/include \
	-DRARCH_INTERNAL -DHAVE_CHEEVOS -DHAVE_THREADS -DRC_DISABLE_LUA \
	-DRC_CLIENT_SUPPORTS_HASH

ifneq ($(SANITIZER),)
   CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
   LDFLAGS += -fsanitize=$(SANITIZER)
endif
ifneq ($(findstring undefined,$(SANITIZER)),)
   CFLAGS  += -fno-sanitize-recover=undefined
endif

SOURCES := cheevos_notices_test.c stubs.c $(LRC)/compat/compat_strl.c

all: $(TARGET)

$(TARGET): $(SOURCES) $(REPO_ROOT)/cheevos/cheevos.c
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDFLAGS)

check: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) $(TARGET).exe

.PHONY: all check clean
