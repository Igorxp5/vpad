/* ff.c - force feedback bridge (docs/ARCHITECTURE.md §5.5).
 *
 * Kernel-side facts this relies on are recorded in docs/RESEARCH.md §9:
 * the uinput device reserves the pad-side effect id before the upload
 * reaches us (0..ff_effects_max-1), and the kernel rejects uploads of
 * effect types the pad does not advertise (-EINVAL), so the types seen
 * here are exactly the pad's advertised FF bits (FF_RUMBLE,
 * FF_CONSTANT).
 *
 * Fixed-size state, no heap allocation in the event hot path (AGENTS.md).
 */
#include "virtual/ff.h"
#include "core/log.h"

#include <errno.h>
#include <string.h>

#define FF_PHYS_DEFAULT_PERIOD_MS 20u   /* rumble -> sine fallback period */

/* Largest magnitude on the constant/periodic (0x7fff) scale. */
#define FF_FORCE_SCALE 0x7fff

void ff_bridge_init(struct ff_bridge *b)
{
    if (b == NULL) {
        return;
    }
    memset(b, 0, sizeof(*b));
    for (size_t i = 0; i < VPAD_FF_EFFECTS_MAX; i++) {
        b->effects[i].phys_id = -1;
    }
}

/* Erases every mapped physical effect and clears the table. The source
 * (when still open) must be able to service the erase calls. */
static void ff_bridge_clear(struct ff_bridge *b)
{
    for (size_t i = 0; i < VPAD_FF_EFFECTS_MAX; i++) {
        struct ff_effect_slot *slot = &b->effects[i];
        if (!slot->used) {
            continue;
        }
        if (slot->phys_id >= 0 && b->src != NULL) {
            int rc = source_ff_erase(b->src, slot->phys_id);
            if (rc != 0 && rc != -ENOTSUP) {
                log_warn("erasing physical FF effect %d (pad id %zu) on "
                         "source '%s' failed: %s", (int)slot->phys_id, i,
                         b->src->name, strerror(-rc));
            }
        }
        slot->used = false;
        slot->type = 0u;
        slot->phys_id = -1;
    }
    b->n_effects = 0u;
}

void ff_bridge_attach(struct ff_bridge *b, struct source *src)
{
    if (b == NULL) {
        return;
    }
    ff_bridge_clear(b);                  /* defensive: table must start empty */
    b->src = src;
}

void ff_bridge_detach(struct ff_bridge *b)
{
    if (b == NULL) {
        return;
    }
    ff_bridge_clear(b);
    b->src = NULL;
}

/* Peak magnitude on the 0x7fff scale, including the envelope levels. */
static int force_peak(int base, const struct ff_envelope *env)
{
    int peak = (base < 0) ? -base : base;
    if (env != NULL) {
        if ((int)env->attack_level > peak) {
            peak = (int)env->attack_level;
        }
        if ((int)env->fade_level > peak) {
            peak = (int)env->fade_level;
        }
    }
    return peak;
}

/* Scales a 0x7fff-scale magnitude to the 0xffff rumble scale. */
static uint16_t force_to_rumble(int peak)
{
    if (peak <= 0) {
        return 0u;
    }
    long scaled = (long)peak * 0xffff / FF_FORCE_SCALE;
    return (uint16_t)((scaled > 0xffff) ? 0xffff : scaled);
}

/* Scales a rumble-scale magnitude down to the 0x7fff force scale. */
static uint16_t rumble_to_force(uint16_t magnitude)
{
    return (uint16_t)((long)magnitude * FF_FORCE_SCALE / 0xffff);
}

static int fill_rumble(struct ff_effect *out, uint16_t strong, uint16_t weak)
{
    out->type = FF_RUMBLE;
    out->u.rumble.strong_magnitude = strong;
    out->u.rumble.weak_magnitude = weak;
    return 0;
}

static int fill_constant(struct ff_effect *out, int level)
{
    if (level > FF_FORCE_SCALE) {
        level = FF_FORCE_SCALE;
    }
    if (level < -FF_FORCE_SCALE) {
        level = -FF_FORCE_SCALE;
    }
    out->type = FF_CONSTANT;
    out->u.constant.level = (int16_t)level;
    return 0;
}

