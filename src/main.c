/* main.c - v-pad command line entry point, signal handling and lifecycle.
 *
 * M2 runtime: creates the configured virtual pads, emits the neutral
 * startup state, scans /dev/input for physical joystick sources, binds
 * them through the first-free policy, forwards mapped batches to the
 * bound slots, tracks hotplug add/remove (udev monitor or inotify),
 * emits neutral on disconnect and waits on a signalfd until
 * SIGINT/SIGTERM.
 *
 * Exit codes:
 *   0  success
 *   1  runtime or configuration failure
 *   2  usage error
 */
#include "config.h"
#include "hotplug.h"
#include "log.h"
#include "policy.h"
#include "sink.h"
#include "sink_uinput.h"
#include "slot.h"
#include "source.h"
#include "source_evdev.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <unistd.h>

#define VPAD_VERSION "0.1.0 (milestone M2)"

/* Fixed source table: no heap allocation in the event hot path. */
#define VPAD_MAX_SOURCES 16u

/* epoll tags carried in epoll_event.data.u32. */
enum ep_tag {
    EP_SIGNAL = 0,
    EP_HOTPLUG = 1,
    EP_SOURCE = 2,                         /* EP_SOURCE + source index */
};

/* Daemon context: the only mutable runtime state (AGENTS.md: no globals
 * outside the daemon context). */
