/* SPDX-License-Identifier: GPL-3.0-only */
/* pk-muzyka - odtwarzacz lokalnej muzyki.
 *
 * Gra mpv uruchomiony w tle; ten program tylko nim steruje przez gniazdo,
 * więc można go zamknąć klawiszem z, a muzyka gra dalej. */
#include "tui.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "tags.h"

typedef struct { char *path, *title, *artist, *album; } Song;      /* title == NULL: nieczytane */

static Song *song;
static int nsong, *view, nview, sel, top, tagged;
static char filter[200], root[4096];
static int sock = -1;
static bool background;                /* zostaw muzykę po wyjściu */
static char in[1 << 16];               /* odpowiedzi mpv */
static size_t inn;

static struct {
    char path[4096], title[300], artist[200], album[200];
    double pos, len, vol;
    bool paused, idle, mute, shuffle, all, one;
} now = { .idle = true, .vol = 100 };

static Img cover;
static char cover_of[4096];
static int cover_try, bar_row, bar_col, bar_w, list_rows;

/* ---------------------------------------------------------- biblioteka */

static void add(const char *path)
{
    if (strchr(path, '\n')) return;    /* nie da się zapisać na liście m3u */
    song = xrealloc(song, (nsong + 1) * sizeof *song);
    song[nsong++] = (Song){ .path = xstrdup(path) };
}

static void scan(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    struct stat st;
    char b[4096];

    if (!d) return;
    while ((e = readdir(d))) {
        bool is_dir = e->d_type == DT_DIR, file = e->d_type == DT_REG;
        if (e->d_name[0] == '.' || snprintf(b, sizeof b, "%s/%s", dir, e->d_name) >= (int)sizeof b) continue;
        if (e->d_type == DT_UNKNOWN) {
            if (lstat(b, &st)) continue;
            is_dir = S_ISDIR(st.st_mode);
            file = S_ISREG(st.st_mode);
        }
        if (e->d_type == DT_LNK) file = !stat(b, &st) && S_ISREG(st.st_mode);
        if (is_dir && depth < 24) scan(b, depth + 1);
        else if (file && has_ext(e->d_name, audio_ext)) add(b);
    }
    closedir(d);
}

static int by_path(const void *a, const void *b) { return name_cmp(((const Song *)a)->path, ((const Song *)b)->path); }

/* Czyta znaczniki; bez nich tytułem jest nazwa pliku, a albumem katalog. */
static void tag(Song *s)
{
    char b[300], *p;
    const char *base = strrchr(s->path, '/');
    Tags t;

    if (s->title) return;
    read_tags(s->path, &t);
    snprintf(b, sizeof b, "%s", base ? base + 1 : s->path);
    if ((p = strrchr(b, '.'))) *p = 0;
    s->title = xstrdup(t.title[0] ? t.title : b);
    s->artist = xstrdup(t.artist);
    if (!t.album[0] && base) {
        const char *q = base;
        while (q > s->path && q[-1] != '/') q--;
        snprintf(t.album, sizeof t.album, "%.*s", (int)(base - q), q);
    }
    s->album = xstrdup(t.album);
}

static void refilter(void)
{
    int keep = nview && sel < nview ? view[sel] : -1;
    char b[1000];

    view = xrealloc(view, nsong * sizeof *view);
    nview = sel = 0;
    for (int i = 0; i < nsong; i++) {
        const Song *s = &song[i];
        if (filter[0]) {
            snprintf(b, sizeof b, "%s %s %s %s", s->title ? s->title : "", s->artist ? s->artist : "",
                     s->album ? s->album : "", s->path + MIN(strlen(root), strlen(s->path)));
            if (!text_match(b, filter)) continue;
        }
        if (i == keep) sel = nview;
        view[nview++] = i;
    }
}

