DNCOPY 0.4 - copy files over DECnet
===================================

Copies files between this PC and a VAX or Alpha running VMS, in both
directions, like COPY on VMS. Nothing has to be installed on the VMS side:
FAL (object 17), which is part of DECnet, does the work there. On Windows
DNCOPY needs Npcap (https://npcap.com/), just like SIDTERM.

The program itself speaks German for now. German manual: LIESMICH.txt

Tested with VAX/VMS 5.5-2H4 and Windows 11. The Linux version has only been
tested against a small imitation of FAL (dncopy/tests).

SETTING UP (once)

    dncopy -e

  asks these questions and writes dncopy.cfg next to the program:

  Nummer der Karte im LAN der VAX    number of the card in the LAN of the VAX
  Freie Adresse für DNCOPY           a free DECnet address, AREA.NODE
  Adresse der VAX                    address of the VAX, AREA.NODE
  Name der VAX                       any name, used before the "::"
  Benutzer auf der VAX               user name there, empty = ask every time

  DNCOPY needs a DECnet address of its own that nobody else uses. Ask whoever
  hands out addresses in your network first. With the address of SIDTERM only
  one of the two can run at a time.

  If the DNETD service is running (0.4 or later), no setup is needed: DNCOPY
  uses its address and node names, also next to SIDTERM. With -a or -i it
  works without DNETD.

EXAMPLES

    dncopy -d VAX::[SMITH.BASIC]            list a directory
    dncopy VAX::[SMITH.BASIC]MANDEL.BAS .   fetch a file
    dncopy VAX::[SMITH.BASIC]*.BAS d:\bas   fetch several files
    dncopy INSTALL_9.COM VAX::              send to your login directory
    dncopy *.BAS VAX::[SMITH.BASIC]         send several files

  On Linux put names with [, * and $ in quotes. The program needs root there,
  or once "setcap cap_net_raw,cap_net_admin+ep dncopy".

OPTIONS
  -d          list a directory
  -e          set up again
  -u NAME     user on the VAX
  -w FILE     read the password from this file, otherwise DNCOPY asks. The
              line "passwortdatei FILE" in dncopy.cfg does the same.
  -t / -b     treat as text / binary, otherwise DNCOPY decides
  -f          replace existing files on this PC
  -a A.N      DECnet address of this PC
  -i CARD     network card, number from -k or name
  -k          list the network cards
  -v FILE     write a log
  -h          short help (in German)

WHAT HAPPENS TO THE FILES
  Fetching  Text (records with carriage control) gets the line ends of the
            PC. Everything else, .EXE for example, arrives byte for byte.
            Without a version number you get the newest version. Existing
            files on the PC are replaced only with -f.
  Sending   Text becomes a file with variable length records, as EDT writes
            it. Binary files get fixed records of 512 bytes. The last one is
            filled with zeros, so the file can be up to 511 bytes longer
            there. If the name exists, a new version is created.
  Names     my.tar.gz becomes MY_TAR.GZ: VMS 5.5 allows only one dot.

LIMITS
  - .OBJ and other binary files with variable length records lose their
    record boundaries when fetched. The linker cannot use them afterwards.
  - BACKUP save sets (fixed records of more than 512 bytes) can be fetched,
    but BACKUP does not recognise them when they are sent back.
  - Characters are not converted. VMS uses ISO 8859-1, not UTF-8.
  - User name and password cross the network unencrypted, as with every
    DECnet access.

LICENSE
  GNU General Public License, version 2 or later, see LICENSE. If you pass
  DNCOPY on, pass the sources on as well.
  The DECnet core and DAP (folder decnet) are by Torsten Bülck,
  https://github.com/torstenbuelck/amiga-decnet, commit a5dfb0ef13e2,
  Copyright (C) 2026 Torsten Bülck. For DNCOPY only dap.c/.h were changed,
  see the comment at the top of dap.h.
