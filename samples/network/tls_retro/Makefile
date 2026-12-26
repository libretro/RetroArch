ROOT   = ../../..
COMMON = $(ROOT)/libretro-common
CFLAGS ?= -O2 -g1
CPPFLAGS += -I$(COMMON)/include -DHAVE_SSL -DHAVE_RETROSSL -DHAVE_CRYPTO -D_GNU_SOURCE
SRC = tls_fetch.c $(COMMON)/net/net_socket_ssl_retro.c $(COMMON)/net/net_socket.c $(COMMON)/net/net_compat.c \
      $(COMMON)/crypto/crypto.c $(COMMON)/crypto/kdf.c $(COMMON)/crypto/pk.c $(COMMON)/crypto/x509.c \
      $(COMMON)/hash/lrc_hash.c $(COMMON)/utils/md5.c $(COMMON)/encodings/encoding_base64.c $(COMMON)/streams/file_stream.c \
      $(COMMON)/vfs/vfs_implementation.c $(COMMON)/file/file_path.c $(COMMON)/string/rstrtod.c \
      $(COMMON)/file/file_path_io.c $(COMMON)/features/features_cpu.c $(COMMON)/compat/compat_strl.c \
      $(COMMON)/compat/fopen_utf8.c \
      $(COMMON)/time/rtime.c $(COMMON)/string/stdstring.c $(COMMON)/encodings/encoding_utf.c
THR_SRC = tls_threads.c $(filter-out tls_fetch.c,$(SRC)) $(COMMON)/rthreads/rthreads.c \
      $(COMMON)/rthreads/retro_eventcount.c

# Winsock on Windows (MSYS2 / MinGW, or a cross build with a *-w64-mingw32 CC).
ifneq (,$(findstring mingw,$(shell $(CC) -dumpmachine))$(findstring MINGW,$(MSYSTEM))$(findstring Windows,$(OS)))
   LDLIBS += -lws2_32 -liphlpapi
endif

all: tls_fetch tls_http tls_threads

tls_partial: tls_partial.c $(COMMON)/net/net_socket_ssl_retro.c $(COMMON)/include/net/net_socket_ssl.h $(filter-out tls_fetch.c $(COMMON)/net/net_socket_ssl_retro.c,$(SRC))
	$(CC) $(CPPFLAGS) $(CFLAGS) tls_partial.c $(filter-out tls_fetch.c $(COMMON)/net/net_socket_ssl_retro.c,$(SRC)) $(LDLIBS) -o $@

tls_trust_preload: tls_trust_preload.c $(COMMON)/net/net_socket_ssl_retro.c $(COMMON)/include/net/net_socket_ssl.h $(filter-out tls_fetch.c $(COMMON)/net/net_socket_ssl_retro.c,$(SRC))
	$(CC) $(CPPFLAGS) $(CFLAGS) tls_trust_preload.c $(filter-out tls_fetch.c $(COMMON)/net/net_socket_ssl_retro.c,$(SRC)) $(LDLIBS) -o $@

tls_partial_flag: tls_partial.c $(COMMON)/net/net_socket_ssl_retro.c $(COMMON)/include/net/net_socket_ssl.h $(filter-out tls_threads.c $(COMMON)/net/net_socket_ssl_retro.c,$(THR_SRC))
	$(CC) $(CPPFLAGS) -DHAVE_THREADS -DTLS_CACHE_TEST_FLAG $(CFLAGS) tls_partial.c $(filter-out tls_threads.c $(COMMON)/net/net_socket_ssl_retro.c,$(THR_SRC)) $(LDLIBS) -lpthread -o $@

tls_partial_threads: tls_partial.c $(COMMON)/net/net_socket_ssl_retro.c $(COMMON)/include/net/net_socket_ssl.h $(filter-out tls_threads.c $(COMMON)/net/net_socket_ssl_retro.c,$(THR_SRC))
	$(CC) $(CPPFLAGS) -DHAVE_THREADS $(CFLAGS) tls_partial.c $(filter-out tls_threads.c $(COMMON)/net/net_socket_ssl_retro.c,$(THR_SRC)) $(LDLIBS) -lpthread -o $@

