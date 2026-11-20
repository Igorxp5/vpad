/* mapping.c - physical-to-virtual mapping (built-in default profile,
 * config-loaded profiles, the built-in generic fallback, symbolic evdev
 * name resolution, hat polarity, digital triggers, per-axis/per-trigger
 * scaling and auto-selection by identity match).
 *
 * All tables are data-driven (AGENTS.md §13). Config profiles are fully
 * pre-parsed at config load time, so mapping_apply() only compares fixed
 * integers and never allocates (event hot path).
 */
#include "physical/mapping.h"
#include "core/log.h"
#include "core/util.h"

#include <errno.h>
#include <string.h>

#include <linux/input.h>

/* Table-row helpers keep the tables readable and data-driven. Field order
 * matches struct mapping_entry (polarity field included). */
#define BTN_ROW(btn_code, bit) \
    { EV_KEY, (uint16_t)(btn_code), (uint8_t)(bit), 0, MAP_BUTTON }
#define ABS_ROW(abs_code, tgt) \
    { EV_ABS, (uint16_t)(abs_code), 0u, 0, (tgt) }
#define KEY_HAT_ROW(key_code, tgt, pol) \
    { EV_KEY, (uint16_t)(key_code), 0u, (pol), (tgt) }

/* Virtual control -> mapping target. Indexed by enum vpad_control_id so
 * the config control table and the runtime table stay in sync. */
struct control_target {
    enum mapping_target target;
    uint8_t button_bit;
};

static const struct control_target control_targets[VCTRL_COUNT] = {
    [VCTRL_A]           = { MAP_BUTTON, VPAD_BTN_SOUTH },
    [VCTRL_B]           = { MAP_BUTTON, VPAD_BTN_EAST },
    [VCTRL_X]           = { MAP_BUTTON, VPAD_BTN_NORTH },
    [VCTRL_Y]           = { MAP_BUTTON, VPAD_BTN_WEST },
    [VCTRL_LB]          = { MAP_BUTTON, VPAD_BTN_TL },
    [VCTRL_RB]          = { MAP_BUTTON, VPAD_BTN_TR },
    [VCTRL_BACK]        = { MAP_BUTTON, VPAD_BTN_SELECT },
    [VCTRL_START]       = { MAP_BUTTON, VPAD_BTN_START },
    [VCTRL_GUIDE]       = { MAP_BUTTON, VPAD_BTN_MODE },
    [VCTRL_LS]          = { MAP_BUTTON, VPAD_BTN_THUMBL },
    [VCTRL_RS]          = { MAP_BUTTON, VPAD_BTN_THUMBR },
    [VCTRL_DPAD_UP]     = { MAP_HAT_Y, 0u },
    [VCTRL_DPAD_DOWN]   = { MAP_HAT_Y, 0u },
    [VCTRL_DPAD_LEFT]   = { MAP_HAT_X, 0u },
    [VCTRL_DPAD_RIGHT]  = { MAP_HAT_X, 0u },
    [VCTRL_LEFT_X]      = { MAP_LX, 0u },
    [VCTRL_LEFT_Y]      = { MAP_LY, 0u },
    [VCTRL_RIGHT_X]     = { MAP_RX, 0u },
    [VCTRL_RIGHT_Y]     = { MAP_RY, 0u },
    [VCTRL_LT]          = { MAP_LT, 0u },
    [VCTRL_RT]          = { MAP_RT, 0u },
    [VCTRL_LT_BUTTON]   = { MAP_LT, 0u },
    [VCTRL_RT_BUTTON]   = { MAP_RT, 0u },
};

#define AXIS_DEFAULTS { false, -32768, 32767, 0 }
#define TRIGGER_DEFAULTS { 0, 255 }

/* Built-in default profile: standard Xbox 360 evdev codes map 1:1 onto the
 * normalized state (docs/ARCHITECTURE.md §8.5). */
