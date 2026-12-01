# RGUI composing its menu frame straight into a video driver's loan:
# the shipping compose, loan and publish functions of
# menu/drivers/rgui.c, written out by extract.py, against a stand-in
# loan at a padded pitch that holds different garbage every time.

TARGET    := rgui_menu_loan_test
REPO_ROOT := ../../..
RGUI      := $(REPO_ROOT)/menu/drivers/rgui.c
PYTHON    ?= python3
INCS      := $(TARGET)_types.inc $(TARGET)_functions.inc
CFLAGS    += -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
             -std=c89 -pedantic -Wno-long-long \
             -Werror=declaration-after-statement \
             -Werror=implicit-function-declaration -g1 -O1 \
             -I. -I$(REPO_ROOT) -I$(REPO_ROOT)/libretro-common/include
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)
$(INCS): extract.py $(RGUI)
	$(PYTHON) extract.py $(RGUI) $(TARGET)_types.inc $(TARGET)_functions.inc
$(TARGET): $(TARGET).c $(INCS)
	$(CC) $(CFLAGS) -o $@ $(TARGET).c $(LDFLAGS) $(LDLIBS)
check: $(TARGET)
	$(RUNNER) ./$(TARGET)
clean:
	rm -f $(TARGET) $(TARGET).exe $(INCS)
.PHONY: all check clean
