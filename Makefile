# Slinky Wallpaper - Linux build (X11 / XWayland)
# Needs: gcc or clang, pkg-config, libx11-dev libxext-dev libxrandr-dev
#        libcairo2-dev libpango1.0-dev (and a font such as DejaVu Sans).

CC ?= cc
PKG_CONFIG ?= pkg-config
PKGS = x11 xext xrandr cairo pangocairo

CFLAGS ?= -O2
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

TARGET = SlinkyWallpaper
SRC = src/clock_wallpaper_linux.c

.PHONY: all test install clean

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC) $(LDLIBS)

test: $(TARGET)
	sh tests/linux-smoke.sh ./$(TARGET)

clean:
	rm -f $(TARGET) *.bmp *.log
