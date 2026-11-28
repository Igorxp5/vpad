/* main.c - vpad command line entry point, signal handling and lifecycle.
 *
 * Runtime: creates the configured virtual pads, emits the neutral
 * startup state, scans /dev/input for physical joystick sources, binds
 * them through the configured bind policy (first-free, sticky or fixed),
 * forwards mapped batches to the bound slots, tracks hotplug
 * add/remove (udev monitor or inotify),
 * emits neutral on disconnect and waits on a signalfd until
 * SIGINT/SIGTERM.
 *
 * Also does per-source profile selection (mapping_select_profile), the
 * read-only `vpad discover` / `vpad list` subcommands
 * (docs/ARCHITECTURE.md §12.1) and the daemon query socket serving the
 * live slot/binding table over the §4.6 status protocol.
 *
 * Also runs the force feedback bridge: every slot's uinput control fd is
 * polled, UI_FF_UPLOAD/UI_FF_ERASE requests are answered immediately and
 * translated to the bound source through the per-slot FF bridge
 * (docs/ARCHITECTURE.md §5.5), plus the read-only `vpad doctor`
 * environment health check (§12.4).
 *
 * Exit codes:
 *   0  success
 *   1  runtime or configuration failure
 *   2  usage error
 */
#include "config/config.h"
#include "physical/hotplug.h"
#include "virtual/identity.h"
#include "control/ipc.h"
#include "core/log.h"
#include "physical/mapping.h"
#include "binding/policy.h"
#include "virtual/sink.h"
#include "virtual/sink_uinput.h"
#include "binding/slot.h"
#include "physical/source.h"
#include "physical/source_evdev.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Release version. Overridden at build time with -DVPAD_VERSION="x.y.z"
 * (the Makefile injects it from the VERSION file; packaging scripts and
 * CI pass it explicitly). The fallback only applies to hand-rolled
 * compiles that define nothing. */
#ifndef VPAD_VERSION
#define VPAD_VERSION "0.0.0-unknown"
#endif

/* Fixed source table: no heap allocation in the event hot path. */
#define VPAD_MAX_SOURCES 16u

/* Virtual pad identity (docs/ARCHITECTURE.md §5.1); mirrors slot.c. */
#define VPAD_PAD_VENDOR      0x045eu
#define VPAD_PAD_PRODUCT     0x028eu
#define VPAD_PAD_VERSION_BASE 0x0114u

/* epoll tags carried in epoll_event.data.u32. */
enum ep_tag {
    EP_SIGNAL = 0,
    EP_HOTPLUG = 1,
    EP_IPC = 2,                          /* daemon query socket listener */
    EP_SOURCE = 3,                       /* EP_SOURCE + source index */
    EP_SLOT = 3 + VPAD_MAX_SOURCES,      /* EP_SLOT + slot index (FF control) */
};

/* Upper bound on registered epoll fds: signal + hotplug + ipc + sources +
 * slot FF control fds. */
#define VPAD_EPOLL_FDS (3u + VPAD_MAX_SOURCES + VPAD_MAX_SLOTS)

/* Daemon context: the only mutable runtime state (AGENTS.md: no globals
 * outside the daemon context). */
struct daemon_ctx {
    struct slot_manager slots;
    struct policy policy;
    struct hotplug hotplug;
    struct source_evdev sources[VPAD_MAX_SOURCES];
    bool source_active[VPAD_MAX_SOURCES];
    struct gamepad_state last_emitted[VPAD_MAX_SOURCES];
    /* Fixed table of config-loaded profiles, one scratch slot per source
     * index: no heap allocation in the event hot path. */
    struct mapping_profile profile_scratch[VPAD_MAX_SOURCES];
    /* Canonical identity key per source table slot (§4.4), empty when the
     * unit has no usable identity source; served to `vpad list` (§4.6). */
    char source_key[VPAD_MAX_SOURCES][VPAD_IDENTITY_KEY_MAX];
    struct ipc_server ipc;               /* daemon query socket (§4.6) */
    bool ipc_active;
    const struct vpad_config *cfg;
    const char *uinput_path;               /* NULL = /dev/uinput */
    const char *input_dir;                 /* NULL = /dev/input */
    bool run_once;                         /* create pads, emit neutral, exit */
    bool hotplug_active;
};

