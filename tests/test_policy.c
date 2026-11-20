/* test_policy.c - policy module: first-free selection, binding,
 * removal and slot exhaustion. Uses the deterministic fake sink backend
 * (no syscalls). sticky/fixed are not implemented yet. */
#include "binding/policy.h"
#include "test.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

/* --- minimal fake sink backend ---------------------------------------------- */

struct fake_pad {
    struct sink base;
    unsigned emit_count;
    struct gamepad_state last_state;
};

static int fake_create(struct sink *snk, const struct sink_config *cfg)
{
    (void)cfg;
    (void)snk;
    return 0;
}

static int fake_emit(struct sink *snk, const struct gamepad_state *state)
{
    struct fake_pad *fp = (struct fake_pad *)snk;
    fp->emit_count++;
    fp->last_state = *state;
    return 0;
}

static void fake_destroy(struct sink *snk)
{
    (void)snk;
}

static const struct sink_ops fake_ops = {
    .create = fake_create,
    .emit = fake_emit,
    .ff_fd = NULL,
    .service_ff = NULL,
    .destroy = fake_destroy,
};

static const struct sink_backend fake_backend = {
    .ops = &fake_ops,
    .object_size = sizeof(struct fake_pad),
};

/* --- tests ------------------------------------------------------------------- */

static int test_policy_ops_available(void)
{
    const struct policy_ops *ops = NULL;
    EXPECT_EQ_INT(policy_first_free_ops(&ops), 0);
    EXPECT(ops != NULL);
    EXPECT(ops->select_slot != NULL);
    EXPECT(ops->on_source_added != NULL);
    EXPECT(ops->on_source_removed != NULL);
    EXPECT_EQ_INT(policy_first_free_ops(NULL), -EINVAL);

    struct policy pol;
    EXPECT_EQ_INT(policy_init_first_free(&pol, NULL), -EINVAL);
    EXPECT_EQ_INT(policy_init_first_free(NULL, NULL), -EINVAL);
    return 0;
}

static int test_policy_first_free(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 3u;

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);
    struct policy pol;
    EXPECT_EQ_INT(policy_init_first_free(&pol, &sm), 0);
    EXPECT(pol.ops != NULL);
    EXPECT(pol.slots == &sm);

    struct source src[4];
    for (int i = 0; i < 4; i++) {
        memset(&src[i], 0, sizeof(src[i]));
        snprintf(src[i].name, sizeof(src[i].name), "src%d", i + 1);
    }

    /* Selection order: 0, 1, 2, then exhaustion. */
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[0]), 0);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[0]), 0);
    EXPECT(sm.slots[0].bound == &src[0]);
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[1]), 1);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[1]), 1);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[2]), 2);
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[3]), -ENOSPC);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[3]), -ENOSPC);
    EXPECT(sm.slots[3].bound == NULL);

    /* Removal frees the slot for the next source (reconnect semantics). */
    struct fake_pad *pad1 = (struct fake_pad *)sm.slots[1].pad;
    unsigned emits_before = pad1->emit_count;
    pol.ops->on_source_removed(&pol, &src[1]);
    EXPECT(sm.slots[1].bound == NULL);
    EXPECT_EQ_INT(pad1->emit_count, emits_before + 1u);
    EXPECT_EQ_INT(pad1->last_state.buttons, 0u);       /* neutral emitted */
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[3]), 1);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[3]), 1);

    /* Removing an unbound source is a no-op. */
    pol.ops->on_source_removed(&pol, &src[2]);
    pol.ops->on_source_removed(&pol, &src[2]);
    EXPECT(sm.slots[2].bound == NULL);

    slot_manager_shutdown(&sm);
    return 0;
}

void suite_policy(void)
{
    RUN(test_policy_ops_available);
    RUN(test_policy_first_free);
}
