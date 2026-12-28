/* SPDX-License-Identifier: GPL-3.0-only */
/* pk-pliki - przeglądarka plików z podglądem tekstu, zdjęć i filmów.
 * Usuwanie przenosi do kosza, a kopiowanie nigdy nie nadpisuje. */
#include "tui.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct {
    char *name;
    struct stat st;
    bool known, dir, link, mark;
} Ent;

enum { BY_NAME, BY_SIZE, BY_TIME, BY_EXT };
static const char *const sort_name[] = { "nazwa", "rozmiar", "data", "rozszerzenie" };

static Ent *ent;
static int nent, *view, nview, sel, top, sort_by, list_w, rows;
static bool hidden;
static char cwd[PATH_MAX], filter[200];
static struct stat cwd_st;
static char **clip;                    /* ścieżki do wklejenia */
static int nclip;
static bool cut;

/* Podgląd wybranego pliku. */
static struct { char path[PATH_MAX]; Proc proc; Img img; char *text; bool media, wanted; } pv;

static Ent *cur(void) { return sel < nview ? &ent[view[sel]] : NULL; }

/* ----------------------------------------------------------- katalog */

static void know(Ent *e)
{
    if (e->known) return;
    e->known = true;
    if (lstat(e->name, &e->st)) return;
    e->link = S_ISLNK(e->st.st_mode);
    if (e->link) stat(e->name, &e->st);
    e->dir = S_ISDIR(e->st.st_mode);
}

static int cmp(const void *pa, const void *pb)
{
    const Ent *a = pa, *b = pb;
    int r = 0;

    if (a->dir != b->dir) return a->dir ? -1 : 1;
    if (sort_by == BY_SIZE && !a->dir) r = (a->st.st_size < b->st.st_size) - (a->st.st_size > b->st.st_size);
    if (sort_by == BY_TIME) r = (a->st.st_mtime < b->st.st_mtime) - (a->st.st_mtime > b->st.st_mtime);
    if (sort_by == BY_EXT && !a->dir) {
        const char *x = strrchr(a->name, '.'), *y = strrchr(b->name, '.');
        r = name_cmp(x ? x : "", y ? y : "");
    }
    return r ? r : name_cmp(a->name, b->name);
}

static void refilter(const char *select)
{
    view = xrealloc(view, nent * sizeof *view);
    nview = 0;
    for (int i = 0; i < nent; i++) {
        if (filter[0] && !text_match(ent[i].name, filter)) continue;
        if (select && !strcmp(select, ent[i].name)) sel = nview;
        view[nview++] = i;
    }
    sel = MAX(0, MIN(sel, nview - 1));
}

static void load(const char *select)
{
    char keep[NAME_MAX + 1] = "";
    char **marks = NULL;
    int nmark = 0;
    struct dirent *d;
    DIR *dir;

    if (!select && cur()) { snprintf(keep, sizeof keep, "%s", cur()->name); select = keep; }
    for (int i = 0; i < nent; i++) {
        if (ent[i].mark) { marks = xrealloc(marks, (nmark + 1) * sizeof *marks); marks[nmark++] = ent[i].name; }
        else free(ent[i].name);
    }
    nent = 0;
    stat(".", &cwd_st);
    if ((dir = opendir("."))) {
        while ((d = readdir(dir))) {
            Ent e = { 0 };
            if (!strcmp(d->d_name, ".") || !strcmp(d->d_name, "..") || (!hidden && d->d_name[0] == '.')) continue;
            e.name = xstrdup(d->d_name);
            e.dir = d->d_type == DT_DIR;
            if (d->d_type == DT_LNK || d->d_type == DT_UNKNOWN || sort_by == BY_SIZE || sort_by == BY_TIME) know(&e);
            if (!(nent & (nent - 1))) ent = xrealloc(ent, MAX(nent * 2, 16) * sizeof *ent);
            ent[nent++] = e;
        }
        closedir(dir);
    } else ui_say("%s: %s", cwd, strerror(errno));
    qsort(ent, nent, sizeof *ent, cmp);
    for (int i = 0; i < nmark; i++) {
        for (int k = 0; k < nent; k++) if (!strcmp(marks[i], ent[k].name)) ent[k].mark = true;
        free(marks[i]);
    }
    free(marks);
    refilter(select);
}

static void go(const char *dir, const char *select)
{
    if (chdir(dir)) { ui_say("%s: %s", dir, strerror(errno)); return; }
    if (!getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, "?");
    for (int i = 0; i < nent; i++) ent[i].mark = false;
    filter[0] = 0;
    sel = top = 0;
    load(select ? select : "");
}

