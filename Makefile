# Build from an MSYS2 MINGW64 shell:  make -j16
# `make gen` re-runs the recompiler with every coverage file in coverage/.

ROM        := ../Ultimate Mortal Kombat 3 (USA).sfc
CC         := gcc
# MSYS make passes no TMP to its recipes; native gcc then tries C:\Windows
$(shell mkdir -p build/tmp)
export TMP  := $(shell cygpath -m "$(CURDIR)/build/tmp")
export TEMP := $(TMP)
SDL_CFLAGS := $(shell sdl2-config --cflags | sed 's/-Dmain=SDL_main//')
SDL_LIBS   := $(shell sdl2-config --libs | sed 's/-lSDL2main//;s/-mwindows//')
CFLAGS     := -std=gnu11 -O2 -g -Wall -Wno-unused-function -fwrapv -fno-strict-aliasing \
              -Ithird_party/LakeSnes/snes -Isrc -Igen -DSDL_MAIN_HANDLED
# the generated chunks are huge goto graphs; -O1 keeps build time sane
GENFLAGS   := $(subst -O2,-O1,$(CFLAGS)) -Wno-unused-label -Wno-unused-variable

CORE := spc dsp apu cpu dma ppu cart input statehandler snes snes_other
CORE_OBJ := $(CORE:%=build/core/%.o)
GEN_SRC := $(wildcard gen/bank_*.c) gen/table.c
GEN_OBJ := $(GEN_SRC:gen/%.c=build/gen/%.o)

all: umk3.exe SDL2.dll

umk3.exe: $(CORE_OBJ) $(GEN_OBJ) build/main.o build/audio.o build/controls.o build/netplay.o build/lan.o build/mpmenu.o build/icon.o
	$(CC) -mwindows -o $@ $^ $(SDL_LIBS) -lm -lws2_32 -liphlpapi -lcomdlg32 -static-libgcc

# icon and the Multiplayer menu's Host / Join dialogs
build/icon.o: res/umk3.rc res/umk3.ico res/resource.h | build
	windres -I res -i $< -o $@

build/netplay.o: src/netplay.c src/netplay.h src/lan.h | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/lan.o: src/lan.c src/lan.h | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/mpmenu.o: src/mpmenu.c src/mpmenu.h src/lan.h src/controls.h res/resource.h | build
	$(CC) $(CFLAGS) $(SDL_CFLAGS) -c -o $@ $<

build/controls.o: src/controls.c src/controls.h | build
	$(CC) $(CFLAGS) $(SDL_CFLAGS) -c -o $@ $<

build/audio.o: src/audio.c src/audio.h | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/core/%.o: third_party/LakeSnes/snes/%.c | build/core
	$(CC) $(CFLAGS) -c -o $@ $<

build/gen/%.o: gen/%.c gen/rc_helpers.h src/rc_rt.h | build/gen
	$(CC) $(GENFLAGS) -c -o $@ $<

build/main.o: src/main.c src/rc_rt.h src/audio.h src/controls.h src/netplay.h src/lan.h src/mpmenu.h gen/rc_helpers.h | build
	$(CC) $(CFLAGS) $(SDL_CFLAGS) -c -o $@ $<

SDL2.dll:
	cp "$(shell dirname $$(which sdl2-config))/SDL2.dll" $@

gen:
	python tools/recomp.py "$(ROM)" gen $(wildcard coverage/*.txt)

build build/core build/gen:
	mkdir -p $@

clean:
	rm -rf build umk3.exe

.PHONY: all gen clean
