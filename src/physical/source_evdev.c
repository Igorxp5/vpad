/* source_evdev.c - evdev physical source backend.
 *
 * Implements docs/ARCHITECTURE.md §8: open O_RDWR | O_NONBLOCK,
 * EVIOCSCLOCKID(CLOCK_MONOTONIC), EVIOCGRAB with the configured
 * grab_failed policy, identity/capability probing (EVIOCGNAME, EVIOCGID,
 * EVIOCGPHYS, EVIOCGUNIQ, EVIOCGBIT), candidate classification, batched
 * reads through the mapping module, SYN_DROPPED resync via
 * EVIOCGKEY/EVIOCGABS, and clean handling of disappearing devices.
 *
 * The event hot path never allocates: events are decoded into the
 * pre-allocated src->batch buffer.
 */
#include "physical/source_evdev.h"
#include "core/log.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static bool bits_test(const unsigned char *bits, unsigned int code)
{
    return ((bits[code / 8u] >> (code % 8u)) & 1u) != 0u;
}

static void evdev_set_ops(struct source_evdev *src);

/* --- preparation / adoption ------------------------------------------------ */

int source_evdev_init(struct source_evdev *src, const char *devnode)
{
    if (src == NULL || devnode == NULL || devnode[0] == '\0') {
        return -EINVAL;
    }
    memset(src, 0, sizeof(*src));
    evdev_set_ops(src);
    src->fd = -1;
    src->grab_policy = VPAD_GRAB_FAILED_SKIP;
    src->profile = mapping_default_profile();
    snprintf(src->base.path, sizeof(src->base.path), "%s", devnode);
    return 0;
}

static void evdev_set_ops(struct source_evdev *src);

int source_evdev_init_fd(struct source_evdev *src, int fd, const char *label)
{
    if (src == NULL || fd < 0) {
        return -EINVAL;
    }
    memset(src, 0, sizeof(*src));
    evdev_set_ops(src);
    src->fd = fd;
    src->grab_policy = VPAD_GRAB_FAILED_SKIP;
    src->profile = mapping_default_profile();
    if (label != NULL) {
        snprintf(src->base.path, sizeof(src->base.path), "%s", label);
    }
    return 0;
}

void source_evdev_set_grab_policy(struct source_evdev *src,
                                  enum vpad_grab_failure policy)
{
    if (src != NULL) {
        src->grab_policy = policy;
    }
}

void source_evdev_set_profile(struct source_evdev *src,
                              const struct mapping_profile *profile)
{
    if (src != NULL && profile != NULL) {
        src->profile = profile;
    }
}

