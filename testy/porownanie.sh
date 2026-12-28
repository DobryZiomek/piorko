#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Porównuje piórko ze st w tych samych warunkach: ten sam serwer X (Xvfb),
# ten sam plik z pismem, 15 pikseli, okno 80x24, na przemian oba programy.
# Użycie: testy/porownanie.sh [ścieżka do st] [serie]
set -e
ST=$(command -v "${1:-st}")
SERIE=${2:-3}
cd "$(dirname "$0")/.."
DIR=$PWD
FONT=${FONT:-/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf}
TMP=$(mktemp -d)
trap 'kill $XPID 2>/dev/null; rm -rf "$TMP"' EXIT INT TERM

# numer podany wprost, bo w WSL katalog /tmp/.X11-unix jest tylko do odczytu
Xvfb :$((100 + $$ % 20000)) -displayfd 3 -screen 0 1280x800x24 -nolisten tcp 3>"$TMP/display" >/dev/null 2>&1 &
XPID=$!
while [ ! -s "$TMP/display" ]; do sleep 0.05; done
export DISPLAY=:$(cat "$TMP/display")
unset WAYLAND_DISPLAY

# run_in piorko|st [program pomocniczy z argumentami --] polecenie w terminalu...
# st bierze pismo z fontconfig; :file= wskazuje dokładnie ten sam plik
stfont="DejaVu Sans Mono:file=$FONT:pixelsize=15:antialias=true:autohint=true"
term() {
    name=$1; shift
    case $name in
        piorko) exec "$DIR/bin/piorko" -f "$FONT" -s 15 -g 80x24 -e "$@" ;;
        st) exec "$ST" -f "$stfont" -g 80x24 -e "$@" 2>/dev/null ;;
        pusty) exec "$DIR/bin/pusty" "$@" ;;
    esac
}

sh testy/dane.sh "$TMP"
DATA="tekst zawijanie polski kolory rgb kursor region"
files=$(for t in $DATA; do echo "$TMP/$t"; done)
red='printf "\033[41m\033[2J"; exec sleep 9'

for i in $(seq "$SERIE"); do
    # 1. czas od uruchomienia do pokazania treści
    bin/okno start 20 "$DIR/bin/piorko" -f "$FONT" -s 15 -g 80x24 -e sh -c "$red" >>"$TMP/start.piorko"
    bin/okno start 20 "$ST" -f "$stfont" -g 80x24 -e sh -c "$red" >>"$TMP/start.st"
    # 2. od klawisza do zmiany na ekranie
    bin/okno klawisz 40 "$DIR/bin/piorko" -f "$FONT" -s 15 -g 80x24 -e cat >>"$TMP/klawisz.piorko"
    bin/okno klawisz 40 "$ST" -f "$stfont" -g 80x24 -e cat >>"$TMP/klawisz.st"
    # 3. przepustowość: zwykły program i program pełnoekranowy (bez przeróbki końców wierszy w jądrze)
    for t in piorko st pusty; do
        (term $t "$DIR/bin/tempo" "$TMP/tempo.$t" 30 $files)
        (term $t sh -c "stty -opost; exec '$DIR/bin/tempo' '$TMP/surowo.$t' 30 '$TMP/tekst'")
    done
done

# 4. pamięć po starcie oraz pamięć i czas procesora po wypisaniu 60 MB tekstu
memory() {                             # nazwa, etap, polecenie w terminalu
    rm -f "$TMP/ready"
    (term $1 sh -c "$3; touch '$TMP/ready'; exec sleep 60") &
    pid=$!
    while [ ! -e "$TMP/ready" ]; do sleep 0.05; done
    sleep 0.5
    echo "$2 $(awk '/^Rss:/ { r = $2 } /^Pss:/ { p = $2 } /^Private_/ { u += $2 } END { print r, p, u }' /proc/$pid/smaps_rollup)" \
        "$(awk -v hz="$(getconf CLK_TCK)" '{ print ($14 + $15) * 1000 / hz }' /proc/$pid/stat)" >>"$TMP/memory.$1"
    kill $pid
    wait $pid 2>/dev/null || true
}
for t in piorko st; do
    memory $t start :
    memory $t praca "'$DIR/bin/tempo' /dev/null 60 '$TMP/tekst'"
done

median() { sort -n | awk '{ v[NR] = $1 } END { print v[int((NR + 1) / 2)] }'; }
line() { printf '%-40s %10s %10s %10s\n' "$@"; }
libs() { ldd "$1" | awk '/=> \// { print $3 }' | grep -v -E '/lib[cm]\.so' || true; }
sum() { t=0; for f in "$@"; do t=$((t + $(stat -L -c %s "$f"))); done; echo $t; }

line "" piorko st pusty
for t in "start do treści, ms:start" "klawisz do obrazu, ms:klawisz"; do
    line "${t%:*}" "$(cut -d' ' -f1 "$TMP/${t#*:}.piorko" | median)" "$(cut -d' ' -f1 "$TMP/${t#*:}.st" | median)" ""
done
for t in $DATA; do
    set -- "$t, MB/s"
    for p in piorko st pusty; do set -- "$@" "$(awk -v t=$t '$1 == t { print $2 }' "$TMP/tempo.$p" | median)"; done
    line "$@"
done
set -- "tekst z programu pełnoekranowego, MB/s"
for p in piorko st pusty; do set -- "$@" "$(cut -d' ' -f2 "$TMP/surowo.$p" | median)"; done
line "$@"
value() { awk -v s="$2" -v c="$3" '$1 == s { print $c }' "$TMP/memory.$1"; }
for s in "start:po starcie" "praca:po 60 MB tekstu"; do
    for c in 2:RSS 3:PSS 4:prywatna; do
        line "pamięć ${s#*:}, ${c#*:}, KB" "$(value piorko "${s%:*}" "${c%:*}")" "$(value st "${s%:*}" "${c%:*}")" ""
    done
done
line "procesor na 60 MB tekstu, ms" "$(value piorko praca 5)" "$(value st praca 5)" ""
line "plik programu, B" "$(stat -c %s bin/piorko)" "$(stat -L -c %s "$ST")" ""
line "biblioteki poza libc i libm" "$(libs bin/piorko | wc -l)" "$(libs "$ST" | wc -l)" ""
line "ich rozmiar, B" "$(sum $(libs bin/piorko))" "$(sum $(libs "$ST"))" ""
