/* SPDX-License-Identifier: GPL-3.0-only */
/* Klient X11 mówiący protokołem wprost przez gniazdo, bez Xlib i XCB.
 * Potrzebne są tylko rozszerzenia RENDER (tekst i obrazy), XKEYBOARD (układ
 * klawiatury) i - jeśli jest - MIT-SHM (szybkie przesyłanie obrazów). */
#include "piorko.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../config.h"
#include "keysym.h"

XConn X = { .fd = -1 };

enum {                                 /* kody żądań protokołu podstawowego */
    CreateWindow = 1, ChangeWindowAttributes = 2, MapWindow = 8, InternAtom = 16,
    ChangeProperty = 18, DeleteProperty = 19, GetProperty = 20,
    SetSelectionOwner = 22, ConvertSelection = 24, SendEvent = 25,
    GetInputFocus = 43, OpenFont = 45, CloseFont = 46, CreatePixmap = 53,
    FreePixmap = 54, CreateGC = 55, PutImage = 72, CreateGlyphCursor = 94,
    QueryExtension = 98, GetKeyboardMapping = 101, Bell = 104,
};

enum { XA_PRIMARY = 1, XA_ATOM = 4, XA_CARDINAL = 6, XA_STRING = 31,
       XA_WM_HINTS = 35, XA_WM_NAME = 39, XA_WM_NORMAL_HINTS = 40,
       XA_WM_SIZE_HINTS = 41, XA_WM_CLASS = 67 };

enum { WM_PROTOCOLS, WM_DELETE_WINDOW, UTF8_STRING, CLIPBOARD, TARGETS, INCR,
       NET_WM_NAME, NET_WM_PID, NET_WM_PING, TEXT_UTF8, SELPROP, NATOMS };
static const char *const atom_names[NATOMS] = {
    "WM_PROTOCOLS", "WM_DELETE_WINDOW", "UTF8_STRING", "CLIPBOARD", "TARGETS",
    "INCR", "_NET_WM_NAME", "_NET_WM_PID", "_NET_WM_PING",
    "text/plain;charset=utf-8", "PIORKO_SELECTION",
};
static u32 A[NATOMS];

enum { K_EXT, K_ATOM, K_FORMATS, K_IGNORE, K_XKBMAP, K_COREMAP, K_FRAME, K_SYNC, K_PROP };

static u8 obuf[1 << 15];               /* żądania czekające na wysłanie */
static u32 on;
static u8 ibuf[4096];                  /* dane z serwera */
static u32 ibeg, iend;
static u8 *rbuf;                       /* odpowiedź dłuższa niż 32 bajty */
static u8 evq[256][32];                /* zdarzenia odebrane podczas czekania */
static u32 evh, evt;
static struct { u16 seq; u8 kind, arg; } pend[64];
static u32 ph, pt;

static u32 ridbase, ridmask, ridnext, freed[64], nfreed;
static u32 maxreq, pxmask[3], etime, gc32, evmask, setup_n;
static u8 *setup;
static u8 minkc, xkb, swapped;
static int screen;
static bool resized, shm_err;
static char title_now[256];
static i64 last_bell;

/* ------------------------------------------------------------ gniazdo */

static void put_all(const u8 *p, size_t n)
{
    while (n) {
        ssize_t k = write(X.fd, p, n);
        if (k < 0) {
            struct pollfd f = { X.fd, POLLOUT, 0 };
            if (errno == EAGAIN) poll(&f, 1, -1);
            else if (errno != EINTR) exit(1);     /* serwer X zniknął */
            continue;
        }
        p += k;
        n -= k;
    }
}

void x_flush(void)
{
    if (on) put_all(obuf, on);
    on = 0;
}

/* Nagłówek żądania o długości `total` słów, z czego `here` od razu w buforze. */
u8 *x_req_long(u8 op, u8 data, u32 total, u32 here)
{
    u8 *p;

    if (on + here * 4 > sizeof obuf) x_flush();
    p = obuf + on;
    on += here * 4;
    p[0] = op;
    p[1] = data;
    w16(p + 2, total);
    X.seq++;
    return p;
}

u8 *x_req(u8 op, u8 data, u32 words) { return x_req_long(op, data, words, words); }

/* Dalszy ciąg żądania, uzupełniany zerami do pełnego słowa. */
void x_data(const void *d, size_t n)
{
    const u8 *p = d;
    size_t pad = -n & 3;

    while (n) {
        size_t k = MIN(n, sizeof obuf - on);
        memcpy(obuf + on, p, k);
        on += k;
        p += k;
        n -= k;
        if (on == sizeof obuf) x_flush();
    }
    while (pad--) {
        if (on == sizeof obuf) x_flush();
        obuf[on++] = 0;
    }
}

u32 x_id(void) { return nfreed ? freed[--nfreed] : ridbase | (ridnext++ & ridmask); }

void x_unid(u32 id) { if (nfreed < LEN(freed)) freed[nfreed++] = id; }

static void expect(u8 kind, u8 arg)
{
    pend[pt % LEN(pend)].seq = X.seq;
    pend[pt % LEN(pend)].kind = kind;
    pend[pt++ % LEN(pend)].arg = arg;
}