static int fill_sine(struct ff_effect *out, int magnitude, unsigned int period)
{
    if (magnitude > FF_FORCE_SCALE) {
        magnitude = FF_FORCE_SCALE;
    }
    if (magnitude < -FF_FORCE_SCALE) {
        magnitude = -FF_FORCE_SCALE;
    }
    out->type = FF_PERIODIC;
    out->u.periodic.waveform = FF_SINE;
    out->u.periodic.period = (uint16_t)((period == 0u) ? FF_PHYS_DEFAULT_PERIOD_MS
                                                       : period);
    out->u.periodic.magnitude = (int16_t)magnitude;
    return 0;
}

/* Peak magnitude of an effect on the 0x7fff scale, or -1 for effect types
 * without a single meaningful magnitude (condition effects). */
static int effect_peak(const struct ff_effect *in)
{
    switch (in->type) {
    case FF_CONSTANT:
        return force_peak((int)in->u.constant.level, &in->u.constant.envelope);
    case FF_RAMP:
        return force_peak((int)in->u.ramp.start_level, &in->u.ramp.envelope);
    case FF_PERIODIC:
        return force_peak((int)in->u.periodic.magnitude,
                          &in->u.periodic.envelope);
    default:
        return -1;
    }
}

int ff_translate_effect(const struct ff_effect *in,
                        const struct source_ff_caps *caps,
                        struct ff_effect *out)
{
    if (in == NULL || caps == NULL || out == NULL) {
        return -EINVAL;
    }

    memset(out, 0, sizeof(*out));
    out->id = -1;                       /* the physical backend assigns one */
    out->direction = in->direction;
    out->trigger = in->trigger;         /* kernel-side triggers stay faithful */
    out->replay = in->replay;           /* preserve start/stop timing */

    /* Rule 1: FF_RUMBLE is what SDL-style consumers upload directly to
     * the virtual pad (the pad advertises FF_RUMBLE and FF_CONSTANT;
     * the kernel does no constant->rumble conversion, RESEARCH §9).
     * Pass it through when the device supports it. */
    if (in->type == FF_RUMBLE && caps->has_ff && caps->has_rumble) {
        return fill_rumble(out, in->u.rumble.strong_magnitude,
                           in->u.rumble.weak_magnitude);
    }

    int peak = effect_peak(in);

    /* Rule 2: any effect with a magnitude degrades to FF_RUMBLE when the
     * physical device supports it (the common xpad-style case). */
    if (peak >= 0 && caps->has_ff && caps->has_rumble) {
        uint16_t mag = force_to_rumble(peak);
        return fill_rumble(out, mag, mag);
    }

    /* Rule 3: a native representation on the physical device. */
    if (in->type == FF_CONSTANT && caps->has_ff && caps->has_constant) {
        return fill_constant(out, (int)in->u.constant.level);
    }
    if (in->type == FF_PERIODIC && caps->has_ff && caps->has_sine &&
        in->u.periodic.waveform == FF_SINE) {
        return fill_sine(out, (int)in->u.periodic.magnitude,
                         (unsigned int)in->u.periodic.period);
    }

    /* Rule 4: fall back to constant, then sine, for magnitude-carrying
     * effects on devices without FF_RUMBLE. */
    if (peak >= 0 && caps->has_ff && caps->has_constant) {
        return fill_constant(out, (in->type == FF_CONSTANT)
                                      ? (int)in->u.constant.level
                                      : peak);
    }
    if (peak >= 0 && caps->has_ff && caps->has_sine) {
        unsigned int period = (in->type == FF_PERIODIC)
                                  ? (unsigned int)in->u.periodic.period
                                  : FF_PHYS_DEFAULT_PERIOD_MS;
        return fill_sine(out, peak, period);
    }

    /* Rule 5: no rumble support: a FF_RUMBLE request (which has no
     * 0x7fff-scale magnitude) still maps to constant/sine when the
     * device has those. */
    if (in->type == FF_RUMBLE && caps->has_ff) {
        uint16_t strongest = (in->u.rumble.strong_magnitude >
                              in->u.rumble.weak_magnitude)
                                 ? in->u.rumble.strong_magnitude
                                 : in->u.rumble.weak_magnitude;
        if (caps->has_constant) {
            return fill_constant(out, (int)rumble_to_force(strongest));
        }
        if (caps->has_sine) {
            return fill_sine(out, (int)rumble_to_force(strongest),
                             FF_PHYS_DEFAULT_PERIOD_MS);
        }
    }

