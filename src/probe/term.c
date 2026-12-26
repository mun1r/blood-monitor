#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include "term.h"

static struct termios orig_termios;
static int raw_active = 0;
static volatile sig_atomic_t sigwinch_flag = 0;
static volatile sig_atomic_t sigstop_flag = 0;

static void write_literal(const char *s) {
    size_t len = strlen(s);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(STDOUT_FILENO, s + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        off += (size_t)n;
    }
}

static void on_sigwinch(int sig) {
    (void)sig;
    sigwinch_flag = 1;
}

static void on_sigterm(int sig) {
    (void)sig;
    sigstop_flag = 1;
}

void term_leave_raw(void) {
    if (!raw_active) return;
    raw_active = 0;
    write_literal("\x1b[0m\x1b[?25h\x1b[?1049l");
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_termios);
}

int64_t term_is_tty(void) {
    return (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) ? 1 : 0;
}

int64_t term_enter_raw(void) {
    if (!term_is_tty()) return 0;
    if (tcgetattr(STDIN_FILENO, &orig_termios) != 0) return 0;

    struct termios raw = orig_termios;
    raw.c_iflag &= (tcflag_t)~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= (tcflag_t)~(OPOST);
    raw.c_cflag |= (tcflag_t)(CS8);
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;

    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return 0;
    raw_active = 1;
    atexit(term_leave_raw);

    struct sigaction sa_winch;
    memset(&sa_winch, 0, sizeof(sa_winch));
    sa_winch.sa_handler = on_sigwinch;
    sigaction(SIGWINCH, &sa_winch, NULL);

    struct sigaction sa_term;
    memset(&sa_term, 0, sizeof(sa_term));
    sa_term.sa_handler = on_sigterm;
    sigaction(SIGTERM, &sa_term, NULL);
    sigaction(SIGINT, &sa_term, NULL);

    write_literal("\x1b[?1049h\x1b[?25l\x1b[2J\x1b[H");
    return 1;
}

void term_get_size(int64_t *cols, int64_t *rows) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *cols = (int64_t)ws.ws_col;
        *rows = (int64_t)ws.ws_row;
    } else {
        *cols = 80;
        *rows = 24;
    }
}

int64_t term_resized(void) {
    if (sigwinch_flag) {
        sigwinch_flag = 0;
        return 1;
    }
    return 0;
}

int64_t term_interrupted(void) {
    return sigstop_flag ? 1 : 0;
}

int64_t term_poll_key(int64_t timeout_ms) {
    /* Buffered input: one read drains a burst (escape sequences, paste)
     * instead of a poll+read syscall pair per byte. */
    static unsigned char queue[64];
    static size_t queue_pos = 0, queue_len = 0;
    if (queue_pos < queue_len) return (int64_t)queue[queue_pos++];
    struct pollfd pfd;
    pfd.fd = STDIN_FILENO;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int timeout = timeout_ms < 0 ? -1 :
        (timeout_ms > INT_MAX ? INT_MAX : (int)timeout_ms);
    int rc = poll(&pfd, 1, timeout);
    if (rc <= 0) return -1;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return -2;
    if (pfd.revents & POLLIN) {
        ssize_t n = read(STDIN_FILENO, queue, sizeof(queue));
        if (n > 0) {
            queue_len = (size_t)n;
            queue_pos = 1;
            return (int64_t)queue[0];
        }
        if (n == 0) return -2;
    }
    return -1;
}

void term_write_all(const char *data, int64_t len) {
    if (!data || len <= 0) return;
    size_t off = 0;
    size_t total = (size_t)len;
    while (off < total) {
        ssize_t n = write(STDOUT_FILENO, data + off, total - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        off += (size_t)n;
    }
}
