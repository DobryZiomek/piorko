/* SPDX-License-Identifier: GPL-3.0-only */
/* pk-yt - wyszukiwanie i oglądanie filmów z YouTube w terminalu.
 * Szuka yt-dlp, odtwarza mpv, miniatury dekoduje ffmpeg. */
#include "tui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MAX_RESULTS = 40, THUMB_H = 180 };      /* mqdefault.jpg ma 320 × 180 */

typedef struct { char id[32], title[300], channel[120]; double secs, views; bool live; } Video;

static Video vid[MAX_RESULTS];
static int nvid, sel, top;
static char query[300];
static Proc search;
static FILE *errs;                     /* komunikaty yt-dlp */
static size_t parsed;                  /* tyle bajtów wyniku już przeczytaliśmy */
static Img thumb;
static char thumb_id[32];

static const int heights[] = { 0, 360, 480, 720, 1080 };
static int quality;                    /* 0 = według wielkości okna */

static int list_w, img_cols, img_rows;

static int height_now(void)
{
    int px = (ui_rows - 1) * ui_ch;

    if (quality) return heights[quality];
    for (int i = 1; i < LEN(heights); i++) if (heights[i] >= px) return heights[i];
    return heights[LEN(heights) - 1];
}

/* 1234567 -> "1,2 mln" */
static void fmt_views(double v, char *b, size_t n)
{
    static const struct { double div; const char *unit; } u[] = { { 1e9, " mld" }, { 1e6, " mln" }, { 1e3, " tys." }, { 1, "" } };
    char *dot;

    for (int i = 0; i < LEN(u); i++) {
        if (v < u[i].div * .9995) continue;
        snprintf(b, n, u[i].div > 1 && v / u[i].div < 9.95 ? "%.1f%s" : "%.0f%s", v / u[i].div, u[i].unit);
        break;
    }
    if (v < 1) snprintf(b, n, "0");
    if ((dot = strchr(b, '.')) && dot[1] >= '0' && dot[1] <= '9') *dot = ',';
}

