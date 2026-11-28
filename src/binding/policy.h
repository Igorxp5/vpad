/* policy.h - slot binding policies. Public interface only.
 * Implemented: first-free, sticky, fixed (docs/ARCHITECTURE.md §6). */
#ifndef VPAD_POLICY_H
#define VPAD_POLICY_H

#include "binding/slot.h"
#include "physical/source.h"
#include "virtual/identity.h"

struct policy;

/* Per-event context handed to the policy alongside a source. It carries
 * what the physical layer knows about the unit without the policy having
 * to touch backends: the live identity (for `[device "..."] slot =` pin
 * lookups) and the canonical composite key (§4.4, empty or NULL when the
 * unit has no usable identity source; the sticky policy then behaves as
 * first-free for that unit). A NULL pctx means "no identity known" and
 * falls back to the policy's unpinned selection path. */
struct policy_ctx {
    const struct vpad_device_info *info;
    const char *canonical_key;
};

/* Same shape as docs/ARCHITECTURE.md §3.4: the policy only selects a slot
 * index; the slot manager owns the pads. select_slot returns a 0-based
 * slot index, -ENOSPC when no unpinned slot is free, or -EBUSY when the
 * unit is pinned to an occupied slot (§6.2). on_source_added binds the
 * source and returns the 0-based index it was bound to (or a negative
 * errno). */
struct policy_ops {
    int (*on_source_added)(struct policy *pol, struct source *src,
                           const struct policy_ctx *pctx);
    void (*on_source_removed)(struct policy *pol, struct source *src);
    int (*select_slot)(struct policy *pol, const struct source *src,
                       const struct policy_ctx *pctx);
};

/* Sticky memory: one remembered `canonical key -> slot` pair. The table
 * is fixed-size with LRU eviction; the memory is runtime-only and is
 * lost on daemon restart (docs/ARCHITECTURE.md §6.2). */
#define VPAD_STICKY_MEMORY (VPAD_MAX_SLOTS * 4u)

struct sticky_entry {
    char key[VPAD_IDENTITY_KEY_MAX];
    uint32_t slot;                    /* 1-based, as in the slot_* API */
    uint64_t stamp;                   /* LRU: larger is more recent */
};

/* A policy instance: operations, the slot manager it selects among, the
 * config consulted for pin lookups, and the sticky memory table. The
 * slot manager and config must outlive the policy. */
struct policy {
    const struct policy_ops *ops;
    struct slot_manager *slots;
    enum vpad_bind_policy bind;
    const struct vpad_config *cfg;    /* NULL = no pin lookups possible */
    struct sticky_entry sticky[VPAD_STICKY_MEMORY];
    uint32_t n_sticky;
    uint64_t sticky_clock;
};

/* Returns a policy's operations by name. Returns 0 or -EINVAL. */
int policy_first_free_ops(const struct policy_ops **out_ops);
int policy_sticky_ops(const struct policy_ops **out_ops);
int policy_fixed_ops(const struct policy_ops **out_ops);

/* Prepares a policy instance using the first-free policy over sm,
 * without config-based pinning. Returns 0 or negative errno. */
int policy_init_first_free(struct policy *pol, struct slot_manager *sm);

/* Prepares a policy instance for cfg->auto_bind over sm using cfg's
 * device sections for `slot =` pinning. Warns once per device section
 * whose slot is above cfg->slots (ignored as a pin). Returns 0 or
 * negative errno. */
int policy_init(struct policy *pol, struct slot_manager *sm,
                const struct vpad_config *cfg);

#endif /* VPAD_POLICY_H */