static const struct mapping_entry default_entries[] = {
    BTN_ROW(BTN_SOUTH,   VPAD_BTN_SOUTH),
    BTN_ROW(BTN_EAST,    VPAD_BTN_EAST),
    BTN_ROW(BTN_NORTH,   VPAD_BTN_NORTH),
    BTN_ROW(BTN_WEST,    VPAD_BTN_WEST),
    BTN_ROW(BTN_TL,      VPAD_BTN_TL),
    BTN_ROW(BTN_TR,      VPAD_BTN_TR),
    BTN_ROW(BTN_SELECT,  VPAD_BTN_SELECT),
    BTN_ROW(BTN_START,   VPAD_BTN_START),
    BTN_ROW(BTN_MODE,    VPAD_BTN_MODE),
    BTN_ROW(BTN_THUMBL,  VPAD_BTN_THUMBL),
    BTN_ROW(BTN_THUMBR,  VPAD_BTN_THUMBR),

    ABS_ROW(ABS_X,     MAP_LX),
    ABS_ROW(ABS_Y,     MAP_LY),
    ABS_ROW(ABS_RX,    MAP_RX),
    ABS_ROW(ABS_RY,    MAP_RY),
    ABS_ROW(ABS_Z,     MAP_LT),
    ABS_ROW(ABS_RZ,    MAP_RT),
    ABS_ROW(ABS_HAT0X, MAP_HAT_X),
    ABS_ROW(ABS_HAT0Y, MAP_HAT_Y),
};

_Static_assert(sizeof(default_entries) / sizeof(default_entries[0]) ==
                   VPAD_BTN_COUNT + 8u,
               "default mapping table must cover all virtual buttons and "
               "axes");

static const struct mapping_profile default_profile = {
    .name = VPAD_PROFILE_BUILTIN_DEFAULT,
    .entries = default_entries,
    .n_entries = sizeof(default_entries) / sizeof(default_entries[0]),
    .axis = { AXIS_DEFAULTS, AXIS_DEFAULTS, AXIS_DEFAULTS, AXIS_DEFAULTS },
    .trigger = { TRIGGER_DEFAULTS, TRIGGER_DEFAULTS },
};

const struct mapping_profile *mapping_default_profile(void)
{
    return &default_profile;
}

/* --- symbolic evdev name tables -------------------------------------------- */

struct evdev_name_entry {
    const char *name;
    uint8_t ev_type;
    uint16_t code;
    bool canonical;                    /* used by the reverse lookup */
};

/* Data-driven symbolic name table (docs/ARCHITECTURE.md §4.3). BTN_A/B/X/Y
 * are aliases of BTN_SOUTH/EAST/NORTH/WEST in the kernel headers
 * (docs/RESEARCH.md §6.5); they are accepted as value spellings but the
 * canonical names are used in diagnostics. */
