/* SPDX-License-Identifier: GPL-3.0-only */
/* Pisma TrueType bez FreeType i fontconfig: plik jest odwzorowywany na czas
 * rasteryzacji nowych glifów i zaraz zwalniany. Ramki, bloki i braille rysujemy
 * sami, żeby łączyły się bez szpar niezależnie od pisma. */
#include "piorko.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../config.h"

#define MAXPTS 2048

typedef struct {
    char *path;
    int index;                         /* numer pisma w pliku .ttc */
    const u8 *d;
    u32 n;
    u32 cmap, glyf, loca, hmtx, nhm, nglyph;
    int fmt, upem, asc, desc;
    bool parsed, loca32;
} Face;

int cbase;
static Face face[4], *extra;           /* cztery odmiany i pisma zastępcze */
static int nextra;
static float size, sx, sy, scale;
static u8 nofont[0x1100 / 8 + 1];      /* bloki, dla których nie ma pisma */

/* ------------------------------------------------- odczyt tablic */

static u32 g16(const Face *f, u32 o) { return o + 2 <= f->n ? f->d[o] << 8 | f->d[o + 1] : 0; }
static int s16(const Face *f, u32 o) { return (int16_t)g16(f, o); }
static u32 g32(const Face *f, u32 o) { return g16(f, o) << 16 | g16(f, o + 2); }

static bool face_map(Face *f)
{
    struct stat st;
    void *m;
    int fd;

    if (f->d) return true;
    if (!f->path || (fd = open(f->path, O_RDONLY | O_CLOEXEC)) < 0) return false;
    if (fstat(fd, &st) || st.st_size < 12 || st.st_size > 0x7fffffff) { close(fd); return false; }
    m = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return false;
    f->d = m;
    f->n = st.st_size;
    return true;
}

static void face_unmap(Face *f)
{
    if (f->d) munmap((void *)f->d, f->n);
    f->d = NULL;
}

static bool face_parse(Face *f)
{
    u32 base = 0, nt, i, cm = 0, head = 0, hhea = 0, maxp = 0;
    int best = 0;

    if (!face_map(f)) return false;
    if (f->parsed) return f->glyf != 0;
    f->parsed = true;
    if (g32(f, 0) == 0x74746366) base = g32(f, 12 + 4 * f->index);      /* ttcf */
    nt = g16(f, base + 4);
    for (i = 0; i < nt; i++) {
        u32 e = base + 12 + 16 * i, off = g32(f, e + 8);
        switch (g32(f, e)) {
        case 0x636d6170: cm = off; break;
        case 0x676c7966: f->glyf = off; break;
        case 0x6c6f6361: f->loca = off; break;
        case 0x686d7478: f->hmtx = off; break;
        case 0x68656164: head = off; break;
        case 0x68686561: hhea = off; break;
        case 0x6d617870: maxp = off; break;
        }
    }
    if (!cm || !f->loca || !f->hmtx || !head || !hhea || !maxp) f->glyf = 0;
    if (!f->glyf) return false;        /* np. pismo z konturami CFF albo bitmapowe */
    f->upem = MAX(16, (int)g16(f, head + 18));
    f->loca32 = g16(f, head + 50);
    f->asc = s16(f, hhea + 4);
    f->desc = s16(f, hhea + 6);
    f->nhm = MAX(1, g16(f, hhea + 34));
    f->nglyph = g16(f, maxp + 4);
    for (i = 0; i < g16(f, cm + 2); i++) {
        u32 pid = g16(f, cm + 4 + 8 * i), enc = g16(f, cm + 6 + 8 * i), off = cm + g32(f, cm + 8 + 8 * i);
        int fmt = g16(f, off), score = 0;
        if (pid != 0 && !(pid == 3 && (enc == 1 || enc == 10))) continue;
        if (fmt == 12) score = 2;
        else if (fmt == 4) score = 1;
        if (score > best) { best = score; f->cmap = off; f->fmt = fmt; }
    }
    if (!best) f->glyf = 0;
    return best > 0;
}

