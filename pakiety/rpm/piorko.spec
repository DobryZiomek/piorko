%if 0%{?suse_version}
%global pismo dejavu-fonts
%else
%global pismo dejavu-sans-mono-fonts
%endif

Name:           piorko
Version:        1.0
Release:        1%{?dist}%{?suse_version:.suse}
Summary:        Szybki terminal X11 z obrazami, filmami i muzyką
License:        GPL-3.0-only
URL:            https://github.com/DobryZiomek/piorko
Source0:        %{url}/releases/download/v%{version}/%{name}-%{version}.tar.gz

BuildRequires:  %{pismo}
BuildRequires:  desktop-file-utils
BuildRequires:  gcc
BuildRequires:  make
Requires:       %{pismo}
Requires:       hicolor-icon-theme
Recommends:     /usr/bin/ffmpeg
Recommends:     fontconfig
Recommends:     mpv
Recommends:     yt-dlp

%description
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
* Mon Dec 28 2026 DobryZiomek <357529668+DobryZiomek@users.noreply.github.com> - 1.0-1
- Pierwsze wydanie
