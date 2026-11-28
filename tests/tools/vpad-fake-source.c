/* vpad-fake-source.c - headless fake physical gamepad for the gated
 * integration tests.
 *
 * Server mode (default): creates a joystick-class uinput device (default
 * name "vpad FakeSource Test"), emits a neutral baseline, optionally
 * presses/releases a few controls at a scheduled time, then destroys the
 * device again. This exercises the daemon's enumeration, grab, forwarding
 * and disconnect paths without real hardware.
 *
 * With --press-seq the device presses one control per second starting at
 * the given time, in `vpad map` wizard control order (a=BTN_SOUTH ...
 * rt_button=BTN_TR2): the seam that lets the CLI suite drive the mapping
 * wizard end to end.
 *
 * With --ff the device additionally advertises EV_FF/FF_RUMBLE with
 * ff_effects_max=16 and services the UI_FF_UPLOAD/UI_FF_ERASE control
 * events its own uinput fd receives (answering every request the kernel
 * queued), logging each upload/erase/play it sees and a final
 * "ff-stats" line. That is what lets the daemon's FF bridge complete
 * EVIOCSFF calls against this pad instead of blocking.
 *
 * Client mode --send-ff NAME: finds the evdev node of the device called
 * NAME (typically the daemon's own virtual pad), uploads rumble and
 * constant effects (expected to be accepted), a condition effect
 * (expected to be rejected by the kernel ff-core compat layer), plays
 * and erases. Exit 0 only when every expectation held.
 *
 * It is a test tool, not part of the daemon.
 *
 * Usage:
 *   vpad-fake-source [--uinput-path PATH] [--name NAME] [--phys STR]
 *                    [--duration SECONDS] [--press-at SECONDS]
 *                    [--press-seq SECONDS] [--ff]
 *   vpad-fake-source --send-ff NAME
 *
 * Exit codes: 0 success, 1 runtime failure, 2 usage error.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>
#include <linux/uinput.h>

#define FFTEST_FX_MAX 16u

static void usage(void)
{
    fprintf(stderr,
            "usage: vpad-fake-source [--uinput-path PATH] [--name NAME]\n"
            "                        [--phys STR]\n"
            "                        [--duration SECONDS] "
            "[--press-at SECONDS]\n"
            "                        [--press-seq SECONDS] [--press-hat] "
            "[--ff]\n"
            "       vpad-fake-source --send-ff NAME\n");
}

static int parse_seconds(const char *text, double *out)
{
    if (text == NULL || *text == '\0') {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    double v = strtod(text, &end);
    if (errno != 0 || end == text || *end != '\0' || v < 0.0) {
        return -1;
    }
    *out = v;
    return 0;
}

static void sleep_s(double seconds)
{
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
        /* continue sleeping */
    }
}

static int write_events(int fd, const struct input_event *evs, size_t n)
{
    size_t bytes = n * sizeof(evs[0]);
    ssize_t w = write(fd, evs, bytes);
    if (w != (ssize_t)bytes) {
        fprintf(stderr, "vpad-fake-source: writing events failed: %s\n",
                (w < 0) ? strerror(errno) : "short write");
        return -1;
    }
    return 0;
}

/* --- server mode: FF control-event servicing -------------------------------- */

struct ff_stats {
    unsigned uploads;
    unsigned erases;
    unsigned plays;
};

static void ff_answer_upload(int fd, uint32_t request_id, struct ff_stats *st)
{
    struct uinput_ff_upload up;
    memset(&up, 0, sizeof(up));
    up.request_id = request_id;
    if (ioctl(fd, UI_BEGIN_FF_UPLOAD, &up) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_BEGIN_FF_UPLOAD failed: %s\n",
                strerror(errno));
        return;
    }
    fprintf(stderr, "vpad-fake-source: ff upload type=0x%02x id=%d\n",
            (unsigned)up.effect.type, (int)up.effect.id);
    up.retval = 0;
    if (ioctl(fd, UI_END_FF_UPLOAD, &up) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_END_FF_UPLOAD failed: %s\n",
                strerror(errno));
    }
    st->uploads++;
}

