CC      ?= gcc
PREFIX  ?= /usr
CFLAGS  ?= -O2 -g
TESTING ?=
WARN    := -Wall -Wextra -Werror -Wno-unused-parameter
PKGS    := gio-2.0 gio-unix-2.0

CFLAGS += $(WARN) $(shell pkg-config --cflags $(PKGS)) $(TESTING_CFLAGS)
LDLIBS := $(shell pkg-config --libs $(PKGS)) -lpam

SRCS := src/main.c src/worker.c
HDRS := src/compat.h

all: sddm-gnome-compat

sddm-gnome-compat: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDLIBS)

# Host protocol tests need the test-mode worker (non-root only; see
# worker.c). Production builds must NOT define COMPAT_TESTING.
test-build: TESTING_CFLAGS := -DCOMPAT_TESTING
test-build: clean sddm-gnome-compat

clean:
	rm -f sddm-gnome-compat

install: sddm-gnome-compat
	install -Dm755 sddm-gnome-compat $(DESTDIR)$(PREFIX)/libexec/sddm-gnome-compat
	install -Dm644 packaging/sddm-gnome-compat.service \
		$(DESTDIR)$(PREFIX)/lib/systemd/system/sddm-gnome-compat.service
	install -Dm644 packaging/org.gnome.DisplayManager.conf \
		$(DESTDIR)$(PREFIX)/share/dbus-1/system.d/org.gnome.DisplayManager.conf
	install -Dm644 packaging/pam.d/sddm-gnome-unlock-password \
		$(DESTDIR)$(PREFIX)/lib/pam.d/sddm-gnome-unlock-password
	install -Dm644 packaging/pam.d/sddm-gnome-unlock-fingerprint \
		$(DESTDIR)$(PREFIX)/lib/pam.d/sddm-gnome-unlock-fingerprint
	install -d $(DESTDIR)$(PREFIX)/share/doc/sddm-for-gnome
	install -m0644 RESEARCH.md README.md \
		$(DESTDIR)$(PREFIX)/share/doc/sddm-for-gnome/

# Integrated subsystem test binary (Stage 3): production bridge +
# embedded GLib subsystem from the fork dev tree, test-PAM worker.
# Requires fork/work/dev prepared via:
#   ./fork/extract.sh && cp -a fork/work/src fork/work/dev
integrated-test-build:
	@test -d fork/work/dev || { echo "fork/work/dev missing: run ./fork/extract.sh && cp -a fork/work/src fork/work/dev && patch -d fork/work/dev -p1 < fork/patches/fork/1000-gnome-compat-channels.patch" >&2; exit 1; }
	cmake -S tests/integrated -B fork/work/integrated-build -DFORK_SRC=$(CURDIR)/fork/work/dev
	cmake --build fork/work/integrated-build
	cp fork/work/integrated-build/sddm-gnome-integrated-test ./sddm-gnome-integrated-test

.PHONY: all clean install test-build integrated-test-build