/* Katalog z muzyką według ustawień XDG. */
static void music_dir(char *out, size_t n)
{
    static const char *const names[] = { "Muzyka", "Music" };
    char b[1200], line[1200];
    struct stat st;
    FILE *f;

    snprintf(b, sizeof b, "%s/.config/user-dirs.dirs", home_dir());
    if ((f = fopen(b, "r"))) {
        while (fgets(line, sizeof line, f)) {
            char *p = strstr(line, "XDG_MUSIC_DIR=\""), *e;
            if (!p || line[0] == '#') continue;
            p += 15;
            if ((e = strchr(p, '"'))) *e = 0;
            if (!strncmp(p, "$HOME", 5)) snprintf(out, n, "%s%s", home_dir(), p + 5); else snprintf(out, n, "%s", p);
            if (!stat(out, &st) && S_ISDIR(st.st_mode) && strcmp(out, home_dir())) { fclose(f); return; }
        }
        fclose(f);
    }
    for (int i = 0; i < LEN(names); i++) {
        snprintf(out, n, "%s/%s", home_dir(), names[i]);
        if (!stat(out, &st) && S_ISDIR(st.st_mode)) return;
    }
}

/* ---------------------------------------------------------------- mpv */

static void send_line(const char *s)
{
    size_t n = strlen(s);

    while (sock >= 0 && n) {
        ssize_t k = write(sock, s, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { close(sock); sock = -1; return; }
        s += k;
        n -= k;
    }
}

/* Wysyła polecenie; treść to elementy tablicy JSON. */
__attribute__((format(printf, 1, 2))) static void cmd(const char *fmt, ...)
{
    char a[9000], b[9100];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(a, sizeof a, fmt, ap);
    va_end(ap);
    snprintf(b, sizeof b, "{\"command\":[%s]}\n", a);
    send_line(b);
}

static bool try_connect(const char *path)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };

    if (strlen(path) >= sizeof a.sun_path) die("za długa ścieżka gniazda: %s", path);
    strcpy(a.sun_path, path);
    if ((sock = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) return false;
    if (!connect(sock, (struct sockaddr *)&a, sizeof a)) {
        fcntl(sock, F_SETFD, FD_CLOEXEC);
        return true;
    }
    close(sock);
    sock = -1;
    return false;
}

/* Od którego utworu listy zacząć. Nie wystarczy playlist-play-index: świeżo uruchomiony
 * mpv po wczytaniu skryptów wraca na początek listy i zagrałby nie ten utwór. */
static void start_at(int i) { cmd("\"set_property\",\"options/playlist-start\",%d", i); }

static void on_line(const char *s)
{
    char event[40], name[60], val[32];
    const char *v = json_get(s, "data");
    int k;

    switch ((int)json_num(json_get(s, "request_id"), 0)) {
    case 77: now.pos = json_num(v, now.pos); return;
    case 78:
        if ((k = (int)json_num(v, 0)) > 0) cmd("\"playlist-move\",%d,0", k);
        start_at(0);
        return;
    }
    if (!json_str(json_get(s, "event"), event, sizeof event) || strcmp(event, "property-change")) return;
    if (!json_str(json_get(s, "name"), name, sizeof name)) return;
    if (!strcmp(name, "path")) { json_str(v, now.path, sizeof now.path); now.pos = 0; }
    else if (!strcmp(name, "media-title")) json_str(v, now.title, sizeof now.title);
    else if (!strcmp(name, "metadata/by-key/Artist")) json_str(v, now.artist, sizeof now.artist);
    else if (!strcmp(name, "metadata/by-key/Album")) json_str(v, now.album, sizeof now.album);
    else if (!strcmp(name, "duration")) now.len = json_num(v, 0);
    else if (!strcmp(name, "volume")) now.vol = json_num(v, now.vol);
    else if (!strcmp(name, "pause")) now.paused = json_num(v, 0);
    else if (!strcmp(name, "mute")) now.mute = json_num(v, 0);
    else if (!strcmp(name, "idle-active")) now.idle = json_num(v, 0);
    else if (!strcmp(name, "user-data/piorko/losowo")) now.shuffle = json_num(v, 0);
    else if (!strncmp(name, "loop-", 5)) {
        /* wartością bywa false albo napis "inf" */
        bool on = json_str(v, val, sizeof val) ? strcmp(val, "no") != 0 : json_num(v, 0) != 0;
        if (name[5] == 'f') now.one = on; else now.all = on;
    }
}

