/* sink_kernel.c - persistent kernel-sink output backend (M5).
 *
 * Talks to the vpad_ctl kernel module (src/kernel/vpad_ctl.c) over its
 * character device using the fixed-size record ABI shared through
 * src/kernel/vpad_ctl_uapi.h. The pads are owned by the module: this backend
 * never sends DESTROY, so daemon shutdown/restart keeps them alive and a
 * later daemon re-adopts them (docs/ARCHITECTURE.md §5.6).
 *
 * One sink == one open()ed control file; the module routes that pad's
 * force-feedback requests to this fd only, mirroring the uinput backend's
 * per-fd UI_FF delivery. The capability tables below must stay identical
 * to the uinput backend's (§5.2): a mismatch would make the module refuse
 * to re-adopt a persistent pad after a restart.
 */
#include "virtual/sink_kernel.h"
#include "core/log.h"
#include "physical/source.h"
#include "virtual/ff.h"
#include "vpad_ctl_uapi.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <linux/input.h>

_Static_assert(sizeof(struct vpad_ctl_create) == VPAD_CTL_RECORD_SIZE,
               "create record must match the module ABI");
_Static_assert(sizeof(struct vpad_ctl_emit) == VPAD_CTL_RECORD_SIZE,
               "emit record must match the module ABI");
_Static_assert(sizeof(struct vpad_ctl_ff_request) == VPAD_CTL_RECORD_SIZE,
               "ff request record must match the module ABI");
_Static_assert(sizeof(struct vpad_ctl_query) == VPAD_CTL_RECORD_SIZE,
               "query record must match the module ABI");
_Static_assert(sizeof(struct vpad_ctl_query_result) == VPAD_CTL_RECORD_SIZE,
               "query result record must match the module ABI");

/* Wait bounded by polls so a wedged module can never hang the daemon. */
#define KERNEL_CREATE_TIMEOUT_MS 5000
#define KERNEL_CREATE_POLL_STEP_MS 50

/* Capability tables identical to sink_uinput.c (ARCHITECTURE §5.2). */
static const unsigned int key_codes[] = {
    BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR,
    BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR,
};

_Static_assert(sizeof(key_codes) / sizeof(key_codes[0]) <= VPAD_CTL_MAX_KEYS,
               "key table must fit the create record");

struct abs_def {
    unsigned int code;
    struct input_absinfo info;
};

static const struct abs_def abs_defs[] = {
    { ABS_X,     { 0, -32768, 32767, 0, 0, 1 } },
    { ABS_Y,     { 0, -32768, 32767, 0, 0, 1 } },
    { ABS_RX,    { 0, -32768, 32767, 0, 0, 1 } },
    { ABS_RY,    { 0, -32768, 32767, 0, 0, 1 } },
    { ABS_Z,     { 0, 0, 255, 0, 0, 1 } },
    { ABS_RZ,    { 0, 0, 255, 0, 0, 1 } },
    { ABS_HAT0X, { 0, -1, 1, 0, 0, 1 } },
    { ABS_HAT0Y, { 0, -1, 1, 0, 0, 1 } },
};

static const unsigned int ff_bits[] = { FF_RUMBLE, FF_CONSTANT };

_Static_assert(sizeof(abs_defs) / sizeof(abs_defs[0]) == VPAD_CTL_MAX_AXES,
               "axis table size must match the create record capacity");

/* Maps an evdev abs code to the current value of one gamepad_state axis. */
static int abs_value(unsigned int code, const struct gamepad_state *st,
                     int *out)
{
    switch (code) {
    case ABS_X:     *out = (int)st->lx;    return 0;
    case ABS_Y:     *out = (int)st->ly;    return 0;
    case ABS_RX:    *out = (int)st->rx;    return 0;
    case ABS_RY:    *out = (int)st->ry;    return 0;
    case ABS_Z:     *out = (int)st->lt;    return 0;
    case ABS_RZ:    *out = (int)st->rt;    return 0;
    case ABS_HAT0X: *out = (int)st->hat_x; return 0;
    case ABS_HAT0Y: *out = (int)st->hat_y; return 0;
    default:        return -EINVAL;
    }
}

/* Read one record from the control fd, waiting at most timeout_ms.
 * FF requests received while waiting are answered immediately with a
 * refusal so the module's queue cannot fill during creation.
 * Returns 0 with *out filled, -ETIMEDOUT, or negative errno. */
