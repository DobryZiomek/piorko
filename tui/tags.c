/* SPDX-License-Identifier: GPL-3.0-only */
#include "tags.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "tui.h"

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]; }
static uint32_t safe32(const uint8_t *p) { return p[0] << 21 | p[1] << 14 | p[2] << 7 | p[3]; }

static bool is_utf8(const uint8_t *p, const uint8_t *e)
{
    while (p < e) if (utf8_next(&p, e) == 0xfffd) return false;
    return true;
}

/* Bajty 0x80-0xff z kodowania „ISO-8859-1”. Stare polskie pliki mają tam
 * w rzeczywistości CP1250, co zdradzają znaki niespotykane w tytułach. */
static uint32_t byte_char(uint8_t c, bool polish)
{
    static const uint8_t from[] = "\xb9\xe6\xea\xb3\xf1\xf3\x9c\x9f\xbf\xa5\xc6\xca\xa3\xd1\xd3\x8c\x8f\xaf";
    static const uint16_t to[] = { 0x105, 0x107, 0x119, 0x142, 0x144, 0xf3, 0x15b, 0x17a, 0x17c,
        0x104, 0x106, 0x118, 0x141, 0x143, 0xd3, 0x15a, 0x179, 0x17b };
    const uint8_t *p = polish && c > 0x7f ? memchr(from, c, LEN(to)) : NULL;

    return p ? to[p - from] : c;
}

/* enc: 0 bajty, 1 UTF-16 z BOM, 2 UTF-16BE, 3 UTF-8 */
static void put_text(char *out, size_t size, const uint8_t *s, size_t n, int enc)
{
    const uint8_t *e = s + n;
    bool big = enc == 2, polish = false;
    size_t k = 0;

    if (out[0]) return;
    if (enc == 0 && is_utf8(s, e)) enc = 3;
    if (enc == 0) for (size_t i = 0; i < n; i++) polish |= s[i] && strchr("\xb9\xb3\x9c\x9f\xa5\xa3\x8c\x8f\xaf", s[i]) != NULL;
    if (enc == 1 && n >= 2) { big = s[0] == 0xfe; s += 2; }
    while (s < e) {
        uint32_t c;
        uint8_t b[4];
        int len;
        if (enc == 0) c = byte_char(*s++, polish);
        else if (enc == 3) c = utf8_next(&s, e);
        else {
            if (e - s < 2) break;
            c = big ? s[0] << 8 | s[1] : s[1] << 8 | s[0];
            s += 2;
            if (c >= 0xd800 && c < 0xdc00 && e - s >= 2) {
                uint32_t d = big ? s[0] << 8 | s[1] : s[1] << 8 | s[0];
                c = 0x10000 + ((c - 0xd800) << 10) + (d & 0x3ff);
                s += 2;
            }
        }
        if (!c) { if (!k) continue; c = '/'; if (s >= e) break; }     /* kilka wartości */
        len = utf8_put(c, b);
        if (k + len >= size) break;
        memcpy(out + k, b, len);
        k += len;
    }
    while (k && (out[k - 1] == ' ' || out[k - 1] == '/')) k--;
    out[k] = 0;
}

static void id3(FILE *f, Tags *t)
{
    uint8_t h[10], b[1024];
    long at = 10, end;
    int ver;

    if (fseek(f, 0, SEEK_SET) || fread(h, 1, 10, f) != 10) return;
    ver = h[3];
    end = 10 + (long)safe32(h + 6);
    if (h[5] & 0x40 && fread(b, 1, 4, f) == 4) at += ver >= 4 ? safe32(b) : be32(b) + 4;
    while (at + 10 < end && !fseek(f, at, SEEK_SET)) {
        int head = ver == 2 ? 6 : 10;
        char *dst = NULL;
        size_t size, n;
        if (fread(h, 1, head, f) != (size_t)head || !h[0]) return;
        size = ver == 2 ? (size_t)h[3] << 16 | h[4] << 8 | h[5] : ver == 3 ? be32(h + 4) : safe32(h + 4);
        if (!memcmp(h, ver == 2 ? "TT2" : "TIT2", ver == 2 ? 3 : 4)) dst = t->title;
        else if (!memcmp(h, ver == 2 ? "TP1" : "TPE1", ver == 2 ? 3 : 4)) dst = t->artist;
        else if (!memcmp(h, ver == 2 ? "TAL" : "TALB", ver == 2 ? 3 : 4)) dst = t->album;
        if (dst && size > 1) {
            n = fread(b, 1, MIN(size, sizeof b), f);
            if (n > 1 && b[0] < 4)
                put_text(dst, dst == t->title ? sizeof t->title : sizeof t->artist, b + 1, n - 1, b[0]);
        }
        at += head + (long)size;
    }
}

/* Stary znacznik: 128 bajtów na końcu pliku. */
static void id3v1(FILE *f, Tags *t)
{
    uint8_t b[128];

    if (fseek(f, -128, SEEK_END) || fread(b, 1, 128, f) != 128 || memcmp(b, "TAG", 3)) return;
    put_text(t->title, sizeof t->title, b + 3, strnlen((char *)b + 3, 30), 0);
    put_text(t->artist, sizeof t->artist, b + 33, strnlen((char *)b + 33, 30), 0);
    put_text(t->album, sizeof t->album, b + 63, strnlen((char *)b + 63, 30), 0);
}

