/* SPDX-License-Identifier: GPL-3.0-only */
/* Zaznaczanie tekstu myszą. Współrzędne wierszy są bezwzględne, więc
 * zaznaczenie wędruje razem z przewijanym tekstem. */
#include "piorko.h"

#include <stdlib.h>

typedef struct { i64 y; int x; } Pos;

static bool on, rect_mode;
static int mode;                       /* 1 znaki, 2 słowa, 3 wiersze */
static Pos anchor, from, to;           /* from..to włącznie */
static u8 *text[2];                    /* PRIMARY, CLIPBOARD */
static size_t len[2];

static void redraw(void)
{
    if (T.view) { term_dirty(0, T.rows - 1); return; }
    term_dirty((int)CLAMP(from.y - T.base, 0, T.rows - 1),
               (int)CLAMP(to.y - T.base, 0, T.rows - 1));
}

void sel_clear(void)
{
    if (!on) return;
    on = false;
    redraw();
}

void sel_touch(int top, int bot)
{
    if (on && from.y <= T.base + bot && to.y >= T.base + top) sel_clear();
}

/* Komórka spod współrzędnych; kolejne odczyty tego samego wiersza są tanie. */
static u32 char_at(Pos p, bool *wrap)
{
    static Cell *tmp;
    static int cap;
    const Cell *c;
    int used;

    if (cap < T.cols) { cap = T.cols; tmp = xrealloc(tmp, cap * sizeof *tmp); }
    c = term_line(p.y, tmp, &used, wrap);
    if (p.x >= used) return 0;
    if (c[p.x] & A_WDUM && p.x) p.x--;
    return c[p.x] & CP_MASK;
}

static int kind(u32 cp)
{
    if (cp <= ' ') return 0;
    if (cp < 0x80 ? strchr("\"'`()[]{}<>|,;", (int)cp) != NULL : cp >= 0x2500 && cp < 0x25a0) return 1;
    return 2;
}

/* Rozszerza położenie do granicy słowa, także przez zawinięte wiersze. */
static Pos snap(Pos p, int dir)
{
    int k = kind(char_at(p, NULL));

    for (;;) {
        Pos n = { p.y, p.x + dir };
        bool w;
        if (n.x < 0 || n.x >= T.cols) {            /* dalej tylko, gdy wiersz jest zawinięty */
            if (dir < 0 && p.y <= T.base - term_history()) return p;
            char_at((Pos){ dir < 0 ? p.y - 1 : p.y, 0 }, &w);
            if (!w) return p;
            n = (Pos){ p.y + dir, dir < 0 ? T.cols - 1 : 0 };
        }
        if (kind(char_at(n, NULL)) != k || k == 1) return p;
        p = n;
    }
}

static void update(Pos p)
{
    bool fwd = p.y > anchor.y || (p.y == anchor.y && p.x >= anchor.x), w;

    if (on) redraw();
    on = true;
    from = fwd ? anchor : p;
    to = fwd ? p : anchor;
    if (rect_mode) {
        from.x = MIN(anchor.x, p.x);
        to.x = MAX(anchor.x, p.x);
    } else if (mode == 2) {
        from = snap(from, -1);
        to = snap(to, 1);
    } else if (mode == 3) {            /* cały wiersz logiczny */
        for (from.x = 0; from.y > T.base - term_history(); from.y--) {
            char_at((Pos){ from.y - 1, 0 }, &w);
            if (!w) break;
        }
        for (to.x = T.cols - 1; to.y < T.base + T.rows - 1; to.y++) {
            char_at(to, &w);
            if (!w) break;
        }
    }
    redraw();
}

void sel_start(int x, int y, int clicks, bool rect)
{
    sel_clear();
    mode = clicks;
    rect_mode = rect;
    anchor.x = x;
    anchor.y = T.base - T.view + y;
    if (clicks > 1) update(anchor);
}

void sel_extend(int x, int y)
{
    Pos p = { T.base - T.view + y, x };

    if (!mode || (!on && p.x == anchor.x && p.y == anchor.y)) return;
    update(p);
}

bool sel_range(i64 y, int *x0, int *x1)
{
    *x0 = *x1 = 0;
    if (!on || y < from.y || y > to.y) return false;
    *x0 = rect_mode || y == from.y ? from.x : 0;
    *x1 = rect_mode || y == to.y ? to.x + 1 : T.cols;
    return true;
}

void sel_done(void)
{
    Cell *tmp;
    size_t n = 0, cap = 0;
    u8 *s = NULL;

    if (!on) return;
    tmp = xcalloc(T.cols, sizeof *tmp);
    for (i64 y = from.y; y <= to.y; y++) {
        int used, x0, x1, x;
        bool wrap;
        const Cell *c = term_line(y, tmp, &used, &wrap);

        sel_range(y, &x0, &x1);
        x1 = MIN(x1, used);
        if (!wrap || rect_mode)        /* odstępy na końcu wiersza pomijamy */
            while (x1 > x0 && (c[x1 - 1] & CP_MASK) <= ' ') x1--;
        if (n + (size_t)T.cols * 4 + 2 > cap) {
            cap = cap * 2 + T.cols * 4 + 2;
            s = xrealloc(s, cap);
        }
        for (x = x0; x < x1; x++) {
            u32 cp = c[x] & CP_MASK;
            if (!(c[x] & A_WDUM)) n += utf8_put(cp ? cp : ' ', s + n);
        }
        if (y < to.y && (!wrap || rect_mode)) s[n++] = '\n';
    }
    free(tmp);
    if (n) sel_set(0, s, n); else free(s);
}

/* Przejmuje własność bufora s. */
void sel_set(int clipboard, u8 *s, size_t n)
{
    free(text[clipboard]);
    text[clipboard] = s;
    len[clipboard] = n;
    x_set_owner(clipboard, 0);
}

const u8 *sel_text(int clipboard, size_t *n)
{
    *n = len[clipboard];
    return text[clipboard];
}

void sel_copy(void)
{
    if (!text[0]) return;
    sel_set(1, memcpy(xrealloc(NULL, len[0] + 1), text[0], len[0]), len[0]);
}
