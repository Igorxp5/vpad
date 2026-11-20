/* source.c - source dispatchers (M2). */
#include "source.h"

#include <errno.h>
#include <string.h>

void gamepad_state_neutral(struct gamepad_state *state)
{
    if (state != NULL) {
        memset(state, 0, sizeof(*state));
    }
}

int source_open(struct source *src, const char *path)
{
    if (src == NULL || path == NULL || src->ops == NULL ||
        src->ops->open == NULL) {
        return -EINVAL;
    }
    return src->ops->open(src, path);
}

int source_read(struct source *src, struct gamepad_state *out)
{
    if (src == NULL || out == NULL || src->ops == NULL ||
        src->ops->read == NULL) {
        return -EINVAL;
    }
    return src->ops->read(src, out);
}

int source_set_rumble(struct source *src, uint16_t strong, uint16_t weak)
{
    if (src == NULL || src->ops == NULL || src->ops->set_rumble == NULL) {
        return -EINVAL;
    }
    return src->ops->set_rumble(src, strong, weak);
}

void source_close(struct source *src)
{
    if (src == NULL || src->ops == NULL || src->ops->close == NULL) {
        return;
    }
    src->ops->close(src);
}
