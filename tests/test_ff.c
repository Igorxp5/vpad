/* test_ff.c - force feedback bridge.
 *
 * Deterministic unit tests use a fake source with recording FF ops: no
 * devices, no heap, no timing. The round-trip integration test drives a
 * real uinput pad through upload/erase ioctls from a forked child and
 * skips (exit 77) when /dev/uinput is not usable. */
#include "virtual/ff.h"
#include "virtual/sink.h"
#include "virtual/sink_uinput.h"
#include "physical/source.h"
#include "test.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <linux/input.h>
#include <linux/uinput.h>

/* --- fake recording source --------------------------------------------------- */

static struct ff_effect ffs_uploaded[8];
static int16_t ffs_phys_ids[8];
static unsigned ffs_n_upload;
static unsigned ffs_n_erase;
static int16_t ffs_erased_id;
static unsigned ffs_n_play;
static int16_t ffs_played_id;
static int ffs_played_on;
static int16_t ffs_next_phys_id;
static int ffs_upload_fail;             /* force an upload error */

static void ffs_reset(void)
{
    memset(ffs_uploaded, 0, sizeof(ffs_uploaded));
    memset(ffs_phys_ids, 0, sizeof(ffs_phys_ids));
    ffs_n_upload = 0u;
    ffs_n_erase = 0u;
    ffs_erased_id = -1;
    ffs_n_play = 0u;
    ffs_played_id = -1;
    ffs_played_on = -1;
    ffs_next_phys_id = 100;
    ffs_upload_fail = 0;
}

static int ffs_open(struct source *src, const char *path)
{
    (void)src;
    (void)path;
    return 0;
}

static int ffs_read(struct source *src, struct gamepad_state *out)
{
    (void)src;
    gamepad_state_neutral(out);
    return 0;
}

static int ffs_ff_upload(struct source *src, const struct ff_effect *effect,
                         int16_t *out_id)
{
    (void)src;
    if (ffs_upload_fail != 0) {
        return -EIO;
    }
    if (ffs_n_upload < sizeof(ffs_uploaded) / sizeof(ffs_uploaded[0])) {
        ffs_uploaded[ffs_n_upload] = *effect;
        ffs_phys_ids[ffs_n_upload] = ffs_next_phys_id;
    }
    ffs_n_upload++;
    *out_id = ffs_next_phys_id++;
    return 0;
}

static int ffs_ff_erase(struct source *src, int16_t effect_id)
{
    (void)src;
    ffs_n_erase++;
    ffs_erased_id = effect_id;
    return 0;
}

static int ffs_ff_play(struct source *src, int16_t effect_id, bool on)
{
    (void)src;
    ffs_n_play++;
    ffs_played_id = effect_id;
    ffs_played_on = on ? 1 : 0;
    return 0;
}

static void ffs_close(struct source *src)
{
    (void)src;
}

static const struct source_ops ffs_ops = {
    .open = ffs_open,
    .read = ffs_read,
    .ff_upload = ffs_ff_upload,
    .ff_erase = ffs_ff_erase,
    .ff_play = ffs_ff_play,
    .close = ffs_close,
};

static void ffs_make_source(struct source *src, struct source_ff_caps caps)
{
    memset(src, 0, sizeof(*src));
    src->ops = &ffs_ops;
    snprintf(src->name, sizeof(src->name), "ffs-fake");
    src->ff = caps;
}

static const struct source_ff_caps caps_full = {
    .has_ff = true, .has_rumble = true, .has_constant = true, .has_sine = true
};
static const struct source_ff_caps caps_rumble = {
    .has_ff = true, .has_rumble = true, .has_constant = false, .has_sine = false
};
static const struct source_ff_caps caps_constant = {
    .has_ff = true, .has_rumble = false, .has_constant = true, .has_sine = false
};
static const struct source_ff_caps caps_none = { false, false, false, false };

/* --- pure translation tests --------------------------------------------------- */

static int test_ff_translate_rumble_passthrough(void)
{
    struct ff_effect in;
    struct ff_effect out;
    memset(&in, 0, sizeof(in));
    in.type = FF_RUMBLE;
    in.u.rumble.strong_magnitude = 0x8000u;
    in.u.rumble.weak_magnitude = 0x2000u;

    EXPECT_EQ_INT(ff_translate_effect(&in, &caps_rumble, &out), 0);
    EXPECT_EQ_INT(out.type, FF_RUMBLE);
    EXPECT_EQ_INT(out.u.rumble.strong_magnitude, 0x8000u);
    EXPECT_EQ_INT(out.u.rumble.weak_magnitude, 0x2000u);
    return 0;
}

