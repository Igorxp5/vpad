/* test_wizard.c - map-wizard state machine: control order, skip, record,
 * duplicate-code collisions, EV_ABS polarity capture/rendering, profile
 * rendering and the fd press-reader seam (driven deterministically over a
 * pipe). */
#include "cli/wizard.h"
#include "test.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <linux/input.h>

static char line[128];

static int wiz_order_and_first(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT(!wizard_done(&w));
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    EXPECT_EQ_INT(strcmp(wizard_control_key(VCTRL_A), "a"), 0);
    EXPECT_EQ_INT(strcmp(wizard_control_key(VCTRL_RT_BUTTON), "rt_button"),
                  0);
    EXPECT(wizard_control_label(VCTRL_LEFT_X) != NULL);
    /* axis polarity is used for hats and plain buttons, not sticks or
     * triggers */
    EXPECT(wizard_axis_polarity_used(VCTRL_DPAD_UP));
    EXPECT(wizard_axis_polarity_used(VCTRL_A));
    EXPECT(!wizard_axis_polarity_used(VCTRL_LEFT_X));
    EXPECT(!wizard_axis_polarity_used(VCTRL_LT));
    EXPECT(!wizard_axis_polarity_used(VCTRL_RT_BUTTON));
    return 0;
}

static int wiz_skip_walks(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    for (uint32_t i = 0u; i < VCTRL_COUNT; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);
    }
    EXPECT(wizard_done(&w));
    EXPECT_EQ_INT(wizard_skip(&w), -ENOBUFS);
    /* only the match line remains */
    EXPECT_EQ_INT(wizard_line_count(&w), 1);
    EXPECT(wizard_line(&w, 0, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "match = path:usb1"), 0);
    EXPECT_EQ_INT(wizard_line(&w, 1, line, sizeof(line)), -EINVAL);
    return 0;
}

static int wiz_record_and_render(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "vidpid:1234:5678");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), 0); /* a */
    /* mid-walk: controls not visited yet are not rendered */
    EXPECT_EQ_INT(wizard_line_count(&w), 2);
    EXPECT_EQ_INT(wizard_skip(&w), 0);                          /* b skipped */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_NORTH, 0), 0);  /* x */
    for (uint32_t i = 0u; i < 12u; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);  /* lb..dpad_right */
    }
    /* stick axis: the captured sign is recorded but must not render a
     * polarity token (the config grammar forbids one here) */
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_X, 1), 0);      /* left_x */
    for (uint32_t i = 0u; i < 7u; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);  /* left_y..rt_button */
    }
    EXPECT(wizard_done(&w));

    EXPECT_EQ_INT(wizard_line_count(&w), 4);
    EXPECT(wizard_line(&w, 0, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "match = vidpid:1234:5678"), 0);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "a = BTN_SOUTH"), 0);
    EXPECT(wizard_line(&w, 2, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "x = BTN_NORTH"), 0);
    EXPECT(wizard_line(&w, 3, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "left_x = ABS_X"), 0);
    return 0;
}

/* A hat-based D-pad: up/down share ABS_HAT0Y and left/right share
 * ABS_HAT0X, distinguished only by the value sign. Both directions of one
 * axis must record and render with their natural polarity. */
static int wiz_hat_dpad_both_directions(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    for (uint32_t i = 0u; i < 11u; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);  /* a..rs */
    }
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_DPAD_UP);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0Y, -1), 0);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0Y, 1), 0);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0X, -1), 0);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0X, 1), 0);
    for (uint32_t i = 0u; i < 8u; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);  /* left_x..rt_button */
    }
    EXPECT(wizard_done(&w));

    EXPECT_EQ_INT(wizard_line_count(&w), 5);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "dpad_up = ABS_HAT0Y:-1"), 0);
    EXPECT(wizard_line(&w, 2, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "dpad_down = ABS_HAT0Y:1"), 0);
    EXPECT(wizard_line(&w, 3, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "dpad_left = ABS_HAT0X:-1"), 0);
    EXPECT(wizard_line(&w, 4, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "dpad_right = ABS_HAT0X:1"), 0);
    return 0;
}

