%if 0%{?suse_version}
%global pismo dejavu-fonts
%global silnik_js (quickjs or nodejs)
%else
%global pismo dejavu-sans-mono-fonts
%global silnik_js (/usr/bin/qjs or /usr/bin/node)
%endif

Name:           piorko
Version:        1.0
Release:        1%{?dist}%{?suse_version:.suse}
Summary:        Fast X11 terminal with images, videos and music
Summary(pl):    Szybki terminal X11 z obrazami, filmami i muzyką
License:        GPL-3.0-only
URL:            https://github.com/DobryZiomek/piorko
Source0:        %{url}/releases/download/v%{version}/%{name}-%{version}.tar.gz

BuildRequires:  %{pismo}
BuildRequires:  desktop-file-utils
BuildRequires:  gcc
BuildRequires:  make
Requires:       %{pismo}
Requires:       hicolor-icon-theme
Recommends:     %{silnik_js}
Recommends:     /usr/bin/ffmpeg
Recommends:     fontconfig
Recommends:     mpv
Recommends:     yt-dlp

%description
Small X11 terminal that talks to the X server and draws text on its own.
It shows images and videos (kitty graphics protocol) and comes with programs
that run in the terminal: a file browser, a music player, a calendar with
Polish holidays, and YouTube. The programs speak Polish.

%description -l pl
Mały terminal dla X11, który sam rozmawia z serwerem X i sam rysuje pismo.
Pokazuje zdjęcia i filmy (protokół graficzny kitty), a do niego należą
programy działające w terminalu: przeglądarka plików, odtwarzacz muzyki,
kalendarz z polskimi świętami i YouTube.

%prep
%autosetup

%build
%set_build_flags
%make_build

%install
%make_install PREFIX=%{_prefix}

%check
make test SAN=-O1
desktop-file-validate %{buildroot}%{_datadir}/applications/piorko.desktop

%files
%license LICENSE
%doc README.md
%{_bindir}/piorko
%{_bindir}/pk-*
%{_datadir}/applications/piorko.desktop
%{_datadir}/icons/hicolor/scalable/apps/piorko.svg

%changelog
* Tue Dec 29 2026 DobryZiomek <357529668+DobryZiomek@users.noreply.github.com> - 1.0-1
- Pierwsze wydanie
