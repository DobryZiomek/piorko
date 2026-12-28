/* SPDX-License-Identifier: GPL-3.0-only */
/* piórko - mały emulator terminala dla X11. Wspólne deklaracje rdzenia. */
#ifndef PIORKO_H
#define PIORKO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "uni.h"

#define WERSJA "1.0"

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t  i64;

#define LEN(a)         (sizeof(a) / sizeof *(a))
#define MIN(a, b)      ((a) < (b) ? (a) : (b))
#define MAX(a, b)      ((a) > (b) ? (a) : (b))
#define CLAMP(x, a, b) ((x) < (a) ? (a) : (x) > (b) ? (b) : (x))

static inline u16  r16(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }
static inline u32  r32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static inline void w16(u8 *p, u32 v) { u16 t = (u16)v; memcpy(p, &t, 2); }
static inline void w32(u8 *p, u32 v) { memcpy(p, &v, 4); }

/* ------------------------------------------------------------- komórka
 * Cała komórka ekranu mieści się w 64 bitach; zero to pusta komórka
 * w kolorach domyślnych, więc świeżo przydzielona pamięć jest gotowa.
 *   bity  0-20  znak Unicode
 *   bity 21-30  atrybuty
 *   bity 32-63  kolory: 9 bitów tekstu + 9 bitów tła (0 = domyślny,
 *               1..256 = paleta) albo HI_TC | numer pary 24-bitowej   */
typedef u64 Cell;

#define CP_MASK  0x1fffffull
#define A_BOLD   (1ull << 21)
#define A_FAINT  (1ull << 22)
#define A_ITALIC (1ull << 23)
#define A_ULINE  (1ull << 24)
#define A_BLINK  (1ull << 25)
#define A_REV    (1ull << 26)
#define A_HIDE   (1ull << 27)
#define A_STRIKE (1ull << 28)
#define A_WIDE   (1ull << 29)          /* lewa połowa szerokiego znaku */
#define A_WDUM   (1ull << 30)          /* prawa połowa */

#define C_RGB    0x1000000u            /* kolor logiczny: C_RGB | 0xrrggbb */
#define HI_TC    0x80000000u

typedef struct {
    Cell *c;
    u16 used;                          /* od tej kolumny wszystko == 0 */
    u8 wrap;                           /* tekst przechodzi do następnego */
    u8 dirty;                          /* 1 treść, 2 tylko wygląd kursora */
} Row;

typedef struct {
    int x, y;
    bool wrapnext, origin;
    u64 attr;
    u32 fg, bg;
    u8 cs[4], gl;                      /* zestawy znaków G0-G3 */
} Cursor;

enum {
    M_WRAP    = 1 << 0,  M_INSERT = 1 << 1,  M_ORIGIN = 1 << 2,
    M_LNM     = 1 << 3,  M_APPCUR = 1 << 4,  M_APPKEY = 1 << 5,
    M_REVERSE = 1 << 6,  M_CURSOR = 1 << 7,  M_CBLINK = 1 << 8,
    M_PASTE   = 1 << 9,  M_FOCUS  = 1 << 10, M_ALTSCR = 1 << 11,
    M_SYNC    = 1 << 12,
    M_MX10    = 1 << 13, M_MBTN   = 1 << 14, M_MDRAG  = 1 << 15,
    M_MANY    = 1 << 16, M_MSGR   = 1 << 17, M_MURXVT = 1 << 18,
    M_MPIX    = 1 << 19,
    M_MOUSE   = M_MX10 | M_MBTN | M_MDRAG | M_MANY,
};

typedef struct {
    int cols, rows;
    Row *row;                          /* aktywny ekran */
    Row *scr[2];                       /* 0 główny, 1 alternatywny */
    Cell *mem[2];
    bool alt;
    Cursor c, saved[2];
    Cell pen;                          /* atrybuty i kolory nowych znaków */
    int top, bot;                      /* region przewijania */
    u32 mode;
    int cshape;                        /* DECSCUSR */
    i64 base;                          /* numer bezwzględny wiersza 0 */
    int view;                          /* o ile wierszy cofnięto widok */
    int dtop, dbot;                    /* zakres do odrysowania */
    u32 pal[256], deffg, defbg, curcol;
    char cwd[512];                     /* katalog zgłoszony przez OSC 7 */
} Term;

extern Term T;

