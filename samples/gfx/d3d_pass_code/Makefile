# gfx/common/d3d_pass_code.c: a preset's HLSL is compiled once however
# many passes print it, and read from the shader cache after that.
#
# Windows only. Elsewhere it is cross-built with mingw-w64 and run under
# Wine. SANITIZER is taken and ignored: mingw-w64 has none of them.

TARGET    := d3d_pass_code_test.exe
REPO_ROOT := ../../..
LRC       := $(REPO_ROOT)/libretro-common

ifeq ($(OS),Windows_NT)
RUN :=
else
CC  := x86_64-w64-mingw32-gcc
RUN := WINEDEBUG=-all $(or $(WINE),wine)
endif

SOURCES := d3d_pass_code_test.c \
           $(REPO_ROOT)/gfx/common/d3d_pass_code.c \
           $(LRC)/rthreads/rthreads.c \
           $(LRC)/encodings/encoding_crc32.c

CFLAGS += -Wall -g1 -O1 -DHAVE_THREADS -I$(REPO_ROOT) -I$(LRC)/include

all: $(TARGET)

$(TARGET): $(SOURCES) $(REPO_ROOT)/gfx/common/d3d_pass_code.h
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDFLAGS)

check: all
	$(RUN) ./$(TARGET)

clean:
	rm -f $(TARGET)

.PHONY: all check clean