/* Same axis code and same direction for a second control is still a real
 * collision; the opposite direction is a distinct source. */
static int wiz_abs_same_direction_collides(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT1X, -1), 0);  /* a */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT1X, -1), -EEXIST);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT1X, 1), 0);   /* b */
    return 0;
}

/* Pressing the opposite direction for a d-pad control is rejected at
 * record time (the written profile would not parse otherwise). */
static int wiz_hat_wrong_direction_rejected(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    for (uint32_t i = 0u; i < 11u; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);  /* a..rs */
    }
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_DPAD_UP);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0Y, 1), -EINVAL);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_DPAD_UP);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0Y, 0), -EINVAL);
    /* the natural direction is then accepted */
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0Y, -1), 0);
    return 0;
}

/* A d-pad direction reported as a digital BTN_DPAD_* button carries no
 * value sign and renders without a polarity token. */
static int wiz_hat_button_no_polarity(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    for (uint32_t i = 0u; i < 11u; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);  /* a..rs */
    }
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_DPAD_UP, 0), 0);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "dpad_up = BTN_DPAD_UP"), 0);
    return 0;
}

/* A plain button sourced from an axis needs an explicit ±1; without it the
 * generated line would be rejected by the config parser. */
static int wiz_abs_plain_button_needs_polarity(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT1X, 0), -EINVAL);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT1X, -1), 0);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "a = ABS_HAT1X:-1"), 0);
    return 0;
}

static int wiz_duplicate_code_rejected(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), 0);
    /* same code for the next control: collision, control stays current */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), -EEXIST);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    /* different type with the same numeric code is not a collision */
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0X, -1), 0);
    return 0;
}

static int wiz_skipped_control_holds_no_code(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), 0);   /* a */
    EXPECT_EQ_INT(wizard_skip(&w), 0);                        /* b skipped */
    EXPECT_EQ_INT(wizard_line_count(&w), 2);
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), -EEXIST);
    return 0;
}

static int wiz_back_re_prompts_and_replaces(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), 0); /* a */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_EAST, 0), 0);  /* b (wrong) */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_X);
    /* step back: b is current again and its old code is discarded */
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_NORTH, 0), 0);
    EXPECT_EQ_INT(wizard_line_count(&w), 3);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "a = BTN_SOUTH"), 0);
    EXPECT(wizard_line(&w, 2, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "b = BTN_NORTH"), 0);
    return 0;
}

/* Back must also discard a recorded EV_ABS polarity. */
static int wiz_back_discards_polarity(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    for (uint32_t i = 0u; i < 11u; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);  /* a..rs */
    }
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0Y, -1), 0); /* up */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_DPAD_DOWN);
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_DPAD_UP);
    /* the old (ABS_HAT0Y, -1) press is gone: it can be re-recorded */
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0Y, -1), 0);
    return 0;
}

static int wiz_back_restores_skipped_control(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_skip(&w), 0);              /* a skipped */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    /* the skip flag was cleared: a can be recorded now and renders */
    EXPECT_EQ_INT(wizard_line_count(&w), 1);
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), 0);
    EXPECT_EQ_INT(wizard_line_count(&w), 2);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "a = BTN_SOUTH"), 0);
    return 0;
}

static int wiz_back_at_first_control_rejected(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_back(&w), -EINVAL);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    EXPECT(!wizard_done(&w));
    /* multiple steps walk back until the first control stops the walk */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), 0); /* a */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_EAST, 0), 0);  /* b */
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    EXPECT_EQ_INT(wizard_back(&w), -EINVAL);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    return 0;
}

static int wiz_double_back_re_records(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), 0); /* a */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_EAST, 0), 0);  /* b: wrong */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_NORTH, 0), 0); /* x: wrong */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_Y);

    /* two steps back undo both wrong presses at once */
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    EXPECT_EQ_INT(wizard_line_count(&w), 2); /* match line + a only */

    /* re-record both controls, then continue forward */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_WEST, 0), 0);  /* b */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_C, 0), 0);     /* x */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_Y);
    EXPECT_EQ_INT(wizard_line_count(&w), 4);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "a = BTN_SOUTH"), 0);
    EXPECT(wizard_line(&w, 2, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "b = BTN_WEST"), 0);
    EXPECT(wizard_line(&w, 3, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "x = BTN_C"), 0);
    return 0;
}

