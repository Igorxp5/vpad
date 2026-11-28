/* test_source.c - source module: dispatcher contract, evdev backend
 * preparation, candidate classification, and deterministic fake-fd (pipe)
 * tests for batch decoding, SYN_DROPPED resync, truncated records and
 * disappearing sources. No physical devices required. */
#include "physical/source.h"
#include "physical/source_evdev.h"
#include "test.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <linux/input.h>

/* --- dispatcher contract ---------------------------------------------------- */

static unsigned fake_open_calls;
static unsigned fake_close_calls;

static int fake_ops_open(struct source *src, const char *path)
{
    (void)src;
    (void)path;
    fake_open_calls++;
    return 0;
}

static int fake_ops_read(struct source *src, struct gamepad_state *out)
{
    (void)src;
    gamepad_state_neutral(out);
    out->lx = 42;
    return 1;
}

static void fake_ops_close(struct source *src)
{
    (void)src;
    fake_close_calls++;
}

static const struct source_ops fake_ops = {
    .open = fake_ops_open,
    .read = fake_ops_read,
    .ff_upload = NULL,
    .ff_erase = NULL,
    .ff_play = NULL,
    .close = fake_ops_close,
};

static int test_source_dispatchers(void)
{
    struct source src;
    struct gamepad_state state;
    memset(&src, 0, sizeof(src));
    src.ops = &fake_ops;

    fake_open_calls = 0u;
    fake_close_calls = 0u;
    EXPECT_EQ_INT(source_open(&src, "/dev/input/eventX"), 0);
    EXPECT_EQ_INT(fake_open_calls, 1u);
    EXPECT_EQ_INT(source_read(&src, &state), 1);
    EXPECT_EQ_INT(state.lx, 42);
    /* The FF ops are NULL in this fake: dispatchers report unsupported. */
    EXPECT_EQ_INT(source_ff_upload(&src, NULL, NULL), -EINVAL);
    EXPECT_EQ_INT(source_ff_erase(&src, 0), -ENOTSUP);
    EXPECT_EQ_INT(source_ff_play(&src, 0, true), -ENOTSUP);
    EXPECT_EQ_INT(source_suspend(&src), -ENOTSUP);
    EXPECT_EQ_INT(source_resume(&src), -ENOTSUP);
    source_close(&src);
    EXPECT_EQ_INT(fake_close_calls, 1u);

    /* Uninitialized source: every dispatcher must reject cleanly. */
    memset(&src, 0, sizeof(src));
    EXPECT_EQ_INT(source_open(&src, "/dev/input/event0"), -EINVAL);
    EXPECT_EQ_INT(source_read(&src, &state), -EINVAL);
    EXPECT_EQ_INT(source_ff_upload(&src, NULL, NULL), -EINVAL);
    EXPECT_EQ_INT(source_ff_erase(&src, 0), -EINVAL);
    EXPECT_EQ_INT(source_ff_play(&src, 0, true), -EINVAL);
    EXPECT_EQ_INT(source_suspend(&src), -EINVAL);
    EXPECT_EQ_INT(source_resume(&src), -EINVAL);
    source_close(&src);                        /* must not crash */
    EXPECT_EQ_INT(source_open(NULL, "x"), -EINVAL);
    EXPECT_EQ_INT(source_suspend(NULL), -EINVAL);
    EXPECT_EQ_INT(source_resume(NULL), -EINVAL);
    return 0;
}

/* --- map-lease suspend/resume (docs/ARCHITECTURE.md §4.6) ------------------- */

static unsigned suspend_calls;
static unsigned resume_calls;

static int fake_suspend(struct source *src)
{
    (void)src;
    suspend_calls++;
    return 0;
}

static int fake_resume(struct source *src)
{
    (void)src;
    resume_calls++;
    return 0;
}

static const struct source_ops lease_fake_ops = {
    .open = fake_ops_open,
    .read = fake_ops_read,
    .suspend = fake_suspend,
    .resume = fake_resume,
    .close = fake_ops_close,
};

