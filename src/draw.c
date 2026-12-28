/* SPDX-License-Identifier: GPL-3.0-only */
/* Rysowanie: zmienione wiersze zamieniane są na żądania RENDER. Glify leżą
 * po stronie serwera, więc klient nie trzyma żadnego bufora pikseli. */
#include "piorko.h"

#include <stdlib.h>

#include "../config.h"

enum { FreePicture = 7, CreateGlyphSet = 17, FreeGlyphSet = 19, AddGlyphs = 20,
       CompositeGlyphs16 = 24, FillRectangles = 26, CreateSolidFill = 33 };

int cw, ch;
bool blink_off;
static bool blinking;                  /* na ekranie jest migający tekst */
static bool deco;                      /* w tej klatce są podkreślenia albo przekreślenia */

/* ------------------------------------------------------ paczki żądań */

static struct { u32 color, pic; } solid[128];

static void put_color(u8 *p, u32 c)
{
    w16(p, (c >> 16 & 255) * 0x101);
    w16(p + 2, (c >> 8 & 255) * 0x101);
    w16(p + 4, (c & 255) * 0x101);
    w16(p + 6, 0xffff);
}

static u32 solid_pic(u32 c)
{
    u32 h = (c + 1) * 0x9e3779b1u >> 25;
    u8 *p;

    if (solid[h].pic && solid[h].color == c) return solid[h].pic;
    if (solid[h].pic) w32(x_req(X.render, FreePicture, 2) + 4, solid[h].pic);
    else solid[h].pic = x_id();
    solid[h].color = c;
    p = x_req(X.render, CreateSolidFill, 4);
    w32(p + 4, solid[h].pic);
    put_color(p + 8, c);
    return solid[h].pic;
}

static struct { u32 color; int n; u16 r[256][4]; } rb;

static void rects_flush(void)
{
    u8 *p;

    if (!rb.n) return;
    p = x_req(X.render, FillRectangles, 5 + rb.n * 2);
    w32(p + 4, 0);
    p[4] = 1;                          /* Src */
    w32(p + 8, X.pic);
    put_color(p + 12, rb.color);
    memcpy(p + 20, rb.r, rb.n * 8);
    rb.n = 0;
}

static void rect(u32 color, int x, int y, int w, int h)
{
    u16 *r;

    if (rb.n && (rb.color != color || rb.n == LEN(rb.r))) rects_flush();
    rb.color = color;
    r = rb.r[rb.n - (rb.n > 0)];
    if (rb.n && r[1] == y && r[3] == h && r[0] + r[2] == x) { r[2] += w; return; }
    r = rb.r[rb.n++];
    r[0] = x; r[1] = y; r[2] = w; r[3] = h;
}

static struct { u32 color, n, elt; int x, y; u8 b[8192]; } gb;

static void glyphs_flush(void)
{
    u32 src, n = (gb.n + 3) & ~3u;
    u8 *p;

    if (!gb.n) return;
    src = solid_pic(gb.color);
    p = x_req(X.render, CompositeGlyphs16, 7 + n / 4);
    w32(p + 4, 0);
    p[4] = 3;                          /* Over */
    w32(p + 8, src);
    w32(p + 12, X.pic);
    w32(p + 16, 0);                    /* bez maski pośredniej */
    w32(p + 20, X.gset);
    w32(p + 24, 0);
    memcpy(p + 28, gb.b, n);
    gb.n = 0;
    gb.x = gb.y = 0;
}

