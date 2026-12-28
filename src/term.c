/* SPDX-License-Identifier: GPL-3.0-only */
/* Stan ekranu i analiza sekwencji sterujących. Ten plik nie wie nic o X11,
 * dzięki czemu testy uruchamiają go bez serwera graficznego. */
#include "piorko.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "../config.h"

Term T;
#define C T.c

enum { S_GROUND, S_ESC, S_CSI, S_STR, S_STRESC };

#define MAXPAR 32
static struct {
    u32 p[MAXPAR];
    u32 sub;                           /* bit i: parametr po dwukropku */
    int n;
    bool over;
    u8 priv, inter;
} cs;

static u8 st, esc_i;                   /* stan analizatora */
static u8 str_t;                       /* rodzaj ciągu: ] P _ ^ X k */
static u8 *str;
static size_t str_n, str_cap;
static bool str_bad;
static u8 ubuf[4], un, uneed;          /* znak UTF-8 rozcięty między odczytami */
static u32 last_cp;                    /* dla REP */
static u8 *tabs;
static Row *rowbuf;                    /* wiersze odłożone na czas przewijania */
static u32 saved_modes;
static void set_title(const char *s);
static char titles[4][128];
static int ntitles;
static char title[256];

/* ------------------------------------------------------ kolory 24-bitowe
 * Komórka przechowuje tylko numer pary (tekst, tło). Gdy tablica się zapełni,
 * nieużywane pary są usuwane przez przejrzenie obu ekranów. */

typedef struct { u32 fg, bg; } Pair;
static Pair *tc;
static u32 *tc_idx, tc_n, tc_cap;
static bool tc_nogc;                   /* w trakcie przebudowy tylko rośnij */

static u32 tc_hash(u32 f, u32 b)
{
    u32 h = f * 0x9e3779b1u ^ b * 0x85ebca77u;
    return h ^ h >> 15;
}

static void tc_index(void)
{
    u32 i, h, m = tc_cap * 2 - 1;

    memset(tc_idx, 0, tc_cap * 2 * sizeof *tc_idx);
    for (i = 0; i < tc_n; i++) {
        for (h = tc_hash(tc[i].fg, tc[i].bg) & m; tc_idx[h]; h = (h + 1) & m);
        tc_idx[h] = i + 1;
    }
}

static void tc_grow(void)
{
    tc_cap = tc_cap ? tc_cap * 2 : 256;
    tc = xrealloc(tc, tc_cap * sizeof *tc);
    tc_idx = xrealloc(tc_idx, tc_cap * 2 * sizeof *tc_idx);
    tc_index();
}

static void tc_gc(void)
{
    u32 *map = xcalloc(tc_n, sizeof *map), n = 0, i;
    Pair *np = xcalloc(tc_cap, sizeof *np);

    for (int s = 0; s < 2; s++) {
        if (!T.scr[s]) continue;
        for (int y = 0; y < T.rows; y++) {
            Row *r = &T.scr[s][y];
            for (int x = 0; x < r->used; x++) {
                u32 hi = r->c[x] >> 32;
                if (!(hi & HI_TC)) continue;
                i = hi & ~HI_TC;
                if (!map[i]) { np[n] = tc[i]; map[i] = ++n; }
                r->c[x] = (r->c[x] & 0xffffffffu) | (u64)(HI_TC | (map[i] - 1)) << 32;
            }
        }
    }
    if ((i = T.pen >> 32) & HI_TC) {   /* bieżące pióro też trzyma numer pary */
        i &= ~HI_TC;
        if (!map[i]) { np[n] = tc[i]; map[i] = ++n; }
        T.pen = (T.pen & 0xffffffffu) | (u64)(HI_TC | (map[i] - 1)) << 32;
    }
    free(map);
    free(tc);
    tc = np;
    tc_n = n;
    tc_index();
}

static u32 tc_get(u32 f, u32 b)
{
    u32 h, m;

    if (tc_n == tc_cap) {
        if (tc_cap && !tc_nogc) tc_gc();
        if (tc_n >= tc_cap / 2) tc_grow();
    }
    m = tc_cap * 2 - 1;
    for (h = tc_hash(f, b) & m; tc_idx[h]; h = (h + 1) & m) {
        Pair *p = &tc[tc_idx[h] - 1];
        if (p->fg == f && p->bg == b) return tc_idx[h] - 1;
    }
    tc[tc_n].fg = f;
    tc[tc_n].bg = b;
    tc_idx[h] = ++tc_n;
    return tc_n - 1;
}

static u32 color_bits(u32 f, u32 b)
{
    return (f | b) & C_RGB ? HI_TC | tc_get(f, b) : f | b << 9;
}

static void pen_update(void)
{
    T.pen = (u64)color_bits(C.fg, C.bg) << 32 | C.attr;
}

/* Pusta komórka z bieżącym tłem. */
static Cell blank(void)
{
    return C.bg ? (u64)color_bits(0, C.bg) << 32 : 0;
}

static u32 color_rgb(u32 c, u32 def)
{
    return !c ? def : c & C_RGB ? c & 0xffffff : T.pal[(c - 1) & 255];
}

void term_colors(Cell c, u32 *fg, u32 *bg)
{
    u32 hi = c >> 32, f, b, t;

    if (hi & HI_TC) { f = tc[hi & ~HI_TC].fg; b = tc[hi & ~HI_TC].bg; }
    else { f = hi & 511; b = hi >> 9 & 511; }
    if (BOLD_BRIGHT && c & A_BOLD && f >= 1 && f <= 8) f += 8;
    f = color_rgb(f, T.deffg);
    b = color_rgb(b, T.defbg);
    if (c & A_FAINT) f = ((f & 0xfefefe) >> 1) + ((b & 0xfefefe) >> 1);
    if (!(c & A_REV) != !(T.mode & M_REVERSE)) { t = f; f = b; b = t; }
    if (c & A_HIDE) f = b;
    *fg = f;
    *bg = b;
}

/* ------------------------------------------------------------- historia
 * Wiersze, które opuściły ekran, leżą w pierścieniu bajtów jako rekordy
 * [długość][treść][długość]. Treść to bajt "przechodzi dalej", tekst UTF-8
 * (bajt 0 = pusta komórka) i znaczniki zmiany stylu 1 i 2. */

static struct {
    u8 *b;
    u32 head, tail, end;               /* zapis, najstarszy, koniec przed zawinięciem */
    bool wrapped;
    int lines;
    u32 gen;                           /* rośnie przy każdej zmianie */
} sb;

static void sb_drop(void)
{
    sb.tail += r16(sb.b + sb.tail) + 4;
    sb.lines--;
    if (sb.wrapped && sb.tail >= sb.end) { sb.tail = 0; sb.wrapped = false; }
    if (!sb.lines) { sb.head = sb.tail = 0; sb.wrapped = false; }
}