tls_fetch: tls_handshake_driver.h $(SRC)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SRC) $(LDLIBS) -o $@
# the same tool with no AES instructions to use, as on a 3DS or a Vita
tls_fetch_noaes: tls_handshake_driver.h $(SRC)
	$(CC) $(CPPFLAGS) -DAES_NO_X86 -DAES_NO_ARM $(CFLAGS) $(SRC) $(LDLIBS) -o $@
tls_bench: tls_bench.c $(filter-out tls_fetch.c,$(SRC))
	$(CC) $(CPPFLAGS) $(CFLAGS) tls_bench.c $(filter-out tls_fetch.c,$(SRC)) $(LDLIBS) -o $@
# one connection under ssl_socket_retro_configure()
tls_config: tls_handshake_driver.h tls_config.c $(filter-out tls_fetch.c,$(SRC))
	$(CC) $(CPPFLAGS) $(CFLAGS) tls_config.c $(filter-out tls_fetch.c,$(SRC)) $(LDLIBS) -o $@
tls_keyupdate: tls_keyupdate.c $(COMMON)/include/net/net_socket_ssl.h $(filter-out tls_fetch.c,$(SRC))
	$(CC) $(CPPFLAGS) $(CFLAGS) tls_keyupdate.c $(filter-out tls_fetch.c,$(SRC)) $(LDLIBS) -o $@
# net_http over the built-in client, as RetroArch's HTTP task drives it
HTTP_SRC = tls_http.c $(filter-out tls_fetch.c,$(SRC)) $(COMMON)/net/net_http.c \
      $(COMMON)/compat/compat_strcasestr.c $(COMMON)/compat/compat_posix_string.c \
      $(COMMON)/lists/string_list.c $(COMMON)/file/retro_dirent.c $(COMMON)/rthreads/rthreads.c \
      $(COMMON)/rthreads/retro_eventcount.c
tls_http: $(HTTP_SRC)
	$(CC) $(CPPFLAGS) -DHAVE_THREADS $(CFLAGS) $(HTTP_SRC) $(LDLIBS) -lpthread -o $@
# a server that goes silent mid-handshake, against a read bound short
# enough to test; SSL_BACKEND=mbed or bear runs it on a system mbedTLS
# or BearSSL instead of the built-in client
SSL_BACKEND ?= retro
STALL_BASE = tls_stall.c $(COMMON)/net/net_socket.c $(COMMON)/net/net_compat.c \
      $(COMMON)/features/features_cpu.c $(COMMON)/compat/compat_strl.c $(COMMON)/string/stdstring.c \
      $(COMMON)/encodings/encoding_utf.c $(COMMON)/rthreads/rthreads.c \
      $(COMMON)/rthreads/retro_eventcount.c $(COMMON)/file/file_path.c \
      $(COMMON)/time/rtime.c $(COMMON)/streams/file_stream.c $(COMMON)/vfs/vfs_implementation.c \
      $(COMMON)/file/file_path_io.c $(COMMON)/compat/fopen_utf8.c $(COMMON)/string/rstrtod.c
ifeq ($(SSL_BACKEND),mbed)
   STALL_SRC   = $(STALL_BASE) $(COMMON)/net/net_socket_ssl_mbed.c
   STALL_FLAGS = -I$(COMMON)/include -DHAVE_SSL -D_GNU_SOURCE
   STALL_LIBS  = -lmbedtls -lmbedx509 -lmbedcrypto
else ifeq ($(SSL_BACKEND),bear)
   STALL_SRC   = $(STALL_BASE) $(COMMON)/net/net_socket_ssl_bear.c $(COMMON)/encodings/encoding_base64.c
   STALL_FLAGS = -I$(COMMON)/include -DHAVE_SSL -DHAVE_BEARSSL -D_GNU_SOURCE
   STALL_LIBS  = -lbearssl
