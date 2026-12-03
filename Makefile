.POSIX:

CC = cc
# Xwayland runs X11 programs. To build without it: make XWAYLAND= XLIBS=
XWAYLAND = -DXWAYLAND
XLIBS = xcb
PKGS = wlroots-0.20 wayland-server xkbcommon libinput fuse3 $(XLIBS)
LAYER_HEADER = wlr-layer-shell-unstable-v1-protocol.h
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

mitos: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): mitos.h Makefile $(LAYER_HEADER)

.c.o:
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $<

$(LAYER_HEADER): protocols/wlr-layer-shell-unstable-v1.xml
	wayland-scanner server-header protocols/wlr-layer-shell-unstable-v1.xml $@

compile_flags.txt: Makefile
	printf '%s\n' $(CPPFLAGS) $(CFLAGS) > $@

clean:
	rm -f mitos $(OBJ) $(LAYER_HEADER)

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
