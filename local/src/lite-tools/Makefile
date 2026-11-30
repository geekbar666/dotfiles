# lite desktop tools in C (2026-11-29). `make install` builds and copies to ~/.local/bin.
CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-function -Wno-format-truncation
BIN = dsh menu-tui cal-tui wifi-tui bt-tui sound-tui run-tui system-prefs
DEST ?= $(HOME)/.local/bin

all: $(BIN)
%: %.c lt.h
	$(CC) $(CFLAGS) -o $@ $<
	strip $@
install: all
	for b in $(BIN); do install -m 755 $$b $(DEST)/$$b.new && mv -f $(DEST)/$$b.new $(DEST)/$$b; done
clean:
	rm -f $(BIN)
.PHONY: all install clean