static void ff_answer_erase(int fd, uint32_t request_id, struct ff_stats *st)
{
    struct uinput_ff_erase er;
    memset(&er, 0, sizeof(er));
    er.request_id = request_id;
    if (ioctl(fd, UI_BEGIN_FF_ERASE, &er) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_BEGIN_FF_ERASE failed: %s\n",
                strerror(errno));
        return;
    }
    fprintf(stderr, "vpad-fake-source: ff erase id=%u\n", er.effect_id);
    er.retval = 0;
    if (ioctl(fd, UI_END_FF_ERASE, &er) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_END_FF_ERASE failed: %s\n",
                strerror(errno));
    }
    st->erases++;
}

/* Drains readable events from our own uinput fd: EV_UINPUT control
 * requests must always be answered (the kernel waits up to 30 s for a
 * reply), EV_FF events are the daemon's play/stop forwards. */
static void ff_service(int fd, struct ff_stats *st)
{
    struct input_event evs[16];
    ssize_t n = read(fd, evs, sizeof(evs));
    if (n < 0) {
        return;                          /* EAGAIN etc.: nothing pending */
    }
    size_t whole = (size_t)n / sizeof(evs[0]);
    for (size_t i = 0; i < whole; i++) {
        if (evs[i].type == EV_UINPUT) {
            if (evs[i].code == UI_FF_UPLOAD) {
                ff_answer_upload(fd, (uint32_t)evs[i].value, st);
            } else if (evs[i].code == UI_FF_ERASE) {
                ff_answer_erase(fd, (uint32_t)evs[i].value, st);
            }
        } else if (evs[i].type == EV_FF &&
                   evs[i].code != FF_GAIN && evs[i].code != FF_AUTOCENTER) {
            fprintf(stderr, "vpad-fake-source: ff play code=%u value=%d\n",
                    (unsigned)evs[i].code, evs[i].value);
            st->plays++;
        }
    }
}

/* --- client mode: --send-ff --------------------------------------------------- */

/* Finds the writable evdev node whose name matches, retrying while the
 * device may still be appearing. Returns the fd or -1. */
static int sendff_find_node(const char *want, char *out_path, size_t size)
{
    for (int attempt = 0; attempt < 60; attempt++) {
        DIR *dir = opendir("/dev/input");
        if (dir != NULL) {
            struct dirent *ent;
            while ((ent = readdir(dir)) != NULL) {
                if (strncmp(ent->d_name, "event", 5) != 0) {
                    continue;
                }
                char path[256];
                snprintf(path, sizeof(path), "/dev/input/%.244s",
                         ent->d_name);
                int fd = open(path, O_RDWR | O_CLOEXEC);
                if (fd < 0) {
                    continue;
                }
                char name[128];
                if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0 &&
                    strcmp(name, want) == 0) {
                    closedir(dir);
                    snprintf(out_path, size, "%s", path);
                    return fd;
                }
                close(fd);
            }
            closedir(dir);
        }
        sleep_s(0.25);
    }
    return -1;
}

static int sendff_upload(int fd, uint16_t type, const char *label,
                         bool expect_ok, int16_t *out_id)
{
    struct ff_effect e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.id = (__s16)-1;
    e.replay.length = 300u;
    if (type == FF_RUMBLE) {
        e.u.rumble.strong_magnitude = 0x8000u;
        e.u.rumble.weak_magnitude = 0x4000u;
    } else if (type == FF_CONSTANT) {
        e.u.constant.level = 0x6000;
    }
    int rc = ioctl(fd, EVIOCSFF, &e);
    bool ok = (rc == 0);
    fprintf(stderr, "vpad-fake-source: %s upload: %s (errno %d)\n", label,
            ok ? "accepted" : "rejected", ok ? 0 : errno);
    if (out_id != NULL && ok) {
        *out_id = (int16_t)e.id;
    }
    return (ok == expect_ok) ? 0 : 1;
}

