#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Buduje paczkę narzędziami systemu, w którym działa. Uruchamiać w kontenerze,
# bo instaluje programy i zakłada konto:
#   sh pakiety/sumy.sh
#   docker run --rm --privileged -v "$PWD:/praca" OBRAZ sh /praca/pakiety/zbuduj.sh CEL
# CEL to deb, rpm, arch, alpine, void albo statyczna. Paczka trafia do wynik/.
set -eu
cd "$(dirname "$0")/.."
skad=$PWD
wersja=$(sed -n 's/^#define WERSJA "\(.*\)"$/\1/p' src/piorko.h)
tar=$skad/wynik/piorko-$wersja.tar.gz
b=/tmp/budowa
mkdir -p $b

# makepkg, abuild i xbps-src nie działają na koncie administratora
konto() {
    if command -v useradd >/dev/null; then useradd -m "$@" budowa; else adduser -D budowa; fi
    chown -R budowa $b
}
jako() { su -s /bin/sh budowa -c "cd $b && $1"; }

case $1 in
deb)
    export DEBIAN_FRONTEND=noninteractive DEB_BUILD_OPTIONS=noautodbgsym
    apt-get update -q
    apt-get install -qy --no-install-recommends build-essential debhelper fonts-dejavu-core
    cd $b
    tar xf "$tar"
    cd "piorko-$wersja"
    cp -r "$skad/pakiety/debian" .
    dpkg-buildpackage -b -us -uc
    cp $b/*.deb "$skad/wynik/"
    ;;
rpm)
    if command -v zypper >/dev/null; then
        # gcc-PIE włącza PIE, tak jak przy budowaniu paczek openSUSE
        zypper -nq install rpm-build make gcc gcc-PIE gzip tar dejavu-fonts desktop-file-utils
    else
        dnf -qy install rpm-build make gcc dejavu-sans-mono-fonts desktop-file-utils
    fi
    mkdir -p $b/SOURCES
    cp "$tar" $b/SOURCES/
    rpmbuild -bb --define "_topdir $b" "$skad/pakiety/rpm/piorko.spec"
    find $b/RPMS -name 'piorko-[0-9]*.rpm' -exec cp {} "$skad/wynik/" \;
    ;;
arch)
    pacman -Syu --noconfirm --needed base-devel ttf-dejavu hicolor-icon-theme
    cp "$skad/pakiety/arch/PKGBUILD" "$tar" $b/
    konto
    jako "PACKAGER='$(sed -n 's/^# Maintainer: //p' "$skad/pakiety/arch/PKGBUILD")' makepkg --noconfirm"
    find $b -name 'piorko-[0-9]*.pkg.tar.zst' -exec cp {} "$skad/wynik/" \;
    ;;
alpine)
    apk add -q alpine-sdk
    mkdir -p $b/piorko
    cp "$skad/pakiety/alpine/APKBUILD" "$tar" $b/piorko/
    konto
    addgroup budowa abuild
    jako 'abuild-keygen -an'
    find /home/budowa -name '*.rsa.pub' -exec cp {} /etc/apk/keys/ \;
    jako "cd piorko && SRCDEST=$b/piorko REPODEST=$b/repo abuild -r"
    find $b/repo -name 'piorko-[0-9]*.apk' -exec cp {} "$skad/wynik/" \;
    ;;
void)
    xbps-install -Syu xbps
    xbps-install -yu
    xbps-install -y bash curl git
    git clone -q --depth 1 https://github.com/void-linux/void-packages $b/vp
    mkdir -p $b/vp/srcpkgs/piorko "$b/vp/hostdir/sources/piorko-$wersja"
    cp "$skad/pakiety/void/template" $b/vp/srcpkgs/piorko/
    cp "$tar" "$b/vp/hostdir/sources/piorko-$wersja/"
    echo XBPS_CHROOT_CMD=uchroot >>$b/vp/etc/conf
    konto -G xbuilder
    jako 'cd vp && ./xbps-src binary-bootstrap && ./xbps-src -Q pkg piorko'
    find $b/vp/hostdir/binpkgs -name 'piorko-[0-9]*.xbps' -exec cp {} "$skad/wynik/" \;
    ;;
statyczna)
    apk add -q build-base font-dejavu
    cd $b
    tar xf "$tar"
    cd "piorko-$wersja"
    make LDFLAGS='-static -s'
    make test SAN=-O1
    cel=piorko-$wersja-linux-$(uname -m)
    make install DESTDIR=$b/ PREFIX="$cel"
    cp README.md LICENSE "$b/$cel/"
    tar czf "$skad/wynik/$cel.tar.gz" -C $b "$cel"
    ;;
*)
    echo "nieznany cel: $1" >&2
    exit 1
    ;;
esac
ls -l "$skad/wynik"
