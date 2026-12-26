#!/bin/bash
# prueft dncopy gegen falsim; braucht root (Netzwerk-Namespace)
cd "$(dirname "$0")"; T=$(mktemp -d); bad=0
export DNETD_SOCKET=$T/keiner    # hier ohne den Dienst
gcc -O1 -std=gnu99 -D_GNU_SOURCE -w -I../.. -I../../common -o $T/falsim falsim.c ../../common/plat_linux.c ../../common/ipc.c ../../decnet/nsp.c ../../decnet/routing.c || exit 1
ip netns add dnt; ip link add dnv0 type veth peer name dnv1 netns dnt
ip link set dnv0 up; ip -n dnt link set dnv1 up
ip netns exec dnt $T/falsim dnv1 > $T/sim.log & P=$!
trap 'kill $P; ip link del dnv0; ip netns del dnt; rm -rf $T' EXIT
cp ../dncopy $T/; cd $T
printf 'karte dnv0\nadresse 1.2\nbenutzer TEST\npasswortdatei %s/pw\nrechner SIM 1.1\n' $T > dncopy.cfg
echo GEHEIM > pw; echo FALSCH > pw2; mkdir ein; sleep .5
ok() { if eval "$2"; then echo "ok   $1"; else echo "FEHL $1"; bad=1; fi; }
D=./dncopy
$D -d SIM:: ; ok Verzeichnis '[ $? = 0 ]'
$D SIM::TEXT.TXT t.txt; ok 'neueste Version, Leerzeile' 'printf "eins\n\ndrei\n" | cmp - t.txt'
$D 'SIM::TEXT.TXT;1' t1.txt; ok 'Version 1' 'printf "alt\n" | cmp - t1.txt'
$D SIM::TEXT.TXT t.txt; ok 'ersetzt nicht ungefragt' '[ $? = 1 ]'
$D -f SIM::TEXT.TXT t.txt; ok 'ersetzt mit -f' '[ $? = 0 ]'
$D 'SIM::*.*' ein; ok Platzhalter '[ $(ls ein | wc -l) = 4 ]'
ok VFC 'printf "hallo\nwelt\n" | cmp - ein/BATCH.LOG'
ok STMLF 'printf "a\nb\n" | cmp - ein/PROG.C'
ok 'EXE Byte fuer Byte' 'python3 -c "import sys;sys.stdout.buffer.write(bytes(i*7&255 for i in range(1300)))" | cmp - ein/IMG.EXE'
python3 -c "
for i in range(6000): print(i, 'Zeile '*(i%9), end='\r\n')" > gross.txt
head -c 300000 /dev/urandom > zufall.bin; : > leer.txt; printf 'ohne Ende' > my.tar.gz
$D gross.txt zufall.bin leer.txt my.tar.gz 'SIM::[TEST]'; ok Hinweg '[ $? = 0 ]'
$D -f SIM::GROSS.TXT SIM::ZUFALL.BIN SIM::LEER.TXT SIM::MY_TAR.GZ ein; ok Rueckweg '[ $? = 0 ]'
ok 'grosser Text' 'tr -d "\r" < gross.txt | cmp - ein/GROSS.TXT'
ok Binaer '[ $(stat -c %s ein/ZUFALL.BIN) = 300032 ] && head -c 300000 ein/ZUFALL.BIN | cmp - zufall.bin'
ok 'leere Datei' '[ ! -s ein/LEER.TXT ] && [ -f ein/LEER.TXT ]'
$D SIM::NIX.DAT .; ok 'fehlt' '[ $? = 1 ]'
$D t.txt SIM::VERBOTEN.TXT; ok 'verboten' '[ $? = 1 ]'
$D -w pw2 -d SIM::; ok 'falsches Passwort' '[ $? = 1 ]'
ok 'Saetze 512' '! grep -q FALSCH sim.log'
ok 'keine Reste' '! ls *.teil ein/*.teil 2>/dev/null'
exit $bad
