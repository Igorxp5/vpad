/* test_mapping.c - mapping module: built-in default and generic
 * profiles, symbolic code lookup, config-loaded profile tables, per-axis
 * and per-trigger scaling, hat polarity composition, digital triggers and
 * profile auto-selection. Deterministic: config profiles are hand-built
 * in memory, no filesystem or devices required. */
#include "config/config.h"
#include "physical/mapping.h"
#include "test.h"

#include <errno.h>
#include <string.h>

#include <linux/input.h>

/* --- built-in profile shape -------------------------------------------------- */

static int test_mapping_default_profile_shape(void)
{
    const struct mapping_profile *p = mapping_default_profile();
    EXPECT(p != NULL);
    EXPECT_EQ_INT(strcmp(p->name, "default"), 0);
    EXPECT(p->entries != NULL);
    EXPECT_EQ_INT(p->n_entries, VPAD_BTN_COUNT + 8u);

    const struct mapping_profile *g = mapping_generic_profile();
    EXPECT(g != NULL);
    EXPECT_EQ_INT(strcmp(g->name, "generic"), 0);
    EXPECT(g->entries != NULL);
    /* default rows + 4 digital d-pad rows + 2 digital trigger rows */
    EXPECT_EQ_INT(g->n_entries, VPAD_BTN_COUNT + 8u + 6u);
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

/* --- built-in generic fallback: digital d-pad and triggers -------------------- */

static int test_mapping_generic_hats_and_triggers(void)
{
    const struct mapping_profile *p = mapping_generic_profile();
    struct gamepad_state st;
    gamepad_state_neutral(&st);

    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_DPAD_UP, 1, &st), 0);
    EXPECT_EQ_INT(st.hat_y, -1);
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_DPAD_LEFT, 1, &st), 0);
    EXPECT_EQ_INT(st.hat_x, -1);                      /* composite up-left */
    EXPECT_EQ_INT(st.hat_y, -1);
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_DPAD_UP, 0, &st), 0);
    EXPECT_EQ_INT(st.hat_y, 0);
    EXPECT_EQ_INT(st.hat_x, -1);                      /* left still held */
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_DPAD_RIGHT, 1, &st), 0);
    EXPECT_EQ_INT(st.hat_x, 1);                       /* right wins its axis */
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_DPAD_LEFT, 0, &st), 0);
    EXPECT_EQ_INT(st.hat_x, 1);                       /* right still held */
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_DPAD_RIGHT, 0, &st), 0);
    EXPECT_EQ_INT(st.hat_x, 0);

    /* digital triggers via EV_KEY rows: pressed -> 255, released -> 0 */
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_TL2, 1, &st), 0);
    EXPECT_EQ_INT(st.lt, 255u);
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_TL2, 0, &st), 0);
    EXPECT_EQ_INT(st.lt, 0u);
    EXPECT_EQ_INT(mapping_apply(p, EV_KEY, BTN_TR2, 1, &st), 0);
    EXPECT_EQ_INT(st.rt, 255u);

    /* the generic profile is a superset: Xbox-like rows still work */
    EXPECT_EQ_INT(mapping_apply(p, EV_ABS, ABS_Z, 128, &st), 0);
    EXPECT_EQ_INT(st.lt, 128u);
    return 0;
}

/* --- symbolic evdev name lookup ------------------------------------------------ */

static int test_mapping_code_lookup(void)
{
    uint8_t type = 0;
    uint16_t code = 0;

    EXPECT_EQ_INT(mapping_lookup_code("BTN_SOUTH", &type, &code), 0);
    EXPECT_EQ_INT(type, EV_KEY);
    EXPECT_EQ_INT(code, BTN_SOUTH);

    /* BTN_A is a kernel alias of BTN_SOUTH; lookup is case-insensitive. */
    EXPECT_EQ_INT(mapping_lookup_code("btn_a", &type, &code), 0);
    EXPECT_EQ_INT(code, BTN_SOUTH);
    EXPECT_EQ_INT(code, BTN_A);

    EXPECT_EQ_INT(mapping_lookup_code("Abs_Hat0Y", &type, &code), 0);
    EXPECT_EQ_INT(type, EV_ABS);
    EXPECT_EQ_INT(code, ABS_HAT0Y);

    EXPECT_EQ_INT(mapping_lookup_code("NOT_A_CODE", &type, &code), -1);
    EXPECT_EQ_INT(mapping_lookup_code(NULL, &type, &code), -1);
    EXPECT_EQ_INT(mapping_lookup_code("BTN_A", NULL, &code), -1);

    /* reverse lookup returns canonical names only */
    EXPECT(strcmp(mapping_code_name(EV_KEY, BTN_SOUTH), "BTN_SOUTH") == 0);
    EXPECT(strcmp(mapping_code_name(EV_ABS, ABS_X), "ABS_X") == 0);
    EXPECT(mapping_code_name(EV_KEY, 0x7fff) == NULL);
    return 0;
}

