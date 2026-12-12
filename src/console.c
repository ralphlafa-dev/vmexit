/*
 * console.c - Host side of the serial line: stdin and stdout
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include "console.h"

static struct termios saved_termios;

static void restore_terminal(void)
{
    tcsetattr(STDIN_FILENO, TCSANOW, &saved_termios);
}

static void on_fatal_signal(int sig)
{
    /* SA_RESETHAND restored the default action, so this terminates us */
    restore_terminal();
    raise(sig);
}

void console_init(void)
{
    /* Nothing to configure when stdin is a pipe or a file */
    if (tcgetattr(STDIN_FILENO, &saved_termios) < 0)
        return;
    atexit(restore_terminal);

    struct sigaction sa = { .sa_handler = on_fatal_signal, .sa_flags = SA_RESETHAND };
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* ISIG stays on so that Ctrl-C still kills the VMM */
    struct termios raw = saved_termios;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    raw.c_cc[VMIN]  = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
}

void console_write(const uint8_t *buf, size_t len)
{
    fwrite(buf, 1, len, stdout);
    fflush(stdout);
}

int console_read(uint8_t *buf, size_t len)
{
    ssize_t n;
    do {
        n = read(STDIN_FILENO, buf, len);
    } while (n < 0 && errno == EINTR);
    return n > 0 ? (int)n : -1;
}