static u8 *sb_alloc(u32 n)
{
    u32 need = n + 4;
    u8 *p;

    if (need > SCROLLBACK / 2) return NULL;
    if (!sb.b && !(sb.b = malloc(SCROLLBACK))) return NULL;
    if (sb.head + need > SCROLLBACK) {
        while (sb.wrapped) sb_drop();
        sb.end = sb.head;
        sb.wrapped = sb.lines > 0;
        sb.head = 0;
    }
    while (sb.wrapped && sb.tail < sb.head + need) sb_drop();
    p = sb.b + sb.head;
    w16(p, n);
    w16(p + 2 + n, n);
    sb.head += need;
    sb.lines++;
    sb.gen++;
    return p + 2;
}

static void sb_push(const Row *r)
{
    static u8 tmp[65536];
    const Cell *c = r->c;
    Cell acc = 0, style = 0;
    int n = r->used, i;
    u32 k = 0;
    u8 *d;

    while (n && !c[n - 1]) n--;
    for (i = 0; i < n; i++) acc |= c[i];
    if (acc < 0x80) {                  /* zwykły tekst: bajt na znak */
        if (!(d = sb_alloc(n + 1))) return;
        *d++ = r->wrap;
        for (i = 0; i < n; i++) d[i] = (u8)c[i];
        return;
    }
    tmp[k++] = r->wrap;
    for (i = 0; i < n && k < sizeof tmp - 32; i++) {
        Cell s = c[i] & ~(CP_MASK | A_WIDE);
        if (c[i] & A_WDUM) continue;
        if (s != style) {
            u32 hi = s >> 32;
            style = s;
            w16(tmp + k + 1, (u32)s >> 21);
            if (hi & HI_TC) {
                tmp[k] = 2;
                w32(tmp + k + 3, tc[hi & ~HI_TC].fg);
                w32(tmp + k + 7, tc[hi & ~HI_TC].bg);
                k += 11;
            } else {
                tmp[k] = 1;
                w32(tmp + k + 3, hi);
                k += 7;
            }
        }
        k += utf8_put(c[i] & CP_MASK, tmp + k);
    }
    if ((d = sb_alloc(k))) memcpy(d, tmp, k);
}

static u32 sb_back(u32 pos)
{
    if (!pos) pos = sb.end;
    return pos - r16(sb.b + pos - 2) - 4;
}

static int sb_decode(u32 pos, Cell *out, int cols, bool *wrap)
{
    const u8 *p = sb.b + pos + 2, *e = p + r16(sb.b + pos);
    Cell style = 0;
    int x = 0;

    tc_nogc = true;
    *wrap = *p++;
    while (p < e && x < cols) {
        u32 cp = *p++;
        if (cp == 1) {
            style = (u64)r32(p + 2) << 32 | (u64)r16(p) << 21;
            p += 6;
            continue;
        }
        if (cp == 2) {
            style = (u64)(HI_TC | tc_get(r32(p + 2), r32(p + 6))) << 32 | (u64)r16(p) << 21;
            p += 10;
            continue;
        }
        if (cp >= 0x80) {              /* sami to zapisaliśmy, więc jest poprawne */
            int k = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : 1;
            cp &= 0x3f >> k;
            while (k--) cp = cp << 6 | (*p++ & 0x3f);
        }
        if (cp >= 0x300 && cp_width(cp) == 2) {
            if (x + 1 >= cols) break;
            out[x++] = style | A_WIDE | cp;
            out[x++] = style | A_WDUM;
        } else {
            out[x++] = style | cp;
        }
    }
    tc_nogc = false;
    return x;
}

static void sb_clear(void)
{
    u32 gen = sb.gen + 1;

    free(sb.b);
    memset(&sb, 0, sizeof sb);
    sb.gen = gen;
}

int term_history(void) { return T.alt ? 0 : sb.lines; }

const Cell *term_line(i64 abs, Cell *tmp, int *used, bool *wrap)
{
    static u32 pos;                    /* poprzednio czytany rekord */
    static i64 at = -1;
    static u32 gen;
    i64 y = abs - T.base;
    bool w;

    if (y >= 0) {
        if (y >= T.rows) { *used = 0; if (wrap) *wrap = false; return tmp; }
        *used = MIN(T.row[y].used, T.cols);
        if (wrap) *wrap = T.row[y].wrap;
        return T.row[y].c;
    }
    if (-y > sb.lines) { *used = 0; if (wrap) *wrap = false; return tmp; }
    /* kolejne wiersze czytamy bez szukania od końca */
    if (at >= 0 && abs == at + 1 && gen == sb.gen) {
        pos += r16(sb.b + pos) + 4;
        if (sb.wrapped && pos >= sb.end) pos = 0;
    } else {
        pos = sb.head;
        for (i64 k = -y; k; k--) pos = sb_back(pos);
    }
    at = abs;
    gen = sb.gen;
    *used = sb_decode(pos, tmp, T.cols, &w);
    if (wrap) *wrap = w;
    return tmp;
}

/* --------------------------------------------------------------- ekran */

void term_dirty(int top, int bot)
{
    T.dtop = MIN(T.dtop, top);
    T.dbot = MAX(T.dbot, bot);
}

static void screen_new(int s, int cols, int rows)
{
    T.scr[s] = xcalloc(rows, sizeof(Row));
    T.mem[s] = xcalloc((size_t)cols * rows, sizeof(Cell));
    for (int y = 0; y < rows; y++) T.scr[s][y].c = T.mem[s] + (size_t)y * cols;
}

static void row_clear(Row *r, Cell b)
{
    if (b) {
        for (int x = 0; x < T.cols; x++) r->c[x] = b;
        r->used = T.cols;
    } else {
        memset(r->c, 0, r->used * sizeof(Cell));
        r->used = 0;
    }
    r->wrap = 0;
    r->dirty = 1;
}

/* Czyści kolumny [x0, x1) wiersza y. */
static void clear_cells(int y, int x0, int x1)
{
    Row *r = &T.row[y];
    Cell b = blank();

    if (x0 >= x1) return;
    if (x0 > 0 && r->c[x0] & A_WDUM) r->c[x0 - 1] &= ~(CP_MASK | A_WIDE);
    if (x1 < T.cols && r->c[x1] & A_WDUM) r->c[x1] &= ~A_WDUM;
    if (b) {
        for (int x = x0; x < x1; x++) r->c[x] = b;
        r->used = MAX(r->used, x1);
    } else if (x0 < r->used) {
        int e = MIN(x1, r->used);
        memset(r->c + x0, 0, (e - x0) * sizeof(Cell));
        if (x1 >= r->used) r->used = x0;
    }
    if (x1 == T.cols) r->wrap = 0;
    r->dirty = 1;
}

