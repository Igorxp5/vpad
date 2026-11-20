/* sink_uinput.c - uinput output backend (M1).
 *
 * Creates one Xbox 360-compatible virtual pad per sink object through
 * /dev/uinput: identity per docs/ARCHITECTURE.md §5.1, the full capability
 * set of §5.2 (buttons, axes with UI_ABS_SETUP metadata, hat) plus the
 * EV_FF/FF_RUMBLE advertisement. UI_FF_UPLOAD/UI_FF_ERASE handling arrives
 * in M4; until then uploaded effects are simply never read from the uinput
 * fd and stay unhandled.
 *
 * Verified kernel API facts used here are recorded in docs/RESEARCH.md §6.3.
 */
#include "sink_uinput.h"
#include "log.h"
#include "source.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <linux/input.h>
#include <linux/uinput.h>

/* ff_effects_max limit (docs/ARCHITECTURE.md §5.2). */
#define VPAD_FF_EFFECTS_MAX 16u

/* Data-driven capability tables (AGENTS.md: keep tables data-driven). */
static const unsigned int ev_bits[] = { EV_KEY, EV_ABS, EV_FF };

/* Indexed by enum vpad_button_bit; order must match source.h. */
static const unsigned int key_codes[] = {
    BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR,
    BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR,
};

_Static_assert(sizeof(key_codes) / sizeof(key_codes[0]) == VPAD_BTN_COUNT,
               "key_codes table must match enum vpad_button_bit");

struct abs_def {
    unsigned int code;
    struct input_absinfo info;         /* min/max per ARCHITECTURE §5.2 */
};

/* resolution=1, fuzz=0, flat=0: no kernel-side deadzone; SDL and games
 * apply their own. Pinned in ARCHITECTURE §5.2.1. */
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

static int ioctl_step(int fd, unsigned long request, void *arg,
                      const char *request_name, const char *node)
{
    if (ioctl(fd, request, arg) != 0) {
        int err = errno;
        log_error("uinput setup ioctl %s failed on node '%s': %s",
                  request_name, node, strerror(err));
        return -err;
    }
    return 0;
}

/* Bit-style ioctls (UI_SET_*BIT) take the code as the third argument;
 * funnel it through uintptr_t so no pointer/int conversion warnings
 * appear under -Wconversion. */
static void *bit_arg(unsigned int code)
{
    return (void *)(uintptr_t)code;
}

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

static int uinput_create(struct sink *snk, const struct sink_config *cfg)
{
    struct sink_uinput *su = (struct sink_uinput *)snk;
    if (su->created) {
        log_error("uinput pad '%s' is already created", su->name);
        return -EBUSY;
    }

    const char *node = (cfg->device_node != NULL && cfg->device_node[0] != '\0')
        ? cfg->device_node
        : VPAD_UINPUT_DEFAULT_PATH;

    /* uinput control events (UI_FF_UPLOAD/...) are readable from a
     * write-only fd, so O_WRONLY is sufficient (RESEARCH §6.3). */
    int fd = open(node, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        log_error("cannot open uinput device node '%s': %s "
                  "(check that the uinput module is loaded and the node "
                  "permissions allow access)", node, strerror(err));
        return -err;
    }

    int rc = 0;
    for (size_t i = 0; i < sizeof(ev_bits) / sizeof(ev_bits[0]); i++) {
        rc = ioctl_step(fd, UI_SET_EVBIT, bit_arg(ev_bits[i]),
                        "UI_SET_EVBIT", node);
        if (rc != 0) {
            goto fail;
        }
    }
    for (size_t i = 0; i < sizeof(key_codes) / sizeof(key_codes[0]); i++) {
        rc = ioctl_step(fd, UI_SET_KEYBIT, bit_arg(key_codes[i]),
                        "UI_SET_KEYBIT", node);
        if (rc != 0) {
            goto fail;
        }
    }
    for (size_t i = 0; i < sizeof(abs_defs) / sizeof(abs_defs[0]); i++) {
        rc = ioctl_step(fd, UI_SET_ABSBIT, bit_arg(abs_defs[i].code),
                        "UI_SET_ABSBIT", node);
        if (rc != 0) {
            goto fail;
        }
    }
    rc = ioctl_step(fd, UI_SET_FFBIT, bit_arg(FF_RUMBLE),
                    "UI_SET_FFBIT", node);
    if (rc != 0) {
        goto fail;
    }

    struct uinput_setup setup;
    memset(&setup, 0, sizeof(setup));
    setup.id.bustype = BUS_USB;
    setup.id.vendor = cfg->vendor;
    setup.id.product = cfg->product;
    setup.id.version = cfg->version;
    snprintf(setup.name, sizeof(setup.name), "%s", cfg->name);
    setup.ff_effects_max = VPAD_FF_EFFECTS_MAX;
    rc = ioctl_step(fd, UI_DEV_SETUP, &setup, "UI_DEV_SETUP", node);
    if (rc != 0) {
        goto fail;
    }

    for (size_t i = 0; i < sizeof(abs_defs) / sizeof(abs_defs[0]); i++) {
        struct uinput_abs_setup abs;
        memset(&abs, 0, sizeof(abs));
        abs.code = (__u16)abs_defs[i].code;
        abs.absinfo = abs_defs[i].info;
        rc = ioctl_step(fd, UI_ABS_SETUP, &abs, "UI_ABS_SETUP", node);
        if (rc != 0) {
            goto fail;
        }
    }

    /* UI_SET_PHYS takes a pointer to a NUL-terminated string. */
    char phys[64];
    snprintf(phys, sizeof(phys), "%s", cfg->phys);
    rc = ioctl_step(fd, UI_SET_PHYS, phys, "UI_SET_PHYS", node);
    if (rc != 0) {
        goto fail;
    }

    rc = ioctl_step(fd, UI_DEV_CREATE, NULL, "UI_DEV_CREATE", node);
    if (rc != 0) {
        goto fail;
    }

    su->fd = fd;
    su->created = true;
    snprintf(su->name, sizeof(su->name), "%s", cfg->name);
    log_info("created virtual pad '%s' (phys '%s', version 0x%04x)",
             su->name, phys, (unsigned int)cfg->version);
    return 0;

fail:
    if (close(fd) != 0) {
        log_warn("closing uinput fd after a failed setup of '%s' failed: %s",
                 cfg->name, strerror(errno));
    }
    return rc;
}

