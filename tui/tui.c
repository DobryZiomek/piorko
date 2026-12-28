/* SPDX-License-Identifier: GPL-3.0-only */
/* Ekran, klawiatura, mysz, obrazy i procesy dla programów pk-*. */
#include "tui.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

int ui_cols = 80, ui_rows = 24, ui_cw = 9, ui_ch = 18, ui_mx, ui_my;
int ui_fd[4];
bool ui_ready[4], img_ok;
static const char *ui_name = "piorko";
void (*ui_redraw)(void);

static struct termios saved;
static sigset_t normal;
static bool active, masked, paste, img_shm, got_da;
static volatile sig_atomic_t resized, quit;
static unsigned epoch = 1;             /* rośnie, gdy terminal traci nasze obrazy */
static char msg[400];
static char *ob;
static size_t on, ocap;
static uint8_t in[8192];
static int inn;

/* ---------------------------------------------------------- drobiazgi */

/* Reszta programu nie zależy od ustawień językowych; chodzi o strerror(). */
void ui_init(const char *name)
{
    ui_name = name;
    setlocale(LC_CTYPE, "");
    setlocale(LC_MESSAGES, "");
}

void die(const char *fmt, ...)
{
    va_list ap;

    ui_stop();
    fprintf(stderr, "%s: ", ui_name);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

void *xrealloc(void *p, size_t n)
{
    if (!(p = realloc(p, n ? n : 1))) die("brak pamięci");
    return p;
}

char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;

    return memcpy(xrealloc(NULL, n), s, n);
}

int64_t now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Kolejność polskiego alfabetu: ą po a, ź i ż po z. */
static uint32_t weight(uint32_t c)
{
    uint32_t f = cp_fold(c);

    return f * 4 + (c >= 0x80 && f < 0x80) + (c == 0x17b || c == 0x17c);
}

int name_cmp(const char *a, const char *b)
{
    const uint8_t *p = (const uint8_t *)a, *pe = p + strlen(a);
    const uint8_t *q = (const uint8_t *)b, *qe = q + strlen(b);
    int tie = 0;

    while (p < pe && q < qe) {
        uint32_t c, d, wc, wd;
        if (isdigit(*p) && isdigit(*q)) {
            size_t n = 0, m = 0;
            int r;
            while (*p == '0') p++;
            while (*q == '0') q++;
            while (isdigit(p[n])) n++;
            while (isdigit(q[m])) m++;
            if (n != m) return n < m ? -1 : 1;
            if ((r = memcmp(p, q, n))) return r;
            p += n;
            q += m;
            continue;
        }
        c = utf8_next(&p, pe);
        d = utf8_next(&q, qe);
        wc = weight(c);
        wd = weight(d);
        if (wc != wd) return wc < wd ? -1 : 1;
        if (c != d && !tie) tie = c < d ? -1 : 1;
    }
    return p < pe ? 1 : q < qe ? -1 : tie ? tie : strcmp(a, b);
}

bool text_match(const char *s, const char *words)
{
    uint32_t h[600], w[64];
    const uint8_t *p = (const uint8_t *)s, *e = p + strlen(s);
    int n = 0;

    while (p < e && n < LEN(h)) h[n++] = cp_fold(utf8_next(&p, e));
    p = (const uint8_t *)words;
    e = p + strlen(words);
    while (p < e) {
        int m = 0, i = 0;
        while (p < e) {
            uint32_t c = cp_fold(utf8_next(&p, e));
            if (c == ' ') break;
            if (m < LEN(w)) w[m++] = c;
        }
        while (i + m <= n && memcmp(h + i, w, m * sizeof *w)) i++;
        if (i + m > n) return false;
    }
    return true;
}