static void read_mpv(void)
{
    ssize_t k = read(sock, in + inn, sizeof in - inn - 1);
    char *s = in, *e;

    if (k <= 0) {
        if (k < 0 && errno == EINTR) return;
        close(sock);
        sock = -1;
        now.idle = true;
        now.path[0] = 0;
        ui_say("Odtwarzacz został zamknięty.");
        return;
    }
    in[inn += k] = 0;
    for (; (e = strchr(s, '\n')); s = e + 1) { *e = 0; on_line(s); }
    inn -= s - in;
    memmove(in, s, inn);
    if (inn == sizeof in - 1) inn = 0;
}

/* Łączy się z działającym odtwarzaczem albo (start) uruchamia nowy. */
static bool attach(bool start)
{
    static const char *const watch[] = { "pause", "path", "media-title", "metadata/by-key/Artist", "metadata/by-key/Album",
        "duration", "volume", "mute", "loop-playlist", "loop-file", "idle-active", "user-data/piorko/losowo" };
    /* Te skrypty mpv odtwarzaczowi w tle nie służą, a zajmują 8 MB. Podajemy je w pliku,
     * bo opcję, której dana wersja mpv nie zna, pominie; w wierszu poleceń by się zakończył. */
    static const char light[] = "osc=no\nytdl=no\nload-stats-overlay=no\nload-console=no\nload-select=no\nload-positioning=no\n";
    char path[1200], opt[1300], conf[1300];
    FILE *f;
    const char *a[] = { "mpv", "--idle=yes", "--no-video", "--no-terminal", "--force-window=no",
        "--gapless-audio=weak", "--no-resume-playback", opt, NULL, NULL };

    if (sock >= 0) return true;
    snprintf(path, sizeof path, "%s/piorko-muzyka.sock", runtime_dir());
    snprintf(opt, sizeof opt, "--input-ipc-server=%s", path);
    if (!try_connect(path)) {
        if (!start) return false;
        snprintf(conf, sizeof conf, "--include=%s/piorko-muzyka.conf", runtime_dir());
        if ((f = fopen(conf + 10, "w")) && fputs(light, f) >= 0 && !fclose(f)) a[LEN(a) - 2] = conf;
        detach(a);
        for (int i = 0; i < 300 && !try_connect(path); i++) usleep(10000);
        if (sock < 0) { ui_say("Nie udało się uruchomić mpv."); return false; }
    }
    inn = 0;
    for (int i = 0; i < LEN(watch); i++) cmd("\"observe_property\",%d,\"%s\"", i + 1, watch[i]);
    return true;
}

/* Miesza listę. Bieżący utwór idzie na początek, żeby zagrały też wszystkie inne;
 * przenosi go on_line(), gdy mpv odpowie, gdzie się znalazł. */
static void shuffle(void)
{
    cmd("\"playlist-shuffle\"");
    send_line("{\"command\":[\"get_property\",\"playlist-pos\"],\"request_id\":78}\n");
}

/* Gra wybrany utwór, a po nim resztę widocznej listy. */
static void play(void)
{
    char list[1200], q[2400];
    FILE *f;

    if (!nview || !attach(true)) return;
    snprintf(list, sizeof list, "%s/piorko-muzyka.m3u", runtime_dir());
    if (!(f = fopen(list, "w"))) { ui_say("%s: %s", list, strerror(errno)); return; }
    for (int i = 0; i < nview; i++) fprintf(f, "%s\n", song[view[i]].path);
    if (fclose(f)) { ui_say("%s: %s", list, strerror(errno)); return; }
    json_put(q, sizeof q, list);
    start_at(sel);
    cmd("\"loadlist\",%s,\"replace\"", q);
    if (now.shuffle) shuffle();
    cmd("\"set_property\",\"pause\",false");
}

