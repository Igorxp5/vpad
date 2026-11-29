/* keyinput.c - stdin command seam for the `vpad map` wizard
 * (docs/ARCHITECTURE.md §12.5). tty stdin: cbreak, no echo, one byte per
 * command, unknown bytes ignored. Non-tty stdin: the classic word-per-
 * line protocol so piped/scripted sessions keep working. */
#include "cli/keyinput.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Only the signal handler needs the active context (a handler takes no
 * argument); it is written before handlers are installed and cleared
 * when they are removed. */
static struct cli_keys *g_keys;

static void keys_signal_restore(int sig)
{
    struct cli_keys *keys = g_keys;
    if (keys != NULL && keys->active) {
        /* tcsetattr is a bare syscall wrapper: safe from a handler. */
        (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &keys->saved);
        keys->active = false;
    }
    (void)signal(sig, SIG_DFL);
    (void)raise(sig);
}

int cli_keys_begin(struct cli_keys *keys)
{
    keys->tty = false;
    keys->active = false;
    if (tcgetattr(STDIN_FILENO, &keys->saved) != 0) {
        return 0; /* not a terminal: line protocol, nothing to restore */
    }
    keys->tty = true;

    struct termios t = keys->saved;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO); /* ISIG stays on (Ctrl-C) */
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &t) != 0) {
        keys->tty = false;
        return 0;
    }
    keys->active = true;

    g_keys = keys;
    (void)signal(SIGINT, keys_signal_restore);
    (void)signal(SIGTERM, keys_signal_restore);
    (void)signal(SIGHUP, keys_signal_restore);
    return 0;
}

void cli_keys_end(struct cli_keys *keys)
{
    if (keys->active) {
        (void)signal(SIGINT, SIG_DFL);
        (void)signal(SIGTERM, SIG_DFL);
        (void)signal(SIGHUP, SIG_DFL);
        g_keys = NULL;
        (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &keys->saved);
        keys->active = false;
    }
}

int cli_keys_read(struct cli_keys *keys, enum cli_key *out)
{
    if (keys->tty) {
        unsigned char ch = 0;
        for (;;) {
            ssize_t n = read(STDIN_FILENO, &ch, 1);
            if (n == 1) {
                switch (ch) {
                case 'n': case 'N':
                    *out = CLI_KEY_SKIP;
                    return 0;
                case 'b': case 'B':
                    *out = CLI_KEY_BACK;
                    return 0;
                case 'q': case 'Q':
                    *out = CLI_KEY_CANCEL;
                    return 0;
                default:
                    errno = EAGAIN;
                    return -EAGAIN; /* stray byte: ignore, keep waiting */
                }
            }
            if (n == 0) {
                return -EIO; /* stdin closed */
            }
            if (errno == EINTR) {
                continue;
            }
            return -EIO;
        }
    }

    char line[256];
    if (fgets(line, sizeof(line), stdin) == NULL) {
        return -EIO;
    }
    if (strcmp(line, "q\n") == 0 || strcmp(line, "Q\n") == 0 ||
        strcmp(line, "cancel\n") == 0) {
        *out = CLI_KEY_CANCEL;
    } else if (strcmp(line, "b\n") == 0 || strcmp(line, "B\n") == 0 ||
               strcmp(line, "back\n") == 0) {
        *out = CLI_KEY_BACK;
    } else {
        *out = CLI_KEY_SKIP; /* n, s or anything else: skip */
    }
    return 0;
}