static int test_ff_translate_constant_to_rumble(void)
{
    struct ff_effect in;
    struct ff_effect out;
    memset(&in, 0, sizeof(in));
    in.type = FF_CONSTANT;
    in.u.constant.level = 0x6000;

    EXPECT_EQ_INT(ff_translate_effect(&in, &caps_rumble, &out), 0);
    EXPECT_EQ_INT(out.type, FF_RUMBLE);
    /* 0x6000 on the 0x7fff scale scales up to the 0xffff rumble scale. */
    EXPECT(out.u.rumble.strong_magnitude >= 0xC000u);
    EXPECT_EQ_INT(out.u.rumble.weak_magnitude, out.u.rumble.strong_magnitude);
    return 0;
}

static int test_ff_translate_periodic_sine_to_rumble(void)
{
    struct ff_effect in;
    struct ff_effect out;
    memset(&in, 0, sizeof(in));
    in.type = FF_PERIODIC;
    in.u.periodic.waveform = FF_SINE;
    in.u.periodic.magnitude = -20000;   /* signed: abs() must be used */
    in.u.periodic.envelope.attack_level = 3000u;

    EXPECT_EQ_INT(ff_translate_effect(&in, &caps_rumble, &out), 0);
    EXPECT_EQ_INT(out.type, FF_RUMBLE);
    EXPECT(out.u.rumble.strong_magnitude > 0u);
    return 0;
}

static int test_ff_translate_constant_to_constant(void)
{
    struct ff_effect in;
    struct ff_effect out;
    memset(&in, 0, sizeof(in));
    in.type = FF_CONSTANT;
    in.u.constant.level = -12345;

    EXPECT_EQ_INT(ff_translate_effect(&in, &caps_constant, &out), 0);
    EXPECT_EQ_INT(out.type, FF_CONSTANT);
    EXPECT_EQ_INT(out.u.constant.level, -12345);
    return 0;
}

static int test_ff_translate_rumble_to_constant_fallback(void)
{
    struct ff_effect in;
    struct ff_effect out;
    memset(&in, 0, sizeof(in));
    in.type = FF_RUMBLE;
    in.u.rumble.strong_magnitude = 0xFFFFu;
    in.u.rumble.weak_magnitude = 0u;

    /* Device without FF_RUMBLE but with FF_CONSTANT: degraded mapping. */
    EXPECT_EQ_INT(ff_translate_effect(&in, &caps_constant, &out), 0);
    EXPECT_EQ_INT(out.type, FF_CONSTANT);
    EXPECT(out.u.constant.level > 0);
    return 0;
}

static int test_ff_translate_condition_dropped(void)
{
    struct ff_effect in;
    struct ff_effect out;
    memset(&in, 0, sizeof(in));
    in.type = FF_SPRING;                /* condition effects have no magnitude */

    EXPECT_EQ_INT(ff_translate_effect(&in, &caps_full, &out), 1);
    return 0;
}

static int test_ff_translate_no_caps_dropped(void)
{
    struct ff_effect in;
    struct ff_effect out;
    memset(&in, 0, sizeof(in));
    in.type = FF_RUMBLE;
    in.u.rumble.strong_magnitude = 0x4000u;

    EXPECT_EQ_INT(ff_translate_effect(&in, &caps_none, &out), 1);
    EXPECT_EQ_INT(ff_translate_effect(NULL, &caps_none, &out), -EINVAL);
    EXPECT_EQ_INT(ff_translate_effect(&in, NULL, &out), -EINVAL);
    EXPECT_EQ_INT(ff_translate_effect(&in, &caps_none, NULL), -EINVAL);
    return 0;
}

/* --- bridge behavior tests ------------------------------------------------------ */

static void make_effect(struct ff_effect *e, uint16_t type, int16_t id)
{
    memset(e, 0, sizeof(*e));
    e->type = type;
    e->id = id;
    if (type == FF_RUMBLE) {
        e->u.rumble.strong_magnitude = 0x4000u;
        e->u.rumble.weak_magnitude = 0x1000u;
    }
}