static u32 glyph_id(const Face *f, u32 cp)
{
    u32 t = f->cmap, a = 0, b;

    if (f->fmt == 12) {
        for (b = g32(f, t + 12); a < b;) {
            u32 m = (a + b) / 2, e = t + 16 + 12 * m;
            if (cp < g32(f, e)) b = m;
            else if (cp > g32(f, e + 4)) a = m + 1;
            else return g32(f, e + 8) + cp - g32(f, e);
        }
        return 0;
    }
    if (cp > 0xffff) return 0;
    {
        u32 sc = g16(f, t + 6) / 2, end = t + 14, start = end + 2 * sc + 2;
        u32 delta = start + 2 * sc, range = delta + 2 * sc, ro, g;
        for (b = sc; a < b;) {         /* pierwszy segment z końcem >= cp */
            u32 m = (a + b) / 2;
            if (g16(f, end + 2 * m) < cp) a = m + 1; else b = m;
        }
        if (a >= sc || g16(f, start + 2 * a) > cp) return 0;
        ro = g16(f, range + 2 * a);
        if (!ro) return (cp + g16(f, delta + 2 * a)) & 0xffff;
        g = g16(f, range + 2 * a + ro + 2 * (cp - g16(f, start + 2 * a)));
        return g ? (g + g16(f, delta + 2 * a)) & 0xffff : 0;
    }
}

static int advance(const Face *f, u32 g) { return g16(f, f->hmtx + 4 * MIN(g, f->nhm - 1)); }

/* Położenie obrysu glifu; 0 = pusty. */
static u32 outline_at(const Face *f, u32 g)
{
    u32 a, b;

    if (g >= f->nglyph) return 0;
    if (f->loca32) { a = g32(f, f->loca + 4 * g); b = g32(f, f->loca + 4 * g + 4); }
    else { a = g16(f, f->loca + 2 * g) * 2; b = g16(f, f->loca + 2 * g + 2) * 2; }
    return b > a ? f->glyf + a : 0;
}

/* -------------------------------------------------- rasteryzacja
 * Każdy odcinek dopisuje do bufora zmianę pokrycia pola po swojej prawej
 * stronie; suma narastająca w wierszu daje dokładne pokrycie pikseli. */

static float *acc;
static int rw, rh;                     /* rozmiar bufora */

static void edge(float x0, float y0, float x1, float y1)
{
    float dir = 1, k, x;
    int y, ye;

    if (y0 == y1) return;
    if (y0 > y1) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; dir = -1; }
    if (y1 <= 0 || y0 >= rh) return;
    k = (x1 - x0) / (y1 - y0);
    x = x0;
    if (y0 < 0) { x -= y0 * k; y0 = 0; }
    ye = MIN(rh, (int)ceilf(y1));
    for (y = (int)y0; y < ye; y++) {
        float *a = acc + y * rw;
        float ya = MAX((float)y, y0), yb = MIN((float)y + 1, y1), dy = yb - ya;
        float xn = x + k * dy, d = dy * dir;
        float l = CLAMP(MIN(x, xn), 0, rw - 1.001f), r = CLAMP(MAX(x, xn), 0, rw - 1.001f);
        int il = (int)l, ir = (int)r;

        if (il == ir) {                /* odcinek w jednej kolumnie */
            float m = (l + r) / 2 - il;
            a[il] += d * (1 - m);
            a[il + 1] += d * m;
        } else {                       /* rozłóż na kolumny proporcjonalnie */
            float s = d / (r - l), f = il + 1 - l, prev = s * f * f / 2, full;
            a[il] += prev;
            for (int i = il + 1; i < ir; i++) {
                full = s * (i + 0.5f - l);
                a[i] += full - prev;
                prev = full;
            }
            f = r - ir;
            full = d - s * f * f / 2;  /* pokrycie w ostatniej kolumnie */
            a[ir] += full - prev;
            a[ir + 1] += d - full;
        }
        x = xn;
    }
}

static void quad(float x0, float y0, float cx, float cy, float x1, float y1)
{
    float dd = fabsf(x0 - 2 * cx + x1) + fabsf(y0 - 2 * cy + y1), px = x0, py = y0;
    int n = CLAMP((int)ceilf(sqrtf(dd * 2.5f)), 1, 16);

    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        float x = u * u * x0 + 2 * u * t * cx + t * t * x1;
        float y = u * u * y0 + 2 * u * t * cy + t * t * y1;
        edge(px, py, x, y);
        px = x;
        py = y;
    }
}

typedef struct { float a, b, c, d, e, f; } Mat;    /* x' = ax+cy+e, y' = bx+dy+f */

