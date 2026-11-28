/* source.c - source dispatchers. */
#include "physical/source.h"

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

int source_ff_upload(struct source *src, const struct ff_effect *effect,
                     int16_t *out_id)
{
    if (src == NULL || effect == NULL || out_id == NULL ||
        src->ops == NULL) {
        return -EINVAL;
    }
    if (src->ops->ff_upload == NULL) {
        return -ENOTSUP;
    }
    return src->ops->ff_upload(src, effect, out_id);
}

int source_ff_erase(struct source *src, int16_t effect_id)
{
    if (src == NULL || src->ops == NULL) {
        return -EINVAL;
    }
    if (src->ops->ff_erase == NULL) {
        return -ENOTSUP;
    }
    return src->ops->ff_erase(src, effect_id);
}

int source_ff_play(struct source *src, int16_t effect_id, bool on)
{
    if (src == NULL || src->ops == NULL) {
        return -EINVAL;
    }
    if (src->ops->ff_play == NULL) {
        return -ENOTSUP;
    }
    return src->ops->ff_play(src, effect_id, on);
}

int source_suspend(struct source *src)
{
    if (src == NULL || src->ops == NULL) {
        return -EINVAL;
    }
    if (src->ops->suspend == NULL) {
        return -ENOTSUP;
    }
    return src->ops->suspend(src);
}

int source_resume(struct source *src)
{
    if (src == NULL || src->ops == NULL) {
        return -EINVAL;
    }
    if (src->ops->resume == NULL) {
        return -ENOTSUP;
    }
    return src->ops->resume(src);
}

void source_close(struct source *src)
{
    if (src == NULL || src->ops == NULL || src->ops->close == NULL) {
        return;
    }
    src->ops->close(src);
}