static void usage(FILE *out, const char *prog)
{
    fprintf(out,
            "usage: %s [options]\n"
            "       %s discover [--config <path>] [--input-dir <dir>]\n"
            "       %s list [--config <path>] [--input-dir <dir>]\n"
            "       %s doctor [--config <path>] [--input-dir <dir>]\n"
            "                    [--uinput-path <path>]\n"
            "\n"
            "subcommands:\n"
            "  discover            probe the input directory and report\n"
            "                      each device's identity, candidate status\n"
            "                      and the mapping profile that would be\n"
            "                      chosen (read-only, never opens writes)\n"
            "  list                show configured slots, the vpad\n"
            "                      virtual pads currently present and, when\n"
            "                      the daemon's query socket is reachable,\n"
            "                      the live source-to-slot bindings\n"
            "  doctor              check the runtime environment: uinput\n"
            "                      node access, input device permissions,\n"
            "                      Steam Input pads and config sanity\n"
            "                      (exit 0 = no problems, 1 = problems)\n"
            "\n"
            "options:\n"
            "  -c, --config <path>   use this config file (must exist)\n"
            "  -C, --check-config    validate and print the effective config\n"
            "      --input-dir <dir> evdev directory for discover/list\n"
            "                        (default %s)\n"
            "      --socket <path>   daemon query socket path override\n"
            "                        ('none' disables it; default comes\n"
            "                        from [general] socket, see the docs)\n"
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
            prog, prog, prog, prog, "/dev/input", VPAD_UINPUT_DEFAULT_PATH);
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
    ctx->source_key[i][0] = '\0';
    gamepad_state_neutral(&ctx->last_emitted[i]);
}

/* udev applies node ownership and permissions asynchronously after the
 * kernel creates the device node (docs/RESEARCH.md §6.2): a node opened
 * in the moment after its device is registered can still be 0600
 * root:root, so an EACCES right after an add event is transient. Retry
 * briefly before giving up; the next hotplug event still retries as
 * before. Device attach is not the event hot path (AGENTS.md). */
#define CANDIDATE_OPEN_RETRIES 4u

