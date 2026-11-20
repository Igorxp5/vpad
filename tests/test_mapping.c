/* test_mapping.c - mapping module (M2): built-in default profile.
 * Buttons, axes, hats, clamping, unknown-code tolerance and the M3
 * profile-loading stub. */
#include "mapping.h"
#include "test.h"

#include <errno.h>
#include <string.h>

#include <linux/input.h>

static int test_mapping_default_profile_shape(void)
{
    const struct mapping_profile *p = mapping_default_profile();
    EXPECT(p != NULL);
    EXPECT_EQ_INT(strcmp(p->name, "default"), 0);
    EXPECT(p->entries != NULL);
    EXPECT_EQ_INT(p->n_entries, VPAD_BTN_COUNT + 8u);
    return 0;
}

static int test_mapping_buttons(void)
{
    const struct mapping_profile *p = mapping_default_profile();
    struct gamepad_state st;
    gamepad_state_neutral(&st);

    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_SOUTH, 1, &st), 0);
    EXPECT_EQ_INT(st.buttons, 1u << VPAD_BTN_SOUTH);
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_MODE, 2, &st), 0); /* repeat */
    EXPECT_EQ_INT(st.buttons, (1u << VPAD_BTN_SOUTH) | (1u << VPAD_BTN_MODE));
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_SOUTH, 0, &st), 0);
    EXPECT_EQ_INT(st.buttons, 1u << VPAD_BTN_MODE);
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_MODE, 0, &st), 0);
    EXPECT_EQ_INT(st.buttons, 0u);
    return 0;
}

static int test_mapping_axes_and_clamping(void)
{
    const struct mapping_profile *p = mapping_default_profile();
    struct gamepad_state st;
    gamepad_state_neutral(&st);

    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_X, -32768, &st), 0);
    EXPECT_EQ_INT(st.lx, -32768);
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_X, 40000, &st), 0);
    EXPECT_EQ_INT(st.lx, 32767);                      /* clamped */
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_Y, -40000, &st), 0);
    EXPECT_EQ_INT(st.ly, -32768);
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_RY, 12345, &st), 0);
    EXPECT_EQ_INT(st.ry, 12345);
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_Z, 300, &st), 0);
    EXPECT_EQ_INT(st.lt, 255u);                       /* trigger clamp */
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_RZ, -5, &st), 0);
    EXPECT_EQ_INT(st.rt, 0u);
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_HAT0X, 2, &st), 0);
    EXPECT_EQ_INT(st.hat_x, 1);                       /* hat clamp */
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_HAT0Y, -2, &st), 0);
    EXPECT_EQ_INT(st.hat_y, -1);
    return 0;
}

static int test_mapping_unknown_codes_ignored(void)
{
    const struct mapping_profile *p = mapping_default_profile();
    struct gamepad_state st;
    gamepad_state_neutral(&st);
    st.lx = 77;

    /* Keyboard key colliding with an abs code space: type must match. */
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, ABS_X, 1, &st), 0);
    EXPECT_EQ_INT(st.buttons, 0u);
    EXPECT_EQ_INT(st.lx, 77);

    /* Unknown abs code. */
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, 0x70, 5, &st), 0);
    EXPECT_EQ_INT(st.lx, 77);

    /* Invalid profiles are rejected. */
    struct mapping_profile broken;
    memset(&broken, 0, sizeof(broken));
    EXPECT_EQ_INT(mapping_apply(&broken, EV_KEY, BTN_SOUTH, 1, &st), -EINVAL);
    EXPECT_EQ_INT(mapping_apply(NULL, EV_KEY, BTN_SOUTH, 1, &st), -EINVAL);
    return 0;
}

static int test_mapping_load_stub(void)
{
    struct mapping_profile prof;
    /* [profile:...] config loading arrives in M3. */
    EXPECT_EQ_INT(mapping_profile_load(&prof, "xbox360"), -ENOSYS);
    return 0;
}

void suite_mapping(void)
{
    RUN(test_mapping_default_profile_shape);
    RUN(test_mapping_buttons);
    RUN(test_mapping_axes_and_clamping);
    RUN(test_mapping_unknown_codes_ignored);
    RUN(test_mapping_load_stub);
}
