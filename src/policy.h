/* policy.h - slot binding policies. Public interface only.
 * Skeleton: first-free implemented in M2; sticky/fixed in M5. */
#ifndef VPAD_POLICY_H
#define VPAD_POLICY_H

#include "source.h"

struct policy;

/* Same shape as docs/ARCHITECTURE.md §3.4: the policy only selects a slot
 * index; the slot manager owns the pads. */
struct policy_ops {
    int (*on_source_added)(struct policy *pol, struct source *src);
    void (*on_source_removed)(struct policy *pol, struct source *src);
    int (*select_slot)(struct policy *pol, const struct source *src);
};

/* Returns the first-free policy operations (M2). -ENOSYS until then. */
int policy_first_free_ops(const struct policy_ops **out_ops);

#endif /* VPAD_POLICY_H */
