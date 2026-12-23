CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -pedantic
PREFIX  ?= /usr/local
BIN     ?= hdle

SRC = src/main.c src/buf.c src/term.c src/clip.c src/util.c
HDR = src/config.h src/buf.h src/term.h src/clip.h src/util.h

$(BIN): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN)

test: $(BIN)
	python3 tests/smoke.py ./$(BIN)

clean:
	rm -f $(BIN)

.PHONY: install uninstall test clean