static void contour(const float (*p)[2], const u8 *on, int n)
{
    float s[2], q[2], c[2] = { 0 };
    bool have = false;
    int i0 = 0, cnt = n;

    if (n < 2) return;
    if (on[0] & 1) { memcpy(s, p[0], sizeof s); i0 = 1; cnt--; }
    else if (on[n - 1] & 1) { memcpy(s, p[n - 1], sizeof s); cnt--; }
    else { s[0] = (p[0][0] + p[n - 1][0]) / 2; s[1] = (p[0][1] + p[n - 1][1]) / 2; }
    memcpy(q, s, sizeof q);
    for (int k = i0; k < i0 + cnt; k++) {
        if (on[k] & 1) {
            if (have) quad(q[0], q[1], c[0], c[1], p[k][0], p[k][1]);
            else edge(q[0], q[1], p[k][0], p[k][1]);
            memcpy(q, p[k], sizeof q);
            have = false;
        } else {
            if (have) {
                float m[2] = { (c[0] + p[k][0]) / 2, (c[1] + p[k][1]) / 2 };
                quad(q[0], q[1], c[0], c[1], m[0], m[1]);
                memcpy(q, m, sizeof q);
            }
            memcpy(c, p[k], sizeof c);
            have = true;
        }
    }
    if (have) quad(q[0], q[1], c[0], c[1], s[0], s[1]);
    else edge(q[0], q[1], s[0], s[1]);
}

static void outline(const Face *f, u32 g, Mat m, int depth)
{
    static u8 fl[MAXPTS];
    static float pt[MAXPTS][2];
    u32 p = outline_at(f, g);
    int nc, n, i, k;

    if (!p || depth > 5) return;
    if ((nc = s16(f, p)) >= 0) {
        u32 ends = p + 10, q;
        int v = 0;
        if (!nc) return;
        n = g16(f, ends + 2 * (nc - 1)) + 1;
        if (n > MAXPTS) return;
        q = ends + 2 * nc;
        q += 2 + g16(f, q);            /* pomiń instrukcje hintingu */
        for (i = 0; i < n;) {
            if (q >= f->n) return;
            fl[i] = f->d[q++];
            k = fl[i] & 8 && q < f->n ? f->d[q++] : 0;
            for (i++; k-- && i < n; i++) fl[i] = fl[i - 1];
        }
        for (i = 0; i < n; i++) {
            if (fl[i] & 2) { k = q < f->n ? f->d[q] : 0; q++; v += fl[i] & 16 ? k : -k; }
            else if (!(fl[i] & 16)) { v += s16(f, q); q += 2; }
            pt[i][0] = v;
        }
        for (v = i = 0; i < n; i++) {
            if (fl[i] & 4) { k = q < f->n ? f->d[q] : 0; q++; v += fl[i] & 32 ? k : -k; }
            else if (!(fl[i] & 32)) { v += s16(f, q); q += 2; }
            pt[i][1] = v;
        }
        for (i = 0; i < n; i++) {
            float x = pt[i][0], y = pt[i][1];
            pt[i][0] = m.a * x + m.c * y + m.e;
            pt[i][1] = m.b * x + m.d * y + m.f;
        }
        for (i = k = 0; k < nc; k++) {
            int e = g16(f, ends + 2 * k);
            if (e >= n || e < i) break;
            contour(pt + i, fl + i, e - i + 1);
            i = e + 1;
        }
        return;
    }
    for (p += 10;;) {                  /* glif złożony */
        u32 flags = g16(f, p), sub = g16(f, p + 2);
        float a = 1, b = 0, c = 0, d = 1, e = 0, ff = 0;
        p += 4;
        if (flags & 1) { if (flags & 2) { e = s16(f, p); ff = s16(f, p + 2); } p += 4; }
        else { if (flags & 2 && p + 2 <= f->n) { e = (int8_t)f->d[p]; ff = (int8_t)f->d[p + 1]; } p += 2; }
        if (flags & 8) { a = d = s16(f, p) / 16384.f; p += 2; }
        else if (flags & 0x40) { a = s16(f, p) / 16384.f; d = s16(f, p + 2) / 16384.f; p += 4; }
        else if (flags & 0x80) {
            a = s16(f, p) / 16384.f; b = s16(f, p + 2) / 16384.f;
            c = s16(f, p + 4) / 16384.f; d = s16(f, p + 6) / 16384.f;
            p += 8;
        }
        outline(f, sub, (Mat){ m.a * a + m.c * b, m.b * a + m.d * b, m.a * c + m.c * d, m.b * c + m.d * d,
                               m.a * e + m.c * ff + m.e, m.b * e + m.d * ff + m.f }, depth + 1);
        if (!(flags & 0x20) || p >= f->n) break;
    }
}