void fmt_time(double s, char *out, size_t n)
{
    long t = s > 0 ? (long)MIN(s, 1e9) : 0;

    if (t >= 3600) snprintf(out, n, "%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60);
    else snprintf(out, n, "%ld:%02ld", t / 60, t % 60);
}

void fmt_size(double b, char *out, size_t n)
{
    static const char *unit[] = { "B", "KB", "MB", "GB", "TB" };
    int u = 0;
    char *dot;

    while (b >= 999.5 && u < 4) { b /= 1000; u++; }
    snprintf(out, n, u && b < 9.95 ? "%.1f %s" : "%.0f %s", b, unit[u]);
    if ((dot = strchr(out, '.'))) *dot = ',';
}

const char *home_dir(void)
{
    const char *h = getenv("HOME");

    if (!h || h[0] != '/') die("zmienna HOME nie wskazuje katalogu domowego");
    return h;
}

const char *data_dir(void)
{
    static char d[1024];
    const char *x = getenv("XDG_DATA_HOME");

    if (!d[0]) {
        if (x && x[0] == '/') snprintf(d, sizeof d, "%s/piorko", x);
        else snprintf(d, sizeof d, "%s/.local/share/piorko", home_dir());
        for (char *p = d + 1; (p = strchr(p, '/')); p++) { *p = 0; mkdir(d, 0700); *p = '/'; }
        if (mkdir(d, 0700) && errno != EEXIST) die("%s: %s", d, strerror(errno));
    }
    return d;
}

const char *runtime_dir(void)
{
    static char d[1024];
    const char *x = getenv("XDG_RUNTIME_DIR");
    struct stat st;

    if (d[0]) return d;
    if (x && x[0] == '/' && !access(x, W_OK)) { snprintf(d, sizeof d, "%s", x); return d; }
    snprintf(d, sizeof d, "/tmp/piorko-%u", (unsigned)getuid());
    if (mkdir(d, 0700) && errno != EEXIST) die("%s: %s", d, strerror(errno));
    if (lstat(d, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || st.st_mode & 077)
        die("%s: katalog nie jest prywatny", d);
    return d;
}

const char image_ext[] = "jpg jpeg png gif webp bmp tif tiff avif heic heif jxl ppm pgm pbm pnm tga ico qoi";
const char video_ext[] = "mp4 mkv webm avi mov m4v mpg mpeg ts m2ts wmv flv ogv 3gp vob";
const char audio_ext[] = "mp3 flac ogg oga opus m4a m4b aac wav wma aiff aif ape wv mka mpc";

bool has_ext(const char *name, const char *exts)
{
    const char *base = strrchr(name, '/'), *dot = strrchr(base ? base : name, '.');
    size_t n;

    if (!dot || !(n = strlen(++dot))) return false;
    for (const char *p = exts; *p; ) {
        size_t k = strcspn(p, " ");
        if (k == n && !strncasecmp(p, dot, n)) return true;
        p += k;
        while (*p == ' ') p++;
    }
    return false;
}

/* --------------------------------------------------------------- JSON */

static const char *json_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

/* Omija wartość; zwraca przecinek lub nawias, który ją kończy. */
static const char *json_skip(const char *p)
{
    for (int depth = 0; *p; p++) {
        if (*p == '"') {
            while (*++p && *p != '"') if (*p == '\\' && p[1]) p++;
            if (!*p) break;
        } else if (*p == '{' || *p == '[') depth++;
        else if (*p == '}' || *p == ']') { if (!depth--) break; }
        else if (*p == ',' && !depth) break;
    }
    return p;
}

const char *json_get(const char *p, const char *key)
{
    size_t n = strlen(key);

    if (!p || *(p = json_ws(p)) != '{') return NULL;
    for (p++; ; p++) {
        const char *k;
        p = json_ws(p);
        if (*p != '"') return NULL;
        for (k = ++p; *p && *p != '"'; p++) if (*p == '\\' && p[1]) p++;
        if (!*p) return NULL;
        bool hit = (size_t)(p - k) == n && !memcmp(k, key, n);
        p = json_ws(p + 1);
        if (*p != ':') return NULL;
        p = json_ws(p + 1);
        if (hit) return p;
        p = json_skip(p);
        if (*p != ',') return NULL;
    }
}

static unsigned hex4(const char *p)
{
    unsigned v = 0;

    for (int i = 0; i < 4; i++) {
        if (!isxdigit((uint8_t)p[i])) return 0xfffd;
        v = v << 4 | (isdigit((uint8_t)p[i]) ? p[i] - '0' : (p[i] | 32) - 'a' + 10);
    }
    return v;
}

bool json_str(const char *p, char *out, size_t n)
{
    size_t k = 0;

    if (n) out[0] = 0;
    if (!p || *p != '"') return false;
    for (p++; *p && *p != '"'; p++) {
        uint8_t b[4] = { *p };
        int len = 1;
        if (*p == '\\' && p[1]) {
            uint32_t c = *++p;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = 8; break;
            case 'f': c = 12; break;
            case 'u':
                c = hex4(p + 1);
                if (strlen(p) < 5) return false;
                p += 4;
                if (c >= 0xd800 && c < 0xdc00 && p[1] == '\\' && p[2] == 'u') {
                    uint32_t d = hex4(p + 3);
                    if (d >= 0xdc00 && d < 0xe000) { c = 0x10000 + ((c - 0xd800) << 10) + d - 0xdc00; p += 6; }
                }
                if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
            }
            len = utf8_put(c, b);
        }
        if (k + len >= n) break;
        memcpy(out + k, b, len);
        k += len;
    }
    if (n) out[k] = 0;
    return true;
}

double json_num(const char *p, double other)
{
    char *e;
    double v;

    if (!p) return other;
    if (!strncmp(p, "true", 4)) return 1;
    if (!strncmp(p, "false", 5)) return 0;
    v = strtod(p, &e);
    return e == p ? other : v;
}

void json_put(char *out, size_t n, const char *s)
{
    size_t k = 0;

    out[k++] = '"';
    for (; *s && k + 8 < n; s++) {
        if (*s == '"' || *s == '\\') { out[k++] = '\\'; out[k++] = *s; }
        else if ((uint8_t)*s < 32) k += snprintf(out + k, n - k, "\\u%04x", *s);
        else out[k++] = *s;
    }
    out[k++] = '"';
    out[k] = 0;
}

/* ------------------------------------------------------------ rysowanie */

static void out(const char *s, size_t n)
{
    if (on + n > ocap) ob = xrealloc(ob, ocap = (on + n) * 2);
    memcpy(ob + on, s, n);
    on += n;
}

static void flush(void)
{
    for (size_t k = 0; k < on; ) {
        ssize_t w = write(1, ob + k, on - k);
        if (w > 0) k += w;
        else if (w < 0 && errno == EAGAIN) {
            fd_set f;
            FD_ZERO(&f);
            FD_SET(1, &f);
            select(2, NULL, &f, NULL, NULL);
        } else if (w == 0 || errno != EINTR) break;
    }
    on = 0;
}

void ui_put(const char *s) { out(s, strlen(s)); }

void ui_fmt(const char *fmt, ...)
{
    char b[1024];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    out(b, MIN(n, (int)sizeof b - 1));
}

void ui_begin(void) { ui_put("\033[?2026h\033[?25l"); }
void ui_end(void) { ui_put("\033[0m\033[?2026l"); flush(); }
void ui_at(int row, int col) { ui_fmt("\033[%d;%dH", row + 1, col + 1); }
void ui_sgr(const char *sgr) { ui_fmt("\033[0;%sm", sgr); }

/* Nazwy plików i tytuły z sieci nie mogą sterować terminalem. */
static uint32_t clean(uint32_t c)
{
    if (c == '\n' || c == '\t' || c == '\r') return ' ';
    return c < 32 || (c >= 0x7f && c < 0xa0) ? 0xfffd : c;
}

static int width_n(const char *s, size_t n)
{
    const uint8_t *p = (const uint8_t *)s, *e = p + n;
    int w = 0;

    while (p < e) w += cp_width(clean(utf8_next(&p, e)));
    return w;
}

int ui_width(const char *s) { return width_n(s, strlen(s)); }

void ui_text(const char *s, int w)
{
    const uint8_t *p = (const uint8_t *)s, *e = p + strlen(s);
    int all, room, used = 0;

    if (w <= 0) return;
    all = ui_width(s);
    room = all > w ? w - 1 : w;
    while (p < e) {
        uint8_t b[4];
        uint32_t c = clean(utf8_next(&p, e));
        int k = cp_width(c);
        if (used + k > room) break;
        out((char *)b, utf8_put(c, b));
        used += k;
    }
    if (all > w) { ui_put("…"); used++; }
    while (used++ < w) out(" ", 1);
}

void ui_header(const char *left, const char *right)
{
    int r = MIN(ui_width(right), ui_cols / 2);

    ui_at(0, 0);
    ui_sgr("1");
    ui_put(" ");
    ui_text(left, ui_cols - r - 3);
    ui_sgr("2");
    ui_put(" ");
    ui_text(right, r);
    ui_put(" ");
}

/* Podpowiedzi to pary `klawisz` opis; para, która się nie mieści, znika w całości. */
void ui_footer(const char *h)
{
    int left = ui_cols - 1;

    ui_at(ui_rows - 1, 0);
    if (msg[0]) {
        ui_sgr("1;33");
        ui_put(" ");
        ui_text(msg, left);
        return;
    }
    ui_sgr("2");
    ui_put(" ");
    while (*h == '`') {
        size_t k = strcspn(++h, "`"), n = h[k] ? strcspn(h + k + 1, "`") : 0;
        if ((left -= width_n(h, k) + width_n(h + k + 1, n)) < 0) break;
        ui_sgr("1");
        out(h, k);
        ui_sgr("2");
        out(h + k + 1, n);
        h += k + 1 + n;
    }
    ui_put("\033[0m\033[K");
}

void ui_say(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
}

int ui_scroll(int top, int sel, int rows, int n)
{
    if (sel < top) top = sel;
    if (sel >= top + rows) top = sel - rows + 1;
    return MAX(0, MIN(top, n - rows));
}

bool ui_move(int k, int *sel, int n, int page)
{
    int s = *sel;

    switch (k) {
    case K_UP: case 'k': s--; break;
    case K_DOWN: case 'j': s++; break;
    case K_WHEELUP: s -= 3; break;
    case K_WHEELDN: s += 3; break;
    case K_PGUP: case CTRL('b'): s -= page; break;
    case K_PGDN: case CTRL('f'): s += page; break;
    case K_HOME: case 'g': s = 0; break;
    case K_END: case 'G': s = n - 1; break;
    default: return false;
    }
    *sel = MAX(0, MIN(s, n - 1));
    return true;
}

/* ---------------------------------------------------- ekran i sygnały */

static void on_signal(int sig)
{
    if (sig == SIGWINCH) resized = 1; else quit = 1;
}

static void read_size(void)
{
    struct winsize w;

    if (ioctl(1, TIOCGWINSZ, &w) || !w.ws_col || !w.ws_row) return;
    ui_cols = w.ws_col;
    ui_rows = w.ws_row;
    if (w.ws_xpixel && w.ws_ypixel) {
        ui_cw = MAX(w.ws_xpixel / w.ws_col, 1);
        ui_ch = MAX(w.ws_ypixel / w.ws_row, 1);
    }
}

static void screen_on(void)
{
    struct termios t = saved;

    t.c_iflag &= ~(BRKINT | ICRNL | INLCR | IGNCR | INPCK | ISTRIP | IXON);
    t.c_oflag &= ~OPOST;
    t.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSADRAIN, &t);
    active = true;
    epoch++;
    ui_put("\033[?1049h\033[2J\033[?25l\033[?1000h\033[?1006h\033[?2004h");
    flush();
    read_size();
}

