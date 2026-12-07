# pacpaper: the wallpaper (a Wayland background surface) and pacpaperconf, the window that picks it.
# The code shared by the pac tools: the ./pacommon submodule, else a pacommon next to this tool.
PACOMMON ?= $(patsubst %/pac.mk,%,$(firstword $(wildcard pacommon/pac.mk ../pacommon/pac.mk)))
ifeq ($(wildcard $(PACOMMON)/pac.mk),)
$(error pacommon not found: run `git submodule update --init`, clone it next to this tool, or set PACOMMON=path/to/pacommon)
endif
include $(PACOMMON)/pac.mk

# pacpaperconf is built on pacommon's windows (gui_win.c, gui_kit.c, cmdjob.c), so that it looks and behaves like paccontrol's.

CC ?= gcc
# I18N=0 builds an English-only pacpaperconf: no gettext, HarfBuzz, FriBidi or catalogs.
I18N ?= 1
LOCALEDIR ?= $(PREFIX)/share/locale
LDFLAGS ?= -s
CFLAGS ?= -Os -fno-plt -Wall -Wextra -Wshadow -Wvla -Wformat-security
CET_CFLAGS := $(shell echo 'int main(void){return 0;}' | $(CC) -x c - -fcf-protection=full \
                -o /dev/null 2>/dev/null && echo -fcf-protection=full)
HARDEN := -ffunction-sections -fdata-sections -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fstack-protector-strong \
          -fstack-clash-protection $(CET_CFLAGS) -fPIE -MMD -MP
ALL_LDFLAGS := $(LDFLAGS) -Wl,--as-needed -Wl,--gc-sections -pie -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack

IMG_PKGS = libpng libjpeg libwebp
PKGS_D = wayland-client pixman-1 $(IMG_PKGS)
PKGS_C = wayland-client cairo freetype2 xkbcommon pixman-1 $(IMG_PKGS) $(PAC_SPEECH_PKGS) $(if $(filter 0,$(I18N)),,harfbuzz fribidi)

CF_C := $(CFLAGS) $(HARDEN) -DSYSCONFDIR='"$(SYSCONFDIR)"' $(if $(filter 0,$(I18N)),-DNO_I18N=1) -Ibuild -Isrc -I$(PACOMMON)/src \
        $(PAC_SPEECH_CFLAGS) $(shell pkg-config --cflags $(PKGS_C))
LIBS_D := $(shell pkg-config --libs $(PKGS_D)) -lm
LIBS_C := $(shell pkg-config --libs $(PKGS_C)) -lm

