# SIDTERM and DNCOPY

Two DECnet Phase IV programs for Windows and Linux. The PC becomes a DECnet
end node itself; nothing has to be installed on the VMS side.

- **SIDTERM** logs in to a VAX or Alpha running VMS the way `SET HOST` does
  (CTERM). VMS programs can play SID 6581 sound through the PC speakers.
  Manual: [English](sidterm/README.txt), [Deutsch](sidterm/LIESMICH.txt)
- **DNCOPY** copies files between the PC and VMS in both directions, like
  `COPY` (DAP, talks to FAL).
  Manual: [English](dncopy/README.txt), [Deutsch](dncopy/LIESMICH.txt)

Tested with VAX/VMS 5.5-2H4 and Windows 11. The programs themselves speak
German for now; the English manuals translate the questions of the first run.

## Before you start

- Every program needs a DECnet address (`AREA.NODE`) that nobody else uses.
  Ask whoever hands out addresses in your network: a duplicate address
  disturbs the other machine.
- Windows needs [Npcap](https://npcap.com/), Linux needs root or `setcap`.
- Use a cable. WLAN usually drops packets with a foreign sender address.

## Building

    make          # Linux
    make win      # Windows, needs gcc-mingw-w64-x86-64
    make check    # tests DNCOPY against a small FAL imitation, needs root

| Folder    | Contents                                               |
|-----------|--------------------------------------------------------|
| `decnet`  | DECnet core, CTERM (terminal) and DAP (files)          |
| `common`  | Ethernet, console and keyboard for Windows and Linux   |
| `sidterm` | the terminal and the SID emulation                     |
| `dncopy`  | the copy program and its tests                         |

## Auf Deutsch

SIDTERM ist ein DECnet-Terminal mit SID-Ton, DNCOPY kopiert Dateien per
DECnet, beide für Windows und Linux. Die deutschen Anleitungen heißen
[sidterm/LIESMICH.txt](sidterm/LIESMICH.txt) und
[dncopy/LIESMICH.txt](dncopy/LIESMICH.txt).

## License and credits

GNU General Public License, version 2 or later, see [LICENSE](LICENSE).

The DECnet core, CTERM and DAP in `decnet` are by Torsten Bülck, from
[amiga-decnet](https://github.com/torstenbuelck/amiga-decnet), commit
a5dfb0ef13e2, Copyright (C) 2026 Torsten Bülck. `cterm.c/.h` and `dap.c/.h`
were changed; the comments at the top of `cterm.c` and `dap.h` say how. Parts
are based on the DECnet code of Linux and on dnprogs by Christine Caulfield.

Everything else, SIDTERM and DNCOPY themselves: Copyright (C) 2026
Humpelschnurz.
