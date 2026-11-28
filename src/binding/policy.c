/* policy.c - binding policies (docs/ARCHITECTURE.md §6).
 * first-free, sticky and fixed share one selection pipeline: an explicit
 * `slot =` pin from a matching [device "..."] section wins under every
 * policy (§6.2); unpinned sources follow the policy's own rule. */
#include "binding/policy.h"
#include "core/log.h"

#include <errno.h>
#include <string.h>

/* --- shared helpers --------------------------------------------------------- */

static bool slot_occupied(const struct slot_manager *sm, uint32_t index1)
{
    return sm->slots[index1 - 1u].bound != NULL;
}

/* Resolves the [device "..."] `slot =` pin for this unit.
 * Outputs: *out_pin = 1-based free pinned slot, 0 when not pinned.
 * Returns 0 or -EBUSY when the pinned slot is occupied by another
 * source (decision: warn and ignore the late arrival, §6.2). */
static int pinned_slot(const struct policy *pol, const struct policy_ctx *pctx,
                       uint32_t *out_pin)
{
    *out_pin = 0u;
    if (pol->cfg == NULL || pctx == NULL || pctx->info == NULL) {
        return 0;
    }
    const struct vpad_device_config *dev =
        config_match_device(pol->cfg, pctx->info);
    if (dev == NULL || dev->slot == 0u || dev->slot > pol->cfg->slots) {
        return 0;                          /* no pin (out-of-range warned at init) */
    }
    if (slot_occupied(pol->slots, dev->slot)) {
        return -EBUSY;
    }
    *out_pin = dev->slot;
    return 0;
}

/* Lowest free slot as a 0-based index, or -ENOSPC. */
static int select_first_free(const struct policy *pol)
{
    uint32_t index = 0u;
    int rc = slot_first_free(pol->slots, &index);
    if (rc != 0) {
        return rc;                          /* -ENOSPC */
    }
    return (int)index - 1;                  /* 0-based for policy callers */
}

/* Pin-aware selection shared by all policies: pinned slot wins, else the
 * policy's own rule for unpinned sources. */
static int select_pinned_or(const struct policy *pol,
                            const struct policy_ctx *pctx,
                            int (*unpinned)(const struct policy *,
                                            const struct policy_ctx *))
{
    uint32_t pin = 0u;
    int rc = pinned_slot(pol, pctx, &pin);
    if (rc != 0) {
        return rc;                          /* -EBUSY */
    }
    if (pin != 0u) {
        return (int)pin - 1;
    }
    return unpinned(pol, pctx);
}

/* --- sticky memory ---------------------------------------------------------- */

/* Entry for this key, or NULL. Empty keys never match. */
static const struct sticky_entry *sticky_find(const struct policy *pol,
                                              const char *key)
{
    if (key == NULL || key[0] == '\0') {
        return NULL;
    }
    for (uint32_t i = 0; i < pol->n_sticky; i++) {
        if (strcmp(pol->sticky[i].key, key) == 0) {
            return &pol->sticky[i];
        }
    }
    return NULL;
}

/* Records/updates key -> slot (1-based) with LRU eviction. */
static void sticky_remember(struct policy *pol, const char *key,
                            uint32_t slot1)
{
    if (key == NULL || key[0] == '\0') {
        return;                              /* nothing to remember */
    }
    struct sticky_entry *e = (struct sticky_entry *)sticky_find(pol, key);
    if (e == NULL) {
        if (pol->n_sticky < VPAD_STICKY_MEMORY) {
            e = &pol->sticky[pol->n_sticky++];
        } else {
            e = &pol->sticky[0];
            for (uint32_t i = 1; i < VPAD_STICKY_MEMORY; i++) {
                if (pol->sticky[i].stamp < e->stamp) {
                    e = &pol->sticky[i];
                }
            }
        }
        snprintf(e->key, sizeof(e->key), "%s", key);
    }
    e->slot = slot1;
    e->stamp = ++pol->sticky_clock;
}

/* --- first-free -------------------------------------------------------------- */

static int first_free_unpinned(const struct policy *pol,
                               const struct policy_ctx *pctx)
{
    (void)pctx;
    return select_first_free(pol);
}

static int first_free_select_slot(struct policy *pol, const struct source *src,
                                  const struct policy_ctx *pctx)
{
    (void)src;
    if (pol == NULL || pol->slots == NULL) {
        return -EINVAL;
    }
    return select_pinned_or(pol, pctx, first_free_unpinned);
}

/* Bind through the policy's own select_slot so every policy's selection
 * rule (including its pin handling) is applied identically. */
static int add_source_common(struct policy *pol, struct source *src,
                             const struct policy_ctx *pctx)
{
    int index = pol->ops->select_slot(pol, src, pctx);
    if (index == -EBUSY) {
        log_warn("source '%s' is pinned to an occupied slot: ignoring the "
                 "source", src->name);
        return index;
    }
    if (index < 0) {
        log_warn("no free slot for source '%s' (%s): ignoring the source",
                 src->name, src->path);
        return index;
    }
    int rc = slot_bind(pol->slots, (uint32_t)index + 1u, src);
    if (rc != 0) {
        log_error("binding source '%s' to slot %d failed: %s", src->name,
                  index + 1, strerror(-rc));
        return rc;
    }
    return index;
}

static int first_free_on_source_added(struct policy *pol, struct source *src,
                                      const struct policy_ctx *pctx)
{
    if (pol == NULL || pol->slots == NULL || src == NULL ||
        pol->ops == NULL) {
        return -EINVAL;
    }
    return add_source_common(pol, src, pctx);
}

