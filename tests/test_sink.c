/* test_sink.c - sink module: dispatcher contract, uinput creation
 * error paths (deterministic), and a full create/verify/emit/destroy
 * integration test that skips (exit 77) when /dev/uinput is not usable. */
#include "virtual/sink.h"
#include "virtual/sink_uinput.h"
#include "test.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

#include <linux/input.h>

#define TEST_PAD_NAME "vpad UnitTest Tmp"
#define TEST_PAD_PHYS "vpad/unittest-tmp"
#define TEST_PAD_VERSION 0x7714u

/* --- pure unit tests (no device access) ------------------------------------ */

static int test_sink_uinput_init(void)
{
    struct sink_uinput su;
    EXPECT_EQ_INT(sink_uinput_init(&su), 0);
    EXPECT_EQ_INT(su.fd, -1);
    EXPECT(!su.created);
    EXPECT(su.base.ops != NULL);
    EXPECT_EQ_INT(sink_uinput_init(NULL), -EINVAL);

    struct sink_config cfg = {
        0x045e, 0x028e, 0x0114, "vpad Slot 1", "vpad/slot1", NULL
    };
    EXPECT_EQ_INT(sink_create(NULL, &cfg), -EINVAL);
    struct sink broken;
    memset(&broken, 0, sizeof(broken));
    EXPECT_EQ_INT(sink_create(&broken, &cfg), -EINVAL);
    struct gamepad_state st;
    gamepad_state_neutral(&st);
    EXPECT_EQ_INT(sink_emit(&broken, &st), -EINVAL);
    sink_destroy(&broken);                   /* must not crash */
    return 0;
}

static int test_sink_create_missing_node(void)
{
    struct sink_uinput su;
    EXPECT_EQ_INT(sink_uinput_init(&su), 0);
    struct sink_config cfg = {
        0x045e, 0x028e, TEST_PAD_VERSION, TEST_PAD_NAME, TEST_PAD_PHYS,
        "/nonexistent-vpad-uinput-node"
    };
    EXPECT_EQ_INT(sink_create(&su.base, &cfg), -ENOENT);
    EXPECT(!su.created);
    sink_destroy(&su.base);
    return 0;
}

static int test_sink_create_not_uinput(void)
{
    /* /dev/null opens fine but is not a uinput node: the first setup
     * ioctl must fail and the fd must be closed again. */
    if (open("/dev/null", O_WRONLY) < 0) {
        SKIP("/dev/null is not available");
    }
    struct sink_uinput su;
    EXPECT_EQ_INT(sink_uinput_init(&su), 0);
    struct sink_config cfg = {
        0x045e, 0x028e, TEST_PAD_VERSION, TEST_PAD_NAME, TEST_PAD_PHYS,
        "/dev/null"
    };
    int rc = sink_create(&su.base, &cfg);
    EXPECT(rc < 0);
    EXPECT(!su.created);
    EXPECT_EQ_INT(su.fd, -1);
    /* Emitting on an uncreated pad is a programming error. */
    struct gamepad_state st;
    gamepad_state_neutral(&st);
    EXPECT_EQ_INT(sink_emit(&su.base, &st), -EINVAL);
    sink_destroy(&su.base);
    return 0;
}

/* --- gated integration test ------------------------------------------------- */

static bool bits_test(const unsigned char *bits, unsigned int code)
{
    return ((bits[code / 8u] >> (code % 8u)) & 1u) != 0u;
}

/* Scans /dev/input/event* for a device whose EVIOCGNAME equals want.
 * Retries for a few seconds because udev creates the node asynchronously
 * after UI_DEV_CREATE. Returns the open fd, or -1. */
static int find_evdev_by_name(const char *want, char *out_path,
                              size_t out_size)
{
    for (int attempt = 0; attempt < 40; attempt++) {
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
                int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                if (fd < 0) {
                    continue;
                }
                char name[128];
                if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0 &&
                    strcmp(name, want) == 0) {
                    closedir(dir);
                    snprintf(out_path, out_size, "%s", path);
                    return fd;
                }
                close(fd);
            }
            closedir(dir);
        }
        usleep(50000);
    }
    return -1;
}

