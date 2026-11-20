/* ff.h - force feedback translation. Public interface only.
 * Skeleton: implemented in M4. */
#ifndef VPAD_FF_H
#define VPAD_FF_H

#include "source.h"

#include <stdbool.h>
#include <stdint.h>

/* Translated rumble request destined for the bound physical source. */
struct ff_request {
    uint32_t effect_id;
    uint16_t strong;                   /* 0..0xffff */
    uint16_t weak;                     /* 0..0xffff */
    bool stop;                         /* true to erase/stop the effect */
};

/* Translates and applies one FF request on a source (M4). */
int ff_translate(struct ff_request *req, struct source *src);

#endif /* VPAD_FF_H */
