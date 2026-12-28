/* SPDX-License-Identifier: GPL-3.0-only */
/* pusty POLECENIE... - terminal, który odbiera bajty i od razu je wyrzuca.
 *
 * Niczego nie rozpoznaje ani nie rysuje, odpowiada tylko na pytanie o kursor.
 * Pokazuje, ile trwa samo przesłanie danych przez jądro. Prawdziwy terminal bywa
 * trochę szybszy: gdy rzadziej sięga po dane, jądro przekazuje je większymi porcjami. */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    static char b[1 << 15];
    struct winsize w = { .ws_row = 24, .ws_col = 80 };
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    pid_t p;

    if (argc < 2 || m < 0 || grantpt(m) || unlockpt(m) || (p = fork()) < 0) return 1;
    if (!p) {
        int s;
        setsid();
        if ((s = open(ptsname(m), O_RDWR)) < 0) _exit(1);
#ifdef TIOCSCTTY
        ioctl(s, TIOCSCTTY, 0);
#endif
        ioctl(s, TIOCSWINSZ, &w);
        for (int i = 0; i < 3; i++) dup2(s, i);
        close(m);
        if (s > 2) close(s);
        execvp(argv[1], argv + 1);
        _exit(127);
    }
    fcntl(m, F_SETFL, O_RDWR | O_NONBLOCK);
    for (;;) {
        ssize_t n = read(m, b, sizeof b);
        fd_set r;
        if (n > 0) {
            if (n >= 4 && !memcmp(b + n - 4, "\033[6n", 4) && write(m, "\033[1;1R", 6) < 0) break;
            continue;
        }
        if (!n || (errno != EAGAIN && errno != EINTR)) break;
        FD_ZERO(&r);
        FD_SET(m, &r);
        select(m + 1, &r, NULL, NULL, NULL);
    }
    waitpid(p, NULL, 0);
    return 0;
}