/* Komentarze Vorbis: wspólne dla FLAC, Ogg Vorbis i Opus. */
static void vorbis(const uint8_t *p, size_t n, Tags *t)
{
    const uint8_t *e = p + n;
    uint32_t k, count;

    if (n < 8 || (k = le32(p)) > n - 8) return;
    p += 4 + k;
    count = le32(p);
    p += 4;
    while (count-- && e - p >= 4) {
        k = le32(p);
        p += 4;
        if (k > (size_t)(e - p)) return;
        if (k > 6 && !strncasecmp((char *)p, "title=", 6)) put_text(t->title, sizeof t->title, p + 6, k - 6, 3);
        if (k > 7 && !strncasecmp((char *)p, "artist=", 7)) put_text(t->artist, sizeof t->artist, p + 7, k - 7, 3);
        if (k > 6 && !strncasecmp((char *)p, "album=", 6)) put_text(t->album, sizeof t->album, p + 6, k - 6, 3);
        p += k;
    }
}

static void flac(FILE *f, Tags *t)
{
    uint8_t h[4], *b;
    bool last = false;

    if (fseek(f, 4, SEEK_SET)) return;
    while (!last && fread(h, 1, 4, f) == 4) {
        size_t n = (size_t)h[1] << 16 | h[2] << 8 | h[3];
        last = h[0] & 0x80;
        if ((h[0] & 0x7f) == 4) {
            n = MIN(n, 1 << 16);
            b = xrealloc(NULL, n);
            vorbis(b, fread(b, 1, n, f), t);
            free(b);
            return;
        }
        if (fseek(f, (long)n, SEEK_CUR)) return;
    }
}

static void ogg(FILE *f, Tags *t)
{
    enum { SIZE = 1 << 16 };
    uint8_t *b = xrealloc(NULL, SIZE);
    size_t n, at = 0, k = 0;

    rewind(f);
    n = fread(b, 1, SIZE, f);
    while (at + 27 < n && !memcmp(b + at, "OggS", 4)) {       /* sklejamy zawartość stron */
        size_t seg = b[at + 26], body = 0, have;
        if (at + 27 + seg > n) break;
        for (size_t i = 0; i < seg; i++) body += b[at + 27 + i];
        at += 27 + seg;
        have = MIN(body, n - at);
        memmove(b + k, b + at, have);
        k += have;
        at += body;
    }
    for (size_t i = 0; i + 16 < k; i++) {
        if (!memcmp(b + i, "OpusTags", 8)) { vorbis(b + i + 8, k - i - 8, t); break; }
        if (!memcmp(b + i, "\003vorbis", 7)) { vorbis(b + i + 7, k - i - 7, t); break; }
    }
    free(b);
}

static void mp4(FILE *f, Tags *t, off_t at, off_t end, int depth)
{
    uint8_t h[16], b[1024];

    while (at + 8 <= end && !fseeko(f, at, SEEK_SET) && fread(h, 1, 8, f) == 8) {
        uint64_t size = be32(h);
        int head = 8;
        char *dst = NULL;
        if (size == 1) {
            if (fread(h + 8, 1, 8, f) != 8) return;
            size = (uint64_t)be32(h + 8) << 32 | be32(h + 12);
            head = 16;
        } else if (!size) size = end - at;
        if (size < (uint64_t)head || size > (uint64_t)(end - at)) return;
        if (depth < 5 && (!memcmp(h + 4, "moov", 4) || !memcmp(h + 4, "udta", 4) || !memcmp(h + 4, "ilst", 4)))
            mp4(f, t, at + head, at + size, depth + 1);
        else if (depth < 5 && !memcmp(h + 4, "meta", 4)) mp4(f, t, at + head + 4, at + size, depth + 1);
        else if (!memcmp(h + 4, "\251nam", 4)) dst = t->title;
        else if (!memcmp(h + 4, "\251ART", 4)) dst = t->artist;
        else if (!memcmp(h + 4, "\251alb", 4)) dst = t->album;
        if (dst && !fseeko(f, at + head, SEEK_SET)) {
            size_t n = fread(b, 1, MIN(size - head, sizeof b), f);
            if (n > 16) n = MIN(n, be32(b));
            if (n > 16 && !memcmp(b + 4, "data", 4))
                put_text(dst, dst == t->title ? sizeof t->title : sizeof t->artist, b + 16, n - 16, 3);
        }
        at += size;
    }
}

void read_tags(const char *path, Tags *t)
{
    FILE *f = fopen(path, "rb");
    uint8_t h[12];

    memset(t, 0, sizeof *t);
    if (!f) return;
    if (fread(h, 1, 12, f) == 12) {
        if (!memcmp(h, "ID3", 3)) id3(f, t);
        else if (!memcmp(h, "fLaC", 4)) flac(f, t);
        else if (!memcmp(h, "OggS", 4)) ogg(f, t);
        else if (!memcmp(h + 4, "ftyp", 4) && !fseeko(f, 0, SEEK_END)) mp4(f, t, 0, ftello(f), 0);
        if ((!t->title[0] || !t->artist[0] || !t->album[0]) && has_ext(path, "mp3")) id3v1(f, t);
    }
    fclose(f);
}
