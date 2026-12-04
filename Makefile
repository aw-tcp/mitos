.POSIX:

CC = cc
# Xwayland runs X11 programs. To build without it: make XWAYLAND= XLIBS=
XWAYLAND = -DXWAYLAND
XLIBS = xcb
PKGS = wlroots-0.20 wayland-server xkbcommon libinput fuse3 $(XLIBS)
LAYER_HEADER = wlr-layer-shell-unstable-v1-protocol.h
# wlroots has no pointer-warp: the interface code is generated and linked in.
WARP_HEADER = pointer-warp-v1-protocol.h
WARP_CODE = pointer-warp-v1-protocol.c
WARP_OBJ = pointer-warp-v1-protocol.o
CPPFLAGS = -I. -DWLR_USE_UNSTABLE $(XWAYLAND) $$(pkg-config --cflags $(PKGS))
CFLAGS = -Wall -Wextra
LDFLAGS =
LDLIBS = $$(pkg-config --libs $(PKGS))
OBJ = main.o output.o window.o layout.o scratchpad.o workspace.o layer.o lock.o \
	input.o command.o control.o

PREFIX = /usr/local
BINDIR = $(PREFIX)/bin
SESSIONDIR = $(PREFIX)/share/wayland-sessions

.PHONY: clean install

mitos: $(OBJ) $(WARP_OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(WARP_OBJ) $(LDLIBS)

$(OBJ): mitos.h Makefile $(LAYER_HEADER) $(WARP_HEADER)

.c.o:
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $<

$(LAYER_HEADER): protocols/wlr-layer-shell-unstable-v1.xml
	wayland-scanner server-header protocols/wlr-layer-shell-unstable-v1.xml $@

$(WARP_HEADER): protocols/pointer-warp-v1.xml
	wayland-scanner server-header protocols/pointer-warp-v1.xml $@

$(WARP_CODE): protocols/pointer-warp-v1.xml
	wayland-scanner private-code protocols/pointer-warp-v1.xml $@

$(WARP_OBJ): $(WARP_CODE)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $(WARP_CODE)

compile_flags.txt: Makefile
	printf '%s\n' $(CPPFLAGS) $(CFLAGS) > $@

clean:
	rm -f mitos $(OBJ) $(LAYER_HEADER) $(WARP_HEADER) $(WARP_CODE) $(WARP_OBJ)

install: mitos
	mkdir -p "$(DESTDIR)$(BINDIR)"
	cp mitos "$(DESTDIR)$(BINDIR)/mitos"
	chmod 755 "$(DESTDIR)$(BINDIR)/mitos"
	mkdir -p "$(DESTDIR)/etc/mitos"
	if test ! -f "$(DESTDIR)/etc/mitos/init"; then \
		cp init "$(DESTDIR)/etc/mitos/init" && \
		chmod 755 "$(DESTDIR)/etc/mitos/init"; \
	fi
	mkdir -p "$(DESTDIR)$(SESSIONDIR)"
	cp mitos.desktop "$(DESTDIR)$(SESSIONDIR)/mitos.desktop"
	chmod 644 "$(DESTDIR)$(SESSIONDIR)/mitos.desktop"
