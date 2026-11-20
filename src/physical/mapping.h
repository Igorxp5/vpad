/* mapping.h - physical-to-virtual control mapping. Public interface only.
 *
 * Provides the built-in default profile (identity mapping for
 * Xbox-like evdev sources), config-loaded [profile:...] tables,
 * the built-in generic fallback, symbolic evdev name lookup, hat polarity,
 * digital trigger targets, per-axis/per-trigger scaling options and
 * profile auto-selection by identity match (docs/ARCHITECTURE.md §8.6).
 *
 * All profile tables are fully pre-parsed at config load time; applying
 * events never allocates and never touches strings. */
#ifndef VPAD_MAPPING_H
#define VPAD_MAPPING_H

#include "config/config.h"
#include "virtual/identity.h"
#include "physical/source.h"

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
 * so the event type is part of the key. All entries whose key matches an
 * event are applied (a hat axis has one row per polarity). */
struct mapping_entry {
    uint8_t ev_type;               /* EV_KEY or EV_ABS */
    uint16_t code;                 /* evdev code (BTN_*, ABS_*) */
    uint8_t button_bit;            /* valid when target == MAP_BUTTON */
    int8_t polarity;               /* 0: raw value / button != 0;
                                    * ±1: pressed when sign(value) == polarity */
    enum mapping_target target;
};

/* Per-stick scaling, applied in this order (docs/ARCHITECTURE.md §4.3):
 * clamp to [src_min, src_max], linearly rescale to -32768..32767,
 * optional invert (clamped), then optional deadzone in normalized units
 * (|value| <= deadzone -> 0). */
struct mapping_axis_opts {
    bool invert;
    int32_t src_min;
    int32_t src_max;
    int32_t deadzone;
};

/* Per-analog-trigger scaling: clamp to [src_min, src_max], rescale
 * linearly to 0..255. EV_KEY sources act as digital triggers
 * (pressed -> 255, released -> 0). */
struct mapping_trigger_opts {
    int32_t src_min;
    int32_t src_max;
};

/* Maximum entries a config-loaded profile can hold: every virtual
 * control with the full per-control source list budget. */
#define VPAD_MAPPING_MAX_ENTRIES (VCTRL_COUNT * VPAD_MAX_PROFILE_SOURCES)

/* A mapping profile: a flat lookup table plus scaling options. The
 * built-in profiles point at static const tables; config-loaded profiles
 * use the caller-owned storage array, so a profile object is
 * self-contained and heap-free. */
struct mapping_profile {
    char name[VPAD_NAME_MAX];
    const struct mapping_entry *entries;
    size_t n_entries;
    struct mapping_axis_opts axis[4];     /* left_x, left_y, right_x, right_y */
    struct mapping_trigger_opts trigger[2]; /* lt, rt */
    struct mapping_entry storage[VPAD_MAPPING_MAX_ENTRIES];
};

/* The built-in default profile: identity mapping of standard Xbox-like
 * evdev codes (BTN_SOUTH..BTN_THUMBR, ABS_X/Y/RX/RY/Z/RZ/HAT0X/HAT0Y).
 * Always available without configuration; the returned pointer is valid
 * for the process lifetime. */
const struct mapping_profile *mapping_default_profile(void);

/* The built-in generic fallback profile: the Xbox-like table plus
 * BTN_DPAD_* digital d-pad and BTN_TL2/BTN_TR2 digital triggers. Used by
 * profile = auto when no configured profile's match hits
 * (docs/ARCHITECTURE.md §8.6). Returned pointer is valid for the process
 * lifetime. */
const struct mapping_profile *mapping_generic_profile(void);

/* Resolves a symbolic evdev name (case-insensitive, e.g. "BTN_A",
 * "abs_hat0y") to its event type and code. Returns 0 on success,
 * -1 for unknown names. */
int mapping_lookup_code(const char *name, uint8_t *out_type, uint16_t *out_code);

/* Reverse lookup for diagnostics ("BTN_SOUTH", "ABS_X"); NULL when the
 * (type, code) pair has no known symbolic name. Canonical names only. */
const char *mapping_code_name(uint16_t ev_type, uint16_t code);

/* Loads a profile for use by the forwarder: a declared
 * [profile:<name>] section from cfg, otherwise the built-in "default" /
 * "generic" profiles. The built-ins without a declared section are
 * copied into out. Returns 0, -EINVAL for invalid arguments or -ENOENT
 * when no such profile exists. */
int mapping_profile_load(struct mapping_profile *out,
                         const struct vpad_config *cfg, const char *name);

/* Full profile decision for one source (docs/ARCHITECTURE.md §8.6):
 *   1. a matching [device "..."] section with `profile =` wins;
 *   2. slot_ref = "auto": first declared profile whose `match` hits,
 *      else the built-in generic fallback (not an error);
 *   3. an explicit slot_ref names the profile.
 * scratch receives config-loaded tables; the returned pointer is either
 * scratch or a static built-in. out_reason (optional) describes the
 * decision for logs and `vpad discover`. */
const struct mapping_profile *mapping_select_profile(
    struct mapping_profile *scratch, const struct vpad_config *cfg,
    const char *slot_ref, const struct vpad_device_info *dev,
    const char **out_reason);

/* Applies one decoded evdev event (ev_type/code/value) to the normalized
 * state through the profile. Unknown (type, code) pairs are ignored with a
 * debug record and return 0. Out-of-range axis values are clamped to the
 * virtual capability ranges (docs/ARCHITECTURE.md §5.2) after the
 * profile's per-axis/per-trigger scaling. Returns 0 or a negative errno
 * (-EINVAL for an invalid profile). */
int mapping_apply(const struct mapping_profile *profile, uint16_t ev_type,
                  uint16_t code, int32_t value, struct gamepad_state *out);

#endif /* VPAD_MAPPING_H */
