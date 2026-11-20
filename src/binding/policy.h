/* policy.h - slot binding policies. Public interface only.
 * first-free is implemented; sticky/fixed are not implemented yet. */
#ifndef VPAD_POLICY_H
#define VPAD_POLICY_H

#include "binding/slot.h"
#include "physical/source.h"

struct policy;

/* Same shape as docs/ARCHITECTURE.md §3.4: the policy only selects a slot
 * index; the slot manager owns the pads. select_slot returns a 0-based
 * slot index or -ENOSPC. on_source_added binds the source and returns the
 * 0-based index it was bound to (or a negative errno). */
struct policy_ops {
    int (*on_source_added)(struct policy *pol, struct source *src);
    void (*on_source_removed)(struct policy *pol, struct source *src);
    int (*select_slot)(struct policy *pol, const struct source *src);
};

/* A policy instance: operations plus the slot manager it selects among.
 * The slot manager must outlive the policy. */
struct policy {
    const struct policy_ops *ops;
    struct slot_manager *slots;
};

/* Returns the first-free policy operations. */
int policy_first_free_ops(const struct policy_ops **out_ops);

/* Prepares a policy instance using the first-free policy over sm.
 * Returns 0 or negative errno. */
int policy_init_first_free(struct policy *pol, struct slot_manager *sm);

#endif /* VPAD_POLICY_H */