static bool fill(bool block)
{
    ssize_t k;

    if (ibeg) {
        memmove(ibuf, ibuf + ibeg, iend - ibeg);
        iend -= ibeg;
        ibeg = 0;
    }
    do k = recv(X.fd, ibuf + iend, sizeof ibuf - iend, block ? 0 : MSG_DONTWAIT);
    while (k < 0 && errno == EINTR);
    if (k == 0 || (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) exit(1);
    if (k < 0) return false;
    iend += k;
    return true;
}

/* Następny komunikat serwera; wskaźnik jest ważny do kolejnego wywołania. */
static u8 *packet(bool block)
{
    u8 *p;
    u32 n, have;

    while (iend - ibeg < 32) if (!fill(block)) return NULL;
    p = ibuf + ibeg;
    if (p[0] != 1 || !(n = r32(p + 4) * 4)) { ibeg += 32; return p; }
    n += 32;
    rbuf = xrealloc(rbuf, n);
    have = MIN(n, iend - ibeg);
    memcpy(rbuf, p, have);
    ibeg += have;
    while (have < n) {
        ssize_t k = read(X.fd, rbuf + have, n - have);
        if (k == 0 || (k < 0 && errno != EINTR)) exit(1);
        if (k > 0) have += k;
    }
    return rbuf;
}

static void on_reply(u8 *p);

/* Czeka na wszystkie zaległe odpowiedzi, odkładając zdarzenia na później. */
static void x_wait(void)
{
    u32 until = pt;

    x_flush();
    while ((i64)until - ph > 0) {
        u8 *p = packet(true);
        if (p[0] <= 1) on_reply(p);
        else if (evt - evh < LEN(evq)) memcpy(evq[evt++ % LEN(evq)], p, 32);
    }
}

static void roundtrip(void)
{
    x_req(GetInputFocus, 0, 1);
    expect(K_SYNC, 0);
    x_wait();
}

/* ----------------------------------------------------------- połączenie */

static int dial(const char *name, int *num)
{
    const char *c = strrchr(name, ':'), *dot;
    struct sockaddr_un un = { .sun_family = AF_UNIX };
    struct addrinfo hint = { .ai_socktype = SOCK_STREAM }, *ai, *a;
    char host[256], port[16];
    int fd = -1;

    if (!c) return -1;
    *num = atoi(c + 1);
    if ((dot = strchr(c, '.'))) screen = atoi(dot + 1);
    if (name[0] == '/') {              /* XQuartz podaje ścieżkę gniazda */
        snprintf(un.sun_path, sizeof un.sun_path, "%s", name);
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (!connect(fd, (void *)&un, sizeof un)) return fd;
        close(fd);
        return -1;
    }
    if (c == name || !strncmp(name, "unix:", 5)) {
        int n = snprintf(un.sun_path, sizeof un.sun_path, "/tmp/.X11-unix/X%d", *num);
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (!connect(fd, (void *)&un, sizeof un)) return fd;
#ifdef __linux__
        memmove(un.sun_path + 1, un.sun_path, n);  /* gniazdo abstrakcyjne */
        un.sun_path[0] = 0;
        if (!connect(fd, (void *)&un, offsetof(struct sockaddr_un, sun_path) + 1 + n)) return fd;
#endif
        (void)n;
        close(fd);
        return -1;
    }
    snprintf(host, sizeof host, "%.*s", (int)MIN(c - name, 255), name);
    snprintf(port, sizeof port, "%d", 6000 + *num);
    if (getaddrinfo(host, port, &hint, &ai)) return -1;
    for (a = ai; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd >= 0 && !connect(fd, a->ai_addr, a->ai_addrlen)) break;
        if (fd >= 0) close(fd);
        fd = -1;
    }
    freeaddrinfo(ai);
    return fd;
}

/* Szuka ciasteczka MIT-MAGIC-COOKIE-1 w pliku .Xauthority. */
static int find_cookie(int num, u8 *out)
{
    char path[512], host[256] = "", want[16];
    const char *f = getenv("XAUTHORITY"), *home = getenv("HOME");
    static u8 b[1 << 14];
    int fd, best = 0;
    ssize_t n;

    if (!f) {
        snprintf(path, sizeof path, "%s/.Xauthority", home ? home : "");
        f = path;
    }
    if ((fd = open(f, O_RDONLY | O_CLOEXEC)) < 0) return 0;
    n = read(fd, b, sizeof b);
    close(fd);
    gethostname(host, sizeof host - 1);
    snprintf(want, sizeof want, "%d", num);
    for (u8 *p = b, *e = b + MAX(n, 0); p + 2 <= e;) {
        int fam = p[0] << 8 | p[1], len[4], i, score;
        u8 *s[4];
        p += 2;
        for (i = 0; i < 4; i++) {      /* adres, numer, nazwa, dane */
            if (p + 2 > e) return best ? 16 : 0;
            len[i] = p[0] << 8 | p[1];
            s[i] = p + 2;
            p += 2 + len[i];
            if (p > e) return best ? 16 : 0;
        }
        if (len[2] != 18 || memcmp(s[2], "MIT-MAGIC-COOKIE-1", 18) || len[3] != 16) continue;
        if (len[1] && (len[1] != (int)strlen(want) || memcmp(s[1], want, len[1]))) continue;
        score = fam == 256 && len[0] == (int)strlen(host) && !memcmp(s[0], host, len[0])
                ? 3 : fam == 65535 ? 2 : 1;
        if (score > best) { best = score; memcpy(out, s[3], 16); }
    }
    return best ? 16 : 0;
}

/* Wysyła prośbę o połączenie; odpowiedź odbiera dopiero x_window(), żeby
 * w międzyczasie dało się wczytać pismo. */
void x_connect(void)
{
    const char *name = getenv("DISPLAY");
    const u16 one = 1;
    u8 b[64] = { 0 };
    int num = 0, n = 12;

    if (!name || !*name) die("brak zmiennej DISPLAY (potrzebny jest serwer X11)");
    if ((X.fd = dial(name, &num)) < 0) die("nie można połączyć się z serwerem X %s", name);
    fcntl(X.fd, F_SETFD, FD_CLOEXEC);
    b[0] = *(const u8 *)&one ? 'l' : 'B';
    w16(b + 2, 11);
    if (find_cookie(num, b + 32)) {
        w16(b + 6, 18);
        w16(b + 8, 16);
        memcpy(b + 12, "MIT-MAGIC-COOKIE-1", 18);
        n = 48;
    }
    put_all(b, n);
}

static void read_all(u8 *p, size_t n)
{
    while (n) {
        ssize_t k = read(X.fd, p, n);
        if (k == 0 || (k < 0 && errno != EINTR)) die("serwer X zerwał połączenie");
        if (k > 0) { p += k; n -= k; }
    }
}

static u32 pixel(u32 rgb)
{
    u32 px = 0;

    for (int i = 0; i < 3; i++) {
        u32 m = pxmask[i], v = rgb >> (16 - 8 * i) & 255;
        if (!m) continue;
        px |= (u32)((u64)v * (m >> __builtin_ctz(m)) / 255) << __builtin_ctz(m);
    }
    return px;
}

static void change_prop(u32 win, u32 prop, u32 type, int fmt, const void *d, size_t n, int mode)
{
    size_t bytes = n * fmt / 8;
    u8 *p = x_req_long(ChangeProperty, mode, 6 + (bytes + 3) / 4, 6);

    w32(p + 4, win);
    w32(p + 8, prop);
    w32(p + 12, type);
    p[16] = fmt;
    w32(p + 20, n);
    x_data(d, bytes);
}

