CC ?= cc
LRC := ../../..
include ../../sample_objdir.mk
CFLAGS += -O1 -g1 -std=c89 -pedantic -Wall -Wextra -Werror -Wframe-larger-than=2048 -I$(LRC)/include
ifneq ($(findstring clang,$(shell $(CC) --version 2>/dev/null)),)
CFLAGS += -Wno-c99-extensions -Wno-c11-extensions
endif
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
ifneq ($(findstring undefined,$(SANITIZER)),)
CFLAGS += -fno-sanitize-recover=undefined
endif
LDFLAGS += -fsanitize=$(SANITIZER)
endif
TARGETS := rtmp_chunk_test$(EXE) rtmp_handshake_test$(EXE) rtmp_receive_test$(EXE) rtmp_command_test$(EXE) rtmp_reply_test$(EXE) rtmp_publish_test$(EXE) rtmp_control_test$(EXE) rtmp_session_test$(EXE) rtmp_socket_test$(EXE) rtmp_socket_native_test$(EXE) rtmp_connect_test$(EXE) rtmp_connect_select_test$(EXE)
TARGETS += rtmp_resolve_test$(EXE)
TARGETS += rtmp_resolve_native_test$(EXE)
TARGETS += rtmps_socket_test$(EXE)
TARGETS += rtmp_client_test$(EXE) rtmp_client_native_test$(EXE)
all: $(TARGETS)
rtmp_resolve_test$(EXE): rtmp_resolve_test.c $(LRC)/net/net_resolve.c $(LRC)/include/net/net_resolve.h
	$(CC) $(CFLAGS) -D_GNU_SOURCE -o $@ $< $(LDFLAGS)
rtmp_connect_test$(EXE): rtmp_connect_test.c $(LRC)/net/net_socket.c $(LRC)/include/net/net_socket.h
	$(CC) $(CFLAGS) -D_GNU_SOURCE -Wno-unused-function -Wno-unused-parameter -ffunction-sections -fdata-sections -o $@ $< $(LDFLAGS) -Wl,--gc-sections $(NETWORK_LIBS)
rtmp_connect_select_test$(EXE): rtmp_connect_test.c $(LRC)/net/net_socket.c $(LRC)/include/net/net_socket.h
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DCONNECT_FORCE_SELECT -Wno-unused-function -Wno-unused-parameter -ffunction-sections -fdata-sections -o $@ $< $(LDFLAGS) -Wl,--gc-sections $(NETWORK_LIBS)
RTMP := $(LRC)/net/net_rtmp.c
RTMP_SESSION := -DNET_RTMP_ONLY -DNET_RTMP_WITH_SESSION -DNET_RTMP_WITH_HANDSHAKE -DNET_RTMP_WITH_CHUNK \
 -DNET_RTMP_WITH_RECEIVE -DNET_RTMP_WITH_PUBLISH -DNET_RTMP_WITH_COMMAND -DNET_RTMP_WITH_REPLY -DNET_RTMP_WITH_CONTROL
SESSION := $(RTMP)
CLIENT := $(LRC)/net/net_resolve.c
FLV := $(LRC)/formats/flv/rflv_mux.c
rtmp_session_test$(EXE): rtmp_session_test.c $(SESSION) $(FLV) $(LRC)/include/formats/rflv_mux.h $(wildcard $(LRC)/include/net/net_rtmp*.h)
	$(CC) $(CFLAGS) $(RTMP_SESSION) -o $@ rtmp_session_test.c $(SESSION) $(FLV) $(LDFLAGS)