struct daemon_ctx {
    struct slot_manager slots;
    struct policy policy;
    struct hotplug hotplug;
    struct source_evdev sources[VPAD_MAX_SOURCES];
    bool source_active[VPAD_MAX_SOURCES];
    struct gamepad_state last_emitted[VPAD_MAX_SOURCES];
    const struct vpad_config *cfg;
    const char *uinput_path;               /* NULL = /dev/uinput */
    bool run_once;                         /* create pads, emit neutral, exit */
    bool hotplug_active;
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

/* --- source lifecycle ------------------------------------------------------ */

static int source_find_by_path(struct daemon_ctx *ctx, const char *path)
{
    for (unsigned int i = 0; i < VPAD_MAX_SOURCES; i++) {
        if (ctx->source_active[i] &&
            strcmp(ctx->sources[i].base.path, path) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* Releases the slot binding (neutral emit), closes the fd and drops the
 * epoll registration. */
static void close_source(struct daemon_ctx *ctx, int ep_fd, unsigned int i)
{
    if (!ctx->source_active[i]) {
        return;
    }
    struct source *src = &ctx->sources[i].base;
    if (slot_find_by_source(&ctx->slots, src) >= 0) {
        ctx->policy.ops->on_source_removed(&ctx->policy, src);
    }
    if (ep_fd >= 0) {
        if (epoll_ctl(ep_fd, EPOLL_CTL_DEL, ctx->sources[i].fd, NULL) != 0 &&
            errno != ENOENT) {
            log_warn("removing source '%s' from epoll failed: %s",
                     src->path, strerror(errno));
        }
    }
    source_close(src);
    ctx->source_active[i] = false;
    gamepad_state_neutral(&ctx->last_emitted[i]);
}

/* Opens, probes, classifies and binds one candidate node. Any failure is
 * logged and leaves no state behind. Returns 0 or negative errno. */
static int try_add_source(struct daemon_ctx *ctx, int ep_fd, const char *path)
{
    if (source_find_by_path(ctx, path) >= 0) {
        log_debug("source '%s' is already open", path);
        return -EALREADY;
    }

    unsigned int free_slot = VPAD_MAX_SOURCES;
    for (unsigned int i = 0; i < VPAD_MAX_SOURCES; i++) {
        if (!ctx->source_active[i]) {
            free_slot = i;
            break;
        }
    }
    if (free_slot == VPAD_MAX_SOURCES) {
        log_warn("source table full (%u): ignoring '%s'",
                 VPAD_MAX_SOURCES, path);
        return -ENOSPC;
    }

    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        log_warn("cannot open '%s': %s (will retry on the next hotplug "
                 "event)", path, strerror(err));
        return -err;
    }

    struct evdev_probe probe;
    int rc = source_evdev_probe_fd(fd, &probe);
    if (rc != 0) {
        log_info("skipping '%s': not an evdev device (%s)", path,
                 strerror(-rc));
        close(fd);
        return rc;
    }
    if (!source_evdev_is_candidate(&probe)) {
        log_info("ignoring '%s' ('%s' %04x:%04x): not a physical joystick "
                 "source", path, probe.name, (unsigned)probe.vendor,
                 (unsigned)probe.product);
        close(fd);
        return -EINVAL;
    }

    struct source_evdev *se = &ctx->sources[free_slot];
    rc = source_evdev_init_fd(se, fd, path);
    if (rc != 0) {
        close(fd);
        return rc;
    }
    snprintf(se->base.name, sizeof(se->base.name), "%s", probe.name);
    source_evdev_set_grab_policy(se, ctx->cfg->grab_failed);

    rc = source_open(&se->base, path);
    if (rc != 0) {
        /* The backend already logged (grab skip) and closed the fd. */
        return rc;
    }

    int index = ctx->policy.ops->on_source_added(&ctx->policy, &se->base);
    if (index < 0) {
        source_close(&se->base);
        return index;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = (uint32_t)(EPOLLIN | EPOLLERR | EPOLLHUP);
    ev.data.u32 = (uint32_t)EP_SOURCE + free_slot;
    if (epoll_ctl(ep_fd, EPOLL_CTL_ADD, se->fd, &ev) != 0) {
        int err = errno;
        log_error("registering source '%s' with epoll failed: %s", path,
                  strerror(err));
        ctx->policy.ops->on_source_removed(&ctx->policy, &se->base);
        source_close(&se->base);
        return -err;
    }

    ctx->source_active[free_slot] = true;
    gamepad_state_neutral(&ctx->last_emitted[free_slot]);
    log_info("source '%s' (%s) bound to slot %d", probe.name, path,
             index + 1);
    return 0;
}

/* Reads one batch from a source and forwards the mapped state. */
static void on_source_readable(struct daemon_ctx *ctx, int ep_fd,
                               unsigned int i)
{
    struct source *src = &ctx->sources[i].base;
    struct gamepad_state state;

    int rc = source_read(src, &state);
    if (rc == -EAGAIN) {
        return;
    }
    if (rc < 0) {
        log_info("source '%s' (%s) is gone (%s): releasing its slot",
                 src->name, src->path, strerror(-rc));
        close_source(ctx, ep_fd, i);
        return;
    }
    if (rc == 0) {
        return;                              /* incomplete batch */
    }

    int slot = slot_find_by_source(&ctx->slots, src);
    if (slot < 0) {
        log_warn("source '%s' produced events but is not bound to a slot",
                 src->name);
        return;
    }
    if (memcmp(&state, &ctx->last_emitted[i], sizeof(state)) == 0) {
        return;
    }
    rc = slot_emit_state(&ctx->slots, (uint32_t)slot + 1u, &state);
    if (rc != 0) {
        log_warn("forwarding state to slot %d failed: %s", slot + 1,
                 strerror(-rc));
        return;
    }
    ctx->last_emitted[i] = state;
}

/* Scans the evdev directory for candidate sources at startup. */
static void scan_sources(struct daemon_ctx *ctx, int ep_fd,
                         const char *dir)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        log_warn("cannot open '%s' for the startup source scan: %s", dir,
                 strerror(errno));
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0) {
            continue;
        }
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        (void)try_add_source(ctx, ep_fd, path);
    }
    closedir(d);
}

/* --- hotplug handling -------------------------------------------------------- */

static void on_hotplug_event(struct daemon_ctx *ctx, int ep_fd)
{
    struct hotplug_event ev;
    int rc = hotplug_next(&ctx->hotplug, &ev);
    while (rc == 0) {
        if (ev.action == HOTPLUG_ADD) {
            (void)try_add_source(ctx, ep_fd, ev.path);
        } else if (ev.action == HOTPLUG_REMOVE) {
            int i = source_find_by_path(ctx, ev.path);
            if (i >= 0) {
                log_info("hotplug remove: source '%s' (%s)",
                         ctx->sources[(unsigned)i].base.name, ev.path);
                close_source(ctx, ep_fd, (unsigned)i);
            }
        }
        rc = hotplug_next(&ctx->hotplug, &ev);
    }
    if (rc != -EAGAIN && rc != -EINVAL) {
        log_warn("reading the %s hotplug monitor failed: %s",
                 hotplug_backend_name(&ctx->hotplug), strerror(-rc));
    }
}

/* --- event loop ---------------------------------------------------------------- */

/* M2 event loop: signalfd + hotplug monitor + one fd per bound source.
 * The uinput fds carry no readable events until the M4 FF bridge.
 * Returns 0 on a clean signal-driven shutdown, 1 on an internal error. */
static int run_event_loop(struct daemon_ctx *ctx)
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
    ev.data.u32 = (uint32_t)EP_SIGNAL;
    if (epoll_ctl(ep_fd, EPOLL_CTL_ADD, signal_fd, &ev) != 0) {
        log_error("registering the signalfd with epoll failed: %s",
                  strerror(errno));
        close(ep_fd);
        close(signal_fd);
        return 1;
    }