/* Emits the full state as one batch (all buttons, all axes) followed by a
 * single SYN_REPORT. No heap allocation: the batch lives on the stack. */
static int uinput_emit(struct sink *snk, const struct gamepad_state *state)
{
    struct sink_uinput *su = (struct sink_uinput *)snk;
    if (!su->created) {
        log_error("cannot emit state on uncreated uinput pad");
        return -EINVAL;
    }

    const size_t key_n = sizeof(key_codes) / sizeof(key_codes[0]);
    const size_t abs_n = sizeof(abs_defs) / sizeof(abs_defs[0]);
    struct input_event batch[VPAD_BTN_COUNT + sizeof(abs_defs) /
                            sizeof(abs_defs[0]) + 1u];
    memset(batch, 0, sizeof(batch));

    size_t n = 0;
    for (size_t b = 0; b < key_n; b++) {
        batch[n].type = EV_KEY;
        batch[n].code = (__u16)key_codes[b];
        batch[n].value = (int)((state->buttons >> b) & 1u);
        n++;
    }
    for (size_t a = 0; a < abs_n; a++) {
        int value = 0;
        int rc = abs_value(abs_defs[a].code, state, &value);
        if (rc != 0) {
            log_error("axis code %u has no gamepad_state mapping",
                      abs_defs[a].code);
            return rc;
        }
        batch[n].type = EV_ABS;
        batch[n].code = (__u16)abs_defs[a].code;
        batch[n].value = value;
        n++;
    }
    batch[n].type = EV_SYN;
    batch[n].code = SYN_REPORT;
    batch[n].value = 0;
    n++;

    size_t bytes = n * sizeof(batch[0]);
    ssize_t written = write(su->fd, batch, bytes);
    if (written != (ssize_t)bytes) {
        int err = errno;
        log_error("writing %zu input events to uinput pad '%s' failed: %s",
                  bytes, su->name,
                  (written < 0) ? strerror(err) : "short write");
        return (written < 0) ? -err : -EIO;
    }
    return 0;
}

static void uinput_destroy(struct sink *snk)
{
    struct sink_uinput *su = (struct sink_uinput *)snk;
    if (!su->created) {
        return;
    }
    if (ioctl(su->fd, UI_DEV_DESTROY) != 0) {
        log_warn("UI_DEV_DESTROY failed for pad '%s': %s",
                 su->name, strerror(errno));
    }
    if (close(su->fd) != 0) {
        log_warn("closing the uinput fd of pad '%s' failed: %s",
                 su->name, strerror(errno));
    }
    su->fd = -1;
    su->created = false;
    log_info("destroyed virtual pad '%s'", su->name);
}

static const struct sink_ops uinput_ops = {
    .create = uinput_create,
    .emit = uinput_emit,
    .handle_ff = NULL,                 /* FF bridge arrives in M4 */
    .destroy = uinput_destroy,
};

const struct sink_backend sink_uinput_backend = {
    .ops = &uinput_ops,
    .object_size = sizeof(struct sink_uinput),
};

int sink_uinput_init(struct sink_uinput *snk)
{
    if (snk == NULL) {
        return -EINVAL;
    }
    memset(snk, 0, sizeof(*snk));
    snk->base.ops = &uinput_ops;
    snk->fd = -1;
    snk->created = false;
    return 0;
}