static void draw(void)
{
    char info[80], b[500], t[32], v[32];
    int rows = (ui_rows - 3) / 2;

    img_cols = ui_cols >= 90 ? ui_cols * 2 / 5 : 0;
    list_w = ui_cols - img_cols - (img_cols ? 2 : 0);
    img_rows = MIN((THUMB_H + ui_ch - 1) / ui_ch, MIN(img_cols * ui_cw * 9 / 16 / ui_ch, ui_rows - 8));
    top = ui_scroll(top, sel, rows, nvid);

    ui_begin();
    if (quality) snprintf(info, sizeof info, "jakość do %dp", heights[quality]);
    else snprintf(info, sizeof info, "jakość auto (%dp)", height_now());
    snprintf(b, sizeof b, "YouTube%s%s", query[0] ? "  " : "", query);
    ui_header(b, info);
    ui_at(1, 0);
    ui_put("\033[0m\033[K");
    for (int r = 0; r < rows; r++) {
        int i = top + r;
        bool on = i == sel && i < nvid;
        ui_at(2 + r * 2, 0);
        ui_sgr(on ? "1;7" : "1");
        if (i >= nvid) {
            ui_sgr("0");
            ui_text(!i && search.pid ? " Szukam…" : !i ? " Naciśnij / i wpisz, czego szukasz." : "", list_w);
            ui_at(3 + r * 2, 0);
            ui_text("", list_w);
            continue;
        }
        if (vid[i].live) snprintf(t, sizeof t, "na żywo");
        else if (vid[i].secs > 0) fmt_time(vid[i].secs, t, sizeof t);
        else t[0] = 0;
        ui_put(" ");
        ui_text(vid[i].title, list_w - 10);
        ui_fmt("%*s%s ", 8 - ui_width(t), "", t);
        ui_at(3 + r * 2, 0);
        ui_sgr(on ? "7" : "2");
        if (vid[i].views >= 0) {
            fmt_views(vid[i].views, v, sizeof v);
            snprintf(b, sizeof b, " %s  •  %s wyświetleń", vid[i].channel, v);
        } else snprintf(b, sizeof b, " %s", vid[i].channel);
        ui_text(b, list_w);
    }
    for (int r = 2 + rows * 2; r < ui_rows - 1; r++) { ui_at(r, 0); ui_put("\033[0m\033[K"); }
    if (img_cols) {
        int col = list_w + 2, r = 2 + img_rows + 1;
        for (int k = 2; k < ui_rows - 1; k++) { ui_at(k, list_w); ui_put("\033[0m\033[K"); }
        if (nvid && !strcmp(thumb_id, vid[sel].id)) img_show(&thumb, 2, col); else img_hide(&thumb);
        if (nvid && r + 2 < ui_rows) {
            /* pełny tytuł pod miniaturą, najwyżej w trzech wierszach */
            const char *s = vid[sel].title;
            for (int k = 0; k < 3 && *s && r < ui_rows - 2; k++) {
                char line[300];
                const uint8_t *p = (const uint8_t *)s, *e = p + strlen(s), *cut = NULL;
                int w = 0;
                while (p < e) {
                    const uint8_t *q = p;
                    w += cp_width(utf8_next(&p, e));
                    if (w > img_cols - 2) { p = q; break; }
                    if (*q == ' ') cut = q + 1;
                }
                if (p < e && cut) p = cut;
                snprintf(line, sizeof line, "%.*s", (int)(p - (const uint8_t *)s), s);
                ui_at(r++, col);
                ui_sgr("1");
                ui_text(line, img_cols - 2);
                s = (const char *)p;
            }
        }
    } else img_hide(&thumb);
    ui_footer("`Enter` oglądaj  `a` sam dźwięk  `w` w oknie  `/` szukaj  `q` koniec  `j` jakość  `c` kopiuj adres");
    ui_end();
}

static void start_search(void)
{
    char what[400], items[16];
    const char *a[] = { "yt-dlp", "--ignore-config", "--no-warnings", "--flat-playlist", "--lazy-playlist",
        "--playlist-items", items, "--print",
        "%(.{id,title,channel,uploader,duration,view_count,live_status})j", "--", what, NULL };

    nvid = sel = top = 0;
    parsed = 0;
    snprintf(items, sizeof items, "1:%d", MAX_RESULTS);
    if (strstr(query, "://")) snprintf(what, sizeof what, "%s", query);     /* kanał lub lista */
    else snprintf(what, sizeof what, "ytsearch%d:%s", MAX_RESULTS, query);
    if (errs) fclose(errs);
    errs = tmpfile();
    if (!proc_start(&search, a, errs ? fileno(errs) : -1)) ui_say("Nie można uruchomić yt-dlp.");
}

static void add_line(const char *s)
{
    Video *v = &vid[nvid];
    char live[32];

    if (nvid == MAX_RESULTS || !json_str(json_get(s, "id"), v->id, sizeof v->id)) return;
    json_str(json_get(s, "title"), v->title, sizeof v->title);
    if (!json_str(json_get(s, "channel"), v->channel, sizeof v->channel))
        json_str(json_get(s, "uploader"), v->channel, sizeof v->channel);
    v->secs = json_num(json_get(s, "duration"), 0);
    v->views = json_num(json_get(s, "view_count"), -1);
    json_str(json_get(s, "live_status"), live, sizeof live);
    v->live = !strcmp(live, "is_live");
    nvid++;
}

