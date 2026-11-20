/* mapping.c - mapping profiles (skeleton, M3). */
#include "mapping.h"
#include "source.h"

#include <errno.h>

int mapping_profile_load(struct mapping_profile *out, const char *name)
{
    (void)out;
    (void)name;
    /* Implemented in M3. */
    return -ENOSYS;
}

int mapping_apply(const struct mapping_profile *profile, uint16_t code,
                  int32_t value, struct gamepad_state *out)
{
    (void)profile;
    (void)code;
    (void)value;
    (void)out;
    return -ENOSYS;
}
