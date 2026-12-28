/* SPDX-License-Identifier: GPL-3.0-only */
/* pk-obraz - przeglądarka zdjęć w terminalu; z opcją -i wypisuje obraz
 * w miejscu kursora. Dekoduje ffmpeg. */
#include "tui.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

static char **file;
static int nfile, cur, turn;           /* turn: obrót co 90 stopni */
static double zoom, px = .5, py = .5;  /* zoom 0 = dopasuj do okna */
static int real_w, real_h;             /* wymiary oryginału, 0 = nieznane */
static Img img, next;                  /* stare zdjęcie zostaje na ekranie, aż wczyta się nowe */
static bool ready;

static void add(const char *path)
{
    file = xrealloc(file, (nfile + 1) * sizeof *file);
    file[nfile++] = xstrdup(path);
}

static int by_name(const void *a, const void *b) { return name_cmp(*(char *const *)a, *(char *const *)b); }

static void add_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int first = nfile;
    char b[4200];

    if (!d) return;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || !has_ext(e->d_name, image_ext)) continue;
        snprintf(b, sizeof b, "%s/%s", dir, e->d_name);
        add(b);
    }
    closedir(d);
    qsort(file + first, nfile - first, sizeof *file, by_name);
}

/* Pojedynczy plik: dołącz sąsiadów z katalogu, żeby dało się przeglądać. */
static void neighbours(void)
{
    char dir[4200], *slash;
    char *one = file[0];

    snprintf(dir, sizeof dir, "%s", one);
    if ((slash = strrchr(dir, '/'))) *slash = 0; else snprintf(dir, sizeof dir, ".");
    if (!dir[0]) snprintf(dir, sizeof dir, "/");
    nfile = 0;
    add_dir(dir);
    for (cur = 0; cur < nfile; cur++) {
        const char *a = strrchr(file[cur], '/'), *b = strrchr(one, '/');
        if (!strcmp(a ? a + 1 : file[cur], b ? b + 1 : one)) { free(one); return; }
    }
    cur = 0;                           /* plik ukryty albo bez rozszerzenia */
    file = xrealloc(file, (nfile + 1) * sizeof *file);
    memmove(file + 1, file, nfile++ * sizeof *file);
    file[0] = one;
}

static void measure(void)
{
    const char *a[] = { "ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height",
        "-of", "csv=p=0", file[cur], NULL };
    char b[100];

    if (real_w) return;
    if (!run_text(a, b, sizeof b) || sscanf(b, "%d,%d", &real_w, &real_h) != 2) real_w = real_h = 0;
}

static int area_w(void) { return ui_cols * ui_cw; }
static int area_h(void) { return (ui_rows - 2) * ui_ch; }

/* Skala, przy której cały obraz mieści się w oknie (nie większa niż 1:1). */
static double fit(void)
{
    double w = turn & 1 ? real_h : real_w, h = turn & 1 ? real_w : real_h;

    return w && h ? MIN(1, MIN(area_w() / w, area_h() / h)) : 1;
}

static void load(void)
{
    static const char *const rot[] = { "", "transpose=1", "hflip,vflip", "transpose=2" };
    char f[300] = "";
    int w = area_w(), h = area_h();

    if (zoom > 0) {
        /* wycinamy widoczny fragment, a potem skalujemy go do okna */
        double cw = w / zoom, ch = h / zoom;
        snprintf(f, sizeof f, "%s%scrop=w='min(iw,%.0f)':h='min(ih,%.0f)':x='(iw-ow)*%.4f':y='(ih-oh)*%.4f',"
                 "scale=w='max(1,iw*%.5f)':h='max(1,ih*%.5f)'", rot[turn], turn ? "," : "", cw, ch, px, py, zoom, zoom);
    } else if (turn) snprintf(f, sizeof f, "%s", rot[turn]);
    ready = false;
    img_load(&next, file[cur], w, h, NULL, f[0] ? f : NULL);
    if (next.state == IMG_FAIL) ready = true;
}

static void show(int i)
{
    cur = (i % nfile + nfile) % nfile;
    zoom = 0;
    turn = 0;
    px = py = .5;
    real_w = real_h = 0;
    load();
}

static void draw(void)
{
    const char *base = strrchr(file[cur], '/');
    char info[100], size[24] = "";
    struct stat st;

    if (!stat(file[cur], &st)) fmt_size(st.st_size, size, sizeof size);
    if (real_w) snprintf(info, sizeof info, "%d × %d  %s  %.0f%%  %d/%d", real_w, real_h, size, (zoom > 0 ? zoom : fit()) * 100, cur + 1, nfile);
    else snprintf(info, sizeof info, "%s  %d/%d", size, cur + 1, nfile);
    ui_begin();
    if (ready) {
        img_drop(&img);
        img = next;
        memset(&next, 0, sizeof next);
        ready = false;
    }
    ui_header(base ? base + 1 : file[cur], info);
    for (int r = 1; r < ui_rows - 1; r++) { ui_at(r, 0); ui_put("\033[0m\033[K"); }
    if (img.state == IMG_OK) {
        int cols = (img.w + ui_cw - 1) / ui_cw, rows = (img.h + ui_ch - 1) / ui_ch;
        img_show(&img, 1 + MAX(0, (ui_rows - 2 - rows) / 2), MAX(0, (ui_cols - cols) / 2));
    } else {
        ui_at(ui_rows / 2, 2);
        ui_sgr("2");
        ui_put(img.state == IMG_FAIL ? "Nie udało się odczytać obrazu." : "");
    }
    ui_footer("`spacja` następny  `Backspace` poprzedni  `+ -` powiększenie  `q` koniec  `0` dopasuj  `1` 1:1  `strzałki` przesuń  `r` obróć  `a` animacja  `i` wymiary");
    ui_end();
}