/* --------------------------------------------------------------- ekran */

static void load_cover(void)
{
    static const char *const names[] = { "cover.jpg", "folder.jpg", "front.jpg", "cover.png", "Cover.jpg", "Folder.jpg" };
    char b[4200];
    const char *base = strrchr(now.path, '/');
    int size = 5 * ui_ch;

    if (!img_ok) return;
    if (strcmp(cover_of, now.path)) {
        snprintf(cover_of, sizeof cover_of, "%s", now.path);
        cover_try = 0;
        img_drop(&cover);
        if (now.path[0]) img_load(&cover, now.path, size, size, NULL, NULL);
        return;
    }
    if (!now.path[0] || !base || cover.state != IMG_FAIL) return;
    while (cover_try < LEN(names)) {   /* bez okładki w pliku: szukaj w katalogu */
        snprintf(b, sizeof b, "%.*s/%s", (int)(base - now.path), now.path, names[cover_try++]);
        if (!access(b, R_OK)) { img_load(&cover, b, size, size, NULL, NULL); return; }
    }
}

static void draw_player(int row)
{
    bool pic = img_ok && cover.state == IMG_OK && ui_cols >= 50;
    int col = pic ? (5 * ui_ch + ui_cw - 1) / ui_cw + 3 : 1, w = ui_cols - col - 1, fill;
    char a[20], b[20], line[500];

    for (int r = 0; r < 5; r++) { ui_at(row + r, 0); ui_put("\033[0m\033[K"); }
    if (pic) img_show(&cover, row, 1); else img_hide(&cover);
    if (now.idle || !now.path[0]) {
        ui_at(row + 1, col);
        ui_sgr("2");
        ui_text("Nic nie gra. Enter odtwarza wybrany utwór.", w);
        bar_w = 0;
        return;
    }
    ui_at(row, col);
    ui_sgr("1");
    ui_text(now.title, w);
    ui_at(row + 1, col);
    ui_sgr("0");
    snprintf(line, sizeof line, "%s%s%s", now.artist, now.artist[0] && now.album[0] ? "  •  " : "", now.album);
    ui_text(line, w);
    fmt_time(now.pos, a, sizeof a);
    fmt_time(now.len, b, sizeof b);
    bar_row = row + 3;
    bar_col = col + 3 + (int)strlen(a) + 1;
    bar_w = MAX(0, w - 5 - (int)strlen(a) - (int)strlen(b));
    fill = now.len > 0 ? (int)MAX(0, MIN((double)bar_w, bar_w * now.pos / now.len)) : 0;
    ui_at(bar_row, col);
    ui_put(now.paused ? "\033[0;33m‖  " : "\033[0;32m▶  ");
    ui_fmt("\033[0m%s \033[36m", a);
    for (int i = 0; i < fill; i++) ui_put("━");
    ui_put("\033[0;2m");
    for (int i = fill; i < bar_w; i++) ui_put("─");
    ui_fmt("\033[0m %s", b);
    ui_at(row + 4, col);
    ui_sgr("2");
    snprintf(line, sizeof line, "głośność %.0f%%%s%s%s", now.vol, now.mute ? " (wyciszona)" : "",
             now.shuffle ? "  •  losowo" : "", now.one ? "  •  powtarza utwór" : now.all ? "  •  powtarza listę" : "");
    ui_text(line, w);
}