else
   STALL_SRC   = tls_stall.c $(filter-out tls_fetch.c,$(SRC)) $(COMMON)/rthreads/rthreads.c \
      $(COMMON)/rthreads/retro_eventcount.c
   STALL_FLAGS = $(CPPFLAGS)
endif
# BearSSL's bundle reader, the backend unit included
BEAR_ANCHORS_SRC = tls_bear_anchors.c $(filter-out tls_stall.c,$(STALL_BASE)) $(COMMON)/encodings/encoding_base64.c
tls_bear_anchors: $(BEAR_ANCHORS_SRC) $(COMMON)/net/net_socket_ssl_bear.c
	$(CC) -I$(COMMON)/include -DHAVE_SSL -DHAVE_BEARSSL -D_GNU_SOURCE $(CFLAGS) $(BEAR_ANCHORS_SRC) -lbearssl $(LDLIBS) -lpthread -o $@
HANDSHAKE_SRC = $(patsubst tls_stall.c,tls_handshake.c,$(STALL_SRC))
HANDSHAKE_IMPL = $(filter $(COMMON)/net/net_socket_ssl_%.c,$(HANDSHAKE_SRC))
tls_handshake: $(HANDSHAKE_SRC) tls_handshake_driver.h
	$(CC) $(STALL_FLAGS) -DHAVE_THREADS $(CFLAGS) $(filter-out $(HANDSHAKE_IMPL),$(HANDSHAKE_SRC)) $(STALL_LIBS) $(LDLIBS) -lpthread -o $@

tls_stall: $(STALL_SRC)
	$(CC) $(STALL_FLAGS) -DHAVE_THREADS -DSSL_SOCKET_IO_TIMEOUT_MS=500 $(CFLAGS) $(STALL_SRC) $(STALL_LIBS) $(LDLIBS) -lpthread -o $@
# a refused certificate reaches the verify hook, on the same backends
HOOK_SRC = $(patsubst tls_stall.c,tls_verify_hook.c,$(STALL_SRC))
tls_verify_hook: $(HOOK_SRC)
	$(CC) $(STALL_FLAGS) -DHAVE_THREADS $(CFLAGS) $(HOOK_SRC) $(STALL_LIBS) $(LDLIBS) -lpthread -o $@
tls_threads: $(THR_SRC)
	$(CC) $(CPPFLAGS) -DHAVE_THREADS $(CFLAGS) $(THR_SRC) $(LDLIBS) -lpthread -o $@
# one connection read on one thread and written on another (SSL_RETRO_DUPLEX)
DUP_SRC = tls_duplex.c $(filter-out tls_threads.c,$(THR_SRC))
tls_duplex: $(DUP_SRC) $(COMMON)/include/net/net_socket_ssl.h
	$(CC) $(CPPFLAGS) -DHAVE_THREADS $(CFLAGS) $(DUP_SRC) $(LDLIBS) -lpthread -o $@
clean:
	rm -f tls_partial_threads tls_partial_threads.exe
	rm -f tls_partial_flag tls_partial_flag.exe
	rm -f tls_handshake tls_handshake.exe
	rm -f tls_partial tls_partial.exe
	rm -f tls_trust_preload tls_trust_preload.exe
	rm -f tls_bear_anchors tls_bear_anchors.exe
	rm -f tls_verify_hook tls_verify_hook.exe tls_stall tls_stall.exe tls_fetch_noaes tls_fetch_noaes.exe tls_http tls_http.exe tls_fetch tls_fetch.exe tls_bench tls_bench.exe tls_keyupdate tls_keyupdate.exe tls_config tls_config.exe tls_threads tls_threads.exe tls_duplex tls_duplex.exe
.PHONY: all clean
