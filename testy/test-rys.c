/* SPDX-License-Identifier: GPL-3.0-only */
/* Testy rysowania bez serwera X. Zamiast x.c jest tu mały programowy RENDER,
 * który wykonuje żądania zbudowane przez draw.c i gfx.c i pilnuje ich
 * poprawności. Główna próba: po losowych danych ekran rysowany przyrostowo
 * musi być identyczny z narysowanym od nowa.
 *
 *   test-rys [pismo.ttf [próby] [pierwsza]]
 *   test-rys pismo.ttf -o obraz.ppm [KOLxWIE] [rozmiar] < dane
 *
 * Bez pierwszego argumentu pismo jest szukane tak jak w terminalu. */
#include "../src/piorko.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "../config.h"

float font_px = 15;
XConn X = { .render = 200, .f_a8 = 1, .f_argb = 2, .f_win = 3, .depth = 24,
            .ready = true, .visible = true, .focus = true };

/* ------------------------------------------ zaślepki pozostałych modułów */

void die(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}
void *xrealloc(void *p, size_t n) { return realloc(p, n ? n : 1); }
void *xcalloc(size_t n, size_t s) { return calloc(n ? n : 1, s); }
void tty_write(const void *p, size_t n) { (void)p; (void)n; }
void x_motion(bool all) { (void)all; }
void x_title(const char *s) { (void)s; }
void x_bell(void) {}
void x_set_owner(u32 which, u32 time) { (void)which; (void)time; }
i64 now_us(void) { return 0; }
bool run_read(const char *const *argv, char *out, size_t n)
{
    const char *f = getenv("PISMO_ZASTEPCZE");

    (void)argv;
    return f && snprintf(out, n, "%s\t0\n", f) > 0;
}

/* ------------------------------------------------------ programowy RENDER */

enum { NONE, PIXMAP, PICTURE, SOLID, GLYPHSET };
typedef struct { int kind, w, h; u32 *px, pm, color, m[9]; bool tr, pad; } Res;
typedef struct { int w, h, x, y, adv; u8 *px; } Gl;

static Res res[8192];
static u32 nid = 10, freed[8192], nfreed;
static Gl gl[65536];
static u32 *win;                       /* to widzi użytkownik */
static u8 *q;                          /* żądania czekające na wykonanie */
static size_t qn, qcap, left;
static unsigned long nreq;

#define NEED(x) do { if (!(x)) die("żądanie %lu (%d/%d): nie zachodzi %s", nreq, p[0], p[1], #x); } while (0)

static void run(const u8 *p, size_t n);

static void execute(void)
{
    if (left) die("żądanie bez %u bajtów danych", (unsigned)left);
    for (size_t i = 0; i < qn; ) { u32 n = r32(q + i); run(q + i + 4, n); i += 4 + n; nreq++; }
    qn = 0;
}

static void grow(size_t n)
{
    if (qn + n <= qcap) return;
    qcap = (qn + n) * 2;
    q = xrealloc(q, qcap);
}

u8 *x_req_long(u8 op, u8 data, u32 total, u32 here)
{
    u8 *p;

    if (left) die("poprzednie żądanie jest niepełne");
    grow(here * 4 + 4);
    w32(q + qn, total * 4);
    p = q + qn + 4;
    memset(p, 0xcd, here * 4);         /* niewypełnione pola rzucą się w oczy */
    qn += 4 + here * 4;
    left = (total - here) * 4;
    p[0] = op;
    p[1] = data;
    w16(p + 2, total);
    return p;
}
u8 *x_req(u8 op, u8 data, u32 words) { return x_req_long(op, data, words, words); }

void x_data(const void *d, size_t n)
{
    size_t k = (n + 3) & ~(size_t)3;

    if (k > left) die("za dużo danych");
    grow(k);
    memset(q + qn, 0, k);
    memcpy(q + qn, d, n);
    qn += k;
    left -= k;
}

u32 x_id(void) { return nfreed ? freed[--nfreed] : nid < LEN(res) ? nid++ : (die("brak numerów"), 0); }
void x_unid(u32 id) { freed[nfreed++] = id; }
void x_sync(void) {}
void x_flush(void) { execute(); }