/* Ostatni wiersz komunikatów błędów, bez przedrostka. */
static void show_error(const char *prog)
{
    char b[4096], *s, *e;
    long n;

    b[0] = 0;
    if (errs && !fseek(errs, 0, SEEK_END) && (n = ftell(errs)) > 0) {
        fseek(errs, MAX(0, n - (long)sizeof b + 1), SEEK_SET);
        b[fread(b, 1, sizeof b - 1, errs)] = 0;
    }
    for (e = b + strlen(b); e > b && e[-1] == '\n'; ) *--e = 0;
    s = (s = strrchr(b, '\n')) ? s + 1 : b;
    if (!strncmp(s, "ERROR: ", 7)) s += 7;
    if (*s) ui_say("%s: %s", prog, s);
    else ui_say("%s nie działa. Sprawdź, czy jest zainstalowany.", prog);
}

static void read_search(void)
{
    bool done = proc_read(&search);
    char *s, *e;

    while (search.buf && (e = strchr(s = search.buf + parsed, '\n'))) {
        *e = 0;
        add_line(s);
        parsed = e + 1 - search.buf;
    }
    if (!done) return;
    if (!nvid) { if (proc_ok(&search)) ui_say("Brak wyników."); else show_error("yt-dlp"); }
    proc_kill(&search);
    parsed = 0;
}

static void load_thumb(void)
{
    char url[100];

    if (!img_ok || !img_cols || !nvid || !strcmp(thumb_id, vid[sel].id)) return;
    snprintf(thumb_id, sizeof thumb_id, "%s", vid[sel].id);
    snprintf(url, sizeof url, "https://i.ytimg.com/vi/%s/mqdefault.jpg", vid[sel].id);
    img_load(&thumb, url, (img_cols - 2) * ui_cw, img_rows * ui_ch, NULL, NULL);
}

/* Wersja yt-dlp to data, np. "2026.12.12"; pytamy raz, przy pierwszym filmie. */
static const char *version(void)
{
    static const char *const a[] = { "yt-dlp", "--ignore-config", "--version", NULL };
    static char v[32];

    if (!v[0]) {
        run_text(a, v, sizeof v);
        v[strcspn(v, "\n")] = 0;
        if (!v[0]) strcpy(v, "?");     /* nieznana liczy się jak nowa */
    }
    return v;
}

/* YouTube wymaga silnika JavaScript, a z niego korzysta dopiero ta wersja. */
static bool too_old(void)
{
    return strcmp(version(), "2025.11.12") < 0;
}

/* yt-dlp sam włącza tylko silnik JavaScript deno; inny trzeba mu wskazać. */
static const char *js_engine(void)
{
    if (in_path("deno") || too_old()) return NULL;
    if (in_path("qjs")) return "--ytdl-raw-options-append=js-runtimes=quickjs";
    if (in_path("node")) return "--ytdl-raw-options-append=js-runtimes=node";
    return in_path("bun") ? "--ytdl-raw-options-append=js-runtimes=bun" : NULL;
}

/* how: 'v' w terminalu, 'w' w osobnym oknie, 'a' sam dźwięk */
static int play(const char *url, const char *title, int how)
{
    char fmt[160], t[400];
    const char *a[12], *js = js_engine();
    int n = 0, h = height_now();

    /* VP9 ma pierwszeństwo: obciąża procesor mniej niż H.264, którego Fedora i openSUSE nie mają w całości */
    snprintf(fmt, sizeof fmt, "--ytdl-format=bv*[height<=?%d][vcodec^=vp][dynamic_range=SDR]+ba/"
        "bv*[height<=?%d]+ba/b", h, h);
    snprintf(t, sizeof t, "--force-media-title=%s", title);
    if (how == 'a') {
        a[n++] = "mpv"; a[n++] = "--no-video"; a[n++] = "--ytdl-format=ba/b";
    } else {
        a[n++] = "pk-wideo";
        if (how == 'w') a[n++] = "-w";
        a[n++] = fmt;
    }
    if (js) a[n++] = js;
    if (title) a[n++] = t;
    a[n++] = "--";
    a[n++] = url;
    a[n] = NULL;
    if (how == 'w') { detach(a); return 0; }
    return ui_run(a);
}

