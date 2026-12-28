# CF4 engine. Targets:
#   make headless   - test build: virtual clock, scripted input, PNG frames (Linux / WSL)
#   make win        - build/win/CF4.exe for Windows (cross-compiled with mingw-w64)
#   make clean
CC ?= gcc
CFLAGS ?= -std=c99 -D_DEFAULT_SOURCE -O2 -g -Wall -Wextra -Wno-unused-parameter
CORE = src/common.c src/rsc.c src/aseq.c src/png.c src/mps.c src/obj.c src/trinket.c src/anim.c \
       src/sound.c src/font.c src/text.c src/action.c src/ports.c src/player.c src/smacker.c src/movie.c src/multi.c src/character.c src/laptrap.c src/cmds.c src/cursor.c src/puzzle.c src/backpack.c src/map.c src/pento.c src/trigger.c src/dialog.c src/main.c

headless: build/cf4-headless

build/cf4-headless: $(CORE) src/plat_headless.c src/*.h
	@mkdir -p build
	$(CC) $(CFLAGS) -rdynamic -o $@ $(CORE) src/plat_headless.c -lm

# ---------------- Windows (x64, Windows 7 and later; mingw-w64: apt install gcc-mingw-w64-x86-64) ----------------
WIN_CC = x86_64-w64-mingw32-gcc
WIN_RC = x86_64-w64-mingw32-windres
WIN_STRIP = x86_64-w64-mingw32-strip
WIN_CFLAGS = -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type -D_WIN32_WINNT=0x0601
WIN_LIBS = -mwindows -static -lgdi32 -lwinmm -lole32 -lshell32 -luser32

win: build/win/CF4.exe

build/win/cf4_res.o: src/cf4.rc src/cf4.manifest
	@mkdir -p build/win
	$(WIN_RC) -O coff -i src/cf4.rc -o $@

build/win/CF4.exe: $(CORE) src/plat_win.c src/*.h build/win/cf4_res.o
	@mkdir -p build/win
	$(WIN_CC) $(WIN_CFLAGS) -o $@ $(CORE) src/plat_win.c build/win/cf4_res.o $(WIN_LIBS)
	$(WIN_STRIP) $@

.PHONY: headless win clean

clean:
	rm -rf build