static const struct evdev_name_entry evdev_names[] = {
    { "BTN_SOUTH",    EV_KEY, BTN_SOUTH,    true },
    { "BTN_A",        EV_KEY, BTN_A,        false },
    { "BTN_EAST",     EV_KEY, BTN_EAST,     true },
    { "BTN_B",        EV_KEY, BTN_B,        false },
    { "BTN_NORTH",    EV_KEY, BTN_NORTH,    true },
    { "BTN_X",        EV_KEY, BTN_X,        false },
    { "BTN_WEST",     EV_KEY, BTN_WEST,     true },
    { "BTN_Y",        EV_KEY, BTN_Y,        false },
    { "BTN_C",        EV_KEY, BTN_C,        true },
    { "BTN_Z",        EV_KEY, BTN_Z,        true },
    { "BTN_TL",       EV_KEY, BTN_TL,       true },
    { "BTN_TR",       EV_KEY, BTN_TR,       true },
    { "BTN_TL2",      EV_KEY, BTN_TL2,      true },
    { "BTN_TR2",      EV_KEY, BTN_TR2,      true },
    { "BTN_SELECT",   EV_KEY, BTN_SELECT,   true },
    { "BTN_START",    EV_KEY, BTN_START,    true },
    { "BTN_MODE",     EV_KEY, BTN_MODE,     true },
    { "BTN_THUMBL",   EV_KEY, BTN_THUMBL,   true },
    { "BTN_THUMBR",   EV_KEY, BTN_THUMBR,   true },
    { "BTN_DPAD_UP",    EV_KEY, BTN_DPAD_UP,    true },
    { "BTN_DPAD_DOWN",  EV_KEY, BTN_DPAD_DOWN,  true },
    { "BTN_DPAD_LEFT",  EV_KEY, BTN_DPAD_LEFT,  true },
    { "BTN_DPAD_RIGHT", EV_KEY, BTN_DPAD_RIGHT, true },

    { "ABS_X",       EV_ABS, ABS_X,       true },
    { "ABS_Y",       EV_ABS, ABS_Y,       true },
    { "ABS_Z",       EV_ABS, ABS_Z,       true },
    { "ABS_RX",      EV_ABS, ABS_RX,      true },
    { "ABS_RY",      EV_ABS, ABS_RY,      true },
    { "ABS_RZ",      EV_ABS, ABS_RZ,      true },
    { "ABS_THROTTLE", EV_ABS, ABS_THROTTLE, true },
    { "ABS_WHEEL",   EV_ABS, ABS_WHEEL,   true },
    { "ABS_GAS",     EV_ABS, ABS_GAS,     true },
    { "ABS_BRAKE",   EV_ABS, ABS_BRAKE,   true },
    { "ABS_HAT0X",   EV_ABS, ABS_HAT0X,   true },
    { "ABS_HAT0Y",   EV_ABS, ABS_HAT0Y,   true },
    { "ABS_HAT1X",   EV_ABS, ABS_HAT1X,   true },
    { "ABS_HAT1Y",   EV_ABS, ABS_HAT1Y,   true },
    { "ABS_HAT2X",   EV_ABS, ABS_HAT2X,   true },
    { "ABS_HAT2Y",   EV_ABS, ABS_HAT2Y,   true },
    { "ABS_HAT3X",   EV_ABS, ABS_HAT3X,   true },
    { "ABS_HAT3Y",   EV_ABS, ABS_HAT3Y,   true },
};

int mapping_lookup_code(const char *name, uint8_t *out_type, uint16_t *out_code)
{
    if (name == NULL || out_type == NULL || out_code == NULL) {
        return -1;
    }
    for (size_t i = 0; i < sizeof(evdev_names) / sizeof(evdev_names[0]); i++) {
        if (util_str_ieq(name, evdev_names[i].name)) {
            *out_type = evdev_names[i].ev_type;
            *out_code = evdev_names[i].code;
            return 0;
        }
    }
    return -1;
}

const char *mapping_code_name(uint16_t ev_type, uint16_t code)
{
    for (size_t i = 0; i < sizeof(evdev_names) / sizeof(evdev_names[0]); i++) {
        if (evdev_names[i].canonical && evdev_names[i].ev_type == ev_type &&
            evdev_names[i].code == code) {
            return evdev_names[i].name;
        }
    }
    return NULL;
}

/* --- built-in generic profile ----------------------------------------------
 * Built at first use? No: kept fully static. The digital trigger rows
 * target MAP_LT/MAP_RT with EV_KEY sources. */
