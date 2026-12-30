CC ?= cc
TARGET := mtp_server_test
CPPFLAGS += -I../../include
CFLAGS ?= -O2 -Wall -Wextra -std=c89

ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
endif

all: $(TARGET)

$(TARGET): mtp_server_test.c ../../mtp/mtp_server.c ../../include/mtp/mtp_server.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ mtp_server_test.c ../../mtp/mtp_server.c $(LDLIBS)

.PHONY: all check clean
check: $(TARGET)
	./$(TARGET)

clean:
	$(RM) $(TARGET) $(TARGET).exe