static int open_candidate_node(const char *path)
{
    static const struct timespec retry_delay = { 0, 100000000L };
    for (unsigned int attempt = 0u;; attempt++) {
        int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            return fd;
        }
        int err = errno;
        if (err != EACCES || attempt >= CANDIDATE_OPEN_RETRIES) {
            if (err == EACCES) {
                log_warn("cannot open '%s': %s (giving up after %u "
                         "retries)", path, strerror(err),
                         CANDIDATE_OPEN_RETRIES);
            } else {
                log_warn("cannot open '%s': %s (will retry on the next "
                         "hotplug event)", path, strerror(err));
            }
            return -err;
        }
        log_debug("'%s' not accessible yet (udev may still be applying "
                  "its permissions): retry %u/%u", path, attempt + 1u,
                  CANDIDATE_OPEN_RETRIES);
        while (nanosleep(&retry_delay, NULL) != 0 && errno == EINTR) {
            /* Signals are blocked process-wide (signalfd); resume the
             * delay if anything else interrupted it. */
        }
    }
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

    int fd = open_candidate_node(path);
    if (fd < 0) {
        return fd;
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

    /* Make the probed FF capabilities visible to the FF bridge. */
    source_evdev_caps_from_probe(&probe, &se->base.ff);

    rc = source_open(&se->base, path);
    if (rc != 0) {
        /* The backend already logged (grab skip) and closed the fd. */
        return rc;
    }

    /* Identity first: the binding policy consults it for `slot =` pins
     * and sticky memory (§6.2). */
    struct vpad_device_info info;
    source_evdev_info_from_probe(&probe, &info);
    if (identity_build_canonical(&info, ctx->source_key[free_slot]) != 0) {
        ctx->source_key[free_slot][0] = '\0';
    }
    const struct policy_ctx pctx = {
        .info = &info,
        .canonical_key = ctx->source_key[free_slot],
    };

    int index = ctx->policy.ops->on_source_added(&ctx->policy, &se->base,
                                                 &pctx);
    if (index < 0) {
        source_close(&se->base);
        return index;
    }

    /* Pick the mapping profile for this unit once its slot is known
     * (device-section profile override, then the slot reference, then
     * auto matching). Events only flow after the epoll registration. */
    const char *slot_ref = "auto";
    if (index >= 0 && (uint32_t)index < ctx->cfg->slots) {
        slot_ref = ctx->cfg->slot[(uint32_t)index].profile;
    }
    const char *reason = "";
    const struct mapping_profile *prof = mapping_select_profile(
        &ctx->profile_scratch[free_slot], ctx->cfg, slot_ref, &info, &reason);
    if (prof == NULL) {
        ctx->policy.ops->on_source_removed(&ctx->policy, &se->base);
        source_close(&se->base);
        return -EINVAL;
    }
    source_evdev_set_profile(se, prof);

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
    log_info("source '%s' (%s) bound to slot %d (profile '%s': %s)",
             probe.name, path, index + 1, prof->name, reason);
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

/* --- query socket (docs/ARCHITECTURE.md §4.6) -------------------------------- */

/* Builds the status snapshot from daemon state only (no I/O): pad identity
 * is the deterministic §5.1 formula, bindings come from the slot manager
 * and the per-source canonical keys captured at bind time. */
static void build_status_snapshot(const struct daemon_ctx *ctx,
                                  struct vpad_status_snapshot *out)
{
    memset(out, 0, sizeof(*out));
    out->n_slots = ctx->slots.n_slots;
    for (uint32_t i = 0; i < ctx->slots.n_slots && i < VPAD_MAX_SLOTS; i++) {
        struct vpad_status_slot *s = &out->slots[i];
        s->index = i + 1u;
        snprintf(s->pad_name, sizeof(s->pad_name), "vpad Slot %u", i + 1u);
        snprintf(s->pad_phys, sizeof(s->pad_phys), "vpad/slot%u", i + 1u);
        s->vendor = VPAD_PAD_VENDOR;
        s->product = VPAD_PAD_PRODUCT;
        s->version = (uint16_t)(VPAD_PAD_VERSION_BASE + i);

        const struct source *bound = ctx->slots.slots[i].bound;
        if (bound == NULL) {
            continue;
        }
        for (unsigned int j = 0; j < VPAD_MAX_SOURCES; j++) {
            if (!ctx->source_active[j] || &ctx->sources[j].base != bound) {
                continue;
            }
            s->bound = true;
            snprintf(s->source_name, sizeof(s->source_name), "%s",
                     bound->name);
            const struct mapping_profile *prof = ctx->sources[j].profile;
            snprintf(s->profile, sizeof(s->profile), "%s",
                     (prof != NULL) ? prof->name : "(unknown)");
            snprintf(s->identity_key, sizeof(s->identity_key), "%s",
                     ctx->source_key[j]);
            break;
        }
    }
}

/* --- event loop ---------------------------------------------------------------- */

/* Event loop: signalfd + hotplug monitor + one fd per bound source
 * + one FF control fd per slot. Returns 0 on a clean signal-driven
 * shutdown, 1 on an internal error. */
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

    if (ctx->ipc_active) {
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN;
        ev.data.u32 = (uint32_t)EP_IPC;
        if (epoll_ctl(ep_fd, EPOLL_CTL_ADD, ctx->ipc.fd, &ev) != 0) {
            log_warn("registering the query socket with epoll failed: %s "
                     "('vpad list' will only show the offline view)",
                     strerror(errno));
            ipc_server_close(&ctx->ipc);
            ctx->ipc_active = false;
        }
    }

    scan_sources(ctx, ep_fd,
                 (ctx->input_dir != NULL) ? ctx->input_dir : "/dev/input");

    /* Poll every slot's FF control fd. A slot whose fd cannot be
     * registered logs loudly: uploads on that pad block the uploading
     * application until the daemon restarts (RESEARCH §6.3). */
    for (uint32_t i = 0; i < ctx->slots.n_slots; i++) {
        int ff_fd = slot_ff_fd(&ctx->slots, i + 1u);
        if (ff_fd < 0) {
            continue;
        }
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN;
        ev.data.u32 = (uint32_t)EP_SLOT + i;
        if (epoll_ctl(ep_fd, EPOLL_CTL_ADD, ff_fd, &ev) != 0) {
            log_error("registering the force feedback control fd of slot "
                      "%u with epoll failed: %s (applications uploading "
                      "effects on this pad will block)", i + 1u,
                      strerror(errno));
        }
    }

    int exit_code = 0;
    for (;;) {
        struct epoll_event events[VPAD_EPOLL_FDS];
        int n = epoll_wait(ep_fd, events, (int)VPAD_EPOLL_FDS, -1);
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
            if (tag == (uint32_t)EP_IPC) {
                /* One client per wakeup; concurrent clients queue in the
                 * listen backlog and are served sequentially. */
                struct vpad_status_snapshot snap;
                build_status_snapshot(ctx, &snap);
                int rc = ipc_server_serve(&ctx->ipc, &snap);
                if (rc < 0) {
                    log_warn("serving a query socket client failed: %s",
                             strerror(-rc));
                }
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
                continue;
            }
            if (tag >= (uint32_t)EP_SLOT &&
                tag < (uint32_t)EP_SLOT + VPAD_MAX_SLOTS) {
                uint32_t slot_index = tag - (uint32_t)EP_SLOT;
                int rc = slot_service_ff(&ctx->slots, slot_index + 1u);
                if (rc < 0) {
                    log_warn("servicing force feedback events on slot %u "
                             "failed: %s", slot_index + 1u, strerror(-rc));
                }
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

/* --- `vpad discover` / `vpad list` (read-only) ------------------------------ */

/* Human-readable exclusion reason for a non-candidate probe, or NULL when
 * the device would be bound. Mirrors source_evdev_is_candidate(). */
static const char *probe_exclusion_reason(const struct evdev_probe *probe)
{
    if (source_evdev_is_own_pad(probe->name)) {
        return "own vpad virtual pad";
    }
    if (source_evdev_is_steam_pad(probe)) {
        return "Steam Input virtual pad";
    }
    if (!source_evdev_has_joystick_bits(probe)) {
        return "no joystick capability bits";
    }
    return NULL;
}

/* Probe one node read-only. Returns 0 with the probe filled, a negative
 * errno when the node cannot be opened or is not an evdev device. */
static int probe_node_readonly(const char *path, struct evdev_probe *probe)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        log_warn("cannot open '%s': %s", path, strerror(err));
        return -err;
    }
    int rc = source_evdev_probe_fd(fd, probe);
    if (close(fd) != 0) {
        log_debug("closing '%s' failed: %s", path, strerror(errno));
    }
    return rc;
}

/* Same as probe_node_readonly but without the open-failure warning:
 * `vpad doctor` reports those itself, once aggregated. */
static int probe_node_quiet(const char *path, struct evdev_probe *probe)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -errno;
    }
    int rc = source_evdev_probe_fd(fd, probe);
    if (close(fd) != 0) {
        log_debug("closing '%s' failed: %s", path, strerror(errno));
    }
    return rc;
}