static void scroll_up(int top, int bot, int n, bool hist)
{
    int h = bot - top + 1, i;
    Row *r = T.row + top;
    bool push = hist && SCROLLBACK && !top && !T.alt;
    Cell b = blank();

    n = MIN(n, h);
    if (push) for (i = 0; i < n; i++) sb_push(&r[i]);
    if (n == 1) {
        Row t = r[0];
        memmove(r, r + 1, (h - 1) * sizeof *r);
        r[h - 1] = t;
        row_clear(&r[h - 1], b);
    } else {
        memcpy(rowbuf, r, n * sizeof *r);
        memmove(r, r + n, (h - n) * sizeof *r);
        memcpy(r + h - n, rowbuf, n * sizeof *r);
        for (i = h - n; i < h; i++) row_clear(&r[i], b);
    }
    if (push) {
        /* wiersze pod regionem stoją w miejscu, ale zmieniają numery */
        if (bot < T.rows - 1) sel_touch(bot + 1, T.rows - 1);
        T.base += n;
        if (T.view) {                  /* widok zostaje przy tym samym tekście */
            T.view = MIN(T.view + n, sb.lines);
            term_dirty(0, T.rows - 1);
        }
    }
    else sel_touch(top, bot);
    if (gfx_n) gfx_scroll(top, bot, n, push);
    term_dirty(top, bot);
}

static void scroll_down(int top, int bot, int n)
{
    int h = bot - top + 1, i;
    Row *r = T.row + top;
    Cell b = blank();

    n = MIN(n, h);
    if (n <= 0) return;
    memcpy(rowbuf, r + h - n, n * sizeof *r);
    memmove(r + n, r, (h - n) * sizeof *r);
    memcpy(r, rowbuf, n * sizeof *r);
    for (i = 0; i < n; i++) row_clear(&r[i], b);
    sel_touch(top, bot);
    if (gfx_n) gfx_scroll(top, bot, -n, false);
    term_dirty(top, bot);
}

void term_scroll(int top, int bot, int n)
{
    if (n > 0) scroll_up(top, bot, n, true);
    else if (n < 0) scroll_down(top, bot, -n);
}

static void linefeed(void)
{
    C.wrapnext = false;
    if (C.y == T.bot) scroll_up(T.top, T.bot, 1, true);
    else if (C.y < T.rows - 1) C.y++;
}

static void move_to(int x, int y)
{
    int lo = 0, hi = T.rows - 1;

    if (T.mode & M_ORIGIN) { lo = T.top; hi = T.bot; }
    C.x = CLAMP(x, 0, T.cols - 1);
    C.y = CLAMP(y, lo, hi);
    C.wrapnext = false;
}

/* Względny ruch w pionie zatrzymuje się na granicy regionu. */
static void move_rows(int n)
{
    int lo = C.y >= T.top ? T.top : 0;
    int hi = C.y <= T.bot ? T.bot : T.rows - 1;

    C.y = CLAMP(C.y + n, lo, hi);
    C.wrapnext = false;
}

static void tab(int n)
{
    int d = n < 0 ? -1 : 1;

    for (n = MIN(abs(n), T.cols); n; n--)
        do C.x += d; while (C.x > 0 && C.x < T.cols - 1 && !tabs[C.x]);
    C.x = CLAMP(C.x, 0, T.cols - 1);
    if (d < 0) C.wrapnext = false;
}

static void insert_cells(int n)
{
    Row *r = &T.row[C.y];

    n = MIN(n, T.cols - C.x);
    if (C.x > 0 && r->c[C.x] & A_WDUM) r->c[C.x - 1] &= ~(CP_MASK | A_WIDE);
    memmove(r->c + C.x + n, r->c + C.x, (T.cols - C.x - n) * sizeof(Cell));
    if (r->used > C.x) r->used = MIN(r->used + n, T.cols);
    if (r->c[T.cols - 1] & A_WIDE) r->c[T.cols - 1] &= ~(CP_MASK | A_WIDE);
    clear_cells(C.y, C.x, C.x + n);
}

static void delete_cells(int n)
{
    Row *r = &T.row[C.y];

    n = MIN(n, T.cols - C.x);
    if (C.x > 0 && r->c[C.x] & A_WDUM) r->c[C.x - 1] &= ~(CP_MASK | A_WIDE);
    if (C.x + n < T.cols && r->c[C.x + n] & A_WDUM) r->c[C.x + n] &= ~A_WDUM;
    memmove(r->c + C.x, r->c + C.x + n, (T.cols - C.x - n) * sizeof(Cell));
    memset(r->c + T.cols - n, 0, n * sizeof(Cell));
    if (r->used > C.x) r->used = MAX(C.x, r->used - n);
    if (C.bg) clear_cells(C.y, T.cols - n, T.cols);
    r->wrap = 0;
    r->dirty = 1;
}

static void alt_screen(bool on)
{
    if (on == T.alt) return;
    gfx_reset(true);
    if (on) {
        screen_new(1, T.cols, T.rows);
    } else {
        free(T.scr[1]);
        free(T.mem[1]);
        T.scr[1] = NULL;
        T.mem[1] = NULL;
    }
    T.alt = on;
    T.row = T.scr[on];
    T.view = 0;
    term_dirty(0, T.rows - 1);
}

static void cursor_save(void)
{
    C.origin = T.mode & M_ORIGIN;
    T.saved[T.alt] = C;
}

static void cursor_load(void)
{
    C = T.saved[T.alt];
    C.x = CLAMP(C.x, 0, T.cols - 1);
    C.y = CLAMP(C.y, 0, T.rows - 1);
    C.wrapnext = C.wrapnext && C.x == T.cols - 1;      /* okno mogło się poszerzyć */
    T.mode = C.origin ? T.mode | M_ORIGIN : T.mode & ~M_ORIGIN;
    pen_update();
}

static void palette_reset(void)
{
    static const u8 lv[6] = { 0, 95, 135, 175, 215, 255 };
    int i;

    for (i = 0; i < 16; i++) T.pal[i] = colors[i];
    for (; i < 232; i++)
        T.pal[i] = lv[(i - 16) / 36] << 16 | lv[(i - 16) / 6 % 6] << 8 | lv[(i - 16) % 6];
    for (; i < 256; i++) T.pal[i] = (8 + 10 * (i - 232)) * 0x10101;
    T.deffg = COL_FG;
    T.defbg = COL_BG;
    T.curcol = COL_CUR;
}

static void soft_reset(void)
{
    T.mode = (T.mode & ~(M_ORIGIN | M_INSERT | M_APPCUR | M_APPKEY)) | M_WRAP | M_CURSOR;
    T.top = 0;
    T.bot = T.rows - 1;
    C.attr = 0;
    C.fg = C.bg = 0;
    memset(C.cs, 'B', 4);
    C.gl = 0;
    C.wrapnext = false;
    pen_update();
    T.saved[T.alt] = C;
    T.saved[T.alt].x = T.saved[T.alt].y = 0;
}

static void reset_tabs(int from)
{
    for (int x = from; x < T.cols; x++) tabs[x] = x && x % 8 == 0;
}

