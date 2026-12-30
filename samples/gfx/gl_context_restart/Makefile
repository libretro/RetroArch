CORE := gl_context_restart_libretro.so
DROP := gl_context_restart_drop_libretro.so
SHIM := gl_context_restart_shim.so

CFLAGS += -Wall -O2 -fPIC -I../../../libretro-common/include

all: $(CORE) $(DROP) $(SHIM)

$(CORE): gl_context_restart_core.c
	$(CC) -std=c89 -pedantic $(CFLAGS) -shared -o $@ gl_context_restart_core.c $(LDFLAGS)

$(DROP): gl_context_restart_core.c
	$(CC) -std=c89 -pedantic $(CFLAGS) -DDROP_CONTEXT -shared -o $@ gl_context_restart_core.c $(LDFLAGS)

$(SHIM): ../egl_hw_core/egl_shim.c
	$(CC) $(CFLAGS) -shared -o $@ ../egl_hw_core/egl_shim.c $(LDFLAGS) -ldl -lpthread

# What run.sh needs is at its top
check: all
	./run.sh ../../../retroarch x egl_x wayland kms

clean:
	rm -f $(CORE) $(DROP) $(SHIM)

.PHONY: all check clean
