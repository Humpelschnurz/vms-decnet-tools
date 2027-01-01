# make          Linux programs (static): dnetd, ncp, sidterm, dncopy
# make win      Windows programs, needs gcc-mingw-w64-x86-64
# make check    tests against a small imitation of FAL, NML and LAT, needs root
CFLAGS = -O2 -Wall -Wextra -std=gnu99
WINCC  = x86_64-w64-mingw32-gcc
WINRES = x86_64-w64-mingw32-windres
INC    = -I. -Icommon
LINUX  = $(CC) $(CFLAGS) $(INC) -D_GNU_SOURCE -static -s
WIN    = $(WINCC) $(CFLAGS) $(INC) -D__USE_MINGW_ANSI_STDIO=1 -static -s

CORE   = decnet/routing.c decnet/nsp.c lat/lat.c common/ipc.c common/net.c
SID    = sidterm/sidterm.c sidterm/sound.c sidterm/sid.c decnet/cterm.c $(CORE)
DNC    = dncopy/dncopy.c decnet/dap.c $(CORE)
DND    = dnetd/dnetd.c dnetd/command.c $(CORE)
NCP    = ncp/ncp.c $(CORE)
HDR    = $(wildcard decnet/*.h lat/*.h common/*.h sidterm/*.h dnetd/*.h)
PLIN   = common/plat_linux.c
PWIN   = common/plat_win.c common/con_win.c common/keys.c
WINDOW = sidterm/window_win.c sidterm/term.c sidterm/sprites.c common/plat_win.c common/keys.c
PROGS  = dnetd/dnetd ncp/ncp sidterm/sidterm dncopy/dncopy

all: $(PROGS)
win: $(PROGS:=.exe) sidterm/sidtermw.exe

sidterm/sidterm: $(SID) sidterm/sound_linux.c $(PLIN) $(HDR)
	$(LINUX) -o $@ $(SID) sidterm/sound_linux.c $(PLIN) -lm -lpthread

sidterm/sidterm.exe: $(SID) sidterm/sound_win.c $(PWIN) $(HDR)
	$(WIN) -o $@ $(SID) sidterm/sound_win.c $(PWIN) -lwinmm -lws2_32 -liphlpapi

# dasselbe im eigenen Fenster
sidterm/sidtermw.exe: $(SID) sidterm/sound_win.c $(WINDOW) sidterm/window.res.o $(HDR)
	$(WIN) -mwindows -o $@ $(SID) sidterm/sound_win.c $(WINDOW) sidterm/window.res.o \
	  -lwinmm -lws2_32 -liphlpapi -lcomdlg32 -lshell32

sidterm/window.res.o: sidterm/window.rc sidterm/window.h sidterm/window.manifest sidterm/window.ico
	$(WINRES) -Isidterm -o $@ $<

dncopy/dncopy: $(DNC) $(PLIN) $(HDR)
	$(LINUX) -o $@ $(DNC) $(PLIN)

dncopy/dncopy.exe: $(DNC) $(PWIN) $(HDR)
	$(WIN) -o $@ $(DNC) $(PWIN) -lws2_32 -liphlpapi

dnetd/dnetd: $(DND) $(PLIN) $(HDR)
	$(LINUX) -o $@ $(DND) $(PLIN)

dnetd/dnetd.exe: $(DND) $(PWIN) $(HDR)
	$(WIN) -o $@ $(DND) $(PWIN) -lws2_32 -liphlpapi

ncp/ncp: $(NCP) $(PLIN) $(HDR)
	$(LINUX) -o $@ $(NCP) $(PLIN)

ncp/ncp.exe: $(NCP) $(PWIN) $(HDR)
	$(WIN) -o $@ $(NCP) $(PWIN) -lws2_32 -liphlpapi

check: $(PROGS)
	$(CC) $(CFLAGS) -o sidterm/tests/termtest sidterm/tests/termtest.c sidterm/term.c
	sidterm/tests/termtest
	$(CC) $(CFLAGS) -o sidterm/tests/spritetest sidterm/tests/spritetest.c sidterm/sprites.c sidterm/term.c
	sidterm/tests/spritetest
	bash dncopy/tests/run.sh
	bash dnetd/tests/run.sh
	bash lat/tests/run.sh

clean:
	rm -f $(PROGS) $(PROGS:=.exe) sidterm/sidtermw.exe sidterm/window.res.o sidterm/tests/termtest sidterm/tests/spritetest

.PHONY: all win check clean
