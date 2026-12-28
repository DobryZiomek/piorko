/* SPDX-License-Identifier: GPL-3.0-only */
/* Testy analizatora sekwencji i ekranu bez serwera X.
 * Drugą częścią jest próba losowa: te same dane podane w całości i pocięte
 * w przypadkowych miejscach muszą dać ten sam ekran. */
#include "../src/piorko.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

int cw = 8, ch = 16, gfx_n;
static char answer[4096], title[256], clip[256], gfx[256];
static size_t an;
static int failed, checks;

/* ------------------------------------------ zaślepki pozostałych modułów */

void die(const char *fmt, ...) { fprintf(stderr, "die: %s\n", fmt); abort(); }
void *xrealloc(void *p, size_t n) { return realloc(p, n ? n : 1); }
void *xcalloc(size_t n, size_t s) { return calloc(n ? n : 1, s); }
void tty_write(const void *p, size_t n)
{
    n = MIN(n, sizeof answer - 1 - an);
    memcpy(answer + an, p, n);
    answer[an += n] = 0;
}
void x_motion(bool all) { (void)all; }
void x_title(const char *s) { snprintf(title, sizeof title, "%s", s); }
void x_bell(void) {}
void gfx_command(u8 *s, size_t n) { snprintf(gfx, sizeof gfx, "%.*s", (int)n, (char *)s); }
void gfx_scroll(int a, int b, int n, bool p) { (void)a; (void)b; (void)n; (void)p; }
void gfx_clear(int a, int b) { (void)a; (void)b; }
void gfx_reset(bool alt) { (void)alt; }
void sel_clear(void) {}
void sel_touch(int a, int b) { (void)a; (void)b; }
void sel_set(int c, u8 *s, size_t n) { snprintf(clip, sizeof clip, "%d:%.*s", c, (int)n, (char *)s); free(s); }

/* -------------------------------------------------------------- pomocnicze */

static void feed(const char *s) { term_feed((const u8 *)s, strlen(s)); }

static const char *text_of(const Cell *c, int used)
{
    static char b[4][4096];
    static int which;
    char *o = b[which = (which + 1) & 3];
    size_t k = 0;

    for (int x = 0; x < used; x++) {
        u32 cp = c[x] & CP_MASK;
        if (c[x] & A_WDUM) continue;
        k += utf8_put(cp ? cp : ' ', (u8 *)o + k);
    }
    while (k && o[k - 1] == ' ') k--;
    o[k] = 0;
    return o;
}

static const char *row(int y) { return text_of(T.row[y].c, T.row[y].used); }

static const char *hist(int back)      /* 1 = ostatni wiersz historii */
{
    static Cell tmp[1000];
    int used;
    bool w;
    const Cell *c = term_line(T.base - back, tmp, &used, &w);

    return text_of(c, used);
}

static void check(bool ok, const char *what, int line)
{
    checks++;
    if (ok) return;
    failed++;
    printf("test-term.c:%d: %s\n", line, what);
}

static void check_str(const char *got, const char *want, int line)
{
    checks++;
    if (!strcmp(got, want)) return;
    failed++;
    printf("test-term.c:%d: jest \"", line);
    for (const char *p = got; *p; p++) if ((u8)*p < 32) printf("\\x%02x", *p); else putchar(*p);
    printf("\", powinno być \"%s\"\n", want);
}

#define OK(x) check(x, #x, __LINE__)
#define EQ(a, b) check_str(a, b, __LINE__)
#define CUR(x_, y_) check(T.c.x == (x_) && T.c.y == (y_), "kursor " #x_ "," #y_, __LINE__)

static void fresh(int cols, int rows)
{
    feed("\033c\033[3J");
    term_resize(cols, rows);
    feed("\033c\033[3J");
    an = 0;
    answer[0] = 0;
}

static const char *ask(const char *s)
{
    an = 0;
    answer[0] = 0;
    feed(s);
    return answer;
}

/* ----------------------------------------------------------------- testy */

