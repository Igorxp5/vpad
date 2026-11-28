/* test_policy.c - policy module: first-free, sticky and fixed selection,
 * `slot =` pinning, binding, removal, sticky memory and slot exhaustion.
 * Uses the deterministic fake sink backend (no syscalls). */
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

/* --- helpers ------------------------------------------------------------------ */

static void make_sources(struct source *src, int n)
{
    for (int i = 0; i < n; i++) {
        memset(&src[i], 0, sizeof(src[i]));
        snprintf(src[i].name, sizeof(src[i].name), "src%d", i + 1);
    }
}

/* Declares a [device] section structurally (same shape config_load_file
 * produces). Returns 0 or the identity_parse failure. */
static int add_device(struct vpad_config *cfg, const char *key, uint32_t slot)
{
    if (cfg->n_devices >= VPAD_MAX_DEVICES) {
        return -1;
    }
    struct vpad_device_config *d = &cfg->device[cfg->n_devices];
    memset(d, 0, sizeof(*d));
    int rc = identity_parse(key, &d->id);
    if (rc != 0) {
        return rc;
    }
    snprintf(d->key, sizeof(d->key), "%s", key);
    d->slot = slot;
    cfg->n_devices++;
    return 0;
}

static struct vpad_device_info vid_info(uint16_t vendor, uint16_t product)
{
    struct vpad_device_info info;
    memset(&info, 0, sizeof(info));
    info.name = "pad";
    info.bustype = 3;                    /* BUS_USB */
    info.vendor = vendor;
    info.product = product;
    return info;
}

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
    EXPECT_EQ_INT(policy_sticky_ops(&ops), 0);
    EXPECT(ops != NULL && ops->select_slot != NULL);
    EXPECT_EQ_INT(policy_fixed_ops(&ops), 0);
    EXPECT(ops != NULL && ops->select_slot != NULL);
    EXPECT_EQ_INT(policy_sticky_ops(NULL), -EINVAL);
    EXPECT_EQ_INT(policy_fixed_ops(NULL), -EINVAL);

    struct policy pol;
    EXPECT_EQ_INT(policy_init_first_free(&pol, NULL), -EINVAL);
    EXPECT_EQ_INT(policy_init_first_free(NULL, NULL), -EINVAL);

    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);
    EXPECT_EQ_INT(policy_init(NULL, &sm, &cfg), -EINVAL);
    EXPECT_EQ_INT(policy_init(&pol, NULL, &cfg), -EINVAL);
    EXPECT_EQ_INT(policy_init(&pol, &sm, NULL), -EINVAL);
    slot_manager_shutdown(&sm);
    return 0;
}

static int test_policy_init_selection(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 2u;

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);

    struct policy pol;
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);
    EXPECT(pol.ops == NULL || pol.bind == VPAD_BIND_FIRST_FREE);
    const struct policy_ops *ff_ops = NULL;
    EXPECT_EQ_INT(policy_first_free_ops(&ff_ops), 0);
    EXPECT(pol.ops == ff_ops);

    cfg.auto_bind = VPAD_BIND_STICKY;
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);
    const struct policy_ops *sticky_ops = NULL;
    EXPECT_EQ_INT(policy_sticky_ops(&sticky_ops), 0);
    EXPECT(pol.ops == sticky_ops);

    cfg.auto_bind = VPAD_BIND_FIXED;
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);
    const struct policy_ops *fixed_ops = NULL;
    EXPECT_EQ_INT(policy_fixed_ops(&fixed_ops), 0);
    EXPECT(pol.ops == fixed_ops);

    /* An out-of-range device pin warns (exercised) but is not fatal. */
    EXPECT_EQ_INT(add_device(&cfg, "vidpid:1234:5678", 9u), 0);
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);

    slot_manager_shutdown(&sm);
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
    make_sources(src, 4);

    /* Selection order: 0, 1, 2, then exhaustion. */
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[0], NULL), 0);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[0], NULL), 0);
    EXPECT(sm.slots[0].bound == &src[0]);
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[1], NULL), 1);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[1], NULL), 1);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[2], NULL), 2);
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[3], NULL), -ENOSPC);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[3], NULL), -ENOSPC);
    EXPECT(sm.slots[3].bound == NULL);

    /* Removal frees the slot for the next source (reconnect semantics). */
    struct fake_pad *pad1 = (struct fake_pad *)sm.slots[1].pad;
    unsigned emits_before = pad1->emit_count;
    pol.ops->on_source_removed(&pol, &src[1]);
    EXPECT(sm.slots[1].bound == NULL);
    EXPECT_EQ_INT(pad1->emit_count, emits_before + 1u);
    EXPECT_EQ_INT(pad1->last_state.buttons, 0u);       /* neutral emitted */
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[3], NULL), 1);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[3], NULL), 1);

    /* Removing an unbound source is a no-op. */
    pol.ops->on_source_removed(&pol, &src[2]);
    pol.ops->on_source_removed(&pol, &src[2]);
    EXPECT(sm.slots[2].bound == NULL);

    slot_manager_shutdown(&sm);
    return 0;
}

