/* SPDX-License-Identifier: GPL-3.0-only */
/* pk-kalendarz - kalendarz z polskimi świętami i wydarzeniami.
 *
 * Wydarzenia leżą w ~/.local/share/piorko/kalendarz.txt, po jednym w wierszu:
 *   2026-12-31 20:00 Sylwester u Ani
 *   1990-05-14 co rok Urodziny Marka
 *   2026-01-05 18:30 co tydzień Basen
 * Plik można edytować ręcznie; nierozpoznane wiersze zostają nietknięte. */
#include "tui.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct { int y, m, d; } Date;
typedef struct {
    Date on;                           /* on.y == 0: zwykły wiersz pliku */
    int min;                           /* minuta doby, -1 = cały dzień */
    char rep;                          /* 'r' co rok, 'm' co miesiąc, 't' co tydzień */
    char *text, *line;
} Event;

static const char *const month[] = { "styczeń", "luty", "marzec", "kwiecień", "maj", "czerwiec",
    "lipiec", "sierpień", "wrzesień", "październik", "listopad", "grudzień" };
static const char *const month_of[] = { "stycznia", "lutego", "marca", "kwietnia", "maja", "czerwca",
    "lipca", "sierpnia", "września", "października", "listopada", "grudnia" };
static const char *const wday[] = { "poniedziałek", "wtorek", "środa", "czwartek", "piątek", "sobota", "niedziela" };
static const char *const wday2[] = { "Pn", "Wt", "Śr", "Cz", "Pt", "So", "Nd" };

static Event *ev;
static int nev, evsel;
static char *file;
static Date cur, today;

/* --------------------------------------------------------------- daty */

static bool leap(int y) { return (y % 4 == 0 && y % 100) || y % 400 == 0; }
static int mdays(int y, int m) { return m == 2 ? 28 + leap(y) : 30 + ((m + (m > 7)) & 1); }