static int wiz_double_back_clears_two_skips(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_skip(&w), 0);              /* a skipped */
    EXPECT_EQ_INT(wizard_skip(&w), 0);              /* b skipped */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_X);
    /* both skips are cleared by the two rollbacks: neither renders and
     * both can be recorded afterwards */
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    EXPECT_EQ_INT(wizard_line_count(&w), 1);
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH, 0), 0); /* a */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_EAST, 0), 0);  /* b */
    EXPECT_EQ_INT(wizard_line_count(&w), 3);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "a = BTN_SOUTH"), 0);
    EXPECT(wizard_line(&w, 2, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "b = BTN_EAST"), 0);
    return 0;
}

static int wiz_rejects_unnamed_code(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, 0x01ffu, 0), -EINVAL);
    EXPECT_EQ_INT(wizard_record(&w, EV_MSC, MSC_SCAN, 0), -EINVAL);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
    return 0;
}

/* Read one press from a byte stream of input_event records. */
static int feed_one_press(const struct input_event *evs, size_t n_evs,
                          struct wiz_press *out)
{
    int fds[2];
    if (pipe(fds) != 0) {
        return 77;
    }
    if (write(fds[1], evs, n_evs * sizeof(*evs)) !=
        (ssize_t)(n_evs * sizeof(*evs))) {
        close(fds[1]);
        close(fds[0]);
        return -1;
    }
    close(fds[1]);
    int rc = wizard_wait_press(fds[0], out);
    close(fds[0]);
    return rc;
}

static int wiz_wait_press_captures_sign(void)
{
    struct input_event evs[2];
    struct wiz_press press;

    /* negative axis value: polarity -1 */
    memset(evs, 0, sizeof(evs));
    evs[0] = (struct input_event){ .type = EV_ABS, .code = ABS_HAT0Y,
                                    .value = -1 };
    evs[1] = (struct input_event){ .type = EV_SYN, .code = SYN_REPORT,
                                    .value = 0 };
    EXPECT_EQ_INT(feed_one_press(evs, 2u, &press), 0);
    EXPECT_EQ_INT(press.ev_type, EV_ABS);
    EXPECT_EQ_INT(press.code, ABS_HAT0Y);
    EXPECT_EQ_INT(press.polarity, -1);

    /* positive axis value: polarity +1 */
    memset(evs, 0, sizeof(evs));
    evs[0] = (struct input_event){ .type = EV_ABS, .code = ABS_X,
                                    .value = 10000 };
    EXPECT_EQ_INT(feed_one_press(evs, 1u, &press), 0);
    EXPECT_EQ_INT(press.code, ABS_X);
    EXPECT_EQ_INT(press.polarity, 1);

    /* key press: polarity 0 */
    memset(evs, 0, sizeof(evs));
    evs[0] = (struct input_event){ .type = EV_KEY, .code = BTN_TL,
                                    .value = 1 };
    EXPECT_EQ_INT(feed_one_press(evs, 1u, &press), 0);
    EXPECT_EQ_INT(press.ev_type, EV_KEY);
    EXPECT_EQ_INT(press.polarity, 0);
    return 0;
}