rtmp_socket_test$(EXE): rtmp_socket_test.c $(RTMP) $(wildcard $(LRC)/include/net/net_rtmp*.h)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -o $@ rtmp_socket_test.c $(LDFLAGS)
rtmps_socket_test$(EXE): rtmp_socket_test.c $(RTMP) $(LRC)/include/net/net_socket_ssl.h $(wildcard $(LRC)/include/net/net_rtmp*.h)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DHAVE_SSL -o $@ rtmp_socket_test.c $(LDFLAGS)
NETWORK := $(LRC)/net/net_socket.c $(LRC)/net/net_compat.c $(LRC)/features/features_cpu.c $(LRC)/string/stdstring.c $(LRC)/string/rstrtod.c $(LRC)/compat/compat_strl.c $(LRC)/compat/compat_posix_string.c $(LRC)/encodings/encoding_utf.c $(LRC)/time/rtime.c
NETWORK_OBJS := $(call sample_objs,$(NETWORK:.c=.o))
TLS_SRC := $(LRC)/net/net_socket_ssl_retro.c $(LRC)/crypto/crypto.c $(LRC)/crypto/kdf.c $(LRC)/crypto/pk.c $(LRC)/crypto/x509.c \
 $(LRC)/hash/lrc_hash.c $(LRC)/utils/md5.c $(LRC)/encodings/encoding_base64.c \
 $(LRC)/streams/file_stream.c $(LRC)/vfs/vfs_implementation.c $(LRC)/file/file_path.c \
 $(LRC)/file/file_path_io.c $(LRC)/compat/fopen_utf8.c $(LRC)/rthreads/retro_eventcount.c
TLS_OBJS := $(call sample_objs,$(TLS_SRC:.c=.o))
$(TLS_OBJS): CFLAGS += -DHAVE_SSL -DHAVE_RETROSSL -DHAVE_CRYPTO -DHAVE_THREADS
NETWORK_LIBS := -lm $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),-lws2_32 -lwinmm,)
RESOLVE_THREAD_OBJ := $(call sample_objs,$(LRC)/rthreads/rthreads.o)
$(RESOLVE_THREAD_OBJ): $(LRC)/rthreads/rthreads.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -pedantic -Werror,$(CFLAGS)) -D_GNU_SOURCE -DHAVE_THREADS -c -o $@ $<
rtmp_resolve_native_test$(EXE): rtmp_resolve_native_test.c $(LRC)/net/net_resolve.c $(LRC)/include/net/net_resolve.h $(RESOLVE_THREAD_OBJ) $(NETWORK_OBJS)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DHAVE_THREADS -o $@ $< $(LRC)/net/net_resolve.c $(RESOLVE_THREAD_OBJ) $(NETWORK_OBJS) $(LDFLAGS) $(NETWORK_LIBS) $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),,-pthread)
rtmp_socket_native_test$(EXE): rtmp_socket_native_test.c $(SESSION) $(FLV) $(LRC)/include/formats/rflv_mux.h $(NETWORK_OBJS) $(RESOLVE_THREAD_OBJ) $(LRC)/net/net_resolve.c $(LRC)/include/net/net_resolve.h $(wildcard $(LRC)/include/net/net_rtmp*.h)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DHAVE_THREADS $(RTMP_SESSION) -DNET_RTMP_WITH_SOCKET -o $@ rtmp_socket_native_test.c $(SESSION) $(FLV) $(LRC)/net/net_resolve.c $(RESOLVE_THREAD_OBJ) $(NETWORK_OBJS) $(LDFLAGS) $(NETWORK_LIBS) $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),,-pthread)
rtmps_socket_native_test$(EXE): rtmp_socket_native_test.c $(SESSION) $(FLV) $(LRC)/include/formats/rflv_mux.h $(NETWORK_OBJS) $(TLS_OBJS) $(RESOLVE_THREAD_OBJ) $(LRC)/net/net_resolve.c $(LRC)/include/net/net_resolve.h $(LRC)/include/net/net_socket_ssl.h $(wildcard $(LRC)/include/net/net_rtmp*.h)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DHAVE_THREADS -DHAVE_SSL -DHAVE_RETROSSL -DHAVE_CRYPTO $(RTMP_SESSION) -DNET_RTMP_WITH_SOCKET -o $@ rtmp_socket_native_test.c $(SESSION) $(FLV) $(LRC)/net/net_resolve.c $(RESOLVE_THREAD_OBJ) $(NETWORK_OBJS) $(TLS_OBJS) $(LDFLAGS) $(NETWORK_LIBS) $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),,-pthread)
rtmp_client_test$(EXE): rtmp_client_test.c $(CLIENT) $(SESSION) $(NETWORK_OBJS) $(wildcard $(LRC)/include/net/net_rtmp*.h)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DHAVE_THREADS -o $@ $< $(CLIENT) $(SESSION) $(NETWORK_OBJS) $(LDFLAGS) $(NETWORK_LIBS) $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),,-pthread)
rtmp_client_native_test$(EXE): rtmp_client_native_test.c rtmp_socket_native_test.c $(CLIENT) $(SESSION) $(FLV) $(NETWORK_OBJS) $(RESOLVE_THREAD_OBJ) $(wildcard $(LRC)/include/net/net_rtmp*.h)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DHAVE_THREADS -o $@ $< $(CLIENT) $(SESSION) $(FLV) $(RESOLVE_THREAD_OBJ) $(NETWORK_OBJS) $(LDFLAGS) $(NETWORK_LIBS) $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),,-pthread)
rtmps_client_native_test$(EXE): rtmp_client_native_test.c rtmp_socket_native_test.c $(CLIENT) $(SESSION) $(FLV) $(NETWORK_OBJS) $(TLS_OBJS) $(RESOLVE_THREAD_OBJ) $(wildcard $(LRC)/include/net/net_rtmp*.h)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -DHAVE_THREADS -DHAVE_SSL -DHAVE_RETROSSL -DHAVE_CRYPTO -o $@ $< $(CLIENT) $(SESSION) $(FLV) $(RESOLVE_THREAD_OBJ) $(NETWORK_OBJS) $(TLS_OBJS) $(LDFLAGS) $(NETWORK_LIBS) $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),,-pthread)
$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(filter-out -pedantic -Werror,$(CFLAGS)) -D_GNU_SOURCE -c -o $@ $<
rtmp_control_test$(EXE): rtmp_control_test.c $(RTMP) $(LRC)/include/net/net_rtmp_control.h
	$(CC) $(CFLAGS) -DNET_RTMP_ONLY -DNET_RTMP_WITH_CONTROL -DNET_RTMP_WITH_RECEIVE -o $@ rtmp_control_test.c $(RTMP) $(LDFLAGS)