static void size_hints(void)
{
    u32 h[18] = { 1 << 4 | 1 << 6 | 1 << 8 };      /* PMinSize PResizeInc PBaseSize */

    h[5] = cw + 2 * BORDER;
    h[6] = ch + 2 * BORDER;
    h[9] = cw;
    h[10] = ch;
    h[15] = 2 * BORDER;
    h[16] = 2 * BORDER;
    change_prop(X.win, XA_WM_NORMAL_HINTS, XA_WM_SIZE_HINTS, 32, h, 18, 0);
}

static void wm_hints(bool urgent)
{
    u32 h[9] = { 1 | (urgent ? 256 : 0), 1 };

    change_prop(X.win, XA_WM_HINTS, XA_WM_HINTS, 32, h, 9, 0);
}

static void query_ext(const char *name, u8 which)
{
    u32 n = strlen(name);
    u8 *p = x_req_long(QueryExtension, 0, 2 + (n + 3) / 4, 2);

    w16(p + 4, n);
    x_data(name, n);
    expect(K_EXT, which);
}

/* Otwiera okno. Po powrocie X.win jest znane, więc można uruchomić powłokę,
 * a odpowiedzi serwera odebrać później w x_finish(). */
void x_window(const char *cls, const char *title)
{
    u8 b[8], *s, *p, *v;
    u32 n, i, cur, font, attr[5];

    read_all(b, 8);
    setup_n = r16(b + 6) * 4;
    s = setup = xrealloc(NULL, setup_n + 1);
    read_all(s, setup_n);
    if (b[0] != 1) {
        s[b[1] < setup_n ? b[1] : setup_n] = 0;
        die("serwer X odmówił połączenia: %s", (char *)s);
    }
    ridbase = r32(s + 4);
    ridmask = r32(s + 8);
    maxreq = r16(s + 18);
    swapped = s[22] != (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__);
    minkc = s[26];
    p = s + 32 + ((r16(s + 16) + 3) & ~3) + s[21] * 8;
    for (n = 0;; n++) {                /* wybrany ekran i jego wizual */
        u8 *d = p + 40;
        bool mine = (int)n == screen || n + 1 == s[20];
        if (mine) {
            X.root = r32(p);
            X.visual = r32(p + 32);
            X.depth = p[38];
        }
        for (i = 0; i < p[39]; i++) {
            u32 nv = r16(d + 2), k;
            for (k = 0, v = d + 8; k < nv; k++, v += 24)
                if (mine && r32(v) == X.visual)
                    for (int j = 0; j < 3; j++) pxmask[j] = r32(v + 8 + 4 * j);
            d += 8 + nv * 24;
        }
        if (mine) break;
        p = d;
    }
    free(setup);

    query_ext("RENDER", 0);
    query_ext("XKEYBOARD", 1);
    query_ext("MIT-SHM", 2);
    for (i = 0; i < NATOMS; i++) {
        n = strlen(atom_names[i]);
        p = x_req_long(InternAtom, 0, 2 + (n + 3) / 4, 2);
        w16(p + 4, n);
        x_data(atom_names[i], n);
        expect(K_ATOM, i);
    }

    /* kursor myszy z podstawowego pisma "cursor" */
    font = x_id();
    p = x_req_long(OpenFont, 0, 5, 3);
    w32(p + 4, font);
    w16(p + 8, 6);
    x_data("cursor", 6);
    cur = x_id();
    p = x_req(CreateGlyphCursor, 0, 8);
    w32(p + 4, cur);
    w32(p + 8, font);
    w32(p + 12, font);
    w16(p + 16, 152);                  /* XC_xterm */
    w16(p + 18, 153);
    for (i = 0; i < 3; i++) { w16(p + 20 + 2 * i, 0xffff); w16(p + 26 + 2 * i, 0); }
    w32(x_req(CloseFont, 0, 2) + 4, font);

    X.w = T.cols * cw + 2 * BORDER;
    X.h = T.rows * ch + 2 * BORDER;
    X.win = x_id();
    evmask = 0x1 | 0x4 | 0x8 | 0x2000 | 0x8000 | 0x10000 | 0x20000 | 0x200000 | 0x400000;
    attr[0] = pixel(T.defbg);          /* tło, żeby okno nie mignęło */
    attr[1] = 0;                       /* kolor ramki */
    attr[2] = 1;                       /* przy zmianie rozmiaru trzymaj lewy górny róg */
    attr[3] = evmask;
    attr[4] = cur;
    p = x_req(CreateWindow, 0, 8 + 5);
    w32(p + 4, X.win);
    w32(p + 8, X.root);
    w32(p + 12, 0);
    w16(p + 16, X.w);
    w16(p + 18, X.h);
    w16(p + 20, 0);
    w16(p + 22, 1);
    w32(p + 24, 0);
    w32(p + 28, 0x2 | 0x8 | 0x10 | 0x800 | 0x4000);
    memcpy(p + 32, attr, sizeof attr);

    X.gc = x_id();
    p = x_req(CreateGC, 0, 5);
    w32(p + 4, X.gc);
    w32(p + 8, X.win);
    w32(p + 12, 0x10000);              /* bez zdarzeń GraphicsExposure */
    w32(p + 16, 0);

    {
        char c[256];
        n = snprintf(c, sizeof c / 2, "%s", cls);
        n = MIN(n, sizeof c / 2 - 1) + 1;
        memcpy(c + n, "piorko", 7);
        change_prop(X.win, XA_WM_CLASS, XA_STRING, 8, c, n + 7, 0);
    }
    size_hints();
    wm_hints(false);
    snprintf(title_now, sizeof title_now, "%s", title);
    x_flush();
}

/* Odbiera odpowiedzi na pierwszą paczkę i pokazuje okno. */
void x_finish(void)
{
    u8 *p;
    u32 v[2], pid = getpid();          /* format 32 = słowa 32-bitowe */

    x_wait();
    if (!X.render) die("serwer X nie ma rozszerzenia RENDER");
    p = x_req(X.render, 0, 3);         /* wersja 0.11 */
    w32(p + 4, 0);
    w32(p + 8, 11);
    expect(K_IGNORE, 0);
    x_req(X.render, 1, 1);             /* lista formatów */
    expect(K_FORMATS, 0);
    if (xkb) {
        p = x_req(xkb, 0, 2);
        w16(p + 4, 1);
        w16(p + 6, 0);
        expect(K_IGNORE, 0);
    }
    if (X.shm) {
        x_req(X.shm, 0, 1);
        expect(K_IGNORE, 1);
    }
    v[0] = A[WM_DELETE_WINDOW];
    v[1] = A[NET_WM_PING];
    change_prop(X.win, A[WM_PROTOCOLS], XA_ATOM, 32, v, 2, 0);
    change_prop(X.win, A[NET_WM_PID], XA_CARDINAL, 32, &pid, 1, 0);
    x_title(title_now);
    w32(x_req(MapWindow, 0, 2) + 4, X.win);
    x_flush();
}