static int kernel_read_record(int fd, union vpad_ctl_any *out,
                              unsigned int timeout_ms, const char *node)
{
    unsigned int waited = 0u;

    for (;;) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1u, (int)(timeout_ms - waited));
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -errno;
        }
        if (pr == 0) {
            return -ETIMEDOUT;
        }
        ssize_t n = read(fd, out, sizeof(*out));
        if (n < 0) {
            int err = errno;
            if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
                continue;
            }
            return -err;
        }
        if (n != (ssize_t)sizeof(*out)) {
            log_error("short read (%zd bytes) from kernel sink node '%s'",
                      n, node);
            return -EIO;
        }
        if (out->hdr.type == VPAD_CTL_REC_FF_REQUEST) {
            const struct vpad_ctl_ff_request *req = &out->ff_request;
            struct vpad_ctl_ff_reply rep;

            memset(&rep, 0, sizeof(rep));
            rep.type = VPAD_CTL_REC_FF_REPLY;
            rep.slot = req->slot;
            rep.kind = req->kind;
            rep.request_id = req->request_id;
            rep.effect_id = req->effect_id;
            rep.retval = -ESHUTDOWN;
            ssize_t w = write(fd, &rep, sizeof(rep));

            (void)w; /* best effort during creation only */
            continue;
        }
        return 0;
    }
}

/* Parses the 1-based slot number out of the "vpad/slotN" phys id.
 * Returns 0 when absent or out of range. */
static unsigned char kernel_parse_slot(const char *phys)
{
    const char *tail = strstr(phys, "slot");

    if (tail == NULL) {
        return 0u;
    }
    char *end = NULL;
    long slot = strtol(tail + 4, &end, 10);

    if (end == tail + 4 || slot < 1 || slot > 255) {
        return 0u;
    }
    return (unsigned char)slot;
}

/* Fills the CREATE record derived from the pad configuration. */
static int kernel_build_create(struct vpad_ctl_create *cr,
                               const struct sink_config *cfg)
{
    memset(cr, 0, sizeof(*cr));
    cr->type = VPAD_CTL_REC_CREATE;
    cr->slot = kernel_parse_slot(cfg->phys);
    if (cr->slot == 0u) {
        log_error("cannot derive slot number from phys '%s'", cfg->phys);
        return -EINVAL;
    }
    cr->bustype = BUS_USB;
    cr->vendor = cfg->vendor;
    cr->product = cfg->product;
    cr->version = cfg->version;
    snprintf((char *)cr->name, sizeof(cr->name), "%s", cfg->name);
    snprintf((char *)cr->phys, sizeof(cr->phys), "%s", cfg->phys);

    cr->n_keys = (unsigned int)(sizeof(key_codes) / sizeof(key_codes[0]));
    for (unsigned int i = 0u; i < cr->n_keys; i++) {
        cr->key_codes[i] = (unsigned short)key_codes[i];
    }
    cr->n_abs = (unsigned int)(sizeof(abs_defs) / sizeof(abs_defs[0]));
    for (unsigned int i = 0u; i < cr->n_abs; i++) {
        struct vpad_ctl_abs *a =
            (struct vpad_ctl_abs *)&cr->abs[i * 6u];

        a->code = abs_defs[i].code;
        a->minimum = abs_defs[i].info.minimum;
        a->maximum = abs_defs[i].info.maximum;
        a->fuzz = abs_defs[i].info.fuzz;
        a->flat = abs_defs[i].info.flat;
        a->resolution = abs_defs[i].info.resolution;
    }
    cr->n_ff = (unsigned int)(sizeof(ff_bits) / sizeof(ff_bits[0]));
    for (unsigned int i = 0u; i < cr->n_ff; i++) {
        cr->ff_codes[i] = (unsigned short)ff_bits[i];
    }
    return 0;
}

/* Runs the CREATE/CREATE_RESULT handshake on an open control fd. Does
 * not close fd on failure (the caller owns it). */
