# lite desktop tools in C (2026-11-29). `make install` builds and copies to ~/.local/bin.
CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-function -Wno-format-truncation
BIN = dsh menu-tui cal-tui wifi-tui bt-tui sound-tui run-tui system-prefs notif-tui vpn-tui litebar claude-whip flash
DEST ?= $(HOME)/.local/bin

all: $(BIN)
# litebar: the top bar (waybar replacement, 2026-11-30). libpulse is declared in the source, so no -dev package for it.
PROTO = proto/wlr-layer-shell-unstable-v1.c proto/xdg-shell.c proto/cursor-shape-v1.c proto/tablet-unstable-v2.c proto/viewporter.c
proto/%.h: proto/%.xml
	wayland-scanner client-header $< $@
proto/%.c: proto/%.xml
	wayland-scanner private-code $< $@
litebar: litebar.c $(PROTO) $(PROTO:.c=.h)
	$(CC) $(CFLAGS) -o $@ litebar.c $(PROTO) $$(pkg-config --cflags --libs wayland-client fcft pixman-1 libsystemd libpng) -l:libpulse.so.0
	strip $@
# claude-whip: the whip overlay (C rewrite of the Electron app, 2026-11-30)
claude-whip: whip.c lt.h proto/wlr-layer-shell-unstable-v1.c proto/wlr-layer-shell-unstable-v1.h proto/xdg-shell.c proto/xdg-shell.h
	$(CC) $(CFLAGS) -o $@ whip.c proto/wlr-layer-shell-unstable-v1.c proto/xdg-shell.c $$(pkg-config --cflags --libs wayland-client pixman-1) -lm
	strip $@
system-prefs: system-prefs.c lt.h   # needs libm (colour picker, 2026-11-30)
	$(CC) $(CFLAGS) -o $@ $< -lm
	strip $@
%: %.c lt.h
	$(CC) $(CFLAGS) -o $@ $<
	strip $@
install: all
	for b in $(BIN); do install -m 755 $$b $(DEST)/$$b.new && mv -f $(DEST)/$$b.new $(DEST)/$$b; done
	install -m 755 vpn-state $(DEST)/vpn-state   # Python helper for vpn-tui (2026-12-03)
clean:
	rm -f $(BIN)
.PHONY: all install clean
# hover panel previews as PNGs (not installed): ./tip-preview DIR
tip-preview: tip-preview.c litebar.c $(PROTO) $(PROTO:.c=.h)
	$(CC) $(CFLAGS) -o $@ tip-preview.c $(PROTO) $$(pkg-config --cflags --libs wayland-client fcft pixman-1 libsystemd libpng) -l:libpulse.so.0