/* ----------------------------------------------------------- klawiatura
 * Trzymamy surową odpowiedź XkbGetMap i w niej wyszukujemy symbole, dzięki
 * czemu grupy, AltGr, Caps i Num Lock działają dokładnie tak jak w Xlib. */

static u8 *kmap;
static u16 key_at[256], type_at[256];
static u32 core_per;                   /* bez XKB: symboli na klawisz */

static void ask_keymap(void)
{
    u8 *p;

    if (xkb) {
        p = x_req(xkb, 8, 7);
        memset(p + 4, 0, 24);
        w16(p + 4, 0x100);
        w16(p + 6, 1 | 2);             /* typy klawiszy i symbole */
        expect(K_XKBMAP, 0);
    } else {
        p = x_req(GetKeyboardMapping, 0, 2);
        p[4] = minkc;
        p[5] = 255 - minkc + 1;
        w16(p + 6, 0);
        expect(K_COREMAP, 0);
    }
}

static void read_keymap(const u8 *p, bool core)
{
    u32 n = 32 + r32(p + 4) * 4, at = 40, i;

    kmap = xrealloc(kmap, n);
    memcpy(kmap, p, n);
    memset(key_at, 0, sizeof key_at);
    if (core) { core_per = p[1]; return; }
    for (i = 0; i < p[15]; i++) {
        const u8 *t = p + at;
        type_at[(p[14] + i) & 255] = at;
        at += 8 + t[5] * 8 + (t[6] ? t[5] * 4 : 0);
    }
    for (i = 0; i < p[20]; i++) {
        key_at[(p[17] + i) & 255] = at;
        at += 8 + r16(p + at + 6) * 4;
    }
}

static u32 key_sym(u8 code, u32 state)
{
    const u8 *k, *t;
    u32 g, ng, m, lev = 0, i, sym;

    if (!kmap) return 0;
    if (core_per) {
        if (code < minkc) return 0;
        lev = (state & 1) + (state & 0x80 && core_per > 5 ? 4 : 0);
        k = kmap + 32 + (code - minkc) * core_per * 4;
        sym = r32(k + lev * 4);
        return sym ? sym : r32(k + (lev & ~1u) * 4);
    }
    if (!key_at[code]) return 0;
    k = kmap + key_at[code];
    if (!(ng = k[4] & 15)) return 0;
    g = state >> 13 & 3;
    if (g >= ng)
        g = (k[4] & 0xc0) == 0x40 ? ng - 1
          : (k[4] & 0xc0) == 0x80 ? (k[4] >> 4 & 3) % ng : g % ng;
    t = kmap + type_at[k[g]];
    m = state & t[0];
    for (i = 0; i < t[5]; i++) {
        const u8 *e = t + 8 + i * 8;
        if (e[0] && e[1] == m) { lev = e[2]; break; }
    }
    if (lev >= k[5]) lev = 0;
    sym = r32(k + 8 + (g * k[5] + lev) * 4);
    if (state & 2 && !(t[0] & 2) && sym >= 'a' && sym <= 'z') sym -= 32;
    return sym;
}

static u32 sym_unicode(u32 s)
{
    int a = 0, b = LEN(keysyms) - 1;

    if ((s >= 0x20 && s < 0x7f) || (s >= 0xa0 && s < 0x100)) return s;
    if (s >> 24 == 1) return s & 0xffffff;
    if (s > 0xffff) return 0;
    while (a <= b) {
        int m = (a + b) / 2;
        if (keysyms[m][0] == s) return keysyms[m][1];
        if (keysyms[m][0] < s) a = m + 1; else b = m - 1;
    }
    return 0;
}

static u32 dead_mark(u32 s)
{
    static const u16 m[] = { 0x300, 0x301, 0x302, 0x303, 0x304, 0x306, 0x307, 0x308,
                             0x30a, 0x30b, 0x30c, 0x327, 0x328, 0x345, 0, 0, 0x323, 0x309, 0x31b };
    return s >= 0xfe50 && s < 0xfe50 + LEN(m) ? m[s - 0xfe50] : 0;
}

/* Samodzielna postać znaku martwego, np. ~ po dwukrotnym naciśnięciu. */
static u32 dead_alone(u32 mark)
{
    static const u16 t[][2] = { { 0x300, '`' }, { 0x301, '\'' }, { 0x302, '^' }, { 0x303, '~' },
                                { 0x308, '"' }, { 0x327, 0xb8 }, { 0x328, 0x2db }, { 0x30c, 0x2c7 },
                                { 0x306, 0x2d8 }, { 0x307, 0x2d9 }, { 0x30b, 0x2dd }, { 0x30a, 0xb0 } };
    for (size_t i = 0; i < LEN(t); i++) if (t[i][0] == mark) return t[i][1];
    return mark;
}

static void view_move(int n)
{
    int v = CLAMP(T.view + n, 0, term_history());

    if (v == T.view) return;
    T.view = v;
    term_dirty(0, T.rows - 1);
}

static void send_key(const char *s, int n)
{
    view_move(-T.view);
    tty_write(s, n);
}

