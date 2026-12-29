#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# proba.sh SYSTEM OBRAZ - instaluje paczkę z wynik/ w czystym kontenerze OBRAZ
# i sprawdza ją w prawdziwym oknie. Serwer X (Xvfb), xdotool i ImageMagick
# działają na zewnątrz, więc kontener ma tylko to, co przyniosła instalacja.
# Zrzuty okien i dziennik instalacji zostają w wynik/zrzuty/.
set -eu
cd "$(dirname "$0")/.."
system=$1 obraz=$2
z=$PWD/wynik/zrzuty/$(echo "$system-$obraz" | tr /: _)
mkdir -p "$z"
wersja=$(sed -n 's/^#define WERSJA "\(.*\)"$/\1/p' src/piorko.h)
bledy=0 k='' xvfb=''
trap 'docker rm -f $k >/dev/null; kill $xvfb' EXIT

export DISPLAY=:$((100 + $$ % 20000))
Xvfb "$DISPLAY" -displayfd 3 -screen 0 1000x700x24 -ac -noreset -nolisten tcp 3>"$z/ekran" 2>"$z/xvfb.txt" &
xvfb=$!
while [ ! -s "$z/ekran" ]; do
    kill -0 $xvfb || { cat "$z/xvfb.txt"; exit 1; }
    sleep .1
done
rm "$z/ekran" "$z/xvfb.txt"
setxkbmap pl
k=$(docker run -d --init --ipc=host -e DISPLAY="$DISPLAY" -e LANG=C.UTF-8 -e KONTO="$(id -u)" \
    -v /tmp/.X11-unix:/tmp/.X11-unix -v "$PWD:/praca:ro" "$obraz" sleep 1800)
echo "== $obraz"
if ! docker exec "$k" sh /praca/pakiety/instaluj.sh "$system" >"$z/instalacja.txt" 2>&1; then
    tail -n 40 "$z/instalacja.txt"
    exit 1
fi

w() { docker exec -u proba -w /home/proba "$k" "$@"; }        # polecenie w kontenerze
czekaj() {                                                    # sekundy warunek...
    ile=$(($1 * 5))
    shift
    until "$@"; do
        ile=$((ile - 1))
        [ $ile -gt 0 ] || return 1
        sleep .2
    done
}
sprawdz() {                                                   # opis warunek...
    opis=$1
    shift
    if "$@"; then
        echo "  dobrze  $opis"
    else
        echo "  BŁĄD    $opis"
        bledy=$((bledy + 1))
    fi
}
otworz() {                                                    # nazwa program...
    n=$1
    shift
    docker exec -d -u proba -w /home/proba "$k" \
        sh -c 'n=$1; shift; piorko -t "$n" -e "$@"; echo $? >"/tmp/kod-$n"' - "$n" "$@"
    okno=$(timeout 15 xdotool search --sync --onlyvisible --name "^$n\$" | head -n 1)
    if [ -z "$okno" ]; then
        echo "  BŁĄD    okno „$n” się nie otworzyło"
        exit 1
    fi
    xdotool windowfocus --sync "$okno"
}
zrzut() { import -silent -window "$okno" "$z/$1.png"; }
widac() {                                                     # r g b ile - tyle pikseli tej barwy
    import -silent -window "$okno" -depth 8 rgb:- 2>/dev/null | od -v -An -tu1 -w3 |
        awk -v r="$1" -v g="$2" -v b="$3" -v ile="$4" \
            '($1-r)^2 < 65 && ($2-g)^2 < 65 && ($3-b)^2 < 65 { n++ } END { exit n < ile }'
}
kod() { [ "$(w cat "/tmp/kod-$1" 2>/dev/null)" = "$2" ]; }    # okno zamknięte z takim kodem
obraz_okna() { import -silent -window "$okno" -depth 8 rgb:- | cksum; }
stoi() {                                                      # obraz się nie zmienia
    przed=$(obraz_okna)
    sleep 1.5
    [ "$przed" = "$(obraz_okna)" ]
}
idzie() { ! stoi; }

sprawdz "wersja $wersja" [ "$(w piorko -v)" = "piorko $wersja" ]
if [ "$system" != statyczna ]; then
    sprawdz "wpis w menu i ikona" w test -s /usr/share/applications/piorko.desktop -a \
        -s /usr/share/icons/hicolor/scalable/apps/piorko.svg
    sprawdz "są mpv, ffmpeg i yt-dlp" w sh -c \
        'for p in mpv ffmpeg yt-dlp; do command -v $p >/dev/null || exit 1; done'
    sprawdz "jest silnik JavaScript dla yt-dlp" w sh -c \
        'for p in deno qjs node; do command -v $p >/dev/null && exit; done; exit 1'
fi

