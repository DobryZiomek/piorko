# piórko - budowanie: make, instalacja: make install PREFIX=$HOME/.local
# SPDX-License-Identifier: GPL-3.0-only

PREFIX   = /usr/local
# flagi ze środowiska mają pierwszeństwo, bo tak podają je dystrybucje
CFLAGS  ?= -O2 -fno-asynchronous-unwind-tables
LDFLAGS ?= -Wl,--as-needed -s

FLAGS = -std=c11 -D_GNU_SOURCE -Wall -Wextra -ffunction-sections -fdata-sections $(CPPFLAGS) $(CFLAGS)
LINK  = $(LDFLAGS) -Wl,--gc-sections
# szybkość liczy się w analizatorze i rysowaniu; reszta ma być mała
QUICK = -O2
SMALL = -Os
FAST  = src/term.c src/draw.c
SRC   = src/main.c src/x.c src/font.c src/gfx.c src/png.c src/sel.c src/uni.c
HDR   = config.h src/piorko.h src/uni.h src/unitab.h src/keysym.h
TUI   = tui/tui.c src/uni.c
THDR  = tui/tui.h src/uni.h src/unitab.h
PROGS = bin/piorko bin/pk-pliki bin/pk-muzyka bin/pk-kalendarz bin/pk-yt bin/pk-obraz bin/pk-wideo

all: $(PROGS)

bin/piorko: $(FAST) $(SRC) $(HDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(QUICK) -c -o bin/term.o src/term.c
	$(CC) $(FLAGS) $(QUICK) -c -o bin/draw.o src/draw.c
	$(CC) $(FLAGS) $(SMALL) -o $@ $(SRC) bin/term.o bin/draw.o $(LINK) -lm
	@rm -f bin/term.o bin/draw.o

bin/pk-pliki: tui/pk-pliki.c $(TUI) $(THDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(SMALL) -o $@ tui/pk-pliki.c $(TUI) $(LINK)

bin/pk-muzyka: tui/pk-muzyka.c tui/tags.c tui/tags.h $(TUI) $(THDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(SMALL) -o $@ tui/pk-muzyka.c tui/tags.c $(TUI) $(LINK)

bin/pk-kalendarz: tui/pk-kalendarz.c $(TUI) $(THDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(SMALL) -o $@ tui/pk-kalendarz.c $(TUI) $(LINK)

bin/pk-yt: tui/pk-yt.c $(TUI) $(THDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(SMALL) -o $@ tui/pk-yt.c $(TUI) $(LINK)

bin/pk-obraz: tui/pk-obraz.c $(TUI) $(THDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(SMALL) -o $@ tui/pk-obraz.c $(TUI) $(LINK)

bin/pk-wideo: tui/pk-wideo
	@mkdir -p bin
	cp tui/pk-wideo $@
	chmod 755 $@

# tablice Unicode i klawiszy są w repozytorium; to polecenie tworzy je od nowa
tablice:
	python3 narzedzia/gen-tablice.py

# testy bez serwera X. PISMO to plik TTF o stałej szerokości znaków; bez niego
# test szuka pisma tak jak terminal. Tam, gdzie kompilator nie ma sanitizerów
# (musl): make test SAN=-O1
PISMO =
SAN   = -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined
RYS   = src/term.c src/draw.c src/font.c src/gfx.c src/png.c src/sel.c src/uni.c

test: bin/test-term bin/test-tui bin/test-rys
	bin/test-term
	bin/test-tui
	bin/test-rys $(PISMO)

bin/test-term: testy/test-term.c src/term.c src/uni.c $(HDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(SAN) -o $@ testy/test-term.c src/term.c src/uni.c

bin/test-tui: testy/test-tui.c tui/pk-kalendarz.c tui/tags.c tui/tags.h $(TUI) $(THDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(SAN) -o $@ testy/test-tui.c $(TUI)

bin/test-rys: testy/test-rys.c $(RYS) $(HDR)
	@mkdir -p bin
	$(CC) $(FLAGS) $(SAN) -o $@ testy/test-rys.c $(RYS) -lm

# porównanie z st: make pomiary ST=/ścieżka/do/st (potrzebne Xvfb, libX11 i libXtst)
ST = st
pomiary: all bin/tempo bin/okno bin/pusty
	sh testy/porownanie.sh $(ST)

bin/pusty: testy/pusty.c
	@mkdir -p bin
	$(CC) $(FLAGS) -O2 -o $@ testy/pusty.c

bin/tempo: testy/tempo.c
	@mkdir -p bin
	$(CC) $(FLAGS) -O2 -o $@ testy/tempo.c

bin/okno: testy/okno.c
	@mkdir -p bin
	$(CC) $(FLAGS) -O2 -o $@ testy/okno.c -lX11 -lXtst

MENU = $(DESTDIR)$(PREFIX)/share/applications
IKONY = $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps

install: all
	mkdir -p $(DESTDIR)$(PREFIX)/bin $(MENU) $(IKONY)
	install -m 755 $(PROGS) $(DESTDIR)$(PREFIX)/bin/
	install -m 644 zasoby/piorko.desktop $(MENU)/
	install -m 644 zasoby/piorko.svg $(IKONY)/

uninstall:
	for p in $(PROGS); do rm -f $(DESTDIR)$(PREFIX)/$$p; done
	rm -f $(MENU)/piorko.desktop $(IKONY)/piorko.svg

clean:
	rm -rf bin

.PHONY: all tablice test pomiary install uninstall clean