static void full_reset(void)
{
    alt_screen(false);
    gfx_reset(false);
    T.mode = M_WRAP | M_CURSOR | M_ALTSCR;
    T.cshape = 0;
    last_cp = 0;
    x_motion(false);
    palette_reset();
    C = (Cursor){ 0 };
    soft_reset();
    T.saved[1] = T.saved[0];
    for (int y = 0; y < T.rows; y++) row_clear(&T.row[y], 0);
    reset_tabs(0);
    term_dirty(0, T.rows - 1);
}

void term_init(int cols, int rows)
{
    T.cols = cols;
    T.rows = rows;
    screen_new(0, cols, rows);
    T.row = T.scr[0];
    tabs = xcalloc(cols, 1);
    rowbuf = xcalloc(rows, sizeof *rowbuf);
    T.dtop = rows;
    T.dbot = -1;
    full_reset();
}

void term_resize(int cols, int rows)
{
    int oc = T.cols, orows = T.rows, s, y;
    Row *old;
    Cell *omem;

    if (cols == oc && rows == orows) return;
    T.view = 0;
    sel_clear();
    for (s = 0; s < 2; s++) {
        Cursor *cur = s == T.alt ? &C : &T.saved[s];
        int shift, pull = 0;

        if (!(old = T.scr[s])) continue;
        omem = T.mem[s];
        shift = MAX(0, cur->y - rows + 1);
        if (!s) {
            /* co nie mieści się u góry, idzie do historii i z niej wraca */
            for (y = 0; y < shift; y++) sb_push(&old[y]);
            T.base += shift;
            if (rows > orows && !shift) pull = MIN(rows - orows, sb.lines);
        }
        screen_new(s, cols, rows);
        for (y = pull; y--;) {
            Row *r = &T.scr[0][y];
            bool w;
            if (sb.wrapped && !sb.head) { sb.head = sb.end; sb.wrapped = false; }
            sb.head = sb_back(sb.head);
            sb.gen++;
            r->used = sb_decode(sb.head, r->c, cols, &w);
            r->wrap = w && cols == oc;
            if (!--sb.lines) { sb.head = sb.tail = 0; sb.wrapped = false; }
        }
        T.base -= pull;
        for (y = 0; y + pull < rows && y + shift < orows; y++) {
            Row *a = &old[y + shift], *b = &T.scr[s][y + pull];
            b->used = MIN(a->used, cols);
            memcpy(b->c, a->c, b->used * sizeof(Cell));
            b->wrap = a->wrap && cols == oc;
            if (b->used && b->c[b->used - 1] & A_WIDE)
                b->c[b->used - 1] &= ~(CP_MASK | A_WIDE);
        }
        if (cur->wrapnext && cols > oc) cur->x++;      /* za ostatnim znakiem jest już miejsce */
        cur->x = MIN(cur->x, cols - 1);
        cur->y = CLAMP(cur->y + pull - shift, 0, rows - 1);
        cur->wrapnext = false;
        free(old);
        free(omem);
    }
    T.cols = cols;
    T.rows = rows;
    T.row = T.scr[T.alt];
    T.top = 0;
    T.bot = rows - 1;
    tabs = xrealloc(tabs, cols);
    rowbuf = xrealloc(rowbuf, rows * sizeof *rowbuf);
    if (cols > oc) reset_tabs(oc);
    T.dtop = 0;
    T.dbot = rows - 1;
}

/* ------------------------------------------------------------- znaki */

/* Nadpisanie połowy szerokiego znaku kasuje drugą połowę. */
static inline void fix_wide(Row *r, int x, int w)
{
    Cell *c = r->c;

    if (c[x] & A_WDUM && x > 0) c[x - 1] &= ~(CP_MASK | A_WIDE);
    if (x + w < T.cols && c[x + w] & A_WDUM) c[x + w] &= ~A_WDUM;
}

static u32 dec_graphics(u32 c)
{
    static const u16 g[] = {           /* od 0x5f */
        0x00a0, 0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0x00b0,
        0x00b1, 0x2424, 0x240b, 0x2518, 0x2510, 0x250c, 0x2514, 0x253c,
        0x23ba, 0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c, 0x2524, 0x2534,
        0x252c, 0x2502, 0x2264, 0x2265, 0x03c0, 0x2260, 0x00a3, 0x00b7,
    };
    return c >= 0x5f && c <= 0x7e ? g[c - 0x5f] : c;
}

static void esc_dispatch(u8 b);

static void put_cp(u32 cp)
{
    int w = 1;
    Row *r;

    if (cp < 0xa0) {
        if (cp >= 0x80) { esc_i = 0; esc_dispatch(cp - 0x40); return; }
        if (C.cs[C.gl] == '0') cp = dec_graphics(cp);
    } else if (cp >= 0x300 && (w = cp_width(cp)) == 0) {
        /* znak łączący: złóż z poprzednim, jeśli Unicode ma gotową literę */
        int x = C.x - !C.wrapnext;
        Cell *c;
        u32 n;
        if (x < 0) return;
        r = &T.row[C.y];
        c = &r->c[x];
        if (*c & A_WDUM && x) c--;
        if ((n = cp_compose(*c & CP_MASK, cp))) {
            *c = (*c & ~CP_MASK) | n;
            r->dirty = 1;
        }
        return;
    }
    if (C.wrapnext && T.mode & M_WRAP) {
        T.row[C.y].wrap = 1;
        linefeed();
        C.x = 0;
    }
    if (C.x + w > T.cols) {
        if (T.cols < w) return;
        if (T.mode & M_WRAP) { T.row[C.y].wrap = 1; linefeed(); C.x = 0; }
        else C.x = T.cols - w;
    }
    if (T.mode & M_INSERT) insert_cells(w);
    r = &T.row[C.y];
    fix_wide(r, C.x, w);
    r->c[C.x] = T.pen | cp;
    if (w == 2) {
        r->c[C.x] |= A_WIDE;
        r->c[C.x + 1] = T.pen | A_WDUM;
    }
    C.x += w;
    if (C.x > r->used) r->used = C.x;
    r->dirty = 1;
    if (C.x >= T.cols) { C.x = T.cols - 1; C.wrapnext = true; }
    last_cp = cp;
}

/* Długość początkowego ciągu znaków 0x20..0x7e, po osiem bajtów naraz. */
static inline size_t ascii_run(const u8 *p, size_t n)
{
    size_t i = 0;

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    for (; i + 8 <= n; i += 8) {
        u64 v, bad;
        memcpy(&v, p + i, 8);
        bad = ((v - 0x2020202020202020ull) | (v + 0x0101010101010101ull) | v)
              & 0x8080808080808080ull;
        if (bad) return i + (__builtin_ctzll(bad) >> 3);
    }
#endif
    while (i < n && p[i] - 0x20u < 0x5f) i++;
    return i;
}