void x_newpix(void)
{
    execute();
    if (!X.pix) { X.pix = x_id(); X.pic = x_id(); }
    free(res[X.pix].px);
    res[X.pix] = (Res){ .kind = PIXMAP, .w = X.w, .h = X.h, .px = xcalloc((size_t)X.w * X.h, 4) };
    res[X.pic] = (Res){ .kind = PICTURE, .pm = X.pix };
    win = xrealloc(win, (size_t)X.w * X.h * 4);
    memset(win, 0, (size_t)X.w * X.h * 4);
}

u32 x_image(u32 pm, int w, int h, RowFn fn, void *ctx)
{
    execute();
    if (!pm) {
        pm = x_id();
        if (res[pm].kind) die("numer %u jest zajęty", pm);
        res[pm] = (Res){ .kind = PIXMAP, .w = w, .h = h, .px = xcalloc((size_t)w * h, 4) };
    }
    if (res[pm].w != w || res[pm].h != h) die("pixmapa innego rozmiaru");
    for (int y = 0; y < h; y++) fn(ctx, y, res[pm].px + (size_t)y * w);
    return pm;
}

static u32 blend(u32 d, u32 c, int a)  /* c bez alfy, a to pokrycie */
{
    u32 o = 0;

    for (int s = 0; s < 24; s += 8)
        o |= (((c >> s & 255) * a + (d >> s & 255) * (255 - a) + 127) / 255) << s;
    return o;
}

static u32 fetch(const Res *im, int x, int y)
{
    return im->px[(size_t)CLAMP(y, 0, im->h - 1) * im->w + CLAMP(x, 0, im->w - 1)];
}

