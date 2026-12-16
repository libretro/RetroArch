CSS_TARGET := rdvd_css_test$(EXE)
CSS_SOURCES := ../../../formats/dvd/rdvd_css.c rdvd_css_test.c
CSS_HEADERS := ../../../include/formats/rdvd_css.h ../../../formats/dvd/rdvd_css_polynomials.h ../../../formats/dvd/rdvd_css_playerkeys.h rdvd_css_vectors.h

$(CSS_TARGET): $(CSS_SOURCES) $(CSS_HEADERS)
	$(CC) -std=c89 -pedantic-errors -Wall -Wextra -Werror -I../../../include $(CFLAGS) $(CSS_SOURCES) -o $@ $(LDFLAGS)

check-css: $(CSS_TARGET)
	./$(CSS_TARGET)

.PHONY: check-css