static int test_ff_bridge_attach_detach(void)
{
    struct ff_bridge b;
    struct source src;
    ffs_reset();
    ffs_make_source(&src, caps_rumble);

    ff_bridge_init(&b);
    EXPECT_EQ_INT(b.n_effects, 0u);
    EXPECT(b.src == NULL);

    ff_bridge_attach(&b, &src);
    EXPECT(b.src == &src);

    struct ff_effect e;
    make_effect(&e, FF_RUMBLE, 3);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), 0);
    EXPECT_EQ_INT(b.n_effects, 1u);
    EXPECT_EQ_INT(ffs_n_upload, 1u);
    EXPECT_EQ_INT(b.effects[3].phys_id, 100);

    /* detach must erase every mapped physical effect and clear the table. */
    ff_bridge_detach(&b);
    EXPECT_EQ_INT(ffs_n_erase, 1u);
    EXPECT_EQ_INT(ffs_erased_id, 100);
    EXPECT_EQ_INT(b.n_effects, 0u);
    EXPECT(b.src == NULL);
    EXPECT(!b.effects[3].used);
    EXPECT_EQ_INT(b.effects[3].phys_id, -1);
    return 0;
}

static int test_ff_upload_no_source_accepts(void)
{
    struct ff_bridge b;
    ffs_reset();
    ff_bridge_init(&b);

    struct ff_effect e;
    make_effect(&e, FF_RUMBLE, 0);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), 0);   /* acknowledged */
    EXPECT_EQ_INT(b.n_effects, 1u);
    EXPECT_EQ_INT(b.n_degraded, 1u);
    EXPECT_EQ_INT(ffs_n_upload, 0u);              /* nothing physical */
    EXPECT_EQ_INT(b.effects[0].phys_id, -1);
    return 0;
}

static int test_ff_upload_degrades_when_unsupported(void)
{
    struct ff_bridge b;
    struct source src;
    ffs_reset();
    ffs_make_source(&src, caps_none);              /* device has no FF at all */
    ff_bridge_init(&b);
    ff_bridge_attach(&b, &src);

    struct ff_effect e;
    make_effect(&e, FF_RUMBLE, 5);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), 0);
    EXPECT_EQ_INT(b.n_effects, 1u);
    EXPECT_EQ_INT(b.n_degraded, 1u);
    EXPECT_EQ_INT(ffs_n_upload, 0u);

    /* Plays of a degraded effect are no-ops. */
    EXPECT_EQ_INT(ff_handle_play(&b, 5, true), 0);
    EXPECT_EQ_INT(ffs_n_play, 0u);
    return 0;
}

static int test_ff_upload_backend_failure_degrades(void)
{
    struct ff_bridge b;
    struct source src;
    ffs_reset();
    ffs_make_source(&src, caps_rumble);
    ff_bridge_init(&b);
    ff_bridge_attach(&b, &src);
    ffs_upload_fail = 1;

    struct ff_effect e;
    make_effect(&e, FF_RUMBLE, 1);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), 0);    /* still acknowledged */
    EXPECT_EQ_INT(b.n_degraded, 1u);
    EXPECT_EQ_INT(b.effects[1].phys_id, -1);
    return 0;
}

static int test_ff_upload_bad_id_rejected(void)
{
    struct ff_bridge b;
    ffs_reset();
    ff_bridge_init(&b);

    struct ff_effect e;
    make_effect(&e, FF_RUMBLE, -1);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), -EINVAL);
    make_effect(&e, FF_RUMBLE, (int16_t)VPAD_FF_EFFECTS_MAX);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), -EINVAL);
    EXPECT_EQ_INT(ff_handle_upload(NULL, &e), -EINVAL);
    EXPECT_EQ_INT(ff_handle_upload(&b, NULL), -EINVAL);
    return 0;
}

