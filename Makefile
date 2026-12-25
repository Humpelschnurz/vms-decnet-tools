# make          Linux programs sidterm/sidterm and dncopy/dncopy (static)
# make win      Windows programs, needs gcc-mingw-w64-x86-64
# make check    test DNCOPY against a small FAL imitation, needs root
CFLAGS = -O2 -Wall -Wextra -std=gnu99
WINCC  = x86_64-w64-mingw32-gcc
INC    = -I. -Icommon
LINUX  = $(CC) $(CFLAGS) $(INC) -D_GNU_SOURCE -static -s
WIN    = $(WINCC) $(CFLAGS) $(INC) -D__USE_MINGW_ANSI_STDIO=1 -static -s

CORE   = decnet/routing.c decnet/nsp.c
SID    = sidterm/sidterm.c sidterm/sound.c sidterm/sid.c decnet/cterm.c $(CORE)
DNC    = dncopy/dncopy.c decnet/dap.c $(CORE)
HDR    = $(wildcard decnet/*.h common/*.h sidterm/*.h)
PWIN   = common/plat_win.c common/keys.c

all: sidterm/sidterm dncopy/dncopy
win: sidterm/sidterm.exe dncopy/dncopy.exe

sidterm/sidterm: $(SID) sidterm/sound_linux.c common/plat_linux.c $(HDR)
	$(LINUX) -o $@ $(SID) sidterm/sound_linux.c common/plat_linux.c -lm -lpthread

sidterm/sidterm.exe: $(SID) sidterm/sound_win.c $(PWIN) $(HDR)
	$(WIN) -o $@ $(SID) sidterm/sound_win.c $(PWIN) -lwinmm

dncopy/dncopy: $(DNC) common/plat_linux.c $(HDR)
	$(LINUX) -o $@ $(DNC) common/plat_linux.c

dncopy/dncopy.exe: $(DNC) $(PWIN) $(HDR)
	$(WIN) -o $@ $(DNC) $(PWIN)

check: dncopy/dncopy
	bash dncopy/tests/run.sh

clean:
	rm -f sidterm/sidterm sidterm/sidterm.exe dncopy/dncopy dncopy/dncopy.exe

.PHONY: all win check clean