void source_evdev_info_from_probe(const struct evdev_probe *probe,
                                  struct vpad_device_info *out)
{
    if (probe == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->name = probe->name;
    out->phys = probe->phys;
    out->uniq = probe->uniq;
    out->bustype = probe->bustype;
    out->vendor = probe->vendor;
    out->product = probe->product;
}

/* --- identity / capability probe ------------------------------------------- */

int source_evdev_probe_fd(int fd, struct evdev_probe *out)
{
    if (fd < 0 || out == NULL) {
        return -EINVAL;
    }
    memset(out, 0, sizeof(*out));

    if (ioctl(fd, EVIOCGNAME(sizeof(out->name)), out->name) < 0) {
        int err = errno;
        log_debug("EVIOCGNAME on fd %d failed: %s", fd, strerror(err));
        return -err;
    }

    struct input_id id;
    memset(&id, 0, sizeof(id));
    /* The kernel's evdev answers EVIOCGID with 0 on success, not
     * sizeof(struct input_id); the buffer is filled via copy_to_user
     * (docs/RESEARCH.md §6.4, verified against evdev.c). */
    if (ioctl(fd, EVIOCGID, &id) < 0) {
        int err = errno;
        log_debug("EVIOCGID on fd %d failed: %s", fd, strerror(err));
        return -err;
    }
    out->bustype = id.bustype;
    out->vendor = id.vendor;
    out->product = id.product;
    out->version = id.version;

    /* phys/uniq are best-effort: absent strings are not fatal. */
    if (ioctl(fd, EVIOCGPHYS(sizeof(out->phys)), out->phys) < 0) {
        out->phys[0] = '\0';
    }
    if (ioctl(fd, EVIOCGUNIQ(sizeof(out->uniq)), out->uniq) < 0) {
        out->uniq[0] = '\0';
    }

    unsigned char ev_bits[8];
    memset(ev_bits, 0, sizeof(ev_bits));
    if (ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0) {
        int err = errno;
        log_debug("EVIOCGBIT(0) on fd %d failed: %s (not an evdev device?)",
                  fd, strerror(err));
        return -err;
    }
    out->has_ev_key = bits_test(ev_bits, EV_KEY);
    out->has_ev_abs = bits_test(ev_bits, EV_ABS);
    out->has_ev_ff = bits_test(ev_bits, EV_FF);

    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(out->key_bits)), out->key_bits) < 0) {
        int err = errno;
        log_debug("EVIOCGBIT(EV_KEY) on fd %d failed: %s", fd, strerror(err));
        return -err;
    }
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(out->abs_bits)), out->abs_bits) < 0) {
        int err = errno;
        log_debug("EVIOCGBIT(EV_ABS) on fd %d failed: %s", fd, strerror(err));
        return -err;
    }

    /* FF capability bits are best-effort: a device without EV_FF (or a
     * fake fd that rejects the ioctl) simply gets no FF support. */
    if (!out->has_ev_ff ||
        ioctl(fd, EVIOCGBIT(EV_FF, sizeof(out->ff_bits)), out->ff_bits) < 0) {
        memset(out->ff_bits, 0, sizeof(out->ff_bits));
        out->has_ev_ff = false;
    }
    return 0;
}

bool source_evdev_has_joystick_bits(const struct evdev_probe *probe)
{
    if (probe == NULL) {
        return false;
    }
    /* Gamepad-class button codes BTN_JOYSTICK..BTN_THUMBR (0x120..0x13c:
     * triggers, gamepad face buttons BTN_SOUTH..BTN_THUMBR, START/SELECT/
     * MODE). Mirrors udev's joystick classification; see
     * docs/RESEARCH.md §6.4. */
    if (probe->has_ev_key) {
        for (unsigned int code = BTN_JOYSTICK; code <= BTN_THUMBR; code++) {
            if (bits_test(probe->key_bits, code)) {
                return true;
            }
        }
    }
    /* Fallback: sticks plus face/start buttons (some generic pads report
     * only BTN_*_2-style or no gamepad range buttons). */
    if (probe->has_ev_abs && probe->has_ev_key &&
        bits_test(probe->abs_bits, ABS_X) && bits_test(probe->abs_bits, ABS_Y) &&
        (bits_test(probe->key_bits, BTN_SELECT) ||
         bits_test(probe->key_bits, BTN_START) ||
         bits_test(probe->key_bits, BTN_MODE))) {
        return true;
    }
    return false;
}

bool source_evdev_is_own_pad(const char *name)
{
    if (name == NULL) {
        return false;
    }
    return strncmp(name, VPAD_OWN_PAD_PREFIX,
                   strlen(VPAD_OWN_PAD_PREFIX)) == 0;
}

bool source_evdev_is_steam_pad(const struct evdev_probe *probe)
{
    if (probe == NULL) {
        return false;
    }
    return probe->vendor == VPAD_STEAM_VENDOR &&
           probe->product == VPAD_STEAM_PRODUCT;
}

bool source_evdev_is_candidate(const struct evdev_probe *probe)
{
    if (probe == NULL) {
        return false;
    }
    if (source_evdev_is_own_pad(probe->name)) {
        return false;
    }
    if (source_evdev_is_steam_pad(probe)) {
        return false;
    }
    return source_evdev_has_joystick_bits(probe);
}