static int kernel_handshake(int fd, const struct sink_config *cfg,
                            const char *node, bool *out_reused)
{
    struct vpad_ctl_create cr;
    int rc = kernel_build_create(&cr, cfg);
    if (rc != 0) {
        return rc;
    }

    ssize_t written = write(fd, &cr, sizeof(cr));
    if (written != (ssize_t)sizeof(cr)) {
        int err = (written < 0) ? errno : EIO;

        log_error("sending CREATE to kernel sink node '%s' failed: %s",
                  node, strerror(err));
        return -err;
    }

    union vpad_ctl_any rec;
    rc = kernel_read_record(fd, &rec, KERNEL_CREATE_TIMEOUT_MS, node);
    if (rc != 0) {
        log_error("waiting for the kernel sink CREATE result of pad '%s' "
                  "failed: %s", cfg->name, strerror(-rc));
        return rc;
    }
    if (rec.hdr.type != VPAD_CTL_REC_CREATE_RESULT) {
        log_error("kernel sink sent record type %u instead of a CREATE "
                  "result for pad '%s'", (unsigned int)rec.hdr.type,
                  cfg->name);
        return -EIO;
    }
    struct vpad_ctl_create_result *res = &rec.create_result;
    if (res->result != 0) {
        log_error("kernel sink refused pad '%s' (slot %u): %s", cfg->name,
                  (unsigned int)res->slot, strerror((int)(-res->result)));
        return (int)res->result;
    }
    *out_reused = (res->reused != 0u);
    return 0;
}

static void kernel_log_created(const struct sink_kernel *sk,
                               const struct sink_config *cfg, bool reused)
{
    if (reused) {
        log_info("re-adopted persistent virtual pad '%s' (phys '%s', "
                 "version 0x%04x): kept alive across daemon restarts",
                 sk->name, cfg->phys, (unsigned int)cfg->version);
    } else {
        log_info("created virtual pad '%s' (phys '%s', version 0x%04x) "
                 "through the kernel sink", sk->name, cfg->phys,
                 (unsigned int)cfg->version);
    }
}

static int kernel_create(struct sink *snk, const struct sink_config *cfg)
{
    struct sink_kernel *sk = (struct sink_kernel *)snk;
    if (sk->created) {
        log_error("kernel sink pad '%s' is already created", sk->name);
        return -EBUSY;
    }

    const char *node = (cfg->device_node != NULL && cfg->device_node[0] != '\0')
        ? cfg->device_node
        : VPAD_SINK_KERNEL_DEFAULT_PATH;

    /* O_NONBLOCK is mandatory: the daemon registers this fd in epoll and
     * must never sleep in read() (the module's poll may report more than
     * strictly queued data; a blocking fd deadlocks the event loop). */
    int fd = open(node, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        log_error("cannot open kernel sink node '%s': %s (check that the "
                  "vpad_ctl module is loaded and its node permissions "
                  "allow access)", node, strerror(err));
        return -err;
    }

    bool reused = false;
    int rc = kernel_handshake(fd, cfg, node, &reused);
    if (rc != 0) {
        close(fd);
        return rc;
    }

    sk->fd = fd;
    sk->created = true;
    sk->slot = kernel_parse_slot(cfg->phys);
    snprintf(sk->name, sizeof(sk->name), "%s", cfg->name);
    kernel_log_created(sk, cfg, reused);
    return 0;
}

int sink_kernel_create_on_fd(struct sink_kernel *snk, int fd,
                             const struct sink_config *cfg,
                             const struct vpad_ctl_create_result *create_result)
{
    if (snk == NULL || fd < 0 || cfg == NULL || create_result == NULL) {
        return -EINVAL;
    }
    if (snk->created) {
        return -EBUSY;
    }

    /* Test seam: write the real CREATE record, then apply the provided
     * CREATE_RESULT instead of waiting for the module's answer. */
    struct vpad_ctl_create cr;
    int rc = kernel_build_create(&cr, cfg);
    if (rc != 0) {
        return rc;
    }
    ssize_t written = write(fd, &cr, sizeof(cr));
    if (written != (ssize_t)sizeof(cr)) {
        int err = (written < 0) ? errno : EIO;
        return -err;
    }
    bool reused = (create_result->reused != 0u);
    if (create_result->result != 0) {
        return create_result->result;
    }

    snk->fd = fd;
    snk->created = true;
    snk->slot = kernel_parse_slot(cfg->phys);
    snprintf(snk->name, sizeof(snk->name), "%s", cfg->name);
    kernel_log_created(snk, cfg, reused);
    return 0;
}

/* Emits the full state as one batch of EMIT records ending in SYN_REPORT.
 * No heap allocation: the batch lives on the stack (~5 KiB). */
