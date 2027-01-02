SIDTERM 0.18 - DECnet and LAT terminal for Windows and Linux
============================================================

SIDTERM turns your PC into a DECnet Phase IV end node and logs in to a VAX
or Alpha running VMS the way SET HOST does (CTERM), or by LAT the way a
terminal server does. Nothing has to be
installed on the VMS side. Programs on the VAX can play SID sound through
the speakers of the PC.

German manual: LIESMICH.txt

Tested with VAX/VMS 5.5-2H4 and Windows 11.

ADDRESSES
  Every PC needs a DECnet address (AREA.NODE) of its own, in the area of the
  VAX, that nobody else uses. Ask whoever hands out addresses in your
  network first: a duplicate address breaks connections and disturbs the
  other machine. PC-ADDRESS and VAX-ADDRESS below stand for your addresses.

WITH THE DNETD SERVICE (0.12 or later)
  If DNETD is running, SIDTERM uses its address and node names. Several
  SIDTERM and DNCOPY can then run at the same time, and no setup is needed:
  sidterm NAME. With -a or -i SIDTERM works without DNETD.

WINDOWS 10/11 (64 bit)
  1. Install Npcap from https://npcap.com/ (as administrator, the defaults
     are fine). If you have Wireshark, you probably have it already.
     With "Restrict Npcap driver's access to Administrators only" SIDTERM
     must run as administrator, too.
     SIDTERM is not signed. If Smart App Control is on, Windows blocks it,
     and there are no exceptions for single programs.
  2. Open a command prompt or Windows Terminal, go to the folder and type:

     sidterm -k                 list the network cards
     sidterm                    set up on the first run, then log in
     sidterm -a PC-ADDRESS -i CARD -p VAX-ADDRESS
                                check the path to the VAX

     CARD is the number shown by "sidterm -k". If the PC reaches the LAN of
     the VAX through a VPN bridge, take the card of the VPN (often "TAP...").

WINDOW OF ITS OWN (sidtermw.exe, Windows only, 0.17 or later)
  sidterm.exe runs in the console, sidtermw.exe is the same program in its own
  window. A double click asks for the node and remembers the last ten.
  "sidtermw NAME", "sidtermw /LAT SERVICE" and all options work as with
  sidterm, and both use sidterm.cfg. Without DNETD and sidterm.cfg the window
  takes you through the setup the first time.
  Menu Settings:
     Font        any fixed-width font, size, bold text in bold type
     Colours     ready-made (green, amber, white ...) or your own for text,
                 background, bold text and cursor
     Emulation   VT52, VT100 or VT200 (default). CBM BASIC recognizes SIDTERM
                 by itself, and so plays sound, only with VT200.
     Terminal    80 or 132 columns, 10 to 72 lines, scrollback
     Cursor, backspace key (DEL or BS), bell
  VMS is told emulation and size at login. In a running session use
  SET TERMINAL/INQUIRE and SET TERMINAL/PAGE=lines/WIDTH=columns.
  Resizing the window scales the font, lines and columns stay the same. When a
  program switches to 132 columns, the characters become narrower.
     Alt+Enter              full screen and back
     Ctrl+mouse wheel       font size, also Ctrl + and Ctrl -
     Mouse wheel, Shift+Page up/down
                            scroll back
     Left mouse button      mark text, with Alt a rectangle
     Right mouse button     copy marked text, otherwise paste;
                            also Ctrl+Shift+C and Ctrl+Shift+V
  The VT keys are the same as in the console. VT52 and VT100 only have their
  own keys: arrows, PF1 to PF4, keypad, and F11 as ESC, F12 as BS, F13 as LF.
  Settings are kept in %APPDATA%\SIDTERM\sidtermw.cfg.
  Not emulated: printers, soft fonts (DRCS), programmable keys.

LAT (0.14 or later)
     sidterm /LAT SERVICE       log in to a LAT service, often the node name
     sidterm /LAT               list the services
  On Linux and in scripts -l does the same as /LAT. LAT needs no DECnet
  address and no DECnet on the VAX, but LAT must be running there, and it
  only works within one Ethernet (or VPN bridge). To start it on VMS, from a
  privileged account:
     $ @SYS$STARTUP:LAT$STARTUP
  VMS announces its services about once a minute. Without DNETD, SIDTERM has
  to wait for that; DNETD (0.4 or later) knows them already. Without DNETD
  give the card if there is no sidterm.cfg: sidterm -i CARD /LAT SERVICE
  Options such as -x, -q and -w work with LAT, too; they go before /LAT.
  SIDTERM sends LAT with the normal address of the card, so WLAN may work.
  Long pasted text is sent piece by piece, each after the echo of the last,
  because VMS drops input that comes too fast.
  Services with a password and connections to printers are not supported.

LINUX (once: chmod +x sidterm)
  sudo ./sidterm -k
  sudo ./sidterm
  sudo ./sidterm -a PC-ADDRESS -i CARD -p VAX-ADDRESS
  Or once "sudo setcap cap_net_raw+ep sidterm", then sudo is not needed.
  Sound needs aplay (package alsa-utils), pw-cat or pacat.

THE FIRST RUN ASKS
  - the number of the card in the LAN of the VAX; then SIDTERM listens for
    45 seconds and lists the DECnet nodes it hears
  - an address for this PC, AREA.NODE. The list is not complete: nodes that
    are switched off and DECservers are missing.
  - the address of the VAX, and any name for it (Return for "VAX")
  The settings are kept in sidterm.cfg in the current folder. Add more nodes
  there as lines "rechner NAME AREA.NODE", then use "sidterm NAME".