/* Klawisze funkcyjne: znak końcowy, a dla ~ także numer. */
static const struct { u16 sym; u8 num; char fin; } special[] = {
    { 0xff52, 1, 'A' }, { 0xff54, 1, 'B' }, { 0xff53, 1, 'C' }, { 0xff51, 1, 'D' },
    { 0xff50, 1, 'H' }, { 0xff57, 1, 'F' }, { 0xff58, 1, 'E' },
    { 0xff97, 1, 'A' }, { 0xff99, 1, 'B' }, { 0xff98, 1, 'C' }, { 0xff96, 1, 'D' },
    { 0xff95, 1, 'H' }, { 0xff9c, 1, 'F' }, { 0xff9d, 1, 'E' },
    { 0xff63, 2, '~' }, { 0xffff, 3, '~' }, { 0xff55, 5, '~' }, { 0xff56, 6, '~' },
    { 0xff9e, 2, '~' }, { 0xff9f, 3, '~' }, { 0xff9a, 5, '~' }, { 0xff9b, 6, '~' },
    { 0xffbe, 1, 'P' }, { 0xffbf, 1, 'Q' }, { 0xffc0, 1, 'R' }, { 0xffc1, 1, 'S' },
    { 0xffc2, 15, '~' }, { 0xffc3, 17, '~' }, { 0xffc4, 18, '~' }, { 0xffc5, 19, '~' },
    { 0xffc6, 20, '~' }, { 0xffc7, 21, '~' }, { 0xffc8, 23, '~' }, { 0xffc9, 24, '~' },
};

static bool shortcut(u8 code, u32 state, u32 sym)
{
    bool sh = state & 1, ctl = state & 4;
    u32 base = key_sym(code, state & ~(1u | 2u | 0x80u));   /* bez Shift i Caps */

    if (sh && !ctl) {
        switch (sym) {
        case 0xff55: case 0xff9a: view_move(T.rows - 1); return true;
        case 0xff56: case 0xff9b: view_move(1 - T.rows); return true;
        case 0xff63: case 0xff9e: x_paste(0); return true;
        }
        return false;
    }
    if (!sh || !ctl) return false;
    switch (base) {
    case 'c': sel_copy(); return true;
    case 'v': x_paste(1); return true;
    case '=': case '+': case 0xffab: x_zoom(1); return true;
    case '-': case 0xffad: x_zoom(-1); return true;
    case '0': x_zoom(0); return true;
    case 0xff0d: spawn_self(NULL); return true;
    case 0xff50: view_move(term_history()); return true;
    case 0xff57: view_move(-T.view); return true;
    }
    for (size_t i = 0; i < LEN(launch); i++)
        if (base == (u8)launch[i].key) { spawn_self(launch[i].prog); return true; }
    return false;
}

static void key_press(u8 code, u32 state)
{
    static u32 dead;
    u32 sym = key_sym(code, state), cp, mark;
    bool alt = state & 8, ctl = state & 4;
    int mod = 1 + (state & 1) + (alt ? 2 : 0) + (ctl ? 4 : 0), n = 0;
    char b[32];

    if (!sym || shortcut(code, state, sym)) return;
    for (size_t i = 0; i < LEN(special); i++) {
        if (special[i].sym != sym) continue;
        if (special[i].fin == '~')
            n = mod > 1 ? sprintf(b, "\033[%d;%d~", special[i].num, mod)
                        : sprintf(b, "\033[%d~", special[i].num);
        else if (mod > 1)
            n = sprintf(b, "\033[1;%d%c", mod, special[i].fin);
        else
            n = sprintf(b, "\033%c%c", special[i].fin >= 'P' || T.mode & M_APPCUR ? 'O' : '[',
                        special[i].fin);
        send_key(b, n);
        return;
    }
    if (alt) b[n++] = 033;
    switch (sym) {
    case 0xff08: b[n++] = ctl ? 010 : 0177; send_key(b, n); return;
    case 0xff09: b[n++] = '\t'; send_key(b, n); return;
    case 0xfe20: send_key("\033[Z", 3); return;
    case 0xff8d:
        if (T.mode & M_APPKEY) { send_key("\033OM", 3); return; }
        /* fallthrough */
    case 0xff0d: b[n++] = '\r'; send_key(b, n); return;
    case 0xff1b: b[n++] = 033; send_key(b, n); return;
    }
    if (sym >= 0xffaa && sym <= 0xffb9) sym -= 0xff80;      /* klawiatura numeryczna */
    if ((mark = dead_mark(sym))) {
        if (dead != mark) { dead = mark; return; }
        cp = dead_alone(mark);
        dead = 0;
    } else {
        if (!(cp = sym_unicode(sym))) return;
        if (dead) {
            u32 c = cp_compose(cp, dead);
            cp = c ? c : cp == ' ' ? dead_alone(dead) : cp;
            dead = 0;
        }
    }
    if (ctl && cp < 0x80) {
        if (cp >= '@' || cp == ' ') cp &= 0x1f;
        else if (cp == '2') cp = 0;
        else if (cp >= '3' && cp <= '7') cp -= '3' - 033;
        else if (cp == '8') cp = 0177;
        else if (cp == '/') cp = 037;
        else if (cp == '?') cp = 0177;
    }
    n += utf8_put(cp, (u8 *)b + n);
    send_key(b, n);
}

/* ---------------------------------------------------------------- mysz */

static void mouse_report(int btn, bool press, bool motion, u32 state, int px, int py)
{
    char b[48];
    int x = CLAMP((px - BORDER) / cw, 0, T.cols - 1);
    int y = CLAMP((py - BORDER) / ch, 0, T.rows - 1);
    int c = btn + (motion ? 32 : 0), n;
    static int lx = -1, ly;

    if (motion && !(T.mode & M_MPIX) && x == lx && y == ly) return;
    lx = x;
    ly = y;
    if (T.mode & M_MX10) { if (!press || motion) return; }
    else c += (state & 1 ? 4 : 0) + (state & 8 ? 8 : 0) + (state & 4 ? 16 : 0);
    if (T.mode & (M_MSGR | M_MPIX)) {
        if (T.mode & M_MPIX) { x = MAX(px - BORDER, 0); y = MAX(py - BORDER, 0); }
        n = sprintf(b, "\033[<%d;%d;%d%c", c, x + 1, y + 1, press || motion ? 'M' : 'm');
    } else {
        if (!press && !motion) c = (c & ~3) | 3;
        if (T.mode & M_MURXVT) n = sprintf(b, "\033[%d;%d;%dM", c + 32, x + 1, y + 1);
        else {
            if (x > 222 || y > 222) return;
            n = sprintf(b, "\033[M%c%c%c", c + 32, x + 33, y + 33);
        }
    }
    tty_write(b, n);
}