/* `slot =` pins win under every policy; occupied pins ignore the source. */
static int test_policy_pinned_any_policy(void)
{
    const enum vpad_bind_policy policies[] = {
        VPAD_BIND_FIRST_FREE, VPAD_BIND_STICKY, VPAD_BIND_FIXED,
    };

    for (size_t p = 0; p < sizeof(policies) / sizeof(policies[0]); p++) {
        struct vpad_config cfg;
        config_set_defaults(&cfg);
        cfg.slots = 3u;
        cfg.auto_bind = policies[p];
        EXPECT_EQ_INT(add_device(&cfg, "vidpid:1234:5678", 2u), 0);

        struct slot_manager sm;
        EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend,
                                                NULL), 0);
        struct policy pol;
        EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);

        struct source src[3];
        make_sources(src, 3);
        struct vpad_device_info pinned = vid_info(0x1234, 0x5678);
        struct vpad_device_info other = vid_info(0x9999, 0x8888);
        const struct policy_ctx pctx_pin = { .info = &pinned,
                                             .canonical_key = "" };
        const struct policy_ctx pctx_other = { .info = &other,
                                               .canonical_key = "" };

        /* The pinned unit lands on slot 2 even though slot 1 is free. */
        EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[0], &pctx_pin), 1);
        EXPECT(sm.slots[1].bound == &src[0]);

        /* Unpinned units still follow the policy's own rule. */
        EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[1], &pctx_other), 0);

        /* The same pin while slot 2 is occupied: -EBUSY, source ignored. */
        EXPECT_EQ_INT(pol.ops->select_slot(&pol, &src[2], &pctx_pin), -EBUSY);
        EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src[2], &pctx_pin),
                      -EBUSY);
        EXPECT(sm.slots[2].bound == NULL);

        pol.ops->on_source_removed(&pol, &src[0]);
        pol.ops->on_source_removed(&pol, &src[1]);
        slot_manager_shutdown(&sm);
    }
    return 0;
}

/* A pin above the slot count is ignored (warned at init). */
static int test_policy_pinned_out_of_range(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 2u;
    cfg.auto_bind = VPAD_BIND_FIXED;
    EXPECT_EQ_INT(add_device(&cfg, "vidpid:1234:5678", 9u), 0);

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);
    struct policy pol;
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);

    struct source src;
    make_sources(&src, 1);
    struct vpad_device_info info = vid_info(0x1234, 0x5678);
    const struct policy_ctx pctx = { .info = &info, .canonical_key = "" };

    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src, &pctx), 0);
    EXPECT(sm.slots[0].bound == &src);

    pol.ops->on_source_removed(&pol, &src);
    slot_manager_shutdown(&sm);
    return 0;
}

/* sticky: a reconnecting unit reclaims its remembered slot; a unit with
 * no identity falls back to first-free. */
static int test_policy_sticky_reclaim(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 2u;
    cfg.auto_bind = VPAD_BIND_STICKY;

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);
    struct policy pol;
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);

    struct source a, b, a2;
    make_sources(&a, 1);
    make_sources(&b, 1);
    make_sources(&a2, 1);

    const struct policy_ctx ctx_a = { .info = NULL, .canonical_key = "uniq:aa" };
    const struct policy_ctx ctx_b = { .info = NULL, .canonical_key = "uniq:bb" };
    const struct policy_ctx ctx_none = { .info = NULL, .canonical_key = "" };

    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &a, &ctx_a), 0);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &b, &ctx_b), 1);
    pol.ops->on_source_removed(&pol, &a);
    pol.ops->on_source_removed(&pol, &b);

    /* Both free: first-free would give slot 1; sticky reclaims slot 2. */
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &a2, &ctx_b), 1);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &a2, &ctx_b), 1);
    EXPECT(sm.slots[1].bound == &a2);

    /* A unit without a canonical key behaves as first-free. */
    struct source c;
    make_sources(&c, 1);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &c, &ctx_none), 0);
    EXPECT_EQ_INT(pol.n_sticky, 2u);       /* nothing remembered for c */

    pol.ops->on_source_removed(&pol, &a2);
    pol.ops->on_source_removed(&pol, &c);
    slot_manager_shutdown(&sm);
    return 0;
}