/* ------------------------------------------- ramki, bloki i braille */

static u8 *bm;                         /* bitmapa komórki rw x rh */

static void box(int x0, int y0, int x1, int y1, int v)
{
    x0 = MAX(x0, 0); y0 = MAX(y0, 0);
    x1 = MIN(x1, rw); y1 = MIN(y1, rh);
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) bm[y * rw + x] = v;
}

/* Grubość ramienia: 0 brak, 1 cienkie, 2 grube, 3 podwójne. */
#define B(u, r, d, l) ((u) | (r) << 2 | (d) << 4 | (l) << 6)
static const u8 arms[128] = {
    B(0,1,0,1), B(0,2,0,2), B(1,0,1,0), B(2,0,2,0), B(0,1,0,1), B(0,2,0,2), B(1,0,1,0), B(2,0,2,0),
    B(0,1,0,1), B(0,2,0,2), B(1,0,1,0), B(2,0,2,0), B(0,1,1,0), B(0,2,1,0), B(0,1,2,0), B(0,2,2,0),
    B(0,0,1,1), B(0,0,1,2), B(0,0,2,1), B(0,0,2,2), B(1,1,0,0), B(1,2,0,0), B(2,1,0,0), B(2,2,0,0),
    B(1,0,0,1), B(1,0,0,2), B(2,0,0,1), B(2,0,0,2), B(1,1,1,0), B(1,2,1,0), B(2,1,1,0), B(1,1,2,0),
    B(2,1,2,0), B(2,2,1,0), B(1,2,2,0), B(2,2,2,0), B(1,0,1,1), B(1,0,1,2), B(2,0,1,1), B(1,0,2,1),
    B(2,0,2,1), B(2,0,1,2), B(1,0,2,2), B(2,0,2,2), B(0,1,1,1), B(0,1,1,2), B(0,2,1,1), B(0,2,1,2),
    B(0,1,2,1), B(0,1,2,2), B(0,2,2,1), B(0,2,2,2), B(1,1,0,1), B(1,1,0,2), B(1,2,0,1), B(1,2,0,2),
    B(2,1,0,1), B(2,1,0,2), B(2,2,0,1), B(2,2,0,2), B(1,1,1,1), B(1,1,1,2), B(1,2,1,1), B(1,2,1,2),
    B(2,1,1,1), B(1,1,2,1), B(2,1,2,1), B(2,1,1,2), B(2,2,1,1), B(1,1,2,2), B(1,2,2,1), B(2,2,1,2),
    B(1,2,2,2), B(2,1,2,2), B(2,2,2,1), B(2,2,2,2), B(0,1,0,1), B(0,2,0,2), B(1,0,1,0), B(2,0,2,0),
    B(0,3,0,3), B(3,0,3,0), B(0,3,1,0), B(0,1,3,0), B(0,3,3,0), B(0,0,1,3), B(0,0,3,1), B(0,0,3,3),
    B(1,3,0,0), B(3,1,0,0), B(3,3,0,0), B(1,0,0,3), B(3,0,0,1), B(3,0,0,3), B(1,3,1,0), B(3,1,3,0),
    B(3,3,3,0), B(1,0,1,3), B(3,0,3,1), B(3,0,3,3), B(0,3,1,3), B(0,1,3,1), B(0,3,3,3), B(1,3,0,3),
    B(3,1,0,1), B(3,3,0,3), B(1,3,1,3), B(3,1,3,1), B(3,3,3,3), 0, 0, 0, 0, 0, 0, 0,
    B(0,0,0,1), B(1,0,0,0), B(0,1,0,0), B(0,0,1,0), B(0,0,0,2), B(2,0,0,0), B(0,2,0,0), B(0,0,2,0),
    B(0,2,0,1), B(1,0,2,0), B(0,1,0,2), B(2,0,1,0),
};

/* Ramię od krawędzi do środka. Współrzędne podajemy tak, jakby biegło z góry
 * (u: w poprzek, v: wzdłuż), a dir obraca je na właściwą stronę. */