void ui_stop(void)
{
    if (!active) return;
    active = false;
    on = 0;
    if (img_ok) ui_put("\033_Ga=d,d=A,q=2\033\\");
    ui_put("\033[?2026l\033[?2004l\033[?1006l\033[?1000l\033[0m\033[?1049l\033[?25h");
    flush();
    tcsetattr(0, TCSADRAIN, &saved);
}

void ui_start(void)
{
    static const int sigs[] = { SIGWINCH, SIGTERM, SIGHUP, SIGINT };
    struct sigaction sa = { .sa_handler = on_signal };
    sigset_t s;

    if (!isatty(0) || !isatty(1)) die("ten program działa tylko w terminalu");
    tcgetattr(0, &saved);
    atexit(ui_stop);
    sigemptyset(&s);
    for (int i = 0; i < LEN(sigs); i++) { sigaddset(&s, sigs[i]); sigaction(sigs[i], &sa, NULL); }
    signal(SIGPIPE, SIG_IGN);
    sigprocmask(SIG_BLOCK, &s, &normal);
    masked = true;
    screen_on();
}

/* ------------------------------------------------------- klawiatura */

/* Wyjmuje z wejścia odpowiedzi terminala na pytania z img_init. */
static void take_replies(void)
{
    for (int i = 0; i + 2 < inn; ) {
        int j = i + 3;
        if (in[i] == 27 && in[i + 1] == '_' && in[i + 2] == 'G') {
            while (j + 1 < inn && !(in[j] == 27 && in[j + 1] == '\\')) j++;
            if (j + 1 >= inn) return;
            in[j++] = 0;
            if (strstr((char *)in + i, ";OK")) {
                img_ok = true;
                if (strstr((char *)in + i, "i=1;")) img_shm = true;
            }
        } else if (in[i] == 27 && in[i + 1] == '[' && in[i + 2] == '?') {
            while (j < inn && (isdigit(in[j]) || in[j] == ';')) j++;
            if (j >= inn) return;
            got_da |= in[j] == 'c';
        } else { i++; continue; }
        inn -= ++j - i;
        memmove(in + i, in + j, inn - i);
    }
}