void source_evdev_caps_from_probe(const struct evdev_probe *probe,
                                  struct source_ff_caps *out)
{
    if (probe == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->has_ff = probe->has_ev_ff;
    if (!probe->has_ev_ff) {
        return;
    }
    /* EVIOCGBIT(EV_FF) returns the device's ffbit: effect types plus, for
     * periodic support, the advertised waveforms (RESEARCH §9: ff-core
     * rejects a FF_PERIODIC upload whose waveform bit is not set). */
    out->has_rumble = bits_test(probe->ff_bits, FF_RUMBLE);
    out->has_constant = bits_test(probe->ff_bits, FF_CONSTANT);
    out->has_sine = bits_test(probe->ff_bits, FF_PERIODIC) &&
                    bits_test(probe->ff_bits, FF_SINE);
}

/* --- open: clock + grab ----------------------------------------------------- */

static int evdev_open(struct source *src, const char *path)
{
    struct source_evdev *se = (struct source_evdev *)src;
    if (se->fd < 0) {
        int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            int err = errno;
            log_warn("cannot open evdev source '%s': %s", path, strerror(err));
            return -err;
        }
        se->fd = fd;
        snprintf(src->path, sizeof(src->path), "%s", path);
    }

    /* Event timestamps use CLOCK_MONOTONIC; older kernels or fake fds may
     * not support the ioctl, which is not fatal (§8.3). */
    unsigned int clock_id = (unsigned int)CLOCK_MONOTONIC;
    if (ioctl(se->fd, EVIOCSCLOCKID, &clock_id) != 0) {
        log_debug("EVIOCSCLOCKID(CLOCK_MONOTONIC) on source '%s' failed: %s "
                  "(continuing with the device clock)",
                  src->path, strerror(errno));
    }

    if (!se->grabbed) {
        long grab = 1;
        if (ioctl(se->fd, EVIOCGRAB, &grab) == 0) {
            se->grabbed = true;
            log_debug("grabbed source '%s' exclusively", src->path);
        } else {
            int err = errno;
            if (se->grab_policy == VPAD_GRAB_FAILED_SKIP) {
                log_warn("grabbing source '%s' failed (%s): skipping the "
                         "device (set 'grab_failed = continue' to read it "
                         "without exclusive access)",
                         src->path, strerror(err));
                if (close(se->fd) != 0) {
                    log_warn("closing source '%s' after the failed grab "
                             "failed: %s", src->path, strerror(errno));
                }
                se->fd = -1;
                return -err;
            }
            log_warn("grabbing source '%s' failed (%s): continuing without "
                     "exclusive access", src->path, strerror(err));
        }
    }
    return 0;
}

/* --- SYN_DROPPED resync ------------------------------------------------------ */

static void evdev_resync(struct source_evdev *se)
{
    /* Buttons: one EVIOCGKEY bitmap. Axes: EVIOCGABS per mapped code.
     * Only runs after SYN_DROPPED, not in the steady-state hot path. */
    unsigned char key_state[KEY_MAX / 8u + 1u];
    memset(key_state, 0, sizeof(key_state));
    bool keys_ok = ioctl(se->fd, EVIOCGKEY(sizeof(key_state)), key_state) >= 0;
    if (!keys_ok) {
        log_warn("EVIOCGKEY resync on source '%s' failed: %s (keeping the "
                 "last known button state)", se->base.path, strerror(errno));
    }

    const struct mapping_profile *p = se->profile;
    for (size_t i = 0; i < p->n_entries; i++) {
        const struct mapping_entry *e = &p->entries[i];
        if (e->ev_type == EV_KEY) {
            if (!keys_ok) {
                continue;
            }
            int32_t value = bits_test(key_state, e->code) ? 1 : 0;
            if (mapping_apply(p, EV_KEY, e->code, value,
                              &se->base.state) != 0) {
                log_warn("resync of button code %u on source '%s' failed",
                         (unsigned)e->code, se->base.path);
            }
        } else if (e->ev_type == EV_ABS) {
            struct input_absinfo ai;
            memset(&ai, 0, sizeof(ai));
            if (ioctl(se->fd, EVIOCGABS((unsigned int)e->code), &ai) >= 0) {
                if (mapping_apply(p, EV_ABS, e->code, ai.value,
                                  &se->base.state) != 0) {
                    log_warn("resync of axis code %u on source '%s' failed",
                             (unsigned)e->code, se->base.path);
                }
            } else {
                log_warn("EVIOCGABS(%u) resync on source '%s' failed: %s "
                         "(keeping the last known axis state)",
                         (unsigned)e->code, se->base.path, strerror(errno));
            }
        }
    }
    se->dropped = false;
}