/* Prints identity, candidate status and the profile that the daemon
 * would select for this device (docs/ARCHITECTURE.md §12.1). */
static void discover_report(const struct vpad_config *cfg, const char *path,
                            const struct evdev_probe *probe,
                            struct mapping_profile *scratch)
{
    printf("%s: '%s' bus=%u id %04x:%04x version %04x\n", path, probe->name,
           (unsigned)probe->bustype, (unsigned)probe->vendor,
           (unsigned)probe->product, (unsigned)probe->version);
    if (probe->phys[0] != '\0') {
        printf("    phys: %s\n", probe->phys);
    }
    if (probe->uniq[0] != '\0') {
        printf("    uniq: %s\n", probe->uniq);
    }

    struct vpad_device_info info;
    source_evdev_info_from_probe(probe, &info);
    char key[VPAD_IDENTITY_KEY_MAX];
    if (identity_build_canonical(&info, key) == 0) {
        printf("    identity key: %s\n", key);
    } else {
        printf("    identity key: (no usable identity source)\n");
    }

    const struct vpad_device_config *dsec = config_match_device(cfg, &info);
    if (dsec != NULL) {
        printf("    device section: \"%s\"\n", dsec->key);
    }

    const char *excl = probe_exclusion_reason(probe);
    if (excl != NULL) {
        printf("    candidate: no (%s)\n", excl);
        return;
    }
    printf("    candidate: yes\n");

    /* Selection preview uses the first slot's reference: at daemon start
     * a first-free bind lands on the first free slot. */
    const char *slot_ref = (cfg->slots >= 1u) ? cfg->slot[0].profile : "auto";
    const char *reason = "";
    const struct mapping_profile *prof =
        mapping_select_profile(scratch, cfg, slot_ref, &info, &reason);
    if (prof != NULL) {
        printf("    profile: '%s' (%s)\n", prof->name, reason);
    }
}