static const struct mapping_entry generic_full_entries[] = {
    BTN_ROW(BTN_SOUTH,   VPAD_BTN_SOUTH),
    BTN_ROW(BTN_EAST,    VPAD_BTN_EAST),
    BTN_ROW(BTN_NORTH,   VPAD_BTN_NORTH),
    BTN_ROW(BTN_WEST,    VPAD_BTN_WEST),
    BTN_ROW(BTN_TL,      VPAD_BTN_TL),
    BTN_ROW(BTN_TR,      VPAD_BTN_TR),
    BTN_ROW(BTN_SELECT,  VPAD_BTN_SELECT),
    BTN_ROW(BTN_START,   VPAD_BTN_START),
    BTN_ROW(BTN_MODE,    VPAD_BTN_MODE),
    BTN_ROW(BTN_THUMBL,  VPAD_BTN_THUMBL),
    BTN_ROW(BTN_THUMBR,  VPAD_BTN_THUMBR),

    ABS_ROW(ABS_X,     MAP_LX),
    ABS_ROW(ABS_Y,     MAP_LY),
    ABS_ROW(ABS_RX,    MAP_RX),
    ABS_ROW(ABS_RY,    MAP_RY),
    ABS_ROW(ABS_Z,     MAP_LT),
    ABS_ROW(ABS_RZ,    MAP_RT),
    ABS_ROW(ABS_HAT0X, MAP_HAT_X),
    ABS_ROW(ABS_HAT0Y, MAP_HAT_Y),

    KEY_HAT_ROW(BTN_DPAD_UP,    MAP_HAT_Y, -1),
    KEY_HAT_ROW(BTN_DPAD_DOWN,  MAP_HAT_Y, 1),
    KEY_HAT_ROW(BTN_DPAD_LEFT,  MAP_HAT_X, -1),
    KEY_HAT_ROW(BTN_DPAD_RIGHT, MAP_HAT_X, 1),

    /* Digital triggers: EV_KEY rows aimed at the analog trigger targets;
     * pressed -> 255, released -> 0 (docs/ARCHITECTURE.md §4.3). */
    { EV_KEY, (uint16_t)BTN_TL2, 0u, 0, MAP_LT },
    { EV_KEY, (uint16_t)BTN_TR2, 0u, 0, MAP_RT },
};

static const struct mapping_profile generic_profile = {
    .name = VPAD_PROFILE_BUILTIN_GENERIC,
    .entries = generic_full_entries,
    .n_entries = sizeof(generic_full_entries) / sizeof(generic_full_entries[0]),
    .axis = { AXIS_DEFAULTS, AXIS_DEFAULTS, AXIS_DEFAULTS, AXIS_DEFAULTS },
    .trigger = { TRIGGER_DEFAULTS, TRIGGER_DEFAULTS },
};

const struct mapping_profile *mapping_generic_profile(void)
{
    return &generic_profile;
}

/* --- config profile loading ------------------------------------------------ */

int mapping_profile_load(struct mapping_profile *out,
                         const struct vpad_config *cfg, const char *name)
{
    if (out == NULL || cfg == NULL || name == NULL || name[0] == '\0') {
        return -EINVAL;
    }

    int idx = config_find_profile(cfg, name);
    if (idx >= 0) {
        const struct vpad_profile_config *pc = &cfg->profile[idx];
        memset(out, 0, sizeof(*out));
        snprintf(out->name, sizeof(out->name), "%s", pc->name);

        size_t n = 0u;
        for (uint8_t c = 0; c < VCTRL_COUNT; c++) {
            for (uint8_t s = 0; s < pc->n_sources[c]; s++) {
                const struct vpad_map_source *ms = &pc->sources[c][s];
                struct mapping_entry *e = &out->storage[n++];
                e->ev_type = ms->ev_type;
                e->code = ms->code;
                e->button_bit = control_targets[c].button_bit;
                e->polarity = ms->polarity;
                e->target = control_targets[c].target;
            }
        }
        out->entries = out->storage;
        out->n_entries = n;

        for (int a = 0; a < 4; a++) {
            out->axis[a].invert = pc->axis[a].invert;
            out->axis[a].src_min = pc->axis[a].src_min;
            out->axis[a].src_max = pc->axis[a].src_max;
            out->axis[a].deadzone = pc->axis[a].deadzone;
        }
        for (int t = 0; t < 2; t++) {
            out->trigger[t].src_min = pc->trigger[t].src_min;
            out->trigger[t].src_max = pc->trigger[t].src_max;
        }
        return 0;
    }

    if (strcmp(name, VPAD_PROFILE_BUILTIN_DEFAULT) == 0) {
        *out = default_profile;
        return 0;
    }
    if (strcmp(name, VPAD_PROFILE_BUILTIN_GENERIC) == 0) {
        *out = generic_profile;
        return 0;
    }
    return -ENOENT;
}