static void run(const u8 *p, size_t n)
{
    Res *pix = &res[X.pix];
    int x, y;
    size_t i;

    NEED(r16(p + 2) * 4u == (n & 0x3ffff));
    if (p[0] == 54) {                  /* FreePixmap */
        Res *r = &res[r32(p + 4)];
        NEED(n == 8 && r->kind == PIXMAP);
        free(r->px);
        *r = (Res){ 0 };
        return;
    }
    if (p[0] == 62) {                  /* CopyArea */
        int sy = r16(p + 18), w = r16(p + 24), h = r16(p + 26);
        NEED(n == 28 && r32(p + 4) == X.pix && r32(p + 8) == X.win && r32(p + 12) == X.gc);
        NEED(r32(p + 16) == r32(p + 20) && !r16(p + 16) && w == X.w && h > 0 && sy + h <= X.h);
        memcpy(win + (size_t)sy * w, pix->px + (size_t)sy * w, (size_t)w * h * 4);
        return;
    }
    NEED(p[0] == X.render);
    switch (p[1]) {
    case 4: {                          /* CreatePicture */
        u32 id = r32(p + 4);
        NEED(n == 24 && id < LEN(res) && !res[id].kind && res[r32(p + 8)].kind == PIXMAP);
        NEED(r32(p + 12) == X.f_argb && r32(p + 16) == 1 && r32(p + 20) == 2);
        res[id] = (Res){ .kind = PICTURE, .pm = r32(p + 8), .pad = true };
        break;
    }
    case 7:                            /* FreePicture */
        NEED(n == 8 && (res[r32(p + 4)].kind == PICTURE || res[r32(p + 4)].kind == SOLID));
        res[r32(p + 4)] = (Res){ 0 };
        break;
    case 8: {                          /* Composite */
        const Res *s = &res[r32(p + 8)], *im = &res[s->pm];
        int sx = (int16_t)r16(p + 20), sy = (int16_t)r16(p + 22), dx = (int16_t)r16(p + 28), dy = (int16_t)r16(p + 30);
        NEED(n == 36 && (p[4] == 1 || p[4] == 3) && s->kind == PICTURE && im->kind == PIXMAP);
        NEED(!r32(p + 12) && r32(p + 16) == X.pic);
        for (y = 0; y < r16(p + 34); y++) for (x = 0; x < r16(p + 32); x++) {
            u32 v, *d;
            if (dx + x < 0 || dx + x >= pix->w || dy + y < 0 || dy + y >= pix->h) continue;
            if (s->tr) {               /* najbliższy piksel wystarczy do porównań */
                double fx = s->m[0] / 65536. * (sx + x + .5) + s->m[2] / 65536.;
                double fy = s->m[4] / 65536. * (sy + y + .5) + s->m[5] / 65536.;
                v = fetch(im, (int)fx, (int)fy);
            } else v = fetch(im, sx + x, sy + y);
            d = &pix->px[(size_t)(dy + y) * pix->w + dx + x];
            if (p[4] == 1) *d = v & 0xffffff;
            else {
                u32 o = 0, a = v >> 24;
                for (int k = 0; k < 24; k += 8) o |= MIN(255, (v >> k & 255) + (*d >> k & 255) * (255 - a) / 255) << k;
                *d = o;
            }
        }
        break;
    }
    case 17:                           /* CreateGlyphSet */
        NEED(n == 12 && !res[r32(p + 4)].kind && r32(p + 8) == X.f_a8);
        res[r32(p + 4)].kind = GLYPHSET;
        break;
    case 19:                           /* FreeGlyphSet */
        NEED(n == 8 && res[r32(p + 4)].kind == GLYPHSET);
        res[r32(p + 4)] = (Res){ 0 };
        for (i = 0; i < LEN(gl); i++) free(gl[i].px);
        memset(gl, 0, sizeof gl);
        break;
    case 20: {                         /* AddGlyphs, zawsze po jednym */
        Gl *g = &gl[r32(p + 12) & 0xffff];
        size_t stride = (r16(p + 16) + 3) & ~3;
        NEED(r32(p + 4) == X.gset && res[X.gset].kind == GLYPHSET && r32(p + 8) == 1 && !g->px);
        NEED(n == 28 + stride * r16(p + 18));
        g->w = r16(p + 16); g->h = r16(p + 18);
        g->x = (int16_t)r16(p + 20); g->y = (int16_t)r16(p + 22);
        g->adv = (int16_t)r16(p + 24);
        NEED(!r16(p + 26));
        g->px = xcalloc((size_t)g->w * g->h + 1, 1);
        for (y = 0; y < g->h; y++) memcpy(g->px + y * g->w, p + 28 + y * stride, g->w);
        break;
    }
    case 24: {                         /* CompositeGlyphs16 */
        const Res *s = &res[r32(p + 8)];
        int px = 0, py = 0;
        NEED(p[4] == 3 && s->kind == SOLID && r32(p + 12) == X.pic && !r32(p + 16) && r32(p + 20) == X.gset);
        for (i = 28; i < n; ) {
            int k = p[i];
            NEED(k > 0 && k < 255 && i + 8 + k * 2 <= n);
            px += (int16_t)r16(p + i + 4);
            py += (int16_t)r16(p + i + 6);
            i += 8;
            for (; k--; i += 2) {
                const Gl *g = &gl[r16(p + i)];
                NEED(g->px);
                for (y = 0; y < g->h; y++) for (x = 0; x < g->w; x++) {
                    int X0 = px - g->x + x, Y0 = py - g->y + y;
                    if (X0 < 0 || X0 >= pix->w || Y0 < 0 || Y0 >= pix->h) continue;
                    u32 *d = &pix->px[(size_t)Y0 * pix->w + X0];
                    *d = blend(*d, s->color, g->px[y * g->w + x]);
                }
                px += g->adv;
            }
            i = (i + 3) & ~(size_t)3;
        }
        break;
    }
    case 26: {                         /* FillRectangles */
        u32 c = (u32)p[13] << 16 | p[15] << 8 | p[17];
        NEED(p[4] == 1 && r32(p + 8) == X.pic && r16(p + 18) == 0xffff && n > 20);
        for (i = 20; i < n; i += 8) {
            int x0 = (int16_t)r16(p + i), y0 = (int16_t)r16(p + i + 2), w = r16(p + i + 4), h = r16(p + i + 6);
            NEED(w > 0 && h > 0 && x0 >= 0 && y0 >= 0 && y0 + h <= pix->h && x0 + w <= pix->w);
            for (y = y0; y < y0 + h; y++) for (x = x0; x < x0 + w; x++) pix->px[(size_t)y * pix->w + x] = c;
        }
        break;
    }
    case 28: {                         /* SetPictureTransform */
        Res *r = &res[r32(p + 4)];
        NEED(n == 44 && r->kind == PICTURE);
        memcpy(r->m, p + 8, 36);
        NEED(!r->m[1] && !r->m[3] && !r->m[6] && !r->m[7] && r->m[8] == 0x10000 && r->m[0] && r->m[4]);
        r->tr = r->m[0] != 0x10000 || r->m[4] != 0x10000 || r->m[2] || r->m[5];
        break;
    }
    case 30:                           /* SetPictureFilter */
        NEED(n == 20 && res[r32(p + 4)].kind == PICTURE && r16(p + 8) == 8 && !memcmp(p + 12, "bilinear", 8));
        break;
    case 33:                           /* CreateSolidFill */
        NEED(n == 16 && !res[r32(p + 4)].kind && r16(p + 14) == 0xffff);
        res[r32(p + 4)] = (Res){ .kind = SOLID, .color = (u32)p[9] << 16 | p[11] << 8 | p[13] };
        break;
    default:
        die("nieznane żądanie RENDER %d", p[1]);
    }
}

