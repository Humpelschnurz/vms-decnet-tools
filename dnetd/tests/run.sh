#!/bin/bash
# prueft DNETD, NCP, SIDTERM und DNCOPY ueber den Dienst; braucht root (Netzwerk-Namespace)
cd "$(dirname "$0")"; T=$(mktemp -d); bad=0; S=../../dncopy/tests
export DNETD_SOCKET=$T/sock
gcc -O1 -std=gnu99 -D_GNU_SOURCE -w -I../.. -I../../common -o $T/falsim $S/falsim.c ../../common/plat_linux.c ../../common/ipc.c ../../decnet/nsp.c ../../decnet/routing.c || exit 1
ip netns add dnd; ip link add dnd0 type veth peer name dnd1 netns dnd
ip link set dnd0 up; ip -n dnd link set dnd1 up
ip netns exec dnd $T/falsim dnd1 > $T/sim.log & P=$!
cp ../dnetd ../../ncp/ncp ../../dncopy/dncopy ../../sidterm/sidterm $T/; chmod 755 $T; cd $T
start() { rm -f sock; ./dnetd -c $T/d.cfg > d.log 2>&1 & D=$!; for i in 1 2 3 4 5 6 7 8 9 10; do [ -S sock ] && break; sleep .1; done; }
trap 'kill $P $D; ip link del dnd0; ip netns del dnd; rm -rf $T' EXIT
ok() { if eval "$2"; then echo "ok   $1"; else echo "FEHL $1"; bad=1; fi; }
N=./ncp
$N SHOW KNOWN NODES > o; ok 'ohne DNETD' '[ $? = 1 ] && grep -q "not running" o'
start
echo GEHEIM > pw
./dncopy -d SIM:: < /dev/null > o; ok 'nicht eingerichtet' '[ $? = 2 ] && grep -q "not ready" o'
$N SET EXECUTOR ADDRESS 1.3 NAME PC > o; ok 'Adresse' '[ $? = 0 ]'
$N SET LINE $($N SHOW KNOWN LINES | awk '$2=="dnd0"{print $1}') > o; ok 'Karte' '[ $? = 0 ]'
$N SH EX > o; ok 'Executor' 'grep -q "= 1.3 (PC)" o && grep -Eq "State += on" o'
$N SET NODE 1.1 NAME SIM; ok 'Knoten setzen' '$N SHOW NODE SIM | grep -q "1.1 (SIM)"'
$N define node beta address 1.77; ok 'andere Form' '$N li kn no | grep -q "1.77 (BETA)"'
$N SET NODE 1.77 NAME GAMMA; ok 'umbenennen' '! $N SH NODE BETA && $N SH NODE GAMMA | grep -q 1.77'
$N CLEAR NODE GAMMA; ok 'entfernen' '! $N SHOW KNOWN NODES | grep -q 1.77'
for c in 'SET NODE 99.1 NAME X' 'SET NODE 1.5 NAME 12345' 'SET NODE 1.5 NAME ZULANG7' 'SET NODE' 'FOO' 'SHOW' 'SET LINE 99' 'CLEAR KNOWN NODES' 'CLEAR NODE 1.500' 'SET EXECUTOR ADDRESS'; do
	$N $c > o; ok "Fehler: $c" '[ $? = 1 ] && grep -q %NCP-W o'; done