static void set_zoom(double z)
{
    double f;

    measure();
    if (!real_w) { ui_say("Nie znam wymiarów obrazu (brak ffprobe?)."); return; }
    f = fit();
    zoom = z <= f && z != 1 ? 0 : MIN(z, 16);
    if (!zoom) px = py = .5;
    load();
}

static void pan(double dx, double dy)
{
    double w, h;

    if (zoom <= 0) return;
    w = (turn & 1 ? real_h : real_w) * zoom - area_w();
    h = (turn & 1 ? real_w : real_h) * zoom - area_h();
    if (w > 0) px = MAX(0, MIN(1, px + dx * area_w() / w));
    if (h > 0) py = MAX(0, MIN(1, py + dy * area_h() / h));
    load();
}

static int print_inline(void)
{
    struct winsize w = { 0 };
    int bad = 0;

    if (!isatty(1)) die("opcja -i działa tylko w terminalu");
    ioctl(1, TIOCGWINSZ, &w);
    if (!w.ws_xpixel || !w.ws_ypixel) die("terminal nie podaje wymiarów okna w pikselach");
    img_ok = true;
    for (int i = 0; i < nfile; i++) {
        img_load(&img, file[i], w.ws_xpixel, w.ws_ypixel * 3 / 4, NULL, NULL);
        while (img.state == IMG_LOADING) if (!img_read(&img)) usleep(2000);
        if (img.state == IMG_OK) img_inline(&img);
        else { fprintf(stderr, "pk-obraz: nie można odczytać %s\n", file[i]); bad = 1; }
    }
    return bad;
}

int main(int argc, char **argv)
{
    bool in_text = argc > 1 && !strcmp(argv[1], "-i");
    struct stat st;

    ui_init("pk-obraz");
    if (argc < 2 + in_text || (argv[1][0] == '-' && !in_text && argv[1][1] != '-')) die("użycie: pk-obraz [-i] plik|katalog...");
    if (!in_path("ffmpeg")) die("potrzebny jest program ffmpeg");
    for (int i = 1 + in_text; i < argc; i++) {
        if (!strcmp(argv[i], "--")) continue;
        if (stat(argv[i], &st)) die("nie ma pliku %s", argv[i]);
        if (S_ISDIR(st.st_mode)) add_dir(argv[i]); else add(argv[i]);
    }
    if (!nfile) die("nie ma tu żadnych obrazów");
    if (in_text) return print_inline();
    if (nfile == 1 && !stat(file[0], &st) && !S_ISDIR(st.st_mode)) neighbours();

    ui_redraw = draw;
    ui_start();
    img_init();
    if (!img_ok) die("ten terminal nie pokazuje obrazów");
    show(cur);
    for (;;) {
        int k;
        draw();
        ui_fd[0] = next.proc.fd;
        k = ui_key(-1);
        switch (k) {
        case K_FD: ready = img_read(&next); break;
        case 'q': case K_ESC: case CTRL('c'): return 0;
        case ' ': case 'n': case K_PGDN: case K_WHEELDN: show(cur + 1); break;
        case K_BACK: case 'p': case K_PGUP: case K_WHEELUP: show(cur - 1); break;
        case K_HOME: case 'g': show(0); break;
        case K_END: case 'G': show(nfile - 1); break;
        case K_RIGHT: case 'l': if (zoom > 0) pan(.25, 0); else show(cur + 1); break;
        case K_LEFT: case 'h': if (zoom > 0) pan(-.25, 0); else show(cur - 1); break;
        case K_DOWN: case 'j': pan(0, .25); break;
        case K_UP: case 'k': pan(0, -.25); break;
        case '+': case '=': measure(); set_zoom((zoom > 0 ? zoom : fit()) * 1.4); break;
        case '-': measure(); set_zoom((zoom > 0 ? zoom : fit()) / 1.4); break;
        case '0': zoom = 0; px = py = .5; load(); break;
        case '1': set_zoom(1); break;
        case 'r': turn = (turn + 1) & 3; load(); break;
        case 'i': measure(); break;
        case 'a': {
            const char *a[] = { "pk-wideo", "--loop", "--", file[cur], NULL };
            ui_run_error("mpv", ui_run(a));
            break;
        }
        case K_RESIZE: load(); break;
        }
    }
}
