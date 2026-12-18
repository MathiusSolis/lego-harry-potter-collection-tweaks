# LegoHarryPotterCollectionTweaks: build with the x86_64 MinGW-w64 toolchain (Arch/CachyOS: pacman -S mingw-w64-gcc)
CC      = x86_64-w64-mingw32-gcc
CFLAGS  = -O2 -Wall -Wextra
LDFLAGS = -shared -s -static-libgcc

all: LegoHarryPotterCollectionTweaks.asi

LegoHarryPotterCollectionTweaks.asi: src/legoharrypottercollectiontweaks.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<

clean:
	rm -f LegoHarryPotterCollectionTweaks.asi

.PHONY: all clean