static void arm(int dir, int kind, int left, int right, int opp, int t)
{
    int across = dir & 1 ? rh : rw, along = dir & 1 ? rw : rh;
    int cu = (across - t) / 2, cv = (along - t) / 2, i;
    int far = dir == 1 || dir == 2;    /* prawo i dół: odbicie osi v */
    int s[2][3], n = 0;

    if (kind == 3) {
        for (i = 0; i < 2; i++) {
            int side = i ? right : left, other = i ? left : right, end = cv + t;
            if (side == 3) end = cv;
            else if (other == 3 && !opp) end = cv + 2 * t;
            s[n][0] = cu + (i ? t : -t);
            s[n][1] = t;
            s[n++][2] = far && side == 3 ? cv : end;
        }
    } else {
        int w = kind == 2 ? t * 2 + (t == 1) : t, m = MAX(left, right), end;
        int h = m == 2 ? t * 2 + (t == 1) : t;
        end = cv + (t + h) / 2;
        if (!opp && m == 3) end = left == 3 && right == 3 ? cv : cv + 2 * t;
        s[n][0] = cu - (w - t) / 2;
        s[n][1] = w;
        s[n++][2] = end;
    }
    for (i = 0; i < n; i++) {
        int u0 = s[i][0], u1 = u0 + s[i][1], v0 = 0, v1 = s[i][2];
        if (far) {                     /* środek leży symetrycznie względem linii cv..cv+t */
            v0 = 2 * cv + t - v1;
            v1 = along;
        }
        if (dir & 1) box(v0, u0, v1, u1, 255); else box(u0, v0, u1, v1, 255);
    }
}

/* Pokrycie z odległości od linii o grubości t. */
static int near_line(float dist, float t)
{
    float v = t / 2 + 0.5f - dist;
    return (int)(CLAMP(v, 0.f, 1.f) * 255 + 0.5f);
}

static bool builtin(u32 cp)
{
    int w = rw, h = rh, t = MAX(1, (int)(cw / 8.f + 0.5f)), x, y, i;

    if (cp >= 0x2500 && cp <= 0x257f) {
        u32 c = cp - 0x2500, a = arms[c];
        int cx = (w - t) / 2, cy = (h - t) / 2, dash = 0;

        if (c >= 0x6d && c <= 0x70) {  /* zaokrąglone narożniki */
            float r = MIN(w, h) / 2.f, mx = cx + t / 2.f, my = cy + t / 2.f;
            float ox = c == 0x6d || c == 0x70 ? mx + r : mx - r;   /* środek łuku */
            float oy = c == 0x6d || c == 0x6e ? my + r : my - r;
            for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
                float fx = x + 0.5f, fy = y + 0.5f, d;
                bool bx = ox > mx ? fx < ox : fx > ox, by = oy > my ? fy < oy : fy > oy;
                if (bx && by) d = fabsf(hypotf(fx - ox, fy - oy) - r);
                else if (bx) d = fabsf(fx - mx);
                else if (by) d = fabsf(fy - my);
                else continue;
                bm[y * w + x] = near_line(d, t);
            }
            return true;
        }
        if (c >= 0x71 && c <= 0x73) {  /* przekątne */
            float len = hypotf(w, h);
            for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
                float fx = x + 0.5f, fy = y + 0.5f, d = 1e9f;
                if (c != 0x72) d = fabsf(fx * h + fy * w - (float)w * h) / len;
                if (c != 0x71) d = MIN(d, fabsf(fx * h - fy * w) / len);
                bm[y * w + x] = near_line(d, t);
            }
            return true;
        }
        if (c >= 4 && c <= 0xb) dash = c < 8 ? 3 : 4;
        if (c >= 0x4c && c <= 0x4f) dash = 2;
        for (i = 0; i < 4; i++) {
            int k = a >> 2 * i & 3;
            /* sąsiednie ramiona, patrząc od krawędzi do środka */
            int l = a >> 2 * (i & 1 ? 0 : 3) & 3, r = a >> 2 * (i & 1 ? 2 : 1) & 3;
            if (k) arm(i, k, l, r, a >> 2 * (i ^ 2) & 3, t);
        }
        for (i = 0; dash && i < dash; i++) {
            int len = a & 0x33 ? h : w, gap = MAX(1, len / (dash * 4)), p = (i + 1) * len / dash - gap;
            if (a & 0x33) box(0, p, w, p + gap, 0); else box(p, 0, p + gap, h, 0);
        }
        return true;
    }
    if (cp >= 0x2580 && cp <= 0x259f) {
        static const u8 quads[] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };     /* LG=1 PG=2 LD=4 PD=8 */
        i = cp - 0x2580;
        if (i == 0) box(0, 0, w, (h + 1) / 2, 255);
        else if (i <= 8) box(0, i == 4 ? (h + 1) / 2 : h - (h * i + 4) / 8, w, h, 255);
        else if (i <= 0xf) box(0, 0, (w * (16 - i) + 4) / 8, h, 255);
        else if (i == 0x10) box(w / 2, 0, w, h, 255);
        else if (i <= 0x13) box(0, 0, w, h, 64 * (i - 0x10));
        else if (i == 0x14) box(0, 0, w, MAX(1, (h + 4) / 8), 255);
        else if (i == 0x15) box(w - MAX(1, (w + 4) / 8), 0, w, h, 255);
        else for (x = 0; x < 4; x++)
            if (quads[i - 0x16] >> x & 1)
                box(x & 1 ? w / 2 : 0, x & 2 ? (h + 1) / 2 : 0, x & 1 ? w : w / 2, x & 2 ? h : (h + 1) / 2, 255);
        return true;
    }
    if (cp >= 0x2800 && cp <= 0x28ff) {            /* braille */
        static const u8 px[] = { 0, 0, 0, 1, 1, 1, 0, 1 }, py[] = { 0, 1, 2, 0, 1, 2, 3, 3 };
        int d = MAX(1, MIN(w / 4, h / 8));
        for (i = 0; i < 8; i++) if (cp >> i & 1) {
            x = (2 * px[i] + 1) * w / 4 - d / 2;
            y = (2 * py[i] + 1) * h / 8 - d / 2;
            box(x, y, x + MAX(d, 2 - (d > 1)), y + MAX(d, 2 - (d > 1)), 255);
        }
        return true;
    }
    if (cp >= 0x1fb00 && cp <= 0x1fb3b) {          /* bloki 2x3 */
        i = cp - 0x1fb00 + 1;
        i += (i >= 21) + (i >= 41);
        for (x = 0; x < 6; x++) if (i >> x & 1)
            box(x & 1 ? w / 2 : 0, x / 2 * h / 3, x & 1 ? w : w / 2, (x / 2 + 1) * h / 3, 255);
        return true;
    }
    if (cp >= 0x23ba && cp <= 0x23bd) {            /* linie poziome z zestawu DEC */
        static const u8 pos[] = { 1, 3, 7, 9 };
        y = h * pos[cp - 0x23ba] / 10;
        box(0, y, w, y + t, 255);
        return true;
    }
    if (cp >= 0xe0b0 && cp <= 0xe0b3) {            /* trójkąty z powerline */
        for (y = 0; y < h; y++) {
            float e = w * (1 - fabsf(2 * (y + 0.5f) / h - 1));
            for (x = 0; x < w; x++) {
                int ax = cp & 2 ? w - 1 - x : x;
                bm[y * w + x] = cp & 1 ? near_line(fabsf(ax + 0.5f - e), t)
                                       : (int)(CLAMP(e - ax, 0.f, 1.f) * 255);
            }
        }
        return true;
    }
    return false;
}

