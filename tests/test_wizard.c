/* test_wizard.c - map-wizard state machine: control order, skip, record,
 * duplicate-code collisions, profile rendering and the fd press-reader
 * seam (driven deterministically over a pipe). */
#include "cli/wizard.h"
#include "test.h"

#include <errno.h>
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
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), 0); /* a */
    /* mid-walk: controls not visited yet are not rendered */
    EXPECT_EQ_INT(wizard_line_count(&w), 2);
    EXPECT_EQ_INT(wizard_skip(&w), 0);                       /* b skipped */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_NORTH), 0);  /* x */
    for (uint32_t i = 0u; i < 12u; i++) {
        EXPECT_EQ_INT(wizard_skip(&w), 0);  /* lb..dpad_right */
    }
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_X), 0);      /* left_x */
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

static int wiz_duplicate_code_rejected(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), 0);
    /* same code for the next control: collision, control stays current */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), -EEXIST);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    /* different type with the same numeric code is not a collision */
    EXPECT_EQ_INT(wizard_record(&w, EV_ABS, ABS_HAT0X), 0);
    return 0;
}

static int wiz_skipped_control_holds_no_code(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), 0);   /* a */
    EXPECT_EQ_INT(wizard_skip(&w), 0);                        /* b skipped */
    EXPECT_EQ_INT(wizard_line_count(&w), 2);
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), -EEXIST);
    return 0;
}

static int wiz_back_re_prompts_and_replaces(void)
{
    struct vpad_wizard w;
    wizard_init(&w, "gp", "path:usb1");
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), 0); /* a */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_EAST), 0);  /* b (wrong) */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_X);
    /* step back: b is current again and its old code is discarded */
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_NORTH), 0);
    EXPECT_EQ_INT(wizard_line_count(&w), 3);
    EXPECT(wizard_line(&w, 1, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "a = BTN_SOUTH"), 0);
    EXPECT(wizard_line(&w, 2, line, sizeof(line)) > 0);
    EXPECT_EQ_INT(strcmp(line, "b = BTN_NORTH"), 0);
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
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), 0);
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
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), 0); /* a */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_EAST), 0);  /* b */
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
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), 0); /* a */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_EAST), 0);  /* b: wrong */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_NORTH), 0); /* x: wrong */
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_Y);

    /* two steps back undo both wrong presses at once */
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_back(&w), 0);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_B);
    EXPECT_EQ_INT(wizard_line_count(&w), 2); /* match line + a only */

    /* re-record both controls, then continue forward */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_WEST), 0);  /* b */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_C), 0);     /* x */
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
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_SOUTH), 0); /* a */
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, BTN_EAST), 0);  /* b */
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
    EXPECT_EQ_INT(wizard_record(&w, EV_KEY, 0x01ffu), -EINVAL);
    EXPECT_EQ_INT(wizard_record(&w, EV_MSC, MSC_SCAN), -EINVAL);
    EXPECT_EQ_INT(wizard_current(&w), VCTRL_A);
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

void suite_wizard(void)
{
    RUN(wiz_order_and_first);
    RUN(wiz_skip_walks);
    RUN(wiz_record_and_render);
    RUN(wiz_duplicate_code_rejected);
    RUN(wiz_skipped_control_holds_no_code);
    RUN(wiz_back_re_prompts_and_replaces);
    RUN(wiz_back_restores_skipped_control);
    RUN(wiz_back_at_first_control_rejected);
    RUN(wiz_double_back_re_records);
    RUN(wiz_double_back_clears_two_skips);
    RUN(wiz_rejects_unnamed_code);
    RUN(wiz_wait_press_pipe);
}
