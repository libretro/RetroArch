CC ?= cc
RA := ../../..
LC := $(RA)/libretro-common
CFLAGS += -std=gnu89 -O1 -g1 -Wall -Wextra -Wno-sign-compare -Werror=declaration-after-statement -I$(LC)/include -I$(RA)
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
SOURCES := record_fit_test.c \
	$(LC)/gfx/scaler/pixconv.c \
	$(LC)/gfx/scaler/scaler.c \
	$(LC)/gfx/scaler/scaler_int.c \
	$(LC)/gfx/scaler/scaler_filter.c \
	$(LC)/memmap/memalign.c
all: record_fit_test$(EXE)
record_fit_test$(EXE): $(SOURCES) $(RA)/record/record_fit.h
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDFLAGS) -lm
check: all
	$(RUNNER) ./record_fit_test$(EXE)
clean:
	rm -f record_fit_test record_fit_test.exe
.PHONY: all check clean