const struct mapping_profile *mapping_select_profile(
    struct mapping_profile *scratch, const struct vpad_config *cfg,
    const char *slot_ref, const struct vpad_device_info *dev,
    const char **out_reason)
{
    if (scratch == NULL || cfg == NULL || slot_ref == NULL || dev == NULL) {
        return NULL;
    }

    /* 1. Per-unit override: a matching [device "..."] section with
     *    `profile =` wins over everything else. */
    const struct vpad_device_config *dsec = config_match_device(cfg, dev);
    if (dsec != NULL && dsec->profile[0] != '\0') {
        if (mapping_profile_load(scratch, cfg, dsec->profile) == 0) {
            if (out_reason != NULL) {
                *out_reason = "device section override";
            }
            return scratch;
        }
        log_warn("device key '%s' names profile '%s' which cannot be "
                 "loaded; falling back to the slot profile", dsec->key,
                 dsec->profile);
    }

    /* 2. auto: first declared profile whose match hits, else generic. */
    if (strcmp(slot_ref, "auto") == 0) {
        for (uint32_t i = 0; i < cfg->n_profiles; i++) {
            const struct vpad_profile_config *pc = &cfg->profile[i];
            for (uint8_t m = 0; m < pc->n_match; m++) {
                if (!identity_matches(&pc->match[m], dev)) {
                    continue;
                }
                if (mapping_profile_load(scratch, cfg, pc->name) == 0) {
                    if (out_reason != NULL) {
                        *out_reason = "profile match";
                    }
                    return scratch;
                }
                log_warn("profile '%s' matched but cannot be loaded",
                         pc->name);
            }
        }
        if (out_reason != NULL) {
            *out_reason = "no configured profile matched; built-in "
                          "'generic' fallback";
        }
        return mapping_generic_profile();
    }

    /* 3. explicit slot profile reference. */
    if (mapping_profile_load(scratch, cfg, slot_ref) == 0) {
        if (out_reason != NULL) {
            *out_reason = "explicit slot profile";
        }
        return scratch;
    }
    log_warn("slot profile '%s' cannot be loaded; using the built-in "
             "'generic' profile", slot_ref);
    if (out_reason != NULL) {
        *out_reason = "slot profile failed to load; built-in 'generic' "
                      "fallback";
    }
    return mapping_generic_profile();
}

/* --- applying events -------------------------------------------------------- */

static int16_t clamp16(int32_t v)
{
    if (v < -32768) {
        return -32768;
    }
    if (v > 32767) {
        return 32767;
    }
    return (int16_t)v;
}

static uint8_t clamp_u8(int32_t v)
{
    if (v < 0) {
        return 0u;
    }
    if (v > 255) {
        return 255u;
    }
    return (uint8_t)v;
}

static int8_t clamp_hat(int32_t v)
{
    if (v < -1) {
        return -1;
    }
    if (v > 1) {
        return 1;
    }
    return (int8_t)v;
}

/* Stick scaling: clamp to [src_min, src_max], rescale linearly to
 * -32768..32767, invert (clamped), then apply the normalized-unit
 * deadzone. int64 intermediates avoid overflow for extreme ranges. */
static int16_t scale_axis(int32_t value, const struct mapping_axis_opts *opt)
{
    int64_t lo = opt->src_min;
    int64_t hi = opt->src_max;
    if (hi <= lo) {
        return clamp16(value);            /* defensive: config validates */
    }
    int64_t v = value;
    if (v < lo) {
        v = lo;
    }
    if (v > hi) {
        v = hi;
    }
    int64_t out = (v - lo) * 65535 / (hi - lo) - 32768;
    if (opt->invert) {
        out = -out;
    }
    if (out < -32768) {
        out = -32768;
    }
    if (out > 32767) {
        out = 32767;
    }
    int64_t dz = opt->deadzone;
    if (dz > 0 && out >= -dz && out <= dz) {
        out = 0;
    }
    return (int16_t)out;
}