static int test_ff_erase_known_and_unknown(void)
{
    struct ff_bridge b;
    struct source src;
    ffs_reset();
    ffs_make_source(&src, caps_rumble);
    ff_bridge_init(&b);
    ff_bridge_attach(&b, &src);

    struct ff_effect e;
    make_effect(&e, FF_RUMBLE, 2);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), 0);
    int16_t phys = b.effects[2].phys_id;
    EXPECT(phys >= 0);

    EXPECT_EQ_INT(ff_handle_erase(&b, 2u), 0);
    EXPECT_EQ_INT(ffs_n_erase, 1u);
    EXPECT_EQ_INT(ffs_erased_id, phys);
    EXPECT_EQ_INT(b.n_effects, 0u);

    /* Unknown id: acknowledged no-op (the kernel already dropped it). */
    EXPECT_EQ_INT(ff_handle_erase(&b, 2u), 0);
    EXPECT_EQ_INT(ffs_n_erase, 1u);
    EXPECT_EQ_INT(ff_handle_erase(&b, VPAD_FF_EFFECTS_MAX), -EINVAL);
    return 0;
}

static int test_ff_reupload_replaces_physical(void)
{
    struct ff_bridge b;
    struct source src;
    ffs_reset();
    ffs_make_source(&src, caps_rumble);
    ff_bridge_init(&b);
    ff_bridge_attach(&b, &src);

    struct ff_effect e;
    make_effect(&e, FF_RUMBLE, 7);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), 0);
    EXPECT_EQ_INT(b.effects[7].phys_id, 100);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), 0);    /* same id again */
    EXPECT_EQ_INT(ffs_n_erase, 1u);                /* old one erased */
    EXPECT_EQ_INT(ffs_erased_id, 100);
    EXPECT_EQ_INT(b.effects[7].phys_id, 101);
    EXPECT_EQ_INT(b.n_effects, 1u);                /* not double-counted */
    return 0;
}

static int test_ff_play_stop_forwarding(void)
{
    struct ff_bridge b;
    struct source src;
    ffs_reset();
    ffs_make_source(&src, caps_rumble);
    ff_bridge_init(&b);
    ff_bridge_attach(&b, &src);

    struct ff_effect e;
    make_effect(&e, FF_RUMBLE, 4);
    EXPECT_EQ_INT(ff_handle_upload(&b, &e), 0);

    EXPECT_EQ_INT(ff_handle_play(&b, 4u, true), 0);
    EXPECT_EQ_INT(ffs_n_play, 1u);
    EXPECT_EQ_INT(ffs_played_id, b.effects[4].phys_id);
    EXPECT_EQ_INT(ffs_played_on, 1);

    EXPECT_EQ_INT(ff_handle_play(&b, 4u, false), 0);
    EXPECT_EQ_INT(ffs_played_on, 0);

    /* Unknown effect: reported, never applied. */
    EXPECT_EQ_INT(ff_handle_play(&b, 9u, true), -ENOENT);
    EXPECT_EQ_INT(ffs_n_play, 2u);
    return 0;
}

/* --- gated integration test (real uinput round trip) ---------------------------- */

#define FFTEST_NAME "vpad FFUnitTest Tmp"
#define FFTEST_PHYS "vpad/ffunittest-tmp"
#define FFTEST_VERSION 0x7716u

static bool ff_bits_test(const unsigned char *bits, unsigned int code)
{
    return ((bits[code / 8u] >> (code % 8u)) & 1u) != 0u;
}

/* Scans /dev/input/event* for our test pad (udev creates it async). */
static int ff_find_node_fd(const char *want, char *out_path, size_t out_size)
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
                int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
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

/* Child: uploads rumble and constant effects on the pad's evdev node,
 * then erases both. The kernel blocks each ioctl until the parent (the
 * pad owner) services the request - the FF hazard this bridge closes.
 * Exit 0 only if every ioctl returned successfully. */
static int fftest_child_exec(const char *path)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return 2;
    }

    struct ff_effect e;
    memset(&e, 0, sizeof(e));
    e.type = FF_RUMBLE;
    e.id = (__s16)-1;
    e.u.rumble.strong_magnitude = 0x8000u;
    e.u.rumble.weak_magnitude = 0x4000u;
    e.replay.length = 300u;
    if (ioctl(fd, EVIOCSFF, &e) != 0) {
        close(fd);
        return 3;
    }
    int16_t rumble_id = (int16_t)e.id;

    /* FF_CONSTANT: the pad advertises it (the kernel rejects
     * unadvertised types), so it reaches us and the bridge converts
     * it to rumble for the rumble-only test source. */
    memset(&e, 0, sizeof(e));
    e.type = FF_CONSTANT;
    e.id = (__s16)-1;
    e.u.constant.level = 0x6000;
    e.replay.length = 300u;
    if (ioctl(fd, EVIOCSFF, &e) != 0) {
        close(fd);
        return 4;
    }
    int16_t constant_id = (int16_t)e.id;

    if (ioctl(fd, EVIOCRMFF, (int)rumble_id) != 0) {
        close(fd);
        return 5;
    }
    if (ioctl(fd, EVIOCRMFF, (int)constant_id) != 0) {
        close(fd);
        return 6;
    }
    close(fd);
    return 0;
}