static int kernel_emit(struct sink *snk, const struct gamepad_state *state)
{
    struct sink_kernel *sk = (struct sink_kernel *)snk;
    if (!sk->created) {
        log_error("cannot emit state on an uncreated kernel sink pad");
        return -EINVAL;
    }

    const size_t key_n = sizeof(key_codes) / sizeof(key_codes[0]);
    const size_t abs_n = sizeof(abs_defs) / sizeof(abs_defs[0]);
    struct vpad_ctl_emit batch[VPAD_BTN_COUNT + VPAD_CTL_MAX_AXES + 1u];

    size_t n = 0u;
    for (size_t b = 0u; b < key_n; b++) {
        memset(&batch[n], 0, sizeof(batch[n]));
        batch[n].type = VPAD_CTL_REC_EMIT;
        batch[n].ev_type = EV_KEY;
        batch[n].ev_code = (unsigned short)key_codes[b];
        batch[n].value = (int)((state->buttons >> b) & 1u);
        n++;
    }
    for (size_t a = 0u; a < abs_n; a++) {
        int value = 0;
        int rc = abs_value(abs_defs[a].code, state, &value);

        if (rc != 0) {
            log_error("axis code %u has no gamepad_state mapping",
                      abs_defs[a].code);
            return rc;
        }
        memset(&batch[n], 0, sizeof(batch[n]));
        batch[n].type = VPAD_CTL_REC_EMIT;
        batch[n].ev_type = EV_ABS;
        batch[n].ev_code = (unsigned short)abs_defs[a].code;
        batch[n].value = value;
        n++;
    }
    memset(&batch[n], 0, sizeof(batch[n]));
    batch[n].type = VPAD_CTL_REC_EMIT;
    batch[n].ev_type = EV_SYN;
    batch[n].ev_code = SYN_REPORT;
    batch[n].value = 0;
    n++;

    for (size_t i = 0u; i < n; i++) {
        batch[i].slot = sk->slot;
    }

    size_t bytes = n * sizeof(batch[0]);
    ssize_t written = write(sk->fd, batch, bytes);
    if (written != (ssize_t)bytes) {
        int err = (written < 0) ? errno : EIO;

        log_error("writing %zu input events to kernel sink pad '%s' "
                  "failed: %s", bytes, sk->name, strerror(err));
        return -err;
    }
    return 0;
}

/* --- force feedback (docs/ARCHITECTURE.md §5.5) ---------------------------- */

static int kernel_ff_fd(const struct sink *snk)
{
    const struct sink_kernel *sk = (const struct sink_kernel *)snk;

    return sk->created ? sk->fd : -1;
}

static void kernel_answer_ff(int fd, const struct vpad_ctl_ff_request *req,
                             int retval)
{
    struct vpad_ctl_ff_reply rep;

    memset(&rep, 0, sizeof(rep));
    rep.type = VPAD_CTL_REC_FF_REPLY;
    rep.slot = req->slot;
    rep.kind = req->kind;
    rep.request_id = req->request_id;
    rep.effect_id = req->effect_id;
    rep.retval = (int)retval;
    if (write(fd, &rep, sizeof(rep)) < 0) {
        log_warn("answering kernel sink FF request %u failed: %s",
                 (unsigned int)req->request_id, strerror(errno));
    }
}

static void kernel_handle_ff_request(int fd, const struct vpad_ctl_ff_request *req,
                                     struct ff_bridge *bridge,
                                     const char *name)
{
    int rc;

    switch (req->kind) {
    case VPAD_CTL_FF_UPLOAD: {
        struct ff_effect effect;

        memset(&effect, 0, sizeof(effect));
        effect.id = (short)req->effect_id;
        effect.type = (unsigned short)req->ff_type;
        effect.direction = req->ff_direction; /* both u16 */
        effect.replay.length = (unsigned short)req->period;
        effect.u.rumble.weak_magnitude = req->weak_magnitude;
        effect.u.rumble.strong_magnitude = req->strong_magnitude;
        if (effect.type == FF_CONSTANT) {
            effect.u.constant.level = (short)((int)req->strong_magnitude *
                                              1000 / 0xFFFF);
        }
        rc = ff_handle_upload(bridge, &effect);
        kernel_answer_ff(fd, req, rc);
        break;
    }
    case VPAD_CTL_FF_ERASE:
        rc = ff_handle_erase(bridge, req->effect_id);
        kernel_answer_ff(fd, req, rc);
        break;
    case VPAD_CTL_FF_PLAY:
        rc = ff_handle_play(bridge, req->effect_id, true);
        if (rc == -ENOENT) {
            log_debug("play of unknown effect id %u on pad '%s' ignored",
                      (unsigned int)req->effect_id, name);
        } else if (rc < 0) {
            log_warn("forwarding FF play (effect %u) on kernel sink pad "
                     "'%s' failed: %s", (unsigned int)req->effect_id,
                     name, strerror(-rc));
        }
        kernel_answer_ff(fd, req, 0);
        break;
    default:
        log_warn("unknown kernel sink FF request kind %u on pad '%s'",
                 (unsigned int)req->kind, name);
        kernel_answer_ff(fd, req, -EOPNOTSUPP);
        break;
    }
}