static int parse_mouse(const int *a, bool press)
{
    static int64_t last;
    static int lx, ly;
    int64_t now = now_ms();
    bool twice;

    if (!press || a[0] & 32) return K_NONE;
    ui_mx = a[1] - 1;
    ui_my = a[2] - 1;
    if (a[0] & 64) return a[0] & 2 ? K_NONE : a[0] & 1 ? K_WHEELDN : K_WHEELUP;
    if (a[0] & 3) return K_NONE;
    twice = now - last < 400 && lx == ui_mx && ly == ui_my;
    last = twice ? 0 : now;
    lx = ui_mx;
    ly = ui_my;
    return twice ? K_DCLICK : K_CLICK;
}

/* Zwraca klawisz, 0 = brakuje dalszych bajtów, K_NONE = nic ważnego. */
static int parse(int *len)
{
    static const int tilde[] = { [1] = K_HOME, K_INS, K_DEL, K_END, K_PGUP, K_PGDN, K_HOME, K_END };
    int a[3] = { 0 }, na = 0, i = 2, k = K_NONE;
    bool mouse;

    *len = 1;
    if (in[0] != 27) {
        const uint8_t *p = in;
        uint32_t c;
        if (in[0] < 0x80) return in[0] == 8 ? K_BACK : in[0] == '\n' ? K_ENTER : in[0] ? in[0] : K_NONE;
        if (inn < (in[0] >= 0xf0 ? 4 : in[0] >= 0xe0 ? 3 : in[0] >= 0xc0 ? 2 : 1)) return 0;
        c = utf8_next(&p, in + inn);
        *len = p - in;
        return c;
    }
    if (inn == 1 || in[1] == '_') return 0;
    if (in[1] == 27) return K_ESC;
    if (in[1] != '[' && in[1] != 'O') {
        const uint8_t *p = in + 1;
        uint32_t c = utf8_next(&p, in + inn);
        *len = p - in;
        return K_ALT | c;
    }
    if ((mouse = inn > 2 && in[2] == '<')) i++;
    for (; i < inn && (isdigit(in[i]) || in[i] == ';'); i++) {
        if (in[i] != ';') a[na] = MIN(a[na] * 10 + in[i] - '0', 9999);
        else if (na < 2) na++;
    }
    if (i >= inn) return 0;
    *len = i + 1;
    if (mouse) return parse_mouse(a, in[i] == 'M');
    switch (in[i]) {
    case 'A': k = K_UP; break;
    case 'B': k = K_DOWN; break;
    case 'C': k = K_RIGHT; break;
    case 'D': k = K_LEFT; break;
    case 'H': k = K_HOME; break;
    case 'F': k = K_END; break;
    case 'P': case 'Q': case 'R': case 'S': k = K_F1 + in[i] - 'P'; break;
    case 'Z': return K_SHIFT | K_TAB;
    case 'M': return K_ENTER;
    case '~':
        if (a[0] == 200) paste = true;
        else if (a[0] == 201) paste = false;
        else if (a[0] >= 11 && a[0] <= 15) k = K_F1 + a[0] - 11;
        else if (a[0] >= 17 && a[0] <= 21) k = K_F1 + a[0] - 12;
        else if (a[0] == 23 || a[0] == 24) k = K_F1 + a[0] - 13;
        else if (a[0] >= 1 && a[0] < LEN(tilde)) k = tilde[a[0]];
    }
    if (k != K_NONE && a[1] > 1) {
        int m = a[1] - 1;
        k |= (m & 1 ? K_SHIFT : 0) | (m & 2 ? K_ALT : 0) | (m & 4 ? K_CTRL : 0);
    }
    return k;
}