static void test_text(void)
{
    fresh(10, 4);
    feed("abc\r\ndef");
    EQ(row(0), "abc"); EQ(row(1), "def"); CUR(3, 1);
    feed("\rX\bY");
    EQ(row(1), "Yef");

    fresh(10, 4);                      /* zawijanie dopiero przy następnym znaku */
    feed("0123456789");
    CUR(9, 0);
    feed("a");
    EQ(row(1), "a"); OK(T.row[0].wrap); CUR(1, 1);

    fresh(10, 4);
    feed("\033[?7l0123456789abc");
    EQ(row(0), "012345678c"); CUR(9, 0);

    fresh(10, 4);
    feed("zażółć gęślą");
    EQ(row(0), "zażółć gęś"); EQ(row(1), "lą");

    fresh(10, 4);                      /* o + łączący akcent = ó */
    feed("o\xcc\x81z\xcc\x87");
    EQ(row(0), "óż"); CUR(2, 0);

    fresh(6, 3);                       /* szerokie znaki nie są rozcinane */
    feed("abcde日本");
    EQ(row(0), "abcde"); EQ(row(1), "日本"); CUR(4, 1);
    feed("\033[2;2Hx");
    EQ(row(1), " x本");
    feed("\033[2;4Hy");
    EQ(row(1), " x y");

    fresh(10, 3);                      /* błędny UTF-8 */
    feed("a\xff" "b\xe2\x82" "c\xc0\xaf");
    EQ(row(0), "a\xef\xbf\xbd" "b\xef\xbf\xbd" "c\xef\xbf\xbd\xef\xbf\xbd");

    fresh(20, 3);
    feed("a\tb\tc");
    EQ(row(0), "a       b       c");
    feed("\r\033[3g\033[5G\033H\r\tz");
    EQ(row(0), "a   z   b       c");
    feed("\033[Z"); CUR(4, 0);

    fresh(10, 3);                      /* ruch kursora odwołuje oczekujące zawinięcie */
    feed("0123456789\033[Zx");
    EQ(row(0), "01234567x9"); CUR(9, 0);
    fresh(10, 3);
    feed("0123456789\0337");
    term_resize(20, 3);
    CUR(10, 0);
    feed("ab\0338c");
    EQ(row(0), "012345678cab"); CUR(10, 0);

    fresh(10, 3);
    feed("x\033[4b");
    EQ(row(0), "xxxxx");

    fresh(10, 3);
    feed("\033(0lqk\033(Bq\016q\017");
    EQ(row(0), "┌─┐qq");
    feed("\r\n\033)0\016x\017x");
    EQ(row(1), "│x");
}

static void test_cursor(void)
{
    fresh(10, 5);
    feed("\033[3;4H"); CUR(3, 2);
    feed("\033[2A"); CUR(3, 0);
    feed("\033[99B"); CUR(3, 4);
    feed("\033[99C"); CUR(9, 4);
    feed("\033[3D"); CUR(6, 4);
    feed("\033[H"); CUR(0, 0);
    feed("\033[2E"); CUR(0, 2);
    feed("\033[5G\033[F"); CUR(0, 1);
    feed("\033[4d\033[2`"); CUR(1, 3);
    feed("\0337\033[H\0338"); CUR(1, 3);
    feed("\033[2;4r"); CUR(0, 0);
    feed("\033[?6h"); CUR(0, 1);
    feed("\033[99;99H"); CUR(9, 3);
    feed("\033[?6l\033[r"); CUR(0, 0);
}

static void test_edit(void)
{
    fresh(10, 3);
    feed("abcdef\033[3G\033[2@");
    EQ(row(0), "ab  cdef");
    feed("\033[3P");
    EQ(row(0), "abdef");
    feed("\033[2G\033[2X");
    EQ(row(0), "a  ef");
    feed("\033[K");
    EQ(row(0), "a");
    feed("bcdef\033[4G\033[1K");
    EQ(row(0), "    ef");
    feed("\033[2K");
    EQ(row(0), "");
    feed("\rabc\r\033[4hXY\033[4l");
    EQ(row(0), "XYabc");

    fresh(10, 4);
    feed("1\r\n2\r\n3\r\n4\033[2;1H\033[L");
    EQ(row(0), "1"); EQ(row(1), ""); EQ(row(2), "2"); EQ(row(3), "3");
    feed("\033[2M");
    EQ(row(1), "3"); EQ(row(2), "");
    feed("\033[2J");
    EQ(row(0), "");

    fresh(10, 4);
    feed("1\r\n2\r\n3\r\n4\033[2;3r\033[3;1H\n");
    EQ(row(0), "1"); EQ(row(1), "3"); EQ(row(2), ""); EQ(row(3), "4");
    feed("\033[2;1H\033M");
    EQ(row(1), ""); EQ(row(2), "3");
    feed("\033[r\033[S");
    EQ(row(0), ""); EQ(row(1), "3");
    feed("\033[2T");
    EQ(row(3), "3");
    OK(term_history() == 1);           /* tylko pełny region trafia do historii */
}