static int cmd_send_ff(const char *target)
{
    char path[256];
    int fd = sendff_find_node(target, path, sizeof(path));
    if (fd < 0) {
        fprintf(stderr, "vpad-fake-source: no node named '%s'\n", target);
        return 1;
    }
    fprintf(stderr, "vpad-fake-source: sending FF to '%s' (%s)\n", target,
            path);

    int failures = 0;
    int16_t rumble_id = -1;
    int16_t constant_id = -1;

    /* Rumble: native on our pads. */
    failures += sendff_upload(fd, FF_RUMBLE, "rumble", true, &rumble_id);
    /* Constant: the pad advertises FF_CONSTANT too (the kernel rejects
     * unadvertised types), so this reaches the daemon, which converts
     * it to rumble for our rumble-only source. */
    failures += sendff_upload(fd, FF_CONSTANT, "constant", true, &constant_id);
    /* Condition effect: ff-core has no conversion and the pad does not
     * advertise it: rejected in the kernel, never reaches us. */
    failures += sendff_upload(fd, FF_SPRING, "spring", false, NULL);

    if (rumble_id >= 0) {
        struct input_event play = {
            .type = EV_FF, .code = (__u16)rumble_id, .value = 1,
        };
        struct input_event stop = {
            .type = EV_FF, .code = (__u16)rumble_id, .value = 0,
        };
        if (write_events(fd, &play, 1) != 0 || write_events(fd, &stop, 1) != 0) {
            failures++;
        }
    }

    if (rumble_id >= 0 && ioctl(fd, EVIOCRMFF, (int)rumble_id) != 0) {
        fprintf(stderr, "vpad-fake-source: erase rumble failed: %s\n",
                strerror(errno));
        failures++;
    }
    if (constant_id >= 0 && ioctl(fd, EVIOCRMFF, (int)constant_id) != 0) {
        fprintf(stderr, "vpad-fake-source: erase constant failed: %s\n",
                strerror(errno));
        failures++;
    }

    if (close(fd) != 0) {
        fprintf(stderr, "vpad-fake-source: close failed: %s\n",
                strerror(errno));
    }
    fprintf(stderr, "vpad-fake-source: send-ff failures=%d\n", failures);
    return (failures == 0) ? 0 : 1;
}

/* --- server mode main path ----------------------------------------------------- */