static int wiz_wait_press_pipe(void)
{
    int fds[2];
    if (pipe(fds) != 0) {
        return 77;
    }
    struct input_event evs[4];
    memset(evs, 0, sizeof(evs));
    evs[0] = (struct input_event){ .type = EV_KEY, .code = BTN_EAST,
                                    .value = 0 };  /* release: ignored */
    evs[1] = (struct input_event){ .type = EV_SYN, .code = SYN_REPORT,
                                    .value = 0 };  /* syn: ignored */
    evs[2] = (struct input_event){ .type = EV_ABS, .code = ABS_X,
                                    .value = 0 };  /* neutral: ignored */
    evs[3] = (struct input_event){ .type = EV_KEY, .code = BTN_TL,
                                    .value = 1 };  /* the press */
    ssize_t n = write(fds[1], evs, sizeof(evs));
    EXPECT_EQ_INT(n, (ssize_t)sizeof(evs));
    close(fds[1]);

    struct wiz_press press;
    EXPECT_EQ_INT(wizard_wait_press(fds[0], &press), 0);
    EXPECT_EQ_INT(press.ev_type, EV_KEY);
    EXPECT_EQ_INT(press.code, BTN_TL);
    EXPECT_EQ_INT(press.polarity, 0);
    close(fds[0]);

    /* EOF on the device is reported, never a hang */
    int fds2[2];
    if (pipe(fds2) != 0) {
        return 77;
    }
    close(fds2[1]);
    EXPECT_EQ_INT(wizard_wait_press(fds2[0], &press), -EIO);
    close(fds2[0]);
    return 0;
}

/* Regression test for the muting bug: on the non-blocking fd the wizard
 * uses, a queue holding only benign events must return -EAGAIN instead
 * of blocking in read(); otherwise the CLI's poll loop never polls stdin
 * again and 'n'/'b'/'q' are silently ignored. */
static int wiz_wait_press_nonblocking_drain(void)
{
    int fds[2];
    if (pipe(fds) != 0) {
        return 77;
    }
    if (fcntl(fds[0], F_SETFL, O_NONBLOCK) != 0) {
        close(fds[1]);
        close(fds[0]);
        return 77;
    }
    struct input_event evs[3];
    memset(evs, 0, sizeof(evs));
    evs[0] = (struct input_event){ .type = EV_KEY, .code = BTN_TL,
                                    .value = 0 };  /* release: benign */
    evs[1] = (struct input_event){ .type = EV_ABS, .code = ABS_Z,
                                    .value = 0 };  /* neutral: benign */
    evs[2] = (struct input_event){ .type = EV_SYN, .code = SYN_REPORT,
                                    .value = 0 };  /* syn: benign */
    ssize_t n = write(fds[1], evs, sizeof(evs));
    EXPECT_EQ_INT(n, (ssize_t)sizeof(evs));

    struct wiz_press press;
    EXPECT_EQ_INT(wizard_wait_press(fds[0], &press), -EAGAIN);

    /* A press queued afterwards is picked up by the next drain call. */
    struct input_event press_ev = { .type = EV_KEY, .code = BTN_NORTH,
                                     .value = 1 };
    n = write(fds[1], &press_ev, sizeof(press_ev));
    EXPECT_EQ_INT(n, (ssize_t)sizeof(press_ev));
    EXPECT_EQ_INT(wizard_wait_press(fds[0], &press), 0);
    EXPECT_EQ_INT(press.ev_type, EV_KEY);
    EXPECT_EQ_INT(press.code, BTN_NORTH);
    close(fds[1]);
    close(fds[0]);
    return 0;
}

void suite_wizard(void)
{
    RUN(wiz_order_and_first);
    RUN(wiz_skip_walks);
    RUN(wiz_record_and_render);
    RUN(wiz_hat_dpad_both_directions);
    RUN(wiz_abs_same_direction_collides);
    RUN(wiz_hat_wrong_direction_rejected);
    RUN(wiz_hat_button_no_polarity);
    RUN(wiz_abs_plain_button_needs_polarity);
    RUN(wiz_duplicate_code_rejected);
    RUN(wiz_skipped_control_holds_no_code);
    RUN(wiz_back_re_prompts_and_replaces);
    RUN(wiz_back_discards_polarity);
    RUN(wiz_back_restores_skipped_control);
    RUN(wiz_back_at_first_control_rejected);
    RUN(wiz_double_back_re_records);
    RUN(wiz_double_back_clears_two_skips);
    RUN(wiz_rejects_unnamed_code);
    RUN(wiz_wait_press_captures_sign);
    RUN(wiz_wait_press_pipe);
    RUN(wiz_wait_press_nonblocking_drain);
}
