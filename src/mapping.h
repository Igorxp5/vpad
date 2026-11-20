/* mapping.h - physical-to-virtual control mapping. Public interface only.
 *
 * M2 provides the built-in default profile: a data-driven identity mapping
 * from standard Xbox-like evdev codes to the normalized gamepad_state.
 * Loading `[profile:...]` bodies from the config file is M3 work; the
 * profile/table shape below is what M3 will fill in, so the forwarder does
 * not need rework. */
#ifndef VPAD_MAPPING_H
#define VPAD_MAPPING_H

#include "config.h"
#include "source.h"

#include <stddef.h>
#include <stdint.h>

/* Normalized virtual control a mapping entry targets. */
enum mapping_target {
    MAP_NONE = 0,
    MAP_BUTTON,                    /* buttons bit, see enum vpad_button_bit */
    MAP_LX,
    MAP_LY,
    MAP_RX,
    MAP_RY,
    MAP_LT,
    MAP_RT,
    MAP_HAT_X,
    MAP_HAT_Y,
};

/* One row of a data-driven mapping table (AGENTS.md: keep mapping tables
 * data-driven). Type + code is the lookup key; evdev code spaces overlap,
 * so the event type is part of the key. */
struct mapping_entry {
    uint8_t ev_type;               /* EV_KEY or EV_ABS */
    uint16_t code;                 /* evdev code (BTN_*, ABS_*) */
    uint8_t button_bit;            /* valid when target == MAP_BUTTON */
    enum mapping_target target;
};

/* A parsed mapping profile. M2 ships only the built-in default (name
 * "default"); M3 fills tables from [profile:...] sections. */
struct mapping_profile {
    char name[VPAD_NAME_MAX];
    const struct mapping_entry *entries;
    size_t n_entries;
};

/* The built-in default profile: identity mapping of standard Xbox-like
 * evdev codes (BTN_SOUTH..BTN_THUMBR, ABS_X/Y/RX/RY/Z/RZ/HAT0X/HAT0Y).
 * Always available without configuration; the returned pointer is valid
 * for the process lifetime. */
const struct mapping_profile *mapping_default_profile(void);

/* Loads a declared config profile for use by the forwarder (M3).
 * Returns 0 or a negative errno; -ENOSYS until then. */
int mapping_profile_load(struct mapping_profile *out, const char *name);

/* Applies one decoded evdev event (ev_type/code/value) to the normalized
 * state through the profile. Unknown (type, code) pairs are ignored with a
 * debug record and return 0. Out-of-range axis values are clamped to the
 * virtual capability ranges (docs/ARCHITECTURE.md §5.2). Returns 0 or a
 * negative errno (-EINVAL for an invalid profile). */
int mapping_apply(const struct mapping_profile *profile, uint16_t ev_type,
                  uint16_t code, int32_t value, struct gamepad_state *out);

#endif /* VPAD_MAPPING_H */
