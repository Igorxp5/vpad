# vpad build system. GNU make only. C17, no C++.
#
# Toolchain: GCC major version 12 or newer (see the guard below). Override
# with `make CC=/path/to/gcc-16`.
#
# Options:
#   make            build the vpad daemon
#   make test       build and run the full test suite (alias: check)
#   make probe      build the headless SDL3 test tool (needs pkg-config sdl3)
#   make probe-tests  build tools and run only the SDL3 probe suite
#   make kernel   build the optional vpad_ctl kernel sink module into
#                 $(BUILD)/kernel (needs kernel headers; not required)
#   make package    build .deb, .rpm, Arch and kernel-module packages into
#                   $(BUILD)/dist (needs dpkg-deb, rpmbuild and/or makepkg;
#                   the kernel packages also want kmodtool; see packaging/)
#   make dist       build a source tarball into $(BUILD)/dist
#   make clean      remove build outputs
#   make install    install binary, example config, udev rules, systemd
#                   user service, sysusers file and group-setup helper
#                   (PREFIX, DESTDIR); with empty DESTDIR also runs
#                   systemd-sysusers, adds the installer/human users to
#                   the 'vpad' group and reloads udev
#   make uninstall  remove installed files
#
# Variables:
#   VERSION     release version; read from the VERSION file unless
#               overridden (command line or environment). Injected into
#               the binary as -DVPAD_VERSION.
#   BUILD       build directory (default: build); objects land in
#               $(BUILD)/objects, binaries in $(BUILD)/bin
#
# Flags:
#   WERROR=1   add -Werror (CI uses: make test WERROR=1)
#   SANITIZE=1 add address/undefined sanitizers

# Default to gcc-16; fall back to plain gcc when gcc-16 is not installed.
# The toolchain guard below still rejects any compiler that is not GCC 16.
ifeq ($(origin CC),default)
CC := gcc-16
endif
ifeq ($(CC),gcc-16)
ifeq ($(shell command -v gcc-16 2>/dev/null),)
CC := gcc
endif
endif

CSTD   ?= -std=c17
WARN   ?= -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wstrict-prototypes

CPPFLAGS += -D_GNU_SOURCE -DVPAD_VERSION=\"$(VERSION)\"
CFLAGS   += $(CSTD) $(WARN) -O2 -g -MMD -MP
LDFLAGS  +=
LDLIBS   +=

ifeq ($(WERROR),1)
CFLAGS += -Werror
endif

ifeq ($(SANITIZE),1)
CFLAGS  += -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

PREFIX  ?= /usr/local
DESTDIR ?=

# System integration files. udev never scans $(PREFIX)-relative paths
# under /usr/local, so the udev rule and sysusers fragment default to
# the admin directories every distro reads; the distro packaging
# overrides these to /usr/lib/... staging paths. With an empty DESTDIR
# (a real host install) `make install` additionally runs
# systemd-sysusers and reloads udev; staging builds skip that.
UDEV_RULES_DIR ?= /etc/udev/rules.d
SYSUSERS_DIR   ?= /etc/sysusers.d

# Release version: read from the VERSION file unless overridden on the
# command line or in the environment (`make VERSION=1.2.3`). Injected into
# the binary so `vpad --version` and the package metadata always match.
VERSION_FILE := $(shell sed -n '1p' VERSION 2>/dev/null)
VERSION ?= $(if $(VERSION_FILE),$(VERSION_FILE),0.0.0-unknown)

BUILD ?= build

# Output layout: objects (with .d dependency files) under
# $(BUILD)/objects, all binaries under $(BUILD)/bin. Packaging scripts
# point BUILD at a dedicated directory (e.g. build/pkg-deb) and follow
# the same layout.
OBJDIR := $(BUILD)/objects
BINDIR := $(BUILD)/bin

# ---------------------------------------------------------------------------
# Toolchain guard: $(CC) must be GCC with major version >= 12.
# Checked at parse time for every goal except a pure `clean`.
# ---------------------------------------------------------------------------
GOALS := $(if $(MAKECMDGOALS),$(MAKECMDGOALS),all)
ifneq ($(filter-out clean,$(GOALS)),)
CC_MACROS := $(shell $(CC) -E -dM -x c /dev/null 2>/dev/null)
CC_GNUC   := $(shell $(CC) -E -dM -x c /dev/null 2>/dev/null | \
	sed -n 's/^\#define __GNUC__ \([0-9][0-9]*\)$$/\1/p')
CC_CLANG  := $(findstring __clang__,$(CC_MACROS))
CC_MIN_OK := $(shell \
	[ -n '$(CC_GNUC)' ] && [ '$(CC_GNUC)' -ge 12 ] 2>/dev/null && echo yes)