# ten sam ekran rysuje test-rys, czyli kod sprawdzany w make test
{
    printf '\033[?25l\033[2J\033[HZażółć gęślą jaźń \033[1mpogrubione\033[0m \033[3mpochyłe\033[0m '
    printf '\033[4mpodkreślone\033[0m \033[7modwrócone\033[0m\r\n'
    for i in 0 1 2 3 4 5 6 7; do printf '\033[3%dmbarwa\033[9%dm jasna \033[0m' $i $i; done
    printf '\r\n┌─┬─┐ ╔═╦═╗ ▁▂▃▄▅▆▇█ ░▒▓ ⣿⣷⡇\r\n│ │ │ ║ ║ ║\r\n└─┴─┘ ╚═╩═╝\r\n'
    i=0
    while [ $i -lt 80 ]; do
        printf '\033[48;2;%d;%d;160m ' $((i * 3)) $((255 - i * 3))
        i=$((i + 1))
    done
    printf '\033[0m'
} >"$z/ekran.txt"
bin/test-rys /usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf -o "$z/wzor.ppm" 80x24 <"$z/ekran.txt"
otworz tekst sh -c 'cat "$1"; sleep 60' - "/praca${z#"$PWD"}/ekran.txt"
czekaj 5 widac 0 255 160 100 || true
zrzut tekst
inne=$(compare -metric AE -fuzz 3% "$z/wzor.ppm" "$z/tekst.png" null: 2>&1 || true)
sprawdz "tekst, kolory i ramki jak we wzorze (innych pikseli: $inne z 315664)" [ "${inne%%[!0-9]*}" -lt 1500 ]
xdotool key ctrl+c

otworz klawisze sh
sleep 1    # powłoka Alpine na starcie pyta terminal o położenie kursora i gubi znaki wpisane w tej chwili
xdotool type --delay 20 'echo "zażółć GĘŚLĄ" >napis; exit 7'
xdotool key Return
sprawdz "klawiatura, kod wyjścia programu" czekaj 10 kod klawisze 7
sprawdz "wpisane polskie litery" [ "$(w cat napis)" = "zażółć GĘŚLĄ" ]

w pk-kalendarz -a 2030-01-02 '20:00 próba'
w pk-kalendarz -l 3000 >"$z/kalendarz.txt"
sprawdz "kalendarz: święto" grep -q '^2030-01-01 .*Nowy Rok' "$z/kalendarz.txt"
sprawdz "kalendarz: własne wydarzenie" grep -q '^2030-01-02 .*20:00 *próba' "$z/kalendarz.txt"
otworz kalendarz pk-kalendarz
sleep 1
zrzut kalendarz
xdotool key q
sprawdz "kalendarz: q zamyka okno" czekaj 5 kod kalendarz 0

if w sh -c 'command -v ffmpeg' >/dev/null; then
    w sh -c 'mkdir -p obrazy muzyka
        ffmpeg -v error -f lavfi -i color=c=0xc81e64:s=300x200 -frames:v 1 obrazy/czerwony.png
        # VP9, bo ten format pk-yt wybiera na YouTube
        ffmpeg -v error -f lavfi -i "color=c=0x2060c0:s=320x180:r=25:d=2[a];color=c=0x20a040:s=320x180:r=25:d=20[b];[a][b]concat" \
            -c:v libvpx-vp9 -lossless 1 -deadline realtime -cpu-used 8 -pix_fmt yuv420p film.webm
        ffmpeg -v error -f lavfi -i sine=440:d=60 -metadata title="Próba dźwięku" muzyka/ton.flac'
    otworz obraz sh -c 'pk-obraz -i obrazy/czerwony.png; sleep 60'
    sprawdz "pk-obraz pokazuje zdjęcie" czekaj 10 widac 200 30 100 50000
    zrzut obraz
    xdotool key ctrl+c
    otworz pliki pk-pliki obrazy
    sprawdz "pk-pliki pokazuje podgląd zdjęcia" czekaj 10 widac 200 30 100 5000
    zrzut pliki
    xdotool key q
    sprawdz "pk-pliki: q zamyka okno" czekaj 5 kod pliki 0
fi
if w sh -c 'mpv --vo=help 2>/dev/null | grep -q kitty'; then
    otworz film pk-wideo film.webm
    sprawdz "pk-wideo pokazuje film" czekaj 15 widac 32 96 192 100000
    sprawdz "pk-wideo pokazuje następne klatki" czekaj 10 widac 32 160 64 100000
    zrzut film
    xdotool key q
    sprawdz "pk-wideo: q kończy film" czekaj 5 kod film 0
    # w kontenerze nie ma karty dźwiękowej
    w sh -c 'mkdir -p .config/mpv; echo ao=null >.config/mpv/mpv.conf'
    otworz muzyka pk-muzyka muzyka
    sleep 1
    xdotool key Return
    sprawdz "pk-muzyka gra" czekaj 10 idzie
    zrzut muzyka
    xdotool key space
    sprawdz "pk-muzyka: spacja zatrzymuje" czekaj 5 stoi
    xdotool key q
    sprawdz "pk-muzyka: q zamyka okno" czekaj 5 kod muzyka 0
    # samego YouTube nie da się tu sprawdzić, bo blokuje serwery GitHuba
    echo "  $(w mpv --version | head -n 1 | cut -d' ' -f1-2), yt-dlp $(w yt-dlp --version)," \
        "$(w sh -c 'yt-dlp -v 2>&1' | grep -o 'yt_dlp_ejs-[0-9.]*' || echo 'bez yt-dlp-ejs')"
else
    echo "  bez prób filmu i muzyki: nie ma tu mpv 0.36 lub nowszego"
fi
echo "  błędów: $bledy"
[ $bledy = 0 ]