/* --------------------------------------------------------- próba losowa */

static u32 seed = 1;
static u32 rnd(u32 n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed % n; }

static void resize(int cols, int rows)
{
    X.w = cols * cw + 2 * BORDER + rnd(cw);
    X.h = rows * ch + 2 * BORDER + rnd(ch);
    x_newpix();
    term_resize(cols, rows);
    gfx_resized();
    draw_all();
}

static size_t image(char *o)           /* polecenie z małym obrazem */
{
    u8 px[12 * 40 * 4];
    int w = 1 + rnd(12), h = 1 + rnd(40), bpp = rnd(2) ? 3 : 4;
    size_t n = 0;

    for (int i = 0; i < w * h * bpp; i++) px[i] = rnd(256);
    n += sprintf(o, "\033_Ga=T,f=%d,s=%d,v=%d,q=2", bpp * 8, w, h);
    if (rnd(3)) n += sprintf(o + n, ",i=%u", 1 + rnd(4));
    if (rnd(3) == 0) n += sprintf(o + n, ",p=%u", 1 + rnd(3));
    if (rnd(3) == 0) n += sprintf(o + n, ",c=%u", 1 + rnd(6));
    if (rnd(3) == 0) n += sprintf(o + n, ",r=%u", 1 + rnd(4));
    if (rnd(3) == 0) n += sprintf(o + n, ",z=%d", (int)rnd(5) - 3);
    if (rnd(3) == 0) n += sprintf(o + n, ",X=%u,Y=%u", rnd(cw), rnd(ch));
    if (rnd(4) == 0) n += sprintf(o + n, ",x=%u,y=%u,w=%u,h=%u", rnd(w), rnd(h), 1 + rnd(w), 1 + rnd(h));
    if (rnd(2)) n += sprintf(o + n, ",C=1");
    o[n++] = ';';
    n += b64_encode(px, (size_t)w * h * bpp, o + n);
    return n + sprintf(o + n, "\033\\");
}

static size_t random_input(char *o)
{
    static const char *const words[] = { "zażółć ", "abc", "日本語", "0123456789ABCDEF", "\r\n", "\n", "\t", "\b", "\r",
        "\033M", "\033[?1049h", "\033[?1049l", "\033[4h", "\033[4l", "\033[?25l", "\033[?25h", "\033[?5h", "\033[?5l",
        "┌──┐│▄▀█", "\033#8", "\033[3J", "\033[?6h", "\033[?6l", "\033[2J", "\033]11;#102030\a", "\033]111\a", "\033c",
        "\033]4;1;#ff8000\a", "\033[1 q", "\033[2 q", "\033[4 q", "\033[6 q", "g\xcc\x81" };
    static const char fin[] = "ABCDEFGHJKLMPSTX@dmmmmmmmmr";
    size_t n = 0;

    for (u32 k = 1 + rnd(6); k; k--) {
        u32 t = rnd(20);
        if (t < 9) n += sprintf(o + n, "%s", words[rnd(LEN(words))]);
        else if (t < 16) {
            n += sprintf(o + n, "\033[");
            for (u32 i = rnd(3); i; i--) n += sprintf(o + n, "%u;", rnd(3) ? rnd(10) : rnd(110));
            n += sprintf(o + n, "%u%c", rnd(3) ? rnd(9) : rnd(110), fin[rnd(sizeof fin - 1)]);
        } else if (t == 16) n += sprintf(o + n, "\033[%d8;2;%u;%u;%um", 3 + (int)rnd(2), rnd(256), rnd(256), rnd(256));
        else if (t == 17) n += sprintf(o + n, "\033_Ga=p,i=%u,q=2,c=%u,z=%d\033\\", 1 + rnd(4), rnd(5), (int)rnd(3) - 1);
        else if (t == 18) n += sprintf(o + n, "\033_Ga=d,q=2,d=%c,i=%u,x=%u,y=%u\033\\", "aAiIcCpPxXyYzZ"[rnd(14)], 1 + rnd(4), 1 + rnd(20), 1 + rnd(10));
        else n += image(o + n);
    }
    return n;
}

