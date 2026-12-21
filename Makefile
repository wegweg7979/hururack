CC     ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE -fno-math-errno
LDLIBS ?= -lm -ldl

PREFIX    ?= $(HOME)/.local
BINDIR    ?= $(PREFIX)/bin
CONFDIR   ?= $(HOME)/.config/hururack

SRC  = src/hururack_scan.c src/hururack_state.c src/hururack_emit.c
HDRS = src/hururack_scan.h src/hururack_state.h src/hururack_emit.h src/ladspa_min.h

all: hururack tools/rack_check

hururack: src/hururack_cli.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -Isrc -o $@ src/hururack_cli.c $(SRC) $(LDLIBS)

# Scanner + state + emitter checks, and a 3-node chain against a private
# PipeWire host is in bin/chain-check; ctl dry run in bin/ctl-check.
tools/rack_check: tools/rack_check.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -Isrc -o $@ tools/rack_check.c $(SRC) $(LDLIBS)

install: all
	install -Dm755 hururack $(BINDIR)/hururack
	install -Dm755 bin/hururack-ctl $(BINDIR)/hururack-ctl
	mkdir -p $(CONFDIR)
	@[ -f $(CONFDIR)/rack.conf ] || ./hururack init >/dev/null || true

clean:
	rm -f hururack tools/rack_check tests/fixture_ladspa.so
	rm -rf build

# Hermetic fixture LADSPA plugin for rack_check (interleaved ports,
# awkward names) so scanner/emitter checks do not depend on the
# plugins installed on the machine running them.
tests/fixture_ladspa.so: tests/fixture_ladspa.c $(HDRS)
	$(CC) $(CFLAGS) -fPIC -shared -Isrc -o $@ $<

check: all tests/fixture_ladspa.so
	HURURACK_FIXTURE_SO=$(CURDIR)/tests/fixture_ladspa.so ./tools/rack_check
	bash bin/ctl-check
	bash bin/chain-check

DATADIR   ?= $(PREFIX)/share
APPDIR    ?= $(DATADIR)/applications
ICONDIR   ?= $(DATADIR)/icons/hicolor/scalable/apps

gui:
	./bin/gui-build

gui-test:
	./bin/gui-test

install-gui: gui
	install -d $(BINDIR) $(APPDIR) $(ICONDIR)
	install -m 755 build/hururack-gui $(BINDIR)/hururack-gui
	install -m 644 pkgbuild/hururack-gui.desktop $(APPDIR)/hururack-gui.desktop
	install -m 644 pkgbuild/hururack-gui.svg $(ICONDIR)/hururack-gui.svg

.PHONY: all install gui gui-test install-gui clean check