static int test_source_suspend_resume(void)
{
    struct source src;
    memset(&src, 0, sizeof(src));
    src.ops = &lease_fake_ops;

    suspend_calls = 0u;
    resume_calls = 0u;
    EXPECT_EQ_INT(source_suspend(&src), 0);
    EXPECT_EQ_INT(source_resume(&src), 0);
    EXPECT_EQ_INT(suspend_calls, 1u);
    EXPECT_EQ_INT(resume_calls, 1u);

    /* The evdev backend treats an ungrab attempt when nothing is held as
     * a no-op, and resume on a non-evdev (pipe) fd stays safe. */
    int fds[2];
    if (pipe(fds) != 0) {
        SKIP("cannot create a pipe");
    }
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init_fd(&se, fds[1], "pipe:lease"), 0);
    EXPECT(!se.grabbed);
    EXPECT_EQ_INT(source_suspend(&se.base), 0);   /* nothing held */
    EXPECT_EQ_INT(source_suspend(&se.base), 0);
    EXPECT_EQ_INT(source_resume(&se.base), 0);    /* drain + resync no-op */
    close(fds[0]);
    source_close(&se.base);
    return 0;
}

/* --- evdev backend preparation ---------------------------------------------- */

static int test_source_evdev_init(void)
{
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init(&se, "/dev/input/event7"), 0);
    EXPECT_EQ_INT(se.fd, -1);
    EXPECT(!se.grabbed);
    EXPECT(!se.dropped);
    EXPECT_EQ_INT(strcmp(se.base.path, "/dev/input/event7"), 0);
    EXPECT(se.base.ops != NULL);
    EXPECT(se.profile == mapping_default_profile());
    EXPECT_EQ_INT(se.grab_policy, VPAD_GRAB_FAILED_SKIP);

    source_evdev_set_grab_policy(&se, VPAD_GRAB_FAILED_CONTINUE);
    EXPECT_EQ_INT(se.grab_policy, VPAD_GRAB_FAILED_CONTINUE);

    EXPECT_EQ_INT(source_evdev_init(NULL, "/dev/input/event7"), -EINVAL);
    EXPECT_EQ_INT(source_evdev_init(&se, NULL), -EINVAL);
    EXPECT_EQ_INT(source_evdev_init(&se, ""), -EINVAL);
    EXPECT_EQ_INT(source_evdev_init_fd(&se, -1, "x"), -EINVAL);
    return 0;
}

static int test_source_evdev_open_errors(void)
{
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init(&se, "/nonexistent-vpad-event-node"), 0);
    EXPECT_EQ_INT(source_open(&se.base, "/nonexistent-vpad-event-node"),
                  -ENOENT);

    /* /dev/null opens but is not an evdev device: probe must fail (ENOTTY)
     * and leave no fd behind. */
    int probe = open("/dev/null", O_RDONLY);
    if (probe < 0) {
        SKIP("/dev/null is not available");
    }
    close(probe);
    struct evdev_probe ep;
    int null_fd = open("/dev/null", O_RDWR);
    EXPECT(null_fd >= 0);
    int rc = source_evdev_probe_fd(null_fd, &ep);
    EXPECT(rc < 0);
    close(null_fd);

    EXPECT_EQ_INT(source_evdev_probe_fd(-1, &ep), -EINVAL);
    EXPECT_EQ_INT(source_evdev_probe_fd(probe, NULL), -EINVAL);
    return 0;
}

/* --- candidate classification (pure) ---------------------------------------- */

static void set_bit(unsigned char *bits, unsigned int code)
{
    bits[code / 8u] |= (unsigned char)(1u << (code % 8u));
}