/* --------------------------------------------------- wybór pisma */

static bool exists(const char *dir, const char *name, char **out)
{
    char p[512];

    if (!name) return false;
    snprintf(p, sizeof p, "%s%s%s", dir, *dir ? "/" : "", name);
    if (access(p, R_OK)) return false;
    free(*out);
    *out = strdup(p);
    return true;
}

/* Pyta fontconfig w osobnym procesie; wynik to ścieżka i numer w pliku. */
static bool ask_fc(const char *pattern, Face *f)
{
    char out[600], *tab;
    const char *argv[] = { "fc-match", "-f", "%{file}\t%{index}", pattern, NULL };

    if (!run_read(argv, out, sizeof out) || !(tab = strchr(out, '\t'))) return false;
    *tab = 0;
    memset(f, 0, sizeof *f);
    f->path = strdup(out);
    f->index = atoi(tab + 1) & 0xffff;
    if (face_parse(f)) return true;
    face_unmap(f);
    free(f->path);
    f->path = NULL;
    return false;
}

static void find_faces(const char *name)
{
    static const char *const style[] = { "", ":bold", ":italic", ":bold:italic" };
    static const char *const suf[][4] = {
        { "-Regular", "-Bold", "-Italic", "-BoldItalic" },
        { "-Regular", "-Bold", "-Oblique", "-BoldOblique" },
        { "-R", "-B", "-RI", "-BI" },
        { "", "-Bold", "-Italic", "-BoldItalic" },
        { "", "-Bold", "-Oblique", "-BoldOblique" },
    };
    char pat[300];
    size_t i, k;
    int s;

    if (name && strchr(name, '/')) {   /* ścieżka: odmiany szukamy obok */
        const char *dot = strrchr(name, '.');
        size_t n = dot ? (size_t)(dot - name) : strlen(name);
        face[0].path = strdup(name);
        for (i = 0; i < LEN(suf) && !(face[1].path && face[2].path); i++) {
            k = strlen(suf[i][0]);
            if (n < k || memcmp(name + n - k, suf[i][0], k)) continue;
            for (s = 1; s < 4; s++) {
                if (face[s].path) continue;
                snprintf(pat, sizeof pat, "%.*s%s%s", (int)(n - k), name, suf[i][s], dot ? dot : "");
                exists("", pat, &face[s].path);
            }
        }
        return;
    }
    if (!name) {
        for (i = 0; i < LEN(font_files); i++)
            for (k = 0; k < LEN(font_dirs); k++)
                if (exists(font_dirs[k], font_files[i][0], &face[0].path)) {
                    for (s = 1; s < 4; s++) exists(font_dirs[k], font_files[i][s], &face[s].path);
                    return;
                }
    }
    for (s = 0; s < 4; s++) {
        snprintf(pat, sizeof pat, "%s%s", name ? name : "monospace", style[s]);
        if (!ask_fc(pat, &face[s]) && !s) return;
        if (s && face[s].path && !strcmp(face[s].path, face[0].path)) {
            face_unmap(&face[s]);      /* ta rodzina nie ma takiej odmiany */
            memset(&face[s], 0, sizeof face[s]);
        }
    }
}