int main(int argc, char **argv)
{
    const char *node = "/dev/uinput";
    const char *name = "vpad FakeSource Test";
    const char *phys = NULL;
    const char *send_ff = NULL;
    double duration = 5.0;
    double press_at = 1.0;
    double press_seq = -1.0;
    bool ff = false;
    bool press_hat = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--ff") == 0) {
            ff = true;
            continue;
        }
        if (strcmp(arg, "--press-hat") == 0) {
            press_hat = true;
            continue;
        }
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (value == NULL) {
            fprintf(stderr, "vpad-fake-source: %s requires a value\n", arg);
            usage();
            return 2;
        }
        if (strcmp(arg, "--uinput-path") == 0) {
            node = value;
        } else if (strcmp(arg, "--name") == 0) {
            name = value;
        } else if (strcmp(arg, "--phys") == 0) {
            phys = value;
        } else if (strcmp(arg, "--send-ff") == 0) {
            send_ff = value;
        } else if (strcmp(arg, "--duration") == 0) {
            if (parse_seconds(value, &duration) != 0) {
                fprintf(stderr, "vpad-fake-source: invalid --duration '%s'\n",
                        value);
                return 2;
            }
        } else if (strcmp(arg, "--press-at") == 0) {
            if (parse_seconds(value, &press_at) != 0) {
                fprintf(stderr, "vpad-fake-source: invalid --press-at '%s'\n",
                        value);
                return 2;
            }
        } else if (strcmp(arg, "--press-seq") == 0) {
            if (parse_seconds(value, &press_seq) != 0) {
                fprintf(stderr, "vpad-fake-source: invalid --press-seq '%s'\n",
                        value);
                return 2;
            }
        } else {
            fprintf(stderr, "vpad-fake-source: unknown option '%s'\n", arg);
            usage();
            return 2;
        }
        i++;
    }

    if (send_ff != NULL) {
        return cmd_send_ff(send_ff);
    }

    /* --ff needs a readable fd (control events come back to us). */
    int fd = open(node, (ff ? O_RDWR : O_WRONLY) | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "vpad-fake-source: cannot open '%s': %s\n", node,
                strerror(errno));
        return 1;
    }

    /* UI_SET_KEYBIT/UI_SET_ABSBIT do NOT imply the EV_KEY/EV_ABS bits in
     * the device evbit: without UI_SET_EVBIT the created device reports
     * no capabilities at all (docs/RESEARCH.md §6.3, verified on host). */
    static const unsigned int ev_codes[] = { EV_KEY, EV_ABS };
    for (size_t i = 0; i < sizeof(ev_codes) / sizeof(ev_codes[0]); i++) {
        if (ioctl(fd, UI_SET_EVBIT, (void *)(uintptr_t)ev_codes[i]) != 0) {
            fprintf(stderr, "vpad-fake-source: UI_SET_EVBIT(%u) failed: %s\n",
                    ev_codes[i], strerror(errno));
            return 1;
        }
    }

    static const unsigned int codes[] = {
        BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST,
        BTN_TL, BTN_TR, BTN_TL2, BTN_TR2,
        BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR,
        BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT,
    };
    /* Axes advertised by the fake source. --press-hat adds the two hat
     * axes so a hat-based D-pad can be exercised end to end. */
    unsigned int abs_codes[8];
    size_t n_abs = 0u;
    abs_codes[n_abs++] = ABS_X;
    abs_codes[n_abs++] = ABS_Y;
    abs_codes[n_abs++] = ABS_RX;
    abs_codes[n_abs++] = ABS_RY;
    abs_codes[n_abs++] = ABS_Z;
    abs_codes[n_abs++] = ABS_RZ;
    if (press_hat) {
        abs_codes[n_abs++] = ABS_HAT0X;
        abs_codes[n_abs++] = ABS_HAT0Y;
    }
    int rc = 0;
    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        if (ioctl(fd, UI_SET_KEYBIT, (void *)(uintptr_t)codes[i]) != 0) {
            fprintf(stderr, "vpad-fake-source: UI_SET_KEYBIT(%u) failed: %s\n",
                    codes[i], strerror(errno));
            rc = 1;
            goto out;
        }
    }
    if (ioctl(fd, UI_SET_ABSBIT, (void *)(uintptr_t)ABS_X) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_SET_ABSBIT(ABS_X) failed: %s\n",
                strerror(errno));
        rc = 1;
        goto out;
    }
    if (press_hat) {
        if (ioctl(fd, UI_SET_ABSBIT, (void *)(uintptr_t)ABS_HAT0X) != 0 ||
            ioctl(fd, UI_SET_ABSBIT, (void *)(uintptr_t)ABS_HAT0Y) != 0) {
            fprintf(stderr, "vpad-fake-source: UI_SET_ABSBIT(hat) failed: %s\n",
                    strerror(errno));
            rc = 1;
            goto out;
        }
    }
    if (ff) {
        if (ioctl(fd, UI_SET_EVBIT, (void *)(uintptr_t)EV_FF) != 0) {
            fprintf(stderr, "vpad-fake-source: UI_SET_EVBIT(EV_FF) failed: %s\n",
                    strerror(errno));
            rc = 1;
            goto out;
        }
        if (ioctl(fd, UI_SET_FFBIT, (void *)(uintptr_t)FF_RUMBLE) != 0) {
            fprintf(stderr, "vpad-fake-source: UI_SET_FFBIT failed: %s\n",
                    strerror(errno));
            rc = 1;
            goto out;
        }
    }

    struct uinput_setup setup;
    memset(&setup, 0, sizeof(setup));
    setup.id.bustype = BUS_USB;
    setup.id.vendor = 0x1234;
    setup.id.product = 0x5678;
    setup.id.version = 1;
    snprintf(setup.name, sizeof(setup.name), "%s", name);
    setup.ff_effects_max = ff ? FFTEST_FX_MAX : 0u;
    if (ioctl(fd, UI_DEV_SETUP, &setup) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_DEV_SETUP failed: %s\n",
                strerror(errno));
        rc = 1;
        goto out;
    }
    for (size_t i = 0; i < n_abs; i++) {
        struct uinput_abs_setup abs;
        memset(&abs, 0, sizeof(abs));
        abs.code = (__u16)abs_codes[i];
        bool hat = abs_codes[i] == ABS_HAT0X || abs_codes[i] == ABS_HAT0Y;
        bool trigger = abs_codes[i] == ABS_Z || abs_codes[i] == ABS_RZ;
        abs.absinfo.minimum = hat ? -1 : (trigger ? 0 : -32768);
        abs.absinfo.maximum = hat ? 1 : (trigger ? 255 : 32767);
        if (ioctl(fd, UI_ABS_SETUP, &abs) != 0) {
            fprintf(stderr, "vpad-fake-source: UI_ABS_SETUP(%u) failed: %s\n",
                    abs_codes[i], strerror(errno));
            rc = 1;
            goto out;
        }
    }
    if (phys != NULL) {
        /* EVIOCGPHYS reads this back: an explicit phys string gives
         * tests a stable canonical identity key (path scheme) across
         * device reconnects. */
        if (ioctl(fd, UI_SET_PHYS, (void *)(uintptr_t)phys) != 0) {
            fprintf(stderr, "vpad-fake-source: UI_SET_PHYS failed: %s\n",
                    strerror(errno));
            rc = 1;
            goto out;
        }
    }
    if (ioctl(fd, UI_DEV_CREATE, NULL) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_DEV_CREATE failed: %s\n",
                strerror(errno));
        rc = 1;
        goto out;
    }
    fprintf(stderr, "vpad-fake-source: created '%s'\n", name);

    /* Neutral baseline. */
    {
        struct input_event batch[32];
        memset(batch, 0, sizeof(batch));
        size_t n = 0u;
        for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
            batch[n].type = EV_KEY;
            batch[n].code = (__u16)codes[i];
            batch[n].value = 0;
            n++;
        }
        for (size_t i = 0; i < n_abs; i++) {
            batch[n].type = EV_ABS;
            batch[n].code = (__u16)abs_codes[i];
            batch[n].value = 0;
            n++;
        }
        batch[n].type = EV_SYN;
        batch[n].code = (__u16)SYN_REPORT;
        n++;
        if (write_events(fd, batch, n) != 0) {
            rc = 1;
        }
    }

    if (rc == 0) {
        struct ff_stats stats = {0u, 0u, 0u};
        double elapsed = 0.0;
        bool pressed = press_at >= duration;

        /* --press-seq: one press per second in wizard control order, so
         * `vpad map` can be driven end to end without real hardware.
         * --press-hat substitutes a hat-based D-pad (up/down share
         * ABS_HAT0Y, left/right share ABS_HAT0X, direction in the value
         * sign) for the BTN_DPAD_* buttons. */
        struct seq_step {
            unsigned int type;
            unsigned int code;
            int value;
        };
        static const struct seq_step seq_pad[] = {
            { EV_KEY, BTN_SOUTH, 1 },   { EV_KEY, BTN_EAST, 1 },
            { EV_KEY, BTN_NORTH, 1 },   { EV_KEY, BTN_WEST, 1 },
            { EV_KEY, BTN_TL, 1 },      { EV_KEY, BTN_TR, 1 },
            { EV_KEY, BTN_SELECT, 1 },  { EV_KEY, BTN_START, 1 },
            { EV_KEY, BTN_MODE, 1 },    { EV_KEY, BTN_THUMBL, 1 },
            { EV_KEY, BTN_THUMBR, 1 },  { EV_KEY, BTN_DPAD_UP, 1 },
            { EV_KEY, BTN_DPAD_DOWN, 1 },{ EV_KEY, BTN_DPAD_LEFT, 1 },
            { EV_KEY, BTN_DPAD_RIGHT, 1 },
            { EV_ABS, ABS_X, 10000 },   { EV_ABS, ABS_Y, 10000 },
            { EV_ABS, ABS_RX, 10000 },  { EV_ABS, ABS_RY, 10000 },
            { EV_ABS, ABS_Z, 200 },     { EV_ABS, ABS_RZ, 200 },
            { EV_KEY, BTN_TL2, 1 },     { EV_KEY, BTN_TR2, 1 },
        };
        static const struct seq_step seq_hat[] = {
            { EV_KEY, BTN_SOUTH, 1 },   { EV_KEY, BTN_EAST, 1 },
            { EV_KEY, BTN_NORTH, 1 },   { EV_KEY, BTN_WEST, 1 },
            { EV_KEY, BTN_TL, 1 },      { EV_KEY, BTN_TR, 1 },
            { EV_KEY, BTN_SELECT, 1 },  { EV_KEY, BTN_START, 1 },
            { EV_KEY, BTN_MODE, 1 },    { EV_KEY, BTN_THUMBL, 1 },
            { EV_KEY, BTN_THUMBR, 1 },  { EV_ABS, ABS_HAT0Y, -1 },
            { EV_ABS, ABS_HAT0Y, 1 },   { EV_ABS, ABS_HAT0X, -1 },
            { EV_ABS, ABS_HAT0X, 1 },
            { EV_ABS, ABS_X, 10000 },   { EV_ABS, ABS_Y, 10000 },
            { EV_ABS, ABS_RX, 10000 },  { EV_ABS, ABS_RY, 10000 },
            { EV_ABS, ABS_Z, 200 },     { EV_ABS, ABS_RZ, 200 },
            { EV_KEY, BTN_TL2, 1 },     { EV_KEY, BTN_TR2, 1 },
        };
        const struct seq_step *seq = press_hat ? seq_hat : seq_pad;
        const size_t n_seq = press_hat
                                 ? sizeof(seq_hat) / sizeof(seq_hat[0])
                                 : sizeof(seq_pad) / sizeof(seq_pad[0]);
        size_t seq_i = 0u;
        double next_seq = press_seq;

        while (elapsed < duration) {
            sleep_s(0.1);
            elapsed += 0.1;
            if (ff) {
                ff_service(fd, &stats);
            }
            if (press_seq >= 0.0 && seq_i < n_seq &&
                elapsed >= next_seq) {
                struct input_event ev[3];
                memset(ev, 0, sizeof(ev));
                ev[0].type = (__u16)seq[seq_i].type;
                ev[0].code = (__u16)seq[seq_i].code;
                ev[0].value = seq[seq_i].value;
                ev[1].type = EV_SYN;
                ev[1].code = SYN_REPORT;
                ev[2] = ev[0];
                ev[2].value = 0; /* immediate release */
                if (write_events(fd, ev, 3) != 0) {
                    rc = 1;
                    break;
                }
                seq_i++;
                next_seq += 1.0;
            }
            if (!pressed && elapsed >= press_at) {
                struct input_event press[3] = {
                    { .type = EV_KEY, .code = (__u16)BTN_SOUTH, .value = 1 },
                    { .type = EV_ABS, .code = (__u16)ABS_X, .value = 10000 },
                    { .type = EV_SYN, .code = (__u16)SYN_REPORT, .value = 0 },
                };
                if (write_events(fd, press, 3) != 0) {
                    rc = 1;
                    break;
                }
                sleep_s(0.3);
                struct input_event release[3] = {
                    { .type = EV_KEY, .code = (__u16)BTN_SOUTH, .value = 0 },
                    { .type = EV_ABS, .code = (__u16)ABS_X, .value = 0 },
                    { .type = EV_SYN, .code = (__u16)SYN_REPORT, .value = 0 },
                };
                if (write_events(fd, release, 3) != 0) {
                    rc = 1;
                    break;
                }
                pressed = true;
                elapsed += 0.3;
            }
        }
        if (ff) {
            /* Final drain so the stats cover everything we were asked. */
            ff_service(fd, &stats);
            fprintf(stderr,
                    "vpad-fake-source: ff-stats uploads=%u erases=%u "
                    "plays=%u\n", stats.uploads, stats.erases, stats.plays);
        }
    }

    if (ioctl(fd, UI_DEV_DESTROY) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_DEV_DESTROY failed: %s\n",
                strerror(errno));
        rc = 1;
    } else {
        fprintf(stderr, "vpad-fake-source: destroyed '%s'\n", name);
    }

out:
    if (close(fd) != 0) {
        fprintf(stderr, "vpad-fake-source: close failed: %s\n",
                strerror(errno));
    }
    return rc;
}
