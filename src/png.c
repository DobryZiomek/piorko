/* SPDX-License-Identifier: GPL-3.0-only */
/* Dekoder PNG i zlib dla obrazów przysłanych w terminalu (f=100, o=z).
 * Wszystkie typy kolorów i głębie, także z przeplotem Adam7. */
#include "piorko.h"

#include <stdlib.h>

/* ------------------------------------------------------------ inflate */

#define FAST 10
typedef struct {
    u16 fast[1 << FAST];               /* symbol << 4 | długość kodu */
    u32 max[17];
    u16 first[16], idx[16], sym[288];
    u8 size[288];
} Huff;

typedef struct {
    const u8 *p, *e;
    u64 acc;
    int n;
    u8 *out;
    size_t len, cap, max;
    bool err;
} Z;

static u32 rev16(u32 v)
{
    v = (v & 0xaaaa) >> 1 | (v & 0x5555) << 1;
    v = (v & 0xcccc) >> 2 | (v & 0x3333) << 2;
    v = (v & 0xf0f0) >> 4 | (v & 0x0f0f) << 4;
    return v >> 8 | (v & 0xff) << 8;
}

static bool huff_build(Huff *h, const u8 *len, int n)
{
    u32 count[16] = { 0 }, next[16], code = 0, k = 0;
    int i;

    memset(h->fast, 0, sizeof h->fast);
    memset(h->size, 0, sizeof h->size);
    for (i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    for (i = 1; i < 16; i++) {
        next[i] = h->first[i] = code;
        h->idx[i] = k;
        code += count[i];
        if (code > 1u << i) return false;
        h->max[i] = code << (16 - i);
        code <<= 1;
        k += count[i];
    }
    h->max[16] = 0x10000;
    for (i = 0; i < n; i++) {
        int s = len[i];
        u32 c;
        if (!s) continue;
        c = next[s] - h->first[s] + h->idx[s];
        h->sym[c] = i;
        h->size[c] = s;
        if (s <= FAST)
            for (u32 j = rev16(next[s]) >> (16 - s); j < 1 << FAST; j += 1u << s)
                h->fast[j] = i << 4 | s;
        next[s]++;
    }
    return true;
}

static inline void refill(Z *z)
{
    while (z->n <= 56) {
        z->acc |= (u64)(z->p < z->e ? *z->p : 0) << z->n;
        if (z->p++ > z->e + 8) z->err = true;      /* czytamy daleko za końcem danych */
        z->n += 8;
    }
}

static u32 bits(Z *z, int k)
{
    u32 v;

    if (z->n < k) refill(z);
    v = z->acc & ((1ull << k) - 1);
    z->acc >>= k;
    z->n -= k;
    return v;
}

static int symbol(Z *z, const Huff *h)
{
    u32 f, k, c;
    int s;

    if (z->n < 16) refill(z);
    if ((f = h->fast[z->acc & ((1 << FAST) - 1)])) {
        z->acc >>= f & 15;
        z->n -= f & 15;
        return f >> 4;
    }
    k = rev16(z->acc & 0xffff);
    for (s = FAST + 1; k >= h->max[s]; s++);
    if (s >= 16) { z->err = true; return 256; }
    c = (k >> (16 - s)) - h->first[s] + h->idx[s];
    if (c >= 288 || h->size[c] != s) { z->err = true; return 256; }
    z->acc >>= s;
    z->n -= s;
    return h->sym[c];
}

static bool room(Z *z, size_t n)
{
    if (z->len + n <= z->cap) return true;
    if (z->len + n > z->max) return false;
    z->cap = MIN(MAX(z->cap * 2, z->len + n), z->max);
    z->out = xrealloc(z->out, z->cap);
    return true;
}

static bool codes(Z *z, const Huff *lit, const Huff *dist)
{
    static const u16 lb[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                              35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const u8 le[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                             3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const u16 db[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385,
                              513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };

    while (!z->err) {
        int s = symbol(z, lit);
        size_t n, d;
        u8 *o;

        if (s < 256) {
            if (!room(z, 1)) return false;
            z->out[z->len++] = s;
            continue;
        }
        if (s == 256) return !z->err;
        if ((s -= 257) >= 29) return false;
        n = lb[s] + bits(z, le[s]);
        if ((s = symbol(z, dist)) >= 30) return false;
        d = db[s] + bits(z, s < 4 ? 0 : s / 2 - 1);
        if (d > z->len || !room(z, n)) return false;
        for (o = z->out + z->len, z->len += n; n; n--, o++) *o = o[-(ptrdiff_t)d];
    }
    return false;
}

static bool dynamic(Z *z, Huff *lit, Huff *dist)
{
    static const u8 order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    u8 len[320] = { 0 };
    int nl = bits(z, 5) + 257, nd = bits(z, 5) + 1, nc = bits(z, 4) + 4, i;

    for (i = 0; i < nc; i++) len[order[i]] = bits(z, 3);
    if (!huff_build(lit, len, 19)) return false;
    memset(len, 0, sizeof len);
    for (i = 0; i < nl + nd && !z->err;) {
        int s = symbol(z, lit), n;
        u8 v = 0;
        if (s < 16) { len[i++] = s; continue; }
        if (s == 16) { if (!i) return false; v = len[i - 1]; n = 3 + bits(z, 2); }
        else if (s == 17) n = 3 + bits(z, 3);
        else n = 11 + bits(z, 7);
        if (i + n > nl + nd) return false;
        while (n--) len[i++] = v;
    }
    return !z->err && huff_build(dist, len + nl, nd) && huff_build(lit, len, nl);
}

/* Rozpakowuje strumień zlib do nowego bufora; NULL przy błędzie. */
u8 *inflate_zlib(const u8 *s, size_t n, size_t max, size_t *out)
{
    Z z = { .p = s + 2, .e = s + n, .max = max };
    Huff *h;
    bool ok = n > 6 && (s[0] & 15) == 8 && !(s[1] & 32), last = false;

    if (!ok) return NULL;
    h = xrealloc(NULL, 2 * sizeof *h);
    room(&z, MIN(MAX(n * 4, 4096), max));
    while (ok && !last) {
        last = bits(&z, 1);
        switch (bits(&z, 2)) {
        case 0: {                      /* blok bez kompresji */
            u32 k;
            bits(&z, z.n & 7);
            k = bits(&z, 16);
            if ((bits(&z, 16) ^ k) != 0xffff) { ok = false; break; }
            while (z.n >= 8 && k && room(&z, 1)) { z.out[z.len++] = bits(&z, 8); k--; }
            if (!k) break;             /* całość była już w rejestrze bitów */
            if (z.p > z.e || k > (size_t)(z.e - z.p) || !room(&z, k)) { ok = false; break; }
            memcpy(z.out + z.len, z.p, k);
            z.len += k;
            z.p += k;
            break;
        }
        case 1: {
            u8 l[320];
            memset(l, 8, 144);
            memset(l + 144, 9, 112);
            memset(l + 256, 7, 24);
            memset(l + 280, 8, 8);
            memset(l + 288, 5, 32);
            ok = huff_build(h, l, 288) && huff_build(h + 1, l + 288, 30) && codes(&z, h, h + 1);
            break;
        }
        case 2: ok = dynamic(&z, h, h + 1) && codes(&z, h, h + 1); break;
        default: ok = false;
        }
        if (z.err) ok = false;
    }
    free(h);
    if (!ok) { free(z.out); return NULL; }
    *out = z.len;
    return z.out;
}

/* ---------------------------------------------------------------- PNG */

typedef struct {
    int depth, type, chans, w, h;
    const u8 *plte;
    u32 nplte;
    const u8 *trns;
    u32 ntrns;
} Png;

static u32 be32(const u8 *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static u32 sample(const Png *g, const u8 *row, int i)
{
    if (g->depth == 8) return row[i];
    if (g->depth == 16) return row[2 * i] << 8 | row[2 * i + 1];
    return row[i * g->depth >> 3] >> (8 - g->depth - (i * g->depth & 7)) & ((1 << g->depth) - 1);
}

static void pixel(const Png *g, const u8 *row, int x, u8 *o)
{
    u32 v[4], k, max = (1u << g->depth) - 1;

    for (k = 0; k < (u32)g->chans; k++) v[k] = sample(g, row, x * g->chans + k);
    o[3] = 255;
    if (g->type == 3) {
        memset(o, 0, 3);
        if (v[0] < g->nplte) memcpy(o, g->plte + 3 * v[0], 3);
        if (v[0] < g->ntrns) o[3] = g->trns[v[0]];
        return;
    }
    /* tRNS podaje jeden kolor w pełni przezroczysty */
    if (g->type == 0 && g->ntrns >= 2 && v[0] == (u32)(g->trns[0] << 8 | g->trns[1])) o[3] = 0;
    if (g->type == 2 && g->ntrns >= 6 && v[0] == (u32)(g->trns[0] << 8 | g->trns[1]) &&
        v[1] == (u32)(g->trns[2] << 8 | g->trns[3]) && v[2] == (u32)(g->trns[4] << 8 | g->trns[5])) o[3] = 0;
    for (k = 0; k < (u32)g->chans; k++) v[k] = v[k] * 255 / max;
    if (g->type & 2) { o[0] = v[0]; o[1] = v[1]; o[2] = v[2]; }
    else o[0] = o[1] = o[2] = v[0];
    if (g->type & 4) o[3] = v[g->chans - 1];
}

/* Cofa filtry jednego przebiegu; zwraca wskaźnik za jego danymi. */
static u8 *unfilter(const Png *g, u8 *p, const u8 *e, int w, int h)
{
    size_t bits = (size_t)g->depth * g->chans, bpp = MAX(1, bits / 8), stride = (w * bits + 7) / 8;
    const u8 *up = NULL;

    for (int y = 0; y < h; y++) {
        u8 *r = p + 1;
        if ((size_t)(e - p) < stride + 1) return NULL;
        for (size_t i = 0; i < stride; i++) {
            int a = i >= bpp ? r[i - bpp] : 0, b = up ? up[i] : 0, c = i >= bpp && up ? up[i - bpp] : 0;
            int pa, pb, pc;
            switch (*p) {
            case 0: i = stride; break;
            case 1: r[i] += a; break;
            case 2: r[i] += b; break;
            case 3: r[i] += (a + b) / 2; break;
            case 4:
                pa = abs(b - c);
                pb = abs(a - c);
                pc = abs(a + b - 2 * c);
                r[i] += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                break;
            default: return NULL;
            }
        }
        up = r;
        p = r + stride;
    }
    return p;
}

u8 *png_decode(const u8 *s, size_t n, int *pw, int *ph)
{
    static const u8 x0[] = { 0, 4, 0, 2, 0, 1, 0 }, y0[] = { 0, 0, 4, 0, 2, 0, 1 };
    static const u8 dx[] = { 8, 8, 4, 4, 2, 2, 1 }, dy[] = { 8, 8, 8, 4, 4, 2, 2 };
    static const u8 chans[] = { 1, 0, 3, 1, 2, 0, 4 };
    const u8 *e = s + n;
    Png g = { 0 };
    u8 *z = NULL, *raw = NULL, *out = NULL, *p;
    size_t zn = 0, rawn = 0;
    int lace = 0;

    if (n < 45 || memcmp(s, "\211PNG\r\n\032\n", 8)) return NULL;
    for (s += 8; e - s >= 12;) {
        size_t len = be32(s);
        const u8 *d = s + 8;
        if (len > (size_t)(e - d)) len = e - d;
        if (!memcmp(s + 4, "IHDR", 4) && len >= 13) {
            g.w = be32(d);
            g.h = be32(d + 4);
            g.depth = d[8];
            g.type = d[9];
            lace = d[12];
            if (g.w < 1 || g.h < 1 || g.w > 10000 || g.h > 10000 || g.type > 6 || d[10] | d[11]) break;
            g.chans = chans[g.type];
            if (!g.chans || !g.depth || g.depth & (g.depth - 1) || g.depth > 16 ||
                (g.depth < 8 && g.type != 0 && g.type != 3)) { g.chans = 0; break; }
        } else if (!memcmp(s + 4, "PLTE", 4)) { g.plte = d; g.nplte = len / 3; }
        else if (!memcmp(s + 4, "tRNS", 4)) { g.trns = d; g.ntrns = len; }
        else if (!memcmp(s + 4, "IDAT", 4)) {
            z = xrealloc(z, zn + len + 1);
            memcpy(z + zn, d, len);
            zn += len;
        } else if (!memcmp(s + 4, "IEND", 4)) break;
        if ((size_t)(e - d) < len + 4) break;
        s = d + len + 4;
    }
    if (!g.chans || !z || (g.type == 3 && !g.plte)) goto done;
    raw = inflate_zlib(z, zn, ((size_t)g.w * g.chans * g.depth / 8 + 9) * g.h * 2 + 64, &rawn);
    if (!raw) goto done;
    out = xcalloc((size_t)g.w * g.h, 4);
    p = raw;
    for (int k = lace ? 0 : 7; k < (lace ? 7 : 8); k++) {
        int X = lace ? x0[k] : 0, Y = lace ? y0[k] : 0, DX = lace ? dx[k] : 1, DY = lace ? dy[k] : 1;
        int w = (g.w - X + DX - 1) / DX, h = (g.h - Y + DY - 1) / DY;
        size_t stride = ((size_t)w * g.chans * g.depth + 7) / 8;
        u8 *data = p;

        if (w <= 0 || h <= 0) continue;
        if (!(p = unfilter(&g, p, raw + rawn, w, h))) { free(out); out = NULL; break; }
        for (int y = 0; y < h; y++) {
            const u8 *row = data + y * (stride + 1) + 1;
            u8 *o = out + ((size_t)(Y + y * DY) * g.w + X) * 4;
            if (!lace && g.type == 6 && g.depth == 8) { memcpy(o, row, (size_t)w * 4); continue; }
            for (int x = 0; x < w; x++, o += 4 * DX) pixel(&g, row, x, o);
        }
    }
done:
    free(z);
    free(raw);
    *pw = g.w;
    *ph = g.h;
    return out;
}