static int test_source_classification(void)
{
    struct evdev_probe p;
    memset(&p, 0, sizeof(p));
    snprintf(p.name, sizeof(p.name), "Generic Gamepad");
    p.has_ev_key = true;
    p.has_ev_abs = true;
    set_bit(p.key_bits, BTN_SOUTH);
    set_bit(p.abs_bits, ABS_X);
    set_bit(p.abs_bits, ABS_Y);
    EXPECT(source_evdev_has_joystick_bits(&p));
    EXPECT(source_evdev_is_candidate(&p));

    /* Keyboard: KEY_A only, no gamepad buttons, no sticks. */
    memset(&p, 0, sizeof(p));
    snprintf(p.name, sizeof(p.name), "AT-Translated Keys");
    p.has_ev_key = true;
    set_bit(p.key_bits, KEY_A);
    set_bit(p.key_bits, KEY_ENTER);
    EXPECT(!source_evdev_has_joystick_bits(&p));
    EXPECT(!source_evdev_is_candidate(&p));

    /* Stick-only device plus START: accepted by the fallback rule. */
    memset(&p, 0, sizeof(p));
    snprintf(p.name, sizeof(p.name), "Odd Pad");
    p.has_ev_key = true;
    p.has_ev_abs = true;
    set_bit(p.abs_bits, ABS_X);
    set_bit(p.abs_bits, ABS_Y);
    set_bit(p.key_bits, BTN_START);
    EXPECT(source_evdev_has_joystick_bits(&p));

    /* Own pads and Steam virtual pads are never candidates. */
    memset(&p, 0, sizeof(p));
    snprintf(p.name, sizeof(p.name), "vpad Slot 2");
    p.has_ev_key = true;
    set_bit(p.key_bits, BTN_SOUTH);
    EXPECT(source_evdev_is_own_pad(p.name));
    EXPECT(!source_evdev_is_own_pad("vpad FakeSource Test"));
    EXPECT(!source_evdev_is_own_pad("Some vpad Slot 1"));
    EXPECT(!source_evdev_is_candidate(&p));

    memset(&p, 0, sizeof(p));
    snprintf(p.name, sizeof(p.name), "Steam Virtual Gamepad");
    p.vendor = 0x28de;
    p.product = 0x11ff;
    p.has_ev_key = true;
    set_bit(p.key_bits, BTN_SOUTH);
    EXPECT(source_evdev_is_steam_pad(&p));
    EXPECT(!source_evdev_is_candidate(&p));

    EXPECT(!source_evdev_has_joystick_bits(NULL));
    EXPECT(!source_evdev_is_own_pad(NULL));
    EXPECT(!source_evdev_is_steam_pad(NULL));
    EXPECT(!source_evdev_is_candidate(NULL));
    return 0;
}

/* --- deterministic fake fd (pipe) read tests --------------------------------
 * The read end is set to O_NONBLOCK to mirror how a real evdev node is
 * opened (docs/ARCHITECTURE.md §8.2), so reads on an empty fake source
 * return -EAGAIN instead of blocking. */

static int make_fake_pipe(int fds[2])
{
    if (pipe(fds) != 0) {
        return -1;
    }
    int flags = fcntl(fds[0], F_GETFL);
    if (flags < 0 || fcntl(fds[0], F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    return 0;
}

static void write_ev(int fd, uint16_t type, uint16_t code, int32_t value)
{
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    ssize_t w = write(fd, &ev, sizeof(ev));
    (void)w;                                  /* pipe capacity is ample */
}

static int test_source_evdev_pipe_batches(void)
{
    int fds[2];
    if (make_fake_pipe(fds) != 0) {
        SKIP("cannot create a non-blocking pipe for the fake source fd");
    }
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init_fd(&se, fds[0], "pipe:test"), 0);

    struct gamepad_state st;
    EXPECT_EQ_INT(source_read(&se.base, &st), -EAGAIN);   /* empty pipe */

    write_ev(fds[1], EV_KEY, BTN_SOUTH, 1);
    write_ev(fds[1], EV_ABS, ABS_X, 1000);
    write_ev(fds[1], EV_SYN, SYN_REPORT, 0);
    EXPECT_EQ_INT(source_read(&se.base, &st), 1);         /* one batch */
    EXPECT_EQ_INT(st.buttons, 1u << VPAD_BTN_SOUTH);
    EXPECT_EQ_INT(st.lx, 1000);

    write_ev(fds[1], EV_KEY, BTN_SOUTH, 0);
    write_ev(fds[1], EV_ABS, ABS_X, -500);
    write_ev(fds[1], EV_SYN, SYN_REPORT, 0);
    EXPECT_EQ_INT(source_read(&se.base, &st), 1);
    EXPECT_EQ_INT(st.buttons, 0u);
    EXPECT_EQ_INT(st.lx, -500);

    /* A partial batch (no SYN_REPORT yet) updates state but reports 0
     * completed batches. */
    write_ev(fds[1], EV_KEY, BTN_EAST, 1);
    EXPECT_EQ_INT(source_read(&se.base, &st), 0);
    EXPECT_EQ_INT(st.buttons, 1u << VPAD_BTN_EAST);

    source_close(&se.base);
    EXPECT_EQ_INT(se.fd, -1);
    close(fds[1]);
    return 0;
}

static int test_source_evdev_truncated(void)
{
    int fds[2];
    if (make_fake_pipe(fds) != 0) {
        SKIP("cannot create a non-blocking pipe for the fake source fd");
    }
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init_fd(&se, fds[0], "pipe:trunc"), 0);

    write_ev(fds[1], EV_KEY, BTN_SOUTH, 1);
    unsigned char junk[7] = { 1, 2, 3, 4, 5, 6, 7 };
    ssize_t w = write(fds[1], junk, sizeof(junk));
    EXPECT_EQ_INT(w, (int)sizeof(junk));

    struct gamepad_state st;
    int rc = source_read(&se.base, &st);
    EXPECT_EQ_INT(rc, 0);                     /* full event processed, no SYN */
    EXPECT_EQ_INT(st.buttons, 1u << VPAD_BTN_SOUTH);

    source_close(&se.base);
    close(fds[1]);
    return 0;
}