static void button(u8 btn, bool press, u32 state, int px, int py)
{
    static u32 last_time, clicks;
    static int last_x, last_y;
    int x = CLAMP((px - BORDER) / cw, 0, T.cols - 1);
    int y = CLAMP((py - BORDER) / ch, 0, T.rows - 1);

    if (T.mode & M_MOUSE && !(state & 1)) {
        if (btn >= 4 && btn <= 7) { if (press) mouse_report(60 + btn, true, false, state, px, py); }
        else if (btn <= 3) mouse_report(btn - 1, press, false, state, px, py);
        return;
    }
    switch (btn) {
    case 1:
        if (!press) { sel_done(); break; }
        clicks = etime - last_time < 350 && x == last_x && y == last_y ? clicks % 3 + 1 : 1;
        last_time = etime;
        last_x = x;
        last_y = y;
        sel_start(x, y, clicks, state & 8);
        break;
    case 2: if (press) x_paste(0); break;
    case 3: if (press) sel_extend(x, y); else sel_done(); break;
    case 4: case 5:
        if (!press) break;
        if (T.alt && T.mode & M_ALTSCR) {
            for (int i = 0; i < 3; i++)
                tty_write(T.mode & M_APPCUR ? btn == 4 ? "\033OA" : "\033OB"
                                            : btn == 4 ? "\033[A" : "\033[B", 3);
        } else view_move(btn == 4 ? 3 : -3);
        break;
    }
}

static void motion(u32 state, int px, int py)
{
    int btn = state & 0x100 ? 0 : state & 0x200 ? 1 : state & 0x400 ? 2 : 3;

    if (T.mode & M_MOUSE && !(state & 1)) {
        if (T.mode & M_MANY || (T.mode & M_MDRAG && btn < 3))
            mouse_report(btn, false, true, state, px, py);
        return;
    }
    if (state & 0x500) {
        /* przeciąganie poza krawędź przewija widok */
        if (py < BORDER) view_move(1);
        else if (py >= BORDER + T.rows * ch) view_move(-1);
        sel_extend(CLAMP((px - BORDER) / cw, 0, T.cols - 1),
                   CLAMP((py - BORDER) / ch, 0, T.rows - 1));
    }
}

void x_motion(bool all)
{
    u32 m = all ? evmask | 0x40 : evmask & ~0x40u;
    u8 *p;

    if (X.fd < 0 || m == evmask) return;
    evmask = m;
    p = x_req(ChangeWindowAttributes, 0, 4);
    w32(p + 4, X.win);
    w32(p + 8, 0x800);
    w32(p + 12, m);
}

/* ------------------------------------------------- schowek i zaznaczenie */

static int paste_state;                /* 0 nic, 1 trwa, 2 tryb INCR */
static u32 paste_from;

void x_paste(int clipboard)
{
    u8 *p = x_req(ConvertSelection, 0, 6);

    paste_from = clipboard ? A[CLIPBOARD] : XA_PRIMARY;
    w32(p + 4, X.win);
    w32(p + 8, paste_from);
    w32(p + 12, A[UTF8_STRING]);
    w32(p + 16, A[SELPROP]);
    w32(p + 20, etime);
}

static void get_prop(void)
{
    u8 *p = x_req(GetProperty, 1, 6);

    w32(p + 4, X.win);
    w32(p + 8, A[SELPROP]);
    w32(p + 12, 0);
    w32(p + 16, 0);
    w32(p + 20, 0x1fffffff);
    expect(K_PROP, 0);
}

static void paste_data(const u8 *s, size_t n)
{
    char b[1024];
    size_t k = 0;

    /* znaki sterujące w schowku mogłyby udawać koniec wklejania */
    for (; n; n--, s++) {
        u8 c = *s == '\n' ? '\r' : *s;
        if (c == '\r' && *s == '\r' && n > 1 && s[1] == '\n') continue;
        if ((c < 0x20 && c != '\r' && c != '\t') || c == 0x7f) continue;
        b[k++] = c;
        if (k == sizeof b) { tty_write(b, k); k = 0; }
    }
    if (k) tty_write(b, k);
}

static void paste_mark(bool begin)
{
    if (T.mode & M_PASTE) tty_write(begin ? "\033[200~" : "\033[201~", 6);
}

static void on_prop(const u8 *p)
{
    u32 type = r32(p + 8), n = r32(p + 16) * (p[1] / 8);

    if (!paste_state && type == A[INCR]) {
        paste_state = 2;               /* właściwość skasowana, czekamy na porcje */
        paste_mark(true);
        return;
    }
    if (paste_state == 2) {
        if (n) paste_data(p + 32, n);
        else { paste_mark(false); paste_state = 0; }
        return;
    }
    if (!n) return;
    view_move(-T.view);
    paste_mark(true);
    paste_data(p + 32, n);
    paste_mark(false);
}

void x_set_owner(u32 which, u32 time)
{
    u8 *p = x_req(SetSelectionOwner, 0, 4);

    w32(p + 4, X.win);
    w32(p + 8, which ? A[CLIPBOARD] : XA_PRIMARY);
    w32(p + 12, time ? time : etime);
}

static void selection_request(const u8 *e)
{
    u32 who = r32(e + 12), sel = r32(e + 16), target = r32(e + 20), prop = r32(e + 24);
    size_t n, k;
    const u8 *s = sel_text(sel != XA_PRIMARY, &n);
    u8 *p;

    if (!prop) prop = target;
    if (target == A[TARGETS]) {
        u32 t[] = { A[TARGETS], A[UTF8_STRING], A[TEXT_UTF8], XA_STRING };
        change_prop(who, prop, XA_ATOM, 32, t, LEN(t), 0);
    } else if (s && (target == A[UTF8_STRING] || target == A[TEXT_UTF8] || target == XA_STRING)) {
        /* duże zaznaczenia dopisujemy porcjami, bo żądanie ma limit długości */
        change_prop(who, prop, target, 8, s, MIN(n, 1u << 17), 0);
        for (k = 1u << 17; k < n; k += 1u << 17)
            change_prop(who, prop, target, 8, s + k, MIN(n - k, 1u << 17), 2);
    } else prop = 0;
    p = x_req(SendEvent, 0, 11);
    memset(p + 4, 0, 40);
    w32(p + 4, who);
    p[12] = 31;                        /* SelectionNotify */
    w32(p + 16, r32(e + 4));
    w32(p + 20, who);
    w32(p + 24, sel);
    w32(p + 28, target);
    w32(p + 32, prop);
}

/* -------------------------------------------------------------- okno */

void x_title(const char *s)
{
    if (s != title_now) snprintf(title_now, sizeof title_now, "%s", s);
    if (X.fd < 0 || !A[UTF8_STRING]) return;
    change_prop(X.win, A[NET_WM_NAME], A[UTF8_STRING], 8, title_now, strlen(title_now), 0);
    change_prop(X.win, XA_WM_NAME, A[UTF8_STRING], 8, title_now, strlen(title_now), 0);
}

