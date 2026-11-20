/* mapping.c - physical-to-virtual mapping.
 *
 * M2: the built-in default profile (identity mapping for Xbox-like evdev
 * sources) with a data-driven table. `[profile:...]` config loading and
 * per-axis scaling options arrive in M3; until then the default profile
 * assumes the standard Xbox ranges and clamps out-of-range values.
 */
#include "mapping.h"
#include "log.h"

#include <errno.h>
#include <string.h>

#include <linux/input.h>

/* Table-row helpers keep the table readable and data-driven. */
#define BTN_ROW(btn_code, bit) \
    { EV_KEY, (uint16_t)(btn_code), (uint8_t)(bit), MAP_BUTTON }
#define ABS_ROW(abs_code, tgt) \
    { EV_ABS, (uint16_t)(abs_code), 0u, (tgt) }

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
    .name = "default",
    .entries = default_entries,
    .n_entries = sizeof(default_entries) / sizeof(default_entries[0]),
};

const struct mapping_profile *mapping_default_profile(void)
{
    return &default_profile;
}

int mapping_profile_load(struct mapping_profile *out, const char *name)
{
    (void)out;
    (void)name;
    /* [profile:...] bodies are applied in M3. */
    return -ENOSYS;
}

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

/* Linear scan: the tables are small (tens of rows) so this stays cheap
 * and heap-free in the event hot path. */
static const struct mapping_entry *find_entry(const struct mapping_profile *p,
                                              uint16_t ev_type,
                                              uint16_t code)
{
    for (size_t i = 0; i < p->n_entries; i++) {
        const struct mapping_entry *e = &p->entries[i];
        if (e->ev_type == ev_type && e->code == code) {
            return e;
        }
    }
    return NULL;
}

int mapping_apply(const struct mapping_profile *profile, uint16_t ev_type,
                  uint16_t code, int32_t value, struct gamepad_state *out)
{
    if (profile == NULL || profile->entries == NULL || out == NULL) {
        return -EINVAL;
    }

    const struct mapping_entry *e = find_entry(profile, ev_type, code);
    if (e == NULL) {
        log_trace("mapping '%s': ignoring unmapped event type=%u code=%u "
                  "value=%d", profile->name, (unsigned)ev_type,
                  (unsigned)code, (int)value);
        return 0;
    }

    switch (e->target) {
    case MAP_BUTTON:
        if (e->button_bit >= VPAD_BTN_COUNT) {
            log_error("mapping '%s': entry for type=%u code=%u has invalid "
                      "button bit %u", profile->name, (unsigned)ev_type,
                      (unsigned)code, (unsigned)e->button_bit);
            return -EINVAL;
        }
        if (value != 0) {
            out->buttons |= (uint32_t)1u << e->button_bit;
        } else {
            out->buttons &= ~((uint32_t)1u << e->button_bit);
        }
        break;
    case MAP_LX:    out->lx = clamp16(value);     break;
    case MAP_LY:    out->ly = clamp16(value);     break;
    case MAP_RX:    out->rx = clamp16(value);     break;
    case MAP_RY:    out->ry = clamp16(value);     break;
    case MAP_LT:    out->lt = clamp_u8(value);    break;
    case MAP_RT:    out->rt = clamp_u8(value);    break;
    case MAP_HAT_X: out->hat_x = clamp_hat(value); break;
    case MAP_HAT_Y: out->hat_y = clamp_hat(value); break;
    case MAP_NONE:
    default:
        break;
    }
    return 0;
}