static const u8 *put_ascii(const u8 *p, const u8 *e)
{
    const u8 *end = p + ascii_run(p, e - p);

    if (T.mode & M_INSERT || C.cs[C.gl] == '0') {
        while (p < end) put_cp(*p++);
        return end;
    }
    last_cp = end[-1];
    while (p < end) {
        Row *r;
        Cell *c, pen;
        int k, i;

        if (C.wrapnext) {
            if (T.mode & M_WRAP) {
                T.row[C.y].wrap = 1;
                linefeed();
                C.x = 0;
            } else {
                p = end - 1;           /* bez zawijania zostaje ostatni znak */
            }
        }
        pen = T.pen;                   /* dopiero tu: linefeed() mógł przenumerować pary */
        r = &T.row[C.y];
        c = r->c + C.x;
        k = MIN(end - p, T.cols - C.x);
        fix_wide(r, C.x, k);
        for (i = 0; i + 8 <= k; i += 8)
            for (int j = 0; j < 8; j++) c[i + j] = pen | p[i + j];
        for (; i < k; i++) c[i] = pen | p[i];
        p += k;
        C.x += k;
        if (C.x > r->used) r->used = C.x;
        r->dirty = 1;
        if (C.x >= T.cols) { C.x = T.cols - 1; C.wrapnext = true; }
    }
    return p;
}

static int utf8_need(u8 b)
{
    return b >= 0xc2 && b <= 0xdf ? 2 : (b & 0xf0) == 0xe0 ? 3 : b >= 0xf0 && b <= 0xf4 ? 4 : 0;
}

static u32 utf8_get(const u8 *s, int n)
{
    static const u32 min[] = { 0, 0, 0x80, 0x800, 0x10000 };
    u32 cp = s[0] & (0x7f >> n);

    for (int i = 1; i < n; i++) cp = cp << 6 | (s[i] & 0x3f);
    return cp < min[n] || cp > 0x10ffff || cp - 0xd800 < 0x800 ? 0xfffd : cp;
}

static const u8 *put_utf8(const u8 *p, const u8 *e)
{
    while (p < e && *p >= 0x80 && st == S_GROUND) {
        int n = utf8_need(*p), i;

        if (!n) { put_cp(0xfffd); p++; continue; }
        for (i = 1; i < n && p + i < e && (p[i] & 0xc0) == 0x80; i++);
        if (i == n) {
            put_cp(utf8_get(p, n));
        } else if (p + i == e) {       /* reszta przyjdzie w następnym odczycie */
            memcpy(ubuf, p, i);
            un = i;
            uneed = n;
            return e;
        } else {
            put_cp(0xfffd);
        }
        p += i;
    }
    return p;
}

/* ------------------------------------------------------ odpowiedzi */

static void reply(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void reply(const char *fmt, ...)
{
    char b[320];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n > 0) tty_write(b, MIN(n, (int)sizeof b - 1));
}

/* ------------------------------------------------------------- tryby */

static const struct { u16 n; u32 bit; } decmode[] = {
    { 1, M_APPCUR }, { 5, M_REVERSE }, { 6, M_ORIGIN }, { 7, M_WRAP },
    { 9, M_MX10 }, { 12, M_CBLINK }, { 25, M_CURSOR }, { 66, M_APPKEY },
    { 1000, M_MBTN }, { 1002, M_MDRAG }, { 1003, M_MANY }, { 1004, M_FOCUS },
    { 1006, M_MSGR }, { 1007, M_ALTSCR }, { 1015, M_MURXVT }, { 1016, M_MPIX },
    { 2004, M_PASTE }, { 2026, M_SYNC },
};

static u32 mode_bit(u32 n)
{
    for (size_t i = 0; i < LEN(decmode); i++)
        if (decmode[i].n == n) return decmode[i].bit;
    return 0;
}

static void set_bit(u32 bit, bool on)
{
    u32 was = T.mode;

    if (bit & M_MOUSE && on) T.mode &= ~M_MOUSE;
    T.mode = on ? T.mode | bit : T.mode & ~bit;
    if (bit == M_ORIGIN) move_to(0, 0);
    if (bit == M_REVERSE && was != T.mode) term_dirty(0, T.rows - 1);
    if (bit & M_MOUSE) x_motion(T.mode & M_MANY);
}

static void dec_mode(u32 n, bool on)
{
    u32 bit = mode_bit(n);

    if (bit) { set_bit(bit, on); return; }
    switch (n) {
    case 47: case 1047:
        alt_screen(on);
        break;
    case 1048:
        if (on) cursor_save(); else cursor_load();
        break;
    case 1049:
        if (on) {
            if (T.alt) break;
            cursor_save();
            alt_screen(true);
        } else {
            alt_screen(false);
            cursor_load();
        }
        break;
    }
}

/* ------------------------------------------------------- CSI ... m */

/* Zwraca numer ostatniego zużytego parametru. */
static int sgr_color(int i, u32 *out)
{
    u32 *p = cs.p, dummy;
    int k = 0;

    if (!out) out = &dummy;
    while (i + 1 + k < cs.n && cs.sub >> (i + 1 + k) & 1) k++;
    if (k) {                           /* 38:2:[przestrzeń]:r:g:b albo 38:5:n */
        int o = i + (k >= 5 ? 3 : 2);
        if (p[i + 1] == 5 && k >= 2) *out = (p[i + 2] & 255) + 1;
        else if (p[i + 1] == 2 && k >= 4)
            *out = C_RGB | (p[o] & 255) << 16 | (p[o + 1] & 255) << 8 | (p[o + 2] & 255);
        return i + k;
    }
    if (i + 2 < cs.n && p[i + 1] == 5) {
        if (p[i + 2] < 256) *out = p[i + 2] + 1;
        return i + 2;
    }
    if (i + 4 < cs.n && p[i + 1] == 2) {
        *out = C_RGB | (p[i + 2] & 255) << 16 | (p[i + 3] & 255) << 8 | (p[i + 4] & 255);
        return i + 4;
    }
    return cs.n;                       /* niepełny kolor: pomiń resztę */
}