static int cmd_discover(const struct vpad_config *cfg, const char *dir)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        fprintf(stderr, "vpad: cannot open input directory '%s': %s\n", dir,
                strerror(errno));
        return 1;
    }

    struct mapping_profile scratch;
    memset(&scratch, 0, sizeof(scratch));

    unsigned int found = 0u;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0) {
            continue;
        }
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);

        struct evdev_probe probe;
        int rc = probe_node_readonly(path, &probe);
        if (rc == -EACCES || rc == -EPERM) {
            printf("%s: cannot probe (no read permission; add the user to "
                   "the 'input' group)\n", path);
            continue;
        }
        if (rc != 0) {
            printf("%s: not an evdev device (%s)\n", path, strerror(-rc));
            continue;
        }
        found++;
        discover_report(cfg, path, &probe, &scratch);
    }
    closedir(d);

    if (found == 0u) {
        printf("no evdev devices found in '%s'\n", dir);
    }
    return 0;
}

/* Queries the running daemon over its query socket and prints the live
 * slot/binding table (§4.6). Any unreachability is reported clearly and
 * keeps `vpad list` at exit 0: the offline view above is still valid. */
static void print_live_bindings(const struct vpad_config *cfg,
                                const char *sock_override)
{
    const char *path = sock_override;
    if (path == NULL) {
        if (cfg->socket_disabled) {
            printf("daemon: query socket disabled ('socket = none')\n");
            return;
        }
        path = cfg->socket_path;
    }

    char resp[VPAD_IPC_RESP_MAX];
    size_t len = 0u;
    int rc = ipc_client_query(path, "status\n", resp, sizeof(resp), &len);
    if (rc == -ENOENT || rc == -ECONNREFUSED || rc == -ENOTSOCK) {
        printf("daemon: not reachable at '%s' (is the daemon running?); "
               "showing the offline view only\n", path);
        return;
    }
    if (rc != 0) {
        printf("daemon: query at '%s' failed: %s\n", path, strerror(-rc));
        return;
    }

    struct vpad_status_snapshot snap;
    rc = ipc_parse_status(resp, &snap);
    if (rc != 0) {
        printf("daemon: malformed status reply at '%s' (%s)\n", path,
               strerror(-rc));
        return;
    }

    printf("daemon: reachable at '%s' (protocol v%u)\n", path,
           VPAD_IPC_PROTO_VERSION);
    for (uint32_t i = 0; i < snap.n_slots; i++) {
        const struct vpad_status_slot *s = &snap.slots[i];
        printf("  slot %u: pad '%s' id %04x:%04x version %04x phys '%s'\n",
               s->index, s->pad_name, (unsigned)s->vendor,
               (unsigned)s->product, (unsigned)s->version, s->pad_phys);
        if (!s->bound) {
            printf("          free (no physical source bound)\n");
            continue;
        }
        printf("          bound: '%s' key %s profile '%s'\n", s->source_name,
               (s->identity_key[0] != '\0') ? s->identity_key : "(none)",
               s->profile);
    }
}

static int cmd_list(const struct vpad_config *cfg, const char *dir,
                    const char *sock_override)
{
    config_print(cfg, stdout);
    fputc('\n', stdout);

    unsigned int pads = 0u;
    DIR *d = opendir(dir);
    if (d == NULL) {
        fprintf(stderr, "vpad: cannot open input directory '%s': %s\n", dir,
                strerror(errno));
    } else {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strncmp(ent->d_name, "event", 5) != 0) {
                continue;
            }
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);

            struct evdev_probe probe;
            if (probe_node_readonly(path, &probe) != 0) {
                continue;
            }
            if (!source_evdev_is_own_pad(probe.name)) {
                continue;
            }
            pads++;
            unsigned int slot = 0u;
            if (probe.version >= 0x0114u &&
                probe.version < (uint16_t)(0x0114u + VPAD_MAX_SLOTS)) {
                slot = (unsigned int)(probe.version - 0x0114u) + 1u;
            }
            printf("live pad: %s '%s' id %04x:%04x", path, probe.name,
                   (unsigned)probe.vendor, (unsigned)probe.product);
            if (slot != 0u) {
                printf(" (slot %u)", slot);
            }
            fputc('\n', stdout);
        }
        closedir(d);
    }
    if (pads == 0u) {
        printf("live pads: none (is the vpad daemon running?)\n");
    }
    fputc('\n', stdout);
    print_live_bindings(cfg, sock_override);
    return 0;
}

