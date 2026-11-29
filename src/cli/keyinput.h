/* keyinput.h - stdin command seam for the `vpad map` wizard prompts
 * (docs/ARCHITECTURE.md §12.5). When stdin is a terminal, commands are
 * single keys read without echo and without Enter: `n`/`N` skip, `b`/`B`
 * go back, `q`/`Q` cancel; any other byte is ignored so a stray
 * keypress cannot silently skip a control. When stdin is not a terminal
 * (piped/scripted sessions), the classic line protocol stays available:
 * one word per line (`n`, `s`, `q`, `cancel`, `b`, `back`, anything else
 * skips). The caller drives reads from poll() on fd 0. Public interface
 * only. */
#ifndef VPAD_CLI_KEYINPUT_H
#define VPAD_CLI_KEYINPUT_H

#include <stdbool.h>
#include <termios.h>

enum cli_key {
    CLI_KEY_SKIP = 0,  /* 'n': skip the current control */
    CLI_KEY_BACK,      /* 'b': roll back one control */
    CLI_KEY_CANCEL     /* 'q': cancel the whole wizard */
};

struct cli_keys {
    bool tty;              /* stdin is a terminal: single-key mode */
    bool active;           /* termios changed; must be restored */
    struct termios saved;  /* original terminal settings of stdin */
};

/* Enter command mode: when stdin is a terminal, switch it to cbreak
 * without echo (ISIG stays on so Ctrl-C works) and install signal
 * handlers that restore the terminal before re-raising. Always returns
 * 0: a tcgetattr failure simply means "not a terminal" and the line
 * protocol is used. */
int cli_keys_begin(struct cli_keys *keys);

/* Leave command mode: restore the terminal settings (discarding unread
 * keystrokes so they cannot leak into a later prompt) and remove the
 * signal handlers. Safe to call when nothing was changed. */
void cli_keys_end(struct cli_keys *keys);

/* Read one command after poll() reported stdin readable. On tty stdin
 * this consumes exactly one byte. Returns 0 with *out set, -EAGAIN when
 * a tty byte must be ignored (the caller keeps waiting; poll() will
 * report again if more bytes arrive), or -EIO on EOF. */
int cli_keys_read(struct cli_keys *keys, enum cli_key *out);

#endif /* VPAD_CLI_KEYINPUT_H */