static void sgr(void)
{
    for (int i = 0; i < cs.n; i++) {
        u32 a = cs.p[i];

        switch (a) {
        case 0: C.attr = 0; C.fg = C.bg = 0; break;
        case 1: C.attr |= A_BOLD; break;
        case 2: C.attr |= A_FAINT; break;
        case 3: C.attr |= A_ITALIC; break;
        case 4:
            if (i + 1 < cs.n && cs.sub >> (i + 1) & 1 && !cs.p[i + 1]) C.attr &= ~A_ULINE;
            else C.attr |= A_ULINE;
            break;
        case 5: case 6: C.attr |= A_BLINK; break;
        case 7: C.attr |= A_REV; break;
        case 8: C.attr |= A_HIDE; break;
        case 9: C.attr |= A_STRIKE; break;
        case 21: C.attr |= A_ULINE; break;
        case 22: C.attr &= ~(A_BOLD | A_FAINT); break;
        case 23: C.attr &= ~A_ITALIC; break;
        case 24: C.attr &= ~A_ULINE; break;
        case 25: C.attr &= ~A_BLINK; break;
        case 27: C.attr &= ~A_REV; break;
        case 28: C.attr &= ~A_HIDE; break;
        case 29: C.attr &= ~A_STRIKE; break;
        case 38: i = sgr_color(i, &C.fg); break;
        case 48: i = sgr_color(i, &C.bg); break;
        case 58: i = sgr_color(i, NULL); break;
        case 39: C.fg = 0; break;
        case 49: C.bg = 0; break;
        default:
            if (a >= 30 && a <= 37) C.fg = a - 29;
            else if (a >= 40 && a <= 47) C.bg = a - 39;
            else if (a >= 90 && a <= 97) C.fg = a - 81;
            else if (a >= 100 && a <= 107) C.bg = a - 91;
        }
        while (i + 1 < cs.n && cs.sub >> (i + 1) & 1) i++;
    }
    pen_update();
}

/* Opis bieżących atrybutów dla DECRQSS. */
static void sgr_report(void)
{
    static const u8 code[] = { 1, 2, 3, 4, 5, 7, 8, 9 };
    char b[96];
    int n = snprintf(b, sizeof b, "0"), k;
    u32 v[2] = { C.fg, C.bg };

    for (k = 0; k < 8; k++)
        if (C.attr & (A_BOLD << k)) n += snprintf(b + n, sizeof b - n, ";%d", code[k]);
    for (k = 0; k < 2; k++) {
        if (v[k] & C_RGB)
            n += snprintf(b + n, sizeof b - n, ";%d:2::%u:%u:%u", 38 + 10 * k,
                          v[k] >> 16 & 255, v[k] >> 8 & 255, v[k] & 255);
        else if (v[k])
            n += snprintf(b + n, sizeof b - n, ";%d:5:%u", 38 + 10 * k, v[k] - 1);
    }
    reply("\033P1$r%sm\033\\", b);
}

/* ------------------------------------------------------------- CSI */

#define P(i, def) ((i) < cs.n && cs.p[i] ? (int)MIN(cs.p[i], 65535u) : (def))
#define KEY(priv, inter, fin) ((priv) << 16 | (inter) << 8 | (fin))

static void erase_display(int what)
{
    int y;

    switch (what) {
    case 0:
        clear_cells(C.y, C.x, T.cols);
        for (y = C.y + 1; y < T.rows; y++) row_clear(&T.row[y], blank());
        break;
    case 1:
        for (y = 0; y < C.y; y++) row_clear(&T.row[y], blank());
        clear_cells(C.y, 0, C.x + 1);
        break;
    case 2:                            /* tylko to usuwa także obrazy */
        for (y = 0; y < T.rows; y++) row_clear(&T.row[y], blank());
        if (gfx_n) gfx_clear(0, T.rows - 1);
        break;
    case 3:
        sb_clear();
        T.view = 0;
        term_dirty(0, T.rows - 1);
        break;
    }
}

static void csi_dispatch(u8 b)
{
    int n = P(0, 1), i;

    switch (KEY(cs.priv, cs.inter, b)) {
    case '@': insert_cells(n); C.wrapnext = false; break;
    case 'A': move_rows(-n); break;
    case 'B': case 'e': move_rows(n); break;
    case 'C': case 'a': C.x = MIN(C.x + n, T.cols - 1); C.wrapnext = false; break;
    case 'D': C.x = MAX(C.x - n, 0); C.wrapnext = false; break;
    case 'E': move_rows(n); C.x = 0; break;
    case 'F': move_rows(-n); C.x = 0; break;
    case 'G': case '`': C.x = MIN(n, T.cols) - 1; C.wrapnext = false; break;
    case 'H': case 'f':
        move_to(P(1, 1) - 1, n - 1 + (T.mode & M_ORIGIN ? T.top : 0));
        break;
    case 'I': tab(n); break;
    case 'J': case KEY('?', 0, 'J'): erase_display(P(0, 0)); break;
    case 'K': case KEY('?', 0, 'K'):
        i = P(0, 0);
        if (i <= 2) clear_cells(C.y, i ? 0 : C.x, i == 1 ? C.x + 1 : T.cols);
        break;
    case 'L': case 'M':
        if (C.y < T.top || C.y > T.bot) break;
        if (b == 'L') scroll_down(C.y, T.bot, n);
        else scroll_up(C.y, T.bot, n, false);
        C.x = 0;
        C.wrapnext = false;
        break;
    case 'P': delete_cells(n); C.wrapnext = false; break;
    case 'S': scroll_up(T.top, T.bot, n, true); break;
    case 'T': if (cs.n <= 1) scroll_down(T.top, T.bot, n); break;
    case 'X': clear_cells(C.y, C.x, MIN(C.x + n, T.cols)); C.wrapnext = false; break;
    case 'Z': tab(-n); break;
    case 'b': for (i = MIN(n, T.cols * T.rows); i && last_cp; i--) put_cp(last_cp); break;
    case 'c': if (!P(0, 0)) reply("\033[?62;22c"); break;
    case KEY('>', 0, 'c'): if (!P(0, 0)) reply("\033[>1;100;0c"); break;
    case KEY('=', 0, 'c'): if (!P(0, 0)) reply("\033P!|50494f52\033\\"); break;
    case KEY('>', 0, 'q'): if (!P(0, 0)) reply("\033P>|piorko " WERSJA "\033\\"); break;
    case 'd': move_to(C.x, n - 1 + (T.mode & M_ORIGIN ? T.top : 0)); break;
    case 'g':
        if (!P(0, 0)) tabs[C.x] = 0;
        else if (P(0, 0) == 3) memset(tabs, 0, T.cols);
        break;
    case 'h': case 'l':
        for (i = 0; i < cs.n; i++) {
            if (cs.p[i] == 4) set_bit(M_INSERT, b == 'h');
            if (cs.p[i] == 20) set_bit(M_LNM, b == 'h');
        }
        break;
    case KEY('?', 0, 'h'): case KEY('?', 0, 'l'):
        for (i = 0; i < cs.n; i++) dec_mode(cs.p[i], b == 'h');
        break;
    case KEY('?', 0, 's'):
        saved_modes = T.mode;
        break;
    case KEY('?', 0, 'r'):
        for (i = 0; i < cs.n; i++) {
            u32 bit = mode_bit(cs.p[i]);
            if (bit) set_bit(bit, saved_modes & bit);
        }
        break;
    case KEY('?', '$', 'p'): {
        u32 bit = mode_bit(cs.p[0]);
        bool on = T.mode & bit;
        if (cs.p[0] == 47 || cs.p[0] == 1047 || cs.p[0] == 1049) { bit = 1; on = T.alt; }
        reply("\033[?%u;%d$y", cs.p[0], bit ? on ? 1 : 2 : 0);
        break;
    }
    case KEY(0, '$', 'p'): {
        u32 bit = cs.p[0] == 4 ? M_INSERT : cs.p[0] == 20 ? M_LNM : 0;
        reply("\033[%u;%d$y", cs.p[0], bit ? T.mode & bit ? 1 : 2 : 0);
        break;
    }
    case 'm': sgr(); break;
    case 'n':
        if (cs.p[0] == 5) reply("\033[0n");
        if (cs.p[0] == 6)
            reply("\033[%d;%dR", C.y + 1 - (T.mode & M_ORIGIN ? T.top : 0), C.x + 1);
        break;
    case KEY('?', 0, 'n'):
        if (cs.p[0] == 6)
            reply("\033[?%d;%dR", C.y + 1 - (T.mode & M_ORIGIN ? T.top : 0), C.x + 1);
        break;
    case KEY(0, '!', 'p'): soft_reset(); break;
    case KEY(0, ' ', 'q'):
        T.cshape = MIN(P(0, 0), 6);
        T.row[C.y].dirty |= 2;
        break;
    case 'r': {
        int t = P(0, 1) - 1, bo = MIN(P(1, T.rows), T.rows) - 1;
        if (t >= bo) break;
        T.top = t;
        T.bot = bo;
        move_to(0, 0);
        break;
    }
    case 's': cursor_save(); break;
    case 'u': cursor_load(); break;
    case 't':
        switch (P(0, 0)) {
        case 14: reply("\033[4;%d;%dt", T.rows * ch, T.cols * cw); break;
        case 16: reply("\033[6;%d;%dt", ch, cw); break;
        case 18: reply("\033[8;%d;%dt", T.rows, T.cols); break;
        case 22:
            if (ntitles < (int)LEN(titles))
                snprintf(titles[ntitles++], sizeof *titles, "%.127s", title);
            break;
        case 23:
            if (ntitles) set_title(titles[--ntitles]);
            break;
        }
        break;
    }
}

