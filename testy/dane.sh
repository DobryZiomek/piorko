#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Tworzy w podanym katalogu powtarzalne dane do pomiaru przepustowości.
set -e
cd "$1"

# zwykły tekst: wiersze różnej długości, jak dziennik systemowy albo kod
awk 'BEGIN { srand(1); for (i = 0; i < 20000; i++) {
    s = sprintf("%06d ", i); n = 20 + int(rand() * 55);
    while (length(s) < n) s = s substr("lorem ipsum dolor sit amet consectetur adipiscing elit sed do", 1 + int(rand() * 40), 3 + int(rand() * 9)) " ";
    print s } }' > tekst

# długie wiersze, które terminal musi zawijać
awk 'BEGIN { for (i = 0; i < 1200; i++) { s = ""; for (k = 0; k < 20; k++) s = s "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOP"; print s } }' > zawijanie

awk 'BEGIN { for (i = 0; i < 20000; i++) print i " Zażółć gęślą jaźń. Pchnąć w tę łódź jeża lub ośm skrzyń fig." }' > polski

# kolory z palety, jak ls albo podświetlanie składni
awk 'BEGIN { srand(2); for (i = 0; i < 15000; i++) { s = "";
    for (k = 0; k < 8; k++) s = s sprintf("\033[%d;%dmslowo%d\033[0m ", int(rand() * 2), 30 + int(rand() * 8), k); print s } }' > kolory

# każdy znak w innym kolorze 24-bitowym
awk 'BEGIN { for (i = 0; i < 2500; i++) { s = "";
    for (k = 0; k < 78; k++) s = s sprintf("\033[38;2;%d;%d;%dm#", (i * 3 + k) % 256, (k * 3) % 256, (i + k * 2) % 256); print s "\033[m" } }' > rgb

# program pełnoekranowy: skoki kursora i małe zmiany
awk 'BEGIN { srand(3); printf "\033[?1049h"; for (i = 0; i < 90000; i++)
    printf "\033[%d;%dH%c", 1 + int(rand() * 24), 1 + int(rand() * 80), 65 + int(rand() * 26); printf "\033[?1049l" }' > kursor

# przewijanie fragmentu ekranu, jak w edytorze
awk 'BEGIN { printf "\033[?1049h\033[2;22r"; for (i = 0; i < 60000; i++) printf "\033[22;1H\nwiersz %d", i; printf "\033[r\033[?1049l" }' > region
