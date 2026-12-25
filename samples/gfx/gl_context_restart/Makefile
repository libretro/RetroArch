CORE := gl_context_restart_libretro.so

CFLAGS += -Wall -O2 -fPIC -I../../../libretro-common/include

all: $(CORE)

$(CORE): gl_context_restart_core.c
	$(CC) -std=c89 -pedantic $(CFLAGS) -shared -o $@ gl_context_restart_core.c $(LDFLAGS)

# What run.sh needs is at its top
check: all
	./run.sh ../../../retroarch x egl_x wayland kms

clean:
	rm -f $(CORE)

.PHONY: all check clean
