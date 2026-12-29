DNETD 0.6 and NCP 0.2 - resident DECnet for Windows and Linux
============================================================

DNETD runs in the background and makes this computer a DECnet Phase IV end
node with one fixed address. SIDTERM (0.12 or later) and DNCOPY (0.4 or
later) share it: any mix at the same time, up to 16 links, all through that
one address. NCP configures DNETD and manages the nodes.

From 0.4 on DNETD also serves LAT sessions of SIDTERM (0.14 or later), up to
16 as well. LAT uses the normal address of the card, not the DECnet address.

Without DNETD, SIDTERM and DNCOPY work as before, each with its own address.

Deutsch: siehe LIESMICH.TXT

SETUP ON WINDOWS (needs Npcap)
  In a command prompt opened as administrator:

     dnetd -install
     ncp SHOW KNOWN LINES                        network cards with numbers
     ncp SET LINE 5                              the card in the LAN of the VAX
     ncp SET EXECUTOR ADDRESS PC-ADDRESS NAME MYPC
     ncp SET NODE VAX-ADDRESS NAME MYVAX

  The address must be free, and no SIDTERM or DNCOPY may be running with it.
  "dnetd -install" copies the program to C:\Program Files\DNETD; to update,
  run it again with the new version. To remove it: dnetd -remove

SETUP ON LINUX
  The same commands with sudo (sudo ./dnetd -install, sudo ./ncp SET ...).
  Needs systemd. Everyone may look, only root may change settings. Through
  DNETD, SIDTERM and DNCOPY need neither sudo nor setcap.

TRYING IT WITHOUT A SERVICE
  Plain "dnetd" runs in the open window until Ctrl-C.

NCP
  "ncp COMMAND" runs one command, plain "ncp" prompts for commands.

  SHOW KNOWN NODES          all nodes in the database or heard
  SHOW ACTIVE NODES         only those heard or connected now
  SHOW ADJACENT NODES       who sends hellos on this Ethernet
  SHOW NODE MYVAX           one node, by name or address
  SHOW EXECUTOR             this computer
  SHOW KNOWN LINKS          connections of the programs
  SHOW KNOWN SERVICES       LAT services announced on this Ethernet
  SHOW KNOWN LINES          network cards
  SET NODE 1.1 NAME MYVAX   add or rename
  CLEAR NODE MYVAX          remove
  CLEAR KNOWN NODES ALL     remove all
  COPY KNOWN NODES FROM MYVAX [USER name [PASSWORD password]]
                            take over the nodes of a VMS system
  SET LINE, SET EXECUTOR    see above
  HELP, EXIT

  Words can be shortened: SH KN NO.

DIFFERENCES FROM NCP ON VMS
  - There is one database, and it is always saved. DEFINE, LIST and PURGE do
    the same as SET, SHOW and CLEAR.
  - "reachable" is shown only for nodes that are heard or connected. It stays
    empty for nodes behind a router. After DNETD starts it takes 15 seconds
    or more until every node has said hello.
  - COPY replaces equal names and addresses and removes nothing. The name of
    this computer stays.

GOOD TO KNOW
  - After the computer slept, when the network cable gets a link again, and
    when nothing is heard for 60 seconds, DNETD opens the network card again
    (0.6 or later). SHOW EXECUTOR shows under Link whether the cable has one.
  - SIDTERM and DNCOPY know the names in the database. Their own "rechner"
    entries still work; DNETD's come first.
  - With -a or -i both work without DNETD, using the address given.
  - Address and card can be changed only while no link is active.
  - With DNETD the computer is always visible in DECnet, not just during a
    session. It rejects incoming connections.
  - Settings: C:\ProgramData\DNETD\dnetd.cfg, on Linux /etc/dnetd.cfg.
    Log: dnetd.log next to it (when it gets too long, the old part is dnetd.old), on Linux "journalctl -u dnetd".
  - On Windows every program on this PC may use DNETD and change its settings
    (port 24579, 127.0.0.1 only, not reachable from outside).

LICENSE
  GNU General Public License, version 2 or later, see LICENSE.
  DECnet core: Torsten Bülck, https://github.com/torstenbuelck/amiga-decnet