void font_open(const char *name, float px, int *w, int *h)
{
    Face *f = &face[0];
    u32 g;
    int adv;
    float xh, top, bottom;

    if (!f->path) find_faces(name);
    if (!face_parse(f))
        die("nie mogę wczytać pisma %s; wskaż plik .ttf opcją -f", f->path ? f->path : name ? name : "");
    size = px;
    scale = px / f->upem;
    adv = advance(f, glyph_id(f, 'M'));
    *w = MAX(2, (int)(adv * scale + 0.5f));
    sx = adv ? *w / (float)adv : scale;
    /* wysokość litery x dopasowana do pełnych pikseli daje ostry tekst */
    sy = scale;
    if ((g = outline_at(f, glyph_id(f, 'x'))) && (xh = s16(f, g + 8) * scale) > 1) {
        float k = floorf(xh + 0.5f) / xh;
        if (k > 0.85f && k < 1.15f) sy = scale * k;
    }
    /* kropka nad Ż i ogonek Ę mają się zmieścić także wtedy, gdy pismo podaje
     * mniejszą wysokość wiersza (np. Consolas) */
    top = f->asc * scale;
    bottom = -f->desc * scale;
    if ((g = outline_at(f, glyph_id(f, 0x17b)))) top = MAX(top, s16(f, g + 8) * sy - 0.25f);
    if ((g = outline_at(f, glyph_id(f, 0x118)))) bottom = MAX(bottom, -s16(f, g + 4) * sy - 0.25f);
    cbase = (int)ceilf(top - 0.01f);
    *h = MAX(4, cbase + (int)ceilf(bottom - 0.01f));
}

/* Pismo zastępcze zawierające dany znak. */
static Face *fallback(u32 cp)
{
    static int asked;
    char pat[64], out[4096], *p, *next;
    const char *argv[] = { "fc-list", "-f", "%{file}\t%{index}\n", pat, NULL };
    u32 bl = cp >> 8;

    for (int i = 0; i < nextra; i++)
        if (face_parse(&extra[i]) && glyph_id(&extra[i], cp)) return &extra[i];
    if (nofont[bl >> 3] >> (bl & 7) & 1 || asked > 200) return NULL;
    asked++;
    snprintf(pat, sizeof pat, ":charset=%x:fontformat=TrueType", cp);
    if (run_read(argv, out, sizeof out)) {
        for (p = out; (next = strchr(p, '\n')); p = next + 1) {
            char *tab = strchr(p, '\t');
            Face f = { 0 };
            *next = 0;
            if (!tab || tab > next) continue;
            *tab = 0;
            f.path = strdup(p);
            f.index = atoi(tab + 1) & 0xffff;
            if (face_parse(&f) && glyph_id(&f, cp) && outline_at(&f, glyph_id(&f, cp))) {
                extra = xrealloc(extra, (nextra + 1) * sizeof *extra);
                extra[nextra] = f;
                return &extra[nextra++];
            }
            face_unmap(&f);
            free(f.path);
        }
    }
    nofont[bl >> 3] |= 1 << (bl & 7);
    return NULL;
}

