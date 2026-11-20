/* ff.h - force feedback bridge (docs/ARCHITECTURE.md §5.5).
 *
 * The bridge owns the per-slot effect table that maps the virtual pad's
 * kernel-reserved effect ids to the physical source's effect ids, and
 * performs the fallback translation when the physical device cannot
 * represent an uploaded effect. Fixed-size state: no heap allocation in
 * the event hot path. */
#ifndef VPAD_FF_H
#define VPAD_FF_H

#include "physical/source.h"

#include <stdbool.h>
#include <stdint.h>

/* Must match the pad's ff_effects_max advertised through UI_DEV_SETUP
 * (sink_uinput.c) and stays below the kernel's FF_MAX_EFFECTS. */
#define VPAD_FF_EFFECTS_MAX 16u

/* One tracked effect slot, indexed by the vpad-side (kernel-reserved)
 * effect id. */
struct ff_effect_slot {
    bool used;
    uint16_t type;                     /* FF_* type accepted on the pad side */
    int16_t phys_id;                   /* physical effect id, -1 = none */
};

struct ff_bridge {
    struct source *src;                /* bound physical source, NULL = free */
    struct ff_effect_slot effects[VPAD_FF_EFFECTS_MAX];
    uint32_t n_effects;                /* pad-side effects currently held */
    uint32_t n_degraded;               /* accepted without a physical effect */
};

/* Clears the table and (for attach) binds the physical source. detach
 * erases every mapped physical effect through the source ops first, so a
 * source never keeps effects owned by a released binding. */
void ff_bridge_init(struct ff_bridge *b);
void ff_bridge_attach(struct ff_bridge *b, struct source *src);
void ff_bridge_detach(struct ff_bridge *b);

/* Pure translation (no I/O): builds the physical effect representation of
 * an uploaded effect given the source FF capabilities.
 * Returns 0 with *out filled (caller assigns its own effect id), or 1
 * when no physical representation exists and the effect must be accepted
 * on the pad side but dropped (docs/ARCHITECTURE.md §5.5 fallback rules).
 * -EINVAL for NULL arguments. */
int ff_translate_effect(const struct ff_effect *in,
                        const struct source_ff_caps *caps,
                        struct ff_effect *out);

/* Handles one UI_FF_UPLOAD for an effect whose id was already reserved by
 * the kernel on the virtual pad (0..VPAD_FF_EFFECTS_MAX-1). Always
 * acknowledges success (0) so the uploading application is released:
 * degraded effects are held without a physical counterpart. -EINVAL for
 * a malformed id or arguments only. */
int ff_handle_upload(struct ff_bridge *b, const struct ff_effect *effect);

/* Handles one UI_FF_ERASE for a pad-side effect id. An unknown id is a
 * no-op success (there is nothing of ours to remove). -EINVAL for
 * out-of-range ids. */
int ff_handle_erase(struct ff_bridge *b, uint32_t effect_id);

/* Forwards a play (on = true) or stop of a pad-side effect to the
 * physical one. -ENOENT for unknown ids; 0 when the effect is degraded
 * (nothing physical to drive). */
int ff_handle_play(struct ff_bridge *b, uint32_t effect_id, bool on);

#endif /* VPAD_FF_H */