static void draw(void)
{
    char info[100], head[300];
    int wt = ui_cols - 2, wa = 0, wb = 0;

    list_rows = MAX(1, ui_rows - 9);
    top = ui_scroll(top, sel, list_rows, nview);
    if (ui_cols >= 60) { wa = ui_cols / 4; wt -= wa + 1; }
    if (ui_cols >= 90) { wb = ui_cols / 4; wt -= wb + 1; }
    ui_begin();
    snprintf(head, sizeof head, "Muzyka%s%s", filter[0] ? "  szukaj: " : "", filter);
    if (nview == nsong) snprintf(info, sizeof info, "utwory: %d", nsong);
    else snprintf(info, sizeof info, "utwory: %d z %d", nview, nsong);
    ui_header(head, info);
    ui_at(1, 0);
    ui_put("\033[0m\033[K");
    for (int r = 0; r < list_rows; r++) {
        int i = top + r;
        ui_at(2 + r, 0);
        if (i >= nview) {
            ui_sgr("2");
            if (!r) ui_text(nsong ? " Brak pasujących utworów." : " Nie znaleziono muzyki. Podaj katalog: pk-muzyka ~/katalog", ui_cols);
            else ui_text("", ui_cols);
            continue;
        }
        Song *s = &song[view[i]];
        bool on = !now.idle && !strcmp(s->path, now.path);
        tag(s);
        ui_sgr(i == sel ? "7" : on ? "1;32" : "0");
        ui_put(on ? "▶" : " ");
        ui_text(s->title, wt);
        if (wa) { ui_put(" "); ui_text(s->artist, wa); }
        if (wb) { ui_put(" "); ui_text(s->album, wb); }
        ui_put(" ");
    }
    ui_at(2 + list_rows, 0);
    ui_put("\033[0m\033[K");
    if (ui_rows >= 12) draw_player(ui_rows - 6);
    ui_footer("`Enter` graj  `spacja` pauza  `n p` utwór  `← →` przewiń  `/` szukaj  `q` koniec  `+ -` głośność  `z` w tle  `l` losowo  `r` powtarzaj");
    ui_end();
}

static void on_filter(void) { refilter(); draw(); }

static void bye(void)
{
    if (sock >= 0 && !background) cmd("\"quit\"");
}

static void toggle_shuffle(void)
{
    if (!attach(false)) { now.shuffle = !now.shuffle; return; }
    cmd("\"set_property\",\"user-data/piorko/losowo\",%s", now.shuffle ? "false" : "true");
    if (now.shuffle) cmd("\"playlist-unshuffle\""); else shuffle();
}

/* bez powtarzania -> lista -> jeden utwór */
static void cycle_repeat(void)
{
    if (!attach(true)) return;
    cmd("\"set_property\",\"loop-playlist\",%s", !now.all && !now.one ? "\"inf\"" : "\"no\"");
    cmd("\"set_property\",\"loop-file\",%s", now.all ? "\"inf\"" : "\"no\"");
}

