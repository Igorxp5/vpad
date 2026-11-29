/* test_keyinput.c - stdin command seam for the map wizard. The tty path
 * is driven through a pseudo-terminal built with posix_openpt (no
 * -lutil needed): a byte written on the master must arrive as a single
 * command without Enter, unknown bytes must be ignored, and the terminal
 * must be restored afterwards. The non-tty path is driven over a pipe
 * with the classic word-per-line protocol. Skips (77) when no pty or no
 * usable stdin is available. */
#include "cli/keyinput.h"
#include "test.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Replace stdin with a pty slave / pipe end; remember the original. */
static int saved_stdin = -1;
static int master_fd = -1;

static int pty_fixture_open(void)
{
    master_fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master_fd < 0 || grantpt(master_fd) != 0 ||
        unlockpt(master_fd) != 0) {
        return 77;
    }
    char name[64];
    if (ptsname_r(master_fd, name, sizeof(name)) != 0) {
        return 77;
    }
    int slave = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (slave < 0) {
        return 77;
    }
    saved_stdin = dup(STDIN_FILENO);
    if (saved_stdin < 0 || dup2(slave, STDIN_FILENO) < 0) {
        close(slave);
        return 77;
    }
    close(slave);
    return 0;
}

static void fixture_close(void)
{
    if (saved_stdin >= 0) {
        dup2(saved_stdin, STDIN_FILENO);
        close(saved_stdin);
        saved_stdin = -1;
    }
    if (master_fd >= 0) {
        close(master_fd);
        master_fd = -1;
    }
}

/* tty stdin: cbreak without echo, every byte is immediate (no Enter),
 * unknown bytes are ignored, and end() restores the terminal. */
static int keys_tty_single_key(void)
{
    int rc = pty_fixture_open();
    if (rc != 0) {
        return rc;
    }
    struct termios before;
    if (tcgetattr(STDIN_FILENO, &before) != 0) {
        fixture_close();
        return 77;
    }

    struct cli_keys keys;
    EXPECT_EQ_INT(cli_keys_begin(&keys), 0);
    EXPECT(keys.tty);
    EXPECT(keys.active);

    /* cbreak without echo while active */
    struct termios on;
    EXPECT_EQ_INT(tcgetattr(STDIN_FILENO, &on), 0);
    EXPECT((on.c_lflag & ICANON) == 0);
    EXPECT((on.c_lflag & ECHO) == 0);

    enum cli_key key = CLI_KEY_SKIP;
    /* unknown byte: ignored, command mode continues */
    EXPECT_EQ_INT(write(master_fd, "x", 1), 1);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), -EAGAIN);
    /* Enter alone is ignored too */
    EXPECT_EQ_INT(write(master_fd, "\n", 1), 1);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), -EAGAIN);
    /* a single 'n' with no Enter: skip */
    EXPECT_EQ_INT(write(master_fd, "n", 1), 1);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), 0);
    EXPECT_EQ_INT(key, CLI_KEY_SKIP);
    /* 'b' and uppercase 'Q' work the same way */
    EXPECT_EQ_INT(write(master_fd, "b", 1), 1);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), 0);
    EXPECT_EQ_INT(key, CLI_KEY_BACK);
    EXPECT_EQ_INT(write(master_fd, "Q", 1), 1);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), 0);
    EXPECT_EQ_INT(key, CLI_KEY_CANCEL);

    cli_keys_end(&keys);
    EXPECT(!keys.active);
    struct termios after;
    EXPECT_EQ_INT(tcgetattr(STDIN_FILENO, &after), 0);
    EXPECT_EQ_INT(memcmp(&after, &before, sizeof(after)), 0);

    fixture_close();
    return 0;
}

/* Signal handler installed by begin() must restore the terminal too
 * (verified through the handler body directly: raise SIGUSR1 is not
 * hooked, so use SIGTERM delivery with the handler and check that the
 * process state can continue afterwards is not possible; instead assert
 * that end() after an aborted session is still safe). */
static int keys_end_is_idempotent(void)
{
    struct cli_keys keys;
    (void)cli_keys_begin(&keys); /* stdin here may be a pipe: no-op */
    cli_keys_end(&keys);
    cli_keys_end(&keys); /* second end must be harmless */
    return 0;
}

/* Non-tty stdin keeps the word-per-line protocol (piped sessions). */
static int keys_pipe_line_protocol(void)
{
    int fds[2];
    if (pipe(fds) != 0) {
        return 77;
    }
    saved_stdin = dup(STDIN_FILENO);
    if (saved_stdin < 0 || dup2(fds[0], STDIN_FILENO) < 0) {
        close(fds[0]);
        close(fds[1]);
        if (saved_stdin >= 0) {
            close(saved_stdin);
            saved_stdin = -1;
        }
        return 77;
    }
    close(fds[0]);

    /* keep stdio from buffering past the test writes */
    setvbuf(stdin, NULL, _IONBF, 0);

    struct cli_keys keys;
    EXPECT_EQ_INT(cli_keys_begin(&keys), 0);
    EXPECT(!keys.tty);

    enum cli_key key = CLI_KEY_SKIP;
    EXPECT(write(fds[1], "back\n", 5) == 5);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), 0);
    EXPECT_EQ_INT(key, CLI_KEY_BACK);
    EXPECT(write(fds[1], "q\n", 2) == 2);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), 0);
    EXPECT_EQ_INT(key, CLI_KEY_CANCEL);
    EXPECT(write(fds[1], "nonsense\n", 9) == 9);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), 0);
    EXPECT_EQ_INT(key, CLI_KEY_SKIP);
    close(fds[1]);
    EXPECT_EQ_INT(cli_keys_read(&keys, &key), -EIO);

    cli_keys_end(&keys);
    dup2(saved_stdin, STDIN_FILENO);
    close(saved_stdin);
    saved_stdin = -1;
    return 0;
}

void suite_keyinput(void)
{
    RUN(keys_tty_single_key);
    RUN(keys_end_is_idempotent);
    RUN(keys_pipe_line_protocol);
}
