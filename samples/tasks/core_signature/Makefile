include ../../sample_objdir.mk

TARGET := core_signature_test
KEYS_TARGET := core_signing_keys_test

# Core signature checks: .sig parsing and verification against
# fixtures from tools/core_sign.py (gen_fixtures.py), file identity and
# hashing from an open file, the trust store, the check itself and loading
# a core from the file that was checked. Builds on Linux and with mingw-w64.
REPO_ROOT         := ../../..
LIBRETRO_COMM_DIR := $(REPO_ROOT)/libretro-common

SOURCES := core_signature_test.c \
           $(REPO_ROOT)/core_signature.c \
           $(REPO_ROOT)/core_signature_io.c \
           $(REPO_ROOT)/core_load_file.c \
           $(LIBRETRO_COMM_DIR)/crypto/pk.c \
           $(LIBRETRO_COMM_DIR)/dynamic/dylib.c \
           $(LIBRETRO_COMM_DIR)/crypto/crypto.c \
           $(LIBRETRO_COMM_DIR)/crypto/kdf.c \
           $(LIBRETRO_COMM_DIR)/utils/md5.c \
           $(LIBRETRO_COMM_DIR)/hash/lrc_hash.c \
           $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
           $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c \
           $(LIBRETRO_COMM_DIR)/file/file_path.c \
           $(LIBRETRO_COMM_DIR)/file/file_path_io.c \
           $(LIBRETRO_COMM_DIR)/string/stdstring.c \
           $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
           $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
           $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
           $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
           $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
           $(LIBRETRO_COMM_DIR)/time/rtime.c

ifneq ($(findstring mingw,$(sample_machine)),)
   EXE       := .exe
   LIB_EXT   := .dll
   LIB_FLAGS :=
else
   EXE       :=
   LIB_EXT   := .so
   LIB_FLAGS := -fPIC
   LIBS += -lpthread -ldl
   ifeq ($(shell uname -s),Darwin)
      # core_file_in_package looks up RetroArch's .app bundle
      LIBS += -framework CoreFoundation
   endif
endif

CFLAGS += -Wall -g1 -O0 -I$(LIBRETRO_COMM_DIR)/include -I$(REPO_ROOT) \
          -DHAVE_CRYPTO -DHAVE_THREADS -DHAVE_DYNAMIC

# TEST_KEY=1: as configure --enable-core_signing_test_key builds it
TEST_KEY ?= 0
ifeq ($(TEST_KEY),1)
   CFLAGS += -DHAVE_CORE_SIGNING_TEST_KEY
endif

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

# libretro-common is built as the tree builds it; core_signature*.c and
# the test as C89
STRICT_OBJS  := core_signature_test.o \
                core_signing_keys_test.o \
                $(call sample_objs,$(REPO_ROOT)/core_signature.o) \
                $(SAMPLE_OBJDIR)/core_signature_android.o \
                $(call sample_objs,$(REPO_ROOT)/core_signature_io.o) \
                $(call sample_objs,$(REPO_ROOT)/core_load_file.o)
STRICT_FLAGS := -std=c89 -pedantic -Wno-long-long \
                -Wdeclaration-after-statement -Wframe-larger-than=4096 -Werror
ifneq ($(findstring clang,$(shell $(CC) --version 2>/dev/null)),)
# boolean.h uses the compiler _Bool spelling in C89 builds.
STRICT_FLAGS += -Wno-c99-extensions -Wno-c11-extensions
endif
$(STRICT_OBJS): CFLAGS += $(STRICT_FLAGS)

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

# One library built twice, told apart by what core_load_test_id returns
TEST_LIBS := core_load_test_a$(LIB_EXT) core_load_test_b$(LIB_EXT)

all: $(TARGET)$(EXE) $(KEYS_TARGET)$(EXE) $(TEST_LIBS)

core_load_test_a$(LIB_EXT): core_load_lib.c
	$(CC) -shared $(LIB_FLAGS) -DCORE_LOAD_ID=1 -o $@ $<

core_load_test_b$(LIB_EXT): core_load_lib.c
	$(CC) -shared $(LIB_FLAGS) -DCORE_LOAD_ID=2 -o $@ $<

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET)$(EXE): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LIBS)

# Only Android builds carry libretro's keys
$(SAMPLE_OBJDIR)/core_signature_android.o: $(REPO_ROOT)/core_signature.c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS) -DANDROID

$(KEYS_TARGET)$(EXE): core_signing_keys_test.o \
      $(SAMPLE_OBJDIR)/core_signature_android.o \
      $(filter-out core_signature_test.o \
         $(call sample_objs,$(REPO_ROOT)/core_signature.o),$(OBJS))
	$(CC) -o $@ $^ $(LDFLAGS) $(LIBS)

check: all
	$(RUNNER) ./$(TARGET)$(EXE)
	$(RUNNER) ./$(KEYS_TARGET)$(EXE)

clean:
	rm -rf $(SAMPLE_OBJDIR) core_signature_test_tmp
	rm -f $(TARGET) $(TARGET).exe $(OBJS) core_load_test_a.so core_load_test_b.so core_load_test_a.dll core_load_test_b.dll
	rm -f $(KEYS_TARGET) $(KEYS_TARGET).exe core_signing_keys_test.o

.PHONY: all check clean