static void eat(int n)
{
    inn -= n;
    memmove(in, in + n, inn);
}

int ui_key(int timeout)
{
    int64_t end = now_ms() + timeout;

    for (;;) {
        struct timespec ts;
        fd_set r;
        int64_t t;
        int k, n, max = 0;

        if (quit) exit(0);
        if (resized) { resized = 0; read_size(); return K_RESIZE; }
        if (inn && (k = parse(&n))) {
            eat(n);
            if (k == K_NONE) continue;
            if (paste && k < K_UP) return K_PASTE | (k < 32 || k == K_BACK ? ' ' : k);
            msg[0] = 0;
            return k;
        }
        FD_ZERO(&r);
        FD_SET(0, &r);
        for (int i = 0; i < LEN(ui_fd); i++) {
            ui_ready[i] = false;
            if (ui_fd[i] > 0) { FD_SET(ui_fd[i], &r); max = MAX(max, ui_fd[i]); }
        }
        t = -1;
        if (timeout >= 0 && (t = end - now_ms()) < 0) t = 0;
        if (inn) t = 30;               /* samotny Esc albo początek sekwencji */
        ts.tv_sec = t / 1000;
        ts.tv_nsec = t % 1000 * 1000000;
        n = pselect(max + 1, &r, NULL, NULL, t < 0 ? NULL : &ts, &normal);
        if (n < 0) {
            if (errno == EINTR) continue;
            die("pselect: %s", strerror(errno));
        }
        if (!n && !inn) return K_TIMEOUT;
        if (!n) {
            bool esc = in[0] == 27;
            eat(esc && inn > 1 && in[1] == '_' ? inn : 1);
            if (!esc) continue;
            msg[0] = 0;
            return K_ESC;
        }
        if (FD_ISSET(0, &r)) {
            ssize_t got;
            if (inn == sizeof in) inn = 0;
            got = read(0, in + inn, sizeof in - inn);
            if (got > 0) { inn += got; take_replies(); }
            else if (!got || (errno != EINTR && errno != EAGAIN)) exit(0);
            continue;
        }
        for (int i = 0; i < LEN(ui_fd); i++) ui_ready[i] = ui_fd[i] > 0 && FD_ISSET(ui_fd[i], &r);
        return K_FD;
    }
}

