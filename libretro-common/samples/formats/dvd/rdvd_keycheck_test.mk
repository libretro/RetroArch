KEYCHECK_TARGET := rdvd_keycheck_test$(EXE)
KEYCHECK_SOURCES := ../../../formats/dvd/rdvd_keycheck.c ../../../formats/dvd/rdvd_css.c ../../../formats/mpeg1/rmpeg1_ps.c ../../../formats/mpeg1/rmpeg1_video.c rdvd_keycheck_test.c
$(KEYCHECK_TARGET): $(KEYCHECK_SOURCES) ../../../include/formats/rdvd_keycheck.h ../../../include/formats/rmpeg1_video.h rdvd_keycheck_vectors.h
	$(CC) -std=c89 -pedantic-errors -Wall -Wextra -Werror -I../../../include $(CFLAGS) $(KEYCHECK_SOURCES) -o $@ $(LDFLAGS)

check-keycheck: $(KEYCHECK_TARGET)
	./$(KEYCHECK_TARGET)
.PHONY: check-keycheck
