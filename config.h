/* SPDX-License-Identifier: GPL-3.0-only */
/* Ustawienia piórka. Po zmianie: make && make install */

/* Rozmiar pisma w pikselach (opcja -s) i okno startowe (opcja -g). */
static const float font_size = 15;
static const int   def_cols = 80, def_rows = 24;

/* Margines wokół tekstu, w pikselach. */
#define BORDER 2

/* Pamięć na historię przewijania. Zwykły wiersz zajmuje tyle bajtów, ile ma
 * znaków, więc 2 MiB to kilkadziesiąt tysięcy wierszy. Pamięć jest zajmowana
 * dopiero w miarę zapełniania. 0 wyłącza historię. */
#define SCROLLBACK (2u << 20)

/* Najdłuższe oczekiwanie na resztę danych przed narysowaniem klatki i czas
 * ciszy, po którym klatka jest rysowana od razu (mikrosekundy). */
#define FRAME_MAX_US  16000
#define FRAME_IDLE_US 1000

/* Limit pamięci obrazów po stronie serwera X. */
#define GFX_QUOTA (256u << 20)

/* Wartość zmiennej TERM. */
#define TERMNAME "xterm-256color"

/* Kolory: 16 podstawowych, potem tekst, tło i kursor. */
static const u32 colors[16] = {
    0x1c1f24, 0xe05561, 0x8cc265, 0xd18f52, 0x3568bd, 0xc162de, 0x56c8d8, 0xc8ccd4,
    0x5c6370, 0xff616e, 0xa5e075, 0xf0a45d, 0x4dc4ff, 0xde73ff, 0x4cd1e0, 0xffffff,
};
#define COL_FG  0xd4d7dd
#define COL_BG  0x14161a
#define COL_CUR 0xe8b04b

/* Pogrubiony tekst w kolorach 0-7 dostaje jasną odmianę (jak w st). */
#define BOLD_BRIGHT 1

/* Rodziny pism: zwykłe, pogrubione, pochyłe, pogrubione pochyłe. */
static const char *const font_files[][4] = {
    { "DejaVuSansMono.ttf", "DejaVuSansMono-Bold.ttf",
      "DejaVuSansMono-Oblique.ttf", "DejaVuSansMono-BoldOblique.ttf" },
    { "LiberationMono-Regular.ttf", "LiberationMono-Bold.ttf",
      "LiberationMono-Italic.ttf", "LiberationMono-BoldItalic.ttf" },
    { "NotoSansMono-Regular.ttf", "NotoSansMono-Bold.ttf", 0, 0 },
};

/* Katalogi przeszukiwane po kolei. Gdy nic nie pasuje, piórko raz pyta
 * program fc-match, więc nie musi być na stałe związane z fontconfig. */
static const char *const font_dirs[] = {
    "/usr/share/fonts/truetype/dejavu",         /* Debian, Ubuntu */
    "/usr/share/fonts/truetype/liberation",
    "/usr/share/fonts/truetype/noto",
    "/usr/share/fonts/TTF",                     /* Arch, Void */
    "/usr/share/fonts/liberation",
    "/usr/share/fonts/noto",
    "/usr/share/fonts/dejavu-sans-mono-fonts",  /* Fedora */
    "/usr/share/fonts/liberation-mono-fonts",
    "/usr/share/fonts/dejavu",                  /* Alpine, Gentoo */
    "/usr/share/fonts/truetype",                /* openSUSE */
    "/usr/local/share/fonts/dejavu",            /* FreeBSD */
    "/usr/X11R6/lib/X11/fonts/TTF",             /* OpenBSD */
    "/usr/X11R7/lib/X11/fonts/TTF",             /* NetBSD */
};

/* Programy uruchamiane skrótem Ctrl+Shift+litera (małe litery ASCII). */
static const struct { char key; const char *prog; } launch[] = {
    { 'f', "pk-pliki" },
    { 'm', "pk-muzyka" },
    { 'k', "pk-kalendarz" },
    { 'y', "pk-yt" },
};
