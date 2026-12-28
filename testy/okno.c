/* SPDX-License-Identifier: GPL-3.0-only */
/* okno start N polecenie...   - czas od uruchomienia do treści w oknie
 * okno klawisz N polecenie... - czas od naciśnięcia klawisza do zmiany obrazu
 *
 * Polecenie uruchamia terminal, a w nim program, który maluje całe okno na
 * czerwono (start) albo zwykłe cat, które odsyła wpisany znak (klawisz).
 * Patrzymy na piksele okna z zewnątrz, więc każdy terminal mierzymy tak samo.
 * Wynik: mediana i najmniejszy czas w milisekundach. */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static Display *d;

static double now(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;

    return (x > y) - (x < y);
}

static int quiet(Display *dd, XErrorEvent *e) { (void)dd; (void)e; return 0; }

static unsigned long pixel(Window w, int x, int y)
{
    XImage *i = XGetImage(d, w, x, y, 1, 1, AllPlanes, ZPixmap);
    unsigned long p = 0;

    if (i) { p = XGetPixel(i, 0, 0) & 0xffffff; XDestroyImage(i); }
    return p;
}

/* Suma pikseli górnego lewego fragmentu okna. */
static unsigned long area(Window w)
{
    XImage *i = XGetImage(d, w, 0, 0, 400, 60, AllPlanes, ZPixmap);
    unsigned long h = 5381;

    if (!i) return 0;
    for (int k = 0; k < i->bytes_per_line * i->height; k++) h = h * 33 + (unsigned char)i->data[k];
    XDestroyImage(i);
    return h;
}

static pid_t launch(char **cmd)
{
    pid_t p = fork();

    if (!p) { execvp(cmd[0], cmd); _exit(127); }
    return p;
}

/* Czeka na pojawienie się nowego okna. */
static Window wait_map(void)
{
    XEvent e;

    for (;;) {
        XNextEvent(d, &e);
        if (e.type == MapNotify && !e.xmap.override_redirect) return e.xmap.window;
    }
}

static void stop(pid_t p)
{
    kill(p, SIGTERM);
    waitpid(p, NULL, 0);
    XSync(d, True);
}

int main(int argc, char **argv)
{
    int n, i;
    double *t;

    if (argc < 4 || !(d = XOpenDisplay(NULL))) return 1;
    XSetErrorHandler(quiet);
    n = atoi(argv[2]);
    t = calloc(n, sizeof *t);
    XSelectInput(d, DefaultRootWindow(d), SubstructureNotifyMask);
    XSync(d, True);
    if (!strcmp(argv[1], "start")) {
        for (i = 0; i < n; i++) {
            double t0 = now();
            pid_t p = launch(argv + 3);
            Window w = wait_map();
            while ((pixel(w, 60, 60) & 0xff0000) < 0x800000 && now() - t0 < 5000);
            t[i] = now() - t0;
            stop(p);
        }
    } else {
        pid_t p = launch(argv + 3);
        Window w = wait_map();
        KeyCode k = XKeysymToKeycode(d, XK_x);
        usleep(500000);
        XSetInputFocus(d, w, RevertToPointerRoot, CurrentTime);
        XSync(d, False);
        usleep(200000);
        for (i = 0; i < n; i++) {
            unsigned long before = area(w);
            double t0 = now();
            XTestFakeKeyEvent(d, k, True, 0);
            XTestFakeKeyEvent(d, k, False, 0);
            XFlush(d);
            while (area(w) == before && now() - t0 < 2000);
            t[i] = now() - t0;
            usleep(37000);             /* nie wpadaj w rytm terminala */
        }
        stop(p);
    }
    qsort(t, n, sizeof *t, by_value);
    printf("%.2f %.2f\n", t[n / 2], t[0]);
    return 0;
}