void x_bell(void)
{
    i64 t = now_us();

    if (!X.ready || t - last_bell < 100000) return;
    last_bell = t;
    x_req(Bell, 0, 1);
    if (!X.focus) wm_hints(true);
}

void x_newpix(void)
{
    u8 *p;

    if (X.pix) {
        w32(x_req(X.render, 7, 2) + 4, X.pic);
        w32(x_req(FreePixmap, 0, 2) + 4, X.pix);
    } else {
        X.pix = x_id();
        X.pic = x_id();
    }
    p = x_req(CreatePixmap, X.depth, 4);
    w32(p + 4, X.pix);
    w32(p + 8, X.win);
    w16(p + 12, X.w);
    w16(p + 14, X.h);
    p = x_req(X.render, 4, 5);         /* CreatePicture */
    w32(p + 4, X.pic);
    w32(p + 8, X.pix);
    w32(p + 12, X.f_win);
    w32(p + 16, 0);
}

static void fit_grid(void)
{
    int c = CLAMP((X.w - 2 * BORDER) / cw, 1, 4000);
    int r = CLAMP((X.h - 2 * BORDER) / ch, 1, 2000);

    term_resize(c, r);
    tty_resize();
    draw_all();
}

void x_zoom(int step)
{
    static float size;

    if (!size) size = font_px;
    size = step ? CLAMP(size + step, 6, 96) : font_px;
    font_open(NULL, size, &cw, &ch);
    draw_font();
    size_hints();
    fit_grid();
    gfx_resized();
}

void x_sync(void)
{
    X.busy = true;
    x_req(GetInputFocus, 0, 1);
    expect(K_FRAME, 0);
}

/* ------------------------------------------------------------- obrazy */

static struct { u8 *map; size_t size; u32 seg; } shm;
static i64 shm_used;

static void shm_drop(void)
{
    if (!shm.map) return;
    munmap(shm.map, shm.size);
    w32(x_req(X.shm, 2, 2) + 4, shm.seg);
    x_unid(shm.seg);
    shm.map = NULL;
    shm.size = 0;
}

i64 x_shm_idle(i64 now)
{
    if (!shm.map) return -1;
    if (now - shm_used < 2000000) return shm_used + 2000000 - now;
    shm_drop();
    return -1;
}

/* Segment przekazujemy serwerowi jako deskryptor, co działa także wtedy, gdy
 * serwer X jest w innej przestrzeni nazw (kontenery, WSLg). */
static bool shm_grow(size_t need)
{
    char name[48];
    u8 rq[12] = { 0 };
    union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } cb;
    struct iovec iov = { rq, sizeof rq };
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1,
                         .msg_control = cb.b, .msg_controllen = sizeof cb.b };
    struct cmsghdr *cm;
    int fd;

    if (shm.size >= need) return true;
    shm_drop();
    need = (need + 0xffff) & ~(size_t)0xffff;
    snprintf(name, sizeof name, "/piorko-%ld-%x", (long)getpid(), X.seq);
    if ((fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600)) < 0) return false;
    shm_unlink(name);
    if (ftruncate(fd, need) ||
        (shm.map = mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
        shm.map = NULL;
        close(fd);
        return false;
    }
    shm.size = need;
    shm.seg = x_id();
    x_flush();
    rq[0] = X.shm;
    rq[1] = 6;                         /* AttachFd */
    w16(rq + 2, 3);
    w32(rq + 4, shm.seg);
    rq[8] = 1;
    memset(&cb, 0, sizeof cb);
    cm = CMSG_FIRSTHDR(&mh);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof fd);
    memcpy(CMSG_DATA(cm), &fd, sizeof fd);
    shm_err = sendmsg(X.fd, &mh, 0) != sizeof rq;
    close(fd);
    if (shm_err) exit(1);
    X.seq++;
    roundtrip();
    if (!shm_err) return true;
    munmap(shm.map, shm.size);         /* serwer nie umie: wyślemy gniazdem */
    shm.map = NULL;
    shm.size = 0;
    X.shm = 0;
    return false;
}

/* Tworzy (albo nadpisuje) pixmapę ARGB z wierszy dostarczanych przez fn. */
u32 x_image(u32 pm, int w, int h, RowFn fn, void *ctx)
{
    size_t stride = (size_t)w * 4;
    u8 *p;

    if (!pm) {
        pm = x_id();
        p = x_req(CreatePixmap, 32, 4);
        w32(p + 4, pm);
        w32(p + 8, X.root);
        w16(p + 12, w);
        w16(p + 14, h);
    }
    if (!gc32) {
        gc32 = x_id();
        p = x_req(CreateGC, 0, 4);
        w32(p + 4, gc32);
        w32(p + 8, pm);
        w32(p + 12, 0);
    }
    if (X.shm && !swapped && shm_grow(stride * h)) {
        for (int y = 0; y < h; y++) fn(ctx, y, (u32 *)(shm.map + y * stride));
        p = x_req(X.shm, 3, 10);
        w32(p + 4, pm);
        w32(p + 8, gc32);
        w16(p + 12, w); w16(p + 14, h);
        w16(p + 16, 0); w16(p + 18, 0);
        w16(p + 20, w); w16(p + 22, h);
        w16(p + 24, 0); w16(p + 26, 0);
        p[28] = 32;
        p[29] = 2;                     /* ZPixmap */
        p[30] = p[31] = 0;
        w32(p + 32, shm.seg);
        w32(p + 36, 0);
        roundtrip();                   /* serwer skończył czytać segment */
        shm_used = now_us();
    } else {
        u32 *row = xrealloc(NULL, stride);
        int per = MAX(1, (int)((maxreq * 4 - 24) / stride));
        for (int y = 0; y < h; y++) {
            if (y % per == 0) {
                int k = MIN(per, h - y);
                p = x_req_long(PutImage, 2, 6 + k * w, 6);
                w32(p + 4, pm);
                w32(p + 8, gc32);
                w16(p + 12, w); w16(p + 14, k);
                w16(p + 16, 0); w16(p + 18, y);
                p[20] = 0; p[21] = 32; w16(p + 22, 0);
            }
            fn(ctx, y, row);
            if (swapped) for (int x = 0; x < w; x++) row[x] = __builtin_bswap32(row[x]);
            x_data(row, stride);
        }
        free(row);
    }
    return pm;
}

