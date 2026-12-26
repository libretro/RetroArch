TARGET := start_code_test
LIBRETRO_COMM_DIR := ../../..
CFLAGS += -Wall -pedantic -std=gnu89 -O1 -g1 -I$(LIBRETRO_COMM_DIR)/include
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
all: $(TARGET)
$(TARGET): $(TARGET).c $(LIBRETRO_COMM_DIR)/include/formats/start_code.h
	$(CC) $(CFLAGS) -o $@ $(TARGET).c $(LDFLAGS)
clean:
	rm -f $(TARGET) $(TARGET).exe
.PHONY: all clean
