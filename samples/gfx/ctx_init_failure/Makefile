include ../../sample_objdir.mk

# Eight GL context drivers from their shipping sources, each compiled for
# its own platform against tools/platform_stubs and the few headers in
# stand_in/, in one program. What the drivers call and the test does not
# reach stays unresolved, so a call to it is a crash and not a pass.
TARGET    := ctx_init_failure_test
REPO_ROOT := ../../..
LRC       := $(REPO_ROOT)/libretro-common
STUBS     := $(REPO_ROOT)/tools/platform_stubs
CTX       := $(REPO_ROOT)/gfx/drivers_context
DRIVERS   := emscriptenwebgl emscriptenegl orbis switch vita qnx vc_egl mali_fbdev

FLAGS_emscriptenwebgl := -D__EMSCRIPTEN__ -DEMSCRIPTEN
FLAGS_emscriptenegl   := -D__EMSCRIPTEN__ -DEMSCRIPTEN
FLAGS_orbis           := -DORBIS -I$(STUBS)/orbis
FLAGS_switch          := -DHAVE_LIBNX -DSWITCH -D__SWITCH__ -I$(STUBS)/libnx
FLAGS_vita            := -DVITA -DHAVE_VITAGLES -DVITA_WINDOW_960X544=0 -I$(STUBS)/vita
FLAGS_qnx             := -DHAVE_BB10
FLAGS_vc_egl          := -DHAVE_VIDEOCORE -I$(STUBS)/openvg
# The framebuffer and the terminal are the test's, not the machine's
FLAGS_mali_fbdev      := -Dopen=test_open -Dclose=test_close \
                         -Dioctl=test_ioctl -Dwrite=test_write \
                         -Dsystem=test_system

CFLAGS  += -std=gnu99 -Wall -Werror=implicit-function-declaration -g1 -O0 \
           -fno-pie -DHAVE_EGL -DHAVE_OPENGLES -DHAVE_OPENGLES2 \
           -DHAVE_THREADS -DRARCH_INTERNAL -Istand_in \
           -I$(STUBS)/videocore -I$(REPO_ROOT)/gfx/include/MESA \
           -I$(REPO_ROOT) -I$(LRC)/include -I$(REPO_ROOT)/deps
LDFLAGS += -no-pie -Wl,--unresolved-symbols=ignore-all -lpthread

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

CTX_OBJS := $(DRIVERS:%=$(SAMPLE_OBJDIR)/%_ctx.o)
OBJS     := $(SAMPLE_OBJDIR)/$(TARGET).o $(CTX_OBJS) \
            $(SAMPLE_OBJDIR)/retro_eventcount.o $(SAMPLE_OBJDIR)/rthreads.o

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

$(SAMPLE_OBJDIR)/$(TARGET).o: $(TARGET).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

$(CTX_OBJS): $(SAMPLE_OBJDIR)/%_ctx.o: $(CTX)/%_ctx.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(FLAGS_$*) -Wno-unused -c -o $@ $<

$(SAMPLE_OBJDIR)/%.o: $(LRC)/rthreads/%.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

check: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET)

.PHONY: all check clean
