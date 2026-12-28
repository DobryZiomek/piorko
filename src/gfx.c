/* SPDX-License-Identifier: GPL-3.0-only */
/* Obrazy w terminalu: podzbiór protokołu graficznego kitty (APC G).
 * Piksele trafiają od razu do serwera X, terminal pamięta tylko numery
 * pixmap. Kolejne klatki filmu nadpisują tę samą pixmapę. */
#include "piorko.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../config.h"

typedef struct Img {
    struct Img *next;
    u32 id, num, pix, pic;             /* id 0: obraz bez nazwy */
    int w, h;
    bool alpha, scaled;
} Img;

typedef struct Place {
    struct Place *next;                /* rosnąco według z */
    Img *img;
    u32 pid;
    i64 line;                          /* wiersz bezwzględny */
    int col, xo, yo, rows;
    int sx, sy, sw, sh, dw, dh;        /* wycinek źródła, rozmiar na ekranie */
    int z;
    bool alt;
} Place;

typedef struct {
    u8 a, t, d, o;
    u32 f, s, v, S, O, i, I, p, q, m, x, y, w, h, X, Y, c, r, C;
    int z;
} Cmd;

int gfx_n;                             /* liczba położeń */
static Img *imgs;
static Place *places;
static size_t total;                   /* bajty pixmap w serwerze */
static u32 auto_id = 0x7f000000;

static struct { Cmd c; u8 *d; size_t n, cap; bool on; } part;   /* przesył w częściach */

/* -------------------------------------------------------- obrazy */

static void img_free(Img *im)
{
    Img **p;

    for (p = &imgs; *p && *p != im; p = &(*p)->next);
    if (*p) *p = im->next;
    w32(x_req(X.render, 7, 2) + 4, im->pic);       /* FreePicture */
    w32(x_req(54, 0, 2) + 4, im->pix);             /* FreePixmap */
    x_unid(im->pic);
    x_unid(im->pix);
    total -= (size_t)im->w * im->h * 4;
    free(im);
}

static bool img_used(const Img *im)
{
    for (Place *p = places; p; p = p->next) if (p->img == im) return true;
    return false;
}

static void place_dirty(const Place *p)
{
    i64 y = p->line - T.base;

    if (p->alt != T.alt) return;
    if (y < 0) term_dirty(0, T.rows - 1);
    else if (y < T.rows) term_dirty(y, MIN(y + p->rows - 1, T.rows - 1));
}

static void place_free(Place *pl, bool data)
{
    Place **p;
    Img *im = pl->img;

    place_dirty(pl);
    for (p = &places; *p != pl; p = &(*p)->next);
    *p = pl->next;
    free(pl);
    gfx_n--;
    if ((data || !im->id) && !img_used(im)) img_free(im);
}

/* Usuwa położenia spełniające warunek; p2 pozwala zwalniać w pętli. */
#define DROP(cond, data) do { \
    for (Place *p = places, *p2; p; p = p2) { p2 = p->next; if (cond) place_free(p, data); } \
} while (0)

static Img *img_find(u32 id, u32 num)
{
    Img *im, *hit = NULL;

    for (im = imgs; im; im = im->next)
        if (id ? im->id == id : num && im->num == num) hit = im;
    return hit;
}

static void quota(void)
{
    Img *im, *next;

    for (im = imgs; im && total > GFX_QUOTA; im = next) {      /* najpierw nieużywane */
        next = im->next;
        if (!img_used(im)) img_free(im);
    }
    while (total > GFX_QUOTA && imgs && imgs->next) {
        im = imgs;
        DROP(p->img == im, false);
        if (imgs == im) img_free(im);
    }
}

void gfx_reset(bool alt) { DROP(p->alt == alt, false); }

void gfx_clear(int y0, int y1)
{
    DROP(p->alt == T.alt && p->line + p->rows > T.base + y0 && p->line <= T.base + y1, false);
}