static void glyph_add(int x, int y, u32 color, u32 id, int adv)
{
    if (gb.n && (gb.color != color || gb.n > sizeof gb.b - 32)) glyphs_flush();
    gb.color = color;
    /* krótką przerwę między słowami taniej wypełnić pustym glifem */
    while (gb.n && gb.y == y && x > gb.x && x - gb.x <= 3 * cw && gb.b[gb.elt] < 250) {
        w16(gb.b + gb.n, 1);
        gb.n += 2;
        gb.b[gb.elt]++;
        gb.x += cw;
    }
    if (!gb.n || gb.x != x || gb.y != y || gb.b[gb.elt] >= 250) {
        u8 *e;
        while (gb.n & 3) gb.b[gb.n++] = 0;
        gb.elt = gb.n;
        e = gb.b + gb.n;
        w32(e, 0);
        w16(e + 4, x - gb.x);
        w16(e + 6, y - gb.y);
        gb.n += 8;
    }
    w16(gb.b + gb.n, id);
    gb.n += 2;
    gb.b[gb.elt]++;
    gb.x = x + adv;
    gb.y = y;
}

/* -------------------------------------------------------------- glify */

static u16 ascii[4][128];
static struct { u32 key; u16 id; } *gtab;
static u32 gcap, gcount, gnext;
static bool gfresh;                    /* w tej klatce doszły nowe glify */

static void upload(u32 id, const Glyph *g, int adv)
{
    u32 stride = (g->w + 3) & ~3;
    u8 *p = x_req_long(X.render, AddGlyphs, 7 + stride * g->h / 4, 7);

    w32(p + 4, X.gset);
    w32(p + 8, 1);
    w32(p + 12, id);
    w16(p + 16, g->w);
    w16(p + 18, g->h);
    w16(p + 20, -g->x);
    w16(p + 22, -g->y);
    w16(p + 24, adv);
    w16(p + 26, 0);
    for (int y = 0; y < g->h; y++) x_data(g->px + y * g->w, g->w);
}

static u32 glyph_hash(u32 k) { return (k * 0x9e3779b1u) >> 12; }

static void gtab_grow(void)
{
    u32 oc = gcap, i, h;
    void *old = gtab;
    struct { u32 key; u16 id; } *o = old;

    gcap = gcap ? gcap * 2 : 256;
    gtab = xcalloc(gcap, sizeof *gtab);
    for (i = 0; i < oc; i++) {
        if (!o[i].key) continue;
        for (h = glyph_hash(o[i].key) & (gcap - 1); gtab[h].key; h = (h + 1) & (gcap - 1));
        gtab[h].key = o[i].key;
        gtab[h].id = o[i].id;
    }
    free(old);
}

void draw_font(void)
{
    static const Glyph none;
    u8 *p;

    glyphs_flush();
    if (X.gset) w32(x_req(X.render, FreeGlyphSet, 2) + 4, X.gset);
    else X.gset = x_id();
    p = x_req(X.render, CreateGlyphSet, 3);
    w32(p + 4, X.gset);
    w32(p + 8, X.f_a8);
    memset(ascii, 0, sizeof ascii);
    if (gtab) memset(gtab, 0, gcap * sizeof *gtab);
    gcount = 0;
    gnext = 1;
    upload(gnext++, &none, cw);        /* glif 1 to odstęp */
}

/* Numer glifu w zestawie serwera; rasteryzuje go przy pierwszym użyciu. */
static u32 glyph(u32 cp, int style, int cells)
{
    u32 key = cp | (u32)style << 21 | (u32)cells << 23, h, id;
    Glyph g;

    if (cp < 128 && ascii[style][cp]) return ascii[style][cp];
    if (gcount * 2 >= gcap) gtab_grow();
    for (h = glyph_hash(key) & (gcap - 1); gtab[h].key; h = (h + 1) & (gcap - 1))
        if (gtab[h].key == key) return gtab[h].id;
    if (gnext > 0xfff0) {              /* zestaw pełny: zacznij od nowa */
        draw_font();
        return glyph(cp, style, cells);
    }
    gfresh = true;
    id = 1;
    if (font_glyph(cp, style, cells, &g) && g.w > 0 && g.h > 0) {
        id = gnext++;
        upload(id, &g, cells * cw);
    }
    gtab[h].key = key;
    gtab[h].id = id;
    gcount++;
    if (cp < 128) ascii[style][cp] = id;
    return id;
}

/* ------------------------------------------------------------- klatka */

static u64 last_key;                   /* kolory poprzedniej komórki */
static u32 last_fg, last_bg;

