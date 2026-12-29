# piórko

Mały i szybki emulator terminala dla X11, który pokazuje zdjęcia i filmy, a do niego programy działające w terminalu: przeglądarka plików, odtwarzacz muzyki, kalendarz i YouTube.

Terminal sam rozmawia z serwerem X i sam rysuje pismo, więc nie korzysta z Xlib, Xft, FreeType ani fontconfig. Multimedia są w osobnych programach, uruchamianych na żądanie. Dopóki ich nie włączysz, nie zajmują pamięci.

![Pliki z podglądem zdjęcia, film, muzyka i kalendarz w czterech oknach piórka](zasoby/zrzut.png)

## Instalacja

Gotowe paczki dla komputerów x86_64 są na stronie [wydań](https://github.com/DobryZiomek/piorko/releases/latest). Pobierz plik dla swojego systemu i w tym samym katalogu wpisz:

| System | Polecenie |
|---|---|
| Debian 13, Ubuntu 24.04 i 26.04 | `sudo apt install ./piorko_*_amd64.deb` |
| Fedora 44 i 45 | `sudo dnf install ./piorko-*.fc44.x86_64.rpm` |
| openSUSE Leap 16.1 i Tumbleweed | `sudo zypper install --recommends --allow-unsigned-rpm ./piorko-*.suse.x86_64.rpm` |
| Arch | `sudo pacman -U ./piorko-*-x86_64.pkg.tar.zst` |
| Void | `xbps-rindex -a ./piorko-*.xbps`<br>`sudo xbps-install --repository=$PWD piorko` |
| Alpine 3.25 | `sudo apk add --allow-untrusted ./piorko-*.apk` |
| inne | rozpakuj `piorko-*-linux-x86_64.tar.gz` i uruchom `bin/piorko` |

W Debianie, Ubuntu, Fedorze i openSUSE razem z paczką instalują się programy do zdjęć, filmów i YouTube. Najpierw zaktualizuj system (`apt update` i `apt upgrade` albo `dnf upgrade`), bo inaczej instalator może je pominąć. W Archu, Voidzie i Alpine dodaj je sam: `mpv`, `ffmpeg`, `yt-dlp` i silnik JavaScript dla YouTube (`deno` w Archu, `quickjs` w Voidzie i Alpine). Void ma dwa pliki: dla glibc i, z końcówką `x86_64-musl.xbps`, dla musl.

YouTube często się zmienia i wymaga świeżego `yt-dlp`. W Debianie 13 weź go z `trixie-backports`, a w Ubuntu 24.04, które ma wersję z 2024 roku, ze [strony yt-dlp](https://github.com/yt-dlp/yt-dlp/wiki/Installation). Tamten plik zawiera też dodatek `yt-dlp-ejs`. Nie ma go w paczkach Debiana, Ubuntu i Fedory, a bez niego YouTube może nie podać wszystkich jakości.

Fedora i openSUSE mają `ffmpeg` bez formatu HEVC, w którym nagrywa np. iPhone. Pełny jest w RPM Fusion i Packmanie.

Paczki nie są podpisane. Ich sumy kontrolne są w pliku `SHA256SUMS`; sprawdzisz je poleceniem `grep "$(ls -d piorko*)" SHA256SUMS | sha256sum -c`.

## Zależności

Do zbudowania wystarczy kompilator C i `make`.

| Do czego | Co jest potrzebne |
|---|---|
| terminal | serwer X11 (na Waylandzie Xwayland) i pismo TrueType, np. DejaVu Sans Mono |
| wybór pisma po nazwie, znaki spoza głównego pisma | `fc-match` i `fc-list` (pakiet fontconfig) |
| zdjęcia i podglądy | `ffmpeg` |
| filmy i muzyka | `mpv` 0.36 lub nowszy |
| YouTube | aktualny `yt-dlp` i `mpv`; zalecany też silnik JavaScript, np. `quickjs`, `deno` lub `node` |
| podgląd PDF i archiwów (opcjonalnie) | `pdftotext`, `unzip`, `tar` lub `bsdtar` |

W Debianie 13: `apt install gcc make fonts-dejavu fontconfig ffmpeg mpv yt-dlp quickjs`.

## Budowanie

```sh
make
make install PREFIX=$HOME/.local
```

Programy powstają w katalogu `bin/` i działają też bez instalacji. Ustawienia (pismo, kolory, historia, skróty) są w `config.h`; po zmianie zbuduj całość ponownie. Wersję statyczną, bez żadnych bibliotek, daje `make CC=musl-gcc LDFLAGS='-static -s'`.

## Terminal

```
piorko [-f pismo] [-s rozmiar] [-g KOLxWIE] [-d katalog] [-t tytuł] [-c klasa] [-e polecenie ...]
```

| Skrót | Działanie |
|---|---|
| Ctrl+Shift+C, Ctrl+Shift+V | kopiuj, wklej |
| Shift+Insert, środkowy przycisk | wklej zaznaczenie |
| Ctrl+Shift+plus, minus, 0 | większe, mniejsze, zwykłe pismo |
| Shift+PgUp, Shift+PgDn, kółko | przewijanie historii |
| Ctrl+Shift+Home, Ctrl+Shift+End | początek i koniec historii |
| Ctrl+Shift+Enter | nowe okno w tym samym katalogu |
| Ctrl+Shift+F | pliki (`pk-pliki`) |
| Ctrl+Shift+M | muzyka (`pk-muzyka`) |
| Ctrl+Shift+K | kalendarz (`pk-kalendarz`) |
| Ctrl+Shift+Y | YouTube (`pk-yt`) |

Mysz: przeciągnięcie zaznacza, podwójne kliknięcie zaznacza słowo, potrójne wiersz, a z klawiszem Alt powstaje zaznaczenie prostokątne. Gdy program sam obsługuje mysz, przytrzymaj Shift.

Obrazy działają przez protokół graficzny kitty, więc pokazują je też inne programy, które go znają, np. `mpv --vo=kitty`.

## Programy

Każdy program pokazuje najważniejsze klawisze w dolnym wierszu; `q` kończy.

- **`pk-pliki [katalog]`**: podgląd tekstu, zdjęć, filmów, PDF i archiwów. Kopiowanie nie nadpisuje istniejących plików, a usuwanie przenosi je do kosza. Pomoc jest pod `?`. Z opcją `-c plik` zapisuje na koniec ostatni katalog, co pozwala powłoce do niego przejść.
- **`pk-muzyka [katalog|plik]`**: domyślnie otwiera katalog z muzyką z ustawień systemu. Klawisz `z` zamyka okno, a muzyka gra dalej; ponowne uruchomienie wraca do tego samego odtwarzacza.
- **`pk-kalendarz [data]`**: polskie święta i własne wydarzenia, także powtarzane. Wydarzenia są w pliku tekstowym `~/.local/share/piorko/kalendarz.txt`. `pk-kalendarz -l 14` wypisuje najbliższe dwa tygodnie, a `pk-kalendarz -a 2026-12-31 "20:00 Sylwester"` dodaje wydarzenie.
- **`pk-yt [tekst|adres]`**: wyszukuje filmy i odtwarza je w terminalu, w osobnym oknie (`w`) albo jako sam dźwięk (`a`). Podany adres filmu odtwarza od razu.
- **`pk-wideo plik|adres`**: film w terminalu. Spacja zatrzymuje, strzałki przewijają, `9` i `0` zmieniają głośność.
- **`pk-obraz plik|katalog`**: zdjęcia z powiększaniem i obracaniem; z opcją `-i` wypisuje obraz między tekstem.

## Ograniczenia

- Tylko pisma z konturami TrueType. Pisma OpenType z konturami CFF (zwykle `.otf`), bitmapowe i kolorowe emoji nie działają.
- Brak ligatur i pisma od prawej do lewej.
- Zmiana szerokości okna nie łamie wierszy na nowo.
- Bez metod wprowadzania XIM, np. dla języków azjatyckich; klawisze martwe i AltGr działają.
- Obrazy tylko w protokole kitty, bez sixel. W `tmux` i `screen` ich nie widać, a film otwiera się tam w osobnym oknie.
- Przez `ssh` klatki filmu idą samym terminalem i duży film gubi większość z nich; wtedy wybierz mniejszą jakość.
- Tryb 132 kolumn jest pomijany, tak jak w `st`.

## Porównanie ze st

Piórko i `st` 0.9.3 zmierzone tak samo: ten sam serwer X (Xvfb), pismo DejaVu Sans Mono 15 px, okno 80×24, mediana z 3 serii. Oba zbudowane z `-O2`, bez symboli i zbędnych sekcji; w piórku kod, od którego nie zależy szybkość, ma `-Os`. Komputer: Debian 13 w WSL 2, Ryzen 9 9950X3D. Pomiar powtórzysz poleceniem `make pomiary ST=/ścieżka/do/st`.

| | piórko | st |
|---|---:|---:|
| od uruchomienia do treści w oknie | **2,4 ms** | 15,0 ms |
| od klawisza do zmiany obrazu | **1,6 ms** | 2,6 ms |
| pamięć po starcie, RSS | **2484 KB** | 6792 KB |
| pamięć po starcie, tylko własna | **424 KB** | 3640 KB |
| pamięć po 60 MB tekstu, RSS | **4432 KB** | 6792 KB |
| czas procesora na 60 MB tekstu | **480 ms** | 840 ms |
| plik programu | 109 624 B | **88 632 B** |
| biblioteki poza libc i libm | **0** | 14 (3,7 MB) |

Przepustowość w MB/s. Ostatnia kolumna to `testy/pusty.c`, czyli terminal, który dane tylko wyrzuca; pokazuje, ile zajmuje samo przesłanie ich przez jądro.

| Dane | piórko | st | pusty |
|---|---:|---:|---:|
| zwykły tekst | **56** | 53 | 61 |
| długie, zawijane wiersze | **166** | 81 | 118 |
| polski tekst | **77** | 66 | 80 |
| kolory | **79** | 69 | 88 |
| kolory 24-bitowe | **142** | 101 | 118 |
| skoki kursora | **114** | 89 | 114 |
| przewijanie fragmentu ekranu | **31** | 28 | 30 |
| tekst z programu pełnoekranowego | **90** | 53 | 116 |

- `st` wygrywa rozmiarem pliku; z `-Os` ma nawet 76 344 B, a ze zwykłego `make` 106 032 B. Obsługa obrazów to około 14 KB kodu piórka, a własne rysowanie pisma kolejne 11 KB.
- W zwykłym tekście różnica jest mała, bo oba programy czekają głównie na jądro.
- Paczki mają flagi bezpieczeństwa swoich dystrybucji. Z flagami Debiana plik programu rośnie do 125 168 B, start trwa 2,4 ms, a wszystkie wyniki szybkości i pamięci nadal są lepsze niż zwykłego `st`.
- Piórko trzyma do 2 MB historii przewijania, a `st` w wersji podstawowej jej nie ma.
- Film 1080p60 w oknie 1921×1084 zajmował piórku 15% jednego rdzenia, a `mpv` około 145% (dekodowanie bez karty graficznej), bez zgubionych klatek.

## Co sprawdzono

Najdokładniej w Debianie 13 (gcc 14, mpv 0.40, ffmpeg 7.1): na Xvfb, przez Xwayland w Westonie i krótko na pulpicie Windows 11 przez WSLg, z programami bash, vim, less, man, htop, mc, tmux i vttest.

Każdą paczkę serwery GitHuba instalują w czystym kontenerze i sprawdzają w prawdziwym oknie: Debian 13, Ubuntu 24.04 i 26.04, Fedora 44 i 45, openSUSE Leap 16.1 i Tumbleweed, Arch, Alpine 3.25 oraz Void z glibc i musl. Wersję statyczną sprawdzają w Debianie 12 i AlmaLinux 9, bez filmów i muzyki, bo nie ma tam odpowiedniego `mpv`.

Nie sprawdzono: zwykłego pulpitu linuksowego z kartą graficzną, dźwięku ze słuchu (próby były bez dźwięku lub z głośnością zero), YouTube poza Debianem 13, długich filmów i transmisji na żywo z YouTube, BSD ani macOS.

## Testy

`make test` sprawdza bez serwera X analizator sekwencji, rysowanie oraz wspólny kod programów `pk-*`. Test rysowania potrzebuje pisma o stałej szerokości; inne niż domyślne podaje `make test PISMO=/ścieżka/pismo.ttf`. Tam, gdzie kompilator nie ma sanitizerów, np. w Alpine, dodaj `SAN=-O1`. `make pomiary` potrzebuje Xvfb oraz bibliotek libX11 i libXtst.

## Budowanie paczek

Przepisy są w katalogu `pakiety/`. [GitHub Actions](.github/workflows/paczki.yml) buduje każdą paczkę w jej własnym systemie, instaluje ją w czystych kontenerach i sprawdza w prawdziwym oknie tekst, klawiaturę, kalendarz, zdjęcia, pliki, film i muzykę. Z Dockerem zrobisz to samo u siebie, np. dla Voida:

```sh
sh pakiety/sumy.sh
docker run --rm --privileged -v "$PWD:/praca" ghcr.io/void-linux/void-glibc-full sh /praca/pakiety/zbuduj.sh void
```

Nowe wydanie:

1. Zmień `WERSJA` w `src/piorko.h`, dopisz zmiany w `pakiety/debian/changelog` i `pakiety/rpm/piorko.spec`, potem zatwierdź je w Gicie.
2. Uruchom `sh pakiety/sumy.sh`, które wpisze do przepisów wersję i sumy kontrolne, i zatwierdź przepisy.
3. Wyślij znacznik `vX.Y`. Gdy wszystkie próby przejdą, paczki trafią na stronę wydań.

## Licencja

Piórko jest wolnym oprogramowaniem na licencji [GPL w wersji 3](LICENSE).