/* --- hand-built config profile fixtures ----------------------------------------- */

/* Adds one source to a hand-built profile config. */
static void add_src(struct vpad_profile_config *pc, enum vpad_control_id ctrl,
                    uint8_t ev_type, uint16_t code, int8_t polarity)
{
    struct vpad_map_source *s = &pc->sources[ctrl][pc->n_sources[ctrl]++];
    s->ev_type = ev_type;
    s->code = code;
    s->polarity = polarity;
    s->line = 1u;
    pc->ctrl_line[ctrl] = 1u;
}

static void axis_defaults(struct vpad_profile_config *pc)
{
    for (int i = 0; i < 4; i++) {
        pc->axis[i].src_min = -32768;
        pc->axis[i].src_max = 32767;
    }
    for (int i = 0; i < 2; i++) {
        pc->trigger[i].src_min = 0;
        pc->trigger[i].src_max = 255;
    }
}

static int test_mapping_load_declared(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);

    struct vpad_profile_config *pc = &cfg.profile[0];
    memset(pc, 0, sizeof(*pc));
    snprintf(pc->name, sizeof(pc->name), "mine");
    axis_defaults(pc);
    add_src(pc, VCTRL_A, EV_KEY, BTN_A, 0);
    add_src(pc, VCTRL_DPAD_DOWN, EV_ABS, ABS_HAT0Y, 1);
    cfg.n_profiles = 1u;

    struct mapping_profile prof;
    EXPECT_EQ_INT(mapping_profile_load(&prof, &cfg, "mine"), 0);
    EXPECT_EQ_INT(strcmp(prof.name, "mine"), 0);
    EXPECT_EQ_INT(prof.n_entries, 2u);
    EXPECT(prof.entries == prof.storage);            /* self-contained */

    struct gamepad_state st;
    gamepad_state_neutral(&st);
    EXPECT_EQ_INT(mapping_apply(&prof, EV_KEY, BTN_A, 1, &st), 0);
    EXPECT_EQ_INT(st.buttons, 1u << VPAD_BTN_SOUTH);
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_HAT0Y, 1, &st), 0);
    EXPECT_EQ_INT(st.hat_y, 1);

    /* built-ins resolve without a declared section; unknown names fail. */
    EXPECT_EQ_INT(mapping_profile_load(&prof, &cfg, "default"), 0);
    EXPECT(prof.entries == mapping_default_profile()->entries);
    EXPECT_EQ_INT(mapping_profile_load(&prof, &cfg, "generic"), 0);
    EXPECT(prof.entries == mapping_generic_profile()->entries);
    EXPECT_EQ_INT(mapping_profile_load(&prof, &cfg, "nope"), -ENOENT);
    EXPECT_EQ_INT(mapping_profile_load(NULL, &cfg, "mine"), -EINVAL);
    EXPECT_EQ_INT(mapping_profile_load(&prof, NULL, "mine"), -EINVAL);
    EXPECT_EQ_INT(mapping_profile_load(&prof, &cfg, ""), -EINVAL);
    return 0;
}

/* --- per-axis and per-trigger scaling -------------------------------------------- */