/* Liczba dni od 1970-01-01 i z powrotem (kalendarz gregoriański). */
static long to_days(Date a)
{
    long y = a.y - (a.m <= 2), era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    long doy = (153 * (a.m + (a.m > 2 ? -3 : 9)) + 2) / 5 + a.d - 1;

    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static Date from_days(long z)
{
    long era, doe, yoe, doy, mp;
    Date a;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    a.d = doy - (153 * mp + 2) / 5 + 1;
    a.m = mp < 10 ? mp + 3 : mp - 9;
    a.y = yoe + era * 400 + (a.m <= 2);
    return a;
}

static Date date(int y, int m, int d) { return (Date){ y, m, d }; }
static Date add_days(Date a, long n) { return from_days(to_days(a) + n); }
static int weekday(Date a) { return (int)(((to_days(a) + 3) % 7 + 7) % 7); }    /* 0 = poniedziałek */
static bool valid(Date a) { return a.y >= 1 && a.y <= 9999 && a.m >= 1 && a.m <= 12 && a.d >= 1 && a.d <= mdays(a.y, a.m); }

static Date add_months(Date a, int n)
{
    int k = a.y * 12 + a.m - 1 + n;

    a.y = k / 12;
    a.m = k % 12 + 1;
    a.d = MIN(a.d, mdays(a.y, a.m));
    return a;
}

static int iso_week(Date a)
{
    long thu = to_days(a) - weekday(a) + 3;

    return (int)(thu - to_days(date(from_days(thu).y, 1, 1))) / 7 + 1;
}

static long easter(int y)
{
    int a = y % 19, b = y / 100, c = y % 100, d = b / 4, e = b % 4, f = (b + 8) / 25;
    int g = (b - f + 1) / 3, h = (19 * a + b - d - g + 15) % 30, i = c / 4, k = c % 4;
    int l = (32 + 2 * e + 2 * i - h - k) % 7, m = (a + 11 * h + 22 * l) / 451;
    int n = h + l - 7 * m + 114;

    return to_days(date(y, n / 31, n % 31 + 1));
}

/* Nazwy świąt po przecinku albo NULL; *off mówi, czy to dzień wolny od pracy. */
static const char *holiday(Date a, bool *off)
{
    static char all[200];
    static const struct { int m, d; bool off; int since; const char *name; } fixed[] = {
        { 1, 1, true, 0, "Nowy Rok" }, { 1, 6, true, 2011, "Trzech Króli" },
        { 1, 21, false, 0, "Dzień Babci" }, { 1, 22, false, 0, "Dzień Dziadka" },
        { 2, 14, false, 0, "Walentynki" }, { 3, 8, false, 0, "Dzień Kobiet" },
        { 5, 1, true, 0, "Święto Pracy" }, { 5, 2, false, 2004, "Dzień Flagi" },
        { 5, 3, true, 1990, "Święto Konstytucji 3 Maja" }, { 5, 26, false, 0, "Dzień Matki" },
        { 6, 1, false, 0, "Dzień Dziecka" }, { 6, 23, false, 0, "Dzień Ojca" },
        { 8, 15, true, 0, "Wniebowzięcie NMP, Święto Wojska Polskiego" },
        { 11, 1, true, 0, "Wszystkich Świętych" }, { 11, 2, false, 0, "Zaduszki" },
        { 11, 11, true, 1989, "Święto Niepodległości" }, { 11, 30, false, 0, "Andrzejki" },
        { 12, 6, false, 0, "Mikołajki" }, { 12, 24, false, 0, "Wigilia" },
        { 12, 25, true, 0, "Boże Narodzenie" }, { 12, 26, true, 0, "Drugi dzień Bożego Narodzenia" },
        { 12, 31, false, 0, "Sylwester" },
    };
    static const struct { int off_days; bool off; const char *name; } moving[] = {
        { -52, false, "Tłusty czwartek" }, { -46, false, "Popielec" }, { -7, false, "Niedziela Palmowa" },
        { -2, false, "Wielki Piątek" }, { 0, true, "Wielkanoc" }, { 1, true, "Poniedziałek Wielkanocny" },
        { 49, true, "Zielone Świątki" }, { 60, true, "Boże Ciało" },
    };
    long d = to_days(a) - easter(a.y);
    const char *name[LEN(moving) + LEN(fixed) + 1];
    int n = 0;
    size_t k = 0;

    *off = a.m == 12 && a.d == 24 && a.y >= 2025;      /* Wigilia wolna od 2025 */
    for (int i = 0; i < LEN(moving); i++)
        if (moving[i].off_days == d) { *off |= moving[i].off; name[n++] = moving[i].name; }
    for (int i = 0; i < LEN(fixed); i++)
        if (fixed[i].m == a.m && fixed[i].d == a.d && a.y >= fixed[i].since) { *off |= fixed[i].off; name[n++] = fixed[i].name; }
    if (a.y >= 1996 && (a.m == 3 || a.m == 10) && a.d > 24 && weekday(a) == 6)
        name[n++] = a.m == 3 ? "Początek czasu letniego" : "Koniec czasu letniego";
    for (int i = 0; i < n && k < sizeof all; i++) k += snprintf(all + k, sizeof all - k, "%s%s", i ? ", " : "", name[i]);
    return n ? all : NULL;
}

/* --------------------------------------------------------- wydarzenia */

static bool word(const char **s, const char *w)
{
    size_t n = strlen(w);

    if (strncmp(*s, w, n) || ((*s)[n] && (*s)[n] != ' ')) return false;
    for (*s += n; **s == ' '; ++*s);
    return true;
}

/* Rozpoznaje „10:30 co tydzień Basen”. */
static void parse_text(Event *e, const char *s)
{
    int h, m, n = 0;
    bool more = true;

    e->min = -1;
    e->rep = 0;
    while (*s == ' ') s++;
    while (more) {
        more = false;
        if (e->min < 0 && sscanf(s, "%2d:%2d%n", &h, &m, &n) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60 && (s[n] == ' ' || !s[n])) {
            e->min = h * 60 + m;
            for (s += n; *s == ' '; s++);
            more = true;
        }
        if (!e->rep) {
            if (word(&s, "co rok") || word(&s, "co roku")) e->rep = 'r';
            else if (word(&s, "co miesiąc") || word(&s, "co miesiac")) e->rep = 'm';
            else if (word(&s, "co tydzień") || word(&s, "co tydzien")) e->rep = 't';
            more |= e->rep != 0;
        }
    }
    e->text = xstrdup(s);
}

static bool parse_line(Event *e, const char *s)
{
    int n = 0;

    memset(e, 0, sizeof *e);
    if (sscanf(s, "%4d-%2d-%2d%n", &e->on.y, &e->on.m, &e->on.d, &n) != 3 || (s[n] && s[n] != ' ') || !valid(e->on)) {
        e->on.y = 0;
        e->line = xstrdup(s);
        return false;
    }
    parse_text(e, s + n);
    return true;
}

/* Godzina i powtarzanie, tak jak w pliku. */
static const char *prefix(const Event *e)
{
    static char b[40];
    int n = 0;

    if (e->min >= 0) n = snprintf(b, sizeof b, "%02d:%02d ", e->min / 60, e->min % 60);
    snprintf(b + n, sizeof b - n, "%s", e->rep == 'r' ? "co rok " : e->rep == 'm' ? "co miesiąc " : e->rep == 't' ? "co tydzień " : "");
    return b;
}

static void event_text(const Event *e, char *b, size_t n) { snprintf(b, n, "%s%s", prefix(e), e->text); }

static void push(Event e)
{
    ev = xrealloc(ev, (nev + 1) * sizeof *ev);
    ev[nev++] = e;
}

static void load(void)
{
    char *b = NULL;
    size_t cap = 0;
    FILE *f;
    Event e;

    for (int i = 0; i < nev; i++) { free(ev[i].text); free(ev[i].line); }
    nev = 0;
    if (!(f = fopen(file, "r"))) return;
    while (getline(&b, &cap, f) > 0) {
        b[strcspn(b, "\r\n")] = 0;
        parse_line(&e, b);
        push(e);
    }
    free(b);
    fclose(f);
}

/* Zapis przez plik tymczasowy, żeby awaria nie skasowała kalendarza. */
static bool save(void)
{
    char *tmp = xrealloc(NULL, strlen(file) + 8);
    FILE *f;
    int fd;
    bool ok = true;

    sprintf(tmp, "%s.XXXXXX", file);
    if ((fd = mkstemp(tmp)) < 0 || !(f = fdopen(fd, "w"))) { free(tmp); return false; }
    for (int i = 0; i < nev; i++) {
        const Event *e = &ev[i];
        ok &= (e->on.y ? fprintf(f, "%04d-%02d-%02d %s%s\n", e->on.y, e->on.m, e->on.d, prefix(e), e->text)
                       : fprintf(f, "%s\n", e->line)) >= 0;
    }
    ok &= !fflush(f) && !fsync(fd);
    ok &= !fclose(f);
    if (!ok || rename(tmp, file)) { unlink(tmp); ok = false; }
    free(tmp);
    return ok;
}

/* Zmienia plik pod blokadą i po ponownym odczycie: drugie okno mogło coś
 * dopisać. old == NULL dodaje, new == NULL usuwa. */
static bool change(const Event *old, const char *new_line)
{
    char lock[1200], a[2100], b[2100];
    Event e;
    int fd, i;
    bool ok = false;

    snprintf(lock, sizeof lock, "%s/.kalendarz.lock", data_dir());
    if ((fd = open(lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600)) >= 0) flock(fd, LOCK_EX);
    if (old) event_text(old, a, sizeof a);
    Date on = old ? old->on : (Date){ 0 };
    load();                            /* od tej chwili old jest nieważny */
    for (i = 0; old && i < nev; i++) {
        if (to_days(ev[i].on) != to_days(on) || !ev[i].on.y) continue;
        event_text(&ev[i], b, sizeof b);
        if (!strcmp(a, b)) break;
    }
    if (old && i == nev) errno = ENOENT;
    else if (!new_line) {
        free(ev[i].text);
        memmove(ev + i, ev + i + 1, (--nev - i) * sizeof *ev);
        ok = save();
    } else if (parse_line(&e, new_line)) {
        if (old) { free(ev[i].text); ev[i] = e; } else push(e);
        ok = save();
    } else free(e.line);
    if (fd >= 0) close(fd);
    return ok;
}

static bool occurs(const Event *e, Date a)
{
    long n = to_days(a) - to_days(e->on);

    if (!e->on.y || n < 0) return false;
    switch (e->rep) {
    case 'r': return e->on.m == a.m && MIN(e->on.d, mdays(a.y, a.m)) == a.d;
    case 'm': return MIN(e->on.d, mdays(a.y, a.m)) == a.d;
    case 't': return n % 7 == 0;
    default: return !n;
    }
}

static int by_time(const void *a, const void *b)
{
    const Event *x = &ev[*(const int *)a], *y = &ev[*(const int *)b];

    return x->min != y->min ? x->min - y->min : name_cmp(x->text, y->text);
}

/* Numery wydarzeń danego dnia, od najwcześniejszego. */
static int on_day(Date a, int *list, int max)
{
    int n = 0;

    for (int i = 0; i < nev && n < max; i++) if (occurs(&ev[i], a)) list[n++] = i;
    qsort(list, n, sizeof *list, by_time);
    return n;
}

static void day_text(const Event *e, Date a, char *b, size_t n)
{
    char t[16] = "", old[40] = "";

    if (e->min >= 0) snprintf(t, sizeof t, "%02d:%02d  ", e->min / 60, e->min % 60);
    if (e->rep == 'r' && a.y > e->on.y) snprintf(old, sizeof old, " (%d.)", a.y - e->on.y);
    snprintf(b, n, "%s%s%s", t, e->text, old);
}

/* ------------------------------------------------------------- ekran */

static void set_today(void)
{
    time_t t = time(NULL);
    struct tm *l = localtime(&t);

    today = date(l->tm_year + 1900, l->tm_mon + 1, l->tm_mday);
}

static int grid_h, grid_w;             /* wysokość wiersza i szerokość kolumny siatki */

static void draw_month(int row, int col)
{
    Date first = date(cur.y, cur.m, 1);
    long d0 = to_days(first) - weekday(first), sel = to_days(cur), now = to_days(today);
    int list[32];

    ui_at(row, col);
    ui_sgr("2");
    ui_text("tydz", 5);
    for (int i = 0; i < 7; i++) { ui_sgr(i == 6 ? "31" : "2"); ui_fmt("%*s%s", grid_w - 3, "", wday2[i]); ui_put(" "); }
    for (int w = 0; w < 6; w++) {
        Date monday = from_days(d0 + w * 7);
        int r = row + 1 + w * grid_h;
        bool used = w == 0 || (monday.m == cur.m && monday.y == cur.y);
        for (int k = 0; k < grid_h; k++) { ui_at(r + k, col); ui_sgr("0"); ui_text("", 5 + 7 * grid_w); }
        if (!used) continue;
        ui_at(r, col);
        ui_sgr("2");
        ui_fmt("%3d", iso_week(monday));
        for (int i = 0; i < 7; i++) {
            long z = d0 + w * 7 + i;
            Date a = from_days(z);
            bool off, in = a.m == cur.m;
            const char *h = holiday(a, &off);
            int n = on_day(a, list, LEN(list));
            ui_at(r, col + 5 + i * grid_w + grid_w - 4);
            ui_fmt("\033[0%s%s%sm %2d ", !in ? ";2" : off || i == 6 ? ";31" : i == 5 ? ";36" : h ? ";33" : "",
                   z == now ? ";1;4" : "", z == sel ? ";7" : "", a.d);
            if (n) {
                if (grid_h > 1) ui_at(r + 1, col + 5 + i * grid_w + grid_w - 3);
                else ui_at(r, col + 5 + i * grid_w + grid_w - 1);
                ui_sgr(in ? "32" : "2;32");
                if (grid_h > 1) for (int k = 0; k < MIN(n, 2); k++) ui_put("•");
                else ui_put("•");
            }
        }
    }
}

static void draw_side(int row, int col, int w, int h)
{
    int list[64], n = on_day(cur, list, LEN(list)), r = row, end = row + h;
    char b[600];
    bool off;
    const char *name = holiday(cur, &off);
    long z = to_days(cur), diff = z - to_days(today);

    ui_at(r++, col);
    ui_sgr("1");
    snprintf(b, sizeof b, "%s, %d %s %d", wday[weekday(cur)], cur.d, month_of[cur.m - 1], cur.y);
    ui_text(b, w);
    ui_at(r++, col);
    ui_sgr("2");
    if (diff == 0) snprintf(b, sizeof b, "dziś");
    else if (diff == 1 || diff == -1) snprintf(b, sizeof b, diff > 0 ? "jutro" : "wczoraj");
    else snprintf(b, sizeof b, diff > 0 ? "za %ld dni" : "%ld dni temu", labs(diff));
    ui_text(b, w);
    if (name && r < end) {
        ui_at(r++, col);
        ui_sgr(off ? "31" : "33");
        ui_text(name, w);
    }
    if (r < end) { ui_at(r++, col); ui_sgr("0"); ui_text("", w); }
    evsel = MAX(0, MIN(evsel, n - 1));
    if (!n && r < end) { ui_at(r++, col); ui_sgr("2"); ui_text("Brak wydarzeń.", w); }
    for (int i = MAX(0, evsel - (end - r) + 1); i < n && r < end; i++) {
        ui_at(r++, col);
        ui_sgr(i == evsel ? "7" : "0");
        day_text(&ev[list[i]], cur, b, sizeof b);
        ui_text(b, w);
    }
    if (r + 2 < end) {
        ui_at(r++, col); ui_sgr("0"); ui_text("", w);
        ui_at(r++, col); ui_sgr("1"); ui_text("Następne", w);
        for (long k = z + 1; k < z + 366 && r < end; k++) {
            Date a = from_days(k);
            name = holiday(a, &off);
            n = on_day(a, list, LEN(list));
            for (int i = name ? -1 : 0; i < n && r < end; i++) {      /* -1: święto */
                char t[400];
                if (i >= 0) day_text(&ev[list[i]], a, t, sizeof t);
                snprintf(b, sizeof b, "%s %2d.%02d  %s", wday2[weekday(a)], a.d, a.m, i < 0 ? name : t);
                ui_at(r++, col);
                ui_sgr(i >= 0 ? "0" : off ? "31" : "33");
                ui_text(b, w);
            }
        }
    }
    while (r < end) { ui_at(r++, col); ui_sgr("0"); ui_text("", w); }
}

static void draw(void)
{
    char left[80], right[80];
    bool wide = ui_cols >= 72;
    int rows = ui_rows - 3;

    grid_h = rows >= (wide ? 13 : 20) ? 2 : 1;
    grid_w = wide ? MAX(5, MIN((ui_cols * 6 / 10 - 7) / 7, 8)) : MAX(4, MIN((ui_cols - 6) / 7, 6));
    snprintf(left, sizeof left, "%s %d", month[cur.m - 1], cur.y);
    snprintf(right, sizeof right, "dziś: %d %s %d", today.d, month_of[today.m - 1], today.y);
    ui_begin();
    ui_header(left, right);
    ui_at(1, 0);
    ui_put("\033[0m\033[K");
    draw_month(2, 1);
    if (wide) draw_side(2, 5 + 7 * grid_w + 4, ui_cols - (5 + 7 * grid_w + 5), rows);
    else draw_side(4 + 6 * grid_h, 1, ui_cols - 2, ui_rows - 1 - (4 + 6 * grid_h));
    ui_footer("`strzałki` dzień  `PgUp PgDn` miesiąc  `n` nowe  `e` zmień  `x` usuń  `d` dziś  `q` koniec  `i` idź do daty  `Tab` wybierz");
    ui_end();
}

/* Przyjmuje 2026-12-31, 31.12.2026, 31.12 albo sam dzień. */
static bool parse_date(const char *s, Date *out)
{
    Date a = cur;
    int x, y, z, n;

    while (*s == ' ') s++;
    if (strchr(s, '-') && sscanf(s, "%d-%d-%d", &x, &y, &z) == 3) a = date(x, y, z);
    else if ((n = sscanf(s, "%d.%d.%d", &x, &y, &z)) >= 1) {
        a.d = x;
        if (n > 1) a.m = y;
        if (n > 2) a.y = z;
    } else return false;
    if (!valid(a)) return false;
    *out = a;
    return true;
}

static void edit(bool fresh)
{
    int list[64], n = on_day(cur, list, LEN(list));
    char b[1000] = "", line[1100], label[80];
    Event *e = !fresh && evsel < n ? &ev[list[evsel]] : NULL;
    Date on = cur;

    if (!fresh && !e) { ui_say("Tego dnia nie ma wydarzeń."); return; }
    if (e) { event_text(e, b, sizeof b); on = e->on; }
    snprintf(label, sizeof label, "%d %s:", on.d, month_of[on.m - 1]);
    ui_begin();                        /* podpowiedź nad wierszem edycji */
    ui_at(ui_rows - 2, 0);
    ui_sgr("2");
    ui_text(" Np. 10:30 Dentysta  •  co rok Urodziny Ani  •  18:00 co tydzień Basen", ui_cols);
    ui_end();
    if (!ui_prompt(-1, label, b, sizeof b, NULL) || !b[strspn(b, " ")]) return;
    snprintf(line, sizeof line, "%04d-%02d-%02d %s", on.y, on.m, on.d, b);
    if (!change(e, line)) ui_say("Nie zapisano: %s", strerror(errno));
    else ui_say(fresh ? "Dodano." : "Zapisano zmianę.");
}

static void drop(void)
{
    int list[64], n = on_day(cur, list, LEN(list));

    if (evsel >= n) { ui_say("Tego dnia nie ma wydarzeń."); return; }
    Event *e = &ev[list[evsel]];
    if (!ui_ask("Usunąć „%s”%s?", e->text, e->rep ? " razem ze wszystkimi powtórzeniami" : "")) return;
    if (!change(e, NULL)) ui_say("Nie usunięto: %s", strerror(errno));
    else ui_say("Usunięto.");
}

static void click(void)
{
    int row = ui_my - 3, colx = ui_mx - 1 - 5;
    Date first = date(cur.y, cur.m, 1);

    if (row < 0 || colx < 0 || colx >= 7 * grid_w || row >= 6 * grid_h) return;
    cur = from_days(to_days(first) - weekday(first) + row / grid_h * 7 + colx / grid_w);
    evsel = 0;
}

static int list_events(int days)
{
    int list[64];

    for (int k = 0; k < days; k++) {
        Date a = add_days(today, k);
        bool off;
        const char *h = holiday(a, &off);
        int n = on_day(a, list, LEN(list));
        if (h) printf("%04d-%02d-%02d %s  %s\n", a.y, a.m, a.d, wday2[weekday(a)], h);
        for (int i = 0; i < n; i++) {
            char b[600];
            day_text(&ev[list[i]], a, b, sizeof b);
            printf("%04d-%02d-%02d %s  %s\n", a.y, a.m, a.d, wday2[weekday(a)], b);
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    struct stat st = { 0 }, seen = { 0 };
    char path[1100];

    ui_init("pk-kalendarz");
    snprintf(path, sizeof path, "%s/kalendarz.txt", data_dir());
    if (!(file = realpath(path, NULL))) file = xstrdup(path);      /* dowiązanie ma zostać dowiązaniem */
    set_today();
    cur = today;
    load();
    if (argc > 1 && !strcmp(argv[1], "-l")) return list_events(argc > 2 ? MAX(atoi(argv[2]), 1) : 14);
    if (argc == 4 && !strcmp(argv[1], "-a")) {
        char line[1100];
        Date a;
        if (!parse_date(argv[2], &a)) die("zła data: %s", argv[2]);
        snprintf(line, sizeof line, "%04d-%02d-%02d %s", a.y, a.m, a.d, argv[3]);
        if (!change(NULL, line)) die("nie zapisano: %s", strerror(errno));
        return 0;
    }
    if (argc > 1 && (argv[1][0] == '-' || !parse_date(argv[1], &cur)))
        die("użycie: pk-kalendarz [data] | -l [dni] | -a data \"[GG:MM] [co rok|co miesiąc|co tydzień] opis\"");

    ui_redraw = draw;
    ui_start();
    for (;;) {
        int list[64], n;
        char b[32] = "";
        Date old = cur;
        draw();
        int k = ui_key(30000);
        set_today();
        switch (k) {
        case 'q': case CTRL('c'): return 0;
        case K_LEFT: case 'h': cur = add_days(cur, -1); break;
        case K_RIGHT: case 'l': cur = add_days(cur, 1); break;
        case K_UP: case 'k': cur = add_days(cur, -7); break;
        case K_DOWN: case 'j': cur = add_days(cur, 7); break;
        case K_PGUP: case K_WHEELUP: case '[': cur = add_months(cur, -1); break;
        case K_PGDN: case K_WHEELDN: case ']': cur = add_months(cur, 1); break;
        case '<': case K_SHIFT | K_PGUP: cur = add_months(cur, -12); break;
        case '>': case K_SHIFT | K_PGDN: cur = add_months(cur, 12); break;
        case K_HOME: cur.d = 1; break;
        case K_END: cur.d = mdays(cur.y, cur.m); break;
        case 'd': case 't': cur = today; break;
        case 'n': case 'a': edit(true); break;
        case 'e': edit(false); break;
        case K_ENTER: edit(!on_day(cur, list, LEN(list))); break;
        case 'x': case K_DEL: drop(); break;
        case K_TAB: if ((n = on_day(cur, list, LEN(list)))) evsel = (evsel + 1) % n; break;
        case 'i': case '/':
            if (ui_prompt(-1, "Data:", b, sizeof b, NULL) && !parse_date(b, &cur)) ui_say("Nie rozumiem daty: %s", b);
            break;
        case K_CLICK: click(); break;
        case K_DCLICK: click(); edit(true); break;
        }
        if (cur.y < 1 || cur.y > 9999) cur = old;
        if (to_days(cur) != to_days(old)) evsel = 0;
        if (!stat(file, &st) && !same_time(&st, &seen)) { seen = st; load(); }
    }
}
