# The OS, device and CPU names for the startup log and the System
# Information page, taken out of frontend/drivers/platform_unix.c and
# libretro-common/features/features_cpu.c at build time.
include ../../sample_objdir.mk

TARGET   := os_version_test$(EXE)
CORE_DIR := ../../..
LRC      := $(CORE_DIR)/libretro-common
PLATFORM := $(CORE_DIR)/frontend/drivers/platform_unix.c
FEATURES := $(LRC)/features/features_cpu.c
EXTRACT  := ../android_second_surface/extract.awk

SOURCES := os_version_test.c \
           $(LRC)/formats/json/rjson.c \
           $(LRC)/string/rstrtod.c \
           $(LRC)/compat/compat_strl.c
OBJS    := $(call sample_objs,$(SOURCES:.c=.o))
CFLAGS  += -Wall -std=c89 -pedantic -Werror=declaration-after-statement \
           -Wno-long-long -g1 -O1 -D_GNU_SOURCE -I$(LRC)/include -I.

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

os_version_driver.h: $(EXTRACT) $(PLATFORM)
	awk -v FUNCS=webos_os_info_member,webos_parse_version,webos_get_version,frontend_android_get_manufacturer_model,frontend_android_get_name,frontend_unix_get_lakka_version,frontend_unix_get_cpu_model_name \
	   -f $(EXTRACT) $(PLATFORM) > $@.tmp
	mv $@.tmp $@

cpu_model_driver.h: $(EXTRACT) $(FEATURES)
	awk -v FUNCS=cpu_features_get_model_name -f $(EXTRACT) $(FEATURES) > $@.tmp
	mv $@.tmp $@

os_version_test.o: os_version_test.c os_version_driver.h \
		cpu_model_driver.h
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

check: all
	$(RUNNER) ./$(TARGET)

clean:
	@sample_objdir="$(SAMPLE_OBJDIR)"; rm -rf "$${sample_objdir:?}"
	rm -f os_version_test os_version_test.exe os_version_test.o \
	      os_version_driver.h os_version_driver.h.tmp \
	      cpu_model_driver.h cpu_model_driver.h.tmp os_version_test.txt

.PHONY: all check clean
