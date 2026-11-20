/* policy.c - binding policies. first-free is implemented (§6.1);
 * sticky/fixed are not implemented yet and would use the same interface. */
#include "binding/policy.h"
#include "core/log.h"

#include <errno.h>
#include <string.h>

/* First-free: choose the lowest slot with no bound source (§6.1). */
static int first_free_select_slot(struct policy *pol, const struct source *src)
{
    (void)src;
    if (pol == NULL || pol->slots == NULL) {
        return -EINVAL;
    }
    uint32_t index = 0u;
    int rc = slot_first_free(pol->slots, &index);
    if (rc != 0) {
        return rc;                          /* -ENOSPC */
    }
    return (int)index - 1;                  /* 0-based for policy callers */
}

static int first_free_on_source_added(struct policy *pol, struct source *src)
{
    if (pol == NULL || pol->slots == NULL || src == NULL) {
        return -EINVAL;
    }
    int index = first_free_select_slot(pol, src);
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

int policy_first_free_ops(const struct policy_ops **out_ops)
{
    if (out_ops == NULL) {
        return -EINVAL;
    }
    *out_ops = &first_free_ops;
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
    return 0;
}