void gfx_scroll(int top, int bot, int n, bool pushed)
{
    Place *p, *next;

    for (p = places; p; p = next) {
        i64 y;
        next = p->next;
        if (p->alt != T.alt) continue;
        if (pushed) {
            y = p->line - (T.base - n);            /* położenie sprzed przewinięcia */
            if (y > bot) { p->line += n; continue; }       /* pod regionem nic się nie rusza */
            if (y + p->rows - 1 > bot)             /* obraz wystawał poza region */
                term_dirty(bot, (int)MIN(y + p->rows, T.rows) - 1);
            if (p->line + p->rows < T.base - term_history()) place_free(p, false);
            continue;
        }
        y = p->line - T.base;
        if (y < top || y > bot) continue;
        place_dirty(p);                            /* stare i nowe miejsce */
        p->line -= n;
        y -= n;
        if (y > bot || y + p->rows <= top || (top && y < top)) place_free(p, false);
        else place_dirty(p);
    }
}

void gfx_resized(void) { term_dirty(0, T.rows - 1); }

/* ------------------------------------------------ źródła pikseli */

typedef struct {
    const u8 *mem;                     /* dane w pamięci albo... */
    int fd;                            /* ...plik czytany porcjami */
    off_t off;
    u8 *buf;
    int b0, bn, brows;
    int w, h, bpp;
    bool alpha;
} Src;

static const u8 *src_row(Src *s, int y)
{
    size_t stride = (size_t)s->w * s->bpp, have = 0, want;

    if (s->mem) return s->mem + y * stride;
    if (!s->buf || y < s->b0 || y >= s->b0 + s->bn) {
        if (!s->buf) {
            s->brows = MAX(1, (int)(65536 / stride));
            s->buf = xrealloc(NULL, s->brows * stride + 4);
        }
        s->b0 = y;
        s->bn = MIN(s->brows, s->h - y);
        want = s->bn * stride;
        while (have < want) {
            ssize_t k = pread(s->fd, s->buf + have, want - have, s->off + y * stride + have);
            if (k <= 0) { memset(s->buf + have, 0, want - have); break; }
            have += k;
        }
    }
    return s->buf + (y - s->b0) * stride;
}

static void row_rgb(void *ctx, int y, u32 *d)
{
    Src *s = ctx;
    const u8 *p = src_row(s, y);
    int x = 0;

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    for (; x < s->w - 1; x++, p += 3) d[x] = 0xff000000u | __builtin_bswap32(r32(p)) >> 8;
#endif
    for (; x < s->w; x++, p += 3) d[x] = 0xff000000u | p[0] << 16 | p[1] << 8 | p[2];
}

static void row_rgba(void *ctx, int y, u32 *d)
{
    Src *s = ctx;
    const u8 *p = src_row(s, y);

    if (!s->alpha) {
        for (int x = 0; x < s->w; x++, p += 4) d[x] = 0xff000000u | p[0] << 16 | p[1] << 8 | p[2];
        return;
    }
    for (int x = 0; x < s->w; x++, p += 4) {       /* RENDER chce kolorów pomnożonych przez alfę */
        u32 a = p[3], r = p[0] * a + 128, g = p[1] * a + 128, b = p[2] * a + 128;
        d[x] = a << 24 | ((r + (r >> 8)) >> 8) << 16 | ((g + (g >> 8)) >> 8) << 8 | (b + (b >> 8)) >> 8;
    }
}

/* Otwiera plik albo segment pamięci wskazany przez program w terminalu.
 * Zwykłe pliki spoza /proc, /sys i /dev; kasowane są tylko pliki tymczasowe
 * przeznaczone dla tego protokołu. */