static void test_colour(void)
{
    u32 f, b;

    fresh(10, 3);
    feed("\033[31;44mA\033[1mB\033[0mC\033[38;5;196mD\033[48;2;1;2;3mE\033[38:2::10:20:30mF\033[7mG\033[m");
    term_colors(T.row[0].c[0], &f, &b); OK(f == T.pal[1] && b == T.pal[4]);
    OK(T.row[0].c[1] & A_BOLD);
    term_colors(T.row[0].c[2], &f, &b); OK(f == T.deffg && b == T.defbg);
    term_colors(T.row[0].c[3], &f, &b); OK(f == 0xff0000 && b == T.defbg);
    term_colors(T.row[0].c[4], &f, &b); OK(f == 0xff0000 && b == 0x010203);
    term_colors(T.row[0].c[5], &f, &b); OK(f == 0x0a141e && b == 0x010203);
    term_colors(T.row[0].c[6], &f, &b); OK(f == 0x010203 && b == 0x0a141e);
    feed("\r\n\033[4:3mu\033[4:0mv\033[58;5;3;1mw\033[22;95mx");
    OK(T.row[1].c[0] & A_ULINE);
    OK(!(T.row[1].c[1] & A_ULINE));
    OK(T.row[1].c[2] & A_BOLD);
    term_colors(T.row[1].c[3], &f, &b); OK(f == T.pal[13]);
    feed("\033[0;42m\033[K");          /* czyszczenie zostawia bieżące tło */
    term_colors(T.row[1].c[9], &f, &b); OK(b == T.pal[2]);

    fresh(10, 3);                      /* dużo różnych par: sprzątanie tablicy */
    for (int i = 0; i < 30000; i++) {
        char s[64];
        snprintf(s, sizeof s, "\033[38;2;%d;%d;7mx", i & 255, i >> 8 & 255);
        feed(s);
    }
    int last = 29999, x = T.c.wrapnext ? T.c.x : T.c.x - 1;
    term_colors(T.row[T.c.y].c[x], &f, &b);
    OK(f == (u32)((last & 255) << 16 | (last >> 8 & 255) << 8 | 7));

    fresh(10, 2);                      /* kolory przeżywają drogę przez historię */
    feed("\033[38;2;9;8;7mabc\033[0;32;1md\033[me\r\n1\r\n2");
    EQ(hist(1), "abcde");
    static Cell tmp[10];
    int used;
    const Cell *c = term_line(T.base - 1, tmp, &used, NULL);
    term_colors(c[1], &f, &b); OK(f == 0x090807);
    OK(c[3] & A_BOLD && !(c[4] & A_BOLD));
}

static void test_history(void)
{
    char b[64];

    fresh(10, 3);
    for (int i = 0; i < 100; i++) { snprintf(b, sizeof b, "w%d\r\n", i); feed(b); }
    OK(term_history() == 98);
    EQ(hist(1), "w97"); EQ(hist(98), "w0"); EQ(hist(50), "w48"); EQ(hist(49), "w49");
    term_resize(10, 6);                /* powiększenie okna oddaje wiersze z historii */
    EQ(row(0), "w95"); EQ(row(4), "w99"); CUR(0, 5);
    OK(term_history() == 95);
    term_resize(10, 3);
    EQ(row(0), "w98"); EQ(hist(1), "w97"); CUR(0, 2);

    term_resize(20, 3);
    for (int i = 0; i < 400000; i++) { /* pierścień wielokrotnie zawinięty */
        snprintf(b, sizeof b, "%d%s\r\n", i, i % 7 ? "" : " żółw");
        feed(b);
    }
    EQ(hist(1), "399997"); EQ(hist(3), "399995"); EQ(hist(2), "399996");
    int n = term_history();
    OK(n > 50000);
    snprintf(b, sizeof b, "%d%s", 399998 - n, (399998 - n) % 7 ? "" : " żół");
    OK(!strncmp(hist(n), b, 6));
    feed("\033[3J");
    OK(term_history() == 0);
}