static inline void colors_of(Cell c, u32 *f, u32 *b)
{
    u64 k = c & ~(CP_MASK | A_WIDE | A_WDUM);

    if (k != last_key) { last_key = k; term_colors(k, &last_fg, &last_bg); }
    *f = last_fg;
    *b = last_bg;
}

typedef struct {
    const Cell *c;
    int y, used, s0, s1;               /* zaznaczenie [s0, s1) */
    int c0, c1;                        /* kursor blokowy [c0, c1) */
} View;

static inline void cell_look(const View *v, int x, u32 *f, u32 *b)
{
    u32 t;

    colors_of(x < v->used ? v->c[x] : 0, f, b);
    if (x >= v->s0 && x < v->s1) { t = *f; *f = *b; *b = t; }
    if (x >= v->c0 && x < v->c1) { *b = T.curcol; *f = T.defbg; }
}

static void row_back(const View *v, u32 base)
{
    int lim = MIN(MAX(v->used, MAX(v->s1, v->c1)), T.cols), x = 0;
    u32 f, b, n;

    if (!lim) return;
    cell_look(v, 0, &f, &b);
    while (x < lim) {
        int a = x;
        for (n = b; ++x < lim;) {
            cell_look(v, x, &f, &n);
            if (n != b) break;
        }
        if (b != base) rect(b, BORDER + a * cw, BORDER + v->y * ch, (x - a) * cw, ch);
        b = n;
    }
}

/* Najpierw litery, potem w osobnym przebiegu kreski, żeby kolejność nie zależała
 * od tego, jak żądania ułożą się w paczki. */
static void row_text(const View *v, bool lines)
{
    int py = BORDER + v->y * ch, th = MAX(1, ch / 16);
    u32 f, b;

    for (int x = 0; x < v->used; x++) {
        Cell c = v->c[x];
        u32 cp = c & CP_MASK;
        int cells = c & A_WIDE ? 2 : 1, px = BORDER + x * cw;
        bool line = c & (A_ULINE | A_STRIKE);

        if (c & (A_WDUM | A_HIDE) || (cp <= ' ' && !line) || (lines && !line)) continue;
        if (c & A_BLINK) { blinking = true; if (blink_off) continue; }
        cell_look(v, x, &f, &b);
        if (!lines) {
            deco |= line;
            if (cp > ' ')
                glyph_add(px, py, f, glyph(cp, (c & A_BOLD ? 1 : 0) | (c & A_ITALIC ? 2 : 0), cells),
                          cells * cw);
            continue;
        }
        if (c & A_ULINE) rect(f, px, py + MIN(cbase + th + 1, ch - th), cells * cw, th);
        if (c & A_STRIKE) rect(f, px, py + cbase * 2 / 3, cells * cw, th);
    }
}

void draw_setup(void)
{
    x_newpix();
    draw_font();
    draw_all();
}

void draw_all(void)
{
    blinking = false;
    term_dirty(0, T.rows - 1);
}

bool draw_blink(void)
{
    bool cur = X.focus && T.mode & M_CURSOR && (T.cshape % 2 || T.mode & M_CBLINK);

    return X.visible && (blinking || cur);
}

