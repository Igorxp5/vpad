/* main.c - v-pad command line entry point, signal handling and lifecycle.
 *
 * M1 runtime: creates the configured virtual pads in slot order, emits the
 * neutral startup state, then waits on a signalfd until SIGINT/SIGTERM and
 * destroys the pads cleanly. Source reading and hotplug arrive in M2.
 *
 * Exit codes:
 *   0  success
 *   1  runtime or configuration failure
 *   2  usage error
 */
#include "config.h"
#include "log.h"
#include "sink.h"
#include "sink_uinput.h"
#include "slot.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <unistd.h>

#define VPAD_VERSION "0.1.0 (milestone M1)"

/* Daemon context: the only mutable runtime state (AGENTS.md: no globals
 * outside the daemon context). */
struct daemon_ctx {
    struct slot_manager slots;
    const char *uinput_path;           /* NULL = /dev/uinput */
    bool run_once;                     /* create pads, emit neutral, exit */
};

static void usage(FILE *out, const char *prog)
{
    fprintf(out,
            "usage: %s [options]\n"
            "\n"
            "options:\n"
            "  -c, --config <path>   use this config file (must exist)\n"
            "  -C, --check-config    validate and print the effective config\n"
            "      --once            create pads, emit neutral state,\n"
            "                        destroy them and exit 0 (test aid)\n"
            "      --uinput-path <p> uinput device node to use\n"
            "                        (default %s; test/diagnostic aid)\n"
            "  -h, --help            show this help\n"
            "  -V, --version         print version\n"
            "\n"
            "Config precedence: --config > $VPAD_CONFIG >\n"
            "$XDG_CONFIG_HOME/vpad/vpad.ini > ~/.config/vpad/vpad.ini >\n"
            "/etc/vpad/vpad.ini\n",
            prog, VPAD_UINPUT_DEFAULT_PATH);
}

/* Blocks SIGINT/SIGTERM in the whole process and installs a signalfd so
 * shutdown is handled through epoll. Returns the fd or -1. */
static int setup_signal_fd(sigset_t *mask_out)
{
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) {
        log_error("blocking SIGINT/SIGTERM failed: %s", strerror(errno));
        return -1;
    }
    *mask_out = mask;
    int fd = signalfd(-1, &mask, SFD_CLOEXEC);
    if (fd < 0) {
        log_error("creating the signalfd failed: %s", strerror(errno));
        return -1;
    }
    return fd;
}

/* M1 event loop: signalfd only (uinput fds carry no readable events until
 * the M4 FF bridge; sources and hotplug arrive in M2). Returns 0 on a
 * clean signal-driven shutdown, 1 on an internal error. */
static int run_event_loop(void)
{
    sigset_t mask;
    int signal_fd = setup_signal_fd(&mask);
    if (signal_fd < 0) {
        return 1;
    }

    int ep_fd = epoll_create1(EPOLL_CLOEXEC);
    if (ep_fd < 0) {
        log_error("epoll_create1 failed: %s", strerror(errno));
        close(signal_fd);
        return 1;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.fd = signal_fd;
    if (epoll_ctl(ep_fd, EPOLL_CTL_ADD, signal_fd, &ev) != 0) {
        log_error("registering the signalfd with epoll failed: %s",
                  strerror(errno));
        close(ep_fd);
        close(signal_fd);
        return 1;
    }

    int exit_code = 0;
    for (;;) {
        struct epoll_event events[1];
        int n = epoll_wait(ep_fd, events, 1, -1);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            log_error("epoll_wait failed: %s", strerror(errno));
            exit_code = 1;
            break;
        }
        if (n == 0) {
            continue;
        }
        struct signalfd_siginfo si;
        memset(&si, 0, sizeof(si));
        ssize_t r = read(signal_fd, &si, sizeof(si));
        if (r != (ssize_t)sizeof(si)) {
            log_warn("reading the signalfd returned %zd byte(s); "
                     "shutting down", r);
            break;
        }
        int signo = (int)si.ssi_signo;
        log_info("received %s (signal %d): shutting down",
                 strsignal(signo), signo);
        break;
    }

    close(ep_fd);
    close(signal_fd);
    return exit_code;
}

static int run_daemon(const struct vpad_config *cfg, struct daemon_ctx *ctx)
{
    int rc = slot_manager_init_backend(&ctx->slots, cfg,
                                       &sink_uinput_backend,
                                       ctx->uinput_path);
    if (rc != 0) {
        log_error("cannot create the virtual pads: %s", strerror(-rc));
        return 1;
    }

    /* Startup baseline: one full neutral state report per pad so evdev
     * consumers see a defined state (docs/ARCHITECTURE.md §5.4). */
    rc = slot_manager_emit_neutral(&ctx->slots);
    if (rc != 0) {
        log_warn("the neutral startup report failed: %s", strerror(-rc));
    }

    int exit_code = 0;
    if (!ctx->run_once) {
        log_info("v-pad running with %u virtual pad(s); "
                 "waiting for SIGINT/SIGTERM", ctx->slots.n_slots);
        exit_code = run_event_loop();
    }

    slot_manager_shutdown(&ctx->slots);
    log_info("virtual pads destroyed; exiting with %d", exit_code);
    return exit_code;
}

int main(int argc, char **argv)
{
    const char *prog = (argc > 0 && argv[0] != NULL) ? argv[0] : "vpad";
    const char *cli_config = NULL;
    bool check_config = false;
    struct daemon_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--config") == 0 || strcmp(arg, "-c") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "vpad: %s requires an argument\n", arg);
                usage(stderr, prog);
                return 2;
            }
            cli_config = argv[++i];
        } else if (strcmp(arg, "--check-config") == 0 ||
                   strcmp(arg, "-C") == 0) {
            check_config = true;
        } else if (strcmp(arg, "--once") == 0) {
            ctx.run_once = true;
        } else if (strcmp(arg, "--uinput-path") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "vpad: %s requires an argument\n", arg);
                usage(stderr, prog);
                return 2;
            }
            ctx.uinput_path = argv[++i];
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout, prog);
            return 0;
        } else if (strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0) {
            printf("v-pad %s\n", VPAD_VERSION);
            return 0;
        } else {
            fprintf(stderr, "vpad: unknown option '%s'\n", arg);
            usage(stderr, prog);
            return 2;
        }
    }

    struct vpad_config cfg;
    config_set_defaults(&cfg);

    char path[VPAD_CONFIG_PATH_MAX];
    bool explicit_source = false;
    int rc = config_resolve_path(cli_config, path, &explicit_source);
    if (rc == -ENOENT) {
        log_info("no configuration file found; using built-in defaults "
                 "(slots = %u)", cfg.slots);
    } else if (rc != 0) {
        fprintf(stderr, "vpad: cannot resolve config path: %s\n",
                strerror(-rc));
        return 1;
    } else {
        struct vpad_config_error err;
        rc = config_load_file(&cfg, path, explicit_source, &err);
        if (rc != 0) {
            if (err.message[0] != '\0') {
                fprintf(stderr, "vpad: config error: %s", err.message);
                if (err.line != 0u) {
                    fprintf(stderr, " (at line %u)", err.line);
                }
                fputc('\n', stderr);
            } else {
                fprintf(stderr, "vpad: failed to load config '%s': %s\n", path,
                        strerror(-rc));
            }
            return 1;
        }
    }

    log_set_level(cfg.log_level);

    if (check_config) {
        config_print(&cfg, stdout);
        return 0;
    }

    return run_daemon(&cfg, &ctx);
}
