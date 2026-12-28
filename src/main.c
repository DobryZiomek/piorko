/* SPDX-License-Identifier: GPL-3.0-only */
/* Uruchomienie, pseudoterminal i pętla główna. */
#include "piorko.h"

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "../config.h"

float font_px;
static int pty = -1;
static pid_t child;
static volatile sig_atomic_t chld;
static const char *self, *start_dir;
static char *font_name;

/* Dane dla programu, których pseudoterminal jeszcze nie przyjął. */
static u8 *wq;
static size_t wqh, wqn, wqcap;

/* --------------------------------------------------------- pomocnicze */

void die(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    fputs("piorko: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

void *xrealloc(void *p, size_t n)
{
    if (!(p = realloc(p, n ? n : 1))) die("brak pamięci");
    return p;
}

void *xcalloc(size_t n, size_t size)
{
    void *p = calloc(n ? n : 1, size);

    if (!p) die("brak pamięci");
    return p;
}

i64 now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (i64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void unblock(void)
{
    sigset_t none;

    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    signal(SIGCHLD, SIG_DFL);
}

/* Uruchamia program i zbiera początek jego wyjścia. */
bool run_read(const char *const *argv, char *out, size_t n)
{
    int p[2], fd;
    size_t have = 0;
    ssize_t k;
    pid_t pid;

    if (pipe(p)) return false;
    if ((pid = fork()) == 0) {
        unblock();
        dup2(p[1], 1);
        if ((fd = open("/dev/null", O_RDWR)) >= 0) { dup2(fd, 0); dup2(fd, 2); }
        close(p[0]);
        close(p[1]);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(p[1]);
    while (pid > 0 && have < n - 1 && ((k = read(p[0], out + have, n - 1 - have)) > 0 || (k < 0 && errno == EINTR)))
        if (k > 0) have += k;
    close(p[0]);
    if (pid > 0) while (waitpid(pid, NULL, 0) < 0 && errno == EINTR);
    out[have] = 0;
    return have > 0;
}

/* ------------------------------------------------------ pseudoterminal */

void tty_write(const void *data, size_t n)
{
    const u8 *p = data;

    if (pty < 0) return;
    while (n && !wqn) {
        ssize_t k = write(pty, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { if (k < 0 && errno != EAGAIN) return; break; }
        p += k;
        n -= k;
    }
    if (!n) return;
    if (wqh + wqn + n > wqcap) {
        if (wqn) memmove(wq, wq + wqh, wqn);
        wqh = 0;
        if (wqn + n > wqcap) { wqcap = (wqn + n) * 2; wq = xrealloc(wq, wqcap); }
    }
    memcpy(wq + wqh + wqn, p, n);
    wqn += n;
}

static void write_more(void)
{
    ssize_t k = write(pty, wq + wqh, wqn);

    if (k > 0) { wqh += k; wqn -= k; }
    if (!wqn) { free(wq); wq = NULL; wqh = wqcap = 0; }
}

static void window_size(struct winsize *w)
{
    w->ws_row = T.rows;
    w->ws_col = T.cols;
    w->ws_xpixel = MIN(T.cols * cw, 65535);
    w->ws_ypixel = MIN(T.rows * ch, 65535);
}

void tty_resize(void)
{
    struct winsize w;

    window_size(&w);
    if (pty >= 0) ioctl(pty, TIOCSWINSZ, &w);
}

static void child_env(void)
{
    char b[4400];
    const char *path = getenv("PATH"), *slash = strrchr(self, '/');

    unsetenv("COLUMNS");
    unsetenv("LINES");
    unsetenv("TERMCAP");
    setenv("TERM", TERMNAME, 1);
    setenv("COLORTERM", "truecolor", 1);
    setenv("TERM_PROGRAM", "piorko", 1);
    snprintf(b, sizeof b, "%u", X.win);
    setenv("WINDOWID", b, 1);
    /* programy pk-* leżą obok piórka także wtedy, gdy nie jest zainstalowane */
    if (slash && self[0] == '/' && path) {
        int n = snprintf(b, sizeof b, "%s:%.*s", path, (int)(slash - self), self);
        if (n < (int)sizeof b) setenv("PATH", b, 1);
    }
}

static void spawn(char **cmd)
{
    struct winsize w;
    struct termios t;
    const char *name, *sh = getenv("SHELL");
    char *shell[] = { NULL, NULL };
    int s, err;

    if ((pty = posix_openpt(O_RDWR | O_NOCTTY)) < 0 || grantpt(pty) || unlockpt(pty) || !(name = ptsname(pty)))
        die("nie można otworzyć pseudoterminala: %s", strerror(errno));
    fcntl(pty, F_SETFD, FD_CLOEXEC);
    window_size(&w);
    if ((child = fork()) < 0) die("fork: %s", strerror(errno));
    if (child) {
        fcntl(pty, F_SETFL, fcntl(pty, F_GETFL) | O_NONBLOCK);
        return;
    }
    unblock();
    setsid();
    if ((s = open(name, O_RDWR)) < 0) _exit(1);
#ifdef TIOCSCTTY
    ioctl(s, TIOCSCTTY, 0);
#endif
    ioctl(s, TIOCSWINSZ, &w);
#ifdef IUTF8
    if (!tcgetattr(s, &t)) { t.c_iflag |= IUTF8; tcsetattr(s, TCSANOW, &t); }
#endif
    (void)t;
    dup2(s, 0);
    dup2(s, 1);
    dup2(s, 2);
    if (s > 2) close(s);
    child_env();
    if (start_dir && chdir(start_dir)) perror(start_dir);
    if (!cmd) {
        if (!sh || !*sh) {
            struct passwd *pw = getpwuid(getuid());
            sh = pw && pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
        }
        shell[0] = (char *)sh;
        cmd = shell;
    }
    execvp(cmd[0], cmd);
    err = errno;
    setlocale(LC_ALL, "");             /* dopiero tu, bo kosztuje czas startu */
    fprintf(stderr, "piorko: %s: %s\r\n", cmd[0], strerror(err));
    sleep(2);
    _exit(127);
}

/* Otwiera kolejne okno w katalogu bieżącego programu. */
void spawn_self(const char *prog)
{
    char dir[600] = "", size[32];
    pid_t pid;

    snprintf(size, sizeof size, "%g", font_px);
    if (T.cwd[0]) snprintf(dir, sizeof dir, "%s", T.cwd);
#ifdef __linux__
    else {
        char link[64];
        ssize_t n;
        snprintf(link, sizeof link, "/proc/%d/cwd", (int)tcgetpgrp(pty));
        if ((n = readlink(link, dir, sizeof dir - 1)) > 0) dir[n] = 0;
    }
#endif
    if ((pid = fork()) == 0) {
        const char *a[12];
        int n = 0;
        unblock();
        if (fork()) _exit(0);          /* sierota nie zostawi po sobie zombie */
        setsid();
        a[n++] = self;
        a[n++] = "-s"; a[n++] = size;
        if (font_name) { a[n++] = "-f"; a[n++] = font_name; }
        if (dir[0] && !access(dir, X_OK)) { a[n++] = "-d"; a[n++] = dir; }
        if (prog) { a[n++] = "-e"; a[n++] = prog; }
        a[n] = NULL;
        execvp(self, (char *const *)a);
        _exit(127);
    }
    if (pid > 0) while (waitpid(pid, NULL, 0) < 0 && errno == EINTR);
}

/* ------------------------------------------------------- pętla główna */

static void on_chld(int sig) { (void)sig; chld = 1; }

static bool read_pty(u8 *buf, size_t size)
{
    size_t got = 0;

    while (got < 1 << 18) {
        ssize_t k = read(pty, buf, size);
        if (k > 0) { term_feed(buf, k); got += k; }
        else if (k < 0 && errno == EINTR) continue;
        else return k < 0 && errno == EAGAIN;
    }
    return true;
}

static int loop(void)
{
    static u8 buf[1 << 15];
    sigset_t none;
    i64 first = 0, last = 0, sync_at = 0, blink_at = 0, now, wait, t;
    bool changed = true, alive = true;
    int status = 0;

    sigemptyset(&none);
    for (;;) {
        struct timespec ts;
        fd_set r, w;

        now = now_us();
        wait = -1;
        if (T.mode & M_SYNC) { if (!sync_at) sync_at = now; } else sync_at = 0;
        if (changed && X.ready && X.visible && !X.busy) {
            t = MIN(first + FRAME_MAX_US, last + FRAME_IDLE_US);
            if (sync_at) t = sync_at + 150000;
            if (now >= t) {
                if (sync_at) { T.mode &= ~M_SYNC; sync_at = 0; }
                draw_frame();
                changed = false;
            } else wait = t - now;
        }
        if (draw_blink()) {
            if (!blink_at) blink_at = now + 500000;
            if (now >= blink_at) {
                blink_off = !blink_off;
                blink_at = now + 500000;
                draw_all();
                changed = true;
                continue;
            }
            wait = wait < 0 ? blink_at - now : MIN(wait, blink_at - now);
        } else { blink_at = 0; blink_off = false; }
        if ((t = x_shm_idle(now)) >= 0) wait = wait < 0 ? t : MIN(wait, t);
        x_flush();

        if (x_queued()) wait = 0;
        FD_ZERO(&r);
        FD_ZERO(&w);
        FD_SET(X.fd, &r);
        FD_SET(pty, &r);
        if (wqn) FD_SET(pty, &w);
        ts.tv_sec = wait / 1000000;
        ts.tv_nsec = wait % 1000000 * 1000;
        if (pselect(MAX(X.fd, pty) + 1, &r, wqn ? &w : NULL, NULL, wait < 0 ? NULL : &ts, &none) < 0) {
            if (errno != EINTR) die("pselect: %s", strerror(errno));
            FD_ZERO(&r);
            FD_ZERO(&w);
        }
        if (chld) {
            chld = 0;
            if (waitpid(child, &status, WNOHANG) == child) alive = false;
        }
        if (FD_ISSET(pty, &r) || !alive) {
            bool more = read_pty(buf, sizeof buf);
            last = now_us();
            if (!changed) first = last;
            changed = true;
            if (!more || !alive) break;
        }
        if (FD_ISSET(pty, &w)) write_more();
        if ((FD_ISSET(X.fd, &r) || x_queued()) && x_pump()) {
            if (!changed) { first = now_us(); last = first - FRAME_IDLE_US; }
            changed = true;
        }
        if (X.closed) { kill(child, SIGHUP); return 0; }
    }
    if (alive) {                       /* pseudoterminal zamknięty: odbierz kod wyjścia */
        close(pty);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR);
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static void usage(int code)
{
    fputs("użycie: piorko [opcje] [-e polecenie [argumenty]]\n"
          "  -f pismo      plik .ttf albo nazwa rodziny\n"
          "  -s rozmiar    wielkość pisma w pikselach\n"
          "  -g KOLxWIE    rozmiar okna w znakach, np. 100x30\n"
          "  -d katalog    katalog startowy\n"
          "  -t tytuł      tytuł okna\n"
          "  -c klasa      nazwa okna (WM_CLASS)\n"
          "  -v            wersja\n", code ? stderr : stdout);
    exit(code);
}

int main(int argc, char **argv)
{
    const char *title = NULL, *cls = "piorko";
    int cols = def_cols, rows = def_rows, i;
    char **cmd = NULL, real[4096];
    struct sigaction sa = { .sa_handler = on_chld };
    sigset_t block;
    ssize_t n;

    font_px = font_size;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i], *v;
        if (a[0] != '-') { cmd = argv + i; break; }
        if (!strcmp(a, "-v")) { puts("piorko " WERSJA); return 0; }
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) usage(0);
        if (!strcmp(a, "-e") || !strcmp(a, "--")) { if (i + 1 < argc) cmd = argv + i + 1; break; }
        if (!a[1] || a[2] || !(v = argv[++i])) usage(1);
        switch (a[1]) {
        case 'f': font_name = argv[i]; break;
        case 's': font_px = CLAMP(atof(v), 6, 96); break;
        case 'g':
            if (sscanf(v, "%dx%d", &cols, &rows) != 2) usage(1);
            cols = CLAMP(cols, 1, 4000);
            rows = CLAMP(rows, 1, 2000);
            break;
        case 'd': start_dir = v; break;
        case 't': case 'T': title = v; break;
        case 'c': cls = v; break;
        default: usage(1);
        }
    }
    self = argv[0];
    if (strchr(self, '/') && realpath(self, real)) self = real;
#ifdef __linux__
    else if ((n = readlink("/proc/self/exe", real, sizeof real - 1)) > 0) { real[n] = 0; self = real; }
#endif
    (void)n;

    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, NULL);
    sigaction(SIGCHLD, &sa, NULL);

    /* Kolejność ma znaczenie dla szybkości startu: pismo wczytujemy, czekając
     * na serwer X, a powłoka rusza, zanim okno się pokaże. */
    x_connect();
    font_open(font_name, font_px, &cw, &ch);
    term_init(cols, rows);
    x_window(cls, title ? title : cmd ? cmd[0] : "piórko");
    spawn(cmd);
    x_finish();
    return loop();
}