    if (ctx->hotplug_active) {
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN;
        ev.data.u32 = (uint32_t)EP_HOTPLUG;
        if (epoll_ctl(ep_fd, EPOLL_CTL_ADD, hotplug_fd(&ctx->hotplug),
                      &ev) != 0) {
            log_warn("registering the %s hotplug monitor with epoll failed: "
                     "%s (continuing without hotplug)",
                     hotplug_backend_name(&ctx->hotplug), strerror(errno));
            ctx->hotplug_active = false;
        }
    }

    scan_sources(ctx, ep_fd, "/dev/input");

    int exit_code = 0;
    for (;;) {
        struct epoll_event events[1 + VPAD_MAX_SOURCES + 1u];
        int n = epoll_wait(ep_fd, events,
                           (int)(1u + VPAD_MAX_SOURCES + 1u), -1);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            log_error("epoll_wait failed: %s", strerror(errno));
            exit_code = 1;
            break;
        }
        for (int k = 0; k < n; k++) {
            uint32_t tag = events[k].data.u32;
            if (tag == (uint32_t)EP_SIGNAL) {
                struct signalfd_siginfo si;
                memset(&si, 0, sizeof(si));
                ssize_t r = read(signal_fd, &si, sizeof(si));
                if (r != (ssize_t)sizeof(si)) {
                    log_warn("reading the signalfd returned %zd byte(s); "
                             "shutting down", r);
                } else {
                    int signo = (int)si.ssi_signo;
                    log_info("received %s (signal %d): shutting down",
                             strsignal(signo), signo);
                }
                goto loop_done;
            }
            if (tag == (uint32_t)EP_HOTPLUG) {
                on_hotplug_event(ctx, ep_fd);
                continue;
            }
            if (tag >= (uint32_t)EP_SOURCE &&
                tag < (uint32_t)EP_SOURCE + VPAD_MAX_SOURCES) {
                unsigned int i = tag - (uint32_t)EP_SOURCE;
                if (!ctx->source_active[i]) {
                    continue;
                }
                if ((events[k].events & (uint32_t)(EPOLLERR | EPOLLHUP)) != 0 &&
                    (events[k].events & EPOLLIN) == 0) {
                    log_info("source '%s' (%s) reported an error hangup: "
                             "releasing its slot",
                             ctx->sources[i].base.name,
                             ctx->sources[i].base.path);
                    close_source(ctx, ep_fd, i);
                    continue;
                }
                on_source_readable(ctx, ep_fd, i);
            }
        }
    }

loop_done:
    /* Close sources before tearing down the manager. */
    for (unsigned int i = 0; i < VPAD_MAX_SOURCES; i++) {
        close_source(ctx, ep_fd, i);
    }
    close(ep_fd);
    close(signal_fd);
    return exit_code;
}

static int run_daemon(const struct vpad_config *cfg, struct daemon_ctx *ctx)
{
    ctx->cfg = cfg;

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
        if (policy_init_first_free(&ctx->policy, &ctx->slots) != 0) {
            log_error("cannot initialize the binding policy");
            slot_manager_shutdown(&ctx->slots);
            return 1;
        }

        rc = hotplug_init(&ctx->hotplug, NULL);
        if (rc != 0) {
            log_warn("no hotplug backend is available (%s): only devices "
                     "present at startup will be read", strerror(-rc));
        } else {
            ctx->hotplug_active = true;
        }

        log_info("v-pad running with %u virtual pad(s); "
                 "waiting for SIGINT/SIGTERM", ctx->slots.n_slots);
        exit_code = run_event_loop(ctx);

        hotplug_shutdown(&ctx->hotplug);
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