static void go_up(void)
{
    char base[NAME_MAX + 1], *slash = strrchr(cwd, '/');

    if (!slash || !slash[1]) return;
    snprintf(base, sizeof base, "%s", slash + 1);
    go("..", base);
}

/* ------------------------------------------------------------ podgląd */

/* Wynik ffprobe (klucz=wartość) po ludzku. */
static char *media_text(char *s)
{
    static const char *const label[] = { "Tytuł", "Wykonawca", "Album" };
    char kind[20] = "", codec[40] = "", tag[3][300] = { "" }, out[1200] = "", t[24];
    int w = 0, h = 0;
    bool whole = false;                /* opis całego pliku, a nie jednej ścieżki */
    size_t n = 0;

    for (char *line = strtok(s, "\n"); line; line = strtok(NULL, "\n")) {
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "codec_name")) snprintf(codec, sizeof codec, "%s", v);
        else if (!strcmp(line, "codec_type")) {
            snprintf(kind, sizeof kind, "%s", v);
            if (!strcmp(kind, "audio")) n += snprintf(out + n, sizeof out - n, "Dźwięk: %s\n", codec);
        } else if (!strcmp(line, "width")) w = atoi(v);
        else if (!strcmp(line, "height")) {
            h = atoi(v);
            n += snprintf(out + n, sizeof out - n, "Obraz: %d × %d, %s\n", w, h, codec);
        } else if (!strcmp(line, "duration")) {
            whole = true;
            if (*v < '0' || *v > '9') continue;
            fmt_time(atof(v), t, sizeof t);
            n += snprintf(out + n, sizeof out - n, "Czas: %s\n", t);
        } else if (!strncasecmp(line, "TAG:", 4)) {
            /* w plikach Ogg tytuł należy do ścieżki; tytuły ścieżek filmu pomijamy */
            int i = !strcasecmp(line + 4, "title") ? 0 : !strcasecmp(line + 4, "artist") ? 1 : 2;
            if (whole || !w) snprintf(tag[i], sizeof tag[i], "%s", v);
        }
        if (n >= sizeof out) break;
    }
    for (int i = 0; i < LEN(label) && n < sizeof out; i++)
        if (tag[i][0]) n += snprintf(out + n, sizeof out - n, "%s: %s\n", label[i], tag[i]);
    return xstrdup(out);
}

static int by_str(const void *a, const void *b) { return name_cmp(*(char *const *)a, *(char *const *)b); }

static char *dir_text(const char *name)
{
    DIR *d = opendir(name);
    struct dirent *e;
    char **list = NULL, *s;
    int n = 0;
    size_t len = 1, k = 0;

    if (!d) return xstrdup(strerror(errno));
    while (n < 5000 && (e = readdir(d))) {
        char b[NAME_MAX + 2];
        if (e->d_name[0] == '.' && (!hidden || !e->d_name[1] || !strcmp(e->d_name, ".."))) continue;
        snprintf(b, sizeof b, "%s%s", e->d_name, e->d_type == DT_DIR ? "/" : "");
        list = xrealloc(list, (n + 1) * sizeof *list);
        list[n++] = xstrdup(b);
        len += strlen(b) + 1;
    }
    closedir(d);
    if (n) qsort(list, n, sizeof *list, by_str);
    s = xrealloc(NULL, len + 40);
    for (int i = 0; i < n; i++) { k += snprintf(s + k, len - k, "%s\n", list[i]); free(list[i]); }
    if (!n) strcpy(s, "(pusty katalog)");
    free(list);
    return s;
}

