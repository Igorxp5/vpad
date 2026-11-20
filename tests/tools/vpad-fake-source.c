/* vpad-fake-source.c - headless fake physical gamepad for the gated M2
 * integration tests.
 *
 * Creates a joystick-class uinput device (default name "vpad FakeSource
 * Test"), emits a neutral baseline, optionally presses/releases a few
 * controls at a scheduled time, then destroys the device again. This
 * exercises the daemon's enumeration, grab, forwarding and disconnect
 * paths without real hardware. It is a test tool, not part of the daemon.
 *
 * Usage:
 *   vpad-fake-source [--uinput-path PATH] [--name NAME]
 *                    [--duration SECONDS] [--press-at SECONDS]
 *
 * Exit codes: 0 success, 1 runtime failure, 2 usage error.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>
#include <linux/uinput.h>

static void usage(void)
{
    fprintf(stderr,
            "usage: vpad-fake-source [--uinput-path PATH] [--name NAME]\n"
            "                        [--duration SECONDS] "
            "[--press-at SECONDS]\n");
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

int main(int argc, char **argv)
{
    const char *node = "/dev/uinput";
    const char *name = "vpad FakeSource Test";
    double duration = 5.0;
    double press_at = 1.0;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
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
        } else {
            fprintf(stderr, "vpad-fake-source: unknown option '%s'\n", arg);
            usage();
            return 2;
        }
        i++;
    }

    int fd = open(node, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "vpad-fake-source: cannot open '%s': %s\n", node,
                strerror(errno));
        return 1;
    }

    static const unsigned int codes[] = {
        BTN_SOUTH, BTN_EAST, BTN_SELECT, BTN_START, BTN_MODE,
    };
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

    struct uinput_setup setup;
    memset(&setup, 0, sizeof(setup));
    setup.id.bustype = BUS_USB;
    setup.id.vendor = 0x1234;
    setup.id.product = 0x5678;
    setup.id.version = 1;
    snprintf(setup.name, sizeof(setup.name), "%s", name);
    if (ioctl(fd, UI_DEV_SETUP, &setup) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_DEV_SETUP failed: %s\n",
                strerror(errno));
        rc = 1;
        goto out;
    }
    struct uinput_abs_setup abs;
    memset(&abs, 0, sizeof(abs));
    abs.code = (__u16)ABS_X;
    abs.absinfo.minimum = -32768;
    abs.absinfo.maximum = 32767;
    if (ioctl(fd, UI_ABS_SETUP, &abs) != 0) {
        fprintf(stderr, "vpad-fake-source: UI_ABS_SETUP failed: %s\n",
                strerror(errno));
        rc = 1;
        goto out;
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
        struct input_event batch[7];
        memset(batch, 0, sizeof(batch));
        for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
            batch[i].type = EV_KEY;
            batch[i].code = (__u16)codes[i];
            batch[i].value = 0;
        }
        batch[5].type = EV_ABS;
        batch[5].code = (__u16)ABS_X;
        batch[5].value = 0;
        batch[6].type = EV_SYN;
        batch[6].code = SYN_REPORT;
        if (write_events(fd, batch, sizeof(batch) / sizeof(batch[0])) != 0) {
            rc = 1;
        }
    }

    if (rc == 0) {
        if (press_at < duration) {
            sleep_s(press_at);
            struct input_event press[3] = {
                { .type = EV_KEY, .code = (__u16)BTN_SOUTH, .value = 1 },
                { .type = EV_ABS, .code = (__u16)ABS_X, .value = 10000 },
                { .type = EV_SYN, .code = (__u16)SYN_REPORT, .value = 0 },
            };
            if (write_events(fd, press, 3) != 0) {
                rc = 1;
            }
            sleep_s(0.3);
            struct input_event release[3] = {
                { .type = EV_KEY, .code = (__u16)BTN_SOUTH, .value = 0 },
                { .type = EV_ABS, .code = (__u16)ABS_X, .value = 0 },
                { .type = EV_SYN, .code = (__u16)SYN_REPORT, .value = 0 },
            };
            if (write_events(fd, release, 3) != 0) {
                rc = 1;
            }
        }
        sleep_s(duration > press_at + 0.3 ? duration - press_at - 0.3
                                          : 0.2);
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
