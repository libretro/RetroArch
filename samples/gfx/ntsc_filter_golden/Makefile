# The recorded hashes, with the vector code and without it, and the vector
# code against the plain on what the hashes do not reach.
TARGETS := ntsc_filter_golden_test ntsc_filter_golden_c_test ntsc_wide_test

CFLAGS  += -Wall -std=gnu99 -O2 -I../../../libretro-common/include \
	-I../../../gfx/video_filters
LDFLAGS += -lm

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGETS)

FILTER := ../../../gfx/video_filters/ntsc.c \
	../../../gfx/video_filters/softfilter_simd.h

ntsc_filter_golden_test: ntsc_filter_golden_test.c golden.h $(FILTER)
	$(CC) $(CFLAGS) -o $@ ntsc_filter_golden_test.c $(LDFLAGS)

ntsc_filter_golden_c_test: ntsc_filter_golden_test.c golden.h $(FILTER)
	$(CC) $(CFLAGS) -DSOFTFILTER_NO_SIMD -o $@ ntsc_filter_golden_test.c $(LDFLAGS)

ntsc_wide_test: ntsc_wide_test.c $(FILTER)
	$(CC) $(CFLAGS) -o $@ ntsc_wide_test.c $(LDFLAGS)

RUNS := $(addprefix run_,$(TARGETS))

check: $(RUNS)

$(RUNS): run_%: %
	@$(RUNNER) ./$*

clean:
	rm -f $(TARGETS)

.PHONY: all check clean $(RUNS)