ifneq ($(CC_CLANG),)
$(error Toolchain guard: compiler '$(CC)' defines __clang__. vpad requires \
GCC (major version 12 or newer), not clang. Build with e.g. \
'make CC=gcc-16'.)
else ifneq ($(CC_MIN_OK),yes)
$(error Toolchain guard: compiler '$(CC)' does not report GCC major \
version 12 or newer (found __GNUC__='$(CC_GNUC)'; the compiler may be \
missing). vpad requires GCC 12+; install it or build with e.g. \
'make CC=gcc-16'.)
endif
endif

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
# src/kernel/ holds the optional kernel sink module (vpad_ctl), built by
# kbuild through the `kernel` target below, never by this Makefile's
# rules; it must not match the userspace glob.
SRC      := $(filter-out src/kernel/%.c,$(wildcard src/*/*.c))
OBJ      := $(patsubst src/%.c,$(OBJDIR)/%.o,$(SRC))
MAIN_OBJ := $(OBJDIR)/core/main.o
LIB_OBJ  := $(filter-out $(MAIN_OBJ),$(OBJ))

TEST_SRC := $(wildcard tests/*.c)
TEST_OBJ := $(patsubst tests/%.c,$(OBJDIR)/tests/%.o,$(TEST_SRC))

# Shared uAPI header of the optional kernel sink module (src/kernel/).
CPPFLAGS += -I$(CURDIR)/src/kernel
KDIR ?= /lib/modules/$(shell uname -r)/build

# Kernel module staging: kbuild requires a Makefile/Kbuild inside the M=
# directory and writes all of its artifacts (.o, .mod, .ko, symvers)
# next to the sources there. The module sources live in src/kernel/;
# the `kernel` target stages them into $(KERNEL_BUILD) together with a
# generated Kbuild fragment, so nothing but sources stays in the tree.
KERNEL_SRC   := $(CURDIR)/src/kernel
KERNEL_BUILD := $(CURDIR)/$(BUILD)/kernel

PROBE    := $(BINDIR)/vpad-sdl3-probe
FAKE_BIN := $(BINDIR)/vpad-fake-source
SINKCTL  := $(BINDIR)/vpad-sink-ctl

# SDL3 is optional: it is only needed by the headless probe test tool.
PKG_CONFIG := pkg-config
SDL3_FOUND := $(shell $(PKG_CONFIG) --exists sdl3 2>/dev/null && echo yes)
SDL3_CFLAGS := $(shell $(PKG_CONFIG) --cflags sdl3 2>/dev/null)
SDL3_LIBS   := $(shell $(PKG_CONFIG) --libs sdl3 2>/dev/null)

# libudev is optional: with it, hotplug uses a udev monitor; without it,
# the inotify fallback is compiled in (docs/ARCHITECTURE.md §8.5).
UDEV_FOUND := $(shell $(PKG_CONFIG) --exists libudev 2>/dev/null && echo yes)
ifeq ($(UDEV_FOUND),yes)
CPPFLAGS += -DVPAD_HAVE_UDEV=1 $(shell $(PKG_CONFIG) --cflags libudev 2>/dev/null)
LDLIBS   += $(shell $(PKG_CONFIG) --libs libudev 2>/dev/null)
endif

# ---------------------------------------------------------------------------
# Targets
# ---------------------------------------------------------------------------
.PHONY: all test check clean install uninstall probe probe-tests fake-source sink-ctl package dist kernel

all: $(BINDIR)/vpad

$(BUILD):
	mkdir -p $(BUILD)

$(OBJDIR)/%.o: src/%.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -c -o $@ $<

$(OBJDIR)/tests/%.o: tests/%.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -c -o $@ $<

$(BINDIR)/vpad: $(OBJ)
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(BINDIR)/vpad-tests: $(LIB_OBJ) $(TEST_OBJ)
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

# Headless fake physical gamepad used by the gated integration tests.
# Creates a joystick-class uinput device ("vpad FakeSource ..."), presses
# a few controls and destroys it again. No SDL needed.
fake-source: $(FAKE_BIN)

$(FAKE_BIN): tests/tools/vpad-fake-source.c | $(BUILD)
	@mkdir -p $(BINDIR)
	$(CC) $(CPPFLAGS) $(filter-out -MMD -MP,$(CFLAGS)) -o $@ $< $(LDFLAGS) $(LDLIBS)

# Query/destroy tool for the optional vpad_ctl kernel sink: the gated
# tests use it to clean up persistent pads and to prove a pad survived a
# daemon restart (stable QUERY birth time) without kernel-log parsing.
sink-ctl: $(SINKCTL)

$(SINKCTL): tests/tools/vpad-sink-ctl.c | $(BUILD)
	@mkdir -p $(BINDIR)
	$(CC) $(CPPFLAGS) $(filter-out -MMD -MP,$(CFLAGS)) -o $@ $< $(LDFLAGS) $(LDLIBS)

# Headless SDL3 probe used by the test suite. Requires system SDL3 via
# pkg-config; fails early with a clear message when SDL3 is absent.
probe:
ifeq ($(SDL3_FOUND),yes)
	@mkdir -p $(BINDIR)
	$(CC) $(CPPFLAGS) $(filter-out -MMD -MP,$(CFLAGS)) -o $(PROBE) \
		tests/tools/vpad-sdl3-probe.c $(SDL3_CFLAGS) $(SDL3_LIBS)
else
	@echo "error: pkg-config cannot find the 'sdl3' package." >&2
	@echo "error: install the SDL3 development files (e.g. 'SDL3-devel' or" >&2
	@echo "       'libsdl3-dev') to build $(PROBE). SDL is not vendored." >&2
	@exit 1
endif

# Optional kernel sink module (M5 persistence). Built against the running
# kernel's headers; not needed for normal operation (uinput is the
# default sink). Fails with a clear message when the headers are absent.
# All kbuild output (objects and the .ko) lands under $(KERNEL_BUILD).
$(KERNEL_BUILD)/vpad_ctl.ko: $(KERNEL_SRC)/vpad_ctl.c $(KERNEL_SRC)/vpad_ctl_uapi.h $(CURDIR)/VERSION
	@if [ ! -f "$(KDIR)/Makefile" ]; then \
		echo "error: kernel headers not found at $(KDIR)." >&2; \
		echo "error: install them (kernel-devel) to build the optional" >&2; \
		echo "       vpad_ctl persistence module; the daemon works without it." >&2; \
		exit 1; \
	fi
	mkdir -p $(KERNEL_BUILD)
	cp $(KERNEL_SRC)/vpad_ctl.c $(KERNEL_SRC)/vpad_ctl_uapi.h $(KERNEL_BUILD)/
	{ printf '%s\n' 'obj-m += vpad_ctl.o' \
	    'ccflags-y += -DVPAD_MODULE_VERSION=\"$(VERSION)\"'; \
	} > $(KERNEL_BUILD)/Kbuild
	$(MAKE) -C $(KDIR) M=$(KERNEL_BUILD) modules

kernel: $(KERNEL_BUILD)/vpad_ctl.ko
	@echo "vpad: built $(KERNEL_BUILD)/vpad_ctl.ko (load with sudo insmod, see docs/USAGE.md)"

test: $(BINDIR)/vpad $(BINDIR)/vpad-tests $(FAKE_BIN) $(SINKCTL)
ifeq ($(SDL3_FOUND),yes)
	$(MAKE) probe
endif
	@if [ -f "$(KDIR)/Makefile" ]; then \
		$(MAKE) $(KERNEL_BUILD)/vpad_ctl.ko >/dev/null 2>&1 || \
			echo "vpad: note: kernel sink module did not build here; its tests skip" >&2; \
	else \
		echo "vpad: note: kernel headers absent; kernel sink module not built (tests skip)" >&2; \
	fi
	VPAD_BIN="$(CURDIR)/$(BINDIR)/vpad" \
	VPAD_TESTS_BIN="$(CURDIR)/$(BINDIR)/vpad-tests" \
	VPAD_PROBE_BIN="$(CURDIR)/$(PROBE)" \
	VPAD_FAKE_SOURCE_BIN="$(CURDIR)/$(FAKE_BIN)" \
	VPAD_SINK_CTL_BIN="$(CURDIR)/$(SINKCTL)" \
	VPAD_REPO_DIR="$(CURDIR)" \
	sh tests/run_tests.sh

check: test

# SDL3 probe suite only, with the environment the gated integration
# tests need (fake source). Stop the user's vpad service first: its
# "vpad Slot N" pads would collide by name with the test daemon's.
probe-tests: $(BINDIR)/vpad $(FAKE_BIN)
ifeq ($(SDL3_FOUND),yes)
	$(MAKE) probe
	VPAD_FAKE_SOURCE_BIN="$(CURDIR)/$(FAKE_BIN)" \
	sh tests/run_probe_tests.sh "$(CURDIR)/$(PROBE)" "$(CURDIR)/$(BINDIR)/vpad"
else
	@echo "vpad: pkg-config sdl3 not found; nothing to run (the suite would skip)" >&2
endif

# Packaging: binary + example config + udev rules + systemd user
# service + sysusers group definition + vpad-group-setup helper.
# DESTDIR-aware for distro-style staging; `make uninstall` removes
# exactly what `make install` writes. A host install (empty DESTDIR)
# also applies the group definition (systemd-sysusers), adds the
# installer/human users to the 'vpad' group through the helper script,
# and reloads udev, so `sudo make install` alone completes the system
# setup. The optional 'input' group membership (physical pad reads
# outside a login session) stays a per-user step.
install: all
	install -Dm755 $(BINDIR)/vpad $(DESTDIR)$(PREFIX)/bin/vpad
	install -Dm644 packaging/vpad.ini.example \
		$(DESTDIR)$(PREFIX)/etc/vpad/vpad.ini.example
	install -Dm644 packaging/99-vpad.rules \
		$(DESTDIR)$(UDEV_RULES_DIR)/99-vpad.rules
	install -Dm644 packaging/99-vpad-ctl.rules \
		$(DESTDIR)$(UDEV_RULES_DIR)/99-vpad-ctl.rules
	install -Dm644 packaging/vpad.service \
		$(DESTDIR)$(PREFIX)/lib/systemd/user/vpad.service
	install -Dm644 packaging/vpad.sysusers \
		$(DESTDIR)$(SYSUSERS_DIR)/vpad.conf
	install -Dm755 packaging/vpad-group-setup.sh \
		$(DESTDIR)$(PREFIX)/lib/vpad/vpad-group-setup.sh
ifeq ($(DESTDIR),)
	@if command -v systemd-sysusers >/dev/null 2>&1; then \
		systemd-sysusers $(SYSUSERS_DIR)/vpad.conf || \
			echo "vpad: warning: systemd-sysusers failed; create the 'vpad' group manually" >&2; \
	else \
		echo "vpad: systemd-sysusers not found; create the 'vpad' group manually" >&2; \
	fi
	@$(PREFIX)/lib/vpad/vpad-group-setup.sh || \
		echo "vpad: warning: group setup failed; run 'usermod -aG vpad <user>' manually" >&2
	@if command -v udevadm >/dev/null 2>&1; then \
		udevadm control --reload-rules || \
			echo "vpad: warning: udev rule reload failed; run 'sudo udevadm control --reload-rules && sudo udevadm trigger' manually" >&2; \
		udevadm trigger --subsystem-match=input || true; \
		udevadm trigger --sysname-match=uinput || true; \
	fi
	@echo "vpad: done. Optional: for physical pad access outside a login" \
		"session, also 'sudo usermod -aG input <user>' (then re-login)"
else
	@echo "vpad: DESTDIR staging: skipping systemd-sysusers, group setup and udev reload"
endif

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/vpad
	rm -f $(DESTDIR)$(PREFIX)/etc/vpad/vpad.ini.example
	rm -f $(DESTDIR)$(UDEV_RULES_DIR)/99-vpad.rules
	rm -f $(DESTDIR)$(UDEV_RULES_DIR)/99-vpad-ctl.rules
	rm -f $(DESTDIR)$(PREFIX)/lib/systemd/user/vpad.service
	rm -f $(DESTDIR)$(SYSUSERS_DIR)/vpad.conf
	rm -f $(DESTDIR)$(PREFIX)/lib/vpad/vpad-group-setup.sh
	rmdir $(DESTDIR)$(PREFIX)/lib/vpad 2>/dev/null || true
ifeq ($(DESTDIR),)
	@if command -v udevadm >/dev/null 2>&1; then \
		udevadm control --reload-rules || true; \
	fi
endif

# Distribution packages. The scripts do their own staged builds (in
# dedicated build directories under $(BUILD)/) and write artifacts to
# $(BUILD)/dist. Each needs its tooling (dpkg-deb or binutils ar;
# rpmbuild; makepkg for Arch; kmodtool for the kernel module package)
# and fails or warns with a clear message when it is missing. The Arch
# builder must run as a normal user (makepkg refuses root).
package:
	VPAD_OUT_DIR="$(BUILD)/dist" sh packaging/build-deb.sh $(VERSION)
	VPAD_OUT_DIR="$(BUILD)/dist" sh packaging/build-kmod-deb.sh $(VERSION)
	VPAD_OUT_DIR="$(BUILD)/dist" sh packaging/build-rpm.sh $(VERSION)
	VPAD_OUT_DIR="$(BUILD)/dist" sh packaging/build-arch.sh $(VERSION)

dist:
	VPAD_OUT_DIR="$(BUILD)/dist" sh packaging/build-dist.sh $(VERSION)

clean:
	rm -rf $(BUILD)

-include $(OBJ:.o=.d) $(TEST_OBJ:.o=.d)