rtmp_chunk_test$(EXE): rtmp_chunk_test.c $(RTMP) $(LRC)/include/net/net_rtmp_chunk.h
	$(CC) $(CFLAGS) -DNET_RTMP_ONLY -DNET_RTMP_WITH_CHUNK -o $@ rtmp_chunk_test.c $(RTMP) $(LDFLAGS)
rtmp_handshake_test$(EXE): rtmp_handshake_test.c $(RTMP) $(LRC)/include/net/net_rtmp_handshake.h $(LRC)/include/net/net_rtmp_chunk.h
	$(CC) $(CFLAGS) -DNET_RTMP_ONLY -DNET_RTMP_WITH_HANDSHAKE -o $@ rtmp_handshake_test.c $(RTMP) $(LDFLAGS)
rtmp_receive_test$(EXE): rtmp_receive_test.c $(RTMP) $(LRC)/include/net/net_rtmp_receive.h $(LRC)/include/net/net_rtmp_chunk.h
	$(CC) $(CFLAGS) -DNET_RTMP_ONLY -DNET_RTMP_WITH_RECEIVE -o $@ rtmp_receive_test.c $(RTMP) $(LDFLAGS)
rtmp_command_test$(EXE): rtmp_command_test.c $(RTMP) $(LRC)/include/net/net_rtmp_command.h $(LRC)/include/net/net_rtmp_chunk.h
	$(CC) $(CFLAGS) -DNET_RTMP_ONLY -DNET_RTMP_WITH_COMMAND -o $@ rtmp_command_test.c $(RTMP) $(LDFLAGS)
rtmp_reply_test$(EXE): rtmp_reply_test.c $(RTMP) $(LRC)/include/net/net_rtmp_reply.h $(LRC)/include/net/net_rtmp_chunk.h
	$(CC) $(CFLAGS) -DNET_RTMP_ONLY -DNET_RTMP_WITH_REPLY -o $@ rtmp_reply_test.c $(RTMP) $(LDFLAGS)
PUBLISH := $(RTMP)
PUBLISH_HEADERS := $(LRC)/include/net/net_rtmp_publish.h $(LRC)/include/net/net_rtmp_command.h $(LRC)/include/net/net_rtmp_reply.h $(LRC)/include/net/net_rtmp_receive.h $(LRC)/include/net/net_rtmp_chunk.h
rtmp_publish_test$(EXE): rtmp_publish_test.c $(PUBLISH) $(PUBLISH_HEADERS)
	$(CC) $(CFLAGS) -DNET_RTMP_ONLY -DNET_RTMP_WITH_PUBLISH -DNET_RTMP_WITH_COMMAND -DNET_RTMP_WITH_REPLY -o $@ rtmp_publish_test.c $(PUBLISH) $(LDFLAGS)
