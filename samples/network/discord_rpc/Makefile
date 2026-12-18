compiler ?= gcc
ROOT := ../../..
TARGET := discord_rpc_test
SOURCES := discord_rpc_test.c \
   $(ROOT)/libretro-common/formats/json/rjson.c \
   $(ROOT)/libretro-common/string/stdstring.c \
   $(ROOT)/libretro-common/string/rstrtod.c \
   $(ROOT)/libretro-common/lists/string_list.c \
   $(ROOT)/libretro-common/file/file_path.c \
   $(ROOT)/libretro-common/encodings/encoding_utf.c \
   $(ROOT)/libretro-common/compat/compat_strl.c \
   $(ROOT)/libretro-common/compat/compat_strcasestr.c \
   $(ROOT)/libretro-common/features/features_cpu.c \
   $(ROOT)/libretro-common/time/rtime.c
CFLAGS += -std=gnu89 -Wall -g1 -O1 \
   -I$(ROOT) -I$(ROOT)/libretro-common/include -I$(ROOT)/deps \
   -DRARCH_INTERNAL -DHAVE_DISCORD -DHAVE_NETWORKING
LDFLAGS += -lm
ifneq ($(findstring mingw,$(compiler)),)
   TARGET := $(TARGET).exe
   LDFLAGS += -static -lws2_32
endif
ifneq ($(SANITIZER),)
   CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
   LDFLAGS += -fsanitize=$(SANITIZER)
endif

all: $(TARGET)
$(TARGET): $(SOURCES) $(ROOT)/network/discord.c $(ROOT)/network/discord.h \
      $(ROOT)/network/discord_icons.h
	$(compiler) $(CFLAGS) $(SOURCES) -o $@ $(LDFLAGS)
check: all
	$(RUNNER) ./$(TARGET)
clean:
	rm -f discord_rpc_test discord_rpc_test.exe
.PHONY: all check clean
