/* SPDX-License-Identifier: GPL-3.0-only */
#include "uni.h"

#include <string.h>

#include "unitab.h"                    /* tablice z narzedzia/gen-tablice.py */

#define LEN(a) ((int)(sizeof(a) / sizeof *(a)))

int cp_width(uint32_t cp)
{
    static uint32_t lo = 1, hi = 0;    /* ostatnio trafiony przedział */
    static int w;
    int a = 0, b = LEN(uni_width) - 1;

    if (cp < 0x300) return 1;
    if (cp >= lo && cp <= hi) return w;
    while (a < b) {                    /* ostatni wpis zaczynający się <= cp */
        int m = (a + b + 1) / 2;
        if (uni_width[m] >> 2 <= cp) a = m; else b = m - 1;
    }
    lo = uni_width[a] >> 2;
    hi = a + 1 < LEN(uni_width) ? (uni_width[a + 1] >> 2) - 1 : 0x10ffff;
    return w = uni_width[a] & 3;
}

uint32_t cp_compose(uint32_t base, uint32_t mark)
{
    uint32_t key = base << 16 | mark;
    int a = 0, b = LEN(uni_comp) - 1;

    if (base > 0xffff || mark > 0xffff) return 0;
    while (a <= b) {
        int m = (a + b) / 2;
        uint32_t k = (uint32_t)uni_comp[m][0] << 16 | uni_comp[m][1];
        if (k == key) return uni_comp[m][2];
        if (k < key) a = m + 1; else b = m - 1;
    }
    return 0;
}

static uint32_t strip(uint32_t c)
{
    switch (c) {                       /* przekreślone litery nie mają rozkładu */
    case 0x141: case 0x142: return 'l';
    case 0x110: case 0x111: return 'd';
    case 0xd8: case 0xf8: return 'o';
    }
    for (int i = 0; i < LEN(uni_comp); i++) if (uni_comp[i][2] == c) return cp_fold(uni_comp[i][0]);
    if ((c >= 0x391 && c <= 0x3a9) || (c >= 0x410 && c < 0x430) || (c >= 0xc0 && c < 0xdf && c != 0xd7)) return c + 32;
    return c >= 0x400 && c < 0x410 ? c + 80 : c;
}

uint32_t cp_fold(uint32_t c)
{
    static uint16_t tab[0x250];

    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c < 0x250) return tab[c] ? tab[c] : (tab[c] = strip(c));
    return (c >= 0x370 && c < 0x530) || (c >= 0x1e00 && c < 0x2000) ? strip(c) : c;
}

int utf8_put(uint32_t c, uint8_t *o)
{
    if (c < 0x80) { o[0] = c; return 1; }
    if (c < 0x800) { o[0] = 0xc0 | c >> 6; o[1] = 0x80 | (c & 63); return 2; }
    if (c < 0x10000) {
        o[0] = 0xe0 | c >> 12; o[1] = 0x80 | (c >> 6 & 63); o[2] = 0x80 | (c & 63);
        return 3;
    }
    o[0] = 0xf0 | c >> 18; o[1] = 0x80 | (c >> 12 & 63);
    o[2] = 0x80 | (c >> 6 & 63); o[3] = 0x80 | (c & 63);
    return 4;
}

uint32_t utf8_next(const uint8_t **s, const uint8_t *e)
{
    static const uint32_t min[] = { 0, 0, 0x80, 0x800, 0x10000 };
    const uint8_t *p = *s;
    uint32_t c = *p;
    int n = c < 0x80 ? 1 : c >= 0xc2 && c <= 0xdf ? 2 : (c & 0xf0) == 0xe0 ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;

    *s = p + 1;
    if (n == 1) return c;
    if (!n || e - p < n) return 0xfffd;
    c &= 0x7f >> n;
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xc0) != 0x80) return 0xfffd;
        c = c << 6 | (p[i] & 63);
    }
    if (c < min[n] || c > 0x10ffff || c - 0xd800 < 0x800) return 0xfffd;
    *s = p + n;
    return c;
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t b64_encode(const uint8_t *s, size_t n, char *o)
{
    char *p = o;

    for (; n >= 3; n -= 3, s += 3) {
        uint32_t v = s[0] << 16 | s[1] << 8 | s[2];
        *p++ = b64[v >> 18]; *p++ = b64[v >> 12 & 63]; *p++ = b64[v >> 6 & 63]; *p++ = b64[v & 63];
    }
    if (n) {
        uint32_t v = s[0] << 16 | (n > 1 ? s[1] << 8 : 0);
        *p++ = b64[v >> 18]; *p++ = b64[v >> 12 & 63]; *p++ = n > 1 ? b64[v >> 6 & 63] : '='; *p++ = '=';
    }
    return p - o;
}

/* Wynik jest zawsze krótszy od danych, więc out może wskazywać na s. */
size_t b64_decode(const uint8_t *s, size_t n, uint8_t *out)
{
    static signed char t[256];
    uint32_t acc = 0;
    int bits = 0;
    size_t k = 0;

    if (!t['B']) {
        memset(t, -1, sizeof t);
        for (int i = 0; i < 64; i++) t[(uint8_t)b64[i]] = i;
        t['-'] = 62;
        t['_'] = 63;
    }
    while (n >= 4) {                   /* pełne czwórki bez sprawdzania reszty */
        int a = t[s[0]], b = t[s[1]], c = t[s[2]], d = t[s[3]];
        if ((a | b | c | d) < 0) break;
        acc = a << 18 | b << 12 | c << 6 | d;
        out[k] = acc >> 16; out[k + 1] = acc >> 8; out[k + 2] = acc;
        k += 3; s += 4; n -= 4;
    }
    for (acc = 0; n; n--, s++) {
        int v = t[*s];
        if (v < 0) { if (*s == '=') { acc = 0; bits = 0; } continue; }
        acc = acc << 6 | v;
        if ((bits += 6) >= 8) { bits -= 8; out[k++] = acc >> bits; }
    }
    return k;
}
