#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Instaluje paczkę z wynik/ w czystym kontenerze tak, jak opisuje to README,
# i zakłada zwykłe konto do prób. Użycie: instaluj.sh SYSTEM
set -eu
cd "$(dirname "$0")/../wynik"
case $1 in
deb)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -q
    apt-get install -qy ./piorko_*.deb
    ;;
fedora)
    # w obrazach kontenerów, inaczej niż w zwykłej Fedorze, zalecane pakiety są wyłączone
    dnf -y install --setopt=install_weak_deps=True ./piorko-*.rpm
    ;;
opensuse)
    zypper -n install --recommends --allow-unsigned-rpm ./piorko-*.rpm
    ;;
arch)
    pacman -Syu --noconfirm
    pacman -U --noconfirm ./piorko-*.pkg.tar.zst
    pacman -S --noconfirm --needed mpv ffmpeg yt-dlp
    ;;
alpine)
    apk add --allow-untrusted ./piorko-*.apk mpv ffmpeg yt-dlp
    ;;
void)
    mkdir /tmp/repo
    cp ./piorko-*.xbps /tmp/repo/
    xbps-install -Syu xbps
    xbps-install -yu
    xbps-rindex -a /tmp/repo/*.xbps
    xbps-install -y --repository=/tmp/repo piorko mpv ffmpeg yt-dlp
    ;;
statyczna)
    if command -v dnf >/dev/null; then
        dnf -y install dejavu-sans-mono-fonts
    else
        apt-get update -q
        apt-get install -qy fonts-dejavu-core ffmpeg
    fi
    tar xf ./piorko-*-linux-*.tar.gz -C /opt
    ln -s /opt/piorko-*/bin/* /usr/local/bin/
    ;;
esac
if command -v useradd >/dev/null; then
    useradd -m -u "${KONTO:-1000}" proba
else
    adduser -D -u "${KONTO:-1000}" proba
fi