/* --- read: decode one batch -------------------------------------------------- */

static int evdev_read(struct source *src, struct gamepad_state *out)
{
    struct source_evdev *se = (struct source_evdev *)src;
    if (se->fd < 0) {
        return -EINVAL;
    }

    ssize_t n = read(se->fd, se->batch, sizeof(se->batch));
    if (n < 0) {
        int err = errno;
        if (err == EINTR) {
            return -EAGAIN;
        }
        return -err;                          /* -EAGAIN, -ENODEV, ... */
    }
    if (n == 0) {
        log_info("source '%s' disappeared (end of file on read)", src->path);
        return -ENODEV;
    }

    size_t whole = (size_t)n / sizeof(struct input_event);
    if (whole * sizeof(struct input_event) != (size_t)n) {
        log_warn("ignoring %zu trailing byte(s) from source '%s': evdev "
                 "returned a partial event record",
                 (size_t)n - whole * sizeof(struct input_event), src->path);
    }

    int batches = 0;
    for (size_t i = 0; i < whole; i++) {
        const struct input_event *ev = &se->batch[i];

        if (ev->type == EV_SYN) {
            if (ev->code == SYN_DROPPED) {
                log_info("SYN_DROPPED on source '%s': discarding stale "
                         "events and resyncing current state", src->path);
                se->dropped = true;
            } else if (ev->code == SYN_REPORT) {
                if (se->dropped) {
                    /* Everything up to this SYN_REPORT is stale; the
                     * authoritative state comes from the ioctls (§8.3). */
                    evdev_resync(se);
                }
                batches++;
            }
            continue;
        }

        if (se->dropped) {
            continue;                          /* stale, pre-drop event */
        }
        if (mapping_apply(se->profile, ev->type, ev->code, ev->value,
                          &src->state) != 0) {
            log_warn("mapping failed for source '%s' event type=%u code=%u",
                     src->path, (unsigned)ev->type, (unsigned)ev->code);
        }
    }

    memcpy(out, &src->state, sizeof(*out));
    return batches;
}

/* --- map-lease suspend/resume (docs/ARCHITECTURE.md §4.6) -------------------- */

/* Discards events queued while the daemon was not the exclusive grabber
 * (another process held the device), so a resume cannot replay presses
 * that were meant for `vpad map`. The fd is O_NONBLOCK. */
static void evdev_drain(struct source_evdev *se)
{
    struct input_event buf[VPAD_EVDEV_BATCH_EVENTS];
    for (;;) {
        ssize_t n = read(se->fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;                            /* EAGAIN or a real error */
        }
        if (n == 0 || (size_t)n < sizeof(buf)) {
            break;
        }
    }
}

static int evdev_suspend(struct source *src)
{
    struct source_evdev *se = (struct source_evdev *)src;
    if (se->fd < 0 || !se->grabbed) {
        return 0;                             /* nothing held, nothing to do */
    }
    /* The kernel branches on the pointer value, not *p: a non-NULL arg
     * grabs, NULL releases (drivers/input/evdev.c, RESEARCH §6.4). */
    if (ioctl(se->fd, EVIOCGRAB, (void *)0) != 0) {
        int err = errno;
        log_warn("releasing the exclusive grab on source '%s' failed: %s",
                 src->path, strerror(err));
        return -err;
    }
    se->grabbed = false;
    log_debug("released the exclusive grab on source '%s' for mapping",
              src->path);
    return 0;
}