static void test_screens(void)
{
    fresh(10, 3);
    feed("one\033[?1049h");
    EQ(row(0), ""); OK(T.alt); OK(term_history() == 0);
    feed("\033[Htwo\r\n\n\n\n");
    feed("\033[?1049l");
    EQ(row(0), "one"); CUR(3, 0);
    feed("\033[?1049h");
    term_resize(12, 4);
    feed("\033[?1049l");
    EQ(row(0), "one"); CUR(3, 0);
    feed("\033[5;5H\033c"); CUR(0, 0);
    EQ(row(0), "");
}

static void test_replies(void)
{
    fresh(80, 24);
    EQ(ask("\033[3;5H\033[6n"), "\033[3;5R");
    EQ(ask("\033[5n"), "\033[0n");
    EQ(ask("\033[c"), "\033[?62;22c");
    EQ(ask("\033[?2026$p"), "\033[?2026;2$y");
    EQ(ask("\033[?25$p"), "\033[?25;1$y");
    EQ(ask("\033[?31337$p"), "\033[?31337;0$y");
    EQ(ask("\033[14t"), "\033[4;384;640t");
    EQ(ask("\033[18t"), "\033[8;24;80t");
    EQ(ask("\033]11;?\033\\") + 0, answer);
    OK(!strncmp(answer, "\033]11;rgb:", 9));
    EQ(ask("\033]11;#102030\a\033]11;?\a"), "\033]11;rgb:1010/2020/3030\a");
    EQ(ask("\033]4;1;rgb:ff/00/80\033\\\033]4;1;?\033\\"), "\033]4;1;rgb:ffff/0000/8080\033\\");
    EQ(ask("\033[1;31m\033P$qm\033\\"), "\033P1$r0;1;38:5:1m\033\\");
    EQ(ask("\033[2;5r\033P$qr\033\\"), "\033P1$r2;5r\033\\");
    ask("\033]2;Tytuł\033[1m okna\a");
    EQ(title, "Tytuł");
    ask("\033]0;zwykły\a\033[22t\033]2;inny\a\033[23t");
    EQ(title, "zwykły");
    ask("\033]52;c;WsOzxYJ3\a");
    EQ(clip, "1:Zółw");
    ask("\033_Ga=q,i=1;AAAA\033\\");
    EQ(gfx, "a=q,i=1;AAAA");
    ask("\033]7;file://host/tmp/a%20b\033\\");
    EQ(T.cwd, "/tmp/a b");
}

/* --------------------------------------------------------- próba losowa */

static u32 seed = 1;
static u32 rnd(u32 n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed % n; }

static size_t random_input(u8 *b, size_t max)
{
    static const char *const words[] = { "zażółć ", "abc", "日本語", "o\xcc\x81", "\xf0\x9f\x98\x80", "0123456789ABCDEF",
        "\r\n", "\n", "\t", "\b", "\r", "\033(0", "\033(B", "\016", "\017", "\033M", "\033D", "\0337", "\0338",
        "\033[?1049h", "\033[?1049l", "\033[?7l", "\033[?7h", "\033[4h", "\033[4l", "\033]2;t\a", "\033]0;x\033\\",
        "\033_Ga=T;QUJD\033\\", "\033P$qm\033\\", "\033[?6h", "\033[?6l", "\xc2\x9b" "3m", "\033#8", "\033[3J", "\033[!p" };
    static const char fin[] = "ABCDEFGHIJKLMPSTXZ@`abdefgmrsu";
    size_t n = 0;

    while (n + 80 < max) {
        u32 k = rnd(10);
        if (k < 4) { const char *w = words[rnd(LEN(words))]; memcpy(b + n, w, strlen(w)); n += strlen(w); }
        else if (k < 8) {
            n += sprintf((char *)b + n, "\033[");
            for (u32 i = rnd(4); i; i--) n += sprintf((char *)b + n, "%u%c", rnd(3) ? rnd(12) : rnd(300), rnd(9) ? ';' : ':');
            n += sprintf((char *)b + n, "%u%c", rnd(3) ? rnd(9) : rnd(200), fin[rnd(sizeof fin - 1)]);
        } else if (k == 8) b[n++] = rnd(256);
        else n += sprintf((char *)b + n, "\033[%d8;2;%u;%u;%um", 3 + (int)rnd(2), rnd(256), rnd(256), rnd(256));
    }
    return n;
}