static void control(u8 b);

static const u8 *csi_feed(const u8 *p, const u8 *e)
{
    while (p < e) {
        u8 b = *p++;

        if (b >= '0' && b <= '9') {
            u32 *v = &cs.p[cs.n - 1];
            if (!cs.over && *v < 100000) *v = *v * 10 + b - '0';
        } else if (b == ';' || b == ':') {
            if (cs.n < MAXPAR) {
                if (b == ':') cs.sub |= 1u << cs.n;
                cs.p[cs.n++] = 0;
            } else cs.over = true;
        } else if (b >= 0x40 && b <= 0x7e) {
            st = S_GROUND;
            csi_dispatch(b);
            return p;
        } else if (b >= 0x3c && b <= 0x3f) {
            cs.priv = b;
        } else if (b >= 0x20 && b <= 0x2f) {
            cs.inter = b;
        } else if (b < 0x20) {
            control(b);
            if (st != S_CSI) return p;
        }
    }
    return p;
}

/* --------------------------------------------- ciągi OSC, DCS, APC */

static bool parse_color(const char *s, u32 *out)
{
    u32 v[3], max[3];
    int i, n;

    if (*s == '#') {
        n = strspn(++s, "0123456789abcdefABCDEF");
        if (n % 3 || n < 3 || n > 12) return false;
        n /= 3;
        for (i = 0; i < 3; i++) {
            char t[5] = { 0 };
            memcpy(t, s + i * n, n);
            v[i] = strtoul(t, NULL, 16);
            /* zapis #rgb i pokrewne podaje najstarsze bity */
            max[i] = n == 1 ? 15 : (1u << 4 * n) - 1;
        }
    } else if (!strncmp(s, "rgb:", 4)) {
        s += 4;
        for (i = 0; i < 3; i++) {
            char *q;
            v[i] = strtoul(s, &q, 16);
            n = q - s;
            if (n < 1 || n > 4 || *q != (i < 2 ? '/' : 0)) return false;
            max[i] = (1u << 4 * n) - 1;
            s = q + 1;
        }
    } else return false;
    *out = 0;
    for (i = 0; i < 3; i++) *out = *out << 8 | (v[i] * 255 + max[i] / 2) / max[i];
    return true;
}

static void color_reply(const char *what, u32 c, bool bel)
{
    reply("\033]%s;rgb:%04x/%04x/%04x%s", what, (c >> 16) * 0x101,
          (c >> 8 & 255) * 0x101, (c & 255) * 0x101, bel ? "\a" : "\033\\");
}

static void set_title(const char *s)
{
    if (s != title) snprintf(title, sizeof title, "%s", s);
    for (char *q = title; *q; q++) if ((u8)*q < 0x20) *q = ' ';
    x_title(title);
}

static void osc(bool bel)
{
    char *s = (char *)str, *e, what[24];
    long n = strtol(s, &e, 10);
    u32 *slot[] = { &T.deffg, &T.defbg, &T.curcol };
    static const u32 dflt[] = { COL_FG, COL_BG, COL_CUR };
    u32 c;

    if (e == s || (*e && *e != ';')) return;
    s = *e ? e + 1 : e;
    switch (n) {
    case 0: case 2:
        set_title(s);
        break;
    case 4:
        while (*s) {
            long i = strtol(s, &e, 10);
            char *spec = e + 1, *next;
            if (*e != ';' || i < 0 || i > 255) break;
            if ((next = strchr(spec, ';'))) *next = 0;
            if (!strcmp(spec, "?")) {
                snprintf(what, sizeof what, "4;%ld", i);
                color_reply(what, T.pal[i], bel);
            } else if (parse_color(spec, &c)) T.pal[i] = c;
            if (!next) break;
            s = next + 1;
        }
        term_dirty(0, T.rows - 1);
        break;
    case 7:                            /* file://komputer/katalog */
        if (!strncmp(s, "file://", 7) && (s = strchr(s + 7, '/'))) {
            size_t k = 0;
            for (; *s && k < sizeof T.cwd - 1; s++) {
                char h[3] = { s[0] == '%' ? s[1] : 0, s[0] == '%' && s[1] ? s[2] : 0, 0 };
                long v = strtol(h, &e, 16);
                if (e == h + 2 && v) { T.cwd[k++] = v; s += 2; }
                else T.cwd[k++] = *s;
            }
            T.cwd[k] = 0;
        }
        break;
    case 10: case 11: case 12:
        for (; n <= 12; n++) {
            char *next = strchr(s, ';');
            if (next) *next = 0;
            if (!strcmp(s, "?")) {
                snprintf(what, sizeof what, "%ld", n);
                color_reply(what, *slot[n - 10], bel);
            } else if (parse_color(s, &c)) *slot[n - 10] = c;
            if (!next) break;
            s = next + 1;
        }
        term_dirty(0, T.rows - 1);
        break;
    case 52:                           /* schowek: tylko zapis, bez odczytu */
        if ((e = strchr(s, ';')) && strcmp(e + 1, "?")) {
            bool prim = e > s && !memchr(s, 'c', e - s);
            size_t len = strlen(e + 1);
            u8 *d = xrealloc(NULL, len + 1);
            len = b64_decode((u8 *)e + 1, len, d);
            sel_set(!prim, d, len);
        }
        break;
    case 104:
        if (!*s) for (int i = 0; i < 16; i++) T.pal[i] = colors[i];
        while (*s) {
            long i = strtol(s, &e, 10);
            if (e == s) break;
            if (i >= 0 && i < 16) T.pal[i] = colors[i];
            s = *e ? e + 1 : e;
        }
        term_dirty(0, T.rows - 1);
        break;
    case 110: case 111: case 112:
        *slot[n - 110] = dflt[n - 110];
        term_dirty(0, T.rows - 1);
        break;
    }
}