static int test_sink_uinput_integration(void)
{
    /* The backend opens the node read-write (FF control events are
     * read back), so the availability probe must use the same mode. */
    int probe_fd = open("/dev/uinput", O_RDWR | O_NONBLOCK);
    if (probe_fd < 0) {
        SKIP("cannot open /dev/uinput read-write (missing module or no "
             "permission)");
    }
    close(probe_fd);

    struct sink_uinput su;
    EXPECT_EQ_INT(sink_uinput_init(&su), 0);
    struct sink_config cfg = {
        0x045e, 0x028e, TEST_PAD_VERSION, TEST_PAD_NAME, TEST_PAD_PHYS, NULL
    };
    EXPECT_EQ_INT(sink_create(&su.base, &cfg), 0);
    EXPECT(su.created);
    EXPECT_EQ_INT(sink_create(&su.base, &cfg), -EBUSY);

    char path[256];
    int ev_fd = find_evdev_by_name(TEST_PAD_NAME, path, sizeof(path));
    if (ev_fd < 0) {
        sink_destroy(&su.base);
        SKIP("no /dev/input node appeared for the created pad "
             "(udev may be unavailable)");
    }

    /* Identity (docs/ARCHITECTURE.md §5.1). The query ioctls' success
     * returns are kernel-specific (EVIOCGID and EVIOCGABS return 0;
     * EVIOCGBIT returns a possibly clamped byte count), so check for
     * failure with < 0 and assert on the fetched values
     * (docs/RESEARCH.md §6.4). */
    struct input_id id;
    memset(&id, 0, sizeof(id));
    EXPECT(ioctl(ev_fd, EVIOCGID, &id) >= 0);
    EXPECT_EQ_INT(id.bustype, BUS_USB);
    EXPECT_EQ_INT(id.vendor, 0x045e);
    EXPECT_EQ_INT(id.product, 0x028e);
    EXPECT_EQ_INT(id.version, TEST_PAD_VERSION);

    char phys[64];
    memset(phys, 0, sizeof(phys));
    EXPECT(ioctl(ev_fd, EVIOCGPHYS(sizeof(phys)), phys) > 0);
    EXPECT_EQ_INT(strcmp(phys, TEST_PAD_PHYS), 0);

    /* Capability bitmaps (docs/ARCHITECTURE.md §5.2). */
    unsigned char key_bits[64];
    memset(key_bits, 0, sizeof(key_bits));
    EXPECT(ioctl(ev_fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) >= 0);
    static const unsigned int want_keys[] = {
        BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR,
        BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR,
    };
    for (size_t i = 0; i < sizeof(want_keys) / sizeof(want_keys[0]); i++) {
        EXPECT(bits_test(key_bits, want_keys[i]));
    }

    unsigned char abs_bits[64];
    memset(abs_bits, 0, sizeof(abs_bits));
    EXPECT(ioctl(ev_fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) >= 0);
    static const unsigned int want_abs[] = {
        ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_Z, ABS_RZ, ABS_HAT0X, ABS_HAT0Y,
    };
    for (size_t i = 0; i < sizeof(want_abs) / sizeof(want_abs[0]); i++) {
        EXPECT(bits_test(abs_bits, want_abs[i]));
    }

    unsigned char ev_bits[8];
    memset(ev_bits, 0, sizeof(ev_bits));
    EXPECT(ioctl(ev_fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) >= 0);
    EXPECT(bits_test(ev_bits, EV_KEY));
    EXPECT(bits_test(ev_bits, EV_ABS));
    EXPECT(bits_test(ev_bits, EV_FF));

    unsigned char ff_bits[16];
    memset(ff_bits, 0, sizeof(ff_bits));
    EXPECT(ioctl(ev_fd, EVIOCGBIT(EV_FF, sizeof(ff_bits)), ff_bits) >= 0);
    EXPECT(bits_test(ff_bits, FF_RUMBLE));

    /* Axis metadata via UI_ABS_SETUP. */
    struct input_absinfo ai;
    EXPECT(ioctl(ev_fd, EVIOCGABS(ABS_X), &ai) >= 0);
    EXPECT_EQ_INT(ai.minimum, -32768);
    EXPECT_EQ_INT(ai.maximum, 32767);
    EXPECT_EQ_INT(ai.resolution, 1);
    EXPECT(ioctl(ev_fd, EVIOCGABS(ABS_Z), &ai) >= 0);
    EXPECT_EQ_INT(ai.minimum, 0);
    EXPECT_EQ_INT(ai.maximum, 255);
    EXPECT(ioctl(ev_fd, EVIOCGABS(ABS_HAT0X), &ai) >= 0);
    EXPECT_EQ_INT(ai.minimum, -1);
    EXPECT_EQ_INT(ai.maximum, 1);

    /* Emit one full state batch and read it back through evdev. The
     * evdev client only sees events written after its open(), so the
     * open above must come first. */
    struct gamepad_state st;
    gamepad_state_neutral(&st);
    st.buttons = 1u << VPAD_BTN_SOUTH;
    st.lx = 1234;
    st.lt = 200;
    st.hat_y = 1;
    EXPECT_EQ_INT(sink_emit(&su.base, &st), 0);

    bool saw_south = false, saw_lx = false, saw_lt = false, saw_hat = false;
    bool saw_syn = false;
    for (int i = 0; i < 64; i++) {
        struct input_event ev;
        ssize_t r = read(ev_fd, &ev, sizeof(ev));
        if (r != (ssize_t)sizeof(ev)) {
            break;
        }
        if (ev.type == EV_KEY && ev.code == BTN_SOUTH && ev.value == 1) {
            saw_south = true;
        }
        if (ev.type == EV_ABS && ev.code == ABS_X && ev.value == 1234) {
            saw_lx = true;
        }
        if (ev.type == EV_ABS && ev.code == ABS_Z && ev.value == 200) {
            saw_lt = true;
        }
        if (ev.type == EV_ABS && ev.code == ABS_HAT0Y && ev.value == 1) {
            saw_hat = true;
        }
        if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            saw_syn = true;
            break;
        }
    }
    EXPECT(saw_south);
    EXPECT(saw_lx);
    EXPECT(saw_lt);
    EXPECT(saw_hat);
    EXPECT(saw_syn);

    /* Destroy must disconnect the evdev client (ENODEV on I/O). */
    sink_destroy(&su.base);
    EXPECT(!su.created);
    struct input_event ev;
    ssize_t r = read(ev_fd, &ev, sizeof(ev));
    EXPECT(r < 0);
    EXPECT_EQ_INT(errno, ENODEV);
    close(ev_fd);
    return 0;
}

void suite_sink(void)
{
    RUN(test_sink_uinput_init);
    RUN(test_sink_create_missing_node);
    RUN(test_sink_create_not_uinput);
    RUN(test_sink_uinput_integration);
}