check: all
	$(RUNNER) ./rtmp_client_test$(EXE)
	$(RUNNER) ./rtmp_resolve_test$(EXE)
	$(RUNNER) ./rtmp_resolve_native_test$(EXE)
	$(RUNNER) ./rtmp_connect_test$(EXE)
	$(RUNNER) ./rtmp_connect_select_test$(EXE)
	$(RUNNER) ./rtmp_chunk_test$(EXE)
	$(RUNNER) ./rtmp_handshake_test$(EXE)
	$(RUNNER) ./rtmp_receive_test$(EXE)
	$(RUNNER) ./rtmp_command_test$(EXE)
	$(RUNNER) ./rtmp_reply_test$(EXE)
	$(RUNNER) ./rtmp_publish_test$(EXE)
	$(RUNNER) ./rtmp_control_test$(EXE)
	$(RUNNER) ./rtmp_session_test$(EXE)
	$(RUNNER) ./rtmp_socket_test$(EXE)
	$(RUNNER) ./rtmps_socket_test$(EXE)
	python3 run.py --runner "$(RUNNER)" ./rtmp_chunk_test$(EXE)
	python3 receive.py --runner "$(RUNNER)" ./rtmp_receive_test$(EXE)
	python3 command.py --runner "$(RUNNER)" ./rtmp_command_test$(EXE)
	python3 reply.py --runner "$(RUNNER)" ./rtmp_reply_test$(EXE)
peer-check: all
	python3 peer.py --runner "$(RUNNER)" --receive-binary ./rtmp_receive_test$(EXE) --command-binary ./rtmp_command_test$(EXE) --reply-binary ./rtmp_reply_test$(EXE) ./rtmp_handshake_test$(EXE)
	python3 session_peer.py --runner "$(RUNNER)" ./rtmp_session_test$(EXE)
	python3 session_peer.py --runner "$(RUNNER)" --socket-binary ./rtmp_socket_native_test$(EXE) ./rtmp_session_test$(EXE)
	python3 media_peer.py --runner "$(RUNNER)" ./rtmp_socket_native_test$(EXE)
	python3 media_peer.py --runner "$(RUNNER)" --mux ./rtmp_socket_native_test$(EXE)
	python3 media_peer.py --runner "$(RUNNER)" --caps --mux ./rtmp_client_native_test$(EXE)
	python3 media_peer.py --runner "$(RUNNER)" --codec av1 --caps --mux ./rtmp_client_native_test$(EXE)
clean:
	rm -f rtmp_client_test rtmp_client_test.exe rtmp_client_native_test rtmp_client_native_test.exe rtmps_client_native_test rtmps_client_native_test.exe
	rm -f rtmps_socket_native_test rtmps_socket_native_test.exe
	rm -f rtmps_socket_test rtmps_socket_test.exe
	rm -f rtmp_resolve_test rtmp_resolve_test.exe
	rm -f rtmp_resolve_native_test rtmp_resolve_native_test.exe
	rm -rf $(SAMPLE_OBJDIR)
	rm -f rtmp_chunk_test rtmp_chunk_test.exe rtmp_handshake_test rtmp_handshake_test.exe
	rm -f rtmp_receive_test rtmp_receive_test.exe
	rm -f rtmp_command_test rtmp_command_test.exe
	rm -f rtmp_reply_test rtmp_reply_test.exe
	rm -f rtmp_publish_test rtmp_publish_test.exe
	rm -f rtmp_control_test rtmp_control_test.exe
	rm -f rtmp_session_test rtmp_session_test.exe
	rm -f rtmp_socket_test rtmp_socket_test.exe
	rm -f rtmp_socket_native_test rtmp_socket_native_test.exe
	rm -f rtmp_connect_test rtmp_connect_test.exe rtmp_connect_select_test rtmp_connect_select_test.exe
.PHONY: all check peer-check clean