static int kernel_service_ff(struct sink *snk, struct ff_bridge *bridge)
{
    struct sink_kernel *sk = (struct sink_kernel *)snk;
    if (!sk->created) {
        return -EINVAL;
    }

    /* Never block the event loop: only drain when poll says data is
     * queued (the fd is O_NONBLOCK from the daemon; blocking when it came
     * in through the test seam, so the poll guard is load-bearing). */
    struct pollfd pfd = { .fd = sk->fd, .events = POLLIN };
    int pr = poll(&pfd, 1u, 0);
    if (pr < 0) {
        return (errno == EINTR) ? 0 : -errno;
    }
    if (pr == 0) {
        return 0;
    }

    struct vpad_ctl_ff_request reqs[8];
    ssize_t n = read(sk->fd, reqs, sizeof(reqs));
    if (n < 0) {
        int err = errno;

        if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
            return 0;
        }
        return -err;
    }
    if (n == 0) {
        return 0;
    }

    size_t whole = (size_t)n / VPAD_CTL_RECORD_SIZE;
    if (whole * VPAD_CTL_RECORD_SIZE != (size_t)n) {
        log_warn("ignoring %zu trailing byte(s) from kernel sink pad '%s': "
                 "partial record", (size_t)n - whole * VPAD_CTL_RECORD_SIZE,
                 sk->name);
    }

    for (size_t i = 0u; i < whole; i++) {
        const struct vpad_ctl_ff_request *req = &reqs[i];

        if (req->type == VPAD_CTL_REC_FF_REQUEST) {
            kernel_handle_ff_request(sk->fd, req, bridge, sk->name);
        } else if (req->type == VPAD_CTL_REC_CREATE_RESULT) {
            log_debug("ignoring late CREATE result on kernel sink pad '%s'",
                      sk->name);
        } else {
            log_debug("ignoring unexpected record type %u from kernel sink "
                      "pad '%s'", (unsigned int)req->type, sk->name);
        }
    }
    return (int)whole;
}

/* Destroy does NOT ask the module to remove the pad: persistence is the
 * whole point of this backend. Closing the fd only detaches this daemon;
 * the module logs the pads staying alive (docs/ARCHITECTURE.md §5.6). */
static void kernel_destroy(struct sink *snk)
{
    struct sink_kernel *sk = (struct sink_kernel *)snk;

    if (!sk->created) {
        return;
    }
    if (close(sk->fd) != 0) {
        log_warn("closing the kernel sink fd of pad '%s' failed: %s",
                 sk->name, strerror(errno));
    }
    sk->fd = -1;
    sk->created = false;
    log_info("detached from persistent virtual pad '%s' (it stays alive "
             "until the vpad_ctl module is unloaded)", sk->name);
}

static const struct sink_ops kernel_ops = {
    .create = kernel_create,
    .emit = kernel_emit,
    .ff_fd = kernel_ff_fd,
    .service_ff = kernel_service_ff,
    .destroy = kernel_destroy,
};

const struct sink_backend sink_kernel_backend = {
    .ops = &kernel_ops,
    .object_size = sizeof(struct sink_kernel),
};

int sink_kernel_init(struct sink_kernel *snk)
{
    if (snk == NULL) {
        return -EINVAL;
    }
    memset(snk, 0, sizeof(*snk));
    snk->base.ops = &kernel_ops;
    snk->fd = -1;
    snk->created = false;
    return 0;
}