static u64 state(void)
{
    u64 h = 1469598103934665603u;
#define MIX(v) (h = (h ^ (u64)(v)) * 1099511628211u)
    for (int y = 0; y < T.rows; y++) {
        const Row *r = &T.row[y];
        for (int x = 0; x < T.cols; x++) {
            u32 f, b;
            term_colors(r->c[x], &f, &b);
            MIX(r->c[x] & 0x7fffffff); MIX(f); MIX(b);
            if (x >= r->used && r->c[x]) { printf("komórka poza used: %d,%d\n", x, y); exit(1); }
            if (r->c[x] & A_WIDE && (x + 1 >= T.cols || !(r->c[x + 1] & A_WDUM))) { printf("rozcięty szeroki znak: %d,%d\n", x, y); exit(1); }
        }
        MIX(r->wrap);
    }
    for (int k = MIN(term_history(), 60); k; k--) {
        static Cell tmp[1000];
        int used;
        bool w;
        const Cell *c = term_line(T.base - k, tmp, &used, &w);
        for (int x = 0; x < used; x++) {
            u32 f, b;
            term_colors(c[x], &f, &b);
            MIX(c[x] & 0x7fffffff); MIX(f); MIX(b);
        }
        MIX(used); MIX(w);
    }
    if (T.c.wrapnext && T.c.x != T.cols - 1) { printf("zawinięcie poza ostatnią kolumną: %d\n", T.c.x); exit(1); }
    MIX(T.c.x); MIX(T.c.y); MIX(T.c.wrapnext); MIX(T.mode); MIX(T.top); MIX(T.bot); MIX(term_history());
    return h;
}

/* Numer pierwszej próby pozwala dzielić pracę między kilka procesów. */
static void test_random(int first, int rounds)
{
    static u8 b[20000];

    for (int i = first; i < first + rounds; i++) {
        size_t n;
        u64 a, c;
        int cols, rows, c2, r2;
        seed = i * 2654435761u + 1;
        cols = 1 + rnd(40); rows = 1 + rnd(12); c2 = 1 + rnd(40); r2 = 1 + rnd(12);
        n = random_input(b, 200 + rnd(sizeof b - 200));
        fresh(cols, rows);
        term_feed(b, n);
        a = state();
        fresh(cols, rows);
        for (size_t k = 0, s; k < n; k += s) {     /* MIN liczy argumenty dwa razy */
            s = 1 + rnd(7);
            s = MIN(s, n - k);
            term_feed(b + k, s);
        }
        c = state();
        checks++;
        if (a != c) { failed++; printf("próba %d: inny wynik po pocięciu danych (%dx%d)\n", i, cols, rows); }
        term_resize(c2, r2);
        state();
        term_feed(b, n);
        state();
        feed("\030");                  /* przerwij niedokończoną sekwencję */
    }
}

int main(int argc, char **argv)
{
    term_init(80, 24);
    test_text();
    test_cursor();
    test_edit();
    test_colour();
    test_history();
    test_screens();
    test_replies();
    test_random(argc > 2 ? atoi(argv[2]) : 0, argc > 1 ? atoi(argv[1]) : 3000);
    printf("sprawdzeń: %d, błędów: %d\n", checks, failed);
    return failed != 0;
}