static int test_source_evdev_syn_dropped(void)
{
    int fds[2];
    if (make_fake_pipe(fds) != 0) {
        SKIP("cannot create a non-blocking pipe for the fake source fd");
    }
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init_fd(&se, fds[0], "pipe:dropped"), 0);

    /* Stale event (applied before the drop is seen), SYN_DROPPED,
     * stale-again (must be discarded), SYN_REPORT, then a fresh event.
     * EVIOCGKEY/EVIOCGABS resync fails on a pipe: that must only warn and
     * keep the last known state (BTN_NORTH was applied pre-drop). */
    write_ev(fds[1], EV_KEY, BTN_NORTH, 1);
    write_ev(fds[1], EV_SYN, SYN_DROPPED, 0);
    write_ev(fds[1], EV_KEY, BTN_WEST, 1);
    write_ev(fds[1], EV_SYN, SYN_REPORT, 0);
    write_ev(fds[1], EV_KEY, BTN_EAST, 1);
    write_ev(fds[1], EV_SYN, SYN_REPORT, 0);

    struct gamepad_state st;
    EXPECT_EQ_INT(source_read(&se.base, &st), 2);
    EXPECT(!se.dropped);
    EXPECT_EQ_INT(st.buttons, (1u << VPAD_BTN_NORTH) | (1u << VPAD_BTN_EAST));
    EXPECT_EQ_INT(st.buttons & (1u << VPAD_BTN_WEST), 0);   /* stale dropped */

    source_close(&se.base);
    close(fds[1]);
    return 0;
}

static int test_source_evdev_gone(void)
{
    int fds[2];
    if (make_fake_pipe(fds) != 0) {
        SKIP("cannot create a non-blocking pipe for the fake source fd");
    }
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init_fd(&se, fds[0], "pipe:gone"), 0);
    close(fds[1]);                             /* writer end disappears */

    struct gamepad_state st;
    EXPECT_EQ_INT(source_read(&se.base, &st), -ENODEV);
    source_close(&se.base);
    return 0;
}

/* --- grab policy on a non-evdev adopted fd -----------------------------------
 * With the default (skip) policy a failed EVIOCGRAB closes the fd and
 * reports the error; with continue the source stays open. Uses /dev/null
 * through init_fd so the behavior is deterministic without hardware. */
static int test_source_evdev_grab_policy(void)
{
    int fd = open("/dev/null", O_RDWR);
    if (fd < 0) {
        SKIP("/dev/null is not available");
    }
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init_fd(&se, fd, "/dev/null"), 0);
    int rc = source_open(&se.base, "/dev/null");
    EXPECT_EQ_INT(rc, -ENOTTY);                /* grab on non-evdev node */
    EXPECT_EQ_INT(se.fd, -1);                  /* skip policy closed it */

    fd = open("/dev/null", O_RDWR);
    EXPECT(fd >= 0);
    EXPECT_EQ_INT(source_evdev_init_fd(&se, fd, "/dev/null"), 0);
    source_evdev_set_grab_policy(&se, VPAD_GRAB_FAILED_CONTINUE);
    rc = source_open(&se.base, "/dev/null");
    EXPECT_EQ_INT(rc, 0);                      /* continue policy */
    EXPECT(!se.grabbed);
    EXPECT(se.fd >= 0);
    source_close(&se.base);
    return 0;
}

/* --- custom profile wiring -----------------------------------------------------
 * source_evdev_set_profile() replaces the mapping used by the read path;
 * a hand-built profile with a DS4-like code set proves the wiring through
 * the deterministic pipe fd. */