/* Trigger scaling: clamp to [src_min, src_max], rescale to 0..255. */
static uint8_t scale_trigger(int32_t value, const struct mapping_trigger_opts *opt)
{
    int64_t lo = opt->src_min;
    int64_t hi = opt->src_max;
    if (hi <= lo) {
        return clamp_u8(value);           /* defensive: config validates */
    }
    int64_t v = value;
    if (v < lo) {
        v = lo;
    }
    if (v > hi) {
        v = hi;
    }
    return clamp_u8((int32_t)((v - lo) * 255 / (hi - lo)));
}

static bool hat_pressed(int8_t polarity, int32_t value)
{
    return (value > 0 && polarity > 0) || (value < 0 && polarity < 0);
}

/* Linear scan: the tables are small (tens to ~180 rows) so this stays
 * cheap and heap-free in the event hot path. */
int mapping_apply(const struct mapping_profile *profile, uint16_t ev_type,
                  uint16_t code, int32_t value, struct gamepad_state *out)
{
    if (profile == NULL || profile->entries == NULL || out == NULL) {
        return -EINVAL;
    }

    bool matched = false;
    for (size_t i = 0; i < profile->n_entries; i++) {
        const struct mapping_entry *e = &profile->entries[i];
        if (e->ev_type != ev_type || e->code != code) {
            continue;
        }
        matched = true;

        switch (e->target) {
        case MAP_BUTTON:
            if (e->button_bit >= VPAD_BTN_COUNT) {
                log_error("mapping '%s': entry for type=%u code=%u has invalid "
                          "button bit %u", profile->name, (unsigned)ev_type,
                          (unsigned)code, (unsigned)e->button_bit);
                return -EINVAL;
            }
            {
                bool pressed = (ev_type == EV_ABS)
                                   ? hat_pressed(e->polarity, value)
                                   : (value != 0);
                if (pressed) {
                    out->buttons |= (uint32_t)1u << e->button_bit;
                } else {
                    out->buttons &= ~((uint32_t)1u << e->button_bit);
                }
            }
            break;
        case MAP_LX:
            out->lx = scale_axis(value, &profile->axis[0]);
            break;
        case MAP_LY:
            out->ly = scale_axis(value, &profile->axis[1]);
            break;
        case MAP_RX:
            out->rx = scale_axis(value, &profile->axis[2]);
            break;
        case MAP_RY:
            out->ry = scale_axis(value, &profile->axis[3]);
            break;
        case MAP_LT:
            out->lt = (ev_type == EV_KEY)
                          ? (uint8_t)((value != 0) ? 255u : 0u)
                          : scale_trigger(value, &profile->trigger[0]);
            break;
        case MAP_RT:
            out->rt = (ev_type == EV_KEY)
                          ? (uint8_t)((value != 0) ? 255u : 0u)
                          : scale_trigger(value, &profile->trigger[1]);
            break;
        case MAP_HAT_X:
        case MAP_HAT_Y: {
            int8_t *axis = (e->target == MAP_HAT_X) ? &out->hat_x : &out->hat_y;
            if (e->polarity == 0) {
                *axis = clamp_hat(value);
                break;
            }
            /* Polarity rows: an EV_ABS axis is pressed when its sign
             * matches the polarity; an EV_KEY button is pressed whenever
             * the value is nonzero (the polarity names the hat direction
             * the button contributes). */
            bool pressed = (ev_type == EV_ABS)
                               ? hat_pressed(e->polarity, value)
                               : (value != 0);
            if (pressed) {
                *axis = e->polarity;
            } else if (*axis == e->polarity) {
                *axis = 0;               /* release of this direction only */
            }
            break;
        }
        case MAP_NONE:
        default:
            break;
        }
    }

    if (!matched) {
        log_trace("mapping '%s': ignoring unmapped event type=%u code=%u "
                  "value=%d", profile->name, (unsigned)ev_type,
                  (unsigned)code, (int)value);
    }
    return 0;
}