/* Rasteryzuje znak do bitmapy; g->px jest ważne do następnego wywołania. */
bool font_glyph(u32 cp, int style, int cells, Glyph *g)
{
    static size_t cap;
    int w = cells * cw, ov = cw / 2, x, y, x0, x1, y0, y1;
    size_t need;
    Face *f = &face[style];
    bool bold = false, slant = false;
    u32 id = 0;
    Mat m;

    rw = w + 2 * ov + 2;
    rh = ch;
    need = (size_t)rw * rh + 4;
    if (need > cap) {
        cap = need;
        acc = xrealloc(acc, cap * sizeof *acc);
        bm = xrealloc(bm, cap);
    }
    g->px = bm;
    if ((cp >= 0x23ba && cp <= 0x23bd) || (cp >= 0x2500 && cp <= 0x259f) || (cp >= 0x2800 && cp <= 0x28ff) ||
        (cp >= 0xe0b0 && cp <= 0xe0b3) || (cp >= 0x1fb00 && cp <= 0x1fb3b)) {
        rw = w;
        memset(bm, 0, (size_t)rw * rh);
        if (builtin(cp)) {
            g->x = g->y = 0;
            g->w = rw;
            g->h = rh;
            return true;
        }
    }
    if (!f->path || !face_parse(f) || !(id = glyph_id(f, cp))) {
        /* brak odmiany albo znaku w odmianie: pogrub i pochyl zwykłe pismo */
        f = &face[0];
        bold = style & 1;
        slant = style & 2;
        if (!face_parse(f) || !(id = glyph_id(f, cp))) f = fallback(cp);
        if (f) id = glyph_id(f, cp);
    }
    memset(acc, 0, need * sizeof *acc);
    if (!f) {                          /* nie ma takiego znaku: pusta ramka */
        rw = w;
        memset(bm, 0, (size_t)rw * rh);
        box(1, rh / 6, rw - 1, cbase, 255);
        box(2, rh / 6 + 1, rw - 2, cbase - 1, 0);
        g->x = g->y = 0;
        g->w = rw;
        g->h = rh;
        return true;
    }
    if (f >= face && f < face + 4) {
        int adv = advance(f, id);
        float s = f == &face[0] ? 1 : (float)face[0].upem / f->upem;
        m = (Mat){ sx * s, 0, 0, -sy * s, ov + (w - adv * sx * s) / 2, cbase };
        if (adv * sx * s > w * 1.3f) { m.a = (float)w / adv; m.e = ov; }
    } else {                           /* zastępcze: zmieść w komórce i wyśrodkuj */
        float s = size / f->upem, a = advance(f, id) * s;
        if (a > w) { s *= w / a; a = w; }
        m = (Mat){ s, 0, 0, -s, ov + (w - a) / 2, cbase };
    }
    if (slant) { m.c = 0.2f * m.a; m.e -= 0.2f * m.a * f->upem * 0.25f; }
    outline(f, id, m, 0);

    x0 = rw; y0 = rh; x1 = y1 = -1;    /* suma narastająca i obszar z tuszem */
    for (y = 0; y < rh; y++) {
        float s = 0;
        u8 *r = bm + y * rw;
        for (x = 0; x < rw; x++) {
            s += acc[y * rw + x];
            r[x] = (u8)(MIN(fabsf(s), 1.f) * 255 + 0.5f);
        }
        if (bold)
            for (x = rw - 1; x > 0; x--) r[x] = MIN(255, r[x] + r[x - 1] * 3 / 4);
        for (x = 0; x < rw; x++) if (r[x] > 2) {
            x0 = MIN(x0, x); x1 = MAX(x1, x);
            y0 = MIN(y0, y); y1 = y;
        }
    }
    if (x1 < 0) { g->w = g->h = 0; return true; }
    g->w = x1 - x0 + 1;
    g->h = y1 - y0 + 1;
    g->x = x0 - ov;
    g->y = y0;
    for (y = 0; y < g->h; y++) memmove(bm + y * g->w, bm + (y + y0) * rw + x0, g->w);
    return true;
}

void font_idle(void)
{
    for (int i = 0; i < 4; i++) face_unmap(&face[i]);
    for (int i = 0; i < nextra; i++) face_unmap(&extra[i]);
}