static int test_source_evdev_custom_profile(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_profile_config *pc = &cfg.profile[0];
    memset(pc, 0, sizeof(*pc));
    snprintf(pc->name, sizeof(pc->name), "ds4ish");
    for (int i = 0; i < 4; i++) {
        pc->axis[i].src_min = -32768;
        pc->axis[i].src_max = 32767;
    }
    pc->trigger[0].src_min = 0;
    pc->trigger[0].src_max = 255;
    pc->trigger[1].src_min = 0;
    pc->trigger[1].src_max = 255;
    /* DS4: crosses are BTN_SOUTH/EAST..., triggers are BTN_TL2/TR2,
     * the hat is ABS_HAT0X/Y. */
    struct { enum vpad_control_id c; uint8_t t; uint16_t code; int8_t pol; } rows[] = {
        { VCTRL_A, EV_KEY, BTN_SOUTH, 0 },
        { VCTRL_LT_BUTTON, EV_KEY, BTN_TL2, 0 },
        { VCTRL_DPAD_UP, EV_ABS, ABS_HAT0Y, -1 },
    };
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        struct vpad_map_source *s = &pc->sources[rows[i].c][pc->n_sources[rows[i].c]++];
        s->ev_type = rows[i].t;
        s->code = rows[i].code;
        s->polarity = rows[i].pol;
        s->line = 1u;
    }
    cfg.n_profiles = 1u;

    struct mapping_profile prof;
    EXPECT_EQ_INT(mapping_profile_load(&prof, &cfg, "ds4ish"), 0);

    int fds[2];
    if (make_fake_pipe(fds) != 0) {
        SKIP("cannot create a non-blocking pipe for the fake source fd");
    }
    struct source_evdev se;
    EXPECT_EQ_INT(source_evdev_init_fd(&se, fds[0], "pipe:custom"), 0);
    EXPECT(se.profile == mapping_default_profile());
    source_evdev_set_profile(&se, &prof);
    EXPECT(se.profile == &prof);
    source_evdev_set_profile(&se, NULL);              /* NULL keeps current */
    EXPECT(se.profile == &prof);

    write_ev(fds[1], EV_KEY, BTN_TL2, 1);
    write_ev(fds[1], EV_ABS, ABS_HAT0Y, -1);
    write_ev(fds[1], EV_SYN, SYN_REPORT, 0);

    struct gamepad_state st;
    EXPECT_EQ_INT(source_read(&se.base, &st), 1);
    EXPECT_EQ_INT(st.lt, 255u);                       /* digital trigger row */
    EXPECT_EQ_INT(st.hat_y, -1);                      /* hat polarity row */

    source_close(&se.base);
    close(fds[1]);
    return 0;
}

/* probe -> identity view used for profile matching (§4.4). */
static int test_source_evdev_info_from_probe(void)
{
    struct evdev_probe p;
    memset(&p, 0, sizeof(p));
    snprintf(p.name, sizeof(p.name), "Sony Pad");
    snprintf(p.uniq, sizeof(p.uniq), "aa:bb:cc");
    p.vendor = 0x054c;
    p.product = 0x09cc;

    struct vpad_device_info info;
    source_evdev_info_from_probe(&p, &info);
    EXPECT(strcmp(info.name, "Sony Pad") == 0);
    EXPECT(strcmp(info.uniq, "aa:bb:cc") == 0);
    EXPECT_EQ_INT(info.vendor, 0x054c);
    EXPECT_EQ_INT(info.phys[0], '\0');

    /* strings point into the probe: identity matching must work. */
    struct vpad_identity_ref ref;
    EXPECT_EQ_INT(identity_parse("uniq:aa:*", &ref), 0);
    EXPECT(identity_matches(&ref, &info));

    source_evdev_info_from_probe(NULL, &info);        /* must not crash */
    source_evdev_info_from_probe(&p, NULL);
    return 0;
}

void suite_source(void)
{
    RUN(test_source_dispatchers);
    RUN(test_source_suspend_resume);
    RUN(test_source_evdev_init);
    RUN(test_source_evdev_open_errors);
    RUN(test_source_classification);
    RUN(test_source_evdev_pipe_batches);
    RUN(test_source_evdev_truncated);
    RUN(test_source_evdev_syn_dropped);
    RUN(test_source_evdev_gone);
    RUN(test_source_evdev_grab_policy);
    RUN(test_source_evdev_custom_profile);
    RUN(test_source_evdev_info_from_probe);
}
