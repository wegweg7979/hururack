CC     ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE -fno-math-errno
LDLIBS ?= -lm -ldl

PW_CFLAGS ?= $(shell pkg-config --cflags libpipewire-0.3 2>/dev/null)
PW_LIBS   ?= $(shell pkg-config --libs libpipewire-0.3 2>/dev/null || echo -lpipewire-0.3)
# tools/pwset needs PipeWire's development headers; a host without them
# still builds the CLI, the helper is just skipped with a note.
PW_HAVE := $(shell if [ -f /usr/include/pipewire-0.3/pipewire/pipewire.h ] || pkg-config --exists libpipewire-0.3 2>/dev/null; then echo 1; fi)

PREFIX    ?= $(HOME)/.local
BINDIR    ?= $(PREFIX)/bin
CONFDIR   ?= $(HOME)/.config/hururack

SRC  = src/hururack_scan.c src/hururack_state.c src/hururack_emit.c src/glue_clock.c
HDRS = src/hururack_scan.h src/hururack_state.h src/hururack_emit.h src/glue_clock.h src/ladspa_min.h

ifeq ($(PW_HAVE),1)
all: hururack tools/rack_check tools/pwset
else
all: hururack tools/rack_check pwset-skip
pwset-skip:
	@echo "note: tools/pwset skipped (pipewire-devel headers not found)"
endif

hururack: src/hururack_cli.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -Isrc -o $@ src/hururack_cli.c $(SRC) $(LDLIBS)

# Scanner + state + emitter checks, and a 3-node chain against a private
# PipeWire host is in bin/chain-check; ctl dry run in bin/ctl-check.
tools/rack_check: tools/rack_check.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -Isrc -o $@ tools/rack_check.c $(SRC) $(LDLIBS)

tools/pwset: tools/pwset.c
	$(CC) $(CFLAGS) $(PW_CFLAGS) -o $@ tools/pwset.c $(PW_LIBS)

install: all
	install -Dm755 hururack $(BINDIR)/hururack
	install -Dm755 bin/hururack-ctl $(BINDIR)/hururack-ctl
ifeq ($(PW_HAVE),1)
	[ ! -x tools/pwset ] || install -Dm755 tools/pwset $(BINDIR)/pwset
else
	@echo "note: pwset not installed (pipewire-devel headers not found)"
endif
	mkdir -p $(CONFDIR)
	@[ -f $(CONFDIR)/rack.conf ] || ./hururack init >/dev/null || true

clean:
	rm -f hururack tools/rack_check tools/pwset tests/fixture_ladspa.so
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

.PHONY: all install gui gui-test install-gui clean check pwset-skip