    /* Rule 6: nothing can represent it (condition effects, FF_HAPTIC,
     * custom waveforms, or a device with no usable FF bits). The caller
     * accepts and discards it so the uploading application is released. */
    return 1;
}

int ff_handle_upload(struct ff_bridge *b, const struct ff_effect *effect)
{
    if (b == NULL || effect == NULL) {
        return -EINVAL;
    }
    long id = (long)effect->id;
    if (id < 0 || id >= (long)VPAD_FF_EFFECTS_MAX) {
        log_error("ff: uploaded effect id %ld is outside the pad's "
                  "ff_effects_max (%u)", id, VPAD_FF_EFFECTS_MAX);
        return -EINVAL;
    }

    struct ff_effect_slot *slot = &b->effects[(size_t)id];
    if (slot->used && slot->phys_id >= 0 && b->src != NULL) {
        /* Same pad-side id re-uploaded without an erase: replace the
         * physical effect first so the source does not leak it. */
        int rc = source_ff_erase(b->src, slot->phys_id);
        if (rc != 0 && rc != -ENOTSUP) {
            log_warn("ff: replacing effect %ld: erasing physical effect %d "
                     "on source '%s' failed: %s", id, (int)slot->phys_id,
                     b->src->name, strerror(-rc));
        }
    } else if (!slot->used) {
        b->n_effects++;
    }

    slot->used = true;
    slot->type = effect->type;
    slot->phys_id = -1;

    if (b->src == NULL) {
        /* No bound source: acknowledge and discard safely. The pad-side
         * effect still exists for the kernel, so plays and erases stay
         * consistent until a source is bound. */
        log_debug("ff: no source bound: accepted effect %ld (type 0x%02x) "
                  "without a physical counterpart", id,
                  (unsigned)effect->type);
        b->n_degraded++;
        return 0;
    }

    struct ff_effect phys;
    int rc = ff_translate_effect(effect, &b->src->ff, &phys);
    if (rc == 1) {
        log_debug("ff: source '%s' cannot represent effect %ld (type "
                  "0x%02x): accepted and discarded", b->src->name, id,
                  (unsigned)effect->type);
        b->n_degraded++;
        return 0;
    }
    if (rc != 0) {
        return rc;
    }

    int16_t phys_id = -1;
    rc = source_ff_upload(b->src, &phys, &phys_id);
    if (rc != 0) {
        log_warn("ff: uploading %s effect to source '%s' failed: %s "
                 "(accepted on the pad side without a physical effect)",
                 (phys.type == FF_RUMBLE) ? "rumble" : "force",
                 b->src->name, strerror(-rc));
        b->n_degraded++;
        return 0;
    }
    slot->phys_id = phys_id;
    log_debug("ff: effect %ld (type 0x%02x) mapped to physical id %d on "
              "source '%s'", id, (unsigned)effect->type, (int)phys_id,
              b->src->name);
    return 0;
}

int ff_handle_erase(struct ff_bridge *b, uint32_t effect_id)
{
    if (b == NULL) {
        return -EINVAL;
    }
    if (effect_id >= VPAD_FF_EFFECTS_MAX) {
        return -EINVAL;
    }
    struct ff_effect_slot *slot = &b->effects[effect_id];
    if (!slot->used) {
        return 0;                        /* nothing of ours to remove */
    }
    if (slot->phys_id >= 0 && b->src != NULL) {
        int rc = source_ff_erase(b->src, slot->phys_id);
        if (rc != 0 && rc != -ENOTSUP) {
            log_warn("ff: erasing physical effect %d (pad id %u) on source "
                     "'%s' failed: %s", (int)slot->phys_id, effect_id,
                     b->src->name, strerror(-rc));
        }
    }
    slot->used = false;
    slot->type = 0u;
    slot->phys_id = -1;
    if (b->n_effects > 0u) {
        b->n_effects--;
    }
    return 0;
}

int ff_handle_play(struct ff_bridge *b, uint32_t effect_id, bool on)
{
    if (b == NULL) {
        return -EINVAL;
    }
    if (effect_id >= VPAD_FF_EFFECTS_MAX) {
        return -ENOENT;
    }
    const struct ff_effect_slot *slot = &b->effects[effect_id];
    if (!slot->used) {
        return -ENOENT;
    }
    if (slot->phys_id < 0 || b->src == NULL) {
        return 0;                        /* degraded effect: nothing to drive */
    }
    return source_ff_play(b->src, slot->phys_id, on);
}