static int test_ff_uinput_roundtrip(void)
{
    int probe_fd = open("/dev/uinput", O_RDWR | O_NONBLOCK);
    if (probe_fd < 0) {
        SKIP("cannot open /dev/uinput read-write (module or permissions)");
    }
    close(probe_fd);

    struct sink_uinput su;
    EXPECT_EQ_INT(sink_uinput_init(&su), 0);
    struct sink_config cfg = {
        0x045e, 0x028e, FFTEST_VERSION, FFTEST_NAME, FFTEST_PHYS, NULL
    };
    EXPECT_EQ_INT(sink_create(&su.base, &cfg), 0);

    char path[256];
    int ev_fd = ff_find_node_fd(FFTEST_NAME, path, sizeof(path));
    if (ev_fd < 0) {
        sink_destroy(&su.base);
        SKIP("no /dev/input node appeared for the created pad");
    }

    /* The pad must advertise the FF capability set (§5.2). EVIOCGBIT
     * returns a clamped byte count, so assert success and the bits
     * themselves (docs/RESEARCH.md §6.4). */
    unsigned char ff_bits[16];
    memset(ff_bits, 0, sizeof(ff_bits));
    EXPECT(ioctl(ev_fd, EVIOCGBIT(EV_FF, sizeof(ff_bits)), ff_bits) >= 0);
    EXPECT(ff_bits_test(ff_bits, FF_RUMBLE));
    EXPECT(ff_bits_test(ff_bits, FF_CONSTANT));
    close(ev_fd);

    struct ff_bridge b;
    ff_bridge_init(&b);                /* no source: accept-and-discard path */

    pid_t child = fork();
    if (child < 0) {
        close(ev_fd);
        sink_destroy(&su.base);
        SKIP("fork failed");
    }
    if (child == 0) {
        int rc = fftest_child_exec(path);
        _exit(rc);
    }

    /* Parent: service the control fd until both effects have arrived and
     * been erased, with a bounded wait. */
    bool uploaded2 = false;
    bool erased_all = false;
    int status = -1;
    for (int i = 0; i < 200; i++) {
        (void)sink_service_ff(&su.base, &b);
        if (b.n_effects == 2u) {
            uploaded2 = true;
        }
        if (uploaded2 && b.n_effects == 0u) {
            erased_all = true;
        }
        if (erased_all) {
            break;
        }
        usleep(25000);
    }
    while (waitpid(child, &status, WNOHANG) == 0 && status == -1) {
        (void)sink_service_ff(&su.base, &b);
        usleep(25000);
    }
    if (status == -1) {
        waitpid(child, &status, 0);
    }

    sink_destroy(&su.base);

    EXPECT(uploaded2);
    EXPECT(erased_all);
    /* The child returns only after every ioctl was answered: an unhandled
     * upload would have blocked it forever. */
    EXPECT_EQ_INT(WIFEXITED(status) ? WEXITSTATUS(status) : -1, 0);
    return 0;
}

void suite_ff(void)
{
    RUN(test_ff_translate_rumble_passthrough);
    RUN(test_ff_translate_constant_to_rumble);
    RUN(test_ff_translate_periodic_sine_to_rumble);
    RUN(test_ff_translate_constant_to_constant);
    RUN(test_ff_translate_rumble_to_constant_fallback);
    RUN(test_ff_translate_condition_dropped);
    RUN(test_ff_translate_no_caps_dropped);
    RUN(test_ff_bridge_attach_detach);
    RUN(test_ff_upload_no_source_accepts);
    RUN(test_ff_upload_degrades_when_unsupported);
    RUN(test_ff_upload_backend_failure_degrades);
    RUN(test_ff_upload_bad_id_rejected);
    RUN(test_ff_erase_known_and_unknown);
    RUN(test_ff_reupload_replaces_physical);
    RUN(test_ff_play_stop_forwarding);
    RUN(test_ff_uinput_roundtrip);
}