/* --- `vpad doctor` (docs/ARCHITECTURE.md §12.4) ------------------------------
 * Read-only environment health check. Exit code contract: 0 = no problems,
 * 1 = at least one problem, 2 = usage (handled in main). */

struct doctor_report {
    unsigned problems;
    unsigned infos;
};

__attribute__((format(printf, 3, 0)))
static void doctor_vsay(struct doctor_report *r, const char *level,
                        const char *fmt, va_list ap)
{
    (void)r;
    printf("doctor: %s: ", level);
    vprintf(fmt, ap);
    fputc('\n', stdout);
}

static void doctor_problem(struct doctor_report *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    doctor_vsay(r, "problem", fmt, ap);
    va_end(ap);
    r->problems++;
}

static void doctor_info(struct doctor_report *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    doctor_vsay(r, "info", fmt, ap);
    va_end(ap);
    r->infos++;
}

static int cmd_doctor(const struct vpad_config *cfg, const char *dir,
                      const char *uinput_node, const char *sock_override)
{
    struct doctor_report rep = {0u, 0u};

    /* 1. The uinput node must exist and be openable read-write: the FF
     * bridge reads control events from the pad fds (RESEARCH §6.3). */
    const char *node = (uinput_node != NULL) ? uinput_node
                                             : VPAD_UINPUT_DEFAULT_PATH;
    struct stat st;
    if (stat(node, &st) != 0) {
        doctor_problem(&rep, "uinput node '%s' is missing (%s): load the "
                             "module with 'modprobe uinput'", node,
                       strerror(errno));
    } else if (access(node, R_OK | W_OK) != 0) {
        doctor_problem(&rep, "uinput node '%s' is not readable+writable "
                             "for this user (%s): create the 'vpad' group, "
                             "install packaging/99-vpad.rules (grants "
                             "GROUP=vpad MODE=0660) and add this user to "
                             "that group", node, strerror(errno));
    } else {
        printf("doctor: ok: uinput node '%s' is accessible\n", node);
    }

    /* 2. The evdev directory and its nodes must be readable. */
    DIR *d = opendir(dir);
    if (d == NULL) {
        doctor_problem(&rep, "cannot open input directory '%s': %s", dir,
                       strerror(errno));
    } else {
        unsigned int candidates = 0u;
        unsigned int own_pads = 0u;
        unsigned int unreadable = 0u;
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strncmp(ent->d_name, "event", 5) != 0) {
                continue;
            }
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);

            struct evdev_probe probe;
            int rc = probe_node_quiet(path, &probe);
            if (rc == -EACCES || rc == -EPERM) {
                unreadable++;
                continue;
            }
            if (rc != 0) {
                continue;              /* not an evdev device: not our show */
            }
            if (source_evdev_is_own_pad(probe.name)) {
                own_pads++;
                continue;
            }
            if (source_evdev_is_steam_pad(&probe)) {
                doctor_problem(&rep, "Steam Input virtual pad '%s' (%s, "
                                     "id %04x:%04x): disable Steam's "
                                     "desktop gamepad input or events will "
                                     "be delivered twice", path, probe.name,
                               (unsigned)probe.vendor,
                               (unsigned)probe.product);
                continue;
            }
            if (source_evdev_has_joystick_bits(&probe)) {
                candidates++;
            }
        }
        closedir(d);
        if (unreadable > 0u) {
            doctor_problem(&rep, "%u event node(s) in '%s' are not readable "
                                 "for this user: add this user to the "
                                 "'input' group", unreadable, dir);
        }
        doctor_info(&rep, "%u physical joystick source(s), %u vpad virtual "
                          "pad(s) visible in '%s'", candidates, own_pads,
                    dir);
    }

    /* 3. Build-time classification backend: without libudev the joystick
     * classification falls back to capability bits (degrades, §8.5). */
#ifdef VPAD_HAVE_UDEV
    printf("doctor: ok: built with libudev (exact udev classification)\n");
#else
    doctor_info(&rep, "built without libudev: joystick classification uses "
                      "the capability-bit fallback instead of udev "
                      "properties (§8.5)");