/* ----------------------------------------------------- odpowiedzi serwera */

/* Wybiera format RENDER o podanej głębi i układzie kanałów. */
static void read_formats(const u8 *p)
{
    u32 nf = r32(p + 8), ns = r32(p + 12), i, j, k;
    const u8 *f = p + 32, *s = f + nf * 28;

    for (i = 0; i < nf; i++, f += 28) {
        if (f[4] != 1) continue;
        if (f[5] == 8 && r16(f + 22) == 0xff && !r16(f + 10)) X.f_a8 = r32(f);
        if (f[5] == 32 && r16(f + 20) == 24 && r16(f + 22) == 0xff && r16(f + 8) == 16)
            X.f_argb = r32(f);
    }
    for (i = 0; i < ns; i++) {
        u32 nd = r32(s);
        s += 8;
        for (j = 0; j < nd; j++) {
            u32 nv = r16(s + 2);
            s += 8;
            for (k = 0; k < nv; k++, s += 8)
                if (r32(s) == X.visual) X.f_win = r32(s + 4);
        }
    }
    if (!X.f_a8 || !X.f_argb || !X.f_win) die("serwer X nie obsługuje potrzebnych formatów");
}

static void on_reply(u8 *p)
{
    int kind = -1, arg = 0;

    if (ph != pt && pend[ph % LEN(pend)].seq == r16(p + 2)) {
        kind = pend[ph % LEN(pend)].kind;
        arg = pend[ph % LEN(pend)].arg;
        ph++;
    }
    if (p[0] == 0) {                   /* błąd */
        if (X.shm && p[10] == X.shm) { shm_err = true; return; }
        if (getenv("PIORKO_DEBUG"))
            fprintf(stderr, "piorko: błąd X %d, żądanie %d.%d, zasób %x\n",
                    p[1], p[10], r16(p + 8), r32(p + 4));
        if (kind == K_FRAME) X.busy = false;
        return;
    }
    switch (kind) {
    case K_EXT:
        if (!p[8]) break;
        if (arg == 0) X.render = p[9];
        if (arg == 1) xkb = p[9];
        if (arg == 2) X.shm = p[9];
        break;
    case K_ATOM: A[arg] = r32(p + 8); break;
    case K_IGNORE:
        /* MIT-SHM starsze niż 1.2 nie przyjmuje deskryptorów */
        if (arg == 1 && r16(p + 8) * 100 + r16(p + 10) < 102) X.shm = 0;
        break;
    case K_FORMATS:
        read_formats(p);
        draw_setup();
        X.ready = true;
        ask_keymap();
        x_flush();
        break;
    case K_XKBMAP: read_keymap(p, false); break;
    case K_COREMAP: read_keymap(p, true); break;
    case K_FRAME: X.busy = false; break;
    case K_PROP: on_prop(p); break;
    }
}

static void on_event(const u8 *e)
{
    u32 state = r16(e + 28);
    int x = (int16_t)r16(e + 24), y = (int16_t)r16(e + 26);
    u8 *p;

    switch (e[0] & 0x7f) {
    case 2:                            /* KeyPress */
        etime = r32(e + 4);
        while (!kmap && ph != pt) x_wait();
        key_press(e[1], state);
        break;
    case 4: case 5:
        etime = r32(e + 4);
        button(e[1], (e[0] & 0x7f) == 4, state, x, y);
        break;
    case 6:
        etime = r32(e + 4);
        motion(state, x, y);
        break;
    case 9: case 10:                   /* FocusIn, FocusOut */
        if (e[8] == 1 || e[8] == 2) break;      /* chwilowe przejęcie klawiatury */
        X.focus = (e[0] & 0x7f) == 9;
        if (X.focus) wm_hints(false);
        if (T.mode & M_FOCUS) tty_write(X.focus ? "\033[I" : "\033[O", 3);
        T.row[T.c.y].dirty |= 2;
        break;
    case 12:                           /* Expose */
        if (X.pix) {
            p = x_req(62, 0, 7);       /* CopyArea */
            w32(p + 4, X.pix);
            w32(p + 8, X.win);
            w32(p + 12, X.gc);
            memcpy(p + 16, e + 8, 4);
            memcpy(p + 20, e + 8, 4);
            memcpy(p + 24, e + 12, 4);
        }
        break;
    case 15: X.visible = e[8] != 2; break;
    case 18: X.visible = false; break; /* UnmapNotify */
    case 19: X.visible = true; break;
    case 22:                           /* ConfigureNotify */
        x = r16(e + 20);
        y = r16(e + 22);
        if (x != X.w || y != X.h) { X.w = x; X.h = y; resized = true; }
        break;
    case 28:                           /* PropertyNotify: porcja schowka */
        if (paste_state == 2 && r32(e + 8) == A[SELPROP] && e[16] == 0) get_prop();
        break;
    case 29: if (r32(e + 12) == XA_PRIMARY) sel_clear(); break;
    case 30: selection_request(e); break;
    case 31: if (r32(e + 20)) get_prop(); break;
    case 33:                           /* ClientMessage */
        if (r32(e + 8) != A[WM_PROTOCOLS]) break;
        if (r32(e + 12) == A[WM_DELETE_WINDOW]) X.closed = true;
        if (r32(e + 12) == A[NET_WM_PING]) {
            p = x_req(SendEvent, 0, 11);
            w32(p + 4, X.root);
            w32(p + 8, 0x180000);
            memcpy(p + 12, e, 32);
            w32(p + 16, X.root);
        }
        break;
    case 34: if (e[4] != 2) ask_keymap(); break;    /* MappingNotify */
    }
}

/* Zwraca liczbę obsłużonych zdarzeń (bez odpowiedzi na nasze żądania). */
int x_pump(void)
{
    u8 e[32], *p;
    int n = 0;

    for (;;) {
        if (evh != evt) memcpy(e, evq[evh++ % LEN(evq)], 32);
        else if (!(p = packet(false))) break;
        else if (p[0] <= 1) { on_reply(p); continue; }
        else memcpy(e, p, 32);
        on_event(e);
        n++;
    }
    if (resized && X.ready) {
        resized = false;
        x_newpix();
        fit_grid();
    }
    return n;
}

bool x_queued(void) { return evh != evt || iend - ibeg >= 32; }