/* mpv kończy się błędem, gdy film się nie otworzył. */
static bool too_old_for(int status)
{
    return status && status != 127 && too_old();
}
#define OLD "yt-dlp %s jest pewnie za stary dla YouTube, zainstaluj nowszy."

static void ask(void)
{
    char b[sizeof query];

    snprintf(b, sizeof b, "%s", query);
    if (!ui_prompt(1, "Szukaj:", b, sizeof b, NULL) || !b[strspn(b, " ")]) return;
    snprintf(query, sizeof query, "%s", b);
    start_search();
}

int main(int argc, char **argv)
{
    char url[80];
    bool one;
    int st;

    ui_init("pk-yt");
    for (int i = 1; i < argc; i++) {
        size_t n = strlen(query);
        snprintf(query + n, sizeof query - n, "%s%s", n ? " " : "", argv[i]);
    }
    if (!strcmp(query, "-h") || !strcmp(query, "--help")) {
        puts("użycie: pk-yt [szukany tekst | adres filmu, kanału lub listy]");
        return 0;
    }
    if (!in_path("yt-dlp") || !in_path("mpv")) die("potrzebne są programy yt-dlp i mpv");
    ui_redraw = draw;
    ui_start();
    img_init();
    draw();
    /* adres pojedynczego filmu gramy od razu i kończymy */
    one = strstr(query, "watch?v=") || strstr(query, "youtu.be/") || strstr(query, "/shorts/") || strstr(query, "/live/");
    if (one && !strstr(query, " ")) {
        st = play(query, NULL, 'v');
        if (too_old_for(st)) die(OLD, version());
        return st;
    }
    if (query[0]) start_search(); else { draw(); ask(); }

    for (;;) {
        int k;
        bool want = img_ok && img_cols && nvid && strcmp(thumb_id, vid[sel].id);
        ui_fd[0] = search.fd;
        ui_fd[1] = thumb.proc.fd;
        draw();
        k = ui_key(want ? 120 : -1);   /* miniatura dopiero, gdy wybór się ustali */
        if (k == K_TIMEOUT) { load_thumb(); continue; }
        if (k == K_FD) {
            if (ui_ready[0]) read_search();
            if (ui_ready[1]) img_read(&thumb);
            continue;
        }
        if (nvid) snprintf(url, sizeof url, "https://www.youtube.com/watch?v=%s", vid[sel].id);
        if (k != 'j' && ui_move(k, &sel, nvid, (ui_rows - 3) / 2)) continue;
        switch (k) {
        case 'q': case CTRL('c'): return 0;
        case K_ESC: if (search.pid) proc_kill(&search); break;
        case '/': case 's': ask(); break;
        case 'j': quality = (quality + 1) % LEN(heights); break;
        case K_RESIZE: thumb_id[0] = 0; img_drop(&thumb); break;
        case K_CLICK: case K_DCLICK: {
            int i = top + (ui_my - 2) / 2;
            if (ui_my < 2 || i >= nvid || ui_mx >= list_w) break;
            sel = i;
            if (k == K_CLICK) break;
            snprintf(url, sizeof url, "https://www.youtube.com/watch?v=%s", vid[sel].id);
        }   /* fallthrough */
        case K_ENTER: case 'a': case 'w':
            if (!nvid) break;
            k = k == 'a' || k == 'w' ? k : 'v';
            if (k == 'w') ui_say("Otwieram w osobnym oknie…");
            ui_run_error("mpv", st = play(url, vid[sel].title, k));
            if (too_old_for(st)) ui_say(OLD, version());
            break;
        case 'c':
            if (nvid) {                /* schowek przez OSC 52 */
                char b[160];
                b[b64_encode((uint8_t *)url, strlen(url), b)] = 0;
                ui_fmt("\033]52;c;%s\033\\", b);
                ui_say("Skopiowano %s", url);
            }
            break;
        }
    }
}