WL_PROTOCOLS = $(shell pkg-config --variable=pkgdatadir wayland-protocols)
PROTOCOLS = $(PACOMMON)/protocol/wlr-layer-shell-unstable-v1.xml \
            $(WL_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml \
            $(WL_PROTOCOLS)/stable/viewporter/viewporter.xml \
            $(WL_PROTOCOLS)/staging/cursor-shape/cursor-shape-v1.xml \
            $(WL_PROTOCOLS)/unstable/tablet/tablet-unstable-v2.xml
PROTO_NAMES = $(basename $(notdir $(PROTOCOLS)))
PROTO_HEADERS = $(PROTO_NAMES:%=build/%-client-protocol.h)
PROTO_OBJS = $(PROTO_NAMES:%=build/%-client-protocol.o)
vpath %.xml $(sort $(dir $(PROTOCOLS)))

# What both programs use: the settings and the pictures.
CORE_OBJS = build/paper.o build/image.o build/render.o build/pacommon_config_file.o build/pacommon_setting.o build/pacommon_atomic_file.o build/pacommon_palette.o
# The daemon (the wallpaper) and the window.
D_OBJS = build/pacpaper.o $(CORE_OBJS) $(PROTO_OBJS)
COMMON_C = paths config_file fontfind language setting utf8 field textlayout textdraw palette speech length layout atomic_file fileuri gui_kit gui_win gui_icons gui_img cmdjob
C_OBJS = build/pacpaperconf.o build/haven.o $(CORE_OBJS) $(PROTO_OBJS) \
         $(filter-out $(CORE_OBJS),$(COMMON_C:%=build/pacommon_%.o))

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DOCDIR ?= $(PREFIX)/share/doc/pacpaper
UNITDIR ?= $(PREFIX)/lib/systemd/user

# Translations (gettext) of pacpaperconf, the window: po/LANG.po, compiled to LOCALEDIR/LANG/LC_MESSAGES/pacpaper.mo.
# `make pot` rewrites po/pacpaper.pot from the sources and merges it into every po/*.po.
# (pacpaper, the wallpaper, only writes log lines to stderr and stays in English.)
POS = $(if $(filter 0,$(I18N)),,$(wildcard po/*.po))
MOS = $(POS:po/%.po=build/locale/%/LC_MESSAGES/pacpaper.mo)

all: pacpaper pacpaperconf $(MOS)

pacpaper: $(D_OBJS)
	$(CC) $(ALL_LDFLAGS) $^ -o $@ $(LIBS_D)

pacpaperconf: $(C_OBJS)
	$(CC) $(ALL_LDFLAGS) $^ -o $@ $(LIBS_C)

build/%.o: src/%.c | $(PROTO_HEADERS) build/config.h
	$(CC) $(CF_C) -c $< -o $@
build/pacommon_%.o: $(PACOMMON)/src/%.c | build/config.h
	$(CC) $(CF_C) -DPACOMMON_I18N='"i18n.h"' -c $< -o $@

# Rewritten only when its content changes, so a new LOCALEDIR rebuilds what uses it.
build/config.h: FORCE | build
	@case "$(LOCALEDIR)" in *[[:cntrl:]]*) echo "LOCALEDIR must not contain control characters" >&2; exit 1;; esac
	@printf '#define LOCALEDIR "%s"\n' '$(LOCALEDIR)' > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@

build/%-client-protocol.h: %.xml | build
	wayland-scanner client-header $< $@
build/%-client-protocol.c: %.xml | build
	wayland-scanner private-code $< $@
build/%-client-protocol.o: build/%-client-protocol.c | build/%-client-protocol.h
	$(CC) $(CF_C) -c $< -o $@

build:
	mkdir -p build

build/locale/%/LC_MESSAGES/pacpaper.mo: po/%.po
	@mkdir -p $(dir $@)
	msgfmt --check -o $@ $<

mo: $(MOS)

pot:
	mkdir -p po
	xgettext --from-code=UTF-8 --language=C --keyword=_ --keyword=N_ --add-comments=TRANSLATORS: \
	    --package-name=pacpaper --copyright-holder='the pacpaper authors' -o po/pacpaper.pot \
	    src/pacpaperconf.c src/haven.c $(PACOMMON)/src/config_file.c $(PACOMMON)/src/speech.c $(PACOMMON)/src/icon_theme.c
	for po in $(POS); do msgmerge --update --backup=none $$po po/pacpaper.pot; done

# Unit tests: no display, no network.
build/test: tests/test.c src/paper.c src/image.c src/render.c src/haven.c $(PACOMMON)/src/atomic_file.c $(PACOMMON)/src/palette.c $(PACOMMON)/src/config_file.c $(PACOMMON)/src/setting.c | build
	$(CC) $(CFLAGS) $(HARDEN) -Isrc -I$(PACOMMON)/src $^ -o $@ $(ALL_LDFLAGS) $(shell pkg-config --cflags --libs pixman-1 $(IMG_PKGS)) -lm

test: build/test
	build/test

sanitize:
	$(MAKE) clean-test
	$(MAKE) test CFLAGS="-O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all" LDFLAGS=""

install: all
	install -Dm755 pacpaper $(DESTDIR)$(BINDIR)/pacpaper
	install -Dm755 pacpaperconf $(DESTDIR)$(BINDIR)/pacpaperconf
	install -Dm644 README.md $(DESTDIR)$(DOCDIR)/README.md
	mkdir -p build
	sed 's|@BINDIR@|$(BINDIR)|' contrib/pacpaper.service.in > build/pacpaper.service
	install -Dm644 build/pacpaper.service $(DESTDIR)$(UNITDIR)/pacpaper.service
	$(call pac_install_shared_conf)
	$(call pac_install_keep,pacpaper.conf,$(DESTDIR)$(SYSCONFDIR)/pac/pacpaper.conf,644)
	for mo in $(MOS); do \
	    lang=$${mo#build/locale/}; lang=$${lang%%/*}; \
	    install -Dm644 $$mo $(DESTDIR)$(LOCALEDIR)/$$lang/LC_MESSAGES/pacpaper.mo; \
	done

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/pacpaper $(DESTDIR)$(BINDIR)/pacpaperconf
	rm -rf $(DESTDIR)$(DOCDIR)
	rm -f $(DESTDIR)$(UNITDIR)/pacpaper.service
	$(call pac_uninstall_keep,pacpaper.conf,$(DESTDIR)$(SYSCONFDIR)/pac/pacpaper.conf)
	rm -f $(DESTDIR)$(LOCALEDIR)/*/LC_MESSAGES/pacpaper.mo

clean-test:
	rm -f build/test

clean:
	rm -rf build pacpaper pacpaperconf

-include $(wildcard build/*.d)
.PHONY: mo pot FORCE all test sanitize install uninstall clean clean-test