static int open_medium(u8 t, char *path)
{
    struct stat st;
    int fd;

    if (t == 's') {
        fd = shm_open(path, O_RDONLY, 0);
        if (fd >= 0) shm_unlink(path);
    } else {
        if (!strncmp(path, "/proc/", 6) || !strncmp(path, "/sys/", 5) ||
            (!strncmp(path, "/dev/", 5) && strncmp(path, "/dev/shm/", 9))) return -1;
        fd = open(path, O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
        if (fd >= 0 && t == 't' && strstr(path, "tty-graphics-protocol")) unlink(path);
    }
    if (fd >= 0 && (fstat(fd, &st) || (t != 's' && !S_ISREG(st.st_mode)))) { close(fd); fd = -1; }
    return fd;
}

/* ------------------------------------------------------ polecenia */

static void respond(const Cmd *c, u32 id, const char *msg)
{
    char b[160], pid[24] = "", num[24] = "";
    bool ok = !strcmp(msg, "OK");

    if ((!c->i && !c->I) || c->q > (ok ? 0u : 1u)) return;
    if (c->I) snprintf(num, sizeof num, ",I=%u", c->I);
    if (c->p) snprintf(pid, sizeof pid, ",p=%u", c->p);
    snprintf(b, sizeof b, "\033_Gi=%u%s%s;%s\033\\", id ? id : c->i, num, pid, msg);
    tty_write(b, strlen(b));
}

static const char *place(const Cmd *c, Img *im)
{
    Place *n, **at;
    int cols, rows, sw, sh, dw, dh;

    if (c->x >= (u32)im->w || c->y >= (u32)im->h) return "EINVAL:wycinek poza obrazem";
    sw = c->w ? MIN(c->w, im->w - c->x) : im->w - c->x;
    sh = c->h ? MIN(c->h, im->h - c->y) : im->h - c->y;
    dw = c->c ? MIN(c->c, 4000u) * cw : 0;
    dh = c->r ? MIN(c->r, 4000u) * ch : 0;
    if (!dw && !dh) { dw = sw; dh = sh; }
    else if (!dh) dh = MAX(1, (i64)sh * dw / sw);
    else if (!dw) dw = MAX(1, (i64)sw * dh / sh);
    dw = MIN(dw, 32000);
    dh = MIN(dh, 32000);
    cols = (dw + (int)MIN(c->X, (u32)cw) + cw - 1) / cw;
    rows = (dh + (int)MIN(c->Y, (u32)ch) + ch - 1) / ch;

    if (c->p && im->id) DROP(p->img == im && p->pid == c->p, false);
    n = xcalloc(1, sizeof *n);
    n->img = im;
    n->pid = c->p;
    n->line = T.base + T.c.y;
    n->col = T.c.x;
    n->xo = MIN(c->X, (u32)cw);
    n->yo = MIN(c->Y, (u32)ch);
    n->rows = rows;
    n->sx = c->x; n->sy = c->y; n->sw = sw; n->sh = sh;
    n->dw = dw; n->dh = dh;
    n->z = c->z;
    n->alt = T.alt;
    if (!im->alpha)                    /* zakryte obrazy bez nazwy już się nie pokażą */
        DROP(!p->img->id && p->img != im && p->alt == n->alt && p->z == n->z &&
             p->line == n->line && p->col == n->col && p->xo == n->xo && p->yo == n->yo &&
             p->dw <= dw && p->dh <= dh, false);
    for (at = &places; *at && (*at)->z <= n->z; at = &(*at)->next);
    n->next = *at;
    *at = n;
    gfx_n++;
    place_dirty(n);
    if (!c->C) {                       /* kursor na prawo od obrazu, w jego ostatnim wierszu */
        int over = T.c.y + rows - 1 - T.bot;
        T.c.x = MIN(T.c.x + cols, T.cols - 1);
        T.c.wrapnext = false;
        if (over > 0 && T.c.y <= T.bot) { term_scroll(T.top, T.bot, over); T.c.y = T.bot; }
        else T.c.y = MIN(T.c.y + rows - 1, T.rows - 1);
    }
    return "OK";
}

/* Klatka filmu: ten sam rozmiar w tym samym miejscu co poprzedni obraz bez
 * nazwy. Wystarczy podmienić piksele. */
static Place *same_frame(const Cmd *c, int w, int h)
{
    if (c->i || c->I || !c->C || (c->x | c->y | c->w | c->h | c->c | c->r)) return NULL;
    for (Place *p = places; p; p = p->next)
        if (!p->img->id && p->img->w == w && p->img->h == h && p->alt == T.alt &&
            p->line == T.base + T.c.y && p->col == T.c.x && p->z == c->z &&
            p->xo == (int)c->X && p->yo == (int)c->Y) return p;
    return NULL;
}

static void transmit(const Cmd *c, u8 *data, size_t n)
{
    Src s = { .fd = -1 };
    const char *err = "OK";
    u8 *tmp = NULL, *raw = data;
    size_t need, have = n;
    struct stat st;
    Img *im = NULL, **tail;
    Place *old;
    u32 id = c->i;

    if (c->t != 'd') {
        data[n] = 0;
        if ((s.fd = open_medium(c->t, (char *)data)) < 0) { err = "EBADF:nie można otworzyć danych"; goto out; }
        fstat(s.fd, &st);
        have = st.st_size > (off_t)c->O ? st.st_size - c->O : 0;
        if (c->S) have = MIN(have, c->S);
        s.off = c->O;
    }
    s.w = c->s;
    s.h = c->v;
    s.bpp = c->f == 24 ? 3 : 4;
    if (c->o == 'z' || c->f == 100) {  /* skompresowane: potrzebna całość w pamięci */
        if (s.fd >= 0) {
            size_t k = 0;
            ssize_t r;
            raw = tmp = xrealloc(NULL, have + 1);
            while (k < have && (r = pread(s.fd, tmp + k, have - k, s.off + k)) > 0) k += r;
            have = k;
            close(s.fd);
            s.fd = -1;
        }
        if (c->o == 'z') {
            u8 *z = inflate_zlib(raw, have, 256u << 20, &have);
            free(tmp);
            raw = tmp = z;
        }
        if (raw && c->f == 100) {
            u8 *z = png_decode(raw, have, &s.w, &s.h);
            free(tmp);
            raw = tmp = z;
            have = (size_t)s.w * s.h * 4;
        }
        if (!raw) { err = "EBADPNG:uszkodzone dane"; goto out; }
    }
    if (s.w < 1 || s.h < 1 || s.w > 10000 || s.h > 10000) { err = "EINVAL:zły rozmiar"; goto out; }
    need = (size_t)s.w * s.h * s.bpp;
    if (have < need) { err = "ENODATA:za mało danych"; goto out; }
    if (s.fd < 0) s.mem = raw;
    if (c->a == 'q' || !X.ready) goto out;

    if (s.bpp == 4) {                  /* czy jest cokolwiek przezroczystego? */
        u32 all = 0xff000000u;
        for (int y = 0; y < s.h; y++) {
            const u8 *p = src_row(&s, y);
            for (int x = 0; x < s.w; x++) all &= (u32)p[4 * x + 3] << 24;
            if (!all) break;
        }
        s.alpha = all != 0xff000000u;
    }
    if (c->a == 'T' && (old = same_frame(c, s.w, s.h)) && old->img->alpha == s.alpha) {
        x_image(old->img->pix, s.w, s.h, s.bpp == 3 ? row_rgb : row_rgba, &s);
        place_dirty(old);
        goto out;
    }
    if (id && (im = img_find(id, 0))) {            /* ta sama nazwa: nowy obraz zamiast starego */
        Img *was = im;
        DROP(p->img == was, false);
        img_free(was);
    }
    if (!id && c->I) id = ++auto_id;
    im = xcalloc(1, sizeof *im);
    im->id = id;
    im->num = c->I;
    im->w = s.w;
    im->h = s.h;
    im->alpha = s.alpha;
    im->pix = x_image(0, s.w, s.h, s.bpp == 3 ? row_rgb : row_rgba, &s);
    im->pic = x_id();
    {
        u8 *p = x_req(X.render, 4, 6); /* CreatePicture z powtarzaniem krawędzi */
        w32(p + 4, im->pic);
        w32(p + 8, im->pix);
        w32(p + 12, X.f_argb);
        w32(p + 16, 1);
        w32(p + 20, 2);
    }
    for (tail = &imgs; *tail; tail = &(*tail)->next);
    *tail = im;
    total += need / s.bpp * 4;
    if (c->a == 'T') err = place(c, im);
    quota();
    /* obraz bez nazwy i bez położenia jest nieosiągalny; quota() mogła go już usunąć */
    for (tail = &imgs; *tail && *tail != im; tail = &(*tail)->next);
    if (*tail && !id && !img_used(im)) img_free(im);
out:
    if (s.fd >= 0) close(s.fd);
    free(s.buf);
    free(tmp);
    respond(c, id, err);
}

static void drop(const Cmd *c)
{
    u8 d = c->d ? c->d : 'a', lo = d | 32;
    bool data = d != lo;
    i64 y = T.base + (c->y ? c->y - 1 : 0);
    int x = c->x ? c->x - 1 : 0;
    Img *im = NULL;

#define ROW_HIT(p, l) ((p)->line <= (l) && (p)->line + (p)->rows > (l))
#define COL_HIT(p, k) ((p)->col <= (k) && (p)->col + ((p)->xo + (p)->dw + cw - 1) / cw > (k))
#define HERE(p)       ((p)->alt == T.alt)
    switch (lo) {
    case 'a': DROP(HERE(p) && p->line + p->rows > T.base, data); break;
    case 'i': case 'n':
        if (!(im = img_find(lo == 'i' ? c->i : 0, lo == 'n' ? c->I : 0))) break;
        DROP(p->img == im && (!c->p || p->pid == c->p), false);
        if (data && !img_used(im)) img_free(im);
        break;
    case 'c': DROP(HERE(p) && ROW_HIT(p, T.base + T.c.y) && COL_HIT(p, T.c.x), data); break;
    case 'p': DROP(HERE(p) && ROW_HIT(p, y) && COL_HIT(p, x), data); break;
    case 'q': DROP(HERE(p) && p->z == c->z && ROW_HIT(p, y) && COL_HIT(p, x), data); break;
    case 'x': DROP(HERE(p) && COL_HIT(p, x), data); break;
    case 'y': DROP(HERE(p) && ROW_HIT(p, y), data); break;
    case 'z': DROP(HERE(p) && p->z == c->z, data); break;
    case 'r': DROP(p->img->id >= c->x && p->img->id <= c->y, data); break;
    }
}

static void parse(Cmd *c, const u8 *s, const u8 *e)
{
    memset(c, 0, sizeof *c);
    while (s < e) {
        u8 k = *s++;
        bool neg = false;
        u32 v = 0;
        const u8 *v0;

        if (s >= e || *s++ != '=') break;
        v0 = s;
        if (s < e && *s == '-') { neg = true; s++; }
        while (s < e && *s != ',') { if (*s >= '0' && *s <= '9') v = v * 10 + *s - '0'; s++; }
        if (s == v0) break;
        switch (k) {
        case 'a': c->a = *v0; break;
        case 't': c->t = *v0; break;
        case 'd': c->d = *v0; break;
        case 'o': c->o = *v0; break;
        case 'z': c->z = neg ? -(int)v : (int)v; break;
        case 'f': c->f = v; break;
        case 's': c->s = v; break;
        case 'v': c->v = v; break;
        case 'S': c->S = v; break;
        case 'O': c->O = v; break;
        case 'i': c->i = v; break;
        case 'I': c->I = v; break;
        case 'p': c->p = v; break;
        case 'q': c->q = v; break;
        case 'm': c->m = v; break;
        case 'x': c->x = v; break;
        case 'y': c->y = v; break;
        case 'w': c->w = v; break;
        case 'h': c->h = v; break;
        case 'X': c->X = v; break;
        case 'Y': c->Y = v; break;
        case 'c': c->c = v; break;
        case 'r': c->r = v; break;
        case 'C': c->C = v; break;
        }
        s++;
    }
}

/* s wskazuje na treść po literze G; bufor można nadpisać. */
void gfx_command(u8 *s, size_t n)
{
    u8 *semi = memchr(s, ';', n), *pay = semi ? semi + 1 : s + n;
    bool cont;
    size_t len;
    Cmd c;

    parse(&c, s, semi ? semi : s + n);
    len = b64_decode(pay, s + n - pay, pay);       /* w miejscu, bo wynik jest krótszy */
    cont = part.on && !c.a;
    if (cont) {
        if (part.n + len + 1 > part.cap) {
            part.cap = MAX(part.cap * 2, part.n + len + 1);
            part.d = xrealloc(part.d, part.cap);
        }
        memcpy(part.d + part.n, pay, len);
        part.n += len;
        if (part.n > 512u << 20) { part.on = false; free(part.d); part.d = NULL; part.cap = 0; return; }
        if (c.m) return;
        part.on = false;
        transmit(&part.c, part.d, part.n);
        free(part.d);
        part.d = NULL;
        part.cap = part.n = 0;
        return;
    }
    part.on = false;
    if (!c.a) c.a = 't';
    if (!c.t) c.t = 'd';
    if (!c.f) c.f = 32;
    switch (c.a) {
    case 't': case 'T': case 'q':
        if (c.f != 24 && c.f != 32 && c.f != 100) { respond(&c, 0, "EINVAL:nieznany format"); break; }
        if (c.m && c.t == 'd') {
            /* pierwsza część: znamy rozmiar surowych danych, więc przydziel raz */
            size_t want = c.f == 100 || c.o ? 0 : (size_t)MIN(c.s, 10000u) * MIN(c.v, 10000u) * (c.f / 8);
            free(part.d);
            part.cap = MAX(want, len) + 1;
            part.d = xrealloc(NULL, part.cap);
            memcpy(part.d, pay, len);
            part.n = len;
            part.c = c;
            part.on = true;
            break;
        }
        transmit(&c, pay, len);
        break;
    case 'p': {
        Img *im = img_find(c.i, c.I);
        respond(&c, im ? im->id : 0, im ? place(&c, im) : "ENOENT:nie ma takiego obrazu");
        break;
    }
    case 'd': drop(&c); break;
    default: respond(&c, 0, "ENOTSUP:nieobsługiwane polecenie"); break;
    }
}

/* ------------------------------------------------------- rysowanie */

static void set_transform(Img *im, const Place *p)
{
    bool want = p->dw != p->sw || p->dh != p->sh;
    u32 m[9] = { 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x10000 };
    u8 *q;

    if (!want && !im->scaled) return;
    if (want) {
        m[0] = ((u64)p->sw << 16) / p->dw;
        m[4] = ((u64)p->sh << 16) / p->dh;
        m[2] = (u32)p->sx << 16;
        m[5] = (u32)p->sy << 16;
        if (!im->scaled) {
            q = x_req(X.render, 30, 5);            /* SetPictureFilter */
            w32(q + 4, im->pic);
            w32(q + 8, 8);
            w16(q + 8, 8);
            memcpy(q + 12, "bilinear", 8);
        }
    }
    im->scaled = true;
    q = x_req(X.render, 28, 11);       /* SetPictureTransform */
    w32(q + 4, im->pic);
    memcpy(q + 8, m, 36);
}

/* Rysuje obrazy pod tekstem (z < 0) albo nad nim, tylko w zmienionych pasach. */
void gfx_paint(bool below, const u8 *dirty)
{
    for (Place *p = places; p; p = p->next) {
        i64 row = p->line - (T.base - T.view);
        int x = BORDER + p->col * cw + p->xo, y, r, e;
        bool scaled = p->dw != p->sw || p->dh != p->sh;

        if ((p->z < 0) != below || p->alt != T.alt) continue;
        if (row >= T.rows || row + p->rows <= 0) continue;
        y = BORDER + (int)row * ch + p->yo;
        set_transform(p->img, p);
        for (r = MAX(0, (int)row); r < T.rows && r < row + p->rows; r = e + 1) {
            int y0, y1;
            u8 *q;
            e = r;
            if (!dirty[r]) continue;
            while (e + 1 < T.rows && e + 1 < row + p->rows && dirty[e + 1]) e++;
            y0 = MAX(y, BORDER + r * ch);
            y1 = MIN(y + p->dh, BORDER + (e + 1) * ch);
            if (y1 <= y0) continue;
            q = x_req(X.render, 8, 9); /* Composite */
            w32(q + 4, 0);
            q[4] = p->img->alpha ? 3 : 1;
            w32(q + 8, p->img->pic);
            w32(q + 12, 0);
            w32(q + 16, X.pic);
            w16(q + 20, scaled ? 0 : p->sx);
            w16(q + 22, (scaled ? 0 : p->sy) + y0 - y);
            w32(q + 24, 0);
            w16(q + 28, x);
            w16(q + 30, y0);
            w16(q + 32, p->dw);
            w16(q + 34, y1 - y0);
        }
    }
}