static char *file_text(const char *name)
{
    char *b;
    ssize_t n;
    int fd = open(name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

    if (fd < 0) return xstrdup(strerror(errno));
    b = xrealloc(NULL, 16385);
    n = read(fd, b, 16384);
    close(fd);
    b[MAX(n, 0)] = 0;
    if (n > 0 && memchr(b, 0, n)) strcpy(b, "(plik binarny)");
    if (n == 0) strcpy(b, "(pusty plik)");
    return b;
}

static void preview_drop(void)
{
    pv.path[0] = 0;
    pv.wanted = false;
    img_drop(&pv.img);
    proc_kill(&pv.proc);
    free(pv.text);
    pv.text = NULL;
}

static void preview_load(void)
{
    static const struct { const char *ext, *cmd[8]; } tools[] = {
        { "pdf", { "pdftotext", "-l", "5", "-layout", "@", "-" } },
        { "zip jar apk epub odt ods odp docx xlsx pptx", { "unzip", "-l", "@" } },
        { "tar tgz txz tbz2 gz xz bz2 zst 7z rar iso deb rpm cbz cbr", { "bsdtar", "-tf", "@" } },
        { "tar tgz txz tbz2", { "tar", "-tf", "@" } },
    };
    Ent *e = cur();
    int w = (ui_cols - list_w - 3) * ui_cw, h = (rows - 6) * ui_ch;
    char p[NAME_MAX + 3];

    pv.wanted = false;
    if (!e) return;
    know(e);
    pv.proc.max = 1 << 16;
    pv.media = false;
    snprintf(p, sizeof p, "./%s", e->name);
    if (e->dir) { pv.text = dir_text(p); return; }
    if (!S_ISREG(e->st.st_mode)) { pv.text = xstrdup(e->link ? "(zerwane dowiązanie)" : "(plik specjalny)"); return; }
    if (has_ext(p, image_ext)) {
        img_load(&pv.img, p, w, h, NULL, NULL);
        if (!img_ok) pv.text = xstrdup("(zdjęcie; ten terminal nie pokazuje obrazów)");
        return;
    }
    if (has_ext(p, video_ext) || has_ext(p, audio_ext)) {
        const char *a[] = { "ffprobe", "-v", "error", "-show_entries",
            "format=duration:format_tags=title,artist,album:stream=codec_name,codec_type,width,height:stream_tags=title,artist,album",
            "-of", "default=nw=1", p, NULL };
        proc_start(&pv.proc, a, -1);
        pv.media = true;
        img_load(&pv.img, p, w, h, has_ext(p, video_ext) ? "3" : NULL, NULL);
        return;
    }
    for (int i = 0; i < LEN(tools); i++) {
        const char *a[8];
        int n = 0;
        if (!has_ext(p, tools[i].ext) || !in_path(tools[i].cmd[0])) continue;
        for (; tools[i].cmd[n]; n++) a[n] = !strcmp(tools[i].cmd[n], "@") ? p : tools[i].cmd[n];
        a[n] = NULL;
        proc_start(&pv.proc, a, -1);
        return;
    }
    pv.text = file_text(p);
}

/* Zgłasza potrzebę podglądu; wczytuje go główna pętla po krótkiej ciszy. */
static void preview_want(void)
{
    char p[PATH_MAX];
    Ent *e = cur();

    if (list_w == ui_cols || !e) { if (pv.path[0]) preview_drop(); return; }
    if (snprintf(p, sizeof p, "%s/%s", cwd, e->name) >= (int)sizeof p || !strcmp(p, pv.path)) return;
    preview_drop();
    snprintf(pv.path, sizeof pv.path, "%s", p);
    pv.wanted = true;
}

/* --------------------------------------------------------------- ekran */

static const char *colour(const Ent *e)
{
    if (e->dir) return "1;34";
    if (S_ISLNK(e->st.st_mode)) return "31";     /* zerwane dowiązanie */
    if (has_ext(e->name, image_ext) || has_ext(e->name, video_ext)) return "35";
    if (has_ext(e->name, audio_ext)) return "36";
    if (has_ext(e->name, "zip tar gz xz bz2 zst 7z rar tgz iso deb rpm")) return "31";
    return e->known && e->st.st_mode & 0111 ? "32" : "0";
}

static void draw_preview(void)
{
    int col = list_w + 2, w = ui_cols - col - 1, r = 2, end = 2 + rows;

    for (int k = 2; k < end; k++) { ui_at(k, list_w); ui_put("\033[0;2m│\033[0m\033[K"); }
    if (pv.img.state == IMG_OK) {
        img_show(&pv.img, 2, col);
        r += (pv.img.h + ui_ch - 1) / ui_ch + 1;
    }
    if (pv.text) {
        const char *s = pv.text;
        ui_sgr("0");
        while (*s && r < end) {
            size_t n = strcspn(s, "\n"), k = 0;
            char b[800];
            for (size_t i = 0; i < n && k + 8 < sizeof b; i++) {
                if (s[i] == '\t') do b[k++] = ' '; while (k % 4);
                else if (s[i] != '\r') b[k++] = s[i];
            }
            b[k] = 0;
            ui_at(r++, col);
            ui_text(b, w);
            s += n + (s[n] == '\n');
        }
    }
}

static void status_line(void)
{
    char b[600] = "", right[80], size[24], date[40], fr[24];
    struct statvfs v;
    Ent *e = cur();
    int marks = 0, r;

    for (int i = 0; i < nent; i++) marks += ent[i].mark;
    if (e) {
        static const char bits[] = "rwxrwxrwx";
        static char owner[64];
        static uid_t uid;
        char mode[12] = "-";
        know(e);
        if (!owner[0] || uid != e->st.st_uid) {        /* baza użytkowników bywa w sieci */
            struct passwd *pw = getpwuid(uid = e->st.st_uid);
            if (pw) snprintf(owner, sizeof owner, "%s", pw->pw_name); else snprintf(owner, sizeof owner, "%u", (unsigned)uid);
        }
        mode[0] = e->link ? 'l' : e->dir ? 'd' : S_ISREG(e->st.st_mode) ? '-' : '?';
        for (int i = 0; i < 9; i++) mode[1 + i] = e->st.st_mode >> (8 - i) & 1 ? bits[i] : '-';
        fmt_size(e->st.st_size, size, sizeof size);
        strftime(date, sizeof date, "%d.%m.%Y %H:%M", localtime(&e->st.st_mtime));
        snprintf(b, sizeof b, " %s  %s  %s  %s", mode, owner, e->dir ? "katalog" : size, date);
    }
    fr[0] = 0;
    if (!statvfs(".", &v)) fmt_size((double)v.f_bavail * v.f_frsize, fr, sizeof fr);
    if (marks) snprintf(right, sizeof right, "zaznaczone: %d  •  wolne %s ", marks, fr);
    else snprintf(right, sizeof right, "%d/%d  •  wolne %s ", nview ? sel + 1 : 0, nview, fr);
    r = ui_width(right);
    ui_at(ui_rows - 2, 0);
    ui_sgr("2");
    ui_text(b, ui_cols - r);
    ui_text(right, r);
}

static void draw(void)
{
    char head[PATH_MAX + 220], info[80], size[24];
    size_t hl = strlen(home_dir());
    bool in_home = !strncmp(cwd, home_dir(), hl) && (!cwd[hl] || cwd[hl] == '/');

    rows = MAX(1, ui_rows - 4);
    list_w = ui_cols >= 70 ? ui_cols * 45 / 100 : ui_cols;
    top = ui_scroll(top, sel, rows, nview);
    preview_want();
    ui_begin();
    snprintf(head, sizeof head, "%s%s%s%s", in_home ? "~" : "", in_home ? cwd + hl : cwd, filter[0] ? "  szukaj: " : "", filter);
    snprintf(info, sizeof info, "%s%s", hidden ? "ukryte  •  " : "", sort_name[sort_by]);
    ui_header(head, info);
    ui_at(1, 0);
    ui_put("\033[0m\033[K");
    for (int r = 0; r < rows; r++) {
        int i = top + r;
        ui_at(2 + r, 0);
        ui_sgr("0");
        if (i >= nview) { ui_text(!r ? filter[0] ? " Nic nie pasuje." : " (pusty katalog)" : "", list_w); continue; }
        Ent *e = &ent[view[i]];
        char name[NAME_MAX + 2];
        know(e);
        ui_sgr(e->mark ? "1;33" : "0");
        ui_put(e->mark ? "▌" : " ");
        if (i == sel) ui_fmt("\033[0;%s;7m", colour(e)); else ui_sgr(colour(e));
        snprintf(name, sizeof name, "%s%s", e->name, e->dir ? "/" : "");
        if (e->dir) size[0] = 0; else fmt_size(e->st.st_size, size, sizeof size);
        ui_text(name, list_w - 10);
        ui_fmt("%*s ", 8, size);
    }
    if (list_w < ui_cols) draw_preview();
    status_line();
    ui_footer("`Enter` otwórz  `Backspace` w górę  `/` szukaj  `?` pomoc  `q` koniec  `spacja` zaznacz  `y x p` kopiuj/wytnij/wklej  `d` kosz  `r` nazwa  `n` katalog  `e` edytuj");
    ui_end();
}

static void help(void)
{
    static const char *const t[] = {
        "Enter, →      otwórz plik albo katalog", "Backspace, ←  katalog wyżej", "spacja        zaznacz i przejdź niżej",
        "a             zaznacz wszystko albo nic", "y  x  p       kopiuj, wytnij, wklej", "d, Delete     przenieś do kosza",
        "r             zmień nazwę", "n  N          nowy katalog, nowy plik", "e             otwórz w edytorze ($EDITOR)",
        "o             otwórz domyślnym programem (xdg-open)", "!             powłoka w tym katalogu", "/             szukaj, Esc kończy",
        ".             pokaż lub schowaj ukryte", "s             zmień sortowanie", "c             przejdź do podanej ścieżki",
        "~             katalog domowy", "g  G          początek, koniec listy", "q             koniec", NULL };
    int k;

    img_hide(&pv.img);
    do {
        ui_begin();
        ui_header("Pomoc", "");
        for (int r = 1, i = 0; r < ui_rows; r++) {
            ui_at(r, 0);
            ui_put("\033[0m\033[K");
            if (r > 1 && t[i]) { ui_at(r, 2); ui_text(t[i++], ui_cols - 3); }
        }
        ui_end();
        k = ui_key(-1);
    } while (k == K_RESIZE || k == K_FD);
}

/* ---------------------------------------------------------- operacje */

/* Uruchamia cp albo mv i pokazuje, że trwa; Esc przerywa. */
static bool job(const char *what, const char *const *argv)
{
    Proc p = { 0 };
    FILE *err = tmpfile();
    int fds[4], k;
    bool ok = false;
    char b[500] = "";

    if (!proc_start(&p, argv, err ? fileno(err) : -1)) { ui_say("Nie można uruchomić %s.", argv[0]); return false; }
    memcpy(fds, ui_fd, sizeof fds);
    memset(ui_fd, 0, sizeof ui_fd);
    ui_fd[0] = p.fd;
    for (;;) {
        ui_say("%s… (Esc przerywa)", what);
        draw();
        k = ui_key(-1);
        if (k == K_FD && proc_read(&p)) { ok = proc_ok(&p); break; }
        if (k == K_ESC || k == CTRL('c')) { snprintf(b, sizeof b, "przerwano"); break; }
    }
    proc_kill(&p);
    memcpy(ui_fd, fds, sizeof fds);
    ui_say("%s", "");
    if (!ok) {
        if (!b[0] && err) { rewind(err); if (!fgets(b, sizeof b, err)) b[0] = 0; b[strcspn(b, "\n")] = 0; }
        ui_say("%s: %s", what, b[0] ? b : "nie udało się");
    }
    if (err) fclose(err);
    return ok;
}

/* Zaznaczone pliki, a gdy ich nie ma, bieżący. */
static int targets(int *out)
{
    int n = 0;

    for (int i = 0; i < nent; i++) if (ent[i].mark) out[n++] = i;
    if (!n && cur()) out[n++] = view[sel];
    return n;
}

static void copy(bool move)
{
    int *t = xrealloc(NULL, (nent + 1) * sizeof *t), n = targets(t);

    for (int i = 0; i < nclip; i++) free(clip[i]);
    clip = xrealloc(clip, n * sizeof *clip);
    for (nclip = 0; nclip < n; nclip++) {
        const char *name = ent[t[nclip]].name;
        clip[nclip] = xrealloc(NULL, strlen(cwd) + strlen(name) + 2);
        sprintf(clip[nclip], "%s/%s", strcmp(cwd, "/") ? cwd : "", name);
        ent[t[nclip]].mark = false;
    }
    cut = move;
    free(t);
    if (n) ui_say("%s: %d. Przejdź do celu i naciśnij p.", move ? "Do przeniesienia" : "Do skopiowania", n);
}

/* Ile bajtów nazwy zmieści się w max bez przecinania litery. */
static int fit(const char *s, int max)
{
    int n = (int)strlen(s);

    if (n <= max) return n;
    for (n = max; n > 0 && (s[n] & 0xc0) == 0x80; n--);
    return n;
}

/* Nazwa skrócona tak, żeby komunikat pokazał też to, co po niej. */
static const char *brief(const char *name)
{
    static char b[80];
    int n = fit(name, 50);

    snprintf(b, sizeof b, "%.*s%s", n, name, name[n] ? "…" : "");
    return b;
}

/* „plik.txt” zajęty -> „plik (2).txt”; false, gdy ścieżka się nie mieści */
static bool free_name(char *out, size_t size, const char *dir, const char *base)
{
    const char *dot = strrchr(base, '.');
    int len = (int)strlen(base), stem = dot && dot != base && len - (dot - base) < 32 ? (int)(dot - base) : len;
    char tail[64];
    struct stat st;
    int k = snprintf(out, size, "%s/%s", dir, base);

    for (int i = 2; k < (int)size && !lstat(out, &st); i++) {
        int n = snprintf(tail, sizeof tail, " (%d)%s", i, base + stem);
        k = snprintf(out, size, "%s/%.*s%s", dir, fit(base, MIN(stem, NAME_MAX - n)), base, tail);
    }
    return k < (int)size;
}

static void paste(void)
{
    char dst[PATH_MAX], what[NAME_MAX + 40], last[NAME_MAX + 1] = "";
    int done = 0;

    if (!nclip) { ui_say("Najpierw skopiuj (y) albo wytnij (x) pliki."); return; }
    for (int i = 0; i < nclip; i++) {
        const char *src = clip[i], *base = strrchr(src, '/') + 1, *here = strcmp(cwd, "/") ? cwd : "";
        size_t n = strlen(src), dir = base - src - 1;
        bool same = strlen(here) == dir && !strncmp(here, src, dir);
        if (!strncmp(cwd, src, n) && (!cwd[n] || cwd[n] == '/')) {
            ui_say("Nie można wkleić katalogu „%s” do niego samego.", brief(base));
            break;
        }
        if (cut && same) { done++; continue; }
        if (!free_name(dst, sizeof dst, here, base)) { ui_say("%s: %s", brief(base), strerror(ENAMETOOLONG)); break; }
        snprintf(what, sizeof what, "%s „%s”", cut ? "Przenoszę" : "Kopiuję", brief(base));
        if (cut && !rename(src, dst)) done++;
        else if (cut && errno != EXDEV) { ui_say("%s: %s", brief(base), strerror(errno)); break; }
        else {
            const char *mv[] = { "mv", "--", src, dst, NULL }, *cp[] = { "cp", "-Rp", "--", src, dst, NULL };
            if (!job(what, cut ? mv : cp)) break;
            done++;
        }
        snprintf(last, sizeof last, "%s", strrchr(dst, '/') + 1);
    }
    if (done == nclip) ui_say("%s: %d.", cut ? "Przeniesiono" : "Skopiowano", done);
    if (cut) {                         /* po błędzie można wkleić pozostałe */
        for (int i = 0; i < done; i++) free(clip[i]);
        nclip -= done;
        memmove(clip, clip + done, nclip * sizeof *clip);
    }
    load(last[0] ? last : NULL);
}

static void make_dirs(char *path)
{
    for (char *p = path + 1; (p = strchr(p, '/')); p++) { *p = 0; mkdir(path, 0700); *p = '/'; }
    mkdir(path, 0700);
}

/* Przenosi do kosza według specyfikacji freedesktop.org. */
static bool trash(const char *name)
{
    char path[PATH_MAX], can[PATH_MAX], b[PATH_MAX + 300], info[PATH_MAX + 320], base[NAME_MAX + 1], date[40];
    const char *x = getenv("XDG_DATA_HOME"), *rel;
    struct stat a, t;
    time_t now = time(NULL);
    FILE *f;
    int fd = -1;

    /* ucięta ścieżka mogłaby wskazać inny plik */
    if (snprintf(path, sizeof path, "%s/%s", strcmp(cwd, "/") ? cwd : "", name) >= (int)sizeof path) { errno = ENAMETOOLONG; return false; }
    if (lstat(path, &a)) return false;
    if (x && x[0] == '/') snprintf(can, sizeof can, "%s/Trash", x);
    else snprintf(can, sizeof can, "%s/.local/share/Trash", home_dir());
    make_dirs(can);
    rel = path;
    if (stat(can, &t)) return false;
    if (t.st_dev != a.st_dev) {        /* inny dysk: kosz w jego katalogu głównym */
        char up[PATH_MAX], *s;
        size_t keep = 0;
        snprintf(up, sizeof up, "%s", path);
        while ((s = strrchr(up, '/'))) {
            *s = 0;
            if (lstat(up[0] ? up : "/", &t) || t.st_dev != a.st_dev) break;
            keep = s - up;
            if (s == up) break;
        }
        snprintf(can, sizeof can, "%.*s/.Trash-%u", (int)keep, path, (unsigned)getuid());
        rel = path + keep + 1;
        if (mkdir(can, 0700) && errno != EEXIST) return false;
    }
    snprintf(b, sizeof b, "%s/files", can);
    mkdir(b, 0700);
    snprintf(b, sizeof b, "%s/info", can);
    mkdir(b, 0700);
    for (int i = 1; fd < 0; i++) {     /* plik .trashinfo rezerwuje nazwę */
        if (i == 1) snprintf(base, sizeof base, "%.*s", fit(name, 240), name);
        else snprintf(base, sizeof base, "%.*s.%d", fit(name, 230), name, i);
        snprintf(info, sizeof info, "%s/info/%s.trashinfo", can, base);
        fd = open(info, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        if (fd < 0 && errno != EEXIST) return false;
    }
    if (!(f = fdopen(fd, "w"))) { close(fd); unlink(info); return false; }
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", localtime(&now));
    fputs("[Trash Info]\nPath=", f);
    for (const uint8_t *p = (const uint8_t *)rel; *p; p++) {
        if ((*p >= '0' && *p <= '9') || ((*p | 32) >= 'a' && (*p | 32) <= 'z') || strchr("/-_.~", *p)) fputc(*p, f);
        else fprintf(f, "%%%02X", *p);
    }
    fprintf(f, "\nDeletionDate=%s\n", date);
    snprintf(b, sizeof b, "%s/files/%s", can, base);
    if (fclose(f) || rename(path, b)) { int e = errno; unlink(info); errno = e; return false; }
    return true;
}

static void trash_all(void)
{
    int *t = xrealloc(NULL, (nent + 1) * sizeof *t), n = targets(t), done = 0;

    if (n && (n > 1 ? ui_ask("Przenieść do kosza zaznaczone pliki (%d)?", n) : ui_ask("Przenieść do kosza „%s”?", brief(ent[t[0]].name)))) {
        for (int i = 0; i < n; i++) {
            if (!trash(ent[t[i]].name)) { ui_say("%s: %s", brief(ent[t[i]].name), strerror(errno)); break; }
            ent[t[i]].mark = false;
            done++;
        }
        if (done == n) ui_say("Przeniesiono do kosza: %d.", n);
        if (sel + 1 < nview) sel++;    /* po usunięciu zostań w tym samym miejscu */
        else if (sel) sel--;
        load(NULL);
    }
    free(t);
}

static bool good_name(const char *s)
{
    struct stat st;

    if (!s[strspn(s, " ")] || strchr(s, '/') || !strcmp(s, ".") || !strcmp(s, "..")) ui_say("Zła nazwa.");
    else if (!lstat(s, &st)) ui_say("„%s” już istnieje.", s);
    else return true;
    return false;
}

static void rename_cur(void)
{
    char b[NAME_MAX + 1];
    Ent *e = cur();

    if (!e) return;
    snprintf(b, sizeof b, "%s", e->name);
    if (!ui_prompt(-1, "Nowa nazwa:", b, sizeof b, NULL) || !strcmp(b, e->name) || !good_name(b)) return;
    if (rename(e->name, b)) ui_say("%s: %s", brief(b), strerror(errno));
    load(b);
}

static void create(bool dir)
{
    char b[NAME_MAX + 1] = "";
    int fd = 0;

    if (!ui_prompt(-1, dir ? "Nowy katalog:" : "Nowy plik:", b, sizeof b, NULL) || !good_name(b)) return;
    if (dir ? mkdir(b, 0777) : (fd = open(b, O_CREAT | O_EXCL | O_WRONLY, 0666)) < 0) ui_say("%s: %s", brief(b), strerror(errno));
    if (fd > 0) close(fd);
    load(b);
}

static void run_file(const char *prog, const char *opt)
{
    char p[NAME_MAX + 3];
    const char *a[] = { prog, opt ? opt : p, opt ? p : NULL, NULL };

    snprintf(p, sizeof p, "./%s", cur()->name);
    ui_run_error(prog, ui_run(a));
}

static void run_shell(const char *script)
{
    char p[NAME_MAX + 3];
    const char *a[] = { "sh", "-c", script, "sh", p, NULL };

    snprintf(p, sizeof p, "./%s", cur() ? cur()->name : "");
    ui_run_error("sh", ui_run(a));
}

static void open_default(void)
{
    char p[NAME_MAX + 3];
    const char *a[] = { "xdg-open", p, NULL };

    if (!cur()) return;
    if (!in_path("xdg-open")) { ui_say("Brak programu xdg-open."); return; }
    snprintf(p, sizeof p, "./%s", cur()->name);
    detach(a);
    ui_say("Otwieram „%s”…", cur()->name);
}

static void open_cur(void)
{
    Ent *e = cur();

    if (!e) return;
    know(e);
    if (e->dir) go(e->name, NULL);
    else if (!S_ISREG(e->st.st_mode)) ui_say("Tego pliku nie da się otworzyć.");
    else if (has_ext(e->name, image_ext)) run_file("pk-obraz", NULL);
    else if (has_ext(e->name, video_ext)) run_file("pk-wideo", "--");
    else if (has_ext(e->name, audio_ext)) run_file("pk-muzyka", NULL);
    else {
        char p[NAME_MAX + 3], *s;
        snprintf(p, sizeof p, "./%s", e->name);
        s = file_text(p);
        if (strcmp(s, "(plik binarny)")) run_shell("${PAGER:-less} \"$1\""); else open_default();
        free(s);
    }
}

static void on_filter(void) { refilter(NULL); draw(); }

int main(int argc, char **argv)
{
    const char *out = NULL, *start = ".";
    int i;

    ui_init("pk-pliki");
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) out = argv[++i];
        else if (argv[i][0] == '-' && argv[i][1]) die("użycie: pk-pliki [-c plik] [katalog]");
        else start = argv[i];
    }
    if (out && out[0] != '/') die("po -c podaj pełną ścieżkę pliku");
    if (chdir(start)) die("%s: %s", start, strerror(errno));
    if (!getcwd(cwd, sizeof cwd)) die("getcwd: %s", strerror(errno));
    ui_redraw = draw;
    ui_start();
    img_init();
    load(NULL);

    for (;;) {
        struct stat st;
        int k;
        Ent *e;

        draw();
        ui_fd[0] = pv.proc.fd;
        ui_fd[1] = pv.img.proc.fd;
        k = ui_key(pv.wanted ? 40 : 2000);
        if (k == K_TIMEOUT) {
            if (pv.wanted) { preview_load(); continue; }
            if (!stat(".", &st) && !same_time(&st, &cwd_st)) load(NULL);
            continue;
        }
        if (k == K_FD) {
            if (ui_ready[0] && proc_read(&pv.proc)) {
                free(pv.text);
                pv.text = !pv.proc.n ? xstrdup("(brak podglądu)") : pv.media ? media_text(pv.proc.buf) : xstrdup(pv.proc.buf);
                proc_kill(&pv.proc);
            }
            if (ui_ready[1] && img_read(&pv.img) && pv.img.state == IMG_FAIL && !pv.media && !pv.text)
                pv.text = xstrdup("(nie udało się odczytać obrazu)");
            continue;
        }
        e = cur();
        if (ui_move(k, &sel, nview, rows)) continue;
        switch (k) {
        case 'q': case CTRL('c'): {
            FILE *f = out ? fopen(out, "w") : NULL;
            if (f) { fprintf(f, "%s\n", cwd); fclose(f); }
            return 0;
        }
        case K_ENTER: case K_RIGHT: case 'l': open_cur(); break;
        case K_BACK: case K_LEFT: case 'h': go_up(); break;
        case ' ':
            if (e) e->mark = !e->mark;
            if (sel + 1 < nview) sel++;
            break;
        case 'a': {
            bool any = false;
            for (i = 0; i < nent; i++) any |= ent[i].mark;
            for (i = 0; i < nview; i++) ent[view[i]].mark = !any;
            if (any) for (i = 0; i < nent; i++) ent[i].mark = false;
            break;
        }
        case 'y': copy(false); break;
        case 'x': copy(true); break;
        case 'p': case 'v': paste(); break;
        case 'd': case K_DEL: trash_all(); break;
        case 'r': case K_F1 + 1: rename_cur(); break;
        case 'n': create(true); break;
        case 'N': create(false); break;
        case 'e': if (e && !e->dir) run_shell("${VISUAL:-${EDITOR:-vi}} \"$1\""); load(NULL); break;
        case 'o': open_default(); break;
        case '!': run_shell("exec \"${SHELL:-sh}\""); load(NULL); break;
        case '.': hidden = !hidden; load(NULL); break;
        case 's': sort_by = (sort_by + 1) % LEN(sort_name); load(NULL); break;
        case '~': go(home_dir(), NULL); break;
        case 'c': {
            char b[PATH_MAX], full[PATH_MAX + 1100];
            snprintf(b, sizeof b, "%s", cwd);
            if (!ui_prompt(-1, "Ścieżka:", b, sizeof b, NULL)) break;
            if (b[0] == '~') snprintf(full, sizeof full, "%s%s", home_dir(), b + 1); else snprintf(full, sizeof full, "%s", b);
            go(full, NULL);
            break;
        }
        case '/':
            if (!ui_prompt(0, "Szukaj:", filter, sizeof filter, on_filter)) { filter[0] = 0; refilter(e ? e->name : NULL); }
            break;
        case K_ESC: { const char *keep = e ? e->name : NULL; filter[0] = 0; refilter(keep); break; }
        case '?': case K_F1: help(); break;
        case K_RESIZE: preview_drop(); break;
        case K_CLICK: case K_DCLICK:
            if (ui_mx < list_w && ui_my >= 2 && ui_my < 2 + rows && top + ui_my - 2 < nview) {
                sel = top + ui_my - 2;
                if (k == K_DCLICK) open_cur();
            }
        }
    }
}