static int test_mapping_axis_options(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);

    struct vpad_profile_config *pc = &cfg.profile[0];
    memset(pc, 0, sizeof(*pc));
    snprintf(pc->name, sizeof(pc->name), "opts");
    axis_defaults(pc);
    add_src(pc, VCTRL_LEFT_X, EV_ABS, ABS_X, 0);
    add_src(pc, VCTRL_RT, EV_ABS, ABS_RZ, 0);
    pc->axis[0].invert = true;
    pc->axis[0].src_min = -4096;                     /* 12-bit stick */
    pc->axis[0].src_max = 4095;
    pc->axis[0].deadzone = 2000;
    pc->trigger[1].src_min = 10;                     /* resting offset */
    pc->trigger[1].src_max = 200;
    cfg.n_profiles = 1u;

    struct mapping_profile prof;
    EXPECT_EQ_INT(mapping_profile_load(&prof, &cfg, "opts"), 0);

    struct gamepad_state st;
    gamepad_state_neutral(&st);

    /* full left with invert: -4096 -> +32767 */
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_X, -4096, &st), 0);
    EXPECT_EQ_INT(st.lx, 32767);
    /* full right: 4095 -> +32767 -> inverted -32767 (the virtual range is
     * asymmetric: -32768..32767, so the negation clamps) */
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_X, 4095, &st), 0);
    EXPECT_EQ_INT(st.lx, -32767);
    /* center value (0) lands at ~0 output -> inside the deadzone */
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_X, 0, &st), 0);
    EXPECT_EQ_INT(st.lx, 0);
    /* outside the deadzone: 2000 -> scaled, inverted, strongly negative */
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_X, 2000, &st), 0);
    EXPECT(st.lx < -10000);
    /* input outside the configured range is clamped first */
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_X, -40000, &st), 0);
    EXPECT_EQ_INT(st.lx, 32767);

    /* trigger resting offset: 10 -> 0, 200 -> 255, midpoint -> ~127 */
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_RZ, 10, &st), 0);
    EXPECT_EQ_INT(st.rt, 0u);
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_RZ, 200, &st), 0);
    EXPECT_EQ_INT(st.rt, 255u);
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_RZ, 105, &st), 0);
    EXPECT(st.rt >= 118u && st.rt <= 127u);
    return 0;
}

/* --- multi-code lists and explicit unmapping -------------------------------------- */

static int test_mapping_multi_code_and_none(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);

    struct vpad_profile_config *pc = &cfg.profile[0];
    memset(pc, 0, sizeof(*pc));
    snprintf(pc->name, sizeof(pc->name), "multi");
    axis_defaults(pc);
    /* start on BTN_START or BTN_SELECT (union layouts) */
    add_src(pc, VCTRL_START, EV_KEY, BTN_START, 0);
    add_src(pc, VCTRL_START, EV_KEY, BTN_SELECT, 0);
    /* lt from the analog axis OR a digital button (digital trigger) */
    add_src(pc, VCTRL_LT, EV_ABS, ABS_Z, 0);
    add_src(pc, VCTRL_LT_BUTTON, EV_KEY, BTN_TL2, 0);
    cfg.n_profiles = 1u;

    struct mapping_profile prof;
    EXPECT_EQ_INT(mapping_profile_load(&prof, &cfg, "multi"), 0);
    EXPECT_EQ_INT(prof.n_entries, 4u);

    struct gamepad_state st;
    gamepad_state_neutral(&st);
    EXPECT_EQ_INT(mapping_apply(&prof, EV_KEY, BTN_SELECT, 1, &st), 0);
    EXPECT_EQ_INT(st.buttons, 1u << VPAD_BTN_START);
    EXPECT_EQ_INT(mapping_apply(&prof, EV_KEY, BTN_SELECT, 0, &st), 0);
    EXPECT_EQ_INT(st.buttons, 0u);
    EXPECT_EQ_INT(mapping_apply(&prof, EV_KEY, BTN_START, 1, &st), 0);
    EXPECT_EQ_INT(st.buttons, 1u << VPAD_BTN_START);

    EXPECT_EQ_INT(mapping_apply(&prof, EV_KEY, BTN_TL2, 1, &st), 0);
    EXPECT_EQ_INT(st.lt, 255u);
    EXPECT_EQ_INT(mapping_apply(&prof, EV_ABS, ABS_Z, 40, &st), 0);
    EXPECT_EQ_INT(st.lt, 40u);                       /* analog wins last write */
    return 0;
}

/* --- profile selection (auto matching) --------------------------------------------- */