static void dcs(void)
{
    char *s = (char *)str;

    if (!strncmp(s, "$q", 2)) {        /* DECRQSS */
        s += 2;
        if (!strcmp(s, "m")) sgr_report();
        else if (!strcmp(s, "r")) reply("\033P1$r%d;%dr\033\\", T.top + 1, T.bot + 1);
        else if (!strcmp(s, " q")) reply("\033P1$r%d q\033\\", T.cshape);
        else reply("\033P0$r\033\\");
    } else if (!strncmp(s, "+q", 2)) { /* XTGETTCAP: nic nie zgłaszamy */
        reply("\033P0+r\033\\");
    }
}

static void str_start(u8 t)
{
    st = S_STR;
    str_t = t;
    str_n = 0;
    str_bad = false;
}

static void str_end(bool bel)
{
    st = S_GROUND;
    if (str && !str_bad) {
        str[str_n] = 0;
        switch (str_t) {
        case ']': osc(bel); break;
        case 'P': dcs(); break;
        case '_': if (str_n && str[0] == 'G') gfx_command(str + 1, str_n - 1); break;
        case 'k': set_title((char *)str); break;
        }
    }
    if (str_cap > 1 << 16) { free(str); str = NULL; str_cap = 0; }
}

static const u8 *str_feed(const u8 *p, const u8 *e)
{
    const u8 *q;
    size_t n, max = str_t == '_' ? 128u << 20 : 4u << 20;

    if (str_t == '_') {                /* dane obrazów: szukaj tylko ESC */
        if (!(q = memchr(p, 0x1b, e - p))) q = e;
    } else {
        for (q = p; q < e; q++)
            if (*q < 0x20 && (*q == 0x1b || *q == 0x18 || *q == 0x1a || (*q == 7 && str_t == ']')))
                break;
    }
    n = q - p;
    if (str_n + n > max) str_bad = true;
    if (!str_bad) {
        if (str_n + n + 1 > str_cap) {
            while (str_cap < str_n + n + 1) str_cap = str_cap ? str_cap * 2 : 256;
            str = xrealloc(str, str_cap);
        }
        memcpy(str + str_n, p, n);
        str_n += n;
    }
    if (q == e) return e;
    if (*q == 0x1b) st = S_STRESC;
    else if (*q == 7) str_end(true);
    else st = S_GROUND;
    return q + 1;
}

/* ---------------------------------------------------- ESC i sterujące */

static void esc_dispatch(u8 b)
{
    st = S_GROUND;
    if (esc_i) {
        if (esc_i >= '(' && esc_i <= '+') C.cs[esc_i - '('] = b;
        else if (esc_i == '#' && b == '8') {       /* DECALN */
            for (int y = 0; y < T.rows; y++) {
                for (int x = 0; x < T.cols; x++) T.row[y].c[x] = 'E';
                T.row[y].used = T.cols;
                T.row[y].dirty = 1;
            }
            T.top = 0;
            T.bot = T.rows - 1;
            move_to(0, 0);
        }
        return;
    }
    switch (b) {
    case '[':
        st = S_CSI;
        memset(&cs, 0, sizeof cs);
        cs.n = 1;
        break;
    case ']': case 'P': case '_': case '^': case 'X': case 'k': str_start(b); break;
    case '7': cursor_save(); break;
    case '8': cursor_load(); break;
    case 'D': linefeed(); break;
    case 'E': linefeed(); C.x = 0; break;
    case 'H': tabs[C.x] = 1; break;
    case 'M':
        C.wrapnext = false;
        if (C.y == T.top) scroll_down(T.top, T.bot, 1);
        else if (C.y) C.y--;
        break;
    case 'Z': reply("\033[?62;22c"); break;
    case 'c': full_reset(); break;
    case '=': T.mode |= M_APPKEY; break;
    case '>': T.mode &= ~M_APPKEY; break;
    case 'n': C.gl = 2; break;
    case 'o': C.gl = 3; break;
    }
}

static void control(u8 b)
{
    switch (b) {
    case '\r': C.x = 0; C.wrapnext = false; break;
    case '\n': case '\v': case '\f':
        linefeed();
        if (T.mode & M_LNM) C.x = 0;
        break;
    case '\b': if (C.x) C.x--; C.wrapnext = false; break;
    case '\t': tab(1); break;
    case 7: x_bell(); break;
    case 0x0e: C.gl = 1; break;
    case 0x0f: C.gl = 0; break;
    case 0x18: case 0x1a: st = S_GROUND; break;
    case 0x1b: st = S_ESC; esc_i = 0; break;
    }
}

void term_feed(const u8 *p, size_t n)
{
    const u8 *e = p + n;

    while (p < e) {
        u8 b = *p;

        switch (st) {
        case S_GROUND:
            if (un) {                  /* dokończ znak z poprzedniego odczytu */
                if ((b & 0xc0) == 0x80) {
                    ubuf[un++] = b;
                    p++;
                    if (un < uneed) break;
                    un = 0;
                    put_cp(utf8_get(ubuf, uneed));
                } else {
                    un = 0;
                    put_cp(0xfffd);
                }
            } else if (b < 0x20) {
                p++;
                control(b);
            } else if (b < 0x7f) {
                p = put_ascii(p, e);
            } else if (b == 0x7f) {
                p++;
            } else {
                p = put_utf8(p, e);
            }
            break;
        case S_ESC:
            p++;
            if (b < 0x20) control(b);
            else if (b < 0x30) esc_i = b;
            else esc_dispatch(b);
            break;
        case S_CSI:
            p = csi_feed(p, e);
            break;
        case S_STR:
            p = str_feed(p, e);
            break;
        case S_STRESC:
            /* ESC zawsze kończy ciąg; ESC \ zużywa oba bajty */
            str_end(false);
            if (b == '\\') p++;
            else { st = S_ESC; esc_i = 0; }
            break;
        }
    }
}
