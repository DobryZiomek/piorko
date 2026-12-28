#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Tworzy archiwum źródeł wynik/piorko-WERSJA.tar.gz z ostatniego zatwierdzenia
# (commit) i wpisuje jego wersję oraz sumy kontrolne do przepisów paczek.
# Archiwum zależy tylko od treści plików i daty w pakiety/debian/changelog.
set -eu
cd "$(dirname "$0")/.."
wersja=$(sed -n 's/^#define WERSJA "\(.*\)"$/\1/p' src/piorko.h)
data=$(sed -n 's/^ -- .*>  //p' pakiety/debian/changelog | head -n 1)
tar=wynik/piorko-$wersja.tar.gz
mkdir -p wynik
git archive --format=tar --mtime="$data" --prefix="piorko-$wersja/" 'HEAD^{tree}' | gzip -n9 >"$tar"
s256=$(sha256sum "$tar" | cut -d' ' -f1)
s512=$(sha512sum "$tar" | cut -d' ' -f1)
sed -i "s/^version=.*/version=$wersja/; s/^checksum=.*/checksum=$s256/" pakiety/void/template
sed -i "s/^pkgver=.*/pkgver=$wersja/; s/^sha256sums=.*/sha256sums=('$s256')/" pakiety/arch/PKGBUILD
sed -i "s/^pkgver=.*/pkgver=$wersja/; s/^[0-9a-f]*  piorko-.*/$s512  piorko-$wersja.tar.gz/" pakiety/alpine/APKBUILD
sed -i "s/^\(Version: *\).*/\1$wersja/" pakiety/rpm/piorko.spec
printf '%s  %s\n' "$s256" "$tar" "$s512" "$tar"
