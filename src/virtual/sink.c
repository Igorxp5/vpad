/* sink.c - sink dispatchers. */
#include "virtual/sink.h"

#include <errno.h>

int sink_create(struct sink *snk, const struct sink_config *cfg)
{
    if (snk == NULL || cfg == NULL || snk->ops == NULL ||
        snk->ops->create == NULL) {
        return -EINVAL;
    }
    return snk->ops->create(snk, cfg);
}

int sink_emit(const struct sink *snk, const struct gamepad_state *state)
{
    if (snk == NULL || state == NULL || snk->ops == NULL ||
        snk->ops->emit == NULL) {
        return -EINVAL;
    }
    /* The pinned ops signature (ARCHITECTURE §3.4) takes a mutable sink;
     * emit implementations must not modify it. */
    return snk->ops->emit((struct sink *)snk, state);
}

void sink_destroy(struct sink *snk)
{
    if (snk == NULL || snk->ops == NULL || snk->ops->destroy == NULL) {
        return;
    }
    snk->ops->destroy(snk);
}

int sink_ff_fd(const struct sink *snk)
{
    if (snk == NULL || snk->ops == NULL || snk->ops->ff_fd == NULL) {
        return -1;
    }
    return snk->ops->ff_fd(snk);
}

int sink_service_ff(struct sink *snk, struct ff_bridge *bridge)
{
    if (snk == NULL || bridge == NULL || snk->ops == NULL ||
        snk->ops->service_ff == NULL) {
        return -EINVAL;
    }
    return snk->ops->service_ff(snk, bridge);
}