static void first_free_on_source_removed(struct policy *pol, struct source *src)
{
    if (pol == NULL || pol->slots == NULL || src == NULL) {
        return;
    }
    int index = slot_find_by_source(pol->slots, src);
    if (index < 0) {
        log_debug("source '%s' was not bound to any slot", src->name);
        return;
    }
    int rc = slot_unbind(pol->slots, (uint32_t)index + 1u);
    if (rc != 0 && rc != -ENOENT) {
        log_warn("releasing slot %d failed: %s", index + 1, strerror(-rc));
    }
}

static const struct policy_ops first_free_ops = {
    .on_source_added = first_free_on_source_added,
    .on_source_removed = first_free_on_source_removed,
    .select_slot = first_free_select_slot,
};

/* --- sticky ------------------------------------------------------------------- */

/* Unpinned sticky selection: a remembered slot when it is free, else
 * first-free. */
static int sticky_unpinned(const struct policy *pol,
                           const struct policy_ctx *pctx)
{
    const struct sticky_entry *e =
        sticky_find(pol, (pctx != NULL) ? pctx->canonical_key : NULL);
    if (e != NULL) {
        if (!slot_occupied(pol->slots, e->slot)) {
            return (int)e->slot - 1;
        }
        log_warn("sticky slot %u for '%s' is occupied; falling back to "
                 "first-free", e->slot,
                 (pctx->canonical_key != NULL) ? pctx->canonical_key : "?");
    }
    return select_first_free(pol);
}

/* Sticky binds exactly like first-free, then remembers the binding so a
 * reconnecting unit reclaims its slot (§6.2, runtime-only memory). */
static int sticky_on_source_added(struct policy *pol, struct source *src,
                                  const struct policy_ctx *pctx)
{
    int index = first_free_on_source_added(pol, src, pctx);
    if (index >= 0) {
        sticky_remember(pol, (pctx != NULL) ? pctx->canonical_key : NULL,
                        (uint32_t)index + 1u);
    }
    return index;
}

static int sticky_select_slot(struct policy *pol, const struct source *src,
                              const struct policy_ctx *pctx)
{
    (void)src;
    if (pol == NULL || pol->slots == NULL) {
        return -EINVAL;
    }
    return select_pinned_or(pol, pctx, sticky_unpinned);
}

static const struct policy_ops sticky_ops = {
    .on_source_added = sticky_on_source_added,
    .on_source_removed = first_free_on_source_removed,
    .select_slot = sticky_select_slot,
};

/* --- fixed ---------------------------------------------------------------------- */

/* Under `fixed` the only pinning mechanism is the [device] `slot =` key,
 * already applied by select_pinned_or. Units without a pin fall back to
 * first-free so a partially pinned config still works (§6.2). */
static int fixed_unpinned(const struct policy *pol,
                          const struct policy_ctx *pctx)
{
    (void)pctx;
    return select_first_free(pol);
}

static int fixed_select_slot(struct policy *pol, const struct source *src,
                             const struct policy_ctx *pctx)
{
    (void)src;
    if (pol == NULL || pol->slots == NULL) {
        return -EINVAL;
    }
    return select_pinned_or(pol, pctx, fixed_unpinned);
}

static const struct policy_ops fixed_ops = {
    .on_source_added = first_free_on_source_added,
    .on_source_removed = first_free_on_source_removed,
    .select_slot = fixed_select_slot,
};

/* --- factories ----------------------------------------------------------------- */

int policy_first_free_ops(const struct policy_ops **out_ops)
{
    if (out_ops == NULL) {
        return -EINVAL;
    }
    *out_ops = &first_free_ops;
    return 0;
}

int policy_sticky_ops(const struct policy_ops **out_ops)
{
    if (out_ops == NULL) {
        return -EINVAL;
    }
    *out_ops = &sticky_ops;
    return 0;
}

int policy_fixed_ops(const struct policy_ops **out_ops)
{
    if (out_ops == NULL) {
        return -EINVAL;
    }
    *out_ops = &fixed_ops;
    return 0;
}

int policy_init_first_free(struct policy *pol, struct slot_manager *sm)
{
    if (pol == NULL || sm == NULL) {
        return -EINVAL;
    }
    memset(pol, 0, sizeof(*pol));
    pol->ops = &first_free_ops;
    pol->slots = sm;
    pol->bind = VPAD_BIND_FIRST_FREE;
    pol->cfg = NULL;
    return 0;
}

int policy_init(struct policy *pol, struct slot_manager *sm,
                const struct vpad_config *cfg)
{
    if (pol == NULL || sm == NULL || cfg == NULL) {
        return -EINVAL;
    }
    memset(pol, 0, sizeof(*pol));
    pol->slots = sm;
    pol->cfg = cfg;
    pol->bind = cfg->auto_bind;
    switch (cfg->auto_bind) {
    case VPAD_BIND_STICKY:
        pol->ops = &sticky_ops;
        break;
    case VPAD_BIND_FIXED:
        pol->ops = &fixed_ops;
        break;
    case VPAD_BIND_FIRST_FREE:
    default:
        pol->ops = &first_free_ops;
        break;
    }

    /* Validate device pins once against the slot count: an out-of-range
     * pin is ignored (the lookup skips it too), warned here with the
     * file/line-free device key for actionability. */
    for (uint32_t i = 0; i < cfg->n_devices; i++) {
        const struct vpad_device_config *dev = &cfg->device[i];
        if (dev->slot != 0u && dev->slot > cfg->slots) {
            log_warn("device \"%s\" pins slot %u but only %u slots exist; "
                     "the pin is ignored", dev->key, dev->slot, cfg->slots);
        }
    }
    return 0;
}