for i in $(seq 20); do $N SHOW ADJACENT NODES | grep -q 'SIM.*endnode' && break; sleep 1; done
ok 'Hello gehoert' '[ $i -lt 20 ]'
ok 'erreichbar' '$N SHOW ACTIVE NODES | grep -q "SIM.*reachable"'
chmod 755 ncp; su nobody -s /bin/sh -c "$T/ncp SET NODE 1.9 NAME BOESE" > o; ok 'nur root aendert' '[ $? = 1 ] && grep -q NOPRIV o'
su nobody -s /bin/sh -c "$T/ncp SHOW KNOWN NODES" > o; ok 'alle lesen' '[ $? = 0 ]'
$N COPY KNOWN NODES FROM SIM USER FALSCH PASSWORD X > o; ok 'NML lehnt ab' '[ $? = 1 ] && grep -q rejected o'
$N COPY KNOWN NODES FROM SIM > o; ok 'COPY KNOWN NODES' '[ $? = 0 ] && grep -q "^999 nodes received" o'
ok 'eigener Name bleibt' '$N SH EX | grep -q "1.3 (PC)"'
ok 'Namen da' '$N SH KN NO | grep -q "1.1000 (N999)" && $N SH NO ALPHA | grep -q 1.2'
./sidterm -p SIM > o; ok 'SIDTERM ueber den Dienst' '[ $? = 0 ] && grep -q perfectly o'
./sidterm NIX > o; ok 'SIDTERM, Name unbekannt' '[ $? = 1 ]'
# mehrere Programme zugleich ueber die eine Adresse
D1="./dncopy -u TEST -w pw"
head -c 3000000 /dev/urandom > z.bin; for i in 1 2 3 4 5; do cp z.bin z$i.bin; done
$D1 -d SIM:: > o; ok 'Verzeichnis' '[ $? = 0 ] && grep -q IMG.EXE o'
pids=; for i in 1 2 3 4 5; do $D1 z$i.bin SIM:: > o$i 2>&1 & pids="$pids $!"; done
r=0; for p in $pids; do wait $p || r=1; done
ok 'fuenf senden zugleich' '[ $r = 0 ]'
mkdir ein; pids=; for i in 1 2 3 4 5; do $D1 SIM::Z$i.BIN ein > o$i 2>&1 & pids="$pids $!"; done
r=0; for p in $pids; do wait $p || r=1; done
ok 'fuenf holen zugleich' '[ $r = 0 ]'
for i in 1 2 3 4 5; do head -c 3000000 ein/Z$i.BIN | cmp - z.bin || bad=1; done
ok 'keine Links uebrig' '$N SHOW KNOWN LINKS | grep -q "^0 links"'
# abgeschossenes Programm: der Link muss weg
head -c 60000000 /dev/zero > gross.bin
$D1 gross.bin SIM:: > /dev/null 2>&1 & k=$!; sleep .3; ok 'Links zu sehen' '$N SHOW KNOWN LINKS | grep -q "SIM.*DNCOPY.*run"'; kill -9 $k; wait $k 2>/dev/null; sleep .3
ok 'nach kill -9' '$N SHOW KNOWN LINKS | grep -q "^0 links"'
printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | timeout 2 python3 -c "
import socket,sys
s=socket.socket(socket.AF_UNIX);s.connect('$T/sock');s.send(sys.stdin.buffer.read());sys.exit(len(s.recv(10)))"
ok 'Fremdes wird getrennt' '[ $? = 0 ]'
# Neustart: alles noch da
kill $D; wait $D; ok 'Ende' '[ $? = 0 ]'; start
ok 'nach Neustart' '$N SH KN NO | grep -q N999 && $N SH EX | grep -Eq "State += on"'
$D1 -d SIM:: > o; ok 'DNCOPY nach Neustart' '[ $? = 0 ]'
# Karte weg und wieder da
ip link set dnd0 down; sleep 1; ip link set dnd0 up; sleep 6
$D1 -d SIM:: > o; ok 'Karte kurz weg' '[ $? = 0 ]'
# Rechner schlaeft: ein langer Stillstand wie nach dem Ruhezustand
kill -STOP $D; sleep 11; kill -CONT $D; sleep 1
ok 'nach dem Schlaf' 'grep -q asleep d.log && ./dncopy -u TEST -w pw -d SIM:: > o'
# Kabel weg und wieder da
ip -n dnd link set dnd1 down; sleep 3; $N SH EX > o; ok 'Kabel weg' 'grep -q "= down" o && grep -q "no link" d.log'
ip -n dnd link set dnd1 up; sleep 8; ok 'Kabel wieder da' 'grep -q "link again" d.log && $D1 -d SIM:: > o'
$D1 gross.bin SIM:: > o1 2>&1 & k=$!; sleep .3; kill $D; wait $k; ok 'DNETD endet mittendrin' '[ $? = 1 ]'
[ $bad = 0 ] || { tail -20 d.log; cat o; }
exit $bad