/* sticky: when the remembered slot is occupied, fall back to first-free. */
static int test_policy_sticky_occupied_falls_back(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 3u;
    cfg.auto_bind = VPAD_BIND_STICKY;

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);
    struct policy pol;
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);

    struct source a, b, c;
    make_sources(&a, 1);
    make_sources(&b, 1);
    make_sources(&c, 1);
    const struct policy_ctx ctx_a = { .info = NULL, .canonical_key = "uniq:aa" };
    const struct policy_ctx ctx_c = { .info = NULL, .canonical_key = "uniq:cc" };

    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &a, &ctx_a), 0);  /* slot 1 */
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &b, NULL), 1);
    pol.ops->on_source_removed(&pol, &a);

    /* C (no memory) takes the freed slot 1, occupying A's remembered slot. */
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &c, &ctx_c), 0);

    /* A returns: remembered slot 1 is occupied -> first-free -> slot 3. */
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &a, &ctx_a), 2);
    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &a, &ctx_a), 2);
    /* The memory follows the new binding. */
    EXPECT_EQ_INT(pol.sticky[0].slot, 3u);

    pol.ops->on_source_removed(&pol, &a);
    pol.ops->on_source_removed(&pol, &b);
    pol.ops->on_source_removed(&pol, &c);
    slot_manager_shutdown(&sm);
    return 0;
}

/* sticky: the fixed-size memory evicts the least recently used entry. */
static bool sticky_has(const struct policy *pol, const char *key)
{
    for (uint32_t i = 0; i < pol->n_sticky; i++) {
        if (strcmp(pol->sticky[i].key, key) == 0) {
            return true;
        }
    }
    return false;
}

static int test_policy_sticky_eviction(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 1u;
    cfg.auto_bind = VPAD_BIND_STICKY;

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);
    struct policy pol;
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);

    char keys[32][VPAD_IDENTITY_KEY_MAX];
    struct source src;
    make_sources(&src, 1);

    /* Bind/remove the same source with VPAD_STICKY_MEMORY + 1 distinct
     * keys: the table saturates and the oldest entry is evicted. */
    for (uint32_t i = 0; i <= VPAD_STICKY_MEMORY; i++) {
        snprintf(keys[i % 32], sizeof(keys[0]), "uniq:key%u", i);
        const struct policy_ctx pctx = { .info = NULL,
                                         .canonical_key = keys[i % 32] };
        EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &src, &pctx), 0);
        pol.ops->on_source_removed(&pol, &src);
    }
    EXPECT_EQ_INT(pol.n_sticky, VPAD_STICKY_MEMORY);
    EXPECT(sticky_has(&pol, "uniq:key0") == false);
    EXPECT(sticky_has(&pol, "uniq:key64") == true);

    slot_manager_shutdown(&sm);
    return 0;
}

/* fixed: pins win, unpinned units use first-free (covered in
 * test_policy_pinned_any_policy); here: pin with an unnamed policy init
 * must not remember anything sticky. */
static int test_policy_fixed_no_sticky_memory(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 2u;
    cfg.auto_bind = VPAD_BIND_FIXED;

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);
    struct policy pol;
    EXPECT_EQ_INT(policy_init(&pol, &sm, &cfg), 0);

    struct source a, b;
    make_sources(&a, 1);
    make_sources(&b, 1);
    const struct policy_ctx ctx_a = { .info = NULL, .canonical_key = "uniq:aa" };

    EXPECT_EQ_INT(pol.ops->on_source_added(&pol, &a, &ctx_a), 0);
    pol.ops->on_source_removed(&pol, &a);
    EXPECT_EQ_INT(pol.n_sticky, 0u);       /* fixed never remembers */

    /* Reconnect is plain first-free again. */
    EXPECT_EQ_INT(pol.ops->select_slot(&pol, &b, &ctx_a), 0);

    slot_manager_shutdown(&sm);
    return 0;
}

void suite_policy(void)
{
    RUN(test_policy_ops_available);
    RUN(test_policy_init_selection);
    RUN(test_policy_first_free);
    RUN(test_policy_pinned_any_policy);
    RUN(test_policy_pinned_out_of_range);
    RUN(test_policy_sticky_reclaim);
    RUN(test_policy_sticky_occupied_falls_back);
    RUN(test_policy_sticky_eviction);
    RUN(test_policy_fixed_no_sticky_memory);
}
