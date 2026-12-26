#!/bin/bash
# prueft LAT in SIDTERM, allein und ueber DNETD; braucht root (Netzwerk-Namespace)
cd "$(dirname "$0")"; T=$(mktemp -d); bad=0
export DNETD_SOCKET=$T/sock
gcc -O1 -std=gnu99 -D_GNU_SOURCE -w -I../.. -I../../common -o $T/latsim latsim.c ../lat.c ../../common/plat_linux.c ../../common/ipc.c || exit 1
ip netns add lat; ip link add lat0 type veth peer name lat1 netns lat
ip link set lat0 up; ip -n lat link set lat1 up
cp ../../dnetd/dnetd ../../ncp/ncp ../../sidterm/sidterm $T/; cd $T
trap 'kill $P $D 2>/dev/null; ip link del lat0; ip netns del lat; rm -rf $T' EXIT
sim() { [ -z "$P" ] || { kill $P; wait $P; }; ip netns exec lat ./latsim lat1 "$@" > sim.log & P=$!; }
ok() { if eval "$2"; then echo "ok   $1"; else echo "FEHL $1"; bad=1; tail -5 o; fi; }
L="./sidterm -q -i lat0"
# der Text ist laenger als jeder Puffer; jede Zeile muss vollstaendig zurueckkommen
for i in $(seq 1 400); do echo "zeile $i abcdefghijklmnopqrstuvwxyz"; done > lang.txt
cat > s1 <<X
zeit 20
warte Username:
sende hallo
warte <hallo>
sende wer
warte [?62;1;6c
taste 0D
sende ton
warte <ton>
sende halt
sende danach
warte <danach>
datei lang.txt
warte <zeile 400 abcdefghijklmnopqrstuvwxyz>
sende ende
warte NIE
X
ganz() { tr -d '\r' < o | grep -c '^<zeile [0-9]* abcdefghijklmnopqrstuvwxyz>$'; }
sim TESTVAX; sleep .3
a=$(date +%s%N); $L -v -x s1 /LAT testvax > o; r=$?; b=$(date +%s%N)
ok 'Sitzung ohne DNETD' '[ $r = 0 ] && grep -q "Session ended" o'
ok 'alle Zeilen' '[ $(ganz) = 400 ]'
ok 'nichts verloren' '! grep -q "$(printf "\007")" o'
ok 'XOFF haelt an' '[ $(((b-a)/1000000)) -gt 2000 ]'
ok 'kein XOFF und kein Ton im Text' '! grep -qP "\x13|\x11|S@" o'
grep -q "ton:" sidterm.log; ok 'Ton erkannt' '[ $? = 0 ]'
sim TESTVAX 7; sleep .3
# jede Wiederholung kostet 250 ms, daher weniger Zeilen
head -40 lang.txt > kurz.txt; sed 's/lang.txt/kurz.txt/;s/zeile 400/zeile 40/' s1 > s7
$L -x s7 -l TESTVAX > o; ok 'jeder 7. Rahmen verloren' '[ $? = 0 ] && [ $(ganz) = 40 ]'
sim TESTVAX; sleep .3
./dnetd -c d.cfg > d.log 2>&1 & D=$!; sleep .5
./ncp SET EXECUTOR ADDRESS 1.3 NAME MEINPC > /dev/null; ./ncp SET LINE $(./ncp SHOW KNOWN LINES | awk '$2=="lat0"{print $1}') > o
./sidterm -q /LAT NIX < /dev/null > nix & U=$!
sim TESTVAX; sleep .3
./ncp SHOW KNOWN SERVICES > o; ok 'Dienste in NCP' 'grep -q "TESTVAX.*LATSIM" o && ! grep -q "$(printf "\033")" o'
./sidterm /LAT > o; ok 'Dienste in SIDTERM' '[ $? = 0 ] && grep -q TESTVAX o'
pids=; for i in 1 2 3 4; do ./sidterm -q -x s1 /LAT TESTVAX > o$i & pids="$pids $!"; done
sleep .7; ./ncp SHOW KNOWN LINKS > o; ok 'vier Links' 'grep -c "TESTVAX.*LAT.*SIDTERM.*run" o | grep -q 4'
r=0; for p in $pids; do wait $p || r=1; done; ok 'vier zugleich ueber DNETD' '[ $r = 0 ]'
for i in 1 2 3 4; do cp o$i o; ok "Text $i" '[ $(ganz) = 400 ]'; done
ok 'Name von DNETD' 'grep -q "MEINPC/SIDTERM" sim.log'
printf 'warte Username:\nwarte NIE\n' > s2
./sidterm -q -x s2 /LAT TESTVAX > o & k=$!; sleep 1; kill -9 $k; wait $k 2>/dev/null; sleep .5
ok 'nach kill -9' './ncp SHOW KNOWN LINKS | grep -q "^0 links" && tail -1 sim.log | grep -q ENDE'
kill -9 $P; wait $P 2>/dev/null; P=
./sidterm -q -x s2 /LAT TESTVAX > o; ok 'Rechner tot' '[ $? = 1 ] && grep -q "does not answer" o'
echo '(wartet den Rest der 70 s auf den unbekannten Dienst)'
wait $U; r=$?; cp nix o; ok 'unbekannter Dienst' '[ $r = 1 ] && grep -q "no such service" o'
exit $bad