static int evdev_resume(struct source *src)
{
    struct source_evdev *se = (struct source_evdev *)src;
    if (se->fd < 0) {
        return 0;
    }
    if (se->grab_policy == VPAD_GRAB_FAILED_SKIP) {
        /* The map client drops its own grab before ending the lease, but
         * be tolerant of a brief overlap: retry EBUSY a few times. */
        static const struct timespec retry_delay = { 0, 20000000L };
        for (unsigned int attempt = 0u;; attempt++) {
            long grab = 1;
            if (ioctl(se->fd, EVIOCGRAB, &grab) == 0) {
                se->grabbed = true;
                log_debug("re-grabbed source '%s' after mapping", src->path);
                break;
            }
            int err = errno;
            if (err != EBUSY || attempt >= 4u) {
                log_warn("re-grabbing source '%s' after mapping failed: %s "
                         "(reading without exclusive access)", src->path,
                         strerror(err));
                break;
            }
            while (nanosleep(&retry_delay, NULL) != 0 && errno == EINTR) {
                /* Signals are blocked process-wide (signalfd). */
            }
        }
    }
    /* Drop anything that accumulated while we were not the grabber, then
     * rebuild the authoritative state from the current inputs. */
    evdev_drain(se);
    evdev_resync(se);
    return 0;
}

/* --- close ------------------------------------------------------------------- */

static void evdev_close(struct source *src)
{
    struct source_evdev *se = (struct source_evdev *)src;
    if (se->fd < 0) {
        return;
    }
    /* Closing the fd releases EVIOCGRAB implicitly and makes the kernel
     * drop every FF effect this fd owns (RESEARCH §9); slot_unbind has
     * already erased our tracked effects. */
    if (close(se->fd) != 0) {
        log_warn("closing evdev source '%s' failed: %s", src->path,
                 strerror(errno));
    }
    se->fd = -1;
    se->grabbed = false;
}

/* --- force feedback (docs/ARCHITECTURE.md §5.5) ------------------------------ */

static int evdev_ff_upload(struct source *src, const struct ff_effect *effect,
                           int16_t *out_id)
{
    struct source_evdev *se = (struct source_evdev *)src;
    if (se->fd < 0) {
        return -EINVAL;
    }

    /* The kernel assigns the physical effect id (id = -1) and returns it
     * in the same struct (RESEARCH §9). */
    struct ff_effect eff = *effect;
    eff.id = (__s16)-1;
    if (ioctl(se->fd, EVIOCSFF, &eff) != 0) {
        int err = errno;
        log_debug("EVIOCSFF on source '%s' failed: %s", src->path,
                  strerror(err));
        return -err;
    }
    if (out_id != NULL) {
        *out_id = (int16_t)eff.id;
    }
    return 0;
}

static int evdev_ff_erase(struct source *src, int16_t effect_id)
{
    struct source_evdev *se = (struct source_evdev *)src;
    if (se->fd < 0) {
        return -EINVAL;
    }
    if (ioctl(se->fd, EVIOCRMFF, (int)effect_id) != 0) {
        int err = errno;
        log_debug("EVIOCRMFF(%d) on source '%s' failed: %s", (int)effect_id,
                  src->path, strerror(err));
        return -err;
    }
    return 0;
}

static int evdev_ff_play(struct source *src, int16_t effect_id, bool on)
{
    struct source_evdev *se = (struct source_evdev *)src;
    if (se->fd < 0) {
        return -EINVAL;
    }

    /* Writing an EV_FF event whose code is an uploaded effect id replays
     * (value != 0) or stops (value == 0) that effect (RESEARCH §9). */
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = (__u16)EV_FF;
    ev.code = (__u16)effect_id;
    ev.value = on ? 1 : 0;

    ssize_t w = write(se->fd, &ev, sizeof(ev));
    if (w != (ssize_t)sizeof(ev)) {
        int err = errno;
        log_debug("EV_FF play write on source '%s' failed: %s", src->path,
                  (w < 0) ? strerror(err) : "short write");
        return (w < 0) ? -err : -EIO;
    }
    return 0;
}

static const struct source_ops evdev_ops = {
    .open = evdev_open,
    .read = evdev_read,
    .ff_upload = evdev_ff_upload,
    .ff_erase = evdev_ff_erase,
    .ff_play = evdev_ff_play,
    .suspend = evdev_suspend,
    .resume = evdev_resume,
    .close = evdev_close,
};

static void evdev_set_ops(struct source_evdev *src)
{
    src->base.ops = &evdev_ops;
}