static int test_mapping_select_auto(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);

    struct vpad_profile_config *pc = &cfg.profile[0];
    memset(pc, 0, sizeof(*pc));
    snprintf(pc->name, sizeof(pc->name), "xbox");
    axis_defaults(pc);
    add_src(pc, VCTRL_A, EV_KEY, BTN_SOUTH, 0);
    EXPECT_EQ_INT(identity_parse("vidpid:045e:028e", &pc->match[0]), 0);
    pc->n_match = 1u;
    cfg.n_profiles = 1u;

    struct mapping_profile scratch;
    const char *reason = NULL;

    struct vpad_device_info dev = { .name = "Xbox 360 Pad", .vendor = 0x045e,
                                    .product = 0x028e };
    const struct mapping_profile *p =
        mapping_select_profile(&scratch, &cfg, "auto", &dev, &reason);
    EXPECT(p != NULL);
    EXPECT(strcmp(p->name, "xbox") == 0);
    EXPECT(reason != NULL && strstr(reason, "match") != NULL);

    /* no match -> built-in generic fallback, not an error */
    dev.vendor = 0x1234;
    dev.product = 0x5678;
    p = mapping_select_profile(&scratch, &cfg, "auto", &dev, &reason);
    EXPECT(p == mapping_generic_profile());
    EXPECT(reason != NULL && strstr(reason, "generic") != NULL);

    /* explicit references */
    dev.vendor = 0x1234;
    p = mapping_select_profile(&scratch, &cfg, "default", &dev, &reason);
    EXPECT(strcmp(p->name, "default") == 0);
    p = mapping_select_profile(&scratch, &cfg, "xbox", &dev, &reason);
    EXPECT(strcmp(p->name, "xbox") == 0);

    /* an explicit reference that cannot load falls back to generic */
    p = mapping_select_profile(&scratch, &cfg, "ghost", &dev, &reason);
    EXPECT(p == mapping_generic_profile());

    /* invalid arguments */
    EXPECT(mapping_select_profile(NULL, &cfg, "auto", &dev, NULL) == NULL);
    EXPECT(mapping_select_profile(&scratch, &cfg, NULL, &dev, NULL) == NULL);
    return 0;
}

static int test_mapping_select_device_override(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);

    struct vpad_profile_config *pc = &cfg.profile[0];
    memset(pc, 0, sizeof(*pc));
    snprintf(pc->name, sizeof(pc->name), "xbox");
    axis_defaults(pc);
    add_src(pc, VCTRL_A, EV_KEY, BTN_SOUTH, 0);
    struct vpad_profile_config *pc2 = &cfg.profile[1];
    memset(pc2, 0, sizeof(*pc2));
    snprintf(pc2->name, sizeof(pc2->name), "special");
    axis_defaults(pc2);
    add_src(pc2, VCTRL_A, EV_KEY, BTN_EAST, 0);
    cfg.n_profiles = 2u;

    struct vpad_device_config *d = &cfg.device[0];
    memset(d, 0, sizeof(*d));
    EXPECT_EQ_INT(identity_parse("uniq:be:ef", &d->id), 0);
    snprintf(d->key, sizeof(d->key), "uniq:be:ef");
    snprintf(d->profile, sizeof(d->profile), "special");
    cfg.n_devices = 1u;

    struct mapping_profile scratch;
    const char *reason = NULL;
    struct vpad_device_info dev = { .name = "Pad", .uniq = "be:ef" };

    /* the device section wins even when the slot names another profile */
    const struct mapping_profile *p =
        mapping_select_profile(&scratch, &cfg, "xbox", &dev, &reason);
    EXPECT(strcmp(p->name, "special") == 0);
    EXPECT(strstr(reason, "device") != NULL);

    /* devices not covered by the section keep the explicit slot profile */
    dev.uniq = "11:22";
    p = mapping_select_profile(&scratch, &cfg, "xbox", &dev, &reason);
    EXPECT(strcmp(p->name, "xbox") == 0);
    return 0;
}

void suite_mapping(void)
{
    RUN(test_mapping_default_profile_shape);
    RUN(test_mapping_buttons);
    RUN(test_mapping_axes_and_clamping);
    RUN(test_mapping_unknown_codes_ignored);
    RUN(test_mapping_generic_hats_and_triggers);
    RUN(test_mapping_code_lookup);
    RUN(test_mapping_load_declared);
    RUN(test_mapping_axis_options);
    RUN(test_mapping_multi_code_and_none);
    RUN(test_mapping_select_auto);
    RUN(test_mapping_select_device_override);
}