#endif

    /* 4. Daemon reachability is informational: `vpad doctor` also runs
     * before the daemon ever starts. */
    const char *sock = sock_override;
    if (sock == NULL) {
        if (!cfg->socket_disabled && cfg->socket_path[0] != '\0') {
            sock = cfg->socket_path;
        }
    }
    if (sock != NULL) {
        char resp[VPAD_IPC_RESP_MAX];
        size_t len = 0u;
        int rc = ipc_client_query(sock, "status\n", resp, sizeof(resp),
                                  &len);
        if (rc == 0) {
            printf("doctor: ok: daemon reachable at '%s'\n", sock);
        } else {
            doctor_info(&rep, "daemon not reachable at '%s' (%s): the "
                              "daemon is not running or the socket path is "
                              "wrong", sock, strerror(-rc));
        }
    }

    printf("doctor: %u problem(s), %u note(s)\n", rep.problems, rep.infos);
    return (rep.problems > 0u) ? 1 : 0;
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
        /* Query socket for `vpad list` (§4.6). Failure is not fatal: the
         * pads work, only the live-binding view degrades to offline. */
        if (!cfg->socket_disabled) {
            rc = ipc_server_open(&ctx->ipc, cfg->socket_path);
            if (rc != 0) {
                log_error("cannot create the query socket '%s': %s "
                          "('vpad list' will only show the offline view)",
                          cfg->socket_path, strerror(-rc));
            } else {
                ctx->ipc_active = true;
                log_info("query socket: %s", cfg->socket_path);
            }
        }

        if (policy_init(&ctx->policy, &ctx->slots, ctx->cfg) != 0) {
            log_error("cannot initialize the binding policy");
            ipc_server_close(&ctx->ipc);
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

        log_info("vpad running with %u virtual pad(s); "
                 "waiting for SIGINT/SIGTERM", ctx->slots.n_slots);
        exit_code = run_event_loop(ctx);

        if (ctx->ipc_active) {
            ipc_server_close(&ctx->ipc);
            ctx->ipc_active = false;
        }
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
    const char *cli_socket = NULL;
    const char *subcmd = NULL;                /* discover | list */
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
        } else if (strcmp(arg, "--input-dir") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "vpad: %s requires an argument\n", arg);
                usage(stderr, prog);
                return 2;
            }
            ctx.input_dir = argv[++i];
        } else if (strcmp(arg, "--socket") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "vpad: %s requires an argument\n", arg);
                usage(stderr, prog);
                return 2;
            }
            cli_socket = argv[++i];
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
            printf("vpad %s\n", VPAD_VERSION);
            return 0;
        } else if (arg[0] == '-') {
            fprintf(stderr, "vpad: unknown option '%s'\n", arg);
            usage(stderr, prog);
            return 2;
        } else if (strcmp(arg, "discover") == 0 || strcmp(arg, "list") == 0 ||
                   strcmp(arg, "doctor") == 0) {
            if (subcmd != NULL) {
                fprintf(stderr, "vpad: more than one subcommand given "
                                "('%s' and '%s')\n", subcmd, arg);
                usage(stderr, prog);
                return 2;
            }
            subcmd = arg;
        } else {
            fprintf(stderr, "vpad: unknown subcommand '%s'\n", arg);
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

    /* --socket overrides the [general] socket key (§4.6). */
    if (cli_socket != NULL) {
        if (strcmp(cli_socket, "none") == 0) {
            cfg.socket_disabled = true;
            cfg.socket_path[0] = '\0';
        } else if (cli_socket[0] != '/' ||
                   strlen(cli_socket) > VPAD_SOCKET_PATH_MAX) {
            fprintf(stderr, "vpad: --socket expects an absolute path or "
                            "'none' (maximum %d characters)\n",
                    VPAD_SOCKET_PATH_MAX);
            return 2;
        } else {
            snprintf(cfg.socket_path, sizeof(cfg.socket_path), "%s",
                     cli_socket);
            cfg.socket_disabled = false;
        }
    }

    const char *input_dir =
        (ctx.input_dir != NULL) ? ctx.input_dir : "/dev/input";

    if (subcmd != NULL) {
        const char *sock_for_cmd =
            (cli_socket != NULL && !cfg.socket_disabled) ? cfg.socket_path
                                                         : NULL;
        if (strcmp(subcmd, "discover") == 0) {
            return cmd_discover(&cfg, input_dir);
        }
        if (strcmp(subcmd, "doctor") == 0) {
            return cmd_doctor(&cfg, input_dir, ctx.uinput_path,
                              sock_for_cmd);
        }
        return cmd_list(&cfg, input_dir, sock_for_cmd);
    }

    if (check_config) {
        config_print(&cfg, stdout);
        return 0;
    }

    return run_daemon(&cfg, &ctx);
}
