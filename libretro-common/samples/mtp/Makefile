CC ?= cc
CPPFLAGS += -I../../include
CFLAGS ?= -O2 -Wall -Wextra -std=c89

all: mtp_server_test

mtp_server_test: mtp_server_test.c ../../mtp/mtp_server.c ../../include/mtp/mtp_server.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ mtp_server_test.c ../../mtp/mtp_server.c $(LDLIBS)

.PHONY: all check clean
check: mtp_server_test
	./mtp_server_test

clean:
	$(RM) mtp_server_test mtp_server_test.exe