OPTIONS
  sidterm                  connect to the first node in sidterm.cfg
  sidterm NAME             or AREA.NODE: connect to this node
  sidterm /LAT [SERVICE]   connect by LAT, or list the services (also -l)
  sidterm -e               set up again
  sidterm -k               list the network cards
  sidterm -s [SECONDS]     listen for DECnet nodes, sends nothing
  sidterm -p [NAME]        check the path and say what is wrong
  Before these you can give:
  -a AREA.NODE             address of this PC
  -i CARD                  number from -k, or name
  -t TYPE                  terminal type to report, default VT200
  -x FILE                  script instead of the keyboard, see below
  -q                       no sound
  -w FILE                  also record the sound as a WAV file
  -v                       write a log to sidterm.log. It never contains what
                           you type, but may contain what the VAX displays.

USING IT
  LOGOUT ends the session, Ctrl-F12 or Ctrl-] disconnects at once.
  Ctrl-C, Ctrl-Y, Ctrl-Z and so on go to the VAX.
  Up, down and Ctrl-B recall commands, Ctrl-A toggles insert and overstrike.
  Keys on Windows:
     Num / * -        PF1 (GOLD) PF2 PF3 PF4, also F1 to F4
     + (keypad)       comma, with Shift or Ctrl minus
     other keypad     as on a VT200, keypad Enter is ENTER
     F5 to F12        F5 to F12, Shift-F1 to -F10 are F11 to F20
     Ins Del Home End PgUp PgDn
                      Insert Remove Find Select Prev Next
  / * - + and the digits become function keys only when the program on the
  VAX switches the keypad, as EDT does. NumLock is always GOLD; its light
  goes on and off, which does no harm. On Linux the terminal window decides,
  F1 is GOLD there.
  Paste with the right mouse button or as usual in your window. Ctrl-C or
  Ctrl-Y stops a long paste.
  Before EDT, EVE and other full screen programs type on the VAX:
     $ SET TERMINAL/INQUIRE
  CTERM does not carry the abilities of the terminal by itself.

SOUND
  SIDTERM emulates the SID 6581 sound chip of the Commodore machines. In
  CBM BASIC for VMS, V1.1 or later, use BANK 15 and POKE 55808 to 55832, as
  on a CBM 600/700. Ctrl-Y silences the sound at once.
  Your own programs can play, too. They write this to the terminal:
     ESC _ S @TTTT RRWW RRWW ... ESC \     (without the blanks)
     ESC _ S R ESC \                       silence
  TTTT is a clock in milliseconds modulo 65536, RR the SID register (00 to
  18), WW the value, all hexadecimal. Use one QIO per sequence, with
  IO$_WRITEVBLK|IO$M_NOFORMAT. VMS holds output back until a packet is full.
  An IO$_SENSEMODE|IO$M_TYPEAHDCNT after the sequence sends it at once.

SPRITES (only in the window, sidtermw.exe, 0.18 or later)
  The window shows eight sprites like those of the VIC-II in the CBM 500 and
  the C64, over the text or behind it. CBM BASIC for VMS, V1.7 or later, uses
  them with BANK 15 and POKE, see SPRITES.TXT there. The 320 x 200 dots of
  the VIC-II cover 80 columns and 25 lines. Your own programs write:
     ESC _ V @TTTT GROUPS ESC \            (without the blanks)
     ESC _ V R ESC \                       all sprites off
  TTTT is the same clock as for sound. Groups, all hexadecimal:
     RRWW             register RR (00 to 2E) of the VIC-II = WW
     PnBB             sprite n shows pattern BB
     MBB + 126 digits pattern BB, 21 lines of 3 bytes
  At most 590 characters per sequence. The rest is as for sound.
  If a program leaves sprites behind, Edit, Reset terminal removes them.

SCRIPTS (sidterm -x FILE NAME) run a session without the keyboard:
     zeit 60            wait at most so many seconds (default 30)
     warte Username:    wait until the VAX sends this text
     sende SMITH        send the text and Return
     geheim C:\PW.TXT   send the last word of the file and Return
     datei C:\A.TXT     send the contents of a text file
     taste 1B5B41       send characters in hex, here cursor up
  The connection ends with the script. Exit code 0 = good, 3 = the text did
  not come.

NETWORK
  The MAC address of the card stays as it is, and TCP/IP keeps working.
  Only the DECnet packets carry the DECnet address as their sender; for 1.1
  that would be AA-00-04-00-01-04. The card runs in promiscuous mode.
  WLAN cards and access points usually drop packets with a foreign sender,
  so use a cable. DECnet is not IP: routers, NAT and VPNs that carry only IP
  do not pass it on. A VPN bridge on Ethernet level (TAP) does.
  LAT packets carry the normal address of the card.
  Every DECnet address can run only once, and so can SIDTERM with the same
  address.

BUILDING
  In the top folder of the sources: "make" for Linux, "make win" for Windows
  (mingw-w64).

LICENSE
  GNU General Public License, version 2 or later, see LICENSE. If you pass
  SIDTERM on, pass the sources on as well.
  The DECnet core and CTERM (folder decnet) are by Torsten Bülck,
  https://github.com/torstenbuelck/amiga-decnet, commit a5dfb0ef13e2,
  Copyright (C) 2026 Torsten Bülck, and so is LAT (folder lat). For SIDTERM
  cterm.c/.h and lat.c were changed, see the comments at the top of cterm.c
  and lat.c. Parts are based on the DECnet code
  of Linux and on dnprogs by Christine Caulfield.