int main(int argc, char **argv)
{
    char one[4096] = "", b[4096];
    struct stat st;
    int64_t next = 0;

    ui_init("pk-muzyka");
    if (argc > 1 && argv[1][0] == '-' && strcmp(argv[1], "--")) die("użycie: pk-muzyka [katalog|plik]...");
    if (!in_path("mpv")) die("potrzebny jest program mpv");
    if (argc > 1 && !strcmp(argv[1], "--")) { argv++; argc--; }
    if (argc < 2) { music_dir(root, sizeof root); scan(root, 0); }
    for (int i = 1; i < argc; i++) {
        if (!realpath(argv[i], b) || stat(b, &st)) die("nie ma pliku %s", argv[i]);
        if (S_ISDIR(st.st_mode)) { snprintf(root, sizeof root, "%s", b); scan(b, 0); continue; }
        if (argc > 2) { add(b); continue; }
        /* jeden plik: zagraj go i wczytaj resztę katalogu */
        snprintf(one, sizeof one, "%s", b);
        *strrchr(b, '/') = 0;
        snprintf(root, sizeof root, "%s", b);
        scan(b[0] ? b : "/", 24);
    }
    if (argc > 2) root[0] = 0;
    if (one[0]) {                      /* plik o nietypowym rozszerzeniu też ma zagrać */
        bool found = false;
        for (int i = 0; i < nsong; i++) found |= !strcmp(song[i].path, one);
        if (!found) add(one);
    }
    qsort(song, nsong, sizeof *song, by_path);
    refilter();
    for (int i = 0; one[0] && i < nview; i++) if (!strcmp(song[view[i]].path, one)) sel = i;

    ui_redraw = draw;
    ui_start();
    atexit(bye);                       /* przed ui_stop, więc wysyła jeszcze polecenie */
    img_init();
    attach(false);
    if (one[0]) play();

    for (;;) {
        int k, wait = -1;
        bool live = sock >= 0 && !now.idle && !now.paused;
        load_cover();
        ui_fd[0] = sock;
        ui_fd[1] = cover.proc.fd;
        draw();
        if (live && (wait = (int)(next - now_ms())) < 0) wait = 0;
        if (filter[0] == 0 && tagged < nsong) wait = wait < 0 ? 1 : MIN(wait, 1);
        k = ui_key(wait);
        if (live && now_ms() >= next) {
            send_line("{\"command\":[\"get_property\",\"time-pos\"],\"request_id\":77}\n");
            next = now_ms() + 500;
        }
        if (k == K_TIMEOUT) {
            /* w wolnej chwili czytaj znaczniki, żeby szukanie znało tytuły */
            int64_t end = now_ms() + 15;
            while (tagged < nsong && now_ms() < end) tag(&song[tagged++]);
            continue;
        }
        if (k == K_FD) {
            if (ui_ready[0]) read_mpv();
            if (ui_ready[1]) img_read(&cover);
            continue;
        }
        if (k != 'g' && ui_move(k, &sel, nview, list_rows)) continue;
        switch (k) {
        case 'q': case CTRL('c'): return 0;
        case 'z': background = true; return 0;
        case K_ENTER: play(); break;
        case ' ': if (now.idle) play(); else cmd("\"cycle\",\"pause\""); break;
        case 'n': case '>': cmd("\"playlist-next\""); break;
        case 'p': case '<': cmd("\"playlist-prev\""); break;
        case K_RIGHT: cmd("\"seek\",5"); next = 0; break;
        case K_LEFT: cmd("\"seek\",-5"); next = 0; break;
        case K_SHIFT | K_RIGHT: cmd("\"seek\",60"); next = 0; break;
        case K_SHIFT | K_LEFT: cmd("\"seek\",-60"); next = 0; break;
        case '+': case '=': cmd("\"add\",\"volume\",5"); break;
        case '-': cmd("\"add\",\"volume\",-5"); break;
        case 'm': cmd("\"cycle\",\"mute\""); break;
        case 's': cmd("\"stop\""); break;
        case 'l': toggle_shuffle(); break;
        case 'r': cycle_repeat(); break;
        case 'g':                      /* pokaż to, co gra */
            for (int i = 0; i < nview; i++) if (!strcmp(song[view[i]].path, now.path)) sel = i;
            break;
        case '/':
            while (tagged < nsong) tag(&song[tagged++]);
            if (!ui_prompt(0, "Szukaj:", filter, sizeof filter, on_filter)) { filter[0] = 0; refilter(); }
            break;
        case K_ESC: filter[0] = 0; refilter(); break;
        case K_RESIZE: cover_of[0] = 0; break;
        case K_CLICK: case K_DCLICK:
            if (bar_w > 0 && ui_my == bar_row && ui_mx >= bar_col && ui_mx < bar_col + bar_w) {
                cmd("\"seek\",%.2f,\"absolute-percent\"", (ui_mx - bar_col + .5) * 100 / bar_w);
                next = 0;
            } else if (ui_my >= 2 && ui_my < 2 + list_rows && top + ui_my - 2 < nview) {
                sel = top + ui_my - 2;
                if (k == K_DCLICK) play();
            }
        }
    }
}
