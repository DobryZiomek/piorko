/* SPDX-License-Identifier: GPL-3.0-only */
/* tempo WYNIK MB PLIK... - przepustowość terminala, w którym działa.
 *
 * Każdy plik jest wypisywany tyle razy, żeby dał co najmniej MB megabajtów,
 * a potem program pyta o położenie kursora. Odpowiedź przychodzi dopiero, gdy
 * terminal przetworzy wszystko, więc bufor jądra nie zawyża wyniku. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void put(const char *p, size_t n)
{
    while (n) {
        ssize_t k = write(1, p, n);
        if (k <= 0) exit(1);
        p += k;
        n -= k;
    }
}

static void sync_term(void)
{
    char c = 0;

    put("\033[6n", 4);
    while (c != 'R') if (read(0, &c, 1) != 1) exit(1);
}

int main(int argc, char **argv)
{
    struct termios old, raw;
    double mb;
    FILE *out;

    if (argc < 4 || !(out = fopen(argv[1], "a")) || tcgetattr(0, &old)) return 1;
    mb = atof(argv[2]);
    raw = old;
    raw.c_lflag &= ~(ICANON | ECHO);
    tcsetattr(0, TCSANOW, &raw);
    for (int i = 3; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        const char *name = strrchr(argv[i], '/');
        double t;
        size_t n, total = 0;
        char *b;
        if (!f) return 1;
        fseek(f, 0, SEEK_END);
        n = ftell(f);
        rewind(f);
        b = malloc(n);
        if (fread(b, 1, n, f) != n) return 1;
        fclose(f);
        put("\033c", 2);
        sync_term();
        for (t = now(); total < mb * 1e6; total += n) put(b, n);
        sync_term();
        t = now() - t;
        fprintf(out, "%s %.1f\n", name ? name + 1 : argv[i], total / 1e6 / t);
        fflush(out);
        free(b);
    }
    put("\033c", 2);
    tcsetattr(0, TCSANOW, &old);
    return fclose(out) != 0;
}
