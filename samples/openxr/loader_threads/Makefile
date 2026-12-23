# deps/openxr's loader under concurrent use and with API layers, against
# a stand-in runtime (stub_runtime.c) and stand-in layers (stub_layer.c).
# Built from the loader's own source; run it with SANITIZER=thread or
# SANITIZER=address,undefined.
include ../../sample_objdir.mk

TARGET   := loader_threads_test
ROOT     := ../../..
LRC      := $(ROOT)/libretro-common
XR       := $(ROOT)/deps/openxr

ifeq ($(OS),Windows_NT)
   EXE      := .exe
   STUB     := stub_runtime.dll
   LAYER    := stub_layer.dll
   LAYER2   := stub_layer2.dll
   LIBS     := -ladvapi32
   STUB_LD  := -shared
else
   EXE      :=
   STUB     := libstub_runtime.so
   LAYER    := libstub_layer.so
   LAYER2   := libstub_layer2.so
   LIBS     := -lpthread -ldl
   STUB_LD  := -shared -fPIC
endif

INCLUDES := -I$(LRC)/include -I$(XR)/include
DEFINES  := -DHAVE_THREADS -DHAVE_DYNAMIC

C_SOURCES := \
   loader_threads_test.c \
   $(XR)/src/openxr_loader.c \
   $(LRC)/rthreads/rthreads.c \
   $(LRC)/rthreads/retro_eventcount.c \
   $(LRC)/dynamic/dylib.c \
   $(LRC)/formats/json/rjson.c \
   $(LRC)/file/file_path.c \
   $(LRC)/file/file_path_io.c \
   $(LRC)/file/retro_dirent.c \
   $(LRC)/vfs/vfs_implementation.c \
   $(LRC)/string/stdstring.c \
   $(LRC)/string/rstrtod.c \
   $(LRC)/compat/compat_strl.c \
   $(LRC)/compat/compat_strcasestr.c \
   $(LRC)/compat/compat_posix_string.c \
   $(LRC)/compat/fopen_utf8.c \
   $(LRC)/encodings/encoding_utf.c \
   $(LRC)/time/rtime.c

OBJS := $(call sample_objs,$(C_SOURCES:.c=.o))

CFLAGS  += -g1 -O1 -Wall $(DEFINES) $(INCLUDES)
LDFLAGS +=
STUB_CC  = $(CC) -g1 -O1 -Wall -fvisibility=hidden -I$(XR)/include $(STUB_LD)

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)$(EXE) $(STUB) $(LAYER) $(LAYER2)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

$(TARGET)$(EXE): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LIBS)

$(STUB): stub_runtime.c
	$(STUB_CC) -o $@ $<

# One layer answers to the usual negotiation name, the other to one its
# manifest gives.
$(LAYER): stub_layer.c
	$(STUB_CC) -DSTUB_LAYER_ID=1 -o $@ $<

$(LAYER2): stub_layer.c
	$(STUB_CC) -DSTUB_LAYER_ID=2 -DSTUB_LAYER_NEGOTIATE=stubNegotiateLayer -o $@ $<

check: all
	TSAN_OPTIONS=halt_on_error=1 ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
	   UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	   ./$(TARGET)$(EXE) "$(CURDIR)"

clean:
	rm -rf $(SAMPLE_OBJDIR) gen
	rm -f $(TARGET)$(EXE) $(STUB) $(LAYER) $(LAYER2) $(OBJS)

.PHONY: all check clean