bool ui_ask(const char *fmt, ...)
{
    char q[400];
    int fds[LEN(ui_fd)], k;
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(q, sizeof q, fmt, ap);
    va_end(ap);
    memcpy(fds, ui_fd, sizeof fds);
    memset(ui_fd, 0, sizeof ui_fd);
    do {
        ui_begin();
        ui_at(ui_rows - 1, 0);
        ui_sgr("1;33");
        ui_put(" ");
        ui_text(q, MIN(ui_width(q), ui_cols - 8));
        ui_put(" [t/N]\033[K");
        ui_end();
        k = ui_key(-1);
        if (k == K_RESIZE && ui_redraw) ui_redraw();
    } while (k == K_RESIZE || k == K_NONE);
    memcpy(ui_fd, fds, sizeof fds);
    return k == 't' || k == 'T';
}

static size_t char_len(const char *s)
{
    const uint8_t *p = (const uint8_t *)s;

    if (!*s) return 0;
    utf8_next(&p, p + strlen(s));
    return p - (const uint8_t *)s;
}

static size_t char_before(const char *s, size_t pos)
{
    size_t p = pos;

    while (p && ((uint8_t)s[--p] & 0xc0) == 0x80);
    return p;
}

bool ui_prompt(int row, const char *label, char *buf, size_t size, void (*changed)(void))
{
    size_t pos = strlen(buf), len, st, n;
    int fds[LEN(ui_fd)], lw = ui_width(label) + 1, k;
    bool ok = false;

    memcpy(fds, ui_fd, sizeof fds);
    memset(ui_fd, 0, sizeof ui_fd);
    for (;;) {
        int w = ui_cols - lw - 2, r = row < 0 ? ui_rows + row : row;
        bool edited = true;

        for (st = 0; width_n(buf + st, pos - st) >= w && st < pos; ) st += char_len(buf + st);
        ui_begin();
        ui_at(r, 0);
        ui_sgr("1");
        ui_put(" ");
        ui_text(label, lw);
        ui_sgr("0");
        ui_text(buf + st, w + 1);
        ui_at(r, 1 + lw + width_n(buf + st, pos - st));
        ui_put("\033[?25h");
        ui_end();

        k = ui_key(-1);
        len = strlen(buf);
        k &= ~K_PASTE;
        if (k == K_ENTER) { ok = true; break; }
        if (k == K_ESC || k == CTRL('c')) break;
        n = 0;                         /* tyle bajtów usuwamy od pos */
        switch (k) {
        case K_LEFT: pos = char_before(buf, pos); edited = false; break;
        case K_RIGHT: pos += char_len(buf + pos); edited = false; break;
        case K_HOME: case CTRL('a'): pos = 0; edited = false; break;
        case K_END: case CTRL('e'): pos = len; edited = false; break;
        case K_BACK: st = char_before(buf, pos); n = pos - st; pos = st; break;
        case K_DEL: n = char_len(buf + pos); break;
        case CTRL('u'): n = pos; pos = 0; break;
        case CTRL('k'): n = len - pos; break;
        case CTRL('w'):
            for (st = pos; st && buf[st - 1] == ' '; st--);
            while (st && buf[st - 1] != ' ') st--;
            n = pos - st;
            pos = st;
            break;
        case K_RESIZE: if (ui_redraw) ui_redraw(); continue;
        default:
            if (k >= 32 && k < K_UP) {
                uint8_t b[4];
                int c = utf8_put(k, b);
                if (len + c < size) {
                    memmove(buf + pos + c, buf + pos, len - pos + 1);
                    memcpy(buf + pos, b, c);
                    pos += c;
                }
            } else edited = false;
        }
        if (n) memmove(buf + pos, buf + pos + n, len - pos - n + 1);
        if (edited && changed) changed();
    }
    ui_put("\033[?25l");
    memcpy(ui_fd, fds, sizeof fds);
    return ok;
}

/* ------------------------------------------------------------ procesy */