static void save(const char *name, const u32 *px)
{
    FILE *f = fopen(name, "wb");

    if (!f) die("nie mogę zapisać %s", name);
    fprintf(f, "P6 %d %d 255\n", X.w, X.h);
    for (int i = 0; i < X.w * X.h; i++) { fputc(px[i] >> 16, f); fputc(px[i] >> 8, f); fputc(px[i], f); }
    fclose(f);
}

static bool same(const u32 *a, const u32 *b, const char *what, int round, int step)
{
    char name[64];

    for (int i = 0; i < X.w * X.h; i++) {
        if (a[i] == b[i]) continue;
        printf("próba %d, krok %d: %s, wiersz %d, kolumna %d, %06x zamiast %06x (okno %dx%d, widok %d)\n",
               round, step, what, (i / X.w - BORDER) / ch, (i % X.w - BORDER) / cw, a[i], b[i],
               T.cols, T.rows, T.view);
        if (getenv("ZRZUTY")) {
            snprintf(name, sizeof name, "rys-%d-a.ppm", round); save(name, a);
            snprintf(name, sizeof name, "rys-%d-b.ppm", round); save(name, b);
        }
        return false;
    }
    return true;
}

static int random_test(int first, int rounds)
{
    static char b[65536], last[65536];
    u32 *copy = NULL;
    int bad = 0;

    for (int r = first; r < first + rounds; r++) {
        seed = r * 2654435761u + 1;
        term_feed((const u8 *)"\030\033c\033[3J", 7);
        sel_clear();
        blink_off = false;
        X.focus = true;
        T.view = 0;
        resize(2 + rnd(24), 1 + rnd(10));
        draw_frame();
        for (int s = 0; s < 40; s++) {
            size_t n = 0;
            switch (rnd(12)) {
            case 0: X.focus = !X.focus; break;
            case 1: blink_off = !blink_off; if (draw_blink()) draw_all(); break;
            case 2: sel_start(rnd(T.cols), rnd(T.rows), 1 + rnd(3), rnd(4) == 0); /* fallthrough */
            case 3: sel_extend(rnd(T.cols), rnd(T.rows)); break;
            case 4: T.view = rnd(term_history() + 1); draw_all(); break;
            case 5: if (rnd(4) == 0) resize(2 + rnd(24), 1 + rnd(10)); break;
            default: n = random_input(b); term_feed((u8 *)b, n); break;
            }
            memcpy(last, b, n);
            draw_frame();
            copy = xrealloc(copy, (size_t)X.w * X.h * 4);
            memcpy(copy, win, (size_t)X.w * X.h * 4);
            draw_all();
            draw_frame();
            if (same(copy, win, "ekran niezgodny z odrysowanym od nowa", r, s) &&
                same(res[X.pix].px, win, "bufor niezgodny z oknem", r, s)) continue;
            bad++;
            for (size_t i = 0; i < MIN(n, 300); i++)
                if ((u8)last[i] >= 32) putchar(last[i]); else printf("\\x%02x", last[i]);
            puts("");
            break;
        }
    }
    free(copy);
    return bad;
}

int main(int argc, char **argv)
{
    int bad;

    X.win = 1;
    X.gc = 2;
    X.w = X.h = 1;
    if (argc > 3 && !strcmp(argv[2], "-o")) {
        static u8 b[1 << 20];
        int cols = 80, rows = 24;
        size_t n = fread(b, 1, sizeof b, stdin);
        if (argc > 4) sscanf(argv[4], "%dx%d", &cols, &rows);
        font_open(argv[1], argc > 5 ? atof(argv[5]) : 15, &cw, &ch);
        term_init(cols, rows);
        X.w = cols * cw + 2 * BORDER;
        X.h = rows * ch + 2 * BORDER;
        draw_setup();
        term_feed(b, n);
        draw_frame();
        save(argv[3], win);
        return 0;
    }
    font_open(argc > 1 ? argv[1] : NULL, 11, &cw, &ch);
    term_init(10, 5);
    draw_setup();
    bad = random_test(argc > 3 ? atoi(argv[3]) : 0, argc > 2 ? atoi(argv[2]) : 200);
    printf("rysowanie: żądań %lu, błędów: %d\n", nreq, bad);
    return bad != 0;
}
