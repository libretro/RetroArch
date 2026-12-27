include ../sample_objdir.mk

TARGETS  = http_test http_parse_test net_ifinfo net_upnp_test net_http_options_test

LIBRETRO_COMM_DIR := ../..

INCFLAGS = -I$(LIBRETRO_COMM_DIR)/include

ifeq ($(platform),)
platform = unix
ifeq ($(shell uname -a),)
   platform = win
else ifneq ($(findstring Darwin,$(shell uname -a)),)
   platform = osx
	arch = intel
ifeq ($(shell uname -p),powerpc)
	arch = ppc
endif
else ifneq ($(findstring MINGW,$(shell uname -a)),)
   platform = win
endif
endif

ifeq ($(DEBUG),1)
CFLAGS += -O0 -g1
else
CFLAGS += -O2
endif
CFLAGS += -Wall -pedantic -std=gnu99

HTTP_TEST_C = \
				  $(LIBRETRO_COMM_DIR)/net/net_http.c \
				  $(LIBRETRO_COMM_DIR)/net/net_compat.c \
				  $(LIBRETRO_COMM_DIR)/net/net_socket.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_strcasestr.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_posix_string.c \
				  $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
				  $(LIBRETRO_COMM_DIR)/encodings/encoding_base64.c \
				  $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
				  $(LIBRETRO_COMM_DIR)/file/file_path.c \
				  $(LIBRETRO_COMM_DIR)/file/file_path_io.c \
				  $(LIBRETRO_COMM_DIR)/lists/string_list.c \
				  $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
				  $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
				  $(LIBRETRO_COMM_DIR)/string/stdstring.c \
				  $(LIBRETRO_COMM_DIR)/time/rtime.c \
				  $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c \
				  $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
				  net_http_test.c

HTTP_TEST_OBJS := $(call sample_objs,$(HTTP_TEST_C:.c=.o))

HTTP_PARSE_TEST_C = \
				  $(LIBRETRO_COMM_DIR)/net/net_http.c \
				  $(LIBRETRO_COMM_DIR)/net/net_http_parse.c \
				  $(LIBRETRO_COMM_DIR)/net/net_compat.c \
				  $(LIBRETRO_COMM_DIR)/net/net_socket.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_strcasestr.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_posix_string.c \
				  $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
				  $(LIBRETRO_COMM_DIR)/encodings/encoding_base64.c \
				  $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
				  $(LIBRETRO_COMM_DIR)/file/file_path.c \
				  $(LIBRETRO_COMM_DIR)/file/file_path_io.c \
				  $(LIBRETRO_COMM_DIR)/lists/string_list.c \
				  $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
				  $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
				  $(LIBRETRO_COMM_DIR)/string/stdstring.c \
				  $(LIBRETRO_COMM_DIR)/time/rtime.c \
				  $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c \
				  $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
				  net_http_parse_test.c

HTTP_PARSE_TEST_OBJS := $(call sample_objs,$(HTTP_PARSE_TEST_C:.c=.o))

UPNP_TEST_C = \
				  $(LIBRETRO_COMM_DIR)/net/net_upnp.c \
				  $(LIBRETRO_COMM_DIR)/net/net_http.c \
				  $(LIBRETRO_COMM_DIR)/net/net_compat.c \
				  $(LIBRETRO_COMM_DIR)/net/net_socket.c \
				  $(LIBRETRO_COMM_DIR)/formats/xml/rxml.c \
				  $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_strcasestr.c \
				  $(LIBRETRO_COMM_DIR)/compat/compat_posix_string.c \
				  $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
				  $(LIBRETRO_COMM_DIR)/encodings/encoding_base64.c \
				  $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
				  $(LIBRETRO_COMM_DIR)/file/file_path.c \
				  $(LIBRETRO_COMM_DIR)/file/file_path_io.c \
				  $(LIBRETRO_COMM_DIR)/lists/string_list.c \
				  $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
				  $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
				  $(LIBRETRO_COMM_DIR)/string/stdstring.c \
				  $(LIBRETRO_COMM_DIR)/time/rtime.c \
				  $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c \
				  $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
				  net_upnp_test.c

UPNP_TEST_OBJS := $(call sample_objs,$(UPNP_TEST_C:.c=.o))

HTTP_OPTIONS_TEST_C = $(filter-out net_upnp_test.c $(LIBRETRO_COMM_DIR)/net/net_upnp.c \
				  $(LIBRETRO_COMM_DIR)/formats/xml/rxml.c,$(UPNP_TEST_C)) \
				  net_http_options_test.c

HTTP_OPTIONS_TEST_OBJS := $(call sample_objs,$(HTTP_OPTIONS_TEST_C:.c=.o))

NET_IFINFO_C = \
					$(LIBRETRO_COMM_DIR)/net/net_ifinfo.c \
					$(LIBRETRO_COMM_DIR)/net/net_compat.c \
					$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
					net_ifinfo_test.c

ifneq ($(findstring mingw,$(sample_machine)),)
NET_LIBS := -liphlpapi -lws2_32
endif

# The samples workflow passes SANITIZER=address,undefined to every
# sample dir.  Without this block the variable was accepted and
# ignored, so these targets built unsanitized while the workflow
# reported them as checked.
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

NET_IFINFO_OBJS := $(call sample_objs,$(NET_IFINFO_C:.c=.o))

.PHONY: all clean

all: $(TARGETS)

%.o: %.c
	$(CC) $(INCFLAGS) $< -c $(CFLAGS) -o $@

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(INCFLAGS) $< -c $(CFLAGS) -o $@

http_parse_test: $(HTTP_PARSE_TEST_OBJS)
	$(CC) $(INCFLAGS) $(HTTP_PARSE_TEST_OBJS) $(CFLAGS) $(NET_LIBS) -o $@

http_test: $(HTTP_TEST_OBJS)
	$(CC) $(INCFLAGS) $(HTTP_TEST_OBJS) $(CFLAGS) $(NET_LIBS) -o $@

net_upnp_test: $(UPNP_TEST_OBJS)
	$(CC) $(INCFLAGS) $(UPNP_TEST_OBJS) $(CFLAGS) -lpthread $(NET_LIBS) -o $@

net_http_options_test: $(HTTP_OPTIONS_TEST_OBJS)
	$(CC) $(INCFLAGS) $(HTTP_OPTIONS_TEST_OBJS) $(CFLAGS) -lpthread $(NET_LIBS) -o $@

net_ifinfo: $(NET_IFINFO_OBJS)
	$(CC) $(INCFLAGS) $(NET_IFINFO_OBJS) $(CFLAGS) $(NET_LIBS) -o $@

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -rf $(TARGETS) $(HTTP_TEST_OBJS) $(HTTP_PARSE_TEST_OBJS) $(NET_IFINFO_OBJS) $(UPNP_TEST_OBJS) $(HTTP_OPTIONS_TEST_OBJS)