static void child_setup(void)
{
    if (masked) sigprocmask(SIG_SETMASK, &normal, NULL);
    signal(SIGPIPE, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
}

bool proc_start(Proc *p, const char *const *argv, int errfd)
{
    int io[2], z;

    proc_kill(p);
    if (pipe(io)) return false;
    if (!(p->pid = fork())) {
        child_setup();
        setsid();
        z = open("/dev/null", O_RDWR);
        dup2(z, 0);
        dup2(io[1], 1);
        dup2(errfd >= 0 ? errfd : z, 2);
        for (z = 3; z < 64; z++) close(z);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(io[1]);
    if (p->pid < 0) { close(io[0]); p->pid = 0; return false; }
    fcntl(io[0], F_SETFL, O_NONBLOCK);
    fcntl(io[0], F_SETFD, FD_CLOEXEC);
    p->fd = io[0];
    return true;
}

static void proc_reap(Proc *p, bool stop)
{
    if (p->fd > 0) close(p->fd);
    p->fd = 0;
    if (p->pid <= 0) return;
    if (stop && kill(-p->pid, SIGKILL)) kill(p->pid, SIGKILL);
    while (waitpid(p->pid, &p->status, 0) < 0 && errno == EINTR);
    p->pid = 0;
}

bool proc_read(Proc *p)
{
    size_t max = p->max ? p->max : (size_t)256 << 20;

    if (p->fd <= 0) return true;
    for (;;) {
        ssize_t k;
        if (p->cap - p->n < 65536) p->buf = xrealloc(p->buf, p->cap = p->cap ? p->cap * 2 : 1 << 17);
        k = read(p->fd, p->buf + p->n, p->cap - p->n - 1);
        if (k > 0) p->n += k;
        p->buf[p->n] = 0;
        if (p->n > max) { proc_reap(p, true); p->status = 0; return true; }
        if (k > 0 || (k < 0 && errno == EINTR)) continue;
        if (k < 0 && errno == EAGAIN) return false;
        break;
    }
    proc_reap(p, false);
    return true;
}

void proc_kill(Proc *p)
{
    proc_reap(p, true);
    free(p->buf);
    p->buf = NULL;
    p->n = p->cap = 0;
    p->status = 0;
}

bool proc_ok(const Proc *p) { return WIFEXITED(p->status) && !WEXITSTATUS(p->status); }

/* Z ułamkami sekundy: dwie zmiany w tej samej sekundzie to też zmiana. */
bool same_time(const struct stat *a, const struct stat *b)
{
#ifdef __APPLE__
#define st_mtim st_mtimespec
#endif
    return a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec && a->st_ino == b->st_ino;
}

bool in_path(const char *prog)
{
    const char *p = getenv("PATH");
    char b[2048];

    while (p && *p) {
        size_t n = strcspn(p, ":");
        snprintf(b, sizeof b, "%.*s/%s", (int)n, p, prog);
        if (!access(b, X_OK)) return true;
        p += n;
        while (*p == ':') p++;
    }
    return false;
}

bool run_text(const char *const *argv, char *out_, size_t n)
{
    Proc p = { 0 };
    bool ok;

    if (!proc_start(&p, argv, -1)) return false;
    fcntl(p.fd, F_SETFL, 0);
    while (!proc_read(&p));
    ok = proc_ok(&p);
    snprintf(out_, n, "%s", p.buf ? p.buf : "");
    proc_kill(&p);
    return ok;
}

void detach(const char *const *argv)
{
    pid_t pid = fork();

    if (!pid) {
        int z;
        child_setup();
        if (fork()) _exit(0);
        setsid();
        z = open("/dev/null", O_RDWR);
        dup2(z, 0);
        dup2(z, 1);
        dup2(z, 2);
        for (z = 3; z < 64; z++) close(z);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (pid > 0) while (waitpid(pid, NULL, 0) < 0 && errno == EINTR);
}

int ui_run(const char *const *argv)
{
    struct sigaction sa = { .sa_handler = on_signal };
    int st = 0;
    pid_t pid;

    ui_stop();
    signal(SIGINT, SIG_IGN);           /* Ctrl+C ma zakończyć tylko tamten program */
    signal(SIGQUIT, SIG_IGN);
    if (!(pid = fork())) {
        child_setup();
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (pid > 0) while (waitpid(pid, &st, 0) < 0 && errno == EINTR);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGQUIT, SIG_DFL);
    screen_on();
    return pid < 0 ? 127 : WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

void ui_run_error(const char *prog, int st)
{
    if (st == 127) ui_say("Nie można uruchomić programu %s. Sprawdź, czy jest zainstalowany.", prog);
    else if (st) ui_say("%s zakończył się błędem (kod %d).", prog, st);
}

/* -------------------------------------------------------------- obrazy */

/* Pyta terminal o protokół graficzny i o wspólną pamięć. */
void img_init(void)
{
    char name[64], b[96];
    int64_t end = now_ms() + 700;
    int fd;

    if (getenv("TMUX") || getenv("STY")) return;
    snprintf(name, sizeof name, "/piorko-test-%d", (int)getpid());
    if ((fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600)) >= 0) {
        if (!ftruncate(fd, 4)) {
            b[b64_encode((uint8_t *)name, strlen(name), b)] = 0;
            ui_fmt("\033_Ga=q,i=1,s=1,v=1,f=32,t=s;%s\033\\", b);
        }
        close(fd);
    }
    ui_put("\033_Ga=q,i=2,s=1,v=1,f=32,t=d;AAAAAA==\033\\\033[c");
    flush();
    while (!got_da && now_ms() < end && !quit) {
        struct timeval tv = { 0, 50000 };
        fd_set r;
        ssize_t n;
        FD_ZERO(&r);
        FD_SET(0, &r);
        if (select(1, &r, NULL, NULL, &tv) <= 0) continue;
        if ((n = read(0, in + inn, sizeof in - inn)) <= 0) break;
        inn += n;
        take_replies();
    }
    shm_unlink(name);
}

void img_load(Img *im, const char *src, int w, int h, const char *seek, const char *filter)
{
    static unsigned count;
    char vf[400], file[4200];
    const char *a[24];
    int n = 0;

    img_drop(im);
    if (w < 1 || h < 1) return;
    snprintf(vf, sizeof vf, "%s%sscale=w='min(iw,%d)':h='min(ih,%d)':force_original_aspect_ratio=decrease",
             filter ? filter : "", filter ? "," : "", w, h);
    snprintf(file, sizeof file, "%s%s", strstr(src, "://") ? "" : "file:", src);
    a[n++] = "ffmpeg"; a[n++] = "-nostdin"; a[n++] = "-v"; a[n++] = "error";
    if (seek) { a[n++] = "-ss"; a[n++] = seek; }
    a[n++] = "-i"; a[n++] = file;
    a[n++] = "-map"; a[n++] = "0:v:0"; a[n++] = "-frames:v"; a[n++] = "1";
    a[n++] = "-vf"; a[n++] = vf;
    a[n++] = "-pix_fmt"; a[n++] = "rgba"; a[n++] = "-c:v"; a[n++] = "pam";
    a[n++] = "-f"; a[n++] = "image2pipe"; a[n++] = "-";
    a[n] = NULL;
    im->id = ((unsigned)getpid() << 8 | (++count & 255)) & 0xffffff;
    im->state = proc_start(&im->proc, a, -1) ? IMG_LOADING : IMG_FAIL;
}

bool img_read(Img *im)
{
    char *hdr;

    if (im->state != IMG_LOADING || !proc_read(&im->proc)) return false;
    im->state = IMG_FAIL;
    if ((hdr = strstr(im->proc.buf, "ENDHDR\n")) && im->proc.buf < hdr &&
        sscanf(im->proc.buf, "P7 WIDTH %d HEIGHT %d", &im->w, &im->h) == 2 && im->w > 0 && im->h > 0) {
        im->px = (uint8_t *)hdr + 7;
        if ((size_t)im->w * im->h * 4 <= im->proc.n - (im->px - (uint8_t *)im->proc.buf)) im->state = IMG_OK;
    }
    if (im->state == IMG_FAIL) proc_kill(&im->proc);
    return true;
}

/* Wysyła piksele; what to początek polecenia, np. "a=t". */
static void send_pixels(const Img *im, const char *what)
{
    static unsigned count;
    size_t size = (size_t)im->w * im->h * 4;
    char name[64], b[4200];

    if (img_shm) {
        int fd;
        uint8_t *m;
        snprintf(name, sizeof name, "/piorko-%d-%u", (int)getpid(), ++count);
        if ((fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600)) >= 0) {
            if (!ftruncate(fd, size) && (m = mmap(NULL, size, PROT_WRITE, MAP_SHARED, fd, 0)) != MAP_FAILED) {
                memcpy(m, im->px, size);
                munmap(m, size);
                close(fd);
                b[b64_encode((uint8_t *)name, strlen(name), b)] = 0;
                ui_fmt("\033_G%s,i=%u,f=32,s=%d,v=%d,t=s,q=2;%s\033\\", what, im->id, im->w, im->h, b);
                return;
            }
            close(fd);
            shm_unlink(name);
        }
    }
    ui_fmt("\033_G%s,i=%u,f=32,s=%d,v=%d,q=2,m=1;", what, im->id, im->w, im->h);
    for (size_t k = 0; k < size; k += 3072) {
        size_t n = MIN(size - k, 3072);
        if (k) ui_fmt("\033_Gm=1,q=2;");
        out(b, b64_encode(im->px + k, n, b));
        ui_put("\033\\");
    }
    ui_put("\033_Gm=0,q=2;\033\\");
}

void img_show(Img *im, int row, int col)
{
    if (im->state != IMG_OK || !img_ok) return;
    if (im->epoch != epoch) {
        send_pixels(im, "a=t");
        im->epoch = epoch;
        im->shown = false;
    }
    if (im->shown && im->row == row && im->col == col) return;
    ui_at(row, col);
    ui_fmt("\033_Ga=p,i=%u,p=1,C=1,q=2\033\\", im->id);
    im->shown = true;
    im->row = row;
    im->col = col;
}

void img_hide(Img *im)
{
    if (im->shown && im->epoch == epoch) ui_fmt("\033_Ga=d,d=i,i=%u,q=2\033\\", im->id);
    im->shown = false;
}

void img_drop(Img *im)
{
    if (im->state == IMG_OK && im->epoch == epoch) ui_fmt("\033_Ga=d,d=I,i=%u,q=2\033\\", im->id);
    proc_kill(&im->proc);
    im->state = IMG_NONE;
    im->shown = false;
    im->epoch = 0;
    im->px = NULL;
}

void img_inline(Img *im)
{
    if (im->state != IMG_OK) return;
    send_pixels(im, "a=T");
    ui_put("\n");
    flush();
}
