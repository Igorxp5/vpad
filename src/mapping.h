/* mapping.h - physical-to-virtual control mapping. Public interface only.
 * Skeleton: profile bodies are applied in M3; functions return -ENOSYS. */
#ifndef VPAD_MAPPING_H
#define VPAD_MAPPING_H

#include "config.h"
#include "source.h"

#include <stdint.h>

/* A parsed [profile:...] body. M3 fills the table; M0 records the name. */
struct mapping_profile {
    char name[VPAD_NAME_MAX];
};

/* Loads a declared profile for use by the forwarder (M3). */
int mapping_profile_load(struct mapping_profile *out, const char *name);

/* Applies one decoded evdev event (event code/value) to the normalized
 * state through the profile (M3). */
int mapping_apply(const struct mapping_profile *profile, uint16_t code,
                  int32_t value, struct gamepad_state *out);

#endif /* VPAD_MAPPING_H */
