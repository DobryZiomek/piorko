/* SPDX-License-Identifier: GPL-3.0-only */
/* Ekran, klawiatura, mysz, obrazy i procesy dla programów pk-*. */
#ifndef TUI_H
#define TUI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "../src/uni.h"

#define LEN(a) ((int)(sizeof(a) / sizeof *(a)))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CTRL(c) ((c) & 31)

/* Zwykłe znaki wracają z ui_key jako Unicode, reszta jako: */
enum {
    K_TAB = 9, K_ENTER = 13, K_ESC = 27, K_BACK = 127,
    K_UP = 0x200000, K_DOWN, K_RIGHT, K_LEFT, K_HOME, K_END, K_PGUP, K_PGDN, K_INS, K_DEL,
    K_F1, K_F12 = K_F1 + 11,
    K_CLICK, K_DCLICK, K_WHEELUP, K_WHEELDN,   /* miejsce: ui_mx, ui_my */
    K_RESIZE, K_FD, K_TIMEOUT, K_NONE,
    K_SHIFT = 1 << 24, K_ALT = 1 << 25, K_CTRL = 1 << 26,
    K_PASTE = 1 << 27                          /* znak ze schowka, nie polecenie */
};

/* --- ekran --- */
extern int ui_cols, ui_rows, ui_cw, ui_ch;     /* okno w znakach, znak w pikselach */
extern int ui_mx, ui_my;
extern int ui_fd[4];                           /* dodatkowe wejścia; 0 = brak */
extern bool ui_ready[4];
void ui_init(const char *name);                /* nazwa programu do komunikatów i język systemu */
extern void (*ui_redraw)(void);                /* rysuje cały ekran */

void ui_start(void);
void ui_stop(void);
int  ui_key(int timeout_ms);                   /* -1 = czekaj bez końca */
void ui_begin(void);
void ui_end(void);
void ui_at(int row, int col);
void ui_sgr(const char *sgr);                  /* zeruje styl i ustawia nowy */
void ui_put(const char *s);                    /* bez kontroli treści */
void ui_fmt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ui_text(const char *s, int width);        /* przycina z „…” i dopełnia spacjami */
int  ui_width(const char *s);
void ui_header(const char *left, const char *right);
void ui_footer(const char *hints);             /* `klawisz` opis; komunikat ma pierwszeństwo */
void ui_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool ui_ask(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Edycja wiersza. true = Enter; changed woła się po każdej zmianie tekstu. */
bool ui_prompt(int row, const char *label, char *buf, size_t size, void (*changed)(void));
int  ui_scroll(int top, int sel, int rows, int n);
bool ui_move(int key, int *sel, int n, int page);  /* strzałki, PgUp/PgDn, g/G, kółko */
int  ui_run(const char *const *argv);          /* oddaje ekran innemu programowi */
void ui_run_error(const char *prog, int status);

/* --- procesy w tle --- */
typedef struct {
    pid_t pid;
    int fd, status;
    char *buf;                                 /* wyjście, zawsze zakończone zerem */
    size_t n, cap, max;                        /* max: po tylu bajtach kończymy (0 = 256 MiB) */
} Proc;

bool proc_start(Proc *p, const char *const *argv, int errfd);
bool proc_read(Proc *p);                       /* true, gdy program skończył */
void proc_kill(Proc *p);
bool proc_ok(const Proc *p);
bool same_time(const struct stat *a, const struct stat *b);      /* ta sama chwila zmiany pliku */
bool in_path(const char *prog);
bool run_text(const char *const *argv, char *out, size_t n);
void detach(const char *const *argv);          /* uruchamia i zapomina */

/* --- obrazy (protokół graficzny kitty) --- */
enum { IMG_NONE, IMG_LOADING, IMG_OK, IMG_FAIL };
typedef struct {
    Proc proc;
    int state, w, h, row, col;
    uint8_t *px;
    uint32_t id;
    unsigned epoch;
    bool shown;
} Img;

extern bool img_ok;                            /* czy terminal umie pokazać obraz */
void img_init(void);
/* Dekoduje przez ffmpeg najwyżej do w na h pikseli; seek i filter mogą być NULL. */
void img_load(Img *im, const char *src, int w, int h, const char *seek, const char *filter);
bool img_read(Img *im);                        /* true, gdy dekodowanie się skończyło */
void img_show(Img *im, int row, int col);
void img_hide(Img *im);
void img_drop(Img *im);
void img_inline(Img *im);                      /* wypisuje obraz w miejscu kursora */

/* --- drobiazgi --- */
void    die(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
void   *xrealloc(void *p, size_t n);
char   *xstrdup(const char *s);
int64_t now_ms(void);
int     name_cmp(const char *a, const char *b);        /* porządek nazw, „2” przed „10” */
bool    text_match(const char *s, const char *words);  /* bez wielkości liter i ogonków */
void    fmt_time(double s, char *out, size_t n);
void    fmt_size(double bytes, char *out, size_t n);
const char *home_dir(void);
const char *data_dir(void);                    /* ~/.local/share/piorko */
const char *runtime_dir(void);
bool    has_ext(const char *name, const char *exts);   /* exts: "jpg png gif" */
extern const char image_ext[], video_ext[], audio_ext[];

const char *json_get(const char *obj, const char *key);
bool    json_str(const char *v, char *out, size_t n);
double  json_num(const char *v, double other);
void    json_put(char *out, size_t n, const char *s);  /* napis w cudzysłowie */

#endif