/* ---------------------------------------------------------------- term.c */
void term_init(int cols, int rows);
void term_resize(int cols, int rows);
void term_feed(const u8 *p, size_t n);
void term_dirty(int top, int bot);
void term_scroll(int top, int bot, int n);
int  term_history(void);               /* liczba wierszy w historii */
/* Wiersz o numerze bezwzględnym; tmp musi mieć T.cols komórek. */
const Cell *term_line(i64 abs, Cell *tmp, int *used, bool *wrap);
void term_colors(Cell c, u32 *fg, u32 *bg);

/* ---------------------------------------------------------------- main.c */
void  die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
void *xrealloc(void *p, size_t n);
void *xcalloc(size_t n, size_t size);
i64   now_us(void);
void  tty_write(const void *p, size_t n);
void  tty_resize(void);
void  spawn_self(const char *prog);    /* nowe okno, opcjonalnie z programem */
bool  run_read(const char *const *argv, char *out, size_t n);
extern float font_px;                  /* wielkość pisma z opcji -s */

/* ------------------------------------------------------------------- x.c */
typedef struct {
    int fd;
    u32 root, visual, win, pix, gc;
    int depth, w, h;
    u8 render, shm;                    /* kody główne rozszerzeń, 0 = brak */
    u32 f_a8, f_argb, f_win;           /* formaty RENDER */
    u32 pic, gset;                     /* bufor obrazu, zestaw glifów */
    bool ready, busy, visible, focus, closed;
    u32 seq;
} XConn;

extern XConn X;

void x_connect(void);
void x_window(const char *cls, const char *title);
void x_finish(void);
int  x_pump(void);                     /* przetwarza zdarzenia z serwera */
bool x_queued(void);
u8  *x_req(u8 op, u8 data, u32 words);
u8  *x_req_long(u8 op, u8 data, u32 total, u32 here);
void x_data(const void *d, size_t n);
u32  x_id(void);
void x_unid(u32 id);                   /* numer zasobu do ponownego użycia */
void x_flush(void);
void x_sync(void);                     /* znacznik końca klatki */
void x_title(const char *s);
void x_bell(void);
void x_motion(bool all);
void x_newpix(void);
void x_set_owner(u32 which, u32 time);
void x_paste(int clipboard);
void x_zoom(int step);
typedef void (*RowFn)(void *ctx, int y, u32 *dst);
u32  x_image(u32 reuse, int w, int h, RowFn fn, void *ctx);
i64  x_shm_idle(i64 now);              /* po dłuższej przerwie oddaje pamięć obrazów */

/* ---------------------------------------------------------------- draw.c */
extern int cw, ch;                     /* rozmiar komórki w pikselach */
extern int cbase;                      /* linia bazowa od góry komórki */
void draw_setup(void);                 /* po nawiązaniu RENDER */
void draw_font(void);                  /* po zmianie rozmiaru pisma */
void draw_frame(void);
void draw_all(void);
bool draw_blink(void);                 /* true, gdy coś miga */
extern bool blink_off;

/* ---------------------------------------------------------------- font.c */
typedef struct {
    int w, h, x, y;                    /* rozmiar i położenie w komórce */
    const u8 *px;                      /* bajt na piksel, w bajtów na wiersz */
} Glyph;

void font_open(const char *name, float size, int *cw, int *ch);
bool font_glyph(u32 cp, int style, int cells, Glyph *g);
void font_idle(void);                  /* zwalnia odwzorowane pliki */

/* ----------------------------------------------------------------- gfx.c */
extern int gfx_n;
void gfx_command(u8 *s, size_t n);
void gfx_scroll(int top, int bot, int n, bool pushed);
void gfx_clear(int y0, int y1);        /* usuwa położenia w wierszach */
void gfx_reset(bool alt);
void gfx_paint(bool below, const u8 *dirty);
void gfx_resized(void);

/* ----------------------------------------------------------------- png.c */
u8  *inflate_zlib(const u8 *s, size_t n, size_t max, size_t *out);
u8  *png_decode(const u8 *s, size_t n, int *w, int *h);   /* RGBA */

/* ----------------------------------------------------------------- sel.c */
void sel_start(int x, int y, int clicks, bool rect);
void sel_extend(int x, int y);
void sel_done(void);
void sel_clear(void);
bool sel_range(i64 abs, int *x0, int *x1);
void sel_copy(void);                   /* zaznaczenie -> CLIPBOARD */
void sel_set(int clipboard, u8 *s, size_t n);
const u8 *sel_text(int clipboard, size_t *n);
void sel_touch(int top, int bot);      /* treść wierszy się zmieniła */

#endif
