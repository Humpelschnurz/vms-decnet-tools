# SIDTERM, DNCOPY and DNETD

DECnet Phase IV programs for Windows and Linux. The PC becomes a DECnet
end node itself; nothing has to be installed on the VMS side.

- **SIDTERM** logs in to a VAX or Alpha running VMS the way `SET HOST` does
  (CTERM) or by LAT, like a terminal server. VMS programs can play SID 6581 sound through the PC speakers.
  On Windows also in a window of its own (`sidtermw.exe`) with font, colours and
  VT52/VT100/VT200 emulation, and VIC-II sprites for VMS programs.
  Manual: [English](sidterm/README.txt), [Deutsch](sidterm/LIESMICH.txt)
- **DNCOPY** copies files between the PC and VMS in both directions, like
  `COPY` (DAP, talks to FAL).
  Manual: [English](dncopy/README.txt), [Deutsch](dncopy/LIESMICH.txt)
- **DNETD** is optional: a resident DECnet service that lets all programs share
  one address, with **NCP** to manage it and its node names
  (`SHOW KNOWN NODES`, `COPY KNOWN NODES FROM`).
  Manual: [English](dnetd/README.txt), [Deutsch](dnetd/LIESMICH.txt)

Tested with VAX/VMS 5.5-2H4 and Windows 11. The programs speak
English; every manual exists in English and German.

## Before you start

- Without DNETD every program needs a DECnet address (`AREA.NODE`) that nobody
  else uses; with DNETD one address is enough.
  Ask whoever hands out addresses in your network: a duplicate address
  disturbs the other machine.
- Windows needs [Npcap](https://npcap.com/), Linux needs root or `setcap`.
- Use a cable. WLAN usually drops packets with a foreign sender address.

## Building

    make          # Linux
    make win      # Windows, needs gcc-mingw-w64-x86-64
    make check    # runs the tests against a small imitation of FAL, NML and LAT, needs root

| Folder    | Contents                                               |
|-----------|--------------------------------------------------------|
| `decnet`  | DECnet core, CTERM (terminal) and DAP (files)          |
| `lat`     | LAT (terminal server side) and its tests               |
| `common`  | Ethernet, console, link to DNETD, Windows and Linux    |
| `sidterm` | the terminal, its window and the SID emulation         |
| `dncopy`  | the copy program and its tests                         |
| `dnetd`   | the resident service and its tests                     |
| `ncp`     | the control program for DNETD                          |

## Auf Deutsch

SIDTERM ist ein DECnet- und LAT-Terminal mit SID-Ton, DNCOPY kopiert Dateien per
DECnet, beide für Windows und Linux. DNETD ist ein Dienst, über den alle eine
gemeinsame DECnet-Adresse benutzen; NCP verwaltet ihn. Die deutschen Anleitungen heißen
[sidterm/LIESMICH.txt](sidterm/LIESMICH.txt),
[dncopy/LIESMICH.txt](dncopy/LIESMICH.txt) und
[dnetd/LIESMICH.txt](dnetd/LIESMICH.txt).

## License and credits

GNU General Public License, version 2 or later, see [LICENSE](LICENSE).

The DECnet core, CTERM and DAP in `decnet` and LAT in `lat` are by Torsten Bülck, from
[amiga-decnet](https://github.com/torstenbuelck/amiga-decnet), commit
a5dfb0ef13e2, Copyright (C) 2026 Torsten Bülck. `cterm.c/.h`, `dap.c/.h`
and `lat.c` were changed; the comments at the top of `cterm.c`, `dap.h` and
`lat.c` say how. Parts
are based on the DECnet code of Linux and on dnprogs by Christine Caulfield.

Everything else, the programs themselves: Copyright (C) 2026
Humpelschnurz.