void draw_frame(void)
{
    static int ox = -1, oy = -1, oshape;   /* poprzednio narysowany kursor */
    static bool ofocus, oon;
    static Cell *tmp;
    static u8 *dirty;
    static int tmpn, dirtyn;
    int rows = T.rows, y, e, cx = T.c.x, cy = T.c.y + T.view;
    bool all, any = false, on, block;
    u32 fg, base;
    u8 *p;

    on = T.mode & M_CURSOR && cy < rows &&
         !(blink_off && X.focus && (T.cshape % 2 || T.mode & M_CBLINK));
    block = on && X.focus && T.cshape <= 2;
    if (dirtyn < rows) { dirtyn = rows; dirty = xrealloc(dirty, rows); }
    for (y = 0; y < rows; y++)         /* zniknięcie zaznaczenia może powiększyć zakres */
        if (T.row[y].dirty & 1) sel_touch(y, y);
    all = T.dtop <= 0 && T.dbot >= rows - 1;
    for (y = 0; y < rows; y++) {
        int i = y - T.view;
        dirty[y] = all || (i >= 0 && ((i >= T.dtop && i <= T.dbot) || T.row[i].dirty));
    }
    for (y = 0; y < rows; y++) T.row[y].dirty = 0;
    if (ox != cx || oy != cy || oshape != T.cshape || ofocus != X.focus || oon != on) {
        if (oon && oy >= 0 && oy < rows) dirty[oy] = 1;
        if (on) dirty[cy] = 1;
        ox = cx; oy = cy; oshape = T.cshape; ofocus = X.focus; oon = on;
    }
    T.dtop = rows;
    T.dbot = -1;
    if (tmpn < T.cols) { tmpn = T.cols; tmp = xrealloc(tmp, tmpn * sizeof(Cell)); }

    last_key = ~0ull;
    colors_of(0, &fg, &base);
    for (y = 0; y < rows; y = e + 1) { /* tło całych pasów naraz */
        int y0, y1;
        for (e = y; !dirty[y] && e + 1 < rows && !dirty[e + 1]; e++);
        if (!dirty[y]) continue;
        for (; e + 1 < rows && dirty[e + 1]; e++);
        y0 = y ? BORDER + y * ch : 0;
        y1 = e == rows - 1 ? X.h : BORDER + (e + 1) * ch;
        rect(base, 0, y0, X.w, y1 - y0);
        any = true;
    }
    if (!any) return;

    deco = false;
    for (int pass = 0; pass < 3; pass++) {         /* tło, litery, kreski */
        for (y = pass < 2 || deco ? 0 : rows; y < rows; y++) {
            View v = { .y = y };
            i64 abs = T.base - T.view + y;
            if (!dirty[y]) continue;
            v.c = term_line(abs, tmp, &v.used, NULL);
            sel_range(abs, &v.s0, &v.s1);
            if (block && y == cy) {
                v.c0 = cx;
                v.c1 = cx + (cx < v.used && v.c[cx] & A_WIDE ? 2 : 1);
            }
            if (pass) row_text(&v, pass == 2); else row_back(&v, base);
        }
        if (pass == 1) glyphs_flush();
        if (!pass && on && !block) {
            int x = BORDER + cx * cw, py = BORDER + cy * ch, t = MAX(1, cw / 8);
            if (!X.focus) {            /* pusta ramka */
                rect(T.curcol, x, py, cw, 1);
                rect(T.curcol, x, py + ch - 1, cw, 1);
                rect(T.curcol, x, py, 1, ch);
                rect(T.curcol, x + cw - 1, py, 1, ch);
            } else if (T.cshape <= 4) rect(T.curcol, x, py + ch - t - 1, cw, t + 1);
            else rect(T.curcol, x, py, t + 1, ch);
        }
        rects_flush();
        if (gfx_n && pass != 1) gfx_paint(!pass, dirty);
    }
    if (gfresh) { font_idle(); gfresh = false; }

    for (y = 0; y < rows; y = e + 1) {
        int y0, y1;
        for (e = y; !dirty[y] && e + 1 < rows && !dirty[e + 1]; e++);
        if (!dirty[y]) continue;
        for (; e + 1 < rows && dirty[e + 1]; e++);
        y0 = y ? BORDER + y * ch : 0;
        y1 = e == rows - 1 ? X.h : BORDER + (e + 1) * ch;
        p = x_req(62, 0, 7);           /* CopyArea */
        w32(p + 4, X.pix);
        w32(p + 8, X.win);
        w32(p + 12, X.gc);
        w16(p + 16, 0); w16(p + 18, y0);
        w16(p + 20, 0); w16(p + 22, y0);
        w16(p + 24, X.w); w16(p + 26, y1 - y0);
    }
    x_sync();
    x_flush();
}
