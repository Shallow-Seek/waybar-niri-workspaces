PKGS = gtk+-3.0 json-glib-1.0 gio-unix-2.0
CFLAGS ?= -O2 -Wall -Wextra
INSTALL_DIR ?= $(HOME)/.config/waybar/modules/niri-workspaces

# Built aside and moved into place, so a running Waybar keeps its old copy intact.
niri-workspaces.so: niri_workspaces.c
	$(CC) $(CFLAGS) -shared -fPIC $(shell pkg-config --cflags $(PKGS)) -o $@.tmp $< $(LDFLAGS) $(shell pkg-config --libs $(PKGS))
	mv -f $@.tmp $@

install: niri-workspaces.so
	install -Dm755 $< $(INSTALL_DIR)/$<

clean:
	rm -f niri-workspaces.so niri-workspaces.so.tmp

.PHONY: install clean
